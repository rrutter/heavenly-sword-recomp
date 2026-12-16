# Screenshot just the game window (title starts "ps3recomp"), scaled to half size.
param([string]$out)
Add-Type -AssemblyName System.Drawing
if (-not ("W2" -as [type])) {
Add-Type @"
using System; using System.Runtime.InteropServices; using System.Text;
public class W2 {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [StructLayout(LayoutKind.Sequential)] public struct PT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref PT p);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
  public static IntPtr Find(string prefix) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, l) => { var sb = new StringBuilder(256); GetWindowText(h, sb, 256);
      if (IsWindowVisible(h) && sb.ToString().StartsWith(prefix)) { found = h; return false; } return true; }, IntPtr.Zero);
    return found;
  }
}
"@
}
$h = [W2]::Find("ps3recomp")
if ($h -eq [IntPtr]::Zero) { "no game window"; return }
[W2]::ShowWindow($h, 9) | Out-Null; [W2]::SetForegroundWindow($h) | Out-Null; Start-Sleep -Milliseconds 300
$r = New-Object W2+RECT; [W2]::GetClientRect($h, [ref]$r) | Out-Null
$p = New-Object W2+PT; [W2]::ClientToScreen($h, [ref]$p) | Out-Null
$w = $r.R - $r.L; $hh = $r.B - $r.T
$bmp = New-Object System.Drawing.Bitmap $w, $hh
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($p.X, $p.Y, 0, 0, (New-Object System.Drawing.Size $w, $hh))
$small = New-Object System.Drawing.Bitmap $bmp, ([int]($w/2)), ([int]($hh/2))
$small.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
# The title bar carries live FPS and draws/frame; keep it next to the image.
$sb = New-Object System.Text.StringBuilder 256
[W2]::GetWindowText($h, $sb, 256) | Out-Null
Set-Content -Path ([IO.Path]::ChangeExtension($out, ".txt")) -Value $sb.ToString()
