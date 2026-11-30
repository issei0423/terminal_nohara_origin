# Checks the agents (係) tree in the left column, for a Claude Code log and for Codex rollouts.
# usage (from the repo root, after build.bat): powershell -File tests/agents.ps1 [-ShotDir DIR]
# It builds sample logs in a temp folder, points nterm at them (CLAUDE_CONFIG_DIR / CODEX_HOME), starts nterm with
# NTERM_DUMP_SIDE and appends lines to the logs while it runs: the dump must say 動いている, then 済み (or 失敗) within 3 s.
param([string]$ShotDir = '')
$ErrorActionPreference = 'Continue'
$exe = Join-Path $PWD 'nterm.exe'
if (-not (Test-Path $exe)) { throw 'build nterm.exe first' }
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class AW {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int hh, uint f);
}
'@
[AW]::SetProcessDPIAware() | Out-Null
$utf8 = New-Object Text.UTF8Encoding $false
$work = Join-Path ([IO.Path]::GetTempPath()) ('nterm-agents-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$dump = Join-Path $work 'side.txt'
New-Item -ItemType Directory -Path $work | Out-Null
if ($ShotDir) { New-Item -ItemType Directory -Force -Path $ShotDir | Out-Null }
$proj = Join-Path $work 'proj'
New-Item -ItemType Directory -Path $proj | Out-Null

function Iso { (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ') }
function Append($path, $obj) { [IO.File]::AppendAllText($path, ((ConvertTo-Json $obj -Compress -Depth 12) + "`n"), $utf8) }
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
function Fail($m) { throw $m }
function Shot($p, $name) {
  if (-not $ShotDir) { return }
  $p.Refresh(); $h = $p.MainWindowHandle
  [AW]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 3) | Out-Null
  Start-Sleep -Milliseconds 300
  $r = New-Object AW+RECT; [AW]::GetWindowRect($h, [ref]$r) | Out-Null
  $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $dc = $g.GetHdc(); [AW]::PrintWindow($h, $dc, 2) | Out-Null; $g.ReleaseHdc($dc)
  $bmp.Save((Join-Path $ShotDir $name), [System.Drawing.Imaging.ImageFormat]::Png)
  $g.Dispose(); $bmp.Dispose()
}
function Start-Nterm {
  Remove-Item $dump -ErrorAction SilentlyContinue
  $env:NTERM_DUMP_SIDE = $dump
  Start-Process -FilePath $exe -PassThru -WorkingDirectory $proj -ArgumentList '-g 100x30 -e cmd.exe /k'
}

# ---- Claude Code: ~/.claude/projects/<folder with every character but a-z A-Z 0-9 as '-'>/<session>.jsonl ----
$cfg = Join-Path $work 'claude'
$mapped = [regex]::Replace($proj, '[^a-zA-Z0-9]', '-')
$pdir = Join-Path $cfg "projects\$mapped"
New-Item -ItemType Directory -Path $pdir | Out-Null
$log = Join-Path $pdir 'sess.jsonl'
Append $log @{ type = 'assistant'; timestamp = (Iso); message = @{ content = @(@{ type = 'text'; text = 'sample session' }) } }
$env:CLAUDE_CONFIG_DIR = $cfg
$env:CODEX_HOME = Join-Path $work 'nocodex'
$p = Start-Nterm
try {
  $t = WaitDump { param($d) $d -match '(?m)^# agents claude 0' } 15
  if (-not $t) { Fail "the Claude log was not followed within 15 s`n$(Dump)" }
  if ($t -notmatch '(?m)^memo-log claude .*sess\.jsonl') { Fail "memo-log is not the sample log`n$t" }

  # an agent starts: 動いている
  Append $log @{ type = 'assistant'; timestamp = (Iso); message = @{ content = @(@{ type = 'tool_use'; id = 'toolu_TEST1'; name = 'Agent'; input = @{ subagent_type = 'thinker'; description = 'plan the work' } }) } }
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $t = WaitDump { param($d) $d -match '(?m)^agent 動いている thinker \S+ plan the work id=toolu_TEST1' } 3
  if (-not $t) { Fail "a started agent is not 動いている within 3 s`n$(Dump)" }
  Write-Host ("agent started, shown after {0:n1}s: ok" -f $sw.Elapsed.TotalSeconds)
  # a background launch result does not end it (toolUseResult.status = async_launched, as in a real log)
  Append $log @{ type = 'user'; timestamp = (Iso); message = @{ content = @(@{ type = 'tool_result'; tool_use_id = 'toolu_TEST1'; content = @(@{ type = 'text'; text = 'Async agent launched successfully.' }) }) }; toolUseResult = @{ isAsync = $true; status = 'async_launched'; agentId = 'a1' } }
  Start-Sleep -Milliseconds 1500
  if ((Dump) -notmatch '(?m)^agent 動いている thinker') { Fail 'async_launched ended the agent' }

  # its end arrives as a task-notification (queue-operation, as in a real log): 済み within 3 s
  $note = "<task-notification>`n<task-id>a1</task-id>`n<tool-use-id>toolu_TEST1</tool-use-id>`n<output-file>x</output-file>`n<status>completed</status>`n<summary>Agent finished</summary>`n</task-notification>"
  Append $log @{ type = 'queue-operation'; operation = 'enqueue'; timestamp = (Iso); sessionId = 's'; content = $note }
  $sw.Restart()
  $t = WaitDump { param($d) $d -match '(?m)^agent 済み thinker ' } 3
  if (-not $t) { Fail "the finished agent is not 済み within 3 s`n$(Dump)" }
  Write-Host ("agent finished, shown after {0:n1}s: ok" -f $sw.Elapsed.TotalSeconds)

  # a second agent keeps running while the first is done; a third fails
  Append $log @{ type = 'assistant'; timestamp = (Iso); message = @{ content = @(@{ type = 'tool_use'; id = 'toolu_TEST2'; name = 'Agent'; input = @{ subagent_type = 'executor'; description = 'T9 build the thing' } }, @{ type = 'tool_use'; id = 'toolu_TEST3'; name = 'Agent'; input = @{ subagent_type = 'verifier'; description = 'check the findings' } }) } }
  $t = WaitDump { param($d) $d -match '(?m)^agent 動いている executor ' -and $d -match '(?m)^agent 動いている verifier ' } 3
  if (-not $t) { Fail "two running agents are not shown`n$(Dump)" }
  Shot $p 'agents-running.png'
  $note3 = "<task-notification><tool-use-id>toolu_TEST3</tool-use-id><status>failed</status></task-notification>"
  Append $log @{ type = 'queue-operation'; operation = 'enqueue'; timestamp = (Iso); content = $note3 }
  $t = WaitDump { param($d) $d -match '(?m)^agent 失敗 verifier ' } 3
  if (-not $t) { Fail "a failed agent is not 失敗 within 3 s`n$(Dump)" }
  if ($t -notmatch '(?m)^agent 動いている executor ') { Fail 'the running agent changed state by itself' }
  # a foreground agent: its tool_result is its end
  Append $log @{ type = 'user'; timestamp = (Iso); message = @{ content = @(@{ type = 'tool_result'; tool_use_id = 'toolu_TEST2'; content = 'done' }) }; toolUseResult = @{ status = 'completed' } }
  $t = WaitDump { param($d) $d -match '(?m)^agent 済み executor ' } 3
  if (-not $t) { Fail "a foreground agent's result did not end it`n$(Dump)" }
  Shot $p 'agents-done.png'
  Write-Host 'Claude agents: ok'
} finally {
  if ($p -and -not $p.HasExited) { Stop-Process $p -Force }
}

# ---- Codex: sessions\YYYY\MM\DD\rollout-<time>-<thread id>.jsonl; a sub-agent's own rollout names the parent ----
$cx = Join-Path $work 'codex'
$now = Get-Date
$day = Join-Path $cx ('sessions\{0:yyyy}\{0:MM}\{0:dd}' -f $now)
New-Item -ItemType Directory -Path $day | Out-Null
$parentId = '019a0000-0000-7000-8000-00000000000a'
$childId = '019a0000-0000-7000-8000-00000000000b'
$stamp = '{0:yyyy-MM-ddTHH-mm-ss}' -f $now
$plog = Join-Path $day "rollout-$stamp-$parentId.jsonl"
$clog = Join-Path $day "rollout-$stamp-$childId.jsonl"
Append $plog @{ timestamp = (Iso); type = 'session_meta'; payload = @{ id = $parentId; cwd = $proj; originator = 'Codex Desktop'; source = 'vscode'; thread_source = 'user' } }
Append $plog @{ timestamp = (Iso); type = 'response_item'; payload = @{ type = 'message'; role = 'assistant'; content = @(@{ type = 'output_text'; text = 'parent session' }) } }
Start-Sleep -Milliseconds 1200  # the child is newer than the parent: the AI memo must still follow the parent
Append $clog @{ timestamp = (Iso); type = 'session_meta'; payload = @{ id = $childId; parent_thread_id = $parentId; cwd = $proj; originator = 'Codex Desktop'
  source = @{ subagent = @{ thread_spawn = @{ parent_thread_id = $parentId; depth = 1; agent_path = '/root/analyze_layout'; agent_nickname = 'Feynman'; agent_role = 'researcher' } } }
  thread_source = 'subagent'; agent_nickname = 'Feynman'; agent_role = 'researcher'; agent_path = '/root/analyze_layout' } }
Append $clog @{ timestamp = (Iso); type = 'event_msg'; payload = @{ type = 'task_started' } }
$env:CLAUDE_CONFIG_DIR = Join-Path $work 'noclaude'
$env:CODEX_HOME = $cx
$p = Start-Nterm
try {
  $t = WaitDump { param($d) $d -match '(?m)^agent 動いている researcher \S+ analyze_layout' } 15
  if (-not $t) { Fail "the Codex child is not 動いている within 15 s`n$(Dump)" }
  if ($t -notmatch '(?m)^# agents codex 1') { Fail "the root is not Codex with one agent`n$t" }
  if ($t -notmatch "(?m)^memo-log codex .*$parentId\.jsonl") { Fail "the AI memo moved onto the child session`n$t" }
  Write-Host 'Codex child running, memo stays on the parent: ok'
  Shot $p 'agents-codex-running.png'
  Append $clog @{ timestamp = (Iso); type = 'event_msg'; payload = @{ type = 'task_complete'; turn_id = 't'; last_agent_message = 'ok' } }
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $t = WaitDump { param($d) $d -match '(?m)^agent 済み researcher ' } 3
  if (-not $t) { Fail "the Codex child is not 済み within 3 s of task_complete`n$(Dump)" }
  Write-Host ("Codex child finished, shown after {0:n1}s: ok" -f $sw.Elapsed.TotalSeconds)
  if ($t -notmatch "(?m)^memo-log codex .*$parentId\.jsonl") { Fail 'the AI memo moved onto the child session after it finished' }
  Write-Host 'agents test passed'
} finally {
  if ($p -and -not $p.HasExited) { Stop-Process $p -Force }
  Remove-Item Env:NTERM_DUMP_SIDE, Env:CLAUDE_CONFIG_DIR, Env:CODEX_HOME -ErrorAction SilentlyContinue
  Start-Sleep -Milliseconds 300
  Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
