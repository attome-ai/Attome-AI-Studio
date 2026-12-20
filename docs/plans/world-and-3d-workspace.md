# Plan: World workspace, cast 3D models and a 3D viewport

Status: Step 1 built and committed 2026-12-14; Step 2 (2a a 3D model on a cast entry, 2b 3D drawing off screen in atm_gpu, 2c the World viewport) built and committed 2026-12-14; Step 3a (scenes and shots as data, their Tools) built and committed 2026-12-14; 3b (blocking a scene in World) built and committed 2026-12-14; 3c (the Shot workspace) built 2026-12-14; Step 4 approved; 4a (shot.render, Draw the guides) built 2026-12-14; 4b (gen.image from a picture) built 2026-12-14; 4c (Generate this shot) built 2026-12-14; 4d (the proof with ComfyUI) run 2026-12-14: layout and facing hold. 4e built 2026-12-14. Step 5 (stand-ins) approved; 5a (colours per part) built and 5b (the lab) run 2026-12-14: go for 5c, the pose goes into the words; 5c-5e built 2026-12-15 (the pose is said first in the prompt, the seat named). Step 6 (the Agent panel, Claude Code as the first backend) built 2026-12-15. Step 7 (stand-ins for props and places) built 2026-12-15; the lab (experiment 60): a bench stand-in gives the seat (side 8 of 8, wide 3 of 4). Step 8 (scene.generate, the cuts, Generate the scene) built 2026-12-15; the lab (experiment 61): a three-shot scene from stand-ins cuts together. Step 9 (camera moves in a shot) built 2026-12-15; the lab (experiment 62): push in and arc said in words work, a crane does not, an end picture made apart makes the video morph (off by default). Step 10 (people who move in a shot) built 2026-12-15; the lab (experiment 63): walks planned in 3D are done as planned (6 of 6), and a scene split over two shots continues the walk across the cut. Step 11 (people who talk) built 2026-12-15; Step 12 (a camera that follows someone) built 2026-12-16, FILM_LAB 65: followed as planned in 10 of 10; Step 13 (paths and things) built 2026-12-16, FILM_LAB 66: picks up 3 of 3, hands over 2 of 2, puts down 1 of 3, behind the table 0 of 2; Step 14 (a first frame that keeps the room) built 2026-12-17, FILM_LAB 67: floor lines and shadows in the guide paint the grey in 12 of 12 first frames (4 of 12 without), a strength per area invents (off by default); Step 15 (keyframes for a walk behind a thing, a room that reaches the camera) built 2026-12-20, FILM_LAB 68: a keyframe gets her behind the table in 4 of 5 but 2 of them faulty (off by default), the room floor to the camera paints the front as floor in 4 of 4; Step 16 (keyframes that do not jump: a lead-in, the old-spot check, none when she starts beyond the thing) built 2026-12-20, FILM_LAB 69: the lead-in stopped the jump and the double in one room, but a sofa walk was faulty 3 of 3, so keyframes stay off; the lab (experiment 64): lines planned in 3D are said word for word by the right person (10 of 10 lines, 4 of 4 mouths in a shot and its reverse), and a reverse across the line swaps who is left and right.

## The idea

Video models are good shot by shot but weak at consistency: the same character, the same set, props that stay put,
a camera that does what was meant, continuity across cuts. A prompt has no memory of the world; a 3D scene does.

**3D is the source of truth, AI is the renderer.** The project keeps a world (cast, sets, props, with stable IDs) and
shots that place them (blocking, camera). The engine renders guides from that (depth, outlines, pose, reference renders,
camera path) and the video model renders over them. A better model later is a new renderer over the same world.

Not a goal: building a Blender. No modeling or sculpting, no realistic lighting. The viewport is for layout; heavy 3D
work goes to the headless Blender the engine already runs (skill `blender`). Assets increasingly come from
image-to-3D models.

## What exists (read before starting)

- Editor: `app/editor`, Dear ImGui (docking) + SDL3, drawn with **SDL_Renderer** (not Vulkan).
- `App::mode_` in `app/editor/app_shell.cpp`: 0 = video editor, 1 = Workflows node editor (full window). The seed of
  workspaces. `build_layout()` in the same file makes the default dock layout (Media / Monitor / Inspector / Timeline).
- Left rail tabs (`app_shell.cpp` ~line 595): Media, Text, Effects, Generate, Library, Cast, Niches, Models.
- Cast: `core/atm_gen/include/atm/gen/cast.hpp` (project `"cast"` map: character | location | prop, description,
  references, voice, attributes). UI in `app/editor/app_cast.cpp` (`draw_cast_panel`, `draw_cast_inspector`).
  Every change goes through daemon Tools `character.list/get/create/update/delete/use/unuse`
  (`core/atm_api/src/engine_tools.cpp` ~line 631; tests `core/atm_api/tests/cast_tests.cpp`).
- `atm_gpu`: Vulkan **compute only** (effects, transitions, video decode). No graphics pipeline, no swapchain.
- Dependencies must be permissive (ADR-025, see `vcpkg.json`).

## Step 1: Workspaces and the Cast as an Outliner (UI only)

1. Replace `mode_` with `enum class Workspace { World, Shot, Generate, Edit }` and a tab bar at the top. Each workspace
   has its own dock layout (`build_layout_<ws>()`), kept by ImGui's .ini.
2. Edit = today's layout, unchanged. Generate = today's Workflows mode.
3. World (new): Outliner (cast as a tree: Characters / Places / Props, via `character.*`) on the left; asset view in
   the centre (references large; becomes the 3D viewport in Step 2); Inspector on the right reusing
   `draw_cast_inspector()`.
4. One selection across panels: `selected_entity_` next to `selected_clip_`; selecting an entity highlights the clips
   that use it.

No engine or file-format change.

### Step 1: as built

- `App::ws_` (`Workspace::World | Shot | Generate | Edit`) replaced `mode_`; the centred tabs in `draw_menu()`. Shot is shown, not built.
- World: `app/editor/app_world.cpp`. Its own dock space (`ImHashStr("attome.workspace.world")`, layout in `build_layout_world()`,
  kept in the .ini); windows Outliner, Asset, Properties. Edit's dock space is kept alive while World is shown. View > Reset the
  panel layout resets the workspace that is open.
- The selection is `selected_entity_` (was `cast_sel_`), the same in the Outliner and the Cast panel. `ClipUi::cast` holds the
  entries a clip reads (Character nodes, `{Name}` in its prompt); the timeline outlines them in green while the entry is picked.
- The asset view shows reference pictures at up to 1600 px (`Thumbs::request_large`) and the clips that use the entry
  ("Show them in the timeline" goes to Edit with the entry picked; a clip row opens it there).
- World keys: Delete (Outliner focused) takes the entry out; the engine refuses while a Character node reads it. Ctrl+Z / Ctrl+Y, Esc.
- Test: `tools/uitest/ux_world.ps1` (mock engine). The tab marks are now `mode:World|Shot|Generate|Edit`.

## Step 2: 3D models on cast entries and a 3D viewport

Engine:
- Optional field on a cast entry: `"model": {"path": "cast/mio.glb", "scale": 1.0, "up": "y"}`. Extend `check_cast`;
  `character.update` gains `model` / `remove_model`. Tests beside `cast_tests.cpp`.

2a as built: `model` on character.create / character.update is a path or {path, scale, up}; {scale, up} alone re-places
the model the entry has; null takes it away. Only glTF 2.0 is taken (.glb by its header, or a .gltf whose buffers and images
are data: URIs; one that reads files beside it is refused with the Blender export hint). `gen::cast_model()`; G_CAST rules
for model / scale / up. Properties has a 3D MODEL row (Choose / Change, Remove, Scale, Up Y|Z); UI tests pick the file with
ATTOME_EDITOR_PICK_CAST_MODEL. A model does not change a clip's key (Character node ports do not read it) until Step 4.
cgltf 1.15 and imguizmo 1.10 (MIT, in the pinned vcpkg baseline) are approved to add to vcpkg.json when 2c uses them.

2b as built: `atm/gpu/raster.hpp`, `Raster` with its own Context (own device and queue, never shared with the
video renderer's threads). Vulkan 1.3 dynamic rendering; targets RGBA8 colour, R32_UINT object ID, D32 depth; two
pipelines (triangles, lines), no culling, one light; mesh buffers in host-visible memory (device-local when offered).
Context now prefers a queue family that computes and draws, and enables dynamicRendering. Shaders raster_vs.vert /
raster_fs.frag (CMake compiles .vert/.frag too). Math helpers (look_at, perspective for Vulkan, inverse), grid_lines,
box_mesh in raster_common.cpp. Tests `[gpu][raster]` (clean under validation with sync checks); `atm_bench --raster`:
1080p colour + IDs + depth 1.6 ms a frame on an RTX 5090, two thirds of it the copy back to the CPU.

Viewport (`app/editor/viewport.cpp`, new):
- glTF via **cgltf** (MIT, vcpkg). Gizmo via **ImGuizmo** (MIT, vcpkg).
- Draw offscreen (colour + depth), copy into an SDL texture, show with `ImGui::Image`. CPU readback is fine at viewport
  size and avoids changing the UI backend now.
- Graphics pipeline: **add it to `atm_gpu`'s Vulkan context** (chosen over SDL3's GPU API), so the same code renders
  depth / pose guide images headless for the daemon and agents. That is the point of the whole idea.
- Orbit / pan / zoom, grid, click to select, move/rotate/scale gizmo, frame selected. Flat shading (base colour + one
  light).

2c as built:
- cgltf v1.15 and ImGuizmo 1.10 are kept in `third_party/` (MIT, licences beside them), not taken from vcpkg: adding
  them to vcpkg.json made vcpkg want to rebuild eight installed packages (their ports changed upstream). cgltf is
  compiled into atm_gpu (`load_gltf`, `bounds` in gltf.cpp: default scene, node transforms, triangle lists / strips /
  fans, first material's base colour; textures, skins and animation not read; compressed geometry refused with a
  Blender export hint; the file is read through std::filesystem so Unicode paths open). ImGuizmo.cpp is built into the
  editor at /W0.
- `app/editor/viewport.hpp/.cpp` (SceneView): the entries with a model in a lineup on a 20 m grid, in the Outliner's
  order, feet on the ground, 0.4 m apart; drawn by Raster only when the camera, size, selection or models change, and
  shown as an SDL streaming texture. Left drag orbits, right drag (or Shift + middle) pans, wheel zooms, F frames the
  selected entry, Home frames all; a click selects through the ID picture (the ground selects nothing). The selected
  entry is tinted, boxed, labelled with its height in metres, and has ImGuizmo's scale handle at its feet: letting go
  saves model.scale through character.update (undoable). Models that cannot be read are listed over the picture.
- World layout: "Viewport" is a tab in front of "Asset" in the centre (dockspace id changed, so saved World layouts
  are rebuilt once). Delete in the Viewport takes the selected entry out, as in the Outliner.
- Not yet: where an entry stands and which way it faces are not saved (the lineup is computed), so the gizmo only
  scales; moving and turning come with placements in Step 3. Models are read on the UI thread (fine for layout-size
  models; a big file pauses the editor while it is read).
- Tests: `[raster][gltf]` (a .glb written by the test: nodes, a strip, colour, bounds, refusals); ux_world.ps1 now
  checks the viewport: the model stands at 1.70 m, a click selects, the ground deselects, the scale handle drag is
  saved.

## Step 3: scenes, placements and shots

Agreed 2026-12-14: a **scene** holds the blocking (who and what stands where, facing which way, in which set); a
**shot** is a camera on a scene. Every shot of a scene shows the same blocking, which is what keeps cuts consistent and
what Step 4's first proof needs. Size stays on the cast entry (its model's scale), the same in every scene. One still
camera per shot for now; a camera path comes later.

- 3a: the data and Tools (engine only).
- 3b: World blocks a scene: a Scenes section in the Outliner; with no scene chosen the viewport shows the lineup of the
  cast as now; with one chosen, the set and the placements. The handle gets Move and Turn (around up) besides Scale,
  chosen with W / E / R (as Unity, Unreal and Godot) and a small toolbar; letting go saves through scene.update.
- 3c: a Shot workspace: shots by scene on the left, the viewport in the middle with a free view and a Camera view (through
  the shot's camera, in the Sequence's frame shape), the shot's lens and camera on the right; the camera drawn as a
  frustum in the free view and moved with the handle; "Camera from view". ux_shot.ps1 checks it.

### Step 3a: as built

- Project format (`core/atm_gen/include/atm/gen/world.hpp`): `"scenes": {"scn_…": {name, set?: chr_ (a location),
  placements: {"plc_…": {entry: chr_, position: [x, y, z], turn: degrees}}, shots: {"sht_…": {name, camera: {position,
  target, lens_mm}}}, shot_order}}` and `"scene_order"` at the root. Metres, y up as in glTF, turn around up with 0
  facing +z. Placements have IDs of their own, so one entry can stand in a scene twice (two chairs). Shots live inside
  their scene: a shot cannot point at a scene that is not there. New collections in `atm_doc` (scenes and shots
  ordered); new projects start with empty `scenes` and `scene_order`.
- Rule G_WORLD (`gen::check_world`), run by every patch that touches a scene, placement, shot or cast entry and by
  full validation: names (unique scenes; unique shots within a scene), set is a location of the cast, a placement's
  entry is in the cast, position three numbers, turn a number, camera with position and target apart, lens 4 to 1200 mm.
  `scene_order` and `shot_order` are checked like the other order arrays.
- Tools (group "world", `core/atm_api/src/engine_world.cpp`): `scene.list/get/create/update/delete`,
  `shot.list/get/create/update/delete`. scene.update does name, set, place, move and unplace in one edit; an entry placed
  without a position stands in a row along x, 1 m apart. shot.create without a camera gets the default (1.6 m high, 6 m
  out on +z, looking at 1.2 m, 35 mm) and lays a partial camera over it; shot names are found within a scene, or
  across the project when only one shot has the name.
- `character.delete` now also takes the entry's placements and any set it is, in the same edit (one Undo restores all);
  removing a placed entry by hand with project.patch is refused by G_WORLD.
- Tests: `core/atm_api/tests/world_tests.cpp` (`[world]`): scenes, placements, order, undo; shots, default and partial
  cameras, names across scenes; the cast cascade; hand-written mistakes refused.

### Step 3b: as built

- Outliner (`app/editor/app_scenes.cpp`): a Scenes group above the cast: "Cast lineup" (the viewport as in 2c), then the
  scenes in order; + makes "Scene N" and opens it. The open scene lists its placements ("Chair", "Chair 2" for an entry
  placed twice). Right-click a scene: Add a shot, Delete the scene; a placement: Take out of the scene, Place another;
  a cast entry, while a scene is open: Place in <scene>. A cast entry dragged from the Outliner into the viewport is
  placed where it is let go of, on the ground; "Place in" puts it on the ground under the middle of the view.
- Viewport (`viewport.hpp/.cpp`): items are placed (position and turn as saved) or in the lineup; the set's model is
  drawn at the origin and is not picked. Handle modes Move (ImGuizmo translate, world axes), Turn (rotate around up),
  Scale, chosen with W / E / R or the toolbar at the top right (a lineup only scales); Ctrl snaps to 10 cm and 15
  degrees; axis flip is off, so the arrows point along +x, +y, +z. Letting go saves through scene.update (move: rounded
  to mm and 0.1 degree). A scene opens on a stage-sized view (an empty one from a default view) and does not jump when
  the first item comes; F frames the selection close, Home all with room round it.
