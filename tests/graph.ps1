# Checks the graph tab (a table like VS Code's Git Graph): refs, live updates, clicks and the details band.
# usage (from the repo root, after build.bat): powershell -File tests/graph.ps1 [-ShotDir DIR]
#   -Repo PATH -ShotDir DIR   only open nterm in PATH and save three PNGs (graph, an opened row, a file's diff)
# It starts nterm.exe with NTERM_DUMP_SIDE, which makes nterm write what the graph tab shows to a text file each time it changes.
param([string]$Repo = '', [string]$ShotDir = '')
$ErrorActionPreference = 'Continue'
$exe = Join-Path $PWD 'nterm.exe'
if (-not (Test-Path $exe)) { throw 'build nterm.exe first' }
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class GW {
  [StructLayout(LayoutKind.Sequential)] public struct PT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref PT p);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, int d, IntPtr e);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, IntPtr e);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int hh, uint f);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
}
'@
[GW]::SetProcessDPIAware() | Out-Null

$work = Join-Path ([IO.Path]::GetTempPath()) ('nterm-graph-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$dump = Join-Path $work 'side.txt'
New-Item -ItemType Directory -Path $work | Out-Null
$shotsOnly = $Repo -ne ''
if ($ShotDir) { New-Item -ItemType Directory -Force -Path $ShotDir | Out-Null }

function G { & git -C $script:repo @args 2>&1 | Out-Null; if ($LASTEXITCODE -ne 0) { throw "git $args failed" } }
function GOut { (& git -C $script:repo @args 2>&1) -join "`n" }
function Fail($m) { throw $m }

if (-not $shotsOnly) {
  # a repository: main (m1 m2), feat/x (f1: featx.txt), other (o1: sub/dir/other.txt), a merge of other, the tag v1; and one uncommitted edit
  $repo = Join-Path $work 'repo'
  New-Item -ItemType Directory -Path $repo | Out-Null
  $env:GIT_AUTHOR_NAME = 'T Er'; $env:GIT_AUTHOR_EMAIL = 't@example.com'; $env:GIT_COMMITTER_NAME = 'T Er'; $env:GIT_COMMITTER_EMAIL = 't@example.com'
  G init -q -b main
  Set-Content -Path (Join-Path $repo 'a.txt') -Value 'one'
  G add -A; G commit -q -m 'm1 first'
  G checkout -q -b feat/x
  Set-Content -Path (Join-Path $repo 'featx.txt') -Value 'x'
  G add -A; G commit -q -m 'f1 on feat/x'
  G checkout -q main
  Set-Content -Path (Join-Path $repo 'a.txt') -Value 'two'
  G add -A; G commit -q -m 'm2 second'
  G tag v1
  G checkout -q -b other
  New-Item -ItemType Directory -Path (Join-Path $repo 'sub\dir') | Out-Null
  Set-Content -Path (Join-Path $repo 'sub\dir\other.txt') -Value 'o'
  G add -A; G commit -q -m 'o1 on other'
  G checkout -q main
  G merge -q --no-ff other -m 'merge other into main'
  Set-Content -Path (Join-Path $repo 'a.txt') -Value 'three (not committed)'
} else {
  $repo = $Repo
}
$env:NTERM_DUMP_SIDE = $dump

function Dump { try { [IO.File]::ReadAllText($dump, [Text.Encoding]::UTF8) } catch { '' } }
function WaitDump([scriptblock]$pred, [double]$sec) {
  $sw = [Diagnostics.Stopwatch]::StartNew()
  while ($sw.Elapsed.TotalSeconds -lt $sec) {
    $t = Dump
    if ($t -and (& $pred $t)) { return $t }
    Start-Sleep -Milliseconds 100
  }
  return $null
}

$p = Start-Process -FilePath $exe -PassThru -WorkingDirectory $repo -ArgumentList '-g 100x30 -e cmd.exe /k'
try {
  $t = WaitDump { param($d) $d -match '(?m)^# graph rows [1-9]' } 15
  if (-not $t) { Fail 'the graph was not written to NTERM_DUMP_SIDE within 15 s' }
  $p.Refresh()
  $h = $p.MainWindowHandle
  [GW]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 3) | Out-Null
  [GW]::SetForegroundWindow($h) | Out-Null

  function Click($cx, $cy) { # client coordinates
    [GW]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 3) | Out-Null  # topmost and in front, so the click lands on nterm
    [GW]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 200
    $pt = New-Object GW+PT; [GW]::ClientToScreen($h, [ref]$pt) | Out-Null
    [GW]::SetCursorPos($pt.X + [int]$cx, $pt.Y + [int]$cy) | Out-Null
    Start-Sleep -Milliseconds 250
    [GW]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero); Start-Sleep -Milliseconds 60; [GW]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
  }
  function Shot($name) {
    if (-not $ShotDir) { return }
    $r = New-Object GW+RECT; [GW]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $dc = $g.GetHdc(); [GW]::PrintWindow($h, $dc, 2) | Out-Null; $g.ReleaseHdc($dc)
    $bmp.Save((Join-Path $ShotDir $name), [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
  }
  function Geo($d) {
    $m = [regex]::Match($d, '(?m)^graph-rect (\d+) (\d+) (\d+) (\d+) rowh (\d+) scroll (-?\d+)')
    $tg = [regex]::Match($d, '(?m)^tab-graph (\d+) (\d+)')
    $rt = [regex]::Match($d, '(?m)^rows-top (-?\d+) ')
    @{ x = [int]$m.Groups[1].Value; w = [int]$m.Groups[3].Value; rowh = [int]$m.Groups[5].Value; tabx = [int]$tg.Groups[1].Value; taby = [int]$tg.Groups[2].Value; top = [int]$rt.Groups[1].Value }
  }
  # the rows as the dump lists them: "Uncommitted Changes (N)" first when present, then one line per commit
  function Rows($d) {
    $after = $d.Substring($d.IndexOf('# graph rows'))
    $rows = @()
    foreach ($l in ($after -split "`n")) {
      if ($l -match '^# (band|diff)') { break }
      if ($l -match '^Uncommitted Changes') { $rows += ,@{ hash = '*'; line = $l } }
      elseif ($l -match '^([0-9a-f]{40}) ') { $rows += ,@{ hash = $Matches[1]; line = $l } }
    }
    $rows
  }
  function ClickUntil($cx, $cy, [scriptblock]$pred, $what) {
    for ($i = 0; $i -lt 6; $i++) {
      Click $cx $cy
      $d = WaitDump $pred 2
      if ($d) { return $d }
    }
    Fail "no effect: $what"
  }

  # 1. what the dump says: branches, the tag, the hashes, the Uncommitted row
  if (-not $shotsOnly) {
    foreach ($needle in @('HEAD:main', 'local:feat/x', 'local:other', 'tag:v1')) {
      if (-not $t.Contains($needle)) { Fail "the graph has no $needle`n$t" }
    }
    foreach ($rev in @('main', 'feat/x', 'other', 'v1')) {
      $hash = (GOut rev-parse "$rev^{commit}").Trim()
      if (-not $t.Contains($hash)) { Fail "the graph has no hash of $rev ($hash)" }
    }
    if ($t -notmatch '(?m)^Uncommitted Changes \(1\)') { Fail "no 'Uncommitted Changes (1)' row`n$t" }
    if ($t -notmatch 'merge=1') { Fail 'the merge commit is not marked' }
    if ($t -notmatch 'date=\[\d{2} [A-Z][a-z]{2} \d{4} \d{2}:\d{2}\]') { Fail 'the Date is not in the Git Graph form (30 Nov 2026 14:50)' }
    Write-Host 'graph dump: ok'

    # 2. a new commit shows up within 3 s, with nothing clicked (the watcher on .git)
    Set-Content -Path (Join-Path $repo 'b.txt') -Value 'b'
    G add -A; G commit -q -m 'c3 while running'
    $c3 = (GOut rev-parse HEAD).Trim()
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $d = WaitDump { param($x) $x.Contains($c3) } 3
    if (-not $d) { Fail "the new commit $c3 did not appear within 3 s" }
    Write-Host ("new commit shown after {0:n1}s: ok" -f $sw.Elapsed.TotalSeconds)

    # 3. a branch with a '/' in its name moves (refs\heads\feat\x): redrawn within 3 s
    G branch -f feat/x HEAD
    $sw.Restart()
    $d = WaitDump { param($x) $x -match ("(?m)^$c3 .*local:feat/x") } 3
    if (-not $d) { Fail 'moving feat/x was not noticed within 3 s' }
    Write-Host ("feat/x moved, redrawn after {0:n1}s: ok" -f $sw.Elapsed.TotalSeconds)
    G tag v2
    $d = WaitDump { param($x) $x -match ("(?m)^$c3 .*tag:v2") } 3
    if (-not $d) { Fail 'a new tag was not noticed within 3 s' }
    Write-Host 'new tag: ok'
  }

  # 4. clicks: the graph tab, a row (the details band opens), a file (its diff), Esc
  $geo = Geo (Dump)
  $d = ClickUntil $geo.tabx $geo.taby { param($x) $x -match '(?m)^tab 2 ' } 'the Graph tab'
  Shot 'graph.png'
  $geo = Geo $d
  $rows = Rows $d
  if ($rows.Count -lt 3) { Fail 'too few rows' }
  $target = 1
  if (-not $shotsOnly) {
    $mergeHash = (GOut rev-parse 'HEAD~1^{commit}').Trim()   # the merge (c3 is on top of it)
    for ($i = 0; $i -lt $rows.Count; $i++) { if ($rows[$i].hash -eq $mergeHash) { $target = $i } }
  } else {
    $target = [Math]::Min(2, $rows.Count - 1)
  }
  $ry = $geo.top + $target * $geo.rowh + [int]($geo.rowh / 2)
  $hashT = $rows[$target].hash
  $d = ClickUntil ($geo.x + 160) $ry { param($x) $x -match "(?m)^selected $hashT" -and $x -match '(?m)^# files [1-9]' } 'opening a row'
  if ($d -notmatch '(?m)^Commit: ') { Fail "the band has no commit info`n$d" }
  foreach ($k in @('Parents: ', 'Author: ', 'Committer: ', 'Date: ')) { if (-not $d.Contains($k)) { Fail "the band lacks $k" } }
  Write-Host 'details band opened: ok'
  Shot 'band.png'

  # a file in the tree: its name is in the dump with the place to click
  $m = [regex]::Matches($d, '(?m)^tree\s+([AMDR]) (\S+) \+(-?\d+) -(-?\d+) at (\d+) (\d+) \((.*)\)$')
  if ($m.Count -lt 1) { Fail "no file in the band`n$d" }
  $f = $m[0]
  $fname = $f.Groups[7].Value
  $d = ClickUntil $f.Groups[5].Value $f.Groups[6].Value { param($x) $x -match '(?m)^diff-open 1 ' -and $x -match 'diff --git' } "a file's diff ($fname)"
  $shownName = Split-Path $fname -Leaf
  if (-not ($d.Substring($d.IndexOf('# diff text')).Contains($shownName))) { Fail "the diff does not name $shownName`n$d" }
  $screen = $d.Substring($d.IndexOf('# diff'), $d.IndexOf('# diff text') - $d.IndexOf('# diff'))
  if (-not $screen.Contains('diff --git')) { Fail "the diff area shows no diff`n$d" }
  Write-Host "file diff opened ($fname): ok"
  Shot 'diff.png'
  [GW]::keybd_event(0x1b, 0, 0, [IntPtr]::Zero); [GW]::keybd_event(0x1b, 0, 2, [IntPtr]::Zero)
  $d = WaitDump { param($x) $x -match '(?m)^diff-open 0' } 3
  if (-not $d) { Fail 'Esc did not close the diff' }
  Write-Host 'Esc closes the diff: ok'

  if (-not $shotsOnly) {
    # the Uncommitted Changes row: its files are the work tree's. Staging a change touches .git\index, which the watcher sees
    Set-Content -Path (Join-Path $repo 'a.txt') -Value 'four (not committed)'
    G add a.txt
    $d = WaitDump { param($x) $x -match '(?m)^Uncommitted Changes \(1\)' } 3
    if (-not $d) { Fail 'a staged change did not make an Uncommitted Changes row within 3 s' }
    $geo = Geo $d
    $d = ClickUntil ($geo.x + 160) ($geo.top + [int]($geo.rowh / 2)) { param($x) $x -match '(?m)^selected \*' -and $x -match '(?m)^# files [1-9]' } 'the Uncommitted Changes row'
    if (-not $d.Contains('a.txt')) { Fail "the uncommitted band does not list a.txt`n$d" }
    Write-Host 'Uncommitted Changes band: ok'
  }
  Write-Host 'graph test passed'
} finally {
  if ($p -and -not $p.HasExited) { Stop-Process $p -Force }
  Remove-Item Env:NTERM_DUMP_SIDE -ErrorAction SilentlyContinue
  if (-not $shotsOnly) { Start-Sleep -Milliseconds 300; Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue }
}
