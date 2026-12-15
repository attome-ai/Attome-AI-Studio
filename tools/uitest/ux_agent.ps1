# UI test: the Agent panel (docs/plans/world-and-3d-workspace.md, Step 6).
#  - Ctrl+J opens it in the World workspace, under Properties; what is selected goes with the message as chips, and a chip's x leaves it out
#  - a message runs the agent program (here a stand-in .cmd that prints Claude Code's stream and makes two real edits with attome call);
#    its Tool calls are shown one line each and open to their parameters and answer
#  - "Undo this turn" (and Ctrl+Z) takes back both edits of the turn in one step
#  - Stop ends a turn that is still running
#  - the Shot and Edit workspaces have the panel too, with the same conversation
# Mock engine, virtual input only, no network and no account. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_agent.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Agent.attome'

function Write-Params($name, $object) {
  $path = Join-Path $work "$name.json"
  [IO.File]::WriteAllText($path, ($object | ConvertTo-Json -Compress -Depth 6), (New-Object Text.UTF8Encoding($false)))
  return $path
}

# The stand-in agent. Its first turn makes two edits through the daemon the editor uses (ATTOME_ENDPOINT and ATTOME_TASK come from the
# engine); every later turn waits, so that it can be stopped.
$bench = Write-Params 'add_bench' @{ project = $proj; name = 'Bench'; kind = 'prop' }
$lamp = Write-Params 'add_lamp' @{ project = $proj; name = 'Lamp'; kind = 'prop' }
$fake = Join-Path $work 'fake_agent.cmd'
$lines = @(
  '@echo off'
  'if exist "%~dp0turn1.done" goto slow'
  'echo done> "%~dp0turn1.done"'
  'echo {"type":"system","subtype":"init","session_id":"s-ui"}'
  'echo {"type":"assistant","message":{"content":[{"type":"text","text":"I will add a bench and a lamp."},{"type":"tool_use","id":"t1","name":"mcp__attome__character_create","input":{"name":"Bench","kind":"prop"}}]}}'
  "`"$bin\attome.exe`" --json call character.create `"$bench`" > `"%~dp0call1.txt`""
  'echo {"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"t1","content":[{"type":"text","text":"{\"name\":\"Bench\"}"}]}]}}'
  'echo {"type":"assistant","message":{"content":[{"type":"tool_use","id":"t2","name":"mcp__attome__character_create","input":{"name":"Lamp","kind":"prop"}}]}}'
  "`"$bin\attome.exe`" --json call character.create `"$lamp`" > `"%~dp0call2.txt`""
  'echo {"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"t2","content":[{"type":"text","text":"{\"name\":\"Lamp\"}"}]}]}}'
  'echo {"type":"assistant","message":{"content":[{"type":"text","text":"Done: Bench and Lamp are in the cast as props."}]}}'
  'echo {"type":"result","subtype":"success","is_error":false,"result":"Done.","num_turns":3,"session_id":"s-ui"}'
  'exit /b 0'
  ':slow'
  'echo {"type":"system","subtype":"init","session_id":"s-ui"}'
  'echo {"type":"assistant","message":{"content":[{"type":"text","text":"Thinking about it..."}]}}'
  'ping -n 60 127.0.0.1 >nul'
)
[IO.File]::WriteAllLines($fake, $lines, (New-Object Text.ASCIIEncoding))

