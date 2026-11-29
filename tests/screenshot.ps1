# Opens nterm with the demo, adds a second tab, and captures the window to screenshot.png.
# The PNG is also printed as base64 between markers so it can be read from the CI log.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class W {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
}
'@
$demo = Join-Path $PWD 'tests\demo.ps1'
$p = Start-Process .\nterm.exe -PassThru -ArgumentList "-g 92x22 -e powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$demo`""
Start-Sleep 6
$p.Refresh()
$h = $p.MainWindowHandle
[W]::SetForegroundWindow($h) | Out-Null
$ws = New-Object -ComObject WScript.Shell
$ws.SendKeys('^+t'); Start-Sleep 4      # open a second tab
$ws.SendKeys('^{TAB}'); Start-Sleep 2   # back to the first one
$r = New-Object W+RECT
[W]::GetWindowRect($h, [ref]$r) | Out-Null
$bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
$bmp.Save((Join-Path $PWD 'screenshot.png'), [System.Drawing.Imaging.ImageFormat]::Png)
Stop-Process $p -Force
$b64 = [Convert]::ToBase64String([IO.File]::ReadAllBytes((Join-Path $PWD 'screenshot.png')))
Write-Host 'BEGIN-SCREENSHOT'
for ($i = 0; $i -lt $b64.Length; $i += 2000) { Write-Host $b64.Substring($i, [Math]::Min(2000, $b64.Length - $i)) }
Write-Host 'END-SCREENSHOT'
