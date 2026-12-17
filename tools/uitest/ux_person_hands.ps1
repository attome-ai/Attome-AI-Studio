# UI test: things in hand (docs/plans/world-and-3d-workspace.md, Step 13d).
#  - World: a person's "In the hand": Holds (a thing from the start), At the end (keeps it, puts it down, hands it to someone), Picks up
#    on the way (which takes away what they held: one thing at a time); the action says the give; the scene's slider shows the thing
#    going from her hand to his
#  - Ctrl+Z brings back what she held
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_person_hands.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Hands.attome'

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
    & "$bin\attome.exe" --json call character.create (Write-Params 'tomas' @{ project = $proj; name = 'Tomas'; description = 'a man in a grey coat' }) | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'bag' @{ project = $proj; name = 'Bag'; kind = 'prop'; description = 'a brown leather bag' }) | Out-Null
    & "$bin\attome.exe" --json call character.create (Write-Params 'cup' @{ project = $proj; name = 'Cup'; kind = 'prop'; description = 'a white mug' }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Hall'
        place = @(@{ entry = 'Mara'; position = @(-2, 0, 0); turn = 90 }, @{ entry = 'Tomas'; position = @(1, 0, 0); turn = -90 },
                  @{ entry = 'Bag'; position = @(-2, 0, 2) }, @{ entry = 'Cup'; position = @(-0.3, 0, 0.5) }) }) | Out-Null
    & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Hall'; name = 'Side'; prompt = 'A hall.'
        camera = @{ position = @(-0.5, 1.4, 6); target = @(-0.5, 0.9, 0); lens_mm = 35 } }) | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:World', 'wait 600'
    'click @outliner_scene:Hall', 'wait 800'
    'click @outliner_placement:Mara', 'wait 800'
    'expect @field:place_holds'
    'absent @field:place_take'                          # no end yet: nothing to pick up on the way
    'click @field:place_holds', 'wait 400'
    'click @place_holds_pick:Bag', 'wait 1200'
    'click @button:place_add_end', 'wait 1200'           # she walks 2 m to (0, 0, 0), a metre from Tomas
    'expect @field:place_leave'
    'click @field:place_leave', 'wait 400'
    'click @place_leave_pick:Tomas', 'wait 1200'
    'expect @place_action_words'
    "shot $work\hands_form.jpg"                          # Holds Bag, At the end: Hands it to Tomas, the words
    'key Escape', 'wait 600'
    'click @dock:Viewport', 'wait 300'
    'key Home', 'wait 600'
    "shot $work\world_start.jpg"                         # the bag in her hand
    'click @field:world_action_t@0.99,0.5', 'wait 800'
    "shot $work\world_end.jpg"                           # the bag in his hand
    'click @outliner_placement:Mara', 'wait 800'
    'click @field:place_take', 'wait 400'
    'click @place_take_pick:Cup', 'wait 1200'            # picks up the cup instead: the bag goes from her hand
    "shot $work\hands_cup.jpg"
    'key Z ctrl', 'wait 1200'
  )
  $failed = $run.Errors
  if (-not $failed) {
    $scene = (Invoke-Attome $run --json call scene.get (Write-Params 'get' @{ project = $proj; scene = 'Hall' }) | ConvertFrom-Json).result
    $mara = $scene.placements | Where-Object { $_.name -eq 'Mara' }
    $bag = ($scene.placements | Where-Object { $_.name -eq 'Bag' }).id
    $tomas = ($scene.placements | Where-Object { $_.name -eq 'Tomas' }).id
    $shot = (Invoke-Attome $run --json call shot.get (Write-Params 'side' @{ project = $proj; shot = 'Side' }) | ConvertFrom-Json).result
    if ($mara.holds -ne $bag) { $failed = "Ctrl+Z did not bring the bag back to her hand: $($mara | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($mara.end.take) { $failed = "the cup is still picked up after Ctrl+Z: $($mara.end | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($mara.end.leave.give -ne $tomas) { $failed = "she does not hand it to Tomas: $($mara.end | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($shot.action -notmatch 'hands the bag to Tomas') { $failed = "the give is not said: $($shot.action)" }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: a thing is held, handed over, played on the slider, swapped for one picked up, and brought back (captures in $work)" -ForegroundColor Green
exit 0