$env:ATTOME_MOCK_ENGINE = '1'
$env:ATTOME_AGENT = $fake
try {
  $env:ATTOME_ENDPOINT = "\\.\pipe\attome-uitest-setup-$PID"
  try {
    & "$bin\attome.exe" new $proj --rate 24 --canvas 640x352 | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'mio' @{ project = $proj; name = 'Mio'; description = 'a young woman in a red coat' }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Pier'; place = @(@{ entry = 'Mio'; position = @(0, 0, 0) }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Pier'; name = 'Wide' }) | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 180 -Script @(
    'wait 1200'
    'click @mode:World', 'wait 600'
    'click @outliner:Mio', 'wait 800'
    'click @dock:Viewport', 'wait 300'
    'key J ctrl', 'wait 1200'
    'expect @field:agent_input'
    'expect @agent_chip:workspace'
    'expect @agent_chip:selected_cast_entry'
    'inside @button:agent_send'                        # the panel fits under Properties
    "shot $work\agent_open.jpg"
    'click @agent_chip:workspace', 'wait 400'          # leave the workspace out of this message
    'absent @agent_chip:workspace'
    'click @field:agent_input', 'wait 200'
    'type Add a bench and a lamp to the cast.'
    'key Enter', 'wait 5000'
    'expect @agent_tool:character.create'
    'expect @button:agent_undo'
    "shot $work\agent_answered.jpg"
    'click @agent_tool:character.create', 'wait 500'   # the call opens to its parameters and answer
    "shot $work\agent_tool_open.jpg"
    'click @button:agent_undo', 'wait 2000'
    'absent @button:agent_undo'
    "shot $work\agent_undone.jpg"
    'click @field:agent_input', 'wait 200'
    'type Think about it slowly.'
    'key Enter', 'wait 2500'
    'expect @button:agent_stop'
    'expect @agent:working'
    "shot $work\agent_running.jpg"
    'click @button:agent_stop', 'wait 2500'
    'absent @button:agent_stop'
    'expect @button:agent_send'
    "shot $work\agent_stopped.jpg"
    'click @mode:Shot', 'wait 1500'
    'expect @field:agent_input'
    'expect @agent_chip:selected_shot'
    "shot $work\agent_shot.jpg"
    'click @mode:Edit', 'wait 1500'
    'expect @field:agent_input'
    'expect @agent_chip:playhead'
    'inside @button:agent_send'
    "shot $work\agent_edit.jpg"
  )
  $failed = $run.Errors
  if (-not $failed) {
    $cast = @((Invoke-Attome $run --json call character.list (Write-Params 'list' @{ project = $proj }) | ConvertFrom-Json).result.cast | ForEach-Object { $_.name })
    $hist = (Invoke-Attome $run --json call history.list (Write-Params 'hist' @{ project = $proj }) | ConvertFrom-Json).result
    $agentEdits = @($hist.changesets | Where-Object { $_.task -like 'agent_*' })
    $file = Get-ChildItem (Join-Path $proj '.attome\agent') -Filter '*.jsonl' | Select-Object -First 1
    $events = if ($file) { @(Get-Content $file.FullName -Encoding UTF8 | ForEach-Object { $_ | ConvertFrom-Json }) } else { @() }
    $users = @($events | Where-Object { $_.kind -eq 'user' })
    $dones = @($events | Where-Object { $_.kind -eq 'done' })
    if ($agentEdits.Count -ne 2) { $failed = "the turn's two edits were not one task in the History: $($hist.changesets | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($cast -contains 'Bench' -or $cast -contains 'Lamp') { $failed = "Undo this turn did not take back both edits: the cast is $($cast -join ', ')" }
    elseif ($cast -notcontains 'Mio') { $failed = "Undo took back more than the turn: the cast is $($cast -join ', ')" }
    elseif ($users.Count -ne 2) { $failed = "two messages were expected in the conversation, there are $($users.Count)" }
    elseif (@($users[0].context) -contains 'Workspace: World') { $failed = "the chip taken off still went with the message: $($users[0].context -join ' | ')" }
    elseif (-not (@($users[0].context) | Where-Object { $_ -like 'Selected cast entry: Mio*' })) { $failed = "the selection did not go with the message: $($users[0].context -join ' | ')" }
    elseif ($dones.Count -ne 2 -or -not $dones[0].ok -or -not $dones[1].stopped) { $failed = "the turns did not end as expected: $($dones | ConvertTo-Json -Compress)" }
  }
  Stop-Daemon $run
} finally {
  Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue
  Remove-Item Env:\ATTOME_AGENT -ErrorAction SilentlyContinue
}

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: the Agent panel sends what is selected, shows the agent's Tool calls, undoes its turn in one step and stops it (captures in $work)" -ForegroundColor Green
exit 0
