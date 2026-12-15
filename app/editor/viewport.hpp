#pragma once
// The World workspace's 3D viewport, drawn by the engine's GPU rasterizer (atm/gpu/raster.hpp) off screen and shown as a
// texture. It shows either the cast entries that have a 3D model side by side on a ground grid (a lineup, so their sizes can
// be compared), or a scene: its set and its placements, each where it stands and turned as saved (atm/gen/world.hpp).
// Orbit, pan, zoom, click to select, frame, and a handle on the selected item: Move, Turn (around up) or Scale.

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>

namespace atm::gpu {
class Raster;
}

namespace atm::editor {

struct SceneItem {
  std::string id;         // what a click picks and `selected` names: the cast entry (lineup) or the placement (scene)
  std::string name, path; // its name, the model file (absolute)
  float scale = 1.0f;
  bool up_z = false; // the file's up is +z (as some tools write it); turned to stand up
  bool placed = false; // stands at `position`, turned by `turn` (a scene); else in the lineup
  float position[3] = {0.0f, 0.0f, 0.0f};
  float turn = 0.0f;     // degrees around up; 0 faces +z
  bool pickable = true;  // the set is drawn but not picked
  bool ghost = false;    // drawn faint: the other end of a person's walk (Step 10)
};

enum class Handle { Move, Turn, Scale };

// A shot's camera, drawn as a wire frustum (in the shape of the frame it sees) that can be picked and moved or turned.
struct CameraMark {
  std::string id; // the shot
  float position[3] = {0.0f, 1.6f, 6.0f}, target[3] = {0.0f, 1.2f, 0.0f};
  float fov_y = 0.6f, aspect = 16.0f / 9.0f;
};

// Where the viewport's own camera is: it orbits `target` at `distance`, turned by `yaw` and raised by `pitch` (radians);
// fov_y is its vertical field of view.
struct Orbit {
  float target[3] = {0.0f, 0.8f, 0.0f};
  float yaw = 0.5f, pitch = 0.3f, distance = 6.0f, fov_y = 0.8f;
};

struct SceneEvents {
  bool clicked = false; // a click (not a drag) on the picture: `picked` is the item under it, empty for the ground
  std::string picked;
  std::string scaled;     // the item whose scale handle was let go of, with
  float new_scale = 1.0f; // its new scale
  std::string moved;      // the item (or camera) moved or turned with the handle and let go of, with
  float new_position[3] = {0.0f, 0.0f, 0.0f};
  float new_turn = 0.0f;  // where it is now; for a camera, the way it looks, in degrees around up (0: along +z)
  bool view_changed = false; // the viewport's own camera was turned, moved or zoomed this frame (by the mouse or a key)
};

class SceneView {
public:
  SceneView();
  ~SceneView();

  // The entries to show (models are read when first needed, and again when their file changes).
  void set_items(std::vector<SceneItem> items);
  // Draws the viewport filling `size` at the cursor and handles its input. `selected`: the item drawn picked out, with
  // the handle on it. `overlay` draws buttons over the picture: they are submitted before the picture's own click area, so
  // they take the mouse first. W, E and R choose the handle while the pointer is over the picture or it has focus; a
  // lineup has only Scale (where its entries stand is not saved).
  SceneEvents draw(SDL_Renderer *renderer, ImVec2 size, const std::string &selected, const std::function<void()> &overlay = {});
  // Points the camera at an item (or at them all, for an empty id).
  void frame(const std::string &id);
  // Frames everything again when it is next drawn (another scene was opened). `stage`: a scene, framed with room round
  // what is in it (at least a few metres), and an empty one from a default view; nothing jumps when the first item comes.
  void reframe(bool stage) {
    framed_ = false;
    stage_ = stage;
  }
  // The handle the selected item gets; Move and Turn only when the items are placed.
  Handle handle() const { return handle_mode_; }
  void set_handle(Handle h) { handle_mode_ = h; }
  bool movable() const { return movable_; }
  // The shots' cameras to draw (none in a camera view: it looks through one).
  void set_cameras(std::vector<CameraMark> cameras);
  // Lines on the ground to draw (a person's walk from start to end): each from x0, y0, z0 to x1, y1, z1.
  void set_paths(std::vector<std::array<float, 6>> paths) { paths_ = std::move(paths); }
  // Lines on the ground between two people who talk (Step 11): thin and grey, amber when `crossed` (a cut crosses the line).
  void set_talk_lines(std::vector<std::array<float, 6>> lines, bool crossed) {
    talk_lines_ = std::move(lines);
    talk_crossed_ = crossed;
  }
  // The viewport's own camera, to keep one per workspace and to look through a shot's camera.
  Orbit orbit() const;
  void set_orbit(const Orbit &o);
  // Puts the viewport's camera at `position`, looking at `target`, with this vertical field of view.
  void look_from(const float position[3], const float target[3], float fov_y);
  // Where the viewport's camera is and what it looks at.
  void eye(float position[3], float target[3]) const;
  // The point on the ground (y 0) under a point of the screen, from the last picture drawn; false when the ray misses it.
  bool ground_at(ImVec2 screen, float out[3]) const;

