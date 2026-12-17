# UI test: a first frame that keeps the room (docs/plans/world-and-3d-workspace.md, Step 14f).
#  - Shot: the guides show "What may change" (the areas) beside the colour and the depth, and the note that nothing is behind her
#  - the first frame shows what its checks found (the mock engine gives the guide back: it is all still the guide's grey)
#  - "Add a place to the scene" makes the room the scene's set: the note goes
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_shot_room.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Room.attome'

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
    & "$bin\attome.exe" --json call character.create (Write-Params 'mara' @{ project = $proj; name = 'Mara'; description = 'a woman in a red coat' }) | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'table' @{ project = $proj; name = 'Table'; kind = 'prop'; description = 'a wooden table' }) | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'kitchen' @{ project = $proj; name = 'Kitchen'; kind = 'location'; description = 'a kitchen' }) | Out-Null
    & "$bin\attome.exe" --json call character.update (Write-Params 'room' @{ project = $proj; character = 'Kitchen'; stand_in = @{ shape = 'room'; size_m = @(9, 2.8, 5) } }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Room'
        place = @(@{ entry = 'Mara'; position = @(1, 0, 0) }, @{ entry = 'Table'; position = @(-1, 0, 0) }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Room'; name = 'Wide'; prompt = 'A kitchen.'
        camera = @{ position = @(0, 1.6, 6); target = @(0, 1.0, 0); lens_mm = 28 } }) | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:Shot', 'wait 800'
    'click @shot:Room/Wide', 'wait 800'
    'click @button:shot_render_guides', 'wait 2500'
    'expect @shot_guide:colour'
    'expect @shot_guide:areas'
    'expect @shot_guides_warning'                        # nothing is behind Mara
    "shot $work\guides_bare.jpg"
    'click @field:shot_model', 'wait 400'
    'click @shot_model:attome-mock', 'wait 400'
    'click @button:shot_make_frame', 'wait 4000'
    'expect @shot_first_frame'
    'expect @shot_frame_problem'                         # the mock's frame is the guide: still grey
    "shot $work\frame_checks.jpg"
    'click @field:shot_add_place', 'wait 400'
    'click @shot_add_place:Kitchen', 'wait 2500'         # the room as the scene's set, the guides drawn again
    'absent @shot_guides_warning'
    "shot $work\guides_room.jpg"
  )
  $failed = $run.Errors
  if (-not $failed -and $run.ExitCode -ne 0) { $failed = "the editor ended with code $($run.ExitCode) before the script finished" }
  if (-not $failed) {
    $scene = (Invoke-Attome $run --json call scene.get (Write-Params 'get' @{ project = $proj; scene = 'Room' }) | ConvertFrom-Json).result
    $shot = (Invoke-Attome $run --json call shot.get (Write-Params 'wide' @{ project = $proj; shot = 'Wide' }) | ConvertFrom-Json).result
    if (-not $scene.set) { $failed = "the scene has no set after Add a place: $($scene | ConvertTo-Json -Compress -Depth 3)" }
    elseif (-not $shot.frame.checks) { $failed = "the first frame has no checks: $($shot.frame | ConvertTo-Json -Compress -Depth 4)" }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: the areas and the note in the guides, the first frame's checks, a place added from the Shot panel (captures in $work)" -ForegroundColor Green
exit 0
