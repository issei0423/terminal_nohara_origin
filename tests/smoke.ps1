# Starts nterm.exe with a command, waits for it to exit and checks the final screen.
# usage: tests/smoke.ps1 -Expect TEXT1,TEXT2 -Cmd 'command line'
param([string[]]$Expect, [string]$Cmd)
$ErrorActionPreference = 'Stop'
$dump = Join-Path $PWD 'dump.txt'
Remove-Item $dump -ErrorAction SilentlyContinue
$env:NTERM_DUMP = $dump
$p = Start-Process -FilePath .\nterm.exe -ArgumentList "-g 80x12 -e $Cmd" -PassThru
if (-not $p.WaitForExit(60000)) { Stop-Process $p -Force; throw 'nterm did not exit within 60s' }
if (-not (Test-Path $dump)) { throw 'no screen dump was written' }
$screen = Get-Content $dump -Raw -Encoding utf8
Write-Host '----- screen -----'
Write-Host $screen
Write-Host '------------------'
foreach ($e in $Expect) {
  if (-not $screen.Contains($e)) { throw "expected text not on screen: $e" }
}
Write-Host 'smoke test passed'