- Properties: a placement shows "IN <scene>" with Position (m) and Turn fields and Take out of the scene, above the
  entry's form; the open scene with nothing selected shows its name, its set (a combo of the cast's places) and counts.
- Delete with a placement selected takes it out of the scene (not out of the cast); Esc clears it. Scale in a scene is
  still the entry's model scale, the same in every scene.
- ux_world.ps1: makes a scene, drags Mio in, types x = 0 in Properties, drags the Move arrow and the Turn ring
  (test marks viewport_handle_arrow on the arrow and on the ring, from ImGuizmo's own size rule), places Mio again and
  deletes that placement, renames the scene and undoes it, and checks in the project: one placement, moved along +x on
  the ground, turned.
- Not yet: the set has no handle (it stands at the origin); placements of an entry without a model are listed but not
  drawn; picking through the set selects nothing.

### Step 3c: as built

- The Shot tab is built (`app/editor/app_shot.cpp`), with its own dock layout (Shots | Camera | Shot). The open scene is
  shared with World: selecting a shot opens its scene there too.
- Shots panel: each scene in order with its shots (name and lens); + beside a scene adds "Shot N" (the default camera);
  right-click or Delete (with the panel focused) takes a shot out. With no scenes it says to make one in World.
- Camera view: the scene through the shot's camera, in the Sequence's frame shape with dark bars round it; the lens is a
  full-frame focal length across the frame's width (vertical field of view 2 atan(18 / (lens x aspect)), the frame's aspect
  from the Sequence's canvas). Dragging circles the camera round what it looks at, right-drag moves it, the wheel brings it
  nearer; the camera is saved (shot.update) once the mouse has rested 0.35 s, so a drag is one edit. Clicks select the cast,
  which the handle then moves, turns or scales as in World.
- Free view: its own orbit camera (the World viewport and both Shot views each keep theirs in the one SceneView); every
  shot of the scene is drawn as a wire frustum 0.8 m deep in the frame's shape with an up mark, the selected one orange.
  A camera is picked by clicking its frustum; its handle has Move (the target moves with it) and Turn (around up, the
  pitch and distance kept). "Camera from view" puts the shot's camera where the free view looks from. Home frames the
  scene and the cameras.
- Shot panel: name, lens (drag, or 18 / 24 / 35 / 50 / 85 / 135), camera position and target in metres, Camera from the
  free view, the frame size, Delete the shot; a selected placement's form above it.
- ux_shot.ps1: two shots of one scene seen through their cameras, a lens button, a camera-view drag saved, the free view's
  frustums and camera handle, Camera from view, + / Delete / Ctrl+Z, and World opening the same scene; then checks the
  lens and both cameras in the project.
- Not yet: a camera path (moves during a shot); the camera view's drag circles the target (no pan-and-tilt of the head
  alone); placements can not differ per shot.

## Step 4: guides into generation (approved 2026-12-14)

Goal: a shot's 3D decides the picture the video model starts from, so two shots of one scene agree on who stands where
and where the camera is. First proof: the same character in two shots from different angles.

