# Export the deck via PowerPoint COM: PDF + per-slide PNG.
# Do NOT taskkill POWERPNT first (a killed instance makes the next COM call return null).
# Keep this file ASCII-only: PowerShell 5.1 reads BOM-less files as ANSI and breaks on CJK.
$ErrorActionPreference = "Stop"
$pptx = (Resolve-Path "D:\项目\作业\数据结构设计\projects\sonar_defense_20261002\exports\sonar_defense_20261003_090539.pptx").Path
$dir  = Split-Path $pptx
$pdf  = Join-Path $dir "sonar_defense_19_slides_20261002_preview.pdf"
$png  = Join-Path $dir "slides_png"
if (!(Test-Path $png)) { New-Item -ItemType Directory -Path $png | Out-Null }

$pp = New-Object -ComObject PowerPoint.Application
$n = 0
try {
  $pres = $pp.Presentations.Open($pptx, $true, $false, $false)
  if ($null -eq $pres) { throw "Presentations.Open returned null" }
  $n = $pres.Slides.Count
  $pres.SaveAs($pdf, 32)
  for ($i = 1; $i -le $n; $i++) {
    $file = Join-Path $png ("{0:D2}.png" -f $i)
    $pres.Slides.Item($i).Export($file, "PNG", 1920, 1080)
  }
  $pres.Close()
  Write-Output "OK slides=$n"
  Write-Output "PDF=$pdf"
} catch {
  Write-Output ("ERR: " + $_.Exception.Message)
} finally {
  try { $pp.Quit() } catch {}
}
Get-ChildItem $png -Filter *.png | Measure-Object -Property Length -Sum |
  ForEach-Object { Write-Output ("PNG files={0} total={1:N1} KB" -f $_.Count, ($_.Sum/1KB)) }
