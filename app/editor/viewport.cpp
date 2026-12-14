#include "viewport.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>

#include <ImGuizmo.h>
#include <imgui_internal.h>

#include "atm/base/profiler.hpp"
#include "atm/gpu/raster.hpp"

namespace atm::editor {
namespace fs = std::filesystem;
using atm::gpu::Mat4;
using atm::gpu::Vec3;

namespace {

constexpr float kFov = 0.8f;           // vertical field of view, radians (about a 30 mm lens on full frame)
constexpr float kGap = 0.4f;           // metres between the entries in the lineup
constexpr uint64_t kGridMesh = 1, kBoxMesh = 2;
constexpr float kPi = 3.14159265f;

// The ground and the picked-out colour, as the picture shows them (the targets hold display values, not linear light).
constexpr std::array<float, 4> kClear{0.071f, 0.086f, 0.122f, 1.0f};
constexpr std::array<float, 4> kGridColour{0.20f, 0.23f, 0.29f, 1.0f};
constexpr std::array<float, 4> kAccent{1.0f, 0.478f, 0.239f, 1.0f};

// The same camera for ImGuizmo, which works in OpenGL's terms: clip y up, depth -1..1.
Mat4 gl_perspective(float fov_y, float aspect, float n, float f) {
  Mat4 p;
  p.m.fill(0.0f);
  const float t = 1.0f / std::tan(fov_y * 0.5f);
  p.at(0, 0) = t / aspect;
  p.at(1, 1) = t;
  p.at(2, 2) = (f + n) / (n - f);
  p.at(2, 3) = 2.0f * f * n / (n - f);
  p.at(3, 2) = -1.0f;
  return p;
}

std::array<Vec3, 2> transformed_bounds(const Mat4 &m, const std::array<Vec3, 2> &b) {
  Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
  for (int i = 0; i < 8; ++i) {
    const Vec3 c = atm::gpu::transform_point(m, {(i & 1) ? b[1].x : b[0].x, (i & 2) ? b[1].y : b[0].y, (i & 4) ? b[1].z : b[0].z});
    lo = {std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z)};
    hi = {std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z)};
  }
  return {lo, hi};
}

// The 12 edges of a box, as lines.
atm::gpu::MeshData box_lines(Vec3 lo, Vec3 hi) {
  atm::gpu::MeshData m;
  m.lines = true;
  for (int i = 0; i < 8; ++i)
    m.positions.insert(m.positions.end(), {(i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z});
  for (int a = 0; a < 8; ++a)
    for (const int bit : {1, 2, 4})
      if (!(a & bit))
        m.indices.insert(m.indices.end(), {uint32_t(a), uint32_t(a | bit)});
  return m;
}

float to_display(float linear) { return std::pow(std::clamp(linear, 0.0f, 1.0f), 1.0f / 2.2f); }

} // namespace

struct SceneView::Model {
  fs::file_time_type written{};
  uint64_t key = 0;
  bool uploaded = false;
  std::string error;
  atm::gpu::MeshData mesh; // kept until it is on the GPU
  std::array<Vec3, 2> box{};
  std::array<float, 4> colour{};
};

struct SceneView::Placed {
  std::string id;
  uint64_t key = 0;
  Mat4 upright;            // the file's axes to y up
  Vec3 base;               // the bottom middle of the model, upright but not scaled
  Vec3 anchor;             // where that point stands
  float turn = 0.0f;       // radians around up
  std::array<Vec3, 2> box; // upright, unscaled
  float scale = 1.0f;
  bool pickable = true;
  std::array<float, 4> colour{};

  // Where it stands, turned and sized: the handle's matrix.
  static Mat4 frame_of(Vec3 at, float turn, float s) { return atm::gpu::translation(at) * atm::gpu::rotation_y(turn) * atm::gpu::scaling({s, s, s}); }
  Mat4 model(Vec3 at, float turn_now, float s) const { return frame_of(at, turn_now, s) * atm::gpu::translation({-base.x, -base.y, -base.z}) * upright; }
  std::array<Vec3, 2> world(Vec3 at, float turn_now, float s) const {
    return transformed_bounds(frame_of(at, turn_now, s) * atm::gpu::translation({-base.x, -base.y, -base.z}), box);
  }
};

