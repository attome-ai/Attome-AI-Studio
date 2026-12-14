# UI test: the World workspace (docs/plans/world-and-3d-workspace.md, Step 1).
#  - the workspace tabs World / Shot / Generate / Edit; World has the Outliner, the asset view and Properties
#  - the Outliner groups the cast as Characters / Places / Props; a click selects an entry and Properties shows its form
#  - the asset view lists the clips that use the entry (a Character node, or {Name} in the prompt); "Show them in the timeline"
#    goes to Edit with the entry picked, and its clips are outlined there
#  - + in a group starts a new entry of that kind; Delete takes the selected entry out and Ctrl+Z brings it back; an entry a clip's Character node reads is kept
#  - Properties gives an entry a 3D model (.glb), sets its up axis and takes it away (Step 2a)
#  - the Viewport (Step 2c) stands the model on the grid, the right height; a click on it selects the entry, a click on the
#    ground selects nothing; dragging the scale handle changes the model's scale in the project
#  - Scenes (Step 3b): + makes a scene and opens it; a cast entry dragged from the Outliner into the viewport is placed where it
#    is let go of; the Move arrow and the Turn ring change the placement in the project; "Place in" places one again; Delete
#    takes a placement out of the scene (not out of the cast); the scene is renamed in Properties and Ctrl+Z undoes it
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

# A 3D model: a box 0.5 m wide, 0.3 m deep and 1.7 m tall along z (as a z-up tool writes it), as a glTF 2.0 binary file.
$glb = Join-Path $work 'mio.glb'
& python -c @"
import json, struct
w, d, h = 0.5, 0.3, 1.7
pos = [((i & 1) * w - w / 2, (i >> 1 & 1) * d - d / 2, (i >> 2 & 1) * h) for i in range(8)]
faces = [(0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)]
idx = [i for a, b, c, e in faces for i in (a, b, c, a, c, e)]
binary = b''.join(struct.pack('<3f', *p) for p in pos) + struct.pack('<36H', *idx)
binary += b'\0' * (-len(binary) % 4)
doc = {'asset': {'version': '2.0'}, 'scenes': [{'nodes': [0]}], 'scene': 0, 'nodes': [{'mesh': 0}],
       'materials': [{'pbrMetallicRoughness': {'baseColorFactor': [0.55, 0.12, 0.1, 1]}}],
       'meshes': [{'primitives': [{'attributes': {'POSITION': 0}, 'indices': 1, 'material': 0}]}],
       'buffers': [{'byteLength': len(binary)}],
       'bufferViews': [{'buffer': 0, 'byteOffset': 0, 'byteLength': 96}, {'buffer': 0, 'byteOffset': 96, 'byteLength': 72}],
       'accessors': [{'bufferView': 0, 'componentType': 5126, 'count': 8, 'type': 'VEC3', 'min': [-w / 2, -d / 2, 0], 'max': [w / 2, d / 2, h]},
                     {'bufferView': 1, 'componentType': 5123, 'count': 36, 'type': 'SCALAR'}]}
