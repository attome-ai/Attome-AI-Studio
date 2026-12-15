# UI test: people who move in a shot (docs/plans/world-and-3d-workspace.md, Step 10d).
#  - World: a person placed gets "Add where they go" (an end 2 m ahead); Start / End choose which end the fields edit; the end is
#    drawn faint with a line on the ground; the action is said in words; the scene's slider plays it
#  - a pose set on the End is the end's, the start keeps its own
#  - Shot: the shot's part of the action in words, the arrow in the Shots list, the span fields; the slider moves the people
#  - Generate the scene offers to split the walk over the shots (on), says the repeat when it is off, and splits it
#  - "Stays here" takes the walk away; Ctrl+Z brings it back
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_person_move.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Walk.attome'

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
        place = @(@{ entry = 'Mio'; position = @(-2, 0, 0.5); turn = 90 }, @{ entry = 'Bench'; position = @(0.5, 0, 0) }) }) | Out-Null
    foreach ($s in @(@{ name = 'Wide'; camera = @{ position = @(-0.5, 1.4, 7); target = @(-0.5, 0.9, 0); lens_mm = 28 } },
                     @{ name = 'Side'; camera = @{ position = @(4, 1.3, 3); target = @(0, 0.9, 0); lens_mm = 35 } })) {
      & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Pier'; name = $s.name; prompt = 'Dusk on the pier.'; camera = $s.camera }) | Out-Null
    }
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:World', 'wait 600'
    'click @outliner_scene:Pier', 'wait 800'
    'click @outliner_placement:Mio', 'wait 800'
    'expect @button:place_add_end'
    'click @button:place_add_end', 'wait 1200'
    'expect @button:place_end'
    'expect @place_action_words'
    'dblclick @field:place_position@0.15,0.5', 'wait 300'
    'key A ctrl', 'type 0.5', 'key Enter', 'wait 1200'   # the end's x: by the bench
    'click @field:place_pose', 'wait 400'
    'click @place_pose:sitting', 'wait 1200'                                                        # the end's pose
    'click @dock:Viewport', 'wait 300'
    'key Home', 'wait 600'
    "shot $work\world_end.jpg"                       # her at the end, sitting; faint at the start; a line between
    'click @button:place_start', 'wait 600'
    "shot $work\world_start.jpg"
    'key Escape', 'wait 600'                         # nothing selected: the scene form with its action slider
    'expect @field:world_action_t'
    'click @field:world_action_t@0.5,0.5', 'wait 600'
    "shot $work\world_half.jpg"
    'click @mode:Shot', 'wait 1500'
    'expect @shot_moves:Pier/Wide'
    'expect @shot_action_words'
    'expect @field:shot_span'
    'click @field:shot_move_t@0.99,0.5', 'wait 600'
    "shot $work\shot_end.jpg"                        # the camera view at the shot's end: she sits on the bench
    'click @button:scene_generate:Pier', 'wait 1200'
    'expect @scene_generate:split'                   # the two shots repeat the walk: the split is offered, on
    'absent @scene_generate:cut_repeat'
    "shot $work\scene_ask.jpg"
    'click @scene_generate:split', 'wait 1000'       # off: the repeat is said
    'expect @scene_generate:cut_repeat'
    "shot $work\scene_ask_repeat.jpg"
    'click @scene_generate:split', 'wait 1000'       # on again, and made: each shot its part
    'click @button:scene_generate_go', 'wait 6000'
    'click @mode:World', 'wait 800'
    'click @outliner_placement:Mio', 'wait 800'
    'click @button:place_remove_end', 'wait 1000'
    'expect @button:place_add_end'
    'key Z ctrl', 'wait 1200'
    'expect @button:place_start'
  )
  $failed = $run.Errors
  if (-not $failed) {
    $scene = (Invoke-Attome $run --json call scene.get (Write-Params 'get' @{ project = $proj; scene = 'Pier' }) | ConvertFrom-Json).result
    $mio = $scene.placements | Where-Object { $_.name -eq 'Mio' }
    if (-not $mio.end) { $failed = "Ctrl+Z did not bring the walk back: $($mio | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($mio.end.pose -ne 'sitting') { $failed = "the pose set on the End is not the end's: $($mio.end | ConvertTo-Json -Compress)" }
    elseif ($mio.pose -ne 'standing') { $failed = "the start's pose changed: $($mio | ConvertTo-Json -Compress -Depth 4)" }
    elseif ([math]::Abs([double]$mio.end.position[0] - 0.5) -gt 0.01) { $failed = "the end's x was not typed in: $($mio.end | ConvertTo-Json -Compress)" }
    else {
      $shot = (Invoke-Attome $run --json call shot.get (Write-Params 'shot' @{ project = $proj; shot = 'Wide' }) | ConvertFrom-Json).result
      $side = (Invoke-Attome $run --json call shot.get (Write-Params 'side' @{ project = $proj; shot = 'Side' }) | ConvertFrom-Json).result
      if ($shot.action -notmatch 'Mio walks .*towards the bench') { $failed = "the wide's half of the action is not said: $($shot.action)" }
      elseif (-not $side.span -or [double]$side.span[0] -ne 0.5 -or [double]$side.span[1] -ne 1) { $failed = "the scene was not split: Side's span is $($side.span -join ',')" }
      elseif ($side.action -notmatch 'sits down') { $failed = "the side's half of the action is not said: $($side.action)" }
    }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: a person's walk is added, its end edited apart, drawn faint, played, said in the shot, flagged as a repeat, taken away and brought back (captures in $work)" -ForegroundColor Green
exit 0