  // Why nothing can be drawn (no GPU raster), or empty.
  const std::string &error() const { return error_; }
  // The models that could not be read: entry id -> why.
  const std::map<std::string, std::string> &problems() const { return problems_; }
  // How many items are drawn, and the height of one (metres, after its scale; 0 when it is not drawn).
  int shown() const;
  float height_of(const std::string &id) const;
  // Where the selected item's handle was drawn last (its middle, on the screen), if it was.
  bool handle_at(ImVec2 &out) const {
    out = handle_;
    return has_handle_;
  }
  // For tests: a point on the Move handle's x arrow, and one on the Turn handle's ring (where they are drawn in that mode).
  bool handle_arrow_at(ImVec2 &out) const {
    out = handle_arrow_;
    return has_handle_;
  }

private:
  struct Model;
  struct Placed;
  void layout();
  void ensure_models();

  std::unique_ptr<atm::gpu::Raster> raster_;
  bool tried_ = false;
  std::string error_;
  std::vector<SceneItem> items_;
  std::map<std::string, std::unique_ptr<Model>> models_; // by path
  std::map<std::string, std::string> problems_;
  std::vector<Placed> placed_;
  bool layout_dirty_ = true, framed_ = false, stage_ = false;
  float aspect_hint_ = 1.6f; // the picture's width over its height, last drawn
  int version_ = 0; // counts layouts, so the picture is drawn again after one

  // The camera: it orbits `target` at `distance`, turned by `yaw` and raised by `pitch` (radians).
  float target_[3] = {0.0f, 0.8f, 0.0f};
  float yaw_ = 0.5f, pitch_ = 0.3f, distance_ = 6.0f, fov_ = 0.8f;
  std::vector<CameraMark> cameras_;
  std::vector<std::array<float, 6>> paths_, talk_lines_;
  bool talk_crossed_ = false;

  // The picture: redrawn only when something it shows changed.
  SDL_Texture *texture_ = nullptr;
  int tex_w_ = 0, tex_h_ = 0;
  std::vector<uint32_t> ids_;
  std::string drawn_key_;
  bool dragging_ = false, gizmo_drag_ = false;
  std::string scaling_; // the item being scaled with the handle
  float live_scale_ = 1.0f;
  std::string moving_; // the item being moved or turned with the handle
  float live_position_[3] = {0.0f, 0.0f, 0.0f};
  float live_turn_ = 0.0f;
  Handle handle_mode_ = Handle::Scale;
  bool movable_ = false;
  // The last picture: where it was on the screen and the camera it was drawn with (for ground_at).
  ImVec2 shown_at_{}, shown_size_{1.0f, 1.0f};
  std::array<float, 16> inverse_view_projection_{};
  ImVec2 handle_{}, handle_arrow_{};
  bool has_handle_ = false;
};

} // namespace atm::editor
