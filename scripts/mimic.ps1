# List Russ's recorded PC sessions (play.ps1 records every one into run\mimic\).
# Replay one: scripts\run.ps1 -Name x -Build build_vk -Mimic <name> -Seconds N -Every S -Merged
# Name one:   scripts\mimic.ps1 -Rename 20261203-210000 -To 1-1-full-clear
param([string]$Rename = "", [string]$To = "")
$dir = Join-Path (Split-Path $PSScriptRoot -Parent) "run\mimic"
if ($Rename) {
  $m = Get-ChildItem $dir -Directory | Where-Object { $_.Name -like "$Rename*" } | Select-Object -First 1
  if (-not $m) { throw "no recording $Rename" }
  Rename-Item $m.FullName ($m.Name.Substring(0, 15) + "-" + $To); return
}
Get-ChildItem $dir -Directory -ErrorAction SilentlyContinue | Sort-Object Name | ForEach-Object {
  $pad = Join-Path $_.FullName "pad.txt"
  $last = if (Test-Path $pad) { (Get-Content $pad -Tail 1) -split ' ' | Select-Object -First 1 } else { "0" }
  $mins = [math]::Round([double]$last / 30 / 60, 1)
  "{0,-40} {1,8} frames (~{2} min at 30 fps)  save:{3}" -f $_.Name, $last, $mins, (Test-Path (Join-Path $_.FullName "save"))
}
