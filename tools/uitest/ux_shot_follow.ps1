# UI test: a camera that follows someone (docs/plans/world-and-3d-workspace.md, Step 12d).
#  - Shot: Follow (Nobody, or a tick for each person placed) makes the camera go with Mio's walk; the follow in words
#  - the slider plays it in the camera view (she stays in the frame); the free view draws the camera's path
#  - "Stays and turns" makes it a pan; a follow takes a camera end away
#  - Follow: Nobody takes it away; Ctrl+Z brings it back
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_shot_follow.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Follow.attome'

function Write-Params($name, $object) {
  $path = Join-Path $work "$name.json"
  [IO.File]::WriteAllText($path, ($object | ConvertTo-Json -Compress -Depth 6), (New-Object Text.UTF8Encoding($false)))
  return $path
}

$env:ATTOME_MOCK_ENGINE = '1'
try {
  $env:ATTOME_ENDPOINT = "\\.\pipe\attome-uitest-setup-$PID"
  try {
    & "$bin\attome.exe" new $proj --rate 24 --canvas 640x352 | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'mio' @{ project = $proj; name = 'Mio'; description = 'a woman in a red coat' }) | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'lamp' @{ project = $proj; name = 'Lamp post'; kind = 'prop' }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Pier'
        place = @(@{ entry = 'Mio'; position = @(-2.75, 0, 0); turn = 90; end = @{ position = @(2.75, 0, 0) } }, @{ entry = 'Lamp post'; position = @(-3.4, 0, -1.3) }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Pier'; name = 'Alongside'; prompt = 'Dusk on the pier.'
        camera = @{ position = @(-2.75, 1.5, 3.2); target = @(-2.75, 1.2, 0); lens_mm = 35 }; camera_end = @{ position = @(-2.75, 1.5, 2.2) } }) | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:Shot', 'wait 1500'
    'expect @shot_follow'
    'expect @shot_move_words'                        # it has a camera end to start with
    'click @shot_follow', 'wait 600'
    'click @shot_follow_pick:Mio', 'wait 1500'       # follow her: the end goes
    'click @shot_follow', 'wait 600'                 # the list stays open for more ticks: close it
    'expect @shot_follow_words'
    'absent @shot_move_words'
    'expect @button:shot_follow_turn'
    "shot $work\shot_follow.jpg"
    'click @field:shot_move_t@0.99,0.5', 'wait 800'  # the camera view at the end: she is still in the middle, the lamp gone by
    "shot $work\shot_follow_end.jpg"
    'click @button:shot_view_free', 'wait 600'
    'key Home', 'wait 600'
    "shot $work\shot_follow_free.jpg"                # the camera's path along the walk
    'click @button:shot_view_camera', 'wait 600'
    'click @button:shot_follow_turn', 'wait 1200'    # a pan from where it stands
    "shot $work\shot_follow_turn.jpg"
    'click @shot_follow', 'wait 600'
    'click @shot_follow_pick:Mio', 'wait 1500'       # untick her: nobody
    'click @shot_follow', 'wait 600'
    'absent @shot_follow_words'
    'key Z ctrl', 'wait 1500'
    'expect @shot_follow_words'
  )
  $failed = $run.Errors
  if (-not $failed) {
    $shot = (Invoke-Attome $run --json call shot.get (Write-Params 'get' @{ project = $proj; shot = 'Alongside' }) | ConvertFrom-Json).result
    if (-not $shot.follow) { $failed = "Ctrl+Z did not bring the follow back: $($shot | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($shot.follow.how -ne 'turn') { $failed = "Stays and turns was not kept: $($shot.follow | ConvertTo-Json -Compress)" }
    elseif ($shot.camera_end) { $failed = "the follow did not take the camera end away: $($shot | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($shot.move -notmatch 'pans to follow Mio') { $failed = "the follow is not said: $($shot.move)" }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: the camera follows a walk, said in words, played, drawn, turned into a pan, taken away and brought back (captures in $work)" -ForegroundColor Green
exit 0