SceneView::SceneView() = default;
SceneView::~SceneView() {
  if (texture_)
    SDL_DestroyTexture(texture_);
}

void SceneView::set_items(std::vector<SceneItem> items) {
  const auto same = [](const SceneItem &a, const SceneItem &b) {
    return a.id == b.id && a.path == b.path && a.scale == b.scale && a.up_z == b.up_z && a.placed == b.placed && a.turn == b.turn &&
           a.pickable == b.pickable && a.position[0] == b.position[0] && a.position[1] == b.position[1] && a.position[2] == b.position[2];
  };
  if (items.size() == items_.size() && std::equal(items.begin(), items.end(), items_.begin(), same)) {
    items_ = std::move(items); // names may have changed
    return;
  }
  items_ = std::move(items);
  layout_dirty_ = true;
}

void SceneView::ensure_models() {
  ATM_PROFILE_SCOPE("ui.viewport.models");
  for (const SceneItem &item : items_) {
    std::error_code ec;
    const auto written = fs::last_write_time(fs::path(std::u8string(item.path.begin(), item.path.end())), ec);
    auto &slot = models_[item.path];
    if (slot && !ec && slot->written == written)
      continue;
    if (slot && slot->uploaded && raster_)
      raster_->forget(slot->key);
    slot = std::make_unique<Model>();
    slot->written = written;
    slot->key = std::hash<std::string>{}(item.path) | 0x100u; // never the grid's or the box's key
    if (ec) {
      slot->error = "The model file is missing: " + item.path;
      layout_dirty_ = true;
      continue;
    }
    auto loaded = atm::gpu::load_gltf(item.path); // on this thread: a layout model reads in milliseconds
    if (!loaded) {
      slot->error = loaded.error().message;
    } else {
      slot->box = atm::gpu::bounds(loaded->mesh);
      slot->colour = {to_display(loaded->color[0]), to_display(loaded->color[1]), to_display(loaded->color[2]), 1.0f};
      slot->mesh = std::move(loaded->mesh);
    }
    layout_dirty_ = true;
  }
  if (!raster_)
    return;
  for (auto &[path, m] : models_)
    if (m && m->error.empty() && !m->uploaded) {
      if (auto r = raster_->set_mesh(m->key, m->mesh); !r)
        m->error = r.error().message;
      else
        m->uploaded = true;
      m->mesh = {};
    }
}

void SceneView::layout() {
  layout_dirty_ = false;
  ++version_;
  placed_.clear();
  problems_.clear();
  movable_ = false;
  float cursor = 0.0f;
  bool lined = false;
  for (const SceneItem &item : items_) {
    const auto it = models_.find(item.path);
    if (it == models_.end() || !it->second)
      continue;
    const Model &m = *it->second;
    if (!m.error.empty()) {
      problems_[item.id] = m.error;
      continue;
    }
    if (!m.uploaded)
      continue;
    Placed p;
    p.id = item.id;
    p.key = m.key;
    p.upright = item.up_z ? atm::gpu::rotation_x(-kPi / 2.0f) : Mat4{};
    p.box = transformed_bounds(p.upright, m.box);
    p.base = {(p.box[0].x + p.box[1].x) * 0.5f, p.box[0].y, (p.box[0].z + p.box[1].z) * 0.5f};
    p.scale = item.scale;
    p.colour = m.colour;
    p.pickable = item.pickable;
    if (item.placed) {
      p.anchor = {item.position[0], item.position[1], item.position[2]};
      p.turn = item.turn * kPi / 180.0f;
      movable_ = movable_ || item.pickable;
    } else {
      const float width = (p.box[1].x - p.box[0].x) * item.scale;
      p.anchor = {cursor + width * 0.5f, 0.0f, -1.0e9f}; // z marks it as one of the lineup until it is centred below
      cursor += width + kGap;
      lined = true;
    }
    placed_.push_back(p);
  }
  const float shift = (cursor - kGap) * 0.5f; // the lineup centred on the origin
  for (Placed &p : placed_)
    if (lined && p.anchor.z == -1.0e9f) {
      p.anchor.x -= shift;
      p.anchor.z = 0.0f;
    }
  if (placed_.empty() && !stage_)
    framed_ = false;
}

int SceneView::shown() const { return int(placed_.size()); }

