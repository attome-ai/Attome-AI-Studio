# UI test: the World workspace (docs/plans/world-and-3d-workspace.md, Step 1).
#  - the workspace tabs World / Shot / Generate / Edit; World has the Outliner, the asset view and Properties
#  - the Outliner groups the cast as Characters / Places / Props; a click selects an entry and Properties shows its form
#  - the asset view lists the clips that use the entry (a Character node, or {Name} in the prompt); "Show them in the timeline"
#    goes to Edit with the entry picked, and its clips are outlined there
#  - + in a group starts a new entry of that kind; Delete takes the selected entry out and Ctrl+Z brings it back; an entry a clip's Character node reads is kept
#  - Properties gives an entry a 3D model (.glb), sets its up axis and takes it away (Step 2a)
#  - World keeps its layout when the workspace is left and opened again
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_world.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'World.attome'
Remove-Item $proj -Recurse -Force -ErrorAction SilentlyContinue

# A reference picture: a portrait-shaped card, so the asset view shows it fitted, not stretched.
$pic = Join-Path $work 'mio.png'
& python -c "from PIL import Image, ImageDraw; im = Image.new('RGB', (600, 800), (40, 70, 120)); d = ImageDraw.Draw(im); d.ellipse((180, 160, 420, 440), fill=(230, 190, 160)); d.rectangle((150, 470, 450, 800), fill=(200, 60, 50)); im.save(r'$pic')"

# A 3D model: the header of a glTF 2.0 binary file is all the engine checks.
$glb = Join-Path $work 'mio.glb'
[IO.File]::WriteAllBytes($glb, [byte[]](0x67, 0x6C, 0x54, 0x46, 2, 0, 0, 0, 12, 0, 0, 0))

function Write-Params($name, $object) {
  $path = Join-Path $work "$name.json"
  [IO.File]::WriteAllText($path, ($object | ConvertTo-Json -Compress -Depth 6), (New-Object Text.UTF8Encoding($false)))
  return $path
}

