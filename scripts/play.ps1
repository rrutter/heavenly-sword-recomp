# Play the port: no time limit, no screenshots, no scripted input.
# Runs from play\ (its own gamedata\, so its saves are never reset by
# scripts\run.ps1, which restores a fresh save before every test run).
# Log: play\play.log. A DualSense / DualShock 4 (Bluetooth or USB) or an
# XInput pad works as the PS3 pad; with none, the keyboard fallback.
# Usage: scripts\play.ps1 [-Env @{PS3_VERBOSE='1'}] [-Label 1-1-fight] [-NoMimic]
# Settings file: play\hs-env.txt (NAME=value lines, e.g. HS_SHOW_FPS=1), read at every start.
#
# MIMIC (Russ's idea, 2026-12-03): every session is recorded, so Claude can later
# play a level with a human's real inputs instead of a fixed button script. Each
# change of buttons, sticks, pressure and motion is saved, keyed on the game's
# frame (flip) count, into run\mimic\<stamp>[-<Label>]\: pad.txt, save\ (the save
# the session started from, so a replay starts from the same place), meta.txt,
# play.log. List: scripts\mimic.ps1. Replay: scripts\run.ps1 -Mimic <name> ...
# A replay drifts from the original after a while (enemies do not decide the same
# way twice), so it is a human-shaped workout of a level, not a frame-exact rerun.
param([hashtable]$Env = @{}, [string]$Exe = "..\build_vk\MyGameRecomp.exe",   # the Vulkan build; -Exe MyGameRecomp.exe for the old D3D12 one
      [string]$Label = "", [switch]$NoMimic)
$root = Split-Path $PSScriptRoot -Parent
# The Heavenly Sword disc dump (PS3_GAME, plus the dev_hdd0/1 dirs the port uses).
# Moved off G: 2026-11-30; HS_DISC overrides.
# The disc folder: $env:HS_DISC, else the first line of disc-path.txt at the repo root (not committed).
$disc = if ($env:HS_DISC) { $env:HS_DISC } elseif (Test-Path "$root\disc-path.txt") { (Get-Content "$root\disc-path.txt" -TotalCount 1).Trim() } else { throw "Set HS_DISC or write the disc folder into disc-path.txt" }
$env:PS3_VFS_ROOT = $disc
# play\hs-env.txt: NAME=value lines, as on the PS5 drive (# starts a comment),
# applied before -Env, which wins. E.g. HS_SHOW_FPS=1 = the FPS counter on screen.
$cfg = "$root\play\hs-env.txt"
if (Test-Path $cfg) {
  foreach ($line in Get-Content $cfg) {
    $t = $line.Trim()
    if (-not $t -or $t.StartsWith('#') -or -not $t.Contains('=')) { continue }
    $i = $t.IndexOf('='); $k = $t.Substring(0, $i).Trim()
    if ($k) { Set-Item "env:$k" $t.Substring($i + 1).Trim(); "hs-env: $k=$($t.Substring($i + 1).Trim())" }
  }
}
if (-not $env:PS3_TITLE_FPS) { $env:PS3_TITLE_FPS = '1' }   # our own runs: the frame rate in the window's title
foreach ($k in $Env.Keys) { Set-Item "env:$k" $Env[$k] }
New-Item -ItemType Directory -Force "$root\play" | Out-Null
$mdir = $null
if (-not $NoMimic -and -not $env:PAD_REPLAY) {
  $name = (Get-Date -Format "yyyyMMdd-HHmmss") + $(if ($Label) { "-$Label" } else { "" })
  $mdir = "$root\run\mimic\$name"
  New-Item -ItemType Directory -Force $mdir | Out-Null
  $live = "$root\play\gamedata\dev_hdd0\home\00000001\savedata\BCUS98132-GAMEAUTOSAVE"
  if (Test-Path $live) { Copy-Item -Recurse $live "$mdir\save" }
  $env:PAD_REC = "$mdir\pad.txt"
  @("started $(Get-Date -Format s)", "exe $Exe", "label $Label",
    ("env " + (($Env.Keys | ForEach-Object { "$_=$($Env[$_])" }) -join ' '))) | Set-Content "$mdir\meta.txt"
  "mimic: recording this session to run\mimic\$name"
}
Set-Location "$root\play"
$exe = "$root\port\build\$Exe"   # -Exe: an alternate build kept beside it (A/B tests)
$elf = "$root\game\EBOOT.elf"
$env:PS3_STDIO_UNBUFFERED = "1"
$cmdline = "/c `"`"$exe`" `"$elf`" `"$disc`" > `"$root\play\play.log`" 2>&1`""
$p = Start-Process -FilePath cmd.exe -ArgumentList $cmdline -PassThru -WindowStyle Hidden
$p.WaitForExit()
"exited code=$($p.ExitCode) (log: play\play.log)"
if ($mdir) {
  Copy-Item "$root\play\play.log" "$mdir\play.log" -ErrorAction SilentlyContinue
  Add-Content "$mdir\meta.txt" "ended $(Get-Date -Format s), exit $($p.ExitCode)"
}