float SceneView::height_of(const std::string &id) const {
  for (const Placed &p : placed_)
    if (p.id == id) {
      const float s = scaling_ == id ? live_scale_ : p.scale; // height does not change with a turn around up
      return (p.box[1].y - p.box[0].y) * s;
    }
  return 0.0f;
}

void SceneView::frame(const std::string &id) {
  Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
  bool any = false;
  for (const Placed &p : placed_)
    if (id.empty() || p.id == id) {
      const auto b = p.world(p.anchor, p.turn, p.scale);
      lo = {std::min(lo.x, b[0].x), std::min(lo.y, b[0].y), std::min(lo.z, b[0].z)};
      hi = {std::max(hi.x, b[1].x), std::max(hi.y, b[1].y), std::max(hi.z, b[1].z)};
      any = true;
    }
  if (!any)
    return;
  target_[0] = (lo.x + hi.x) * 0.5f;
  target_[1] = (lo.y + hi.y) * 0.5f;
  target_[2] = (lo.z + hi.z) * 0.5f;
  const float dx = hi.x - lo.x, dy = hi.y - lo.y, dz = hi.z - lo.z;
  const float radius = std::max(stage_ && id.empty() ? 2.5f : 0.05f, 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz));
  distance_ = radius / std::sin(kFov * 0.5f) * 1.2f; // a little room round it
}

