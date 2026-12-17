# UI test: paths through points (docs/plans/world-and-3d-workspace.md, Step 13d).
#  - World: a person with an end gets "Add a point on the way" (in the middle of the last leg); each point has its fields and a
#    remove button; the walk's line goes through the points, each marked with a cross; the action says the way round the table
#  - a point taken away goes; Ctrl+Z brings it back
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_person_path.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Path.attome'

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
    & "$bin\attome.exe" --json call character.create (Write-Params 'table' @{ project = $proj; name = 'Table'; kind = 'prop' }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Room'
        place = @(@{ entry = 'Mio'; position = @(-2, 0, 0.5); turn = 90; end = @{ position = @(2, 0, 0.5) } }, @{ entry = 'Table'; position = @(0, 0, 0.5) }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Room'; name = 'Wide'; prompt = 'A kitchen.'
        camera = @{ position = @(0, 1.4, 7); target = @(0, 0.9, 0); lens_mm = 28 } }) | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:World', 'wait 600'
    'click @outliner_scene:Room', 'wait 800'
    'click @outliner_placement:Mio', 'wait 800'
    'expect @button:place_add_via'
    'click @button:place_add_via', 'wait 1200'           # (0, 0, 0.5): through the table
    'expect @field:place_via:0'
    'click @button:place_add_via', 'wait 1200'           # (1, 0, 0.5)
    'expect @field:place_via:1'
    'dblclick @field:place_via:0@0.15,0.5', 'wait 300'
    'key A ctrl', 'type -1', 'key Enter', 'wait 1200'
    'dblclick @field:place_via:0@0.84,0.5', 'wait 300'
    'key A ctrl', 'type 1.8', 'key Enter', 'wait 1200'
    'dblclick @field:place_via:1@0.84,0.5', 'wait 300'
    'key A ctrl', 'type 1.8', 'key Enter', 'wait 1200'    # both points in front of the table, as the camera sees it
    'expect @place_action_words'
    'click @dock:Viewport', 'wait 300'
    'key Home', 'wait 600'
    "shot $work\world_path.jpg"                          # the line through two crosses, round the table
    'click @button:place_via_remove:1', 'wait 1200'
    'absent @field:place_via:1'
    "shot $work\world_one_point.jpg"
    'key Z ctrl', 'wait 1200'
    'expect @field:place_via:1'
  )
  $failed = $run.Errors
  if (-not $failed) {
    $scene = (Invoke-Attome $run --json call scene.get (Write-Params 'get' @{ project = $proj; scene = 'Room' }) | ConvertFrom-Json).result
    $mio = $scene.placements | Where-Object { $_.name -eq 'Mio' }
    $via = @($mio.end.via)
    $shot = (Invoke-Attome $run --json call shot.get (Write-Params 'wide' @{ project = $proj; shot = 'Wide' }) | ConvertFrom-Json).result
    if ($via.Count -ne 2) { $failed = "Ctrl+Z did not bring the second point back: $($mio.end | ConvertTo-Json -Compress -Depth 4)" }
    elseif ([math]::Abs([double]$via[0][0] + 1) -gt 0.01 -or [math]::Abs([double]$via[0][2] - 1.8) -gt 0.01) { $failed = "the first point was not typed in: $($via[0] -join ',')" }
    elseif ([math]::Abs([double]$via[1][2] - 1.8) -gt 0.01) { $failed = "the second point was not typed in: $($via[1] -join ',')" }
    elseif ($shot.action -notmatch 'in front of the table') { $failed = "the path is not said by the table: $($shot.action)" }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: points on the way are added, typed in, drawn, said, taken away and brought back (captures in $work)" -ForegroundColor Green
exit 0