What the installed models take (catalog_builtin.cpp, the models folder on this machine, read 2026-12-14):
- Video: MiniMax H3, FastH3 and Singularity v1/v2 accept start_image, end_image, voice, continue_from; Singularity also
  references. None takes a depth or control video. So the 3D reaches the video through the **first frame** (and the
  cast's references), not through a per-frame guide.
- Stills: Krea 2 Turbo and Z-Image Turbo. gen.image is text to image (plus Krea style images); it cannot start from a
  picture yet. No ControlNet or depth models are installed.

Route without downloads: render the shot -> image to image (the render as the start, part noise) with the cast's
references -> first frame -> H3 / Singularity with start_image and the cast's references -> take on the timeline.

- 4a. `shot.render` (Tool): draws a shot's guides off screen with the Raster at the Sequence's size: a colour render
  (each model in its colours, plain light), depth (near is light) and a mask per cast entry (from the object IDs). The Shot panel gets "Render guides" and shows them. Engine tests; ux_shot.ps1 grows a step.
- 4a as built:
  - `shot.render {project, shot, scene?, sequence?, width?, height?}` (engine_guides.cpp) draws with a Raster the engine
    makes on first use and keeps, with the models it has read (read again when the file changes). Writes colour.png
    (sky grey, a 120 m grey ground, models in their glTF colours as the viewport shows them), depth.png (8-bit inverse
    depth from the nearest to the farthest thing drawn, as depth estimators give it; the sky black; 8 bits because
    ComfyUI's LoadImage reads 8 bits) and mask_<placement>.png into <project>/.attome/guides/<shot>/, written over.
  - The answer lists each placement: in_frame, covers (share of the frame), box (0..1), distance_m, cut_by_edge; an
    entry with no 3D model is listed as not_drawn. So an agent can check a shot before generating.
  - The layout is shared code, so the guide is what the Camera view shows: gpu::stand (a model standing at its place),
    gpu::shot_camera (view, projection, near and far) and gen::lens_fov_y; the editor's viewport uses them too.
  - Shot panel: Guides, "Draw the guides" (marked when the shot, its blocking, a model or the frame changed since),
    the colour and depth pictures and a line per placement. Thumbs::forget reads a rewritten file again.
  - Tests: [world] "shot.render draws a shot's guides" (a box in the middle of a default shot, one 60 m aside not in
    the frame, an entry without a model not drawn, 85 mm covers more than 4x 35 mm); ux_shot.ps1 draws Close's guides.
- 4b. gen.image gains `start_image` and `strength` (VAE-encode the picture, sample with denoise = strength), for both
  image models; the mock engine too. Then a short lab run on this machine, recorded in FILM_LAB.md: strength 0.5-0.85,
  Z-Image against Krea, with and without the entry's portrait as a style image; does the layout survive and does the
  person look like the cast entry? What holds goes into a skill (as an option until it is solid).
- 4b as built: gen.image `start_image` and `strength` (LoadImage, ImageScale to the size with a centre crop,
  VAEEncode, KSampler denoise = strength), for both models and with Krea's style pictures. Without width and height
  it is made at about a megapixel in the start picture's shape. Lab (FILM_LAB.md experiment 56, files in
  attome-bench\results\lab-4b-guide-to-frame): the layout carries only in a band, Krea 2 about 0.6-0.7 (default 0.65,
  the most real) and Z-Image about 0.75-0.85 (default 0.8); above it the guide is ignored (the same picture for two
  different shots), below it the boxes stay. A box has no front (she faced away once): 4c should draw a front mark on
  a proxy, or say the facing in the words. Faces differ in every picture: identity is the references' job (4c).
- 4c. A clip made from a shot (designed and approved 2026-12-14). What exists: gen.create_clip makes a clip
  with a model, a prompt, the cast as Character nodes (`characters`: their pictures feed the references) and a start
  from another clip's frame; the ComfyUI provider already uploads a start_image given as a file path. Missing: a
  start picture from a file, a link from a clip to its shot, a prompt on the shot, the facing of each person.
  - c1. The shot gets `prompt` (what happens in it; shot.update / shot.create, the Shot panel's Prompt box) and
    `clip` (the generative clip made from it, set by c3).
  - c2. shot.render answers a `framing` sentence per placement in the frame, from the 3D: where in the frame
    (left / middle / right third), how much of the person shows (from the box: full figure, from the knees, the
    waist, the chest, a close-up), and which way they face from the camera's side (towards the camera, three
    quarters, in profile left or right, from behind), from the placement's turn against the camera's direction. A box
    has no front, so this is what tells the model which way someone faces (lab experiment 56); it also helps any model.
  - c3. `shot.generate {project, shot, prompt?, model?, image_model?, strength?, seconds?, megapixels?, seed?, run?}`
    (engine_guides.cpp, no change to gen_comfy.cpp):
    1. shot.render; 2. the first frame: gen.image from the colour guide, the words being the shot's prompt, the
    framing sentences and each placed entry's description, in the canvas's shape (Krea 2 at 0.65 by default);
    3. the clip: the first time gen.create_clip with `start_image` (new parameter: a picture file into the exposed
    start_image), `characters` = the placed entries in the frame that have pictures (their references), the prompt +
    framing; the model default MiniMax H3 Singularity (it takes references) when installed. The clip's media_ref
    keeps `shot` and the guides' stamp; the shot keeps `clip`. Again later: the same clip gets the new start picture
    and prompt and is run again, so the new video is another Take of it and the old ones stay (never overwritten).
    4. with run (default true) gen.run. The answer: the clip, the first frame's path, the framing, the job.
  - c4. Editor, Shot panel: Prompt box; model choice (video models that take a start picture); "Generate this shot"
    (shows the first frame as soon as it is made, then the job's progress); a "changed since" mark when the shot's
    camera, blocking or prompt changed after its clip was made; "Show in the timeline" opens Edit at the clip.
  - c5. Tests: engine ([world]: framing words for a front, a side and a back placement; shot.generate under the mock
    engine makes and re-runs one clip, two takes, the shot linked); gen.image under the mock engine writes the start
    picture tinted (so UI tests run without the models); ux_shot.ps1 generates a shot. Then a real run with ComfyUI
    in 4d.
  - Left for later: a front mark drawn on stand-in models (the words do it now); people placed differently per shot;
    a camera move.
- 4c as built:
  - Shots have `prompt` and `clip` (shot.create / shot.update / shot.get; rule G_WORLD checks both are text).
  - shot.render answers `framing` per placement in the frame and for the whole shot: the third of the frame, for a
    character how much shows (full figure; knees, waist or chest up; a close-up; the head out of the frame) from where
    its feet and the top of its model fall, and which way it faces (the camera, three quarters towards or away,
    profile facing frame left or right, the back), from its turn against the way to the camera.
  - gen.create_clip `start_image` (a picture file into the exposed start_image).
  - shot.generate (engine_guides.cpp): guides, the first frame (gen.image from the colour guide; the words: the prompt
    and the framing with each name expanded to its description) in <project>/.attome/frames/<shot>_<id>.png (a new
    file each time), then the clip: the first time made with the framing written as {Name} (the clip follows the cast),
    the placed cast in the frame with pictures as `characters`, and the shot's `clip` set in the same edit (one Undo);
    later the same clip's start_image, prompt and link replaced, so the run is another Take. The clip's media_ref keeps
    `shot: {id, layout}`, layout a hash of gen::shot_layout (camera, prompt, set, placements, their models). Default
    model: H3 Singularity, then H3, then FastH3 when ready, else any ready model that starts from a picture.
  - gen.image under the mock engine copies the start picture (or writes grey): tests need no image model.
  - Shot panel: Video section under the name: What happens (the prompt), Video model (Automatic or a ready model that
    starts from a picture), Generate this shot / Generate again with the job's progress or failure, the first frame,
    the takes, "The shot has changed since it was made" (layout hash), Show in the timeline. Lens and camera under it.
  - Tests: [world] framing words (front, profile right, back; waist-up close) and shot.generate under the mock engine
    (one clip, linked, two Takes, the first frame replaced); ux_shot.ps1 types a prompt, picks the mock model,
    generates and checks the prompt, the clip, its link and a Take, and now fails when the editor exits early.
  - Known: shot.generate makes the first frame before it answers, so the editor waits a few seconds (ComfyUI) on the
    click; the characters of a clip made earlier do not follow later blocking changes (only its picture and words do).
- 4d. The proof: one scene, one character, two shots (a wide and a close from another side); gen.check_take on both;
  the result and what it teaches into FILM_LAB.md and the film skill.

Risks and options for later:
- 4d as run (2026-12-14, FILM_LAB experiment 57, attome-bench/results/lab-4d-shot-proof): one cast entry with a Krea 2
  portrait and a box model, a lamp post, a wide 35 mm from the front and a 50 mm from her side, shot.generate on both
  with Singularity V1 at draft size, two rounds. Layout and facing held in 4 of 4 takes, to the end of the video; same
  coat and hair across the shots (her face too small in the wide at draft size to judge). About 40 s a shot.
  Problems: words heard in every take, even with "nobody speaks" in the words; the first frame decides more than the
  words (a gesture it invented stayed for the whole clip; the wide's frames came out half painted). Fixed on the way:
  shot.generate answers `job_id` at the top level, so `attome call` waits for the video like every other job Tool.
  Next ideas: let shot.generate make silent shots (no sound, or the sound of the place) and show the first frame for
  approval before the video in the editor.
- 4e. Shots without speech, and the first frame before the video (designed and approved 2026-12-14).
  What 4d showed and what was found reading the code:
  - A clip with no spoken line already has the model's sound muted in the mix (gen.create_clip sets audio.gain_db -96
    unless the prompt has a <d> line or a voice). So the words heard in 4d never reach the film: they are in the
    take's file, which gen.check_take listens to. What is left is a picture risk (a mouth that moves) and no sound at
    all where the shot should have the sound of its place.
  - The first frame decides what the video shows over the words (a gesture it invents lasts the whole clip), and
    making it is cheap (3-7 s) next to the video (about 35 s at draft size, minutes at full size).
  - e1. A shot's sound. Shots get `sound`: "none" (the default for a shot without a line: the model's sound stays
    muted, as today), "model" (kept at 0 dB) or "made" (after the take is made, sfx.from_video makes the sound of
    what happens in it, with its default negative "voices, speech, music, noise", and it is placed under the clip on
    an audio track, linked to the shot like the clip). shot.create / shot.update / shot.get carry it; shot.generate
    sets the clip's gain from it. "made" needs HunyuanVideo-Foley (installed here); when it is missing the shot says
    so and stays "none". Lines of dialogue in a shot are not part of 4e (later: the shot's lines and voices).
  - e2. gen.check_take on a muted clip: words heard in a clip whose own sound is muted (gain at or under -60 dB) are
    no longer a problem but a note, "words in the model's sound, muted in the mix: look whether a mouth moves", and
    `ok` stays true. A clip whose sound is kept keeps today's "silent" problem.
  - e3. The first frame as a step of its own. New Tool `shot.frame {shot, prompt?, seed?, image_model?}`: draws the
    guides and makes one first frame (a new file each time), stores it on the shot as `frame: {path, seed, layout}`
    (layout: the hash of gen::shot_layout when it was made) in one undoable edit, and answers the path and the
    framing. shot.generate then uses the shot's frame when its layout hash still matches, and makes one only when
    there is none or the shot has changed since (so agents keep the one call; `new_frame: true` forces a new one).
  - e4. The Shot panel: the Video section becomes two steps. "Make the first frame" (then "Another first frame", a
    new seed) shows the frame large with "made from the current layout" or "the shot has changed since"; "Make the
    video" is enabled once there is a frame and makes the take from it. The editor runs shot.frame on a background
    thread (the editor already compiles on one with std::async), with a spinner on the button, so the window no
    longer stops while the picture is made; the answer is applied on the main thread with refresh().
  - e5. Tests: [world] shot.frame stores and reuses the frame, a changed layout makes a new one, new_frame forces
    one; shot.generate with sound none / model sets the gain; gen.check_take turns "silent" into a note on a muted
    clip (mock engine, a take with words: the existing check tests show how). "made" is tested by a lab run with
    ComfyUI, not in the suite (it needs Foley). ux_shot.ps1: make the first frame, another, then the video; the
    panel does not freeze (the frame arrives while the script keeps clicking).
  - Chosen (2026-12-14): whether e1's "made" runs by itself after each take (slower: Foley takes about as long as the clip)
    or is a button under the take ("Make its sound"). Recommended: the button first, automatic once it proves
    reliable on a few shots.
- 4e as built:
  - Shots have `sound` ("none" default, "model", "made"), `frame` {path, seed, layout, image_model} and `sound_clip`;
    shot.create / shot.update take sound (update also sets the clip's own gain: 0 for model, -96 otherwise); G_WORLD checks them.
  - The engine runs every call on one thread, so a long call would stop the editor's 0.3 s project poll: shot.frame
    and shot.sound are jobs. Their work runs on a job thread; their edit is applied on the engine's thread through
    the finished queue (Finished.apply), and only then is the job done. jobs.get applies finished work before it
    answers, so "done" means the project has it (also when attome call waits).
  - shot.frame: guides at once, the picture as a job, then the shot's frame (and the prompt given) in one edit.
  - shot.generate reuses the shot's frame while its layout hash matches and no new_frame, strength or image_model
    is given (answers frame_reused); a new frame is kept on the shot in the same edit as the clip. The clip's own
    sound follows the shot's sound.
  - shot.sound: needs a Take and HunyuanVideo-Foley; sfx.from_video on the take's file (the shot's prompt as the
    sounds, voices left out), then media.import, timeline.edit (the earlier made sound deleted, the new one at the
    clip's start, gain to -30 LUFS) and the shot's sound_clip/sound, grouped by one task_id: one Undo.
  - gen.check_take: words heard in a clip muted at -60 dB or lower are a note (`notes`), `ok` stays true.
  - Shot panel: What happens, Sound (No sound of its own / The video model's sound / Made from the picture), Video
    model; "1. The first frame": Make the first frame / Another first frame (a new seed), the picture, "made from
    the shot as it is now" or "changed since"; "2. The video": Make the video (enabled once the frame is current),
    progress, takes, Show in the timeline; with sound "made" and a take: Make its sound (again). The editor follows
    shot.frame / shot.sound jobs (poll_shot_job) and refreshes when they end: no call waits on the picture.
  - Tests: [world] frame kept and reused, undo, a changed camera or new_frame makes a new one, the sound choice
    sets the clip's gain, shot.sound refuses without a take or Foley. ux_shot.ps1: sound choice, first frame,
    another, the video from the kept frame (start_image = the shot's frame, gain 0).
  - Lab (4d project, ComfyUI): shot.frame with Krea 2 in 8 s; shot.sound on the side shot in 25 s, no words heard
    in it (asr.transcribe), placed at the clip's start on its own audio track at -7.3 dB (made at -22.7 LUFS).
  - gen.check_take on the 4d takes (muted): ok, with the note.
- A box or a rough model gives image to image little to hold: layout and camera carry, the look must come from the
  references. A real 3D model per cast entry (image to 3D, or Blender) makes it better; that is a separate step.
- If image to image cannot keep the layout at a strength that changes the look enough, a depth ControlNet for Z-Image
  is the next thing to try. It is a download: list the files and sizes and ask first.
- A camera path (a move during the shot) needs a guide video, which these video models do not take; later.

## Step 5: stand-ins that look like the cast (design 2026-12-14, approved)

Why: in 4b-4d a red box stood for a person. Image to image keeps what the guide shows, so it kept the place and the
facing the words gave, but nothing more: a box has no front, no head, no pose, no hair or skin colours. The video then
keeps whatever the first frame invented (4d: a hand to the forehead nobody asked for). A stand-in shaped and coloured
like the person should carry the pose, the facing and the main colours into the first frame by the picture itself.

Found reading the code: the glTF reader takes the first material's base colour for the whole model (2c), so a model
draws in one colour. No image-to-3D model is installed (TRELLIS / Hunyuan3D would be downloads: not in this step).
Blender 5.2 is installed but not needed: the engine can write the stand-in itself.

- 5a. Colours per part. gltf.cpp gives each primitive its own material's base colour; Raster draws it. Test: a .glb
  with two coloured primitives draws both colours. (Small; needed by everything below and by any real model.)
- 5b. The lab, before the stand-in is built into the engine: a Python script writes a mannequin .glb (head with a face
  plate and nose so it has a front, hair as a cap or to the shoulders, neck, torso, arms, legs, feet; skin, hair, top,
  bottom and shoe colours) in three poses (standing, sitting on a box, one hand raised). In the 4d project Mara's box
  is swapped for it; shot.frame on both shots, two seeds, against the box frames of 4d. Judged: does she face the
  way the 3D says without the words saying it, do her coat and hair colours carry, does the pose carry (sitting,
  the raised hand), does the post stay where it is. FILM_LAB experiment 58. Go / no-go for 5c.
- 5c. The stand-in in the engine (if 5b says go). gen::stand_in(spec, pose) writes the .glb (cached by spec and pose
  under .attome/stand_ins). A cast entry without a model gets `stand_in: {height_m, build, hair, colours: {skin,
  hair, top, bottom, shoes}}` (character.create / update; defaults from the kind: a person 1.7 m). A placement gets
  `pose`: standing (default), walking, sitting, arms crossed, hand raised, hand to the face, looking down; the 3D is
  the pose, and the framing words name it ("sitting"). A real model, when given, wins over the stand-in.
- 5d. Editor: the cast entry's Properties get a Stand-in section (height, build, hair, five colour swatches); the
  World placement form a Pose list; the viewport and the Shot views draw the stand-in.
- 5e. Tests: [raster][gltf] per-part colours; [world] stand_in and pose in the project and in shot.render (the
  mask and box of a sitting person are lower); ux_world.ps1 sets a colour and a pose; then the 4d proof run again
  with stand-ins (experiment 59) to see what changed against the boxes.
- 5a as built (2026-12-14). `load_gltf` gives `parts`: runs of the mesh's corners, each with its material's base colour
  (neighbouring primitives of one colour are one part); `color` stays, the first part's. `DrawItem` gains `first` and
  `count` (corners; 0 = all), drawn with vkCmdDrawIndexed / vkCmdDraw from there, so a model is one mesh on the GPU and
  one draw per part, all with the placement's ID (the masks are unchanged). shot.render and the viewport draw each
  part in its colour; the selection tint goes on every part. Tests: [raster][gltf] (two materials, three primitives:
  two parts, the right ranges and colours) and [gpu][raster] (the box's front face alone; a range past the end draws
  nothing). Full suite passes; ux_world PASS, its captures looked at.
- 5b as run (2026-12-14, FILM_LAB experiment 58, `attome-bench/results/lab-5b-stand-ins`). The figure (a Python
  writer, about 30 ellipsoids, tubes and boxes in six colours) draws well in the guides. In the frames:
  - the pose did not carry from the 3D alone (0 of 8 at Krea 0.65); named in the words it did (hand raised 2 of 2,
    sitting 3 of 4). Strength 0.5 carries more of the figure but makes flat, painted pictures with props drawn twice.
  - the figure did fix the size and the look of the close shot: the box became a slab filling the frame (2 of 2), the
    figure gave the right height and a photographic frame (6 of 6).
  - facing and colours: the same as with the box (the words carry them).
  Decision: go for 5c as designed, and the framing words must name the pose (it is the words that make it; the
  figure keeps the size, the place and the props' places true). Strength stays 0.65.
- 5c-5e as built (2026-12-15).
  - `gen/stand_in.hpp`: `uses_stand_in` (a character without a model), `stand_in_spec` (the defaults filled in:
    1.7 m, medium build, short hair, top to the hip, grey clothes), `stand_in_problem` (the rules, G_CAST in
    check_cast), `stand_in_glb` (the lab's figure in C++: about 30 ellipsoids, tubes and boxes, six colours, as tall as
    height_m to the top of the hair) in seven poses, and `stand_in_file`, which writes it once under
    `.attome/stand_ins/<pose>_<hash>.glb` (written beside it and renamed, so the editor and the engine never read
    half a file). A placement's `pose` is checked in check_world; the stand-in is part of a shot's layout hash.
  - Tools: character.create / update take `stand_in` (update merges fields and colours; null goes back to the
    defaults); character.get lists the stand-in in use (null with a model). scene.create place and scene.update move
    take `pose`; scene.get lists it.
  - shot.render draws the stand-in in the placement's pose. The framing words name the pose ("Mara is in the middle of
    the frame, sitting, ..."). And, from experiment 59, a pose sentence goes first in the prompts of the first frame
    and of the clip: `pose_sentence` ("Mara sits on the bench.", "Mara raises the right hand high, palm open."); a
    sitting person sits on the nearest prop placed within a metre. shot.render answers it as `poses`. Said only at the
    end the wide stood 4 of 4; said first with the seat named it sat 4 of 4 and the video held it.
  - Editor: the cast entry's Properties have a Stand-in section (height, build, hair, top length, five colour
    swatches) while it has no model; the placement form has a Pose list; the viewport (lineup and scenes) and the
    Shot views draw the figure. The Scale handle on a stand-in changes its height.
  - Tests: [world] stand-ins and poses (the Tools, the file and its parts and height, a sitting figure's box lower in
    the frame, the pose sentence and the seat, Undo, a real model winning), and the rule checks; ux_stand_in.ps1
    (height typed, hair and top picked, a placement set to sitting, the figure seen in World and Shot; captures looked
    at). Colours are set through the Tools in the test: the colour picker's popup is not driven.
  - Left for later: a seat other than the nearest prop (a person sitting on the ground, or on another person's
    bench), the pose sentence for several people in one shot ordered by who matters, hands and fingers.
- Not in this step: colours read from the portrait by themselves (could come later from a vision model), hands and
  fingers, a camera move during the shot, image-to-3D models.

## Step 6: the Agent panel (design 2026-12-15, approved with option C)

The goal: in any workspace, type "put Mara on the bench, sitting, and make shot 2 a close-up from her left", watch the
agent do it with the same Tools, see the edits appear in the viewport, and undo the whole turn in one step.

What exists: the engine has no language model of its own (no `llm` provider is built yet; MASTER_PLAN lists an
OpenAI-compatible adapter and a native Anthropic one, neither written). It does have `attome mcp --stdio`, which serves
every Tool to an agent program, and the editor already shows edits made by others as the revision moves. The skills
(`skill.list`/`skill.get`) are written for a strong agent.

### 6a: who answers (the choice to make)

| Option | What it is | For | Against |
|---|---|---|---|
| A. An agent program over pipes (recommended first) | The editor starts the user's agent program as a child process, with Attome's MCP server as its only tool source, and reads its answers as a stream. First program: Claude Code (`claude -p --input-format stream-json --output-format stream-json --mcp-config <attome mcp --stdio>`), which is installed here | Small to build (the loop, the tools and the skills already exist); strongest agent; the same path as an outside agent, so what works in the panel works from the terminal | Needs the user's own Claude account (it is not a key Attome asks for, but it is an account); not offline |
| B. A local model, loop run by the engine | An `llm` provider (OpenAI-compatible: Ollama, LM Studio, llama.cpp server that the user runs; later a managed runtime over pipes) and an `agent.*` Tool set in the engine that runs the tool loop itself | Offline, no account; fits the "no API keys" rule best | Much bigger (the tool loop, context, a small Tool set for weak models); local models are weak at long tool use (MASTER_PLAN risk 8); a model download |
| C. Both behind one panel | The panel talks to an "agent backend"; A first, B added later as a second backend | The panel and the turn/undo design are built once | B still has to be built later |

Recommendation: C, building A now and leaving B for a later step. The panel is the same either way; only the
backend changes.

### 6b: the panel

- A dockable window "Agent" in every workspace (Edit, World, Shot, ...), docked at the right under Properties by
  default, toggled with a key (Ctrl+L) and in the View menu.
- A conversation: the user's messages; the agent's text; each Tool call shown as one collapsed line ("scene.update:
  moved Mara, pose sitting") that opens to its parameters and answer; images the agent looks at shown small.
- A text box at the bottom; Enter sends, Shift+Enter is a new line; Stop ends the turn (the child is stopped; a job it
  started keeps running and is shown as a job).
- Context goes with each message, short and visible as chips above the box: the open project, the workspace, the
  selection (a cast entry, a scene, a placement, a shot, timeline clips). A chip can be removed before sending.
- One conversation per project, saved in the project folder (`.attome/agent/<id>.jsonl`), so it is there after a
  restart; "New conversation" starts another. It is not part of the project document and not in Undo.

### 6c: a turn is one Undo step

- Every edit the agent makes in a turn is grouped: the panel asks the engine to open a group before the turn and close
  it after (`history.group_begin` / `history.group_end`, or a group id passed to the MCP session; whichever the history
  module allows with less change: to be checked first). "Undo" in the editor then takes back the whole turn; History
  shows it as "Agent: <the first words of the message>".
- If the history module cannot group across separate calls, the fallback is a "Undo this turn" button on the turn,
  which undoes back to the revision before it.

### 6d: safety and limits

- Only Attome's Tools are given to the agent (no shell, no file writes outside them); `models.fetch`,
  `comfyui.install` and `blender.install` (downloads) ask in the panel before running, with the size.
- Long Tools (generation, render) already are jobs; the panel shows their progress and does not block.

### 6e: tests

- Engine: the group/undo of a turn (several edits, one Undo), and the conversation file.
- UI (mock engine): a fake agent program that prints a fixed stream (text, two Tool calls, an answer) stands in for
  Claude Code, so ux_agent.ps1 checks the panel, the chips, Stop and one-step Undo without a network or an account.
- By hand once with Claude Code: the sentence in the goal above, in the World workspace, captures looked at.

Not in this step: voice input, the agent drawing on the viewport, several agents at once, a local model (option B).

### Step 6: as built

- Where the agent runs: in the engine, as a job, not in the editor. `agent.send {project, message, context?, conversation?, new?}`
  starts the agent program and answers job_id, conversation, turn and task; `agent.read {project, conversation?, after?}` gives the
  events from an index on, whether a turn is running (and its job), and the project's conversations; `agent.status` says whether a
  program was found. So the command line can do it too, and the engine tests run it.
- The program: `ATTOME_AGENT` (a path; a .cmd runs through cmd.exe), else Claude Code (`claude.exe` on the PATH or in
  `%USERPROFILE%\.local\bin`, or the npm `claude.cmd`). It is started in the project folder with `-p --output-format stream-json
  --verbose --tools "" --strict-mcp-config --mcp-config {attome: attome.exe mcp --stdio} --allowedTools mcp__attome
  --append-system-prompt <the project and the rules> --disallowedTools <downloads, agent_send> --session-id|--resume <uuid> -- <the
  message>`: no built-in tools (no shell, no files), only Attome's. The first turn makes the session (a UUID kept in the conversation
  file); later turns resume it. stdin is empty; stdout and stderr are read line by line; the program and what it starts are in a Windows
  job object, so Stop ends them all.
- A turn is one task: the engine sets `ATTOME_TASK=agent_<conversation>_<turn>` in the program's environment; `attome mcp` and
  `attome call` add it to every call as `task_id`. In the engine, a call's `task_id` now also tags every edit the Tool makes through
  its own patches (scene.create, shot.update, ...), not only project.patch. `project.undo` / `project.redo` take `whole_task: true`:
  the ChangeSet and the ones next to it in the same task. The editor's Undo and Redo always pass it, so the two edits of shot.sound
  (already one task) also go back together now.
- The conversation file: `.attome/agent/<cv_id>.jsonl`, one event a line: start (session, title), user (text, context, task), session,
  text, tool (id, name as `scene.update`, input), result (id, ok, text, images), log (lines that are not the stream), done (ok, text,
  steps, cost_usd, stopped). A program that ends without a result gives a done with its last lines ("Please run /login").
- Downloads: models_fetch, comfyui_install, blender_install and ytdlp_install are not given to the agent at all (instead of asking in
  the panel): the prompt tells it to name what is missing with its size, and the user gets it in the editor. video_fetch stays (a
  video the user asks for by its address).
- The panel: View > Agent or Ctrl+J, in Edit (under the Inspector), World (under Properties) and Shot (under the Shot panel): one
  window per workspace (`Agent##edit`, `##world`, `##shot`), docked by splitting that panel the first time, all showing the same
  conversation. Not in the Workflows workspace. A header with Conversations (New conversation, the earlier ones by their first words)
  and x; the conversation (the message in a box with the lines that went with it; the agent's text; each Tool call one line with a dot,
  green done, red refused, orange running, a click opens its parameters and answer; "Stopped." or the error in red; "Undo this turn"
  while the turn's edits are the newest); chips for the context (workspace, open scene, selected placement / cast entry / shot / clip,
  the playhead in Edit), shown without IDs and sent with them, each with an x to leave it out; the box (Enter sends, Ctrl+Enter a new
  line: Dear ImGui has no Shift+Enter there) and Send or Stop. The History panel writes "Agent: " before the agent's edits. Polls
  agent.read every 0.25 s while a turn runs, every 2 s otherwise. Off by default (it takes room from the panel above it).
- Tests: [agent] (the edits of one task undone and redone together, an internal patch joining the task, a call after it not; a turn
  with a stand-in .cmd: the events in order, the task in the program's environment, the next turn in the same conversation, new: true,
  conversation names refused; a program that stops without answering; Stop of a running turn under cmd.exe in under 5 s; no program).
  ux_agent.ps1 (World: Ctrl+J, the chips, one taken off, a message, two real edits made by the stand-in with attome call, the Tool line
  opened, Undo this turn takes both back and only them, a running turn stopped, the panel in Shot and Edit; captures looked at).
  By hand with Claude Code 2.1.347 from the command line: two turns in one conversation (resumed), two character.create calls tagged
  with the turn's task, one project.undo whole_task took both back. About $0.30 a short turn.
  And in the editor (World, the scene Pier open, a Bench prop and Mio standing): "Put Mio on the bench, sitting, and make the shot Wide a
  close-up of her from her left." One turn, $0.16: scene.get, character.get, scene.update (moved onto the bench, sitting),
  shot.update (85 mm, at her left at seated head height), shot.render to look, one more shot.update, shot.render. The figure sat down in
  the viewport while the agent worked; the three edits were one task in the History. The agent said by itself that the Bench has no 3D
  model, so the guides do not show it. The panel shows the agent's Markdown without its ** and a Tool line's IDs by their names.
- Left for later: pictures the agent looked at are only counted, not shown; the context does not yet say which frame of the
  timeline is shown or what the Shot camera sees; a local model (option B).

## Step 7: stand-ins for props and places (design 2026-12-15, approved 2026-12-15, built 2026-12-15)

The gap: a prop or a place without a 3D model is not drawn (`not_drawn: "no 3D model"`). In the Step 6 run the agent sat Mio "on the
bench", but the guides had no bench, so the image model is not told where it is or how big; the first frame would invent one. People
have stand-ins since Step 5; things and places should have them too, so that 3D stays the source of truth for everything in a shot.

What the labs already say: a plain coloured box works for a thing (experiment 56: a thin black post became a lamp post; 59: a bench
box gave the seat and the video held it). A box for a person failed (a slab), which is why people got a figure; things are mostly
boxes and cylinders anyway.

### 7a: the shapes (engine, like 5c)
- A prop without a model gets `stand_in: {shape, size_m: [width, height, depth], colour}`. Shapes, each built from boxes and
  cylinders and sized to `size_m`: `box`, `cylinder`, `bench` (seat and legs, a back), `chair`, `table`, `post` (a thin pole, a lamp
  on top when `lamp: true`), `door`, `car` (a body and a cabin), `tree` (a trunk and a crown). Default: box, 0.5 m, grey.
- The shape is guessed once from the name and description when the entry is made ("Bench" -> bench 1.6 x 0.85 x 0.5, "lamp post"
  -> post 0.25 x 3.5 x 0.25), from a small table of words in the engine; the user or the agent changes it. Nothing is guessed later.
- A place (location) without a model gets `stand_in: {shape: ground | room | street, size_m, colours}`: a ground plane, or a floor
  and three walls (a room), or a road with two pavements (a street). When a scene's set is such a place it is drawn round everything.
- Files: `.attome/stand_ins/<shape>_<hash>.glb`, as for people; the scene and shot hashes include the spec. Rules: G_CAST for a bad
  shape, size (0.05-50 m) or colour.

### 7b: the words
- The framing words already name what is in frame; a stand-in prop is named by its entry's name and description, as a modelled
  one is ("a wooden park bench on the right").

### 7c: the lab (before 7d is fixed; ComfyUI, no download)
- The Step 6 scene (Mio sitting on a Bench prop, the close-up and a wide) with: no bench; the bench stand-in grey; the bench stand-in
  in its colour (wood brown). And a street place stand-in under a wide. Krea 2 first frames at the strength of Step 4; 4 seeds each.
  Questions: is the bench where the box is, its size right, does she sit on it; does a grey shape stay grey (a bad sign) or become
  wood from the words; does the street ground help or flatten the picture.
- The answer sets the defaults (colour from the description or grey; places on or off by default).

### 7d: the editor
- Properties of a prop or place without a model: a Stand-in section (Shape list, the three sizes in metres, a colour swatch); the
  Scale handle changes the size. The viewport, lineup and Shot views draw it.

### 7e: tests
- [world]: each shape's file (parts, its size to 1 cm), the guess from names, the rules, Undo, a model winning, a set drawn round a
  scene, the shot hash changing with the spec. ux_stand_in_props.ps1: a Bench made, its shape and size changed in Properties, seen
  in World and Shot; captures looked at.

Not in this step: shapes from a picture (image-to-3D), more than these shapes, textures.

### As built (2026-12-15)
- **Engine** (`atm_gen/stand_in`): `kThingShapes` (box, cylinder, bench, chair, table, post, door, car, tree) and `kPlaceShapes`
  (ground, room, street); `thing_glb` (parts body, dark, light: a bench's seat and back in its colour, the legs darker; a post's lamp
  light) and `place_glb` (parts floor and walls: a room's three walls, a street's pavements). Each is the size asked to a centimetre
  and stands on the ground. Files `.attome/stand_ins/thing_<shape>_<hash>.glb` and `place_<shape>_<hash>.glb`. `uses_stand_in` is now
  any entry without a model, so shots draw them and name them in the framing words as a modelled entry is.
- **The guess** (`guess_stand_in`): once, on `character.create` (and when the kind changes) from the name, else the description; a
  longer phrase of the description with the name's word goes over it ("Lamp", "a street lamp": a post). A bare "lamp" is a small lamp,
  not a street lamp. A colour word ("wooden", "iron", "red") sets the colour. What is given in `stand_in` goes over the guess ("a grey
  bench": the guessed bench, grey). A new `shape` without `size_m` takes that shape's size.
- **Rules** (G_CAST, per kind): a thing's shape, size (0.02-50 m), colour, `lamp`; a place's shape, size (0-200 m), `colours` floor,
  walls, ground, road, pavement; a person's fields are refused on a thing and the other way round.
- **Editor**: Properties of a prop or place without a model has a Stand-in section (Shape, Size width/height/depth in metres, the
  colour swatch, or a place's two; "A lamp on top" on a post). The viewport's Scale handle on a thing's stand-in scales its size. In the
  Cast lineup a place drawn by its stand-in is not lined up (a 30 m ground made everyone tiny): it is drawn round the lineup while it
  is selected, as a scene's set is. Under a set the grid is drawn 5 cm lower (it fought the floor in the depth test).
- **Lab** (experiment 60, `attome-bench/results/lab-7c-thing-stand-ins`): the bench stand-in gives the seat (side 8 of 8, against a
  made-up seat each time without it; wide 3 of 4 against 1 of 4); the colour of the shape does not decide the material, the words do,
  so the default stays the colour guessed from the words, else grey. The street set changed little when the prompt names the street; it
  stays on when a scene has a set (it costs nothing and gives the camera a floor and walls to place).
- **Tests**: [world] "a thing or a place without a model stands in as a simple shape of its size" (the guesses, the Tools, the rules,
  every shape's file and size, a shot drawing and naming the bench, the layout hash changing with the spec, Undo, a room as a set);
  two older checks changed (a place without a model is now drawn; a prop now has a stand-in). UI: `ux_stand_in_props.ps1` (a Bench
  changed to a 2.2 m table in Properties, a Kitchen room as the set, seen in World, the lineup and Shot; captures looked at).

## Step 8: a scene as a sequence (design 2026-12-15, approved 2026-12-15, built 2026-12-15)

The goal is consistent video across cuts, and today each shot is made on its own. A scene's shots already share the cast, the set
and the blocking; this step makes the whole scene in one go, cut in its order, and says where a cut is likely to look wrong.

### 8a: scene.generate (engine)
- `scene.generate {project, scene, shots?, model?, seconds?, megapixels?, seed?, new_frames?, check_only?, sequence?}`: every shot
  of the scene in `shot_order` (or the ones named), as one job. The first frames that are missing or out of date are made on the
  job's thread, one after another (`gen.image`, as `shot.frame`); then, on the engine's thread, each shot gets its clip as
  `shot.generate` would (a shot with a clip keeps it and gets a new Take), and one `gen.run` makes the videos. The job follows that
  run to its end, so `jobs.get` of the scene job is the whole progress; cancelling it cancels the run.
- The clips go on the timeline in the scene's order: a new clip right after the clip of the shot before it (or at the end of the
  track for the first one), a clip that is already there stays where it is.
- Every edit of the run is one task: one Undo takes back the frames, the clips and their places.
- Fails at once, before anything is made, when a shot has no words, no video model is ready, or the scene has no shots.

### 8b: the cuts (engine, words only, nothing is blocked)
- `gen::scene_cuts(scene, cast, aspect)`: for each cut between two neighbouring shots:
  - **the line**: with two or more people in the scene, the cameras of the two shots on the two sides of the line through the
    first two of them: "they swap sides on screen".
  - **a jump**: the two cameras almost the same (under 0.5 m apart, lenses within 1.3 times, looking within 15 degrees): "the cut
    will look like a jump; move the camera or change the lens".
  - **someone missing**: a person in the frame of the shot before and not in this one, and back in the shot after it.
- `scene.generate` answers them as `cuts`; `check_only: true` answers only them and the shots it would make.

### 8c: the editor
- "Generate the scene" on a scene's Properties (World) and above the shot list (Shot workspace). It shows the cuts the engine found
  and the number of shots, then Generate; progress per frame and per video; the clips are in the Edit timeline when it is done.

### 8d: the lab (ComfyUI, no download)
- The pier scene with three shots (a wide, her side, a close-up), video end to end, cut together; does the bench, the lamp, her coat,
  her place stay the same across the cuts. In `attome-bench/results/lab-8d-scene-sequence` and the lab record.

### Tests
- [world]: shots made in order and placed one after another, a shot with a clip kept in its place, the frames reused when the
  layout did not change, one Undo, the cuts (each of the three found, none for a good pair), check_only making nothing, the early
  failures. UI: `ux_scene_generate.ps1` (the button, the cuts shown, the clips in the timeline) with the mock engine.

Not in this step: a length per shot (one `seconds` for all; the timeline trims), camera moves (Step 9), dialogue across shots.

### As built (2026-12-15)
- **Engine**: `scene.generate` in `engine_guides.cpp`. On the call: the shots in order (`gen::shots_in_order`, `shots` limits
  them), the cuts, and what each shot needs (shot_work: a shot without words fails it at once, as do no model, a scene without shots,
  and a run of the project already going: G_BUSY). The job's thread makes the missing or out of date first frames with gen.image
  (progress "Making the first frame of X (i of n)"), then one Finished.apply on the engine's thread puts the frames on their shots,
  calls shot_generate (run false) for each in order with `at` = the end of the clip before (shot.generate now passes `at` to
  gen.create_clip), and starts one gen.run over the clips. The thread finds the run's Job and follows it (its progress and words
  become the scene job's; cancelling the scene job cancels the run; a failed run fails it). All the edits of the apply carry one task
  (the caller's task_id when there is one, else `scene_<id>`), so project.undo whole_task takes the run back in one step.
  Nothing changed and no new seed: gen.run finds the clips up to date and makes no new Take (as gen.run always does).
- **The cuts**: `gen::scene_cuts(scene, cast, aspect)` in atm_gen/world: line (the sides of the two cameras of a cut, from the line
  through the first two people placed; both cameras at least 0.3 x the distance between them off the line), jump (under 0.5 m, lenses
  within 1.3 times, 15 degrees), missing (a person seen at their feet, middle or head in the shots before and after and not in this
  one). Computed on the shots that are made, in their order.
- **Editor** (`app_scene_gen.cpp`): "Generate the scene" under a scene's form in World and under each scene's shots in the Shot
  workspace. It asks first (check_only): the shots in order, the cuts in amber ("To look at before (the shots are still made)"),
  Generate / Cancel. While it runs, the button's place shows a progress bar, the job's words and Stop; the end is said in a toast. The
  Shot panel's video model choice is used for every shot.
- **Lab** (experiment 61, `attome-bench/results/lab-8d-scene-sequence`, `pier_cut_v1.mp4`): a three-shot scene from stand-ins only
  cuts together: the bench, the lamp, her face and coat and the light hold across the cuts; 155 s for the scene.
- **Tests**: [world] "scene.generate makes a scene's shots in order..." (the three kinds of cut and none for a good pair, check_only
  making nothing, the early failures, four shots made and placed one after another, frames reused, a new seed giving each clip a second
  Take, one Undo of a run). UI: `ux_scene_generate.ps1` (the question with a jump, Cancel, Generate from the Shot workspace with its
  progress, the clips in order in the timeline; captures looked at).

## Step 9: camera moves inside a shot (designed and built 2026-12-15)

A shot's camera is still: video models move the camera only when the words ask, and then as they like. The 3D knows the exact path,
so a move can be planned like the blocking: where the camera starts, where it ends, and the words and pictures that say so.

### 9a: the data
- A shot keeps `camera` (the start) and may have `camera_end` ({position, target, lens_mm}, the same rules; null takes it away).
  The path between them is straight, or an arc round the target when the target stays and the distance to it stays within 10 %
  (an orbit, not a cut through the middle). shot.create / shot.update take it; the layout hash includes it (a new frame and video).

### 9b: the words
- The engine names the move from the two cameras, in the words of film: push in / pull back (nearer to or further from what it looks
  at), track left / right (sideways), crane up / down, pan / tilt (turns where it stands), arc round (an orbit), zoom in / out (the
  lens), and how fast (slowly / steadily) from the distance and the shot's length. Several at once are said together ("the camera
  slowly pushes in and cranes up"). And how it ends: the framing words of the end camera ("ends on Mara from the waist up").
- Where they go in the prompt (first, as the pose in Step 5, or after the action) is a question for the lab.

### 9c: the end frame (an option per shot, the default from the lab)
- `shot.render {at: "end"}` draws the end camera's guides. With `end_frame: true`, shot.generate (and scene.generate) also make an
  end frame from them (gen.image, the same words and seed as the first) and give it to the video model as `end_image`.
- The risk: two pictures made apart may not agree (another face, another bench), and the video morphs between them. The lab says.

### 9d: the editor
- Shot panel, Camera: "Start" and "End" (End adds one, from the start a little nearer; "No move" takes it away); the fields and the
  handle edit the one chosen. The free view draws both cameras and the path between them. The camera view has a slider that plays
  the move (the guides and the framing words at that point), so the move is seen before anything is made.
- The Shots list shows a move as an arrow beside the lens.

### 9e: the lab (ComfyUI, no download)
- The pier: three moves on Mara on the bench: a push in on the wide (35 mm, 6.5 m to 3 m), an arc of 40 degrees round her from her
  side, a crane up and back. Each with the words only and with words and an end frame, 2 seeds: 12 videos of 5 s (about 10 min).
  Questions: does the camera move as asked, does it end where the end camera is, does the end frame make it morph, where the move's
  words work best in the prompt.

### 9f: tests
- [world]: camera_end kept and checked, the path (straight and arc) at a few points, the move's words for each kind and for two at
  once, the layout hash changing, the end guides, an end frame passed as end_image (mock), Undo. UI: `ux_shot_move.ps1` (End added,
  moved with the handle, the slider playing the move, the arrow in the list; captures looked at).

Not in this step: more than two keys (a path through several points), a camera that follows someone walking, handheld shake.

### As built (2026-12-15)
- 9a: `camera_end` on a shot (shot.create / shot.update; null takes it away; checked like `camera`), in the layout hash.
  `gen::camera_at(shot, t)` gives the camera at any point: an arc round the target when the target stays (5 cm), the ground distance
  stays (10 %) and it turns more than 5 degrees, else a straight line; the lens goes evenly in field of view. shot.get / shot.list
  answer `move` (the words at 5 s).
- 9b: `gen::camera_move_words(shot, seconds)`: arcs round left / right (with crane up / down), else push in / pull back, track,
  crane (over 0.3 m); pan / tilt only when the camera stays where it is; zoom in / out (lens x1.15); "slowly" under 0.6 m/s and
  12 deg/s. In the video prompt after the action (`move_words: "first"` puts them first), then "At the start: ... At the end: ..."
  (the framing of both cameras). The end framing is not said as its own sentence beyond that.
- 9c: `shot.render {at: "start" | "end" | 0..1}`; `end_frame: true` on shot.generate / scene.generate makes an end picture from
  the end guides with the first frame's seed (kept as the shot's `end_frame`, made again when the layout changes) and passes it as
  `end_image`. gen.create_clip checks that the model takes an end image. **Off by default: the lab (62) found it hurts.**
  A gap found by the lab: the ComfyUI graph for the reference models (Singularity) dropped `end_image`; it is now a
  `MiniMaxH3AddGuide` at frame -1 chained after the start guide (comfy test).
- 9d: Shot panel, Camera: "Add a move" (an end a third of the way nearer), then Start / End (which camera the lens, the fields, the
  view and the handle edit), "No move", the move in words, a slider and Play (5 s) along the move in the camera view. The free view
  draws the other end as a second camera; a click on it edits that end. The Shots list shows an amber arrow beside the lens.
  Not done: a drawn line for the path between the two cameras in the free view.
- 9e (FILM_LAB 62): push in and arc round said in words are done by the model in 4 of 4 each; the crane (pull back and crane up) is
  only a small pull back, no rise. With an end frame the video jumps or morphs to a different picture (another bench, another
  framing) in 6 of 6; the crane's end frame kept the guide's bare grey ground. `move_words: "first"` was not tried.
- 9f: [world] test (59 checks); comfy graph test; `ux_shot_move.ps1` (add, End lens apart from the start, slider, free view with
  both, No move, Ctrl+Z).
- Next for moves: an end frame made from the first frame (an edit of it, not a new picture) so they agree; words for a crane.

## Step 10: people who move in a shot (designed and built 2026-12-15)

Today a placement is one moment: where a person stands, which way they face, their pose. When a shot asks for a walk the video model
invents the path, the speed and where they stop, and the next shot does not know where they ended. The 3D can say all of it.

### 10a: the data: the scene's action, and the part a shot shows
- A placement may have `end`: {position?, turn?, pose?} (what it leaves out stays as at the start; null takes it away). The scene's
  action is every placement going from its start to its end, together: a straight walk on the ground, then the turn, then the pose
  ("walks to the bench, turns, sits down"). Only people walk; a thing with an end is carried or pushed, said as such (later).
- A shot shows a part of the action: `span` [from, to] (0..1, default [0, 1], the whole of it). Coverage, the way films are shot:
  each shot sees the same walk from its own camera, and the cut decides which part of it each one shows.
- `gen::placement_at(scene, placement, t)` gives where it is at t; shot.render / the guides at `at` use the shot's span (the
  shot's start is the action at span.from, its end at span.to). The layout hash includes `end` and `span`.

### 10b: the words
- From the start and end, in the shot's own seconds over its span: "Mara walks to the bench and sits down." Walks slowly / walks
  / hurries / runs from the speed (under 0.8, to 1.8, to 3 m/s, above); "to <a placed thing>" when she ends within 1 m of it, else
  by the camera: towards the camera, away from it, from left to right across the frame. Turns are said when over 45 degrees
  ("turns to the sea" when she then faces a placed thing or the set's side). A pose change: sits down, stands up, kneels.
- In the prompt: the start pose first, as Step 5 found (a picture model takes a pose said first), then the action, then the
  movement, then the camera's move (Step 9). A shot whose span holds no movement says only the pose at its span (a shot after the
  walk shows her sitting).
- A check (no refusal): a walk faster than 3 m/s, or a pose change in under a second of the shot, is said as "this will look rushed".

### 10c: the scene as a sequence (Step 8, with the action)
- A new cut kind, "repeat": two shots in a row both show a part of the action where someone moves (she walks to the bench twice).
  "Generate the scene" offers to split the action over the shots in order (each gets an equal part, or by their lengths); the
  agent does the same with `shot.update {span}` or `scene.generate {split_action: true}`.
- Each shot's first frame is made at its span's start, so the shot after the walk starts with her at the bench.

### 10d: the editor
- World and the Shot free view: a selected person gets "Add where they go" (an end 2 m in front of them), then Start / End like the
  camera (the fields, the pose and the handle edit the one chosen); the end is drawn as a faint figure, with a line on the ground.
- One slider plays the shot: the camera's move and the people's together, over the shot's span; the scene's slider in World plays
  the whole action.
- The Shot panel: "Shows the action from __ to __" (two values); the Shots list marks a shot that holds movement.

### 10e: the lab (ComfyUI, no download)
- The pier: Mara walks from the lamp to the bench and sits down. (1) one wide shot of it, words only, 2 seeds; (2) across the
  frame and towards the camera, 2 seeds each; (3) two shots with the action split (wide: the walk; side: she sits and looks at the
  sea), 2 seeds. About 8 videos of 5 s (12 min). Questions: does she walk where the 3D says and stop at the bench, does the speed
  match, does the second shot start where the first ended, does the pose change happen.

### 10f: tests
- [world]: end kept and checked, placement_at at a few t, span checked, the words for walk / speed / to a thing / direction / pose
  change / turn, the rushed check, the repeat cut, split_action, the guides at span ends, the layout hash, Undo. UI:
  `ux_person_move.ps1` (add where she goes, move the end, the slider, the span fields, the repeat cut in Generate the scene).

Not in this step: paths through several points, two people touching or handing things, a camera that follows someone (a camera
move and a walk can be combined, but it does not track them), things carried.

### As built (2026-12-15)
- 10a: a placement's `end` {position?, turn?, pose?} (scene.create place, scene.update move: laid over the end it has; null takes
  it away; checked). `gen::placement_at(placement, t)`: the walk (straight, facing the way it goes, the walking pose), then the turn,
  then the end's pose at the middle of its part; the parts take the walk's length at 1.2 m/s, 0.6 and 1.0. An end with no turn faces
  the way the walk went. A shot's `span` (shot.create / shot.update; null: all of it); `gen::action_time(shot, t)`. The layout hash
  includes both. shot.render `at` is now a point of the shot: its camera and its people there (answers `action_at`).
- 10b: `gen::action_words`: walks slowly / walks / hurries / runs; to (or towards, when the walk ends in a later shot) a thing within
  1 m of where it ends; else towards / away from the camera or across the frame; turns left / right / round over 45 degrees; sits down
  (on it / on the bench), stands up, crosses the arms ... In the video prompt after the shot's words, before the camera's move;
  "At the start / At the end" when the shot moves. `gen::action_warnings` (over 3 m/s; a pose change in under 1 s): shot.generate
  and scene.generate answer `warnings`. shot.get / shot.list answer `action`.
- 10c: cut kind `repeat`; `gen::split_action`; `scene.generate {split_action}` sets the spans first, in the same task (one Undo).
- 10d: World and Shot: Properties of a person: "Add where they go" (2 m ahead), Start / End / "Stays here", the action in words; the
  fields, the pose and the handle edit the chosen end. The other end is drawn faint (a click on it edits that end) with a line on the
  ground. The scene form in World: "The scene's action" slider and Play. Shot panel: the shot's part of the action in words (and
  warnings), the slider and Play move the people too, "Shows the scene's action from / to". The Shots list arrow marks any shot that
  moves. Generate the scene: when shots repeat the walk, "Split the action over the shots" is offered, on (unticked: the repeat is said).
- 10e (FILM_LAB 63): walks done as planned in 6 of 6 single shots; split over two shots, the second continues the walk and she sits
  in 2 of 2. A turn is not seen as such.
- 10f: [world] test (70 checks); `ux_person_move.ps1`.
- Not done: the World slider does not move the camera marks; ghosts are not drawn in the camera view (on purpose: it is the picture).

## Step 11: people who talk (designed and built 2026-12-15)

Today a shot made from the 3D is silent unless the prompt is written by hand. The film skill knows what makes dialogue work (a voice
sample for each speaker, the listener at the edge of the frame, short lines, a new speaker starts with a cut), but the agent has to
apply it by hand. The 3D already knows who is in the frame, where, and who faces whom, so it can write those words itself and
check the cuts against the line between two people who talk (the 180-degree rule).

### 11a: the data: the scene's lines, and the ones a shot carries
- A scene may have `lines`: in order, [{id, who (a placement), text, tone?, language?, to? (a placement; default: the nearest other
  person they face)}]. `scene.update` gains `add_line`, `update_line`, `remove_line` and `move_line`. These are checked: who and to
  are people in the scene, and text is not empty.
- A shot carries some of them: `lines` [ids] (default none: a silent shot). The same line may be carried by two shots (coverage);
  the cut decides which one is heard, as with the action's span.
- Its length: when `seconds` is not given, a shot with lines lasts as long as its lines take, plus 1 s (about 2.6 words a second,
  at least 3 s), because a shot longer than its line fills itself with made-up words (skill film).

### 11b: the words (shot.generate)
- The prompt uses gen.dialogue_prompt's structure, which MiniMax H3 reads. The subjects are the people in the frame, from
  shot.render's framing, each cited with its picture and its voice sample. A speaker outside the frame is said as "speaks off
  screen" (the skill's cutaway rule).
- From the 3D: where the listener is in the frame ("<Subject 2> at the right edge of the frame, out of focus; <Subject 1> looks at
  <Subject 2> and speaks to her; <Subject 2> does not speak"), and whether the speaker faces the camera.
- `voices` and `characters` are passed to gen.create_clip; a speaker without a voice sample gets a warning.
- Warnings (nothing is refused):
  - more than three lines in a 9 s shot;
  - more than three speakers in one shot;
  - a speaker who faces away from the one they speak to;
  - a given `seconds` that is too short or too long for the lines.

### 11c: the scene as a sequence (Steps 8 and 10, with the lines)
- Two new cut kinds (words only, as in Step 8):
  - "crosses the line": two shots in a row with their cameras on opposite sides of the line between the two people who talk;
  - "line twice": two shots in a row carry the same line.
- "Generate the scene" offers to share the lines out over the shots in order, with a new speaker starting a new shot where there
  are enough shots. `scene.generate {split_lines: true}` does the same for the agent.

### 11d: the editor
- The scene form gets "Lines": who (a list of the people in the scene), the text, the tone, to whom; add, remove, and move up or
  down.
- The Shot panel gets checkboxes for the lines this shot carries, the words, the warnings in amber, and the suggested length.
- World and Shot: a thin line on the ground between two people who talk; in the Shot view, the line turns amber when the camera
  has crossed it relative to the shot before.

### 11e: the lab (ComfyUI, no download)
- The pier with two people (Mara and a second stand-in with a Krea 2 portrait), voice samples made with `voice.make`, and two
  short lines each.
- Three set-ups, 2 seeds each, about 8 videos of 5-7 s:
  1. one wide two-shot;
  2. a shot and its reverse from the 3D (each speaker with the other at the edge of the frame), the lines split;
  3. the same with the second camera across the line.
- Questions:
  - Does the right mouth move?
  - Are the words said as written (`asr.transcribe`)?
  - Do the eyelines match across the cut?
  - Does crossing the line read as wrong?

### 11f: tests
- [world]:
  - lines kept and checked;
  - the shot's lines, the subjects and who is out of the frame;
  - the listener's side of the frame;
  - the length from the lines;
  - the warnings;
  - both new cuts and split_lines;
  - Undo.
- UI: `ux_shot_lines.ps1`: add two lines, tick them in a shot, see the words and the length, see the crossed-line warning in
  Generate the scene, then Ctrl+Z.

Not in this step:
- lip sync done after the video is made;
- lines that run across a continue_from chain;
- music;
- a line said while the speaker walks (walks and lines can both be in a shot, but they are not timed together).

### As built (2026-12-15)
- 11a: a scene's `lines` [{id, who, text, tone?, language?, to?}] and a shot's `lines` [IDs], checked by G_WORLD (who and to are people
  placed in the scene, the text not empty, the IDs unique; a shot's IDs are the scene's). `scene.update` add_line (who and to by placement or
  cast name; after), update_line (null takes tone, language or to away), remove_line, move_line {line, index}; the answer has added_lines.
  A line removed, or a person unplaced, goes from the shots too (a line said to the person unplaced is then said to whoever is faced).
  `shot.create` / `shot.update` lines (kept in the scene's order; null or [] for none). scene.get lists the lines with who_name and the
  listener (its `to`, else the person the speaker faces within 90 degrees, else the nearest: `gen::listener_of`); shot.get has lines and
  line_seconds. `gen::shot_sound`: a shot with lines keeps the model's sound unless its sound is set.
- 11a, the length: `gen::lines_seconds`, words at 2.6 a second, 0.4 s between lines, 1 s more, **at least 4 s** (the design said 3: in the
  lab a 3 s shot ended its line on the cut).
- 11b: `gen::shot_dialogue` (subjects in the frame, then the speakers out of it; each with its side of the frame; the lines by subject; the
  talk words) and `gen::line_warnings` (more than three lines, more than three speakers, no voice sample, facing away, over 14 s, a length
  given too short or 3 s too long). shot.generate with lines builds a gen.dialogue_prompt spec: the setting is the shot's prompt, the subjects
  `{Name}` (with "heard from off screen and never seen in the picture" for one out of the frame), the shot's camera the framing with the names
  turned into tags, the action the poses and the walk with tags and the talk, the lines; then the clip gets the dialogue's characters (and the
  things in the frame with pictures after them) and `voices` (only who speaks). The answer has seconds, lines, talk. The clip's link keeps
  the cast and voices it was made with; when the lines need others a warning says to use `new_clip` (a new clip beside the old one; the
  old one keeps its Character nodes).
- 11c: the "line" cut uses the pair who talk in the first line the two shots carry (else the first two placed); "line_twice" for one line in
  two shots in a row. `scene.generate split_lines` shares runs of one speaker over the shots in order (`gen::split_lines`), set in the task of
  what is made, like split_action; the answer has lines, and the warnings of each shot with its own length.
- 11d: World's scene form has Lines (who, to whom "(faced)", the words, the tone, Up / Dn / x, Add a line said by the other person); a thin
  grey line on the ground between the two who talk, in World and Shot, amber in Shot when the cut from the shot before crosses it
  (`Viewport::set_talk_lines`). The Shot panel: a box per line of the scene, the talk in words with the names, the warnings in amber, "Made
  4.5 s long, as the lines need". Generate the scene offers "Share the lines over the shots", on to start with when no shot carries a line or
  one line is in two shots in a row.
- A small fix met on the way: gen.dialogue_prompt's summary without a style read "A cinematic scene A single..." (a full stop added).
- 11e (FILM_LAB 64): every line said word for word (10 of 10), the right mouth in the shot and its reverse (4 of 4), the reverse pair keeps
  left and right, the crossed one swaps them (2 of 2). The listener at the edge is sharp more than out of focus. The two-shot's mouths are
  too small at draft size to judge.
- 11f: [world] test (91 checks); `ux_shot_lines.ps1`.
- Not done: the editor does not offer new_clip (shot.generate does); a line's language has no field in the form (the Tool takes it).

## Step 12: a camera that follows someone (designed 2026-12-15, built 2026-12-16)

Steps 9 and 10 gave a camera that moves and people who walk, but each on its own: a camera that should stay with a walking person
has to be keyed by hand, and gets it wrong as soon as the walk changes. In film the camera is often tied to the person: it tracks
beside them, leads them, follows behind, or stays put and pans with them. The 3D knows the walk, so the camera can be worked out
from it, and the words can say it in the terms a video model knows. With Step 11 it gives the walk-and-talk.

### 12a: the data
- A shot may have `follow`: {who: [placements] (one person, or two or more walking together: the camera follows the middle of
  them), how: "move" | "turn"}. "move": the camera keeps where it is relative to them (its start offset from them is carried along
  the walk; the target goes with them too). "turn": the camera stays where it stands and turns to keep them where they are in the
  frame (a pan to follow). null takes it away.
- A shot with `follow` has no `camera_end` (one or the other; checked, and the editor swaps them). The lens stays.
- `gen::camera_at` takes the scene: `camera_at(scene, shot, t)`. With follow it uses `placement_at` over the shot's span; without it,
  as today. The 14 callers change with it. The layout hash includes follow (and the people's walks already).
- Checked: who are people placed in the scene; a follow of someone who does not move is allowed but warned ("Mara does not move in
  this shot; the camera will stand still").

### 12b: the words
- From the camera's offset to the walk's direction at the start:
  - offset behind them (within 50 degrees of where they walk from): "the camera follows behind Mara as she walks";
  - in front: "the camera leads Mara, moving backwards ahead of her as she walks towards it";
  - beside: "the camera tracks alongside Mara as she walks, keeping her in frame";
  - "turn": "the camera stays in place and pans to follow Mara as she walks".
- The speed of the camera is the walk's speed ("slowly" under 0.8 m/s, as Step 10). They go where Step 9's move words go, after
  the action, followed by "At the start: ... At the end: ..." framing as today (so the framing should stay the same for "move").
- Two or more: "the camera leads Mara and Ren as they walk side by side" (side by side when they keep within 1.5 m of each other).
- A follow that would have to move faster than 3 m/s, or whose person leaves the frame at some point (the "turn" kind when they walk
  past it), is warned ("Mara leaves the frame at 70 %").

### 12c: walk and talk (Step 11 with a follow)
- A shot with both lines and a walk: its length is the longer of the lines (`lines_seconds`) and the walk over its span. A warning
  when the lines need more than 2 s longer than the walk ("the lines go on after the walk ends: make the walk longer, or split
  the lines"), since the model then stops the people or invents more walk.
- The dialogue prompt's action already holds the walk (Step 11 puts the poses and action before the talk); the follow words go in
  the camera part. The talk words stay the same ("looks at Ren and speaks to them" while they walk).

### 12d: the editor
- Shot panel, Camera: "Follow" (Nobody, or the people placed; several can be ticked) and "Moves with them" / "Stays and turns". The
  Start / End switch goes grey while a follow is on (its end is the walk's end). The follow in words under it, and the warnings.
- The free view draws the camera's path as a line on the ground (Step 9 left this out), for a move and for a follow; the slider
  plays both with the people.
- The Shots list shows a follow as a small arrow with a dot (like the move arrow).

### 12e: the lab (ComfyUI, no download)
- The pier: Mara walks 5 m along the pier at 1.1 m/s, lamp to bench. Four follows of the same walk, 2 seeds each: track alongside
  (35 mm, 3 m to her side), lead (28 mm, 3 m ahead), follow behind (28 mm), stay and turn (40 mm, from the lamp). Then the
  walk-and-talk: Mara and Tomas walk side by side, led by the camera, with two short lines. About 10 videos of 5-7 s (about 25 min).
- Questions:
  - Does the camera go with her (her height in the frame at the start and the end, from the frames)?
  - Does it end on the framing of the end guides?
  - Does the background slide the right way (alongside) or grow / shrink (lead / behind)?
  - Walking and talking: the lines word for word, the right mouth, do they keep walking until the end?

### 12f: tests
- [world]: follow kept and checked; camera_at with follow at a few t for "move" and "turn" and for two people; the words for each of
  the four kinds and for two; the warnings (no move, too fast, leaves the frame, lines longer than the walk); the length of a
  walk-and-talk; camera_end and follow not both; the layout hash; Undo.
- UI: `ux_shot_follow.ps1`: a walk, Follow on in a shot, the words, the slider, the path line in the free view, switch to "Stays and
  turns", Ctrl+Z. The Step 9 / 10 / 11 tests again (camera_at changed).

Not in this step: a camera that follows a moving thing (a car, a ball); a follow with its own extra move (follow and crane up at
once); handheld shake; following along a path through several points (walks are still straight, Step 10).

### As built (2026-12-16)
- 12a: a shot's `follow` {who: [placements], how: "move" | "turn"} (shot.create / shot.update; who by plc_ ID or cast name; null takes
  it away). One or the other: a follow given takes the shot's camera_end away, a camera_end given takes the follow away (shot.create
  with both is refused). Checked by G_WORLD (people placed, how, not both). In the layout hash. Unplacing a person takes them out of
  every follow (the follow goes when nobody is left).
- 12a, the path: `gen::camera_at(scene, shot, t)` beside the old `camera_at(shot, t)` (not a change of the 14 callers as designed: at
  t = 0 a follow is the camera itself, so only the callers that draw a point of the shot changed: shot.render, the Shot panel's view
  and its path). "move": the start's offset from the middle of the people carried along their walk (the target too); "turn": the
  camera stays and turns on the ground by the angle the middle of them turns round it.
- 12b: `gen::camera_follow_words` as designed (ahead within 50 degrees "moves backwards ahead of ..., leading the walk and keeping the
  same distance", behind "follows behind", else "tracks alongside", "stays in place and pans to follow"; "as they walk side by side"
  for two within 1.5 m all the way; "slowly" under 0.8 m/s). It takes the place of the move's words in the prompt (and in the
  dialogue prompt's camera). Found before the lab: "Mara walks." alone was too thin, so a walk followed by a camera that moves says
  its way as the camera sees it ("walks towards the camera", "away from the camera", "to the right" / "to the left", never "across the
  frame"); people who only walk the same way are said together ("Mara and Tomas walk towards the camera.").
- `gen::follow_warnings`: following people who do not walk in the shot; a camera that stays and turns with someone who comes within
  1 m of it. The designed "faster than 3 m/s" is not separate: the walk's own rushed warning (Step 10) says it.
- 12c: `gen::walk_seconds`, `gen::shot_seconds` (5 s; with lines the longer of the lines and the walk), used by shot.generate,
  scene.generate and the Shot panel ("Made 5.0 s long, as the walk needs"); the warning when the lines need over 2 s more than the walk.
- 12d: Shot panel, Camera: Follow (Nobody, or a tick for each person placed; the list stays open for more ticks), "Moves with them" /
  "Stays and turns", the follow in words and its warnings, then the slider and Play (the camera goes with the people). The free view
  draws the selected shot's camera path (a move or a follow) as a line at the camera's height (Step 9's missing path line). The Shots
  list's arrow already marks it (a follow has a walk); no separate mark.
- 12e (FILM_LAB 65): the camera follows as planned in 10 of 10 (alongside, lead, behind, pan, walk and talk); the walk-and-talk says
  every word (2 of 2) and keeps walking to the end.
- 12f: [world] test (72 checks and more for the joined walk words); `ux_shot_follow.ps1` (a camera end replaced by a follow, words,
  slider, free view path, Stays and turns, Nobody, Ctrl+Z).
- Not done: a follow mark on the free view's camera other than the path; following a thing.

## Step 13: paths and things (designed and built 2026-12-16)

Step 10's walk is one straight line, and things never move: a person cannot go round a table, and a cup she picks up is still on
the table in the next shot (or doubles, as video models like to do). In a film, people go somewhere by a way, and they carry, take,
put down and hand over things; continuity breaks most often on exactly these (the glass in the wrong hand, the bag that vanishes).
The 3D can hold where every thing is at every moment, and say it.

### 13a: the data: a path through points
- A person's `end` may have `via`: a list of up to 8 ground points [x, y, z] she walks through, in order, between her start and her
  end. The walk is the line through them: straight legs, facing the way each leg goes, at the walk's one speed (1.2 m/s, as Step 10,
  the shot's length decides the real speed). null or [] takes them away; the end and its turn and pose stay as Step 10.
- `gen::placement_at` follows the legs; the parts of the action stay walk, turn, pose (13b adds the hand parts). Step 12's follow
  and walk_seconds use the whole path's length. The layout hash already holds `end`.
- Checked: points of three numbers, at most 8. A leg under 0.3 m is allowed (it is just a short step), no refusal.

### 13b: the data: things in hand
A person holds at most one thing at a time (two hands later). All of it sits on the person who does it, so a thing has no data of its
own and cannot get out of step:
- `holds`: a placement (a prop placed in the scene) she has in her hand from the start (a bag, a cup). The thing's own position is
  where it is drawn only while nobody holds it.
- `end.take`: a thing she picks up on her way: at the point of her path nearest to it (start, a via point or the end; it must be
  within 1 m of that point, else a problem: "the cup is 2.3 m from Mara's path: add a point on the way beside it"). She stops there
  for 0.8 s.
- `end.leave`: what she does at the end with the thing she has: "put" (puts it down: on the thing within 1 m of her end, at its top,
  else on the ground 0.4 m in front of her) or {give: placement} (hands it to that person, who holds it from then on). Without it
  she keeps it.
- `gen::thing_at(scene, placement, t)`: where a thing is at t: in the hand of whoever has it (at their right side, 0.25 m out, at 0.9
  of their height standing, lower sitting; turned with them), else where it was put, else its own position. shot.render, the
  guides, the cuts and the editor's views draw things with it (today they read the placement as it is).
- The action's parts become walk (with the 0.8 s stop at a take), turn, hand (put or give: 1.0 s), pose. A give happens when both
  have reached it; checked with a warning (no refusal) when they are more than 1.2 m apart then ("Mara and Tomas are 3.1 m apart when
  she hands over the cup").
- Checked (G_WORLD): holds / take / give name things or people placed in the scene of the right kind (things: props, not places or
  people; give: a person, not herself); one thing at a time (holds and take both: refused, "Mara already holds the bag: leave it
  first"); a thing held or taken by two people refused. Unplacing a thing or a person takes it out of every holds / take / leave
  (as Step 12 does for follows).

### 13c: the words
- The path: legs said by the thing they pass ("walks past the lamp" when a via point is within 1.5 m of a thing; "walks round the
  table" when the path turns over 120 degrees round one thing), else by the camera as today, joined with ", then" for a turn over
  45 degrees between legs ("walks towards the camera, then to the left"). Two legs within 30 degrees are said as one.
- The hands, in the order they happen: "Mara picks up the cup from the table, walks round the bench to the door and hands the cup
  to Tomas." / "puts the cup down on the table" / "puts the bag down". The giver's sentence says it; the receiver is said by name.
- Holding, as a pose (Step 5: said first, so the first frame shows it): "Mara stands holding a cup in her right hand." For each
  person who has a thing at the shot's start (holds, or took it in an earlier part of the action shown by an earlier shot).
- A shot whose span shows the time after a put or a give says where the thing is now ("The cup is on the table.") only when the
  thing is in the frame, so the model does not paint it back into her hand.
- Warnings (no refusal): a take or a hand part in under 0.8 s of the shot ("this will look rushed", Step 10's rule); a thing too
  small to see in the frame at draft size (under 2 % of the frame's height: "the cup will be hard to see: a closer shot").

### 13d: the editor
- World and the Shot free view, a selected person with an end: "Add a point on the way" (in the middle of the last leg), the
  points drawn as dots on the path line; a click on a dot picks it (the handle moves it, Delete or "Remove this point" takes it).
- The person's Properties, "In the hand": Holds (Nothing, or the props placed), Picks up on the way (Nothing, or the props near the
  path), At the end: Keeps it / Puts it down / Hands it to (the people placed). The action in words under it, with the warnings.
- The views draw a held thing at the hand, moving with the slider; a thing that will be picked up is drawn where it is until then.

### 13e: the lab (ComfyUI, no download)
- A room of stand-ins: a table, a cup on it, a door frame, a bench, a bag. (1) Mara walks round the table to the door (path), 2 seeds
  and a straight-walk control; (2) she picks up the cup on the way and puts it down on the bench, 2 seeds; (3) Mara carries the bag
  and hands it to Tomas, 2 seeds; (4) the take split over two shots (wide: she picks it up; close: she walks with it), 2 seeds. About
  9 videos of 5-7 s (about 25 min).
- Questions: does she go round (not through) the table; does the cup leave the table and not come back or double; is the cup in her
  hand in the second shot's first frame and all through it; does the bag end in Tomas's hand; which hand.

### 13f: tests
- [world]: via kept and checked, placement_at along the legs, path words (past, round, then); holds / take / leave kept and checked
  (wrong kind, one at a time, two holders, too far from the path); thing_at before, during and after a take, a put on a thing and on
  the ground, a give; the holding pose words and "the cup is on the table" after; the warnings; walk_seconds with the stop; the
  guides drawing the cup in the hand (GPU); unplace cleaning; Undo.
- UI: `ux_person_path.ps1` (add two points, move one, remove one, the words) and `ux_person_hands.ps1` (holds, picks up, hands to,
  the slider showing the cup move, Ctrl+Z). The Step 10 and 12 tests again (placement_at changed).

Not in this step: two hands (a thing in each), things pushed or dragged (a chair, a door that opens), a thing thrown, a thing
that moves on its own (a car, a ball), following a thing with the camera, curved paths (the legs are straight).

### As built (2026-12-16)
- 13a: an end's `via` (up to 8 points; null or [] takes them away), checked by G_WORLD. `gen::placement_at` now takes the scene
  (`placement_at(scene, placement, t)`: the stop of a take needs where the thing is); all callers changed. The walk is the legs at one
  pace, each faced the way it goes (a first leg too short to have a way faces the next one's). walk_seconds and the follow use the
  whole path and the stops.
- 13b: `holds`, `end.take`, `end.leave` ("put" | {give}) as designed, by plc ID or name in scene.create / scene.update (place and move;
  a name may be one placed in the same call: the hand fields are added after every new placement, and the patch turns the
  placeholders into the new IDs). `gen::thing_at` ({position, turn, held_by?, put_on?}), `gen::where_at` (either by kind),
  `gen::held_by` (what a person has at t). A held thing is at the right hand, held at its middle. A give takes place at the giver's
  hand part (not "when both have reached it"); a receiver cannot leave it again (leave needs a holds or a take of one's own). Checks
  as designed; unplacing a thing or a person takes it out of every holds, take and leave.
- 13c: the words as designed, with two changes found while building: a detour round a thing is said as the camera sees it ("walks
  behind the table", "in front of the table", else "round the table"), not by how much the path bends; legs the same way as the
  camera sees them are said once ("walks away from the camera", not three times). Things under 30 cm every way (a cup, a phone) are
  not places to walk to, pass, sit on or put on. The holding sentence ("Mara holds the bag in the right hand.") and "The cup is on
  the bench." after a put go with the poses, said first. Warnings: a pick up under 0.75 s, a put or a give under 0.8 s, a give between
  two over 1.2 m apart, and (shot.generate) a held or taken thing under 2 % of the frame's height. New stand-in guesses for things
  carried (bag, handbag, backpack, briefcase, book, phone, glass, bowl, plate, ...).
- 13d: Properties of a person: "On the way" (each point's fields and an x to take it away; "Add a point on the way" in the middle of
  the last leg); "In the hand": Holds, Picks up (only with an end), At the end (Keeps it / Puts it down / Hands it to ...); picking a
  take takes holds away and the other way round. The views draw things where they are at the slider's time (in a hand, put down) and
  a cross at each point on the way. Not as designed: the points are not picked or dragged in the viewport (the fields edit them).
- 13e (FILM_LAB 66): picks up 3 of 3, hands over 2 of 2, the thing in hand in a second shot's first frame 1 of 1; puts down 1 of 3
  (done only alone in its shot: one hand action per shot); a path behind the table 0 of 2 (the first frame put the table against the
  wall). The first frames are the weak part: half painted (the hand-over), framed closer than the guide (the cup).
- 13f: [world] test (80 checks, GPU guides included); `ux_person_path.ps1`, `ux_person_hands.ps1`; all 133 UI tests pass.
- Not done: dragging the points in the viewport; the length of a shot still 5 s by default without lines (shot_seconds), so a shot with
  a pick up and a put down needs its seconds given; the first frame's depth (the room around a thing) is not held by the guides.

## Step 14: a first frame that keeps the room (designed and built 2026-12-17)

The video starts from the first frame, and the first frame is where Step 13's lab lost: the hand-over's frames kept half of the
guide's bare grey floor and sky (as in 4d's wide), and the walk behind the table was lost because the first frame stood the table
against a back wall the guide never had. How it is made now: gen.image from the colour guide (plain colours, a grey sky, a flat
120 m grey ground) at one strength for the whole picture (Krea 0.65). One strength cannot fit both: low enough to keep the people
and things where they are planned, it is too low to paint the empty grey; high enough to paint it, the layout goes. And an empty
guide tells the model nothing about how far the room goes, so it decides the room's depth itself.

Installed and usable without a download: ComfyUI's own Differential Diffusion (a strength per pixel from a mask) and mask nodes.
Not installed: any depth or control model (a depth ControlNet, Depth Anything 3's weights). This step needs none; a depth model
is "Later", only after listing the files and sizes and a yes.

### 14a: a strength per area (gen.image; the engine's ComfyUI workflow)
- gen.image gains `strength_map`: a grey picture the size of the start image, white = the most change. With it, the workflow puts
  Differential Diffusion on the model and the map as the latent's noise mask, so each pixel is changed as much as its grey says;
  `strength` stays the most. Both image models (Krea 2, Z-Image) and the mock (which only checks the file). A model's declaration
  says if it takes a map; a workflow without the nodes refuses it with a clear error.
- shot.render writes `strength.png` with the guides, from the object IDs and the depth it already has:
  people and things placed: the base strength (Krea 0.65, Z-Image 0.8: the layout must hold);
  the place's stand-in (floor, walls, road) where drawn: between (Krea 0.8): its shape and depth stay, its surface is painted;
  bare ground and sky (nothing placed there): the most (0.95): painted freely from the words.
  The edges between them softened over a few pixels, so no seam. The numbers are the lab's to set (14e); the engine keeps them per
  image model, like the base strength now.
- shot.frame, shot.generate and scene.generate pass the map by default (`strength_map: false` for the old way, kept for the lab).

### 14b: the room in the guide
- A floor that shows its depth: the colour guide draws the ground (and a place's floor) with a faint grid of 1 m lines that fade
  with distance, and a soft shadow under every person and thing on the ground. A table with floor lines and its shadow going on
  behind it is a table with room behind it. (The lines are for the picture model only; the lab checks they are not painted as tiles.
  If they are, they go and the shadows stay.)
- The empty back: when nothing (no place, no prop) stands behind the people within 15 m in the frame, shot.render's answer and
  shot.generate's warnings say: "Nothing is behind Mara in this shot: the first frame will invent the room and how far away its
  walls are. Give the scene a place (a room's stand-in) to hold it." A place's stand-in (Step 7) already draws walls at their real
  distance; with 14a its walls keep their place and get painted.

### 14c: checking the first frame (no model, in the engine)
After a first frame is made, two checks against the guides, in the answer of shot.frame / shot.generate / scene.generate and in the
Shot panel:
- Left unpainted: the share of the frame, inside the guide's bare ground and sky, that is still the guide's flat grey (near the
  guide's colour and with almost no detail in small blocks). Over 3 %: "Part of the first frame (12 %) is still the guide's grey."
- Off the plan: for each person and thing in the frame, does the frame still have something there (detail and a change of colour
  inside its box, compared to the guide's ground around it)? And is the frame's horizon (where the floor meets the back) within
  10 % of the frame's height of the guide's? A table that slid to the back wall moves the horizon. Says which one moved.
- `retries` (default 1): when a check fails, one more first frame with the next seed; the one with fewer problems is kept, both
  files stay (Keep every version), the answer says which and why.

### 14d: how long a shot is
`shot_seconds` without lines is now 5 s whatever happens. It becomes the time the shot's part of the action needs (the walk legs,
the stops, the hand parts, the turns: Step 13's timing), rounded up to the half second, at least 3 s and at most the model's longest
(15 s); with lines the longer of the two, as now. A shot with a pick up and a put down then gets its 7 s without being told, and the
"rushed" warnings only come when `seconds` is given shorter.

### 14e: the lab (ComfyUI, no download)
Step 13's scenes again, first frames only first (stills are cheap, 4 seeds each), then videos of the best way:
(1) the hand-over and the cup scene (bare floor): one strength (as 13e) against the map, Krea and Z-Image; the share left grey;
(2) the walk behind the table: no place against a room's place, with and without floor lines and shadows; is there room behind the
table in the frame, and then in the video does she walk behind it; (3) the map's three numbers (0.9 / 0.95 / 1.0 for the bare
areas); (4) the checks of 14c against my eye on every frame: do they say what I see (no grey missed, no false alarm)?
FILM_LAB row 67; what holds goes into the skill `film` as an option until it is solid.

### 14f: the editor
The Shot panel's Guides show the strength map as a third picture ("how much each part may change"); the first frame shows the
checks' lines under it, with "Another first frame" next to a failed one; a "No place behind" line under the guides with a button
"Add a place" that opens the scene's place picker.

### 14g: tests
[world]: the map's values per area (a person, a place's wall, bare sky), its soft edges; the floor lines and shadows drawn; the
"nothing behind" warning on and off; the checks on made-up frames (the guide itself = all grey, a painted copy = none, a frame with
the table moved = off the plan); retries keep both files; shot_seconds from the action (a cup scene 7 s, a 30 s walk capped at 15).
The mock image engine gets the map. UI: ux_shot.ps1 shows the strength picture and a check line.

Not in this step: a depth or control model (a download, Later), checking faces or hands, the end frame (Step 9's, still off).

### As built (2026-12-17)
The lab turned the design round: the guide's floor lines and shadows (14b) are what keep the room; the strength per area (14a) invents,
so it is built but off by default.
- 14a: gen.image `strength_map` (a grey picture, each pixel its own strength; refused without start_image or with strength). The
  engine sends ComfyUI each pixel's share as the sampler's noise sees it (both models sample shifted, about 3: a strength s starts at
  the noise 3s/(1+2s)); without that, a person at "0.65" changed much less than a whole picture at 0.65. shot.render writes
  `areas.png` (people and things black, a place's floor and walls and the bare ground grey, the sky white; the black grown and the
  edges softened by width/200 pixels). shot.frame, shot.generate and scene.generate make `strength_<model>.png` from it with
  `strength_map: true` (strengths {things, floor, sky}; default the things' strength, +0.05, +0.1). **Off by default**: FILM_LAB 67,
  any spread invents (ghost people, giant faces, a third person, closer framings, a sink in the foreground).
- 14b as designed: the floor (the bare ground and whatever is drawn at height 0, a place's floor too) gets lines a metre apart,
  anti-aliased and fading out from 6 to 36 m and where they are closer than 8 pixels, and a soft shadow under each person and thing
  (from its footprint); `floor_lines`, `shadows` (default true) on shot.render and passed on by shot.frame, shot.generate and
  scene.generate. shot.render answers `bare` (the share of bare ground and sky) and the warning "Nothing is behind Mara and Tomas in
  this shot (93 % ...)" when no place is drawn and over half the frame is bare; shot.generate passes it on.
- 14c: the checks (`checks: {unpainted, layout, placements, problems}` on the frame). Unpainted, measured on the lab's 48 frames: an
  8x8 block of a bare area whose middle half of the light is within 1 step, as light as the guide there (within 13 of 219) and of its
  colour. The design's "same as the guide" missed the grey the model leaves (a tint lighter or darker); "flat and colourless" alone
  took smooth white walls. Problem over 3 %. Layout: the correlation of 48x27 cells of light, a problem under 0.35 (it catches a much
  closer framing only). Per thing the same inside its box, **given as a number, not a problem**: it was as low on tables in their
  place as on things gone. Not built: the horizon check (no reliable floor line in a photo without a model). `retries` (default 1;
  0-3): one more with the next seed while a check fails, file `<name>_b.png`, both kept, `tried` lists them.
- 14d as designed: `shot_seconds` without lines is the action's time, half seconds up, 3 to 15 s; 5 s when nobody moves.
- 14e (FILM_LAB 67, attome-bench/results/lab-14e-first-frame): with lines and shadows the guide's grey was painted in 12 of 12 first
  frames against 4 of 12 with the flat floor, and in Round the table stood on open floor with room behind it in all four; the hand-over's
  videos were fully painted from the first frame on, 2 of 2 (66: 0 of 2), the bag handed over 2 of 2. The walk behind the table: 0 of
  2 again although the first frame now had the room: she crosses in front. 66's belief corrected: the room was not the cause, the
  video model does not follow "behind".
- 14f: the Shot panel's Guides show three pictures (Colour, Depth, What may change), the guides' warning with "Add a place to the
  scene" (a combo of the cast's places; it sets the scene's set and draws the guides again); under the first frame the checks'
  problems and "Made 2 times: this is the one with the fewest problems". Not as designed: the place is added as the scene's set (it
  stands where the set stands), not placed by a picker in World.
- 14g: [world] "a first frame that keeps the room" (83 checks: shot_seconds, the areas' values, the note on and off, lines and shadows
  on the floor only, the map's file, the checks on the mock's frame, the retry and both files, the bad strengths, shot.generate's
  warnings); the Step 10 test counts the action's warnings apart from the frame's (the mock's frame is the guide itself, all grey).
  `ux_shot_room.ps1`; all 134 UI tests pass; the whole engine suite passes.
- Next for this: a path behind or round a thing in the words is not followed (66, 67): split such a walk over two shots, or a point
  of view that shows the way (from behind her); a room's stand-in must reach the camera (RoundRoom: the bare ground in front became a
  counter).

## Step 15: going behind things, and a room that reaches the camera (designed and built 2026-12-20)

Two things Step 14's lab left. (1) A walk behind a thing is planned in 3D and said in the words ("walks behind the table"), and the
first frame now has room behind the table, yet the video model walks her in front of it, 0 of 4 (66, 67). Words alone do not carry
"behind": the video model needs to see her there. (2) A room's stand-in that stops before the camera leaves bare ground at the
bottom of the frame, and the first frame fills it with whatever it likes (RoundRoom: a counter, a sink).

What is there to use, without a download: the video model can be given pictures at other frames than the first (`MiniMaxH3AddGuide`'s
`frame_idx`; Step 9 already puts an end picture at -1 in the reference workflow). Step 9's lab found an end picture made apart (its own gen.image from the end
guide) makes the video morph: it is a second, different room. Step 14a gave gen.image a strength per pixel. Together: a picture of
the moment she is behind the table, made **from the first frame** and changed only where she was and where she is now, is the same
room with her moved: a keyframe, not a second room.

### 15a: a keyframe made from the first frame (engine)
- `gen::keyframe_times(scene, shot)`: the moments worth showing the video model: for each piece of a path that the words say goes
  behind or round a thing (Step 13's `by`), the time the person is farthest behind it (the most of her hidden by it, from the guide's
  IDs); at most 2 per shot, and none in the first or last second (the first frame and the end hold those).
- A keyframe is made from three pictures the engine already has: the first frame (made), the colour guide at that time (shot.render
  `at`), its IDs. The start picture is the first frame with the guide's colour of the person pasted where she is visible at that time
  (so the table's edge cuts her), and where she was at the start filled from the guide at that time (the floor and what is behind
  her). The strength map (14a, now used for this): 0 everywhere but her box then and her box at the start, grown and softened (the
  base strength there, the things' 0.65). gen.image with the first frame's seed and words ("…, half hidden behind the table").
- The keyframe is checked like a first frame (14c) against the guide at its time, and one more check: outside the two boxes it must
  be the first frame (a mean difference under a small threshold), or it is a new room and is dropped with a warning.

### 15b: the video with keyframes (shot.generate, scene.generate)
- `keyframes`: "auto" (default: the times of 15a, when the words have a behind or round), "off", or a list of times in seconds. Each
  made keyframe goes to the video model as a guide at its frame (`frame_idx` = time × fps, rounded to the model's step), with the
  first frame at 0 as now. Kept on the shot (`keyframes: [{t, path, seed, checks}]`), reused like the first frame while the guides
  and words have not changed; Keep every version.
- The video model's declaration says if it takes guides inside the clip. Today the engine's reference workflow puts its pictures in
  with `MiniMaxH3AddGuide` (a frame index), and its image-to-video workflow gives `MiniMaxH3ImageToVideo` a start and an end only: the
  first thing built is a check that an AddGuide after the image-to-video conditioning works in ComfyUI (one short clip); if not,
  keyframes are for the reference workflow only. A model that cannot take them gets none and a warning "This video model cannot be
  shown the moment behind the table: …".
- The words stay as they are. The answer lists the keyframes; the Shot panel too.

### 15c: a room that reaches the camera (shot.render)
- When the scene's set is a room (its stand-in has walls) and the camera stands outside its floor, the bare ground in the frame
  nearer than the room's floor edge is drawn as the room's floor (its colour, the 14b lines and shadows), so the floor reaches the
  bottom of the frame. Only for rooms: a road or a field ends where it ends. In areas.png it counts as floor.
- Where bare ground is still seen under a place (a place without walls, or ground beyond a door), and it is more than 10 % of the
  frame's bottom third: "The bottom of this shot (N %) is bare ground in front of Kitchen: the first frame will put something there."
  (in the answer and shot.generate's warnings, as 14b's note).

### 15d: the editor
The Shot panel: under the first frame, the keyframes as small pictures with their time ("at 2.5 s: behind the table"), each with
its check lines and "Make it again"; a check box "Show the moment behind the table" (keyframes auto/off). The guides' note for 15c.

### 15e: the lab (ComfyUI, no download)
In lab-14e's project: (1) Round, seeds 3 and 4 (67: in front 2 of 2): with the keyframe against without; does she go behind the table,
does the room hold (no morph, the table where it was), are the keyframes themselves right (her half hidden, the rest the first frame);
then 2 more seeds of the best way. (2) The keyframe's strength in her boxes (0.65 / 0.8). (3) A round-the-table path (not behind),
one pair, to see if a keyframe also helps "round". (4) RoundRoom with 15c against 67's: 4 first frames each; is the front floor now
floor. FILM_LAB row 68; what holds goes into the skill `film` as an option until it is solid. If keyframes make it morph as Step 9's
end picture did, the step keeps 15c, and 15a-b stay off by default with the lab's numbers written down.

### 15f: tests
[world]: keyframe_times (behind: one time, at the most hidden; a straight walk: none; not in the first or last second; at most 2);
the keyframe's start picture (her pixels where the guide has her, the first frame elsewhere) and map (zero outside the boxes) on the
mock; the "new room" check dropping a keyframe that differs everywhere; shot.generate passing the guide's frame index to the mock
video engine; reuse while nothing changed; "off" makes none; a model without inside guides warns. 15c: the room's floor reaching the
camera (the bottom rows floor-coloured, with lines), a road not extended, the bare-ground note. UI: ux_shot_room.ps1 gains the
keyframe picture and the check box.

Not in this step: keyframes for other actions (a hand-over, a sit), a depth model (a download), the end frame (still off).

### The first test (2026-12-20, attome-bench/results/lab-15e-keyframes)
- A picture at a middle frame works with the image-to-video workflow: ComfyUI's `MiniMaxH3ImageToVideo` keeps its first and last
  pictures as the same `minimax_keyframes` list that `MiniMaxH3AddGuide` adds to, so an AddGuide after it is one more picture.
- Round, seed 3, the first frame of 67 (she walked in front there): a keyframe made by hand from that first frame at the middle of
  the shot (frame 60 of 124) and the same words. **She walks behind the table**, half hidden from frame 52 to 68, then to the door;
  the room holds, no morph. One clip (sheet_r3_key60.jpg; 67's video_Round_3.jpg for the same first frame without it).
- Two things the design did not foresee, from making the keyframe (look1.jpg, look_kf2_r3.jpg, look_kf3_r3.jpg):
  (1) **The first frame does not keep the guide's sizes**: in this one the table is drawn 1.75 times the guide's width and she 1.17
  times. Her figure pasted where the guide has her stands on the table's front, at a child's size. She has to be placed to the first
  frame's table, not to the guide's: the engine must first find where the thing she goes behind, and she herself at the start, are
  in the first frame (15a needs this step; see below). In the test I placed her by eye.
  (2) **Her old spot**: the guide's grey pasted there and changed at 0.9 became a shelf with a head on it, at 0.8 a floor lamp. Filled
  across from the frame on both sides of a wide box, row by row, and changed at 0.5, it became wall and floor again (the window's
  edge a little smeared, and the smear stays in the video).
- So 15a gains: **finding things in the first frame** (no model): for the thing and for the person at the start, a search over scale
  (0.6 to 2) and shift (up to a fifth of the frame) for the best match between the guide's edges inside the thing's mask and the
  frame's edges; from the thing's match, where her feet go behind it; from her own match, her size. When either match is weak, no
  keyframe and a warning. And the old spot is filled across from the frame and changed at 0.5, not pasted from the guide.

### As built (2026-12-20)
The lab (FILM_LAB 68) kept the room's floor (15c) and turned the keyframes into a trial: built, **off by default**.
- 15a: `gen::keyframe_times(scene, shot, cast, seconds)` as designed (a person who walks, farther from the camera than a prop 40 cm high
  or more and in line with it; the most hidden time of each stretch, not in the first or last second, at most 2). The keyframe: her place
  and size in the first frame **from her own match, not the thing's**: the design's search over scale and shift, on a box 15 % larger
  than hers, by her light (0.59 to 2, twelve steps a doubling), trusted only when a search by her softened edges finds her in the same
  place (the boxes overlap 60 %: `keyframe_agree`). Finding the table failed (2 of 8 frames right by any way; two ways agreed on the
  same wrong box in 4), so the table is not looked for: she is pasted where her guide figure is visible, and where the guide's table
  hides her the first frame (and its own table) stays. Her old spot filled across from the frame, changed at 0.5; her place at
  `keyframe_strength` (0.65). Checks: outside what may change, a mean light difference from the first frame under 6 (`outside`), and
  she must be there (`her_change` 10 or more; at 0.8 the model once painted the wall over her); else not used, with a warning. Files
  beside the keyframe: `_start.png`, `_strength.png`. Kept on the shot (`keyframes: [{t, seconds, who, behind, words, path, seed, from,
  layout, checks, dropped?}]`), reused while the first frame, layout and times are the same (`new_keyframes` to make them again).
- 15b: `keyframes`: "off" (default), "auto", or seconds. A clip input `keyframes` (pictures) with `keyframe_at` (seconds), on the
  Shot workflow of a model that accepts keyframes (the four MiniMax H3 entries and the mock); ComfyUI: one `MiniMaxH3AddGuide` a
  picture after either way's conditioning (the one-clip test: `MiniMaxH3ImageToVideo` keeps its pictures in the same list). gen.create_clip
  takes `keyframes: [{path, at}]`. A clip made before (its workflow without the inputs): a warning to make a new clip. scene.generate
  passes keyframes and keyframe_strength on. The words stay as they are.
- 15c as designed: a room's stand-in (shape room, a placement or the set) in front of a camera outside its floor: the bare ground in
  front of it is drawn in the room floor's colour as drawn (its lines on it) and counts as the room (areas, mask); `room_reaches_camera`
  in shot.render's answer. Ground still bare in the lowest third of the frame (over 10 %) with a place drawn: "The bottom of this shot
  (N %) is bare ground in front of Street ...".
- 15d: the Shot panel's "2. The video" shows, for a shot where someone walks behind a thing, "Show the video the moment behind the
  thing" (off), and ticked: each keyframe (its time and words, the picture, "Not used" when dropped) and "Make the keyframe" /
  "Another keyframe" (shot.generate with keyframes, new_keyframes, run false); "Make the video" passes keyframes auto when ticked.
  shot.get answers keyframes.
- 15e (FILM_LAB 68): by hand 1 of 1 behind, smooth; the engine's: behind in 4 of 5 videos with a keyframe (0 of 3 without) but 2 of
  the 4 faulty (her twice; she stood and then jumped); Around (from behind the table round its side) followed without a keyframe and
  stopped short with one; the room's floor to the camera: the front painted as floor in 4 of 4 (67: 0 of 4).
- 15f: [world] "keyframes of a walk behind a thing, and a room that reaches the camera" (71 checks: keyframe_times, off by default,
  auto on the mock with its files, map and clip inputs, reuse, the dropped one and the clip losing its inputs, given seconds, bad
  values, gen.create_clip, the room's floor, a street not extended and its note). `ux_shot_keys.ps1`. All 135 UI tests and the whole
  engine suite pass.
- Next for this: a keyframe that does not jump (the video model stood her still until the keyframe once): two keyframes along the walk,
  or the walk's start already moving; her old spot cleared for sure (a person check on the keyframe); walks that start behind the thing
  may not need one (Around).

## Step 16: keyframes that do not jump (designed and built 2026-12-20)

Step 15's lab (FILM_LAB 68) found that a keyframe gets her behind the table (4 of 5 with one, 0 of 3 without), but 2 of those 4
videos went wrong, so keyframes stayed off. The faults, and what each points to:
- **She stood still, then jumped behind the table** (Round seed 8). The video model sees two pictures, the first frame and the
  keyframe at 2.7 s, both of her standing, and only words for the walk between: it held her and moved her at the last frame. One far
  picture is a target, not a walk.
- **Two of her** (Round seed 4, the first matcher). Her old spot was not cleared in the keyframe, so the video kept the first frame's
  Mara and added a second. The new matcher placed her right in the runs after, but nothing checks the keyframe for it.
- **Around** (the walk starts behind the table and goes round it): followed without a keyframe; with one she stopped at the table's
  end. A keyframe there did harm.

There are no new models and no downloads. `MiniMaxH3AddGuide` takes a picture and a frame (no strength), any number of them.

### 16a: the walk shown, not only its end (engine)
- A keyframe time now brings a **lead-in**: one more keyframe halfway between the start of her walk in the shot and the behind
  time, when that gap is 1.5 s or more (each made like 15a, from the first frame, her guide figure at that time). The video model then
  sees her already moving by the halfway point. At most 3 keyframes in a shot (two behind times and one lead-in, or one behind time,
  its lead-in, and nothing more).
- Her figure in a keyframe is the guide's at that time, which is already mid-stride (Step 10's walk). Its words say it:
  "Mara, walking, is behind the table, half hidden by it" / "Mara, walking towards the table".
- `keyframes` keeps "off", "auto" and seconds; a new `keyframe_lead` true (default) / false, so the lab can compare.

### 16b: her old spot cleared for sure (engine)
- A new check on each keyframe, `still_there`: look for her first-frame self (her box from the first frame, by 15a's light and edge
  search) in the keyframe, near where she stood. Found there with both ways agreeing and a score at least 0.8 of the first frame's
  own: she is still there. The keyframe is made once more with her old spot changed at 0.75 instead of 0.5 (the next seed); if she is
  still there, it is dropped with "Mara is still where she started in the keyframe: it would show her twice".
- The lead-in is checked the same way. A lead-in whose old spot overlaps her new place (a short walk) skips the check.

### 16c: no keyframe where none is needed (engine)
- `keyframe_times` gives no time for a person who is already behind the thing at the shot's start (farther from the camera than it
  and in line with it, the same test as 15a at t = 0): the first frame shows her there, as Around did. The answer says why, once:
  "Mara starts behind the table: no keyframe".

### 16d: the editor
The Shot panel lists every keyframe (the lead-in marked "on the way"), with "Not used" and the reason when one is dropped (changed
the room, she is not in it, she would be there twice). Nothing new to click.

### 16e: the lab (ComfyUI, no download)
In lab-15e's project, Singularity V1 at 0.45 MP as in 68. (1) Round, seeds 3, 4, 5, 7, 8 with the lead-in (68's runs without it are
the control): does she go behind, does she walk all the way (no standing and jumping), is she there once. (2) The lead-in alone off
(keyframe_lead false) on the two seeds that jumped or doubled, made again with 16b's check. (3) Around: no keyframe now (16c), seeds 3
and 4. (4) One more walk behind a different thing (a sofa or a counter, a person crossing left to right), 3 seeds with and 3 without,
so the result is not only one table. FILM_LAB row 69.
**The rule for the default:** keyframes become "auto" by default only if, with them, she goes behind in 6 or more of 8 videos and no
more than 1 of 8 has a fault (a jump, a double, the room changed). Otherwise they stay off, the numbers written down. What holds goes
into the skill `film` as an option ("choose per shot"), not a rule, until it is solid.

### 16f: tests
[world]: the lead-in (a long walk: 2 keyframes, the first halfway, both on the clip in time order; a short one: 1; keyframe_lead false:
1; never more than 3); 16c (a walk that starts behind: no time, and the answer's reason); 16b on the mock (a keyframe where she is still
there, made by a mock image that gives the start picture back with her old spot unchanged, is made once more and then dropped, with
the warning). UI: ux_shot_keys.ps1 sees two keyframes, one marked "on the way".

### As built (2026-12-20)
The lab (FILM_LAB 69) did not meet the rule for the default: keyframes stay off ("auto" opts in), now with the lead-in.
- 16a as designed: `keyframe_times(scene, shot, cast, seconds, lead = true, notes)`; the lead-in halfway from the first moment her
  walk moves in the shot to the first time behind, when that is 1.5 s or more and the lead-in falls 1 s or more into the shot; "lead":
  true, words "Mara, walking towards the table."; the behind words say "walking" when she moves then. `keyframe_lead` (default true)
  on shot.generate and scene.generate; seconds given make no lead-in.
- 16b changed from the design: not a search for her old self (Step 15 found searching unsure), but her old body itself: the first
  frame's guide mask carried by her own match into the frame, less what her new place covers; the mean change of light there against
  the first frame (`checks.old_change`). Under `keyframe_still` (10): made once more with the next seed and her old spot at 0.75; still
  under: not used, "dropped_why": "she would be there twice". Skipped when her new place covers 70 % of the old one. Every dropped
  keyframe now has a `dropped_why`.
- 16c changed from the design: the test is not "in line with the thing at the start" but "on its far side and within 2 m of it at the
  start" (Around starts beside the table, not in line with it, but already beyond it). A note in the warnings: "Mara starts behind the
  table: no keyframe."
- 16d: "On the way, at 1.3 s: ..." for the lead-in, "Not used: <why>." for a dropped one.
- 16e (FILM_LAB 69): the lead-in took away 68's jump and double on the same first frames (2 of 2); Round with it 3 of 3 behind and
  clean; but a sofa walk 3 of 3 behind and all three faulty (a ghost, a cut, a late jump). With keyframes 6 of 6 behind, 3 faulty;
  without 1 of 5. The old-spot check never fired (the double of 68 and of seed 4 here was the video's, not the keyframe's).
- 16f: [world] "keyframes that do not jump" (36 checks); the Step 15 test asks without the lead-in; ux_shot_keys.ps1 sees the
  lead-in. Whole engine suite and all UI tests pass.
- Next for this: the late jump (a walk that starts at once wants its first picture earlier: a lead-in at about 1 s, or one every 1.5 s
  along the walk); the cut to another room (a check on the video, not on the keyframe: frames that stop looking like the first frame).

## Later
- Option B of Step 6: a local model as a second backend for the Agent panel.

## Next session

Read the Status line and the last step's "as built". The branch builds with the vcvars .bat (see CLAUDE.md "Working on the engine");
engine tests `atm_tests.exe "[world],[cast]"`, UI tests `tools/uitest/ux_world.ps1`, `ux_shot.ps1`, `ux_stand_in*.ps1`, `ux_agent.ps1`.
