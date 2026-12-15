# UI test: stand-ins for things and places (docs/plans/world-and-3d-workspace.md, Step 7d).
#  - a prop without a 3D model is drawn in the World viewport as a simple shape guessed from its name (a Bench is a bench)
#  - Properties has a Stand-in section for it: the shape is picked from a list, the width typed in metres
#  - a location without a model, set as a scene's set, is drawn round the scene (a Kitchen is a room: floor and walls), and its colours are
#    the room's
#  - the Shot workspace's view draws both
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_stand_in_props.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Props.attome'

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
    & "$bin\attome.exe" --json call character.create (Write-Params 'mio' @{ project = $proj; name = 'Mio'; stand_in = @{ colours = @{ top = '#a51c1a' } } }) | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'bench' @{ project = $proj; name = 'Bench'; kind = 'prop'; description = 'a wooden park bench' }) | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'kitchen' @{ project = $proj; name = 'Kitchen'; kind = 'location' }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Home'; set = 'Kitchen'
        place = @(@{ entry = 'Mio'; position = @(0.6, 0, 0); pose = 'sitting' }, @{ entry = 'Bench'; position = @(0.5, 0, -0.1) }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Home'; name = 'Wide'; camera = @{ position = @(0.5, 1.5, 5.5); target = @(0, 0.8, 0); lens_mm = 28 } }) | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 180 -Script @(
    'wait 1200'
    'click @mode:World', 'wait 600'
    'click @outliner:Bench', 'wait 1000'
    'expect @field:stand_in_shape'
    'expect @field:stand_in_width'
    'expect @field:stand_in_colour_colour'
    'absent @field:stand_in_hair'                     # not the person's form
    'click @dock:Viewport', 'wait 400'
    'key Home', 'wait 400'
    "shot $work\props_lineup.jpg"
    'click @field:stand_in_shape', 'wait 400'
    'click @stand_in_shape:table', 'wait 1200'
    'dblclick @field:stand_in_width', 'wait 300'
    'key A ctrl', 'type 2.2', 'key Enter', 'wait 1200'
    "shot $work\props_table.jpg"
    'click @outliner:Kitchen', 'wait 1000'
    'expect @field:stand_in_colour_walls'
    'expect @field:stand_in_colour_floor'
    'click @dock:Viewport', 'wait 400'
    'key Home', 'wait 600'
    "shot $work\props_place_lineup.jpg"         # the room selected in the lineup: drawn round the line
    'click @outliner_scene:Home', 'wait 1000'
    'click @dock:Viewport', 'wait 400'
    'key Home', 'wait 600'
    "shot $work\props_scene.jpg"
    'click @mode:Shot', 'wait 2000'
    "shot $work\props_shot.jpg"
  )
  $failed = $run.Errors
  if (-not $failed) {
    $s = (Invoke-Attome $run --json call character.get (Write-Params 'get_bench' @{ project = $proj; character = 'Bench' }) | ConvertFrom-Json).result.stand_in
    if ($s.shape -ne 'table') { $failed = "the shape picked was not kept: $($s | ConvertTo-Json -Compress)" }
    elseif ([math]::Abs([double]$s.size_m[0] - 2.2) -gt 0.001) { $failed = "the width typed was not kept: $($s | ConvertTo-Json -Compress)" }
    elseif ([math]::Abs([double]$s.size_m[1] - 0.75) -gt 0.001) { $failed = "the table did not take a table's height: $($s | ConvertTo-Json -Compress)" }
    elseif ($s.colour -ne '#8b5a2b') { $failed = "the colour guessed from the words was lost: $($s | ConvertTo-Json -Compress)" }
    elseif (-not (Get-ChildItem (Join-Path $proj '.attome\stand_ins') -Filter 'place_room_*.glb' -ErrorAction SilentlyContinue)) { $failed = 'no room was written in .attome\stand_ins' }
    elseif (-not (Get-ChildItem (Join-Path $proj '.attome\stand_ins') -Filter 'thing_table_*.glb' -ErrorAction SilentlyContinue)) { $failed = 'no table was written in .attome\stand_ins' }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: a prop without a model stands in as its shape, changed in Properties; a room is drawn round its scene (captures in $work)" -ForegroundColor Green
exit 0
