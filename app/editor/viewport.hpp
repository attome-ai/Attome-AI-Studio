#pragma once
// The World workspace's 3D viewport: the cast entries that have a 3D model, standing side by side on a ground grid (a
// lineup, so their sizes can be compared), drawn by the engine's GPU rasterizer (atm/gpu/raster.hpp) off screen and shown
// as a texture. Orbit, pan, zoom, click to select, frame, and a handle to scale the selected one.
//
// Where an entry stands is not saved yet: the lineup is worked out from the models' sizes each time. Placements in a set
// (and so moving and turning) come with scenes (Step 3 of docs/plans/world-and-3d-workspace.md).

#include <cstdint>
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
  std::string id, name, path; // the cast entry, its name, the model file (absolute)
  float scale = 1.0f;
  bool up_z = false; // the file's up is +z (as some tools write it); turned to stand up
};

struct SceneEvents {
  bool clicked = false; // a click (not a drag) on the picture: `picked` is the entry under it, empty for the ground
  std::string picked;
  std::string scaled;     // the entry whose scale handle was let go of, with
  float new_scale = 1.0f; // its new scale
};

class SceneView {
public:
  SceneView();
  ~SceneView();

  // The entries to show (models are read when first needed, and again when their file changes).
  void set_items(std::vector<SceneItem> items);
  // Draws the viewport filling `size` at the cursor and handles its input. `selected`: the entry drawn picked out, with
  // the scale handle on it.
  SceneEvents draw(SDL_Renderer *renderer, ImVec2 size, const std::string &selected);
  // Points the camera at an entry (or at them all, for an empty id).
  void frame(const std::string &id);

  // Why nothing can be drawn (no GPU raster), or empty.
  const std::string &error() const { return error_; }
  // The models that could not be read: entry id -> why.
  const std::map<std::string, std::string> &problems() const { return problems_; }
  // How many entries are drawn, and the height of one (metres, after its scale; 0 when it is not drawn).
  int shown() const;
  float height_of(const std::string &id) const;
  // Where the selected entry's scale handle was drawn last (its middle, on the screen), if it was.
  bool handle_at(ImVec2 &out) const {
    out = handle_;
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
  bool layout_dirty_ = true, framed_ = false;
  int version_ = 0; // counts layouts, so the picture is drawn again after one

  // The camera: it orbits `target` at `distance`, turned by `yaw` and raised by `pitch` (radians).
  float target_[3] = {0.0f, 0.8f, 0.0f};
  float yaw_ = 0.5f, pitch_ = 0.3f, distance_ = 6.0f;

  // The picture: redrawn only when something it shows changed.
  SDL_Texture *texture_ = nullptr;
  int tex_w_ = 0, tex_h_ = 0;
  std::vector<uint32_t> ids_;
  std::string drawn_key_;
  bool dragging_ = false, gizmo_drag_ = false;
  std::string scaling_; // the entry being scaled with the handle
  float live_scale_ = 1.0f;
  ImVec2 handle_{};
  bool has_handle_ = false;
};

} // namespace atm::editor
