# UI test: a camera that moves in its shot (docs/plans/world-and-3d-workspace.md, Step 9d).
#  - "Add a move" gives the shot's camera an end a third of the way nearer; the move is said in words; the Shots list shows an arrow
#  - Start / End choose which camera the fields edit: a lens set on the End is the end's, the start keeps its own
#  - the slider shows the camera along its move; the free view draws both ends
#  - No move makes it still; Ctrl+Z brings the move back
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_shot_move.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Move.attome'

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
    & "$bin\attome.exe" --json call character.create (Write-Params 'bench' @{ project = $proj; name = 'Bench'; kind = 'prop' }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Pier'
        place = @(@{ entry = 'Mio'; position = @(0, 0, 0); pose = 'sitting' }, @{ entry = 'Bench'; position = @(-0.05, 0, -0.1) }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Pier'; name = 'Wide'; prompt = 'Mio looks at the sea.'
        camera = @{ position = @(0, 1.3, 6); target = @(0, 0.8, 0); lens_mm = 35 } }) | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 180 -Script @(
    'wait 1200'
    'click @mode:Shot', 'wait 1500'
    'expect @button:shot_move_add'
    'absent @shot_moves:Pier/Wide'
    "shot $work\move_still.jpg"
    'click @button:shot_move_add', 'wait 1200'
    'expect @shot_move_words'
    'expect @shot_moves:Pier/Wide'
    'expect @button:shot_cam_end'
    "shot $work\move_end.jpg"                        # the camera view at the end: nearer
    'click @button:lens_85', 'wait 1000'             # the end's lens
    'click @button:shot_cam_start', 'wait 800'
    "shot $work\move_start.jpg"
    'click @field:shot_move_t@0.5,0.5', 'wait 600'   # half way
    "shot $work\move_half.jpg"
    'click @button:shot_view_free', 'wait 600'
    'key Home', 'wait 600'
    "shot $work\move_free.jpg"                       # both cameras drawn
    'click @button:shot_view_camera', 'wait 400'
    'click @button:shot_move_remove', 'wait 1000'
    'absent @shot_move_words'
    'expect @button:shot_move_add'
    'key Z ctrl', 'wait 1200'
    'expect @shot_move_words'
  )
  $failed = $run.Errors
  if (-not $failed) {
    $s = (Invoke-Attome $run --json call shot.get (Write-Params 'get' @{ project = $proj; shot = 'Wide' }) | ConvertFrom-Json).result
    if (-not $s.camera_end) { $failed = "Ctrl+Z did not bring the move back: $($s | ConvertTo-Json -Compress -Depth 4)" }
    elseif ([double]$s.camera_end.lens_mm -ne 85) { $failed = "the lens set on the End is not the end's: $($s.camera_end | ConvertTo-Json -Compress)" }
    elseif ([double]$s.camera.lens_mm -ne 35) { $failed = "the start's lens changed: $($s.camera | ConvertTo-Json -Compress)" }
    elseif ([math]::Abs([double]$s.camera_end.position[2] - 4.0) -gt 0.01) { $failed = "the end is not a third of the way nearer: $($s.camera_end | ConvertTo-Json -Compress)" }
    elseif ($s.move -notmatch 'pushes in') { $failed = "the move is not said as a push in: $($s.move)" }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: a move is added, its ends edited apart, played along, drawn in the free view, taken away and brought back (captures in $work)" -ForegroundColor Green
exit 0
