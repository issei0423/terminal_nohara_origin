# Checks "nterm --open": the editor is laid over the main column, and the main terminal keeps running and comes back.
# usage (from the repo root, after build.bat): powershell -File tests/open.ps1
$ErrorActionPreference = 'Stop'
$exe = Join-Path $PWD 'nterm.exe'
if (-not (Test-Path $exe)) { throw 'build nterm.exe first' }

# 1. outside nterm there is nowhere to send the file: exit code 1
Remove-Item Env:NTERM_HWND -ErrorAction SilentlyContinue
$q = Start-Process -FilePath $exe -ArgumentList '--open README.md' -Wait -PassThru
if ($q.ExitCode -ne 1) { throw "nterm --open without NTERM_HWND should exit 1, got $($q.ExitCode)" }
Write-Host 'exit code 1 outside nterm: ok'

# 2. inside nterm: a stand-in editor prints OVERLAY_OK and its arguments, and stays for 2 seconds; the shell waits 6 seconds
$bash = (Get-Command bash.exe -ErrorAction SilentlyContinue).Source
if (-not $bash) { $bash = 'C:\Program Files\Git\bin\bash.exe' }
$dump = Join-Path ([IO.Path]::GetTempPath()) 'nterm-open-main.txt'
$dumpOpen = Join-Path ([IO.Path]::GetTempPath()) 'nterm-open-edp.txt'
Remove-Item $dump, $dumpOpen -ErrorAction SilentlyContinue
$env:NTERM_DUMP = $dump
$env:NTERM_DUMP_OPEN = $dumpOpen
# nterm adds `+LINE "path"` after the editor command, so the stand-in is a script that takes them as arguments
$stub = Join-Path ([IO.Path]::GetTempPath()) 'nterm-open-stub.ps1'
Set-Content -Path $stub -Encoding utf8 -Value 'Write-Host "OVERLAY_OK $args"; Start-Sleep 2'
$env:NTERM_EDITOR = "powershell -NoProfile -ExecutionPolicy Bypass -File `"$stub`""
$sw = [Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath $exe -PassThru -ArgumentList "-g 80x12 -e `"$bash`" -lc `"nterm --open README.md; sleep 6; echo MAIN_DONE`""
if (-not $p.WaitForExit(60000)) { Stop-Process $p -Force; throw 'nterm did not exit within 60s' }
Write-Host ("nterm ran for {0:n1}s" -f $sw.Elapsed.TotalSeconds)
if (-not (Test-Path $dumpOpen)) { throw 'no editor screen dump was written' }
if (-not (Test-Path $dump)) { throw 'no main screen dump was written' }
$ed = Get-Content $dumpOpen -Raw -Encoding utf8
$main = Get-Content $dump -Raw -Encoding utf8
Write-Host '----- editor screen -----'; Write-Host $ed
Write-Host '----- main screen -----'; Write-Host $main
Write-Host '-------------------------'
if (-not $ed.Contains('OVERLAY_OK')) { throw 'OVERLAY_OK is not on the editor screen' }
if (-not $ed.Contains('README.md')) { throw 'the editor was not given the full path of README.md' }
if (-not $main.Contains('MAIN_DONE')) { throw 'the main terminal did not run to the end (MAIN_DONE missing)' }
if ($main.Contains('OVERLAY_OK')) { throw 'the editor text leaked into the main screen' }
Write-Host 'open test passed'
