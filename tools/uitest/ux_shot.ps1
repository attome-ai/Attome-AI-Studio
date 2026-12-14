# UI test: the Shot workspace (docs/plans/world-and-3d-workspace.md, Step 3c).
#  - the Shots panel lists each scene's shots; the first is selected and seen through its camera, in the Sequence's frame shape
#  - another shot shows another view of the same blocking; a lens button changes the lens
#  - dragging in the camera view moves the shot's camera, saved when the mouse rests
#  - the free view draws the cameras; the selected camera has a handle that moves it; "Camera from view" puts a shot's camera
#    where the free view looks from
#  - Draw the guides writes the shot's colour, depth and masks and shows them in the Shot panel
#  - the Video section keeps the prompt and the sound choice; "Make the first frame" makes one (a job: the panel keeps working),
#    "Another first frame" a second; "Make the video" makes the clip linked to the shot from that frame, with a take
#  - + beside a scene adds a shot; Delete takes the selected shot out and Ctrl+Z brings it back
# Mock engine, virtual input only. Needs a build. Exit code 0 = pass.
#   .\tools\uitest\ux_shot.ps1

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'uitest.psm1') -Force -DisableNameChecking
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'build\win-msvc-release\bin'
$work = Join-Path $env:TEMP ('attome-uitest\' + [IO.Path]::GetFileNameWithoutExtension($PSCommandPath))
New-Item -ItemType Directory -Force $work | Out-Null
$proj = Join-Path $work 'Shots.attome'
Remove-Item $proj -Recurse -Force -ErrorAction SilentlyContinue

# Two 3D models (glTF 2.0 binary, y up): a person-sized box and a small one, each of its own colour.
function Write-Box($path, $w, $h, $d, $r, $g, $b) {
  & python -c @"
import json, struct
w, h, d = $w, $h, $d
pos = [((i & 1) * w - w / 2, (i >> 1 & 1) * h, (i >> 2 & 1) * d - d / 2) for i in range(8)]
faces = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
idx = [i for a, b, c, e in faces for i in (a, b, c, a, c, e)]
binary = b''.join(struct.pack('<3f', *p) for p in pos) + struct.pack('<36H', *idx)
binary += b'\0' * (-len(binary) % 4)
doc = {'asset': {'version': '2.0'}, 'scenes': [{'nodes': [0]}], 'scene': 0, 'nodes': [{'mesh': 0}],
       'materials': [{'pbrMetallicRoughness': {'baseColorFactor': [$r, $g, $b, 1]}}],
       'meshes': [{'primitives': [{'attributes': {'POSITION': 0}, 'indices': 1, 'material': 0}]}],
       'buffers': [{'byteLength': len(binary)}],
       'bufferViews': [{'buffer': 0, 'byteOffset': 0, 'byteLength': 96}, {'buffer': 0, 'byteOffset': 96, 'byteLength': 72}],
       'accessors': [{'bufferView': 0, 'componentType': 5126, 'count': 8, 'type': 'VEC3', 'min': [-w / 2, 0, -d / 2], 'max': [w / 2, h, d / 2]},
                     {'bufferView': 1, 'componentType': 5123, 'count': 36, 'type': 'SCALAR'}]}
js = json.dumps(doc).encode()
js += b' ' * (-len(js) % 4)
out = struct.pack('<4sII', b'glTF', 2, 12 + 8 + len(js) + 8 + len(binary)) + struct.pack('<I4s', len(js), b'JSON') + js + struct.pack('<I4s', len(binary), b'BIN\0') + binary
open(r'$path', 'wb').write(out)
"@
}
$mioGlb = Join-Path $work 'mio.glb'
$lampGlb = Join-Path $work 'lamp.glb'
Write-Box $mioGlb 0.5 1.7 0.3 0.55 0.12 0.1
Write-Box $lampGlb 0.3 0.5 0.3 0.15 0.35 0.6

function Write-Params($name, $object) {
  $path = Join-Path $work "$name.json"
  [IO.File]::WriteAllText($path, ($object | ConvertTo-Json -Compress -Depth 8), (New-Object Text.UTF8Encoding($false)))
  return $path
}
function Call($tool, $name, $params) {
  $r = & "$bin\attome.exe" --json call $tool (Write-Params $name $params) | ConvertFrom-Json
  if (-not $r.ok -and -not $r.result) { Write-Host "FAIL: $tool could not set the project up: $($r | ConvertTo-Json -Compress -Depth 6)" -ForegroundColor Red; exit 1 }
  return $r.result
}

$env:ATTOME_MOCK_ENGINE = '1'
try {
  $env:ATTOME_ENDPOINT = "\\.\pipe\attome-uitest-setup-$PID"
  try {
    & "$bin\attome.exe" new $proj --rate 24 --canvas 640x352 | Out-Null
    Call character.create 'mio' @{ project = $proj; name = 'Mio'; model = $mioGlb } | Out-Null
    Call character.create 'lamp' @{ project = $proj; name = 'Lamp'; kind = 'prop'; model = $lampGlb } | Out-Null
    Call scene.create 'scene' @{ project = $proj; name = 'Harbour at night'; place = @(@{ entry = 'Mio'; position = @(0, 0, 0) }, @{ entry = 'Lamp'; position = @(1, 0, 0.5); turn = 30 }) } | Out-Null
    Call shot.create 'wide' @{ project = $proj; scene = 'Harbour at night'; name = 'Wide' } | Out-Null
    Call shot.create 'close' @{ project = $proj; scene = 'Harbour at night'; name = 'Close'; camera = @{ position = @(0, 1.5, 3); target = @(0, 1.2, 0); lens_mm = 85 } } | Out-Null
  } finally { Remove-Item Env:\ATTOME_ENDPOINT -ErrorAction SilentlyContinue }

  $run = Invoke-EditorScript -Project $proj -TimeoutSeconds 240 -Script @(
    'wait 1200'
    'click @mode:Shot', 'wait 1200'
    'expect @shot:Harbour_at_night/Wide'
    'expect @shot:Harbour_at_night/Close'
    'expect @field:shot_lens'                         # Wide is selected: its lens and camera on the right
    'expect @shot_view'
    "shot $work\shot_wide.jpg"
    'click @shot:Harbour_at_night/Close', 'wait 800'
    "shot $work\shot_close.jpg"
    'click @button:lens_35', 'wait 1000'               # a wider lens
    "shot $work\shot_close_35.jpg"
    'drag @shot_view 140 0', 'wait 1500'               # circles the camera round what it looks at; saved when the mouse rests
    "shot $work\shot_flown.jpg"
    'click @button:shot_view_free', 'wait 1000'
    'expect @button:shot_camera_from_view'
    'expect @shot_handle'                              # the shot's camera is selected: the handle is on it
    "shot $work\shot_free.jpg"
    'click @button:shot_move', 'wait 400'
    'drag @shot_handle_arrow 50 0', 'wait 1200'        # the camera moves along +x
    "shot $work\shot_camera_moved.jpg"
    'click @shot:Harbour_at_night/Wide', 'wait 600'
    'click @button:shot_camera_from_view', 'wait 1000' # Wide is seen from where the free view looks from
    'click @button:shot_view_camera', 'wait 800'
    "shot $work\shot_wide_from_view.jpg"
    'click @shot:Harbour_at_night/Close', 'wait 600'
    'click @button:shot_view_camera', 'wait 600'
    'click @button:shot_render_guides', 'wait 2500'     # the guides of Close, drawn from its camera
    'expect @shot_guide:colour'
    'expect @shot_guide:depth'
    "shot $work\shot_guides.jpg"
    'click @field:shot_prompt', 'wait 300'             # what happens, its sound, the first frame, another, then the video (mock engine)
    'type Mio waits by the water at night'
    'click @shot:Harbour_at_night/Close', 'wait 800'
    'click @field:shot_model', 'wait 400'               # the mock engine's model, not a real one this computer may have
    'click @shot_model:attome-mock', 'wait 400'
    'click @field:shot_sound', 'wait 400'
    'click @shot_sound:model', 'wait 1000'
    'click @button:shot_make_frame', 'wait 3000'
    'expect @shot_first_frame'
    "shot $work\shot_frame.jpg"
    'click @button:shot_make_frame', 'wait 3000'        # another first frame
    'click @button:shot_make_video', 'wait 8000'
    'expect @button:shot_show_clip'
    "shot $work\shot_generated.jpg"
    'click @button:shot_new:Harbour_at_night', 'wait 1200'
    'expect @shot:Harbour_at_night/Shot_3'
    'click @shot:Harbour_at_night/Shot_3', 'wait 400'
    'key Delete', 'wait 1000'
    'absent @shot:Harbour_at_night/Shot_3'
    'key Z ctrl', 'wait 1000'
    'expect @shot:Harbour_at_night/Shot_3'
    'click @mode:World', 'wait 800'                    # World opens the same scene
    'expect @outliner_placement:Mio'
    'click @mode:Shot', 'wait 800'
    'expect @shot:Harbour_at_night/Wide'
  )
  $failed = $run.Errors
  if (-not $failed -and $run.ExitCode -ne 0) { $failed = "the editor ended with code $($run.ExitCode) before the script finished" }
  if (-not $failed) {
    $close = (Invoke-Attome $run --json call shot.get (Write-Params 'get_close' @{ project = $proj; shot = 'Close' }) | ConvertFrom-Json).result
    $wide = (Invoke-Attome $run --json call shot.get (Write-Params 'get_wide' @{ project = $proj; shot = 'Wide' }) | ConvertFrom-Json).result
    $c = $close.camera
    $w = $wide.camera
    if ([double]$c.lens_mm -ne 35) { $failed = "the lens button did not make Close 35 mm: $($c | ConvertTo-Json -Compress)" }
    elseif ([math]::Abs([double]$c.position[0]) -lt 0.2) { $failed = "Close's camera did not move round or along x: $($c | ConvertTo-Json -Compress)" }
    elseif ([math]::Abs([double]$w.position[0]) -lt 0.01 -and [math]::Abs([double]$w.position[2] - 6) -lt 0.01) { $failed = "Camera from view did not move Wide's camera: $($w | ConvertTo-Json -Compress)" }
    else {
      $guides = Join-Path (Join-Path $proj '.attome\guides') $close.id
      foreach ($f in 'colour.png', 'depth.png') { if (-not (Test-Path (Join-Path $guides $f))) { $failed = "Draw the guides wrote no $f in $guides" } }
      if (-not $failed) {
        if ($close.prompt -ne 'Mio waits by the water at night') { $failed = "the shot's prompt was not kept: '$($close.prompt)'" }
        elseif ($close.sound -ne 'model') { $failed = "the sound choice was not kept: '$($close.sound)'" }
        elseif (-not $close.frame -or -not (Test-Path $close.frame.path)) { $failed = "Make the first frame kept no frame on Close: $($close | ConvertTo-Json -Compress -Depth 4)" }
        elseif (@(Get-ChildItem (Join-Path $proj '.attome\frames') -Filter "$($close.id)_*.png").Count -lt 2) { $failed = "Another first frame did not make a second picture" }
        elseif (-not $close.clip) { $failed = "Make the video made no clip for Close" }
        else {
          $clip = (Invoke-Attome $run --json call project.get (Write-Params 'get_clip' @{ project = $proj; id = $close.clip }) | ConvertFrom-Json).result.object
          if ($clip.media_ref.shot.id -ne $close.id) { $failed = "the clip is not linked to its shot: $($clip.media_ref.shot | ConvertTo-Json -Compress)" }
          elseif ($clip.media_ref.inputs.start_image -ne $close.frame.path) { $failed = "the video does not start on the shot's first frame: $($clip.media_ref.inputs.start_image) vs $($close.frame.path)" }
          elseif ([double]$clip.audio.gain_db -ne 0) { $failed = "the clip does not keep the model's sound: $($clip.audio | ConvertTo-Json -Compress)" }
          else {
            $t = $clip.media_ref.takes
            $n = if ($t -is [array]) { $t.Count } elseif ($t) { @($t.PSObject.Properties).Count } else { 0 }
            if ($n -lt 1) { $failed = "the shot's clip has no take: $($clip.media_ref | ConvertTo-Json -Compress -Depth 3)" }
          }
        }
      }
    }
  }
  Stop-Daemon $run
} finally { Remove-Item Env:\ATTOME_MOCK_ENGINE -ErrorAction SilentlyContinue }

if ($failed) { Write-Host "FAIL: $failed" -ForegroundColor Red; exit 1 }
Write-Host "PASS: the Shot workspace lists shots, looks through their cameras, changes lens, moves cameras in both views and from the free view, draws its guides, makes first frames and the video from one, keeps the sound choice, adds, deletes and undoes (captures in $work)" -ForegroundColor Green
exit 0
