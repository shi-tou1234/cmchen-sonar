# Export the deck via PowerPoint COM: PDF + per-slide PNG.
# Do NOT taskkill POWERPNT first (a killed instance makes the next COM call return null).
# Keep this file ASCII-only: PowerShell 5.1 reads BOM-less files as ANSI and breaks on CJK.
# Usage: powershell -File tools/deck_export_verify.ps1 [-Pptx <path>]  (default: newest pptx in exports/)
param([string]$Pptx = "")

$ErrorActionPreference = "Stop"
# Path is derived from this script's own location: keep the file free of non-ASCII literals
# (PowerShell 5.1 reads BOM-less UTF-8 as ANSI and would mangle a hard-coded CJK path).
$repo    = Split-Path $PSScriptRoot -Parent
# 2026-10-07: 目录已由 sonar_defense_20261002 改名为中文名，硬编码 CJK 会撞 ANSI 坑——
# 改用通配发现（ASCII 字面量）：过程文件夹的 exports/ 与 docs 根的成品 pptx 都能兜到。
$exports = Join-Path $repo "docs\*\exports"
if (-not $Pptx) {
  $cand = @(Get-ChildItem (Join-Path $exports "*.pptx") -ErrorAction SilentlyContinue) +
          @(Get-ChildItem (Join-Path $repo "docs\*.pptx") -ErrorAction SilentlyContinue)
  $Pptx = ($cand | Sort-Object LastWriteTime | Select-Object -Last 1).FullName
}
$pptx  = (Resolve-Path $Pptx).Path
$dir   = Split-Path $pptx
$stamp = (Get-Item $pptx).BaseName -replace '^sonar_defense_', ''
$pdf   = Join-Path $dir "sonar_defense_19_slides_${stamp}_preview.pdf"
$png   = Join-Path $dir "slides_png"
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
  Write-Output "PPTX=$pptx"
  Write-Output "PDF=$pdf"
} catch {
  Write-Output ("ERR: " + $_.Exception.Message)
} finally {
  try { $pp.Quit() } catch {}
}
Get-ChildItem $png -Filter *.png | Measure-Object -Property Length -Sum |
  ForEach-Object { Write-Output ("PNG files={0} total={1:N1} KB" -f $_.Count, ($_.Sum/1KB)) }