SceneEvents SceneView::draw(SDL_Renderer *renderer, ImVec2 size, const std::string &selected, const std::function<void()> &overlay) {
  ATM_PROFILE_SCOPE("ui.viewport");
  SceneEvents events;
  ImGuiIO &io = ImGui::GetIO();
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  size.x = std::max(size.x, 8.0f);
  size.y = std::max(size.y, 8.0f);
  ImDrawList *dl = ImGui::GetWindowDrawList();

  if (!tried_) {
    tried_ = true;
    auto made = atm::gpu::Raster::create();
    if (made)
      raster_ = std::move(*made);
    else
      error_ = made.error().message;
  }
  if (!raster_) {
    ImGui::Dummy(size);
    return events;
  }
  ensure_models();
  if (layout_dirty_)
    layout();
  if (!framed_ && !placed_.empty()) {
    frame("");
    framed_ = true;
  } else if (!framed_ && stage_) { // an empty scene: the middle of the ground, from where a person would stand and look
    target_[0] = 0.0f;
    target_[1] = 0.8f;
    target_[2] = 0.0f;
    yaw_ = 0.5f;
    pitch_ = 0.35f;
    distance_ = 9.0f;
    framed_ = true;
  }
  if (!movable_)
    handle_mode_ = Handle::Scale;

  const Placed *sel = nullptr;
  for (const Placed &p : placed_)
    if (p.id == selected && p.pickable)
      sel = &p;
  if (!sel) {
    scaling_.clear();
    moving_.clear();
  }
  // Where an item is drawn: as saved, or as the handle holds it.
  const auto anchor_of = [&](const Placed &p) { return moving_ == p.id ? Vec3{live_position_[0], live_position_[1], live_position_[2]} : p.anchor; };
  const auto turn_of = [&](const Placed &p) { return moving_ == p.id ? live_turn_ * kPi / 180.0f : p.turn; };
  const auto scale_of = [&](const Placed &p) { return scaling_ == p.id ? live_scale_ : p.scale; };

  // The camera.
  const float cp = std::cos(pitch_), sp = std::sin(pitch_);
  const Vec3 target{target_[0], target_[1], target_[2]};
  const Vec3 eye{target.x + distance_ * cp * std::sin(yaw_), target.y + distance_ * sp, target.z + distance_ * cp * std::cos(yaw_)};
  const Mat4 view = atm::gpu::look_at(eye, target);
  const float aspect = size.x / size.y;
  const float near_m = std::max(0.01f, distance_ * 0.01f), far_m = std::max(200.0f, distance_ * 20.0f);
  const Mat4 projection = atm::gpu::perspective(kFov, aspect, near_m, far_m);
  shown_at_ = p0;
  shown_size_ = size;
  inverse_view_projection_ = atm::gpu::inverse(projection * view).m;

  // The picture, in the window's pixels; drawn again only when what it shows has changed.
  const int w = std::max(1, int(size.x * io.DisplayFramebufferScale.x + 0.5f)), h = std::max(1, int(size.y * io.DisplayFramebufferScale.y + 0.5f));
  char key[320];
  std::snprintf(key, sizeof key, "%d %d %.5f %.5f %.5f %.5f %.5f %.5f %s %.5f %s %.5f %.5f %.5f %.4f %d", w, h, target_[0], target_[1], target_[2], yaw_,
                pitch_, distance_, selected.c_str(), scaling_.empty() ? 0.0f : live_scale_, moving_.c_str(), live_position_[0], live_position_[1],
                live_position_[2], live_turn_, version_);
  if (drawn_key_ != key || !texture_) {
    ATM_PROFILE_SCOPE("ui.viewport.render");
    if (!raster_->has_mesh(kGridMesh))
      (void)raster_->set_mesh(kGridMesh, atm::gpu::grid_lines(20.0f, 1.0f));
    std::vector<atm::gpu::DrawItem> items;
    atm::gpu::DrawItem grid;
    grid.mesh = kGridMesh;
    grid.color = kGridColour;
    grid.id = 0;
    grid.lit = false;
    items.push_back(grid);
    for (size_t i = 0; i < placed_.size(); ++i) {
      const Placed &p = placed_[i];
      atm::gpu::DrawItem d;
      d.mesh = p.key;
      d.model = p.model(anchor_of(p), turn_of(p), scale_of(p));
      d.id = p.pickable ? uint32_t(i + 1) : 0u; // the set is picked as the ground
      d.color = p.colour;
      if (sel == &p)
        for (int c = 0; c < 3; ++c)
          d.color[size_t(c)] = d.color[size_t(c)] * 0.65f + kAccent[size_t(c)] * 0.35f;
      items.push_back(d);
    }
    if (sel) {
      const auto b = sel->world(anchor_of(*sel), turn_of(*sel), scale_of(*sel));
      if (raster_->set_mesh(kBoxMesh, box_lines(b[0], b[1]))) {
        atm::gpu::DrawItem box;
        box.mesh = kBoxMesh;
        box.color = kAccent;
        box.lit = false;
        items.push_back(box);
      }
    }
    atm::gpu::RasterView rv;
    rv.width = w;
    rv.height = h;
    rv.view = view;
    rv.projection = projection;
    rv.clear = kClear;
    atm::gpu::RasterOut out;
    if (auto r = raster_->render(rv, items, out); !r) {
      error_ = r.error().message;
      ImGui::Dummy(size);
      return events;
    }
    if (!texture_ || tex_w_ != w || tex_h_ != h) {
      if (texture_)
        SDL_DestroyTexture(texture_);
      texture_ = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, w, h);
      tex_w_ = w;
      tex_h_ = h;
    }
    if (texture_)
      SDL_UpdateTexture(texture_, nullptr, out.rgba.data(), w * 4);
    ids_ = std::move(out.ids);
    drawn_key_ = key;
  }
  if (texture_)
    dl->AddImage(ImTextureID(reinterpret_cast<intptr_t>(texture_)), p0, ImVec2(p0.x + size.x, p0.y + size.y));

  // The handle on the selected item, at its feet (before the button below, which would otherwise take the click). Move works
  // along the ground's axes, Turn around up; Ctrl snaps them to 10 cm and 15 degrees.
  ImGuizmo::BeginFrame();
  ImGuizmo::AllowAxisFlip(false); // the arrows point along +x, +y and +z, as the numbers in Properties count
  ImGuizmo::SetDrawlist(dl);
  ImGuizmo::SetOrthographic(false);
  ImGuizmo::SetRect(p0.x, p0.y, size.x, size.y);
  has_handle_ = false;
  if (sel) {
    const Vec3 at_now = anchor_of(*sel);
    const float turn_now = turn_of(*sel), s = scale_of(*sel);
    const Vec3 at = atm::gpu::transform_point(projection * view, at_now);
    if (at.z > 0.0f && at.z < 1.0f) {
      const auto to_screen = [&](Vec3 ndc) { return ImVec2(p0.x + (ndc.x + 1.0f) * 0.5f * size.x, p0.y + (ndc.y + 1.0f) * 0.5f * size.y); };
      handle_ = to_screen(at);
      has_handle_ = true;
      // How long ImGuizmo draws its handles: 0.1 of the picture's width (its "clip space" size) for one camera-right metre here.
      const Mat4 vi = atm::gpu::inverse(view);
      const Vec3 right_end = atm::gpu::transform_point(projection * view, {at_now.x + vi.at(0, 0), at_now.y + vi.at(1, 0), at_now.z + vi.at(2, 0)});
      float dx = right_end.x - at.x, dy = right_end.y - at.y;
      if (aspect < 1.0f)
        dx *= aspect;
      else
        dy /= aspect;
      const float factor = 0.1f / std::max(1e-6f, std::sqrt(dx * dx + dy * dy));
      // Move: 60 % along the x arrow; Turn: on the ring (1.2 times as far out), where it crosses +x.
      const float along = handle_mode_ == Handle::Turn ? 1.2f : 0.6f;
      handle_arrow_ = to_screen(atm::gpu::transform_point(projection * view, {at_now.x + factor * along, at_now.y, at_now.z}));
    }
    Mat4 handle = Placed::frame_of(at_now, turn_now, s);
    const Mat4 gl_projection = gl_perspective(kFov, aspect, near_m, far_m);
    const ImGuizmo::OPERATION op = handle_mode_ == Handle::Move ? ImGuizmo::TRANSLATE : handle_mode_ == Handle::Turn ? ImGuizmo::ROTATE_Y : ImGuizmo::SCALE;
    const float move_snap[3] = {0.1f, 0.1f, 0.1f}, turn_snap[3] = {15.0f, 15.0f, 15.0f};
    const float *snap = !io.KeyCtrl ? nullptr : handle_mode_ == Handle::Move ? move_snap : handle_mode_ == Handle::Turn ? turn_snap : nullptr;
    ImGuizmo::Manipulate(view.m.data(), gl_projection.m.data(), op, handle_mode_ == Handle::Scale ? ImGuizmo::LOCAL : ImGuizmo::WORLD, handle.m.data(),
                         nullptr, snap);
    if (ImGuizmo::IsUsing()) {
      if (handle_mode_ == Handle::Scale) {
        // The axis moved most sets the size: the model keeps its proportions.
        float best = s, change = 0.0f;
        for (int axis = 0; axis < 3; ++axis) {
          const float len = std::sqrt(handle.at(0, axis) * handle.at(0, axis) + handle.at(1, axis) * handle.at(1, axis) + handle.at(2, axis) * handle.at(2, axis));
          if (len > 0.0f && std::abs(std::log(len / s)) > change) {
            change = std::abs(std::log(len / s));
            best = len;
          }
        }
        scaling_ = sel->id;
        live_scale_ = std::clamp(best, 0.001f, 1000.0f);
      } else {
        if (moving_ != sel->id) {
          live_position_[0] = sel->anchor.x;
          live_position_[1] = sel->anchor.y;
          live_position_[2] = sel->anchor.z;
          live_turn_ = sel->turn * 180.0f / kPi;
        }
        moving_ = sel->id;
        if (handle_mode_ == Handle::Move) {
          for (int i = 0; i < 3; ++i)
            live_position_[i] = handle.at(i, 3);
        } else {
          float degrees = std::atan2(handle.at(0, 2), handle.at(2, 2)) * 180.0f / kPi;
          if (io.KeyCtrl)
            degrees = std::round(degrees / 15.0f) * 15.0f;
          live_turn_ = degrees;
        }
      }
    } else if (scaling_ == sel->id) {
      events.scaled = scaling_;
      events.new_scale = live_scale_;
      scaling_.clear();
    } else if (moving_ == sel->id) {
      events.moved = moving_;
      for (int i = 0; i < 3; ++i)
        events.new_position[i] = live_position_[i];
      events.new_turn = live_turn_;
      moving_.clear(); // the item shows where it was until the project says where it is now: a frame at most
      for (Placed &p : placed_)
        if (p.id == events.moved) {
          p.anchor = {live_position_[0], live_position_[1], live_position_[2]};
          p.turn = live_turn_ * kPi / 180.0f;
        }
    }
  }

  if (overlay) {
    overlay();
    ImGui::SetCursorScreenPos(p0);
  }

  // The mouse: a click picks, a drag with the left or middle button orbits, with the right button (or Shift + middle)
  // pans, and the wheel zooms.
  // Over the handle (or holding it) the picture is not a button: ImGuizmo takes a click only when no item is hovered, in this
  // frame or the one before. A drag that started on the picture keeps it.
  ImGui::SetCursorScreenPos(p0);
  const ImGuiID button = ImGui::GetID("##viewport");
  if ((ImGuizmo::IsOver() || ImGuizmo::IsUsing()) && ImGui::GetActiveID() != button) {
    ImGui::Dummy(size);
    return events;
  }
  ImGui::InvisibleButton("##viewport", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();
  if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
    dragging_ = false;
    gizmo_drag_ = ImGuizmo::IsOver();
  }
  const auto orbit = [&](ImVec2 d) {
    yaw_ -= d.x * 0.008f;
    pitch_ = std::clamp(pitch_ + d.y * 0.008f, -1.5f, 1.5f);
  };
  const auto pan = [&](ImVec2 d) {
    // Along the camera's right and up, by as much as the ground under the target moves on the screen.
    const float per_px = 2.0f * distance_ * std::tan(kFov * 0.5f) / size.y;
    const float right[3] = {std::cos(yaw_), 0.0f, -std::sin(yaw_)};
    const float up[3] = {-sp * std::sin(yaw_), cp, -sp * std::cos(yaw_)};
    for (int i = 0; i < 3; ++i)
      target_[i] += (-d.x * right[i] + d.y * up[i]) * per_px;
  };
  if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left) && !gizmo_drag_ && !ImGuizmo::IsUsing()) {
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f))
      dragging_ = true;
    if (dragging_)
      orbit(io.MouseDelta);
  }
  if (active && ImGui::IsMouseDown(ImGuiMouseButton_Middle))
    io.KeyShift ? pan(io.MouseDelta) : orbit(io.MouseDelta);
  if (active && ImGui::IsMouseDown(ImGuiMouseButton_Right))
    pan(io.MouseDelta);
  if (ImGui::IsItemDeactivated() && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && !dragging_ && !gizmo_drag_ && hovered) {
    events.clicked = true;
    const ImVec2 m = io.MousePos;
    const int x = std::clamp(int((m.x - p0.x) / size.x * float(tex_w_)), 0, std::max(0, tex_w_ - 1));
    const int y = std::clamp(int((m.y - p0.y) / size.y * float(tex_h_)), 0, std::max(0, tex_h_ - 1));
    const size_t at = size_t(y) * size_t(tex_w_) + size_t(x);
    if (at < ids_.size() && ids_[at] > 0 && ids_[at] <= placed_.size())
      events.picked = placed_[ids_[at] - 1].id;
  }
  if (hovered && io.MouseWheel != 0.0f)
    distance_ = std::clamp(distance_ * std::pow(0.85f, io.MouseWheel), 0.05f, 5000.0f);
  if ((hovered || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) && !io.WantTextInput && !io.KeyCtrl) {
    if (ImGui::IsKeyPressed(ImGuiKey_F, false))
      frame(sel ? selected : "");
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false))
      frame("");
    if (movable_ && ImGui::IsKeyPressed(ImGuiKey_W, false))
      handle_mode_ = Handle::Move;
    if (movable_ && ImGui::IsKeyPressed(ImGuiKey_E, false))
      handle_mode_ = Handle::Turn;
    if (ImGui::IsKeyPressed(ImGuiKey_R, false))
      handle_mode_ = Handle::Scale;
  }
  return events;
}

bool SceneView::ground_at(ImVec2 screen, float out[3]) const {
  Mat4 inv;
  inv.m = inverse_view_projection_;
  const float x = (screen.x - shown_at_.x) / shown_size_.x * 2.0f - 1.0f, y = (screen.y - shown_at_.y) / shown_size_.y * 2.0f - 1.0f;
  const Vec3 a = atm::gpu::transform_point(inv, {x, y, 0.0f}), b = atm::gpu::transform_point(inv, {x, y, 1.0f});
  if (std::abs(b.y - a.y) < 1e-6f)
    return false;
  const float t = -a.y / (b.y - a.y);
  if (t < 0.0f || t > 1.0f)
    return false;
  out[0] = a.x + (b.x - a.x) * t;
  out[1] = 0.0f;
  out[2] = a.z + (b.z - a.z) * t;
  return true;
}

} // namespace atm::editor