$env:ATTOME_MOCK_ENGINE = '1'
$env:ATTOME_EDITOR_PICK_CAST_MODEL = $glb   # the file dialog of "Choose a model..." answers with it
try {
  $env:ATTOME_ENDPOINT = "\\.\pipe\attome-uitest-setup-$PID"
  try {
    & "$bin\attome.exe" new $proj --rate 24 --canvas 640x352 | Out-Null
    $mio = (& "$bin\attome.exe" --json call character.create (Write-Params 'mio' @{ project = $proj; name = 'Mio'; kind = 'character'; description = 'a young woman in a red coat'; references = @($pic) }) | ConvertFrom-Json).result.character
    & "$bin\attome.exe" --json call character.create (Write-Params 'harbour' @{ project = $proj; name = 'Harbour'; kind = 'location'; description = 'an old harbour at dusk' }) | Out-Null
    $lamp = (& "$bin\attome.exe" --json call character.create (Write-Params 'lamp' @{ project = $proj; name = 'Lamp'; kind = 'prop'; description = 'a brass oil lamp' }) | ConvertFrom-Json).result.character
    # Shot 1 names Mio in its prompt; Shot 2 has a Character node for the lamp; Shot 3 uses no one.
    & "$bin\attome.exe" --json call gen.create_clip (Write-Params 'c1' @{ project = $proj; model = 'attome-mock'; prompt = '{Mio} walks along the quay'; seconds = 2 }) | Out-Null
    $c2 = (& "$bin\attome.exe" --json call gen.create_clip (Write-Params 'c2' @{ project = $proj; model = 'attome-mock'; prompt = 'a lamp on a table'; seconds = 2; at = '2@1' }) | ConvertFrom-Json)
    & "$bin\attome.exe" --json call gen.create_clip (Write-Params 'c3' @{ project = $proj; model = 'attome-mock'; prompt = 'the sea'; seconds = 2; at = '4@1' }) | Out-Null
    $clip2 = $c2.result.clip
    if (-not $clip2) { $clip2 = $c2.result.id }
    if ($clip2) { & "$bin\attome.exe" --json call character.use (Write-Params 'use' @{ project = $proj; clip = $clip2; character = $lamp }) | Out-Null }
    if (-not $mio -or -not $lamp) { Write-Host 'FAIL: the cast could not be set up' -ForegroundColor Red; exit 1 }
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'expect @mode:World'
    'click @mode:World', 'wait 600'
    'expect @outliner_group:Characters', 'expect @outliner_group:Places', 'expect @outliner_group:Props'
    'expect @outliner:Mio', 'expect @outliner:Harbour', 'expect @outliner:Lamp'
    "shot $work\world_empty.jpg"
    'click @outliner:Mio', 'wait 1200'
    'expect @field:cast_name'                         # Properties has its form
    'expect @asset_picture:1'
    'expect @button:asset_show_all'                   # Shot 1 names {Mio}
    "shot $work\world_mio.jpg"
    'click @button:cast_model', 'wait 800'
    'expect @button:cast_model_remove'
    'inside @button:cast_model_up_z'                 # the placement row fits the Properties panel
    'click @button:cast_model_up_z', 'wait 600'
    "shot $work\world_model.jpg"
    'click @outliner:Lamp', 'wait 600'
    'expect @button:asset_show_all'                   # Shot 2 has a Character node for it
    "shot $work\world_lamp.jpg"
    'click @button:cast_model', 'wait 800'
    'click @button:cast_model_remove', 'wait 800'
    'absent @button:cast_model_remove'
    'click @outliner:Harbour', 'wait 400'
    'absent @button:asset_show_all'                   # no clip uses it
    'click @button:outliner_new_prop', 'wait 400'
    'expect @field:cast_name'
    "shot $work\world_new_prop.jpg"
    'key Escape', 'wait 300'
    'click @outliner:Lamp', 'wait 300'
    'key Delete', 'wait 800'
    'expect @outliner:Lamp'                           # refused: Shot 2's Character node reads it (the toast says so)
    "shot $work\world_delete_refused.jpg"
    'click @outliner:Harbour', 'wait 300'
    'key Delete', 'wait 800'
    'absent @outliner:Harbour'
    'key Z ctrl', 'wait 1000'
    'expect @outliner:Harbour'
    'click @outliner:Mio', 'wait 400'
    'click @button:asset_show_all', 'wait 800'
    'expect @mode:World'                              # the tab is a button again: Edit is the workspace now
    'absent @outliner:Mio'
    "shot $work\edit_outlined.jpg"
    'click @mode:Generate', 'wait 1000'
    'click @mode:World', 'wait 600'
    'expect @outliner:Mio'
    "shot $work\world_again.jpg"
  )
  $failed = $run.Errors
  if (-not $failed) { # what the project kept: Mio's model, z-up; none for the lamp
    $m = (Invoke-Attome $run --json call character.get (Write-Params 'get_mio' @{ project = $proj; character = 'Mio' }) | ConvertFrom-Json).result.model
    $l = (Invoke-Attome $run --json call character.get (Write-Params 'get_lamp' @{ project = $proj; character = 'Lamp' }) | ConvertFrom-Json).result.model
    if (-not $m -or $m.path -ne 'cast/mio.glb' -or $m.up -ne 'z') { $failed = "Mio's model is not cast/mio.glb, z-up: $($m | ConvertTo-Json -Compress)" }
    elseif ($l) { $failed = "the lamp's model was not taken away: $($l | ConvertTo-Json -Compress)" }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE, Env:\ATTOME_EDITOR_PICK_CAST_MODEL -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: World shows the cast as an Outliner, selects across panels, finds the clips that use an entry, deletes and undoes (captures in $work)" -ForegroundColor Green
exit 0
