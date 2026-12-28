# Picture of the game window alone, half size, plus its title in a .txt beside it. The window is asked to draw itself
# (PrintWindow), so it need not be in front, nothing else on the screen gets into the picture, and whoever uses the PC keeps the focus.
#   -GamePid <id>: the window of that process (side-by-side runs). -Frame: with title bar and full size.
param([string]$out, [int]$GamePid = 0, [switch]$Frame)
Add-Type -AssemblyName System.Drawing
if (-not ("GameShot" -as [type])) {
Add-Type @"
using System; using System.Runtime.InteropServices; using System.Text;
public class GameShot {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  public static IntPtr Find(uint want) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, l) => { var sb = new StringBuilder(256); GetClassName(h, sb, 256);
      uint pid; GetWindowThreadProcessId(h, out pid);
      if ((want == 0 || pid == want) && IsWindowVisible(h) && sb.ToString().StartsWith("ps3recomp")) { found = h; return false; } return true; }, IntPtr.Zero);
    return found;
  }
}
"@
}
[GameShot]::SetProcessDPIAware() | Out-Null
$h = [GameShot]::Find([uint32]$GamePid)
if ($h -eq [IntPtr]::Zero) { "no game window"; return }
if ([GameShot]::IsIconic($h)) { "the game window is minimized: no picture"; return }
$r = New-Object GameShot+RECT
if ($Frame) { [GameShot]::GetWindowRect($h, [ref]$r) | Out-Null } else { [GameShot]::GetClientRect($h, [ref]$r) | Out-Null }
$w = $r.R - $r.L; $hh = $r.B - $r.T
$bmp = New-Object System.Drawing.Bitmap $w, $hh
$g = [System.Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
$ok = [GameShot]::PrintWindow($h, $dc, $(if ($Frame) { 2 } else { 3 })); $g.ReleaseHdc($dc)
if (-not $ok) { "PrintWindow failed"; return }
if (-not $Frame) { $bmp = New-Object System.Drawing.Bitmap $bmp, ([int]($w/2)), ([int]($hh/2)) }
$bmp.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
$sb = New-Object System.Text.StringBuilder 256
[GameShot]::GetWindowText($h, $sb, 256) | Out-Null
Set-Content -Path ([IO.Path]::ChangeExtension($out, ".txt")) -Value $sb.ToString()
