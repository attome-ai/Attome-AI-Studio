# UI test: "Generate the scene" (docs/plans/world-and-3d-workspace.md, Step 8c).
#  - a scene's Properties in World have "Generate the scene"; it asks first, with the shots in order and what may look wrong at the cuts
#    (here a jump: two cameras almost the same)
#  - Cancel makes nothing; Generate makes every shot (a job: its progress shows where the button was), and the clips are in the
#    timeline one after another in the scene's order
#  - the Shots list of the Shot workspace has the button too
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_scene_generate.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Scene.attome'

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
    & "$bin\attome.exe" --json call character.create (Write-Params 'bench' @{ project = $proj; name = 'Bench'; kind = 'prop'; description = 'a wooden bench' }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Pier'
        place = @(@{ entry = 'Mio'; position = @(0, 0, 0); pose = 'sitting' }, @{ entry = 'Bench'; position = @(-0.05, 0, -0.1) }) }) | Out-Null
    $shots = @(
      @{ name = 'Wide'; camera = @{ position = @(0, 1.4, 6); target = @(0, 0.8, 0); lens_mm = 35 }; prompt = 'Mio looks at the sea.' },
      @{ name = 'Wide again'; camera = @{ position = @(0.1, 1.4, 6); target = @(0, 0.8, 0); lens_mm = 38 }; prompt = 'Mio smiles.' },
      @{ name = 'Close'; camera = @{ position = @(1.2, 1.2, 2); target = @(0, 1.1, 0); lens_mm = 85 }; prompt = 'Mio closes her eyes.' })
    foreach ($s in $shots) {
      & "$bin\attome.exe" --json call shot.create (Write-Params "shot_$($s.name)" @{ project = $proj; scene = 'Pier'; name = $s.name; camera = $s.camera; prompt = $s.prompt }) | Out-Null
    }
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:World', 'wait 600'
    'click @outliner_scene:Pier', 'wait 1000'
    'expect @button:scene_generate'
    'click @button:scene_generate', 'wait 1200'
    'expect @button:scene_generate_go'
    'expect @scene_generate:cut_jump'                # "Wide" to "Wide again": almost the same camera
    "shot $work\scene_ask.jpg"
    'click @button:scene_generate_cancel', 'wait 600'
    'absent @button:scene_generate_go'
    'click @mode:Shot', 'wait 1500'
    'click @field:shot_model', 'wait 400'           # the mock engine's model, not a real one this computer may have
    'click @shot_model:attome-mock', 'wait 400'
    'expect @button:scene_generate:Pier'
    "shot $work\scene_shots.jpg"
    'click @button:scene_generate:Pier', 'wait 1200'
    'click @button:scene_generate_go', 'wait 400'
    'expect @scene_generate:working'
    "shot $work\scene_working.jpg"
    'wait 12000'
    'absent @scene_generate:working'
    "shot $work\scene_done.jpg"
    'click @mode:Edit', 'wait 1500'
    "shot $work\scene_timeline.jpg"
  )
  $failed = $run.Errors
  if (-not $failed) {
    $end = 0.0
    foreach ($name in 'Wide', 'Wide again', 'Close') {
      $s = (Invoke-Attome $run --json call shot.get (Write-Params "get_$name" @{ project = $proj; shot = $name }) | ConvertFrom-Json).result
      if (-not $s.clip) { $failed = "the shot $name has no clip"; break }
      if (-not $s.frame) { $failed = "the shot $name has no first frame"; break }
      $clip = Get-Object $run $s.clip
      $in = ConvertFrom-Rational $clip.timing.record_in
      if ([math]::Abs($in - $end) -gt 0.001) { $failed = "the clip of $name starts at $in, not at $end (after the shot before)"; break }
      if (-not $clip.media_ref.takes -or @($clip.media_ref.takes.PSObject.Properties).Count -lt 1) { $failed = "the clip of $name has no Take"; break }
      $end = $in + (ConvertFrom-Rational $clip.timing.duration)
    }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: Generate the scene asks with the shots and the cuts, makes every shot in order and lays them one after another (captures in $work)" -ForegroundColor Green
exit 0
