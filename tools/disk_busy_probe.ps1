# disk_busy_probe.ps1 -- measure how hard a command hits the physical disk.
#
# Why: "the disk shows 100% in Task Manager" is a number nobody can diff. This samples the
# physical disk's PercentIdleTime (busy = 100 - idle) while the target runs, so a change can
# be judged by its disk-seconds (busy% integrated over time) instead of by a screenshot.
# It is how the numbers in docs/课程设计报告.md 7.15.3 / release notes v2.4.0 were produced.
#
# Usage (call it from a PowerShell session so the argument array binds properly):
#   .\tools\disk_busy_probe.ps1 -Exe .\build\cmchen-sonar.exe -CliArgs '--dup-json','C:\','build\probe_dup.json'
#   .\tools\disk_busy_probe.ps1 -Label warm -Env @{DS_DUP_CACHE='1'} -CliArgs '--dup-json','C:\','build\probe_dup.json'
#   .\tools\disk_busy_probe.ps1 -Label gentle -Env @{DS_DUP_IO_MBPS='400'} -CliArgs '--dup-json','C:\','build\d.json'
# Options: -Seconds <cap>  -IntervalMs <250>  -Csv <path>
# Note: `powershell -File ...` would hand a comma list to a [string[]] parameter as ONE string
# and the child would see a single mangled argument -- call it natively instead.
# Keep this file ASCII-only (PowerShell 5.1 reads BOM-less UTF-8 as ANSI and breaks on CJK).
param(
  [Parameter(Mandatory=$true)][string]$Exe,
  [string[]]$CliArgs = @(),
  [hashtable]$Env = @{},
  [string]$Label = 'run',
  [int]$Seconds = 600,
  [int]$IntervalMs = 300,
  [string]$Csv = ''
)

$ErrorActionPreference = 'Continue'
if (-not $Csv) { $Csv = Join-Path (Split-Path $Exe -Parent) ("disk_busy_{0}_{1:yyyyMMdd_HHmmss}.csv" -f $Label, (Get-Date)) }

foreach ($k in $Env.Keys) { Set-Item -Path ("Env:" + $k) -Value $Env[$k] }

$sw = [Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath $Exe -ArgumentList $CliArgs -PassThru -NoNewWindow `
       -RedirectStandardOutput ($Csv + '.out') -RedirectStandardError ($Csv + '.err')
if (-not $p) { throw "Start-Process failed (check -Exe path; non-ASCII in this script would mangle)" }

$rows = New-Object System.Collections.Generic.List[string]
$rows.Add('t,busy_pct,disk_reads_s,disk_read_KB_s,disk_sec_read,disk_queue')
$busySum = 0.0; $n = 0
while (-not $p.HasExited -and $sw.Elapsed.TotalSeconds -lt $Seconds) {
    $t = [math]::Round($sw.Elapsed.TotalSeconds, 3)
    $d = Get-CimInstance Win32_PerfFormattedData_PerfDisk_PhysicalDisk -Filter "Name='_Total'" -ErrorAction SilentlyContinue
    if ($d) {
        $busy = 100 - [int]$d.PercentIdleTime
        $busySum += $busy; $n++
        $rows.Add(('{0},{1},{2},{3},{4},{5}' -f $t, $busy, $d.DiskReadsPerSec,
                   [math]::Round($d.DiskReadBytesPerSec/1024,1), $d.AvgDisksecPerRead, $d.AvgDiskQueueLength))
    }
    Start-Sleep -Milliseconds $IntervalMs
}
if (-not $p.HasExited) { $p.WaitForExit(30000) | Out-Null }
$wall = [math]::Round($sw.Elapsed.TotalSeconds, 2)
$sw.Stop()
[IO.File]::WriteAllLines($Csv, $rows)

$samples = $rows.Count - 1
Write-Output ("[{0}] wall={1}s samples={2} busy_avg={3:N1}% busy_seconds={4:N1} exit={5}" -f `
  $Label, $wall, $samples, $(if ($n) { $busySum / $n } else { 0 }), ($busySum / 100 * ($wall / [Math]::Max($samples,1))), $p.ExitCode)
Write-Output ("[{0}] csv={1}" -f $Label, $Csv)
Write-Output ("[{0}] stdout tail:" -f $Label)
Get-Content ($Csv + '.out') -ErrorAction SilentlyContinue | Select-Object -Last 2
Get-Content ($Csv + '.err') -ErrorAction SilentlyContinue | Where-Object { $_ -match 'dup-trace' } | Select-Object -Last 10
