# UI test: stand-ins (docs/plans/world-and-3d-workspace.md, Step 5d).
#  - a person of the cast without a 3D model is drawn in the World viewport as a simple figure in their colours
#  - Properties has a Stand-in section: the height is typed, the hair and the top's length are picked from lists
#  - a placement in a scene has a Pose list; sitting is kept on the placement, and the figure sits in the viewport and in the
#    Shot workspace's views
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_stand_in.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'StandIn.attome'
Remove-Item $proj -Recurse -Force -ErrorAction SilentlyContinue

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
    $mio = (& "$bin\attome.exe" --json call character.create (Write-Params 'mio' @{ project = $proj; name = 'Mio'; description = 'a young woman in a red coat';
        stand_in = @{ colours = @{ top = '#a51c1a'; hair = '#3e281c' } } }) | ConvertFrom-Json).result.character
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Pier'; place = @(@{ entry = 'Mio'; position = @(0, 0, 0); turn = 20 }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Pier'; name = 'Wide' }) | Out-Null
    if (-not $mio) { Write-Host 'FAIL: the cast could not be set up' -ForegroundColor Red; exit 1 }
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 180 -Script @(
    'wait 1200'
    'click @mode:World', 'wait 600'
    'click @outliner:Mio', 'wait 1000'
    'expect @field:stand_in_height'                    # no model: the Stand-in section
    'expect @field:stand_in_colour_top'
    'inside @field:stand_in_colour_shoes'              # the five swatches fit the panel
    'click @dock:Viewport', 'wait 600'
    'key Home', 'wait 400'
    "shot $work\stand_in_lineup.jpg"
    'dblclick @field:stand_in_height', 'wait 300'
    'key A ctrl', 'type 1.55', 'key Enter', 'wait 1200'
    'click @field:stand_in_hair', 'wait 400'
    'click @stand_in_hair:long', 'wait 1200'
    'click @field:stand_in_top_length', 'wait 400'
    'click @stand_in_top_length:knee', 'wait 1200'
    "shot $work\stand_in_edited.jpg"
    'click @outliner_scene:Pier', 'wait 800'
    'click @outliner_placement:Mio', 'wait 800'
    'expect @field:place_pose'
    'click @field:place_pose', 'wait 400'
    'click @place_pose:sitting', 'wait 1500'
    'key Home', 'wait 400'
    "shot $work\stand_in_sitting.jpg"
    'click @mode:Shot', 'wait 1500'
    "shot $work\stand_in_shot.jpg"
  )
  $failed = $run.Errors
  if (-not $failed) {
    $s = (Invoke-Attome $run --json call character.get (Write-Params 'get_mio' @{ project = $proj; character = 'Mio' }) | ConvertFrom-Json).result.stand_in
    $scene = (Invoke-Attome $run --json call scene.get (Write-Params 'get_scene' @{ project = $proj; scene = 'Pier' }) | ConvertFrom-Json).result
    if (-not $s -or [math]::Abs([double]$s.height_m - 1.55) -gt 0.001) { $failed = "the height typed was not kept: $($s | ConvertTo-Json -Compress)" }
    elseif ($s.hair -ne 'long' -or $s.top_length -ne 'knee') { $failed = "the hair or the top's length was not kept: $($s | ConvertTo-Json -Compress)" }
    elseif ($s.colours.top -ne '#a51c1a') { $failed = "the top's colour given at the start was lost: $($s | ConvertTo-Json -Compress)" }
    elseif (@($scene.placements)[0].pose -ne 'sitting') { $failed = "the pose was not kept on the placement: $($scene | ConvertTo-Json -Compress -Depth 5)" }
    elseif (-not (Get-ChildItem (Join-Path $proj '.attome\stand_ins') -Filter 'sitting_*.glb' -ErrorAction SilentlyContinue)) { $failed = 'no sitting figure was written in .attome\stand_ins' }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: a person without a model stands in as a figure; its height, hair and top are set in Properties; a placement sits (captures in $work)" -ForegroundColor Green
exit 0
