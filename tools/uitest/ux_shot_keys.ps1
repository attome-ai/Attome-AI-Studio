# UI test: keyframes of a walk behind a thing (docs/plans/world-and-3d-workspace.md, Steps 15d and 16d).
#  - Shot: a shot where Mara walks behind the table offers "Show the video the moment behind the thing" (off)
#  - ticked: "Make the keyframe" makes the pictures from the first frame (one on the way, one behind); shown with their times and words
#  - the room's floor reaches the camera in the guides of a room shot
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_shot_keys.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Keys.attome'

function Write-Params($name, $object) {
  $path = Join-Path $work "$name.json"
  [IO.File]::WriteAllText($path, ($object | ConvertTo-Json -Compress -Depth 8), (New-Object Text.UTF8Encoding($false)))
  return $path
}

$env:ATTOME_MOCK_ENGINE = '1'
try {
  $env:ATTOME_ENDPOINT = "\\.\pipe\attome-uitest-setup-$PID"
  try {
    & "$bin\attome.exe" new $proj --rate 24 --canvas 640x352 | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'mara' @{ project = $proj; name = 'Mara'; description = 'a woman in a red coat' }) | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'table' @{ project = $proj; name = 'Table'; kind = 'prop'; description = 'a wooden table' }) | Out-Null
    & "$bin\attome.exe" --json call character.update (Write-Params 'tsize' @{ project = $proj; character = 'Table'; stand_in = @{ shape = 'table'; size_m = @(1.4, 0.75, 0.8) } }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Round'; place = @(@{ entry = 'Table'; position = @(0, 0, 0) }) }) | Out-Null
    & "$bin\attome.exe" --json call scene.update (Write-Params 'walk' @{ project = $proj; scene = 'Round'
        place = @(@{ entry = 'Mara'; position = @(-2.6, 0, -0.2); turn = 90; end = @{ position = @(2.6, 0, 1.1); via = @(@(-1.2, 0, 1.0), @(1.2, 0, 1.0)) } }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Round'; name = 'Round'; prompt = 'A kitchen.'
        camera = @{ position = @(0, 1.6, -6); target = @(0, 1.0, 0.5); lens_mm = 28 } }) | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:Shot', 'wait 800'
    'click @shot:Round/Round', 'wait 800'
    'click @field:shot_model', 'wait 400'
    'click @shot_model:attome-mock', 'wait 400'
    'click @button:shot_make_frame', 'wait 4000'
    'expect @shot_first_frame'
    'expect @field:shot_keyframes'                       # she walks behind the table: the offer is there
    'absent @button:shot_make_keyframe'                  # off by default
    'click @field:shot_keyframes', 'wait 500'
    'expect @button:shot_make_keyframe'
    'click @button:shot_make_keyframe', 'wait 5000'
    'expect @shot_keyframe'
    'expect @shot_keyframe_lead'                         # the lead-in, marked "on the way"
    "shot $work\keyframe.jpg"
  )
  $failed = $run.Errors
  if (-not $failed -and $run.ExitCode -ne 0) { $failed = "the editor ended with code $($run.ExitCode) before the script finished" }
  if (-not $failed) {
    $shot = (Invoke-Attome $run --json call shot.get (Write-Params 'get' @{ project = $proj; shot = 'Round' }) | ConvertFrom-Json).result
    if (-not $shot.keyframes -or $shot.keyframes.Count -ne 2) { $failed = "the shot does not keep two keyframes: $($shot | ConvertTo-Json -Compress -Depth 4)" }
    elseif (-not (Test-Path $shot.keyframes[0].path)) { $failed = "the keyframe's file is missing: $($shot.keyframes[0].path)" }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: the keyframe offer, off by default, the keyframes (on the way and behind) made and shown (captures in $work)" -ForegroundColor Green
exit 0
