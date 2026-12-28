# Run the port for N seconds, screenshot every -Every seconds.
# Logs: run\<Name>.out/.err, or with -Merged one interleaved unbuffered run\<Name>.log.
# Usage: scripts\run.ps1 -Name run4 -Seconds 120 -Every 15 [-Merged] [-Env @{PAD_SCRIPT='30:0x4000'}]
#        [-Save chapter-1-1]   restore run\saves-aside\<Save> first (default fresh-english)
#
# Snapshots in run\saves-aside (restored before every run, so autosaves made
# during a test never carry into the next one):
#   fresh-english  English chosen, no progress: New Game -> prologue -> army battle
#                  (PAD_SCRIPT='30:0x4000,45:0x4000'; battle FPS at 120-140 s)
#   chapter-1-1    Continue -> FMV -> Chapter 1-1 battle, which slows as enemy
#                  waves spawn (PAD_SCRIPT='18:0x4000,24:0x0008,30:0x4000,52:0x4000,60:0x0008';
#                  the Start at 60 s skips the 1-1 cutscene -- one press only, a
#                  second opens the pause menu;
#                  gameplay from ~62 s with the skip)
#   chapter-2-2    Continue -> "No Turning Back" -> the 2-2 vista (Nariko idle; stability
#                  and SPURS benchmark): PAD_SCRIPT='18:0x4000,24:0x0008,30:0x4000,52:0x4000'
#                  -- no Start at 60 s here: 2-2 has no cutscene and it pauses
param([string]$Name = "run", [int]$Seconds = 90, [int]$Every = 30, [hashtable]$Env = @{}, [switch]$Merged, [switch]$KeepSave,
      [string]$Save = "fresh-english", [string]$Build = "build", [int64]$Affinity = 0, [string]$Mimic = "", [string]$MimicSync = "")
# -Mimic <name>: replay a session played on the PC (run\mimic\<name>*, recorded
# by play.ps1): the player's inputs, frame by frame, from the save that session started from.
# No PAD_SCRIPT with it. scripts\mimic.ps1 lists the recordings.
# -MimicSync <rec flip>@<sec>: menus by PAD_SCRIPT (kept), the recording from
# <rec flip> on at <sec> (PAD_REPLAY_SYNC): a replay from boot goes out of step
# on the title screen, so sync at the cutscene skip into the level, e.g. the
# 1-1 fight: -Mimic 20261203-222044 -MimicSync 1140@59 with the chapter-1-1
# PAD_SCRIPT minus its Start at 60 s ('18:0x4000,24:0x0008,30:0x4000,52:0x4000').
$root = Split-Path $PSScriptRoot -Parent
# The Heavenly Sword disc dump (PS3_GAME, plus the dev_hdd0/1 dirs the port uses).
# Moved off G: 2026-11-30; HS_DISC overrides.
# The disc folder: $env:HS_DISC, else the first line of disc-path.txt at the repo root (not committed).
$disc = if ($env:HS_DISC) { $env:HS_DISC } elseif (Test-Path "$root\disc-path.txt") { (Get-Content "$root\disc-path.txt" -TotalCount 1).Trim() } else { throw "Set HS_DISC or write the disc folder into disc-path.txt" }
$env:PS3_VFS_ROOT = $disc
foreach ($k in $Env.Keys) { Set-Item "env:$k" $Env[$k] }
New-Item -ItemType Directory -Force "$root\run" | Out-Null
Set-Location "$root\run"
# The game autosaves as it plays; a save with progress makes the menu offer
# CONTINUE GAME and the scripted CROSS presses skip the new-game path, while
# no save at all adds a language prompt. Every run starts from a snapshot of
# the first save (English chosen, no progress) unless -KeepSave.
$saveDir = "$root\run\gamedata\dev_hdd0\home\00000001\savedata\BCUS98132-GAMEAUTOSAVE"
$fresh = "$root\run\saves-aside\$Save"
if ($Mimic) {
  $m = Get-ChildItem "$root\run\mimic" -Directory -ErrorAction SilentlyContinue |
       Where-Object { $_.Name -like "$Mimic*" } | Select-Object -First 1
  if (-not $m) { throw "no mimic recording $Mimic in run\mimic" }
  if (-not (Test-Path "$($m.FullName)\pad.txt")) { throw "$($m.FullName) has no pad.txt" }
  $env:PAD_REPLAY = "$($m.FullName)\pad.txt"
  if ($MimicSync) { $env:PAD_REPLAY_SYNC = $MimicSync } else { Remove-Item env:PAD_SCRIPT -ErrorAction SilentlyContinue }
  if (Test-Path "$($m.FullName)\save") { $fresh = "$($m.FullName)\save" }
  "mimic: replaying $($m.Name)"
}
if (-not $KeepSave -and -not (Test-Path $fresh)) { throw "no save snapshot $fresh" }
if (-not $KeepSave -and (Test-Path $fresh)) {
  if (Test-Path $saveDir) { Remove-Item -Recurse -Force $saveDir }
  Copy-Item -Recurse $fresh $saveDir
}
$exe = "$root\port\$Build\MyGameRecomp.exe"   # -Build build_vk: the Vulkan build
$elf = "$root\game\EBOOT.elf"
# -Affinity <mask>: the game (a child, it inherits the mask) on those CPUs only,
# e.g. to see how it behaves on a machine with fewer cores (set PS3_THREAD_PIN=0).
if ($Affinity) { (Get-Process -Id $PID).ProcessorAffinity = [IntPtr]$Affinity }
if ($Merged) {
  $env:PS3_STDIO_UNBUFFERED = "1"
  $cmdline = "/c `"`"$exe`" `"$elf`" `"$disc`" > `"$root\run\$Name.log`" 2>&1`""
  $p = Start-Process -FilePath cmd.exe -ArgumentList $cmdline -PassThru -WindowStyle Hidden
} else {
  $p = Start-Process -FilePath $exe -ArgumentList $elf, "`"$disc`"" `
       -RedirectStandardOutput "$Name.out" -RedirectStandardError "$Name.err" -PassThru
}
for ($t = $Every; $t -le $Seconds; $t += $Every) {
  while (((Get-Date) - $p.StartTime).TotalSeconds -lt $t -and -not $p.HasExited) { Start-Sleep -Milliseconds 250 }
  if ($p.HasExited) { break }
  & "$PSScriptRoot\shot.ps1" ("$root\run\$Name-{0:D3}.png" -f $t)
}
if (-not $p.HasExited) {
  # Only our own game: never one a person is playing (play.ps1). With -Merged $p is
  # the cmd.exe wrapper, so stop the game whose PARENT is that wrapper first
  # (stopping only cmd.exe left the game running headless -- six piled up once).
  Get-CimInstance Win32_Process -Filter "Name='MyGameRecomp.exe' AND ParentProcessId=$($p.Id)" -ErrorAction SilentlyContinue |
    ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
  Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
  "killed at ${Seconds}s"
} else { "exited code=$($p.ExitCode)" }
