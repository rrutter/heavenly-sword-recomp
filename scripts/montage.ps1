# Tile run\<Name>-*.png into one labelled contact sheet run\<Name>-sheet.png (4 columns, 320x180 cells).
param([string]$Name)
Add-Type -AssemblyName System.Drawing
$root = Split-Path $PSScriptRoot -Parent
$files = Get-ChildItem "$root\run\$Name-[0-9]*.png" | Sort-Object Name
$cols = 4; $cw = 320; $ch = 180; $rows = [math]::Ceiling($files.Count / $cols)
$sheet = New-Object System.Drawing.Bitmap ($cols*$cw), ($rows*$ch)
$g = [System.Drawing.Graphics]::FromImage($sheet); $g.Clear([System.Drawing.Color]::DimGray)
$font = New-Object System.Drawing.Font "Arial", 11, ([System.Drawing.FontStyle]::Bold)
$i = 0
foreach ($f in $files) {
  $img = [System.Drawing.Image]::FromFile($f.FullName)
  $x = ($i % $cols) * $cw; $y = [math]::Floor($i / $cols) * $ch
  $g.DrawImage($img, $x, $y, $cw - 2, $ch - 2); $img.Dispose()
  $label = ($f.BaseName -split '-')[-1] + "s"
  $g.FillRectangle([System.Drawing.Brushes]::Black, $x, $y, 44, 18)
  $g.DrawString($label, $font, [System.Drawing.Brushes]::Yellow, $x + 2, $y + 1)
  $i++
}
$sheet.Save("$root\run\$Name-sheet.png", [System.Drawing.Imaging.ImageFormat]::Png)
