# UI test: people who talk (docs/plans/world-and-3d-workspace.md, Step 11d).
#  - World, the scene form: Add a line (said by the first person), its words and tone typed in; a second line goes to the other person
#  - a thin line on the ground between the two who talk
#  - Shot: the scene's lines ticked in a shot; who speaks to whom in words, the warnings (no voice sample) and the length from the lines
#  - a shot whose camera crosses the line from the shot before: the line on the ground turns amber, and Generate the scene says the cut
#    and offers to share the lines over the shots
#  - a line taken away; Ctrl+Z brings it back
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_shot_lines.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Talk.attome'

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
    & "$bin\attome.exe" --json call character.create (Write-Params 'ren' @{ project = $proj; name = 'Ren'; description = 'a man in a grey jacket' }) | Out-Null
    & "$bin\attome.exe" --json call scene.create (Write-Params 'scene' @{ project = $proj; name = 'Pier'
        place = @(@{ entry = 'Mio'; position = @(-0.8, 0, 0); turn = 90 }, @{ entry = 'Ren'; position = @(0.8, 0, 0); turn = -90 }) }) | Out-Null
    foreach ($s in @(@{ name = 'Two'; camera = @{ position = @(0, 1.5, 3.6); target = @(0, 1.3, 0); lens_mm = 35 } },
                     @{ name = 'Across'; camera = @{ position = @(-2.4, 1.6, -1.1); target = @(0.8, 1.45, 0); lens_mm = 40 } })) {
      & "$bin\attome.exe" --json call shot.create (Write-Params 'shot' @{ project = $proj; scene = 'Pier'; name = $s.name; prompt = 'Dusk on the pier.'; camera = $s.camera }) | Out-Null
    }
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:World', 'wait 600'
    'click @outliner_scene:Pier', 'wait 800'
    'expect @button:line_add'
    'click @button:line_add', 'wait 1000'
    'expect @field:line_text:0'
    'click @field:line_text:0', 'wait 300'
    'key A ctrl', 'type You came back.', 'key Enter', 'wait 1000'
    'click @field:line_tone:0', 'wait 300'
    'type quiet', 'key Enter', 'wait 1000'
    'click @button:line_add', 'wait 1000'                  # the second line: said by the other one
    'click @field:line_text:1', 'wait 300'
    'key A ctrl', 'type I said I would.', 'key Enter', 'wait 1000'
    'click @dock:Viewport', 'wait 300'
    'key Home', 'wait 600'
    "shot $work\world_lines.jpg"                           # the lines in the form, a thin line between the two on the ground
    'click @mode:Shot', 'wait 1500'
    'click @shot:Pier/Two', 'wait 800'
    'expect @shot_line:1'
    'click @shot_line:0', 'wait 1000'
    'click @shot_line:1', 'wait 1000'
    'expect @shot_talk_words'
    'expect @shot_line_warning'                            # no voice samples here
    'expect @shot_line_seconds'
    "shot $work\shot_two.jpg"
    'click @shot:Pier/Across', 'wait 1000'
    "shot $work\shot_across.jpg"
    'click @button:shot_view_free', 'wait 800'
    "shot $work\shot_across_free.jpg"                      # the camera across the line: the line on the ground is amber
    'click @button:scene_generate:Pier', 'wait 1200'
    'expect @scene_generate:cut_line'
    'expect @scene_generate:split_lines'
    "shot $work\scene_ask_lines.jpg"
    'click @button:scene_generate_cancel', 'wait 600'
    'click @mode:World', 'wait 800'
    'click @outliner_scene:Pier', 'wait 800'
    'click @button:line_remove:1', 'wait 1000'
    'absent @field:line_text:1'
    'key Z ctrl', 'wait 1200'
    'expect @field:line_text:1'
  )
  $failed = $run.Errors
  if (-not $failed) {
    $scene = (Invoke-Attome $run --json call scene.get (Write-Params 'get' @{ project = $proj; scene = 'Pier' }) | ConvertFrom-Json).result
    $two = (Invoke-Attome $run --json call shot.get (Write-Params 'two' @{ project = $proj; shot = 'Two' }) | ConvertFrom-Json).result
    if ($scene.lines.Count -ne 2) { $failed = "the scene has $($scene.lines.Count) lines: $($scene.lines | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($scene.lines[0].who_name -ne 'Mio' -or $scene.lines[0].text -ne 'You came back.' -or $scene.lines[0].tone -ne 'quiet') { $failed = "the first line is not as typed: $($scene.lines[0] | ConvertTo-Json -Compress)" }
    elseif ($scene.lines[1].who_name -ne 'Ren' -or $scene.lines[1].text -ne 'I said I would.') { $failed = "the second line is not Ren's as typed: $($scene.lines[1] | ConvertTo-Json -Compress)" }
    elseif ($scene.lines[0].listener_name -ne 'Ren') { $failed = "the first line is not said to Ren: $($scene.lines[0] | ConvertTo-Json -Compress)" }
    elseif ($two.lines.Count -ne 2) { $failed = "the shot Two does not carry both lines: $($two | ConvertTo-Json -Compress -Depth 4)" }
    elseif ($two.sound -ne 'model') { $failed = "a shot with lines does not keep the model's sound: $($two.sound)" }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: a scene's lines are written, ticked in a shot, said with who speaks to whom and the length, the crossed line flagged, taken away and brought back (captures in $work)" -ForegroundColor Green
exit 0