js = json.dumps(doc).encode()
js += b' ' * (-len(js) % 4)
out = struct.pack('<4sII', b'glTF', 2, 12 + 8 + len(js) + 8 + len(binary)) + struct.pack('<I4s', len(js), b'JSON') + js + struct.pack('<I4s', len(binary), b'BIN\0') + binary
open(r'$glb', 'wb').write(out)
"@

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
    'expect @dock:Viewport'                            # the Viewport is in front; the pictures are on the Asset tab
    'click @dock:Asset', 'wait 600'
    'expect @asset_picture:1'
    'expect @button:asset_show_all'                   # Shot 1 names {Mio}
    "shot $work\world_mio.jpg"
    'click @button:cast_model', 'wait 800'
    'expect @button:cast_model_remove'
    'inside @button:cast_model_up_z'                 # the placement row fits the Properties panel
    'click @button:cast_model_up_z', 'wait 600'
    "shot $work\world_model.jpg"
    'click @dock:Viewport', 'wait 600'
    'expect @viewport'
    'key Home', 'wait 400'                            # frame them all
    'expect @viewport_handle'                         # Mio is selected: the handle is at its feet
    "shot $work\world_viewport.jpg"
    'click @outliner:Harbour', 'wait 400'
    'absent @viewport_handle'
    'absent @button:cast_model_remove'
    'click @viewport', 'wait 600'                     # Mio stands in the middle: the click selects it
    'expect @button:cast_model_remove'
    'expect @viewport_handle'
    'click @viewport@0.5,0.97', 'wait 600'            # the ground in front: nothing
    'absent @viewport_handle'
    'click @viewport', 'wait 600'
    'drag @viewport_handle 80 0', 'wait 1000'          # the handle's middle scales the whole model
    "shot $work\world_scaled.jpg"
    'click @button:outliner_new_scene', 'wait 1200'   # a scene, opened in the viewport, with its form in Properties
    'expect @outliner_scene:Scene_1'
    'expect @field:scene_name'
    'absent @viewport_handle'
    'drag @outliner:Mio @viewport', 'wait 1500'       # placed where it is let go of, and selected
    'expect @outliner_placement:Mio'
    'expect @field:place_position'
    'expect @viewport_handle'
    'dblclick @field:place_position@0.15,0.5', 'wait 300'   # x typed in Properties: 0
    'key A ctrl', 'type 0', 'key Enter', 'wait 1200'
    'click @button:viewport_move', 'wait 400'
    'drag @viewport_handle_arrow 60 0', 'wait 1200'   # along +x
    "shot $work\scene_moved.jpg"
    'click @button:viewport_turn', 'wait 400'
    'drag @viewport_handle_arrow 0 40', 'wait 1200'   # round the ring
    "shot $work\scene_turned.jpg"
    'rclick @outliner:Mio', 'wait 400'
    'click @menuitem:Place_in_Scene_1', 'wait 1200'
    'expect @outliner_placement:Mio_2'
    'click @outliner_placement:Mio_2', 'wait 300'
    'key Delete', 'wait 1000'                         # out of the scene, still in the cast
    'absent @outliner_placement:Mio_2'
    'expect @outliner_placement:Mio'
    'expect @outliner:Mio'
    'click @outliner_scene:Scene_1', 'wait 400'
    'click @field:scene_name', 'wait 200'
    'key A ctrl', 'type Harbour at night', 'key Enter', 'wait 1000'
    'expect @outliner_scene:Harbour_at_night'
    "shot $work\scene_form.jpg"
    'key Z ctrl', 'wait 1000'
    'expect @outliner_scene:Scene_1'
    'click @outliner_scene:Cast_lineup', 'wait 600'   # back to the lineup: it only scales
    'click @outliner:Mio', 'wait 400'
    'absent @button:viewport_move'
    'click @dock:Asset', 'wait 400'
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
    elseif (-not $m.scale -or [double]$m.scale -le 1.05) { $failed = "the scale handle did not make Mio bigger: $($m | ConvertTo-Json -Compress)" }
    elseif ($l) { $failed = "the lamp's model was not taken away: $($l | ConvertTo-Json -Compress)" }
    else {
      $scene = (Invoke-Attome $run --json call scene.get (Write-Params 'get_scene' @{ project = $proj; scene = 'Scene 1' }) | ConvertFrom-Json).result
      $pl = @($scene.placements)
      if ($pl.Count -ne 1) { $failed = "Scene 1 should hold one placement of Mio: $($scene | ConvertTo-Json -Compress -Depth 5)" }
      elseif ([double]$pl[0].position[0] -le 0.05 -or [double]$pl[0].position[1] -ne 0) { $failed = "the Move arrow did not move Mio along +x on the ground: $($pl[0] | ConvertTo-Json -Compress)" }
      elseif ([math]::Abs([double]$pl[0].turn) -lt 1) { $failed = "the Turn ring did not turn Mio: $($pl[0] | ConvertTo-Json -Compress)" }
    }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE, Env:\ATTOME_EDITOR_PICK_CAST_MODEL -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: World shows the cast as an Outliner, selects across panels, finds the clips that use an entry, deletes and undoes (captures in $work)" -ForegroundColor Green
exit 0
