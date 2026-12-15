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

constexpr float kGap = 0.4f;           // metres between the entries in the lineup
constexpr uint64_t kGridMesh = 1, kBoxMesh = 2, kPathMesh = 3, kTalkMesh = 4, kCameraMesh = 16; // 16 + n: the n-th camera's frustum (model keys are above 255)
constexpr float kPi = 3.14159265f;

// The ground and the picked-out colour, as the picture shows them (the targets hold display values, not linear light).
constexpr std::array<float, 4> kClear{0.071f, 0.086f, 0.122f, 1.0f};
constexpr std::array<float, 4> kGridColour{0.20f, 0.23f, 0.29f, 1.0f};
constexpr std::array<float, 4> kAccent{1.0f, 0.478f, 0.239f, 1.0f};
constexpr std::array<float, 4> kTalk{0.55f, 0.6f, 0.7f, 1.0f}, kTalkCrossed{1.0f, 0.75f, 0.2f, 1.0f};
constexpr std::array<float, 4> kCameraColour{0.62f, 0.68f, 0.78f, 1.0f};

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
  std::vector<atm::gpu::ModelPart> parts; // colours as the picture shows them
};

struct SceneView::Placed {
  std::string id;
  uint64_t key = 0;
  Mat4 upright;            // the file's axes to y up
  Vec3 base;               // the bottom middle of the model, upright but not scaled
  Vec3 anchor;             // where that point stands
  float turn = 0.0f;       // radians around up
  std::array<Vec3, 2> box; // upright, unscaled
  std::array<Vec3, 2> file_box; // as the file has it
  bool up_z = false;
  float scale = 1.0f;
  bool pickable = true, ghost = false;
  std::vector<atm::gpu::ModelPart> parts;

  // Where it stands, turned and sized: the handle's matrix.
  static Mat4 frame_of(Vec3 at, float turn, float s) { return atm::gpu::translation(at) * atm::gpu::rotation_y(turn) * atm::gpu::scaling({s, s, s}); }
  Mat4 model(Vec3 at, float turn_now, float s) const { return atm::gpu::stand(file_box, up_z, at, turn_now, s); } // as shot.render draws it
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
           a.pickable == b.pickable && a.ghost == b.ghost && a.position[0] == b.position[0] && a.position[1] == b.position[1] && a.position[2] == b.position[2];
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
      slot->parts = loaded->parts;
      for (atm::gpu::ModelPart &part : slot->parts)
        part.color = {to_display(part.color[0]), to_display(part.color[1]), to_display(part.color[2]), 1.0f};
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
    p.file_box = m.box;
    p.up_z = item.up_z;
    p.base = {(p.box[0].x + p.box[1].x) * 0.5f, p.box[0].y, (p.box[0].z + p.box[1].z) * 0.5f};
    p.scale = item.scale;
    p.parts = m.parts;
    p.pickable = item.pickable;
    p.ghost = item.ghost;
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
  if (id.empty()) // the cameras too, so the free view shows where each shot is seen from
    for (const CameraMark &c : cameras_) {
      lo = {std::min(lo.x, c.position[0]), std::min(lo.y, c.position[1]), std::min(lo.z, c.position[2])};
      hi = {std::max(hi.x, c.position[0]), std::max(hi.y, c.position[1]), std::max(hi.z, c.position[2])};
      any = true;
    }
  if (!any)
    return;
  target_[0] = (lo.x + hi.x) * 0.5f;
  target_[1] = (lo.y + hi.y) * 0.5f;
  target_[2] = (lo.z + hi.z) * 0.5f;
  const float dx = hi.x - lo.x, dy = hi.y - lo.y, dz = hi.z - lo.z;
  const float radius = std::max(stage_ && id.empty() ? 2.5f : 0.05f, 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz));
  distance_ = radius / std::sin(std::min(fov_, fov_ * aspect_hint_) * 0.5f) * 1.2f; // a little room round it
}

void SceneView::set_cameras(std::vector<CameraMark> cameras) { cameras_ = std::move(cameras); }

Orbit SceneView::orbit() const {
  Orbit o;
  for (int i = 0; i < 3; ++i)
    o.target[i] = target_[i];
  o.yaw = yaw_;
  o.pitch = pitch_;
  o.distance = distance_;
  o.fov_y = fov_;
  return o;
}

void SceneView::set_orbit(const Orbit &o) {
  for (int i = 0; i < 3; ++i)
    target_[i] = o.target[i];
  yaw_ = o.yaw;
  pitch_ = o.pitch;
  distance_ = o.distance;
  fov_ = o.fov_y;
  framed_ = true;
}

void SceneView::look_from(const float position[3], const float target[3], float fov_y) {
  const float ox = position[0] - target[0], oy = position[1] - target[1], oz = position[2] - target[2];
  const float d = std::sqrt(ox * ox + oy * oy + oz * oz);
  if (d < 1e-4f)
    return;
  for (int i = 0; i < 3; ++i)
    target_[i] = target[i];
  distance_ = d;
  pitch_ = std::asin(std::clamp(oy / d, -1.0f, 1.0f));
  yaw_ = std::atan2(ox, oz);
  fov_ = fov_y;
  framed_ = true;
}

void SceneView::eye(float position[3], float target[3]) const {
  const float cp = std::cos(pitch_), sp = std::sin(pitch_);
  position[0] = target_[0] + distance_ * cp * std::sin(yaw_);
  position[1] = target_[1] + distance_ * sp;
  position[2] = target_[2] + distance_ * cp * std::cos(yaw_);
  for (int i = 0; i < 3; ++i)
    target[i] = target_[i];
}

namespace {

// A camera's way of looking: the angle around up (0 along +z), the angle above level, and how far its target is.
struct Look {
  float yaw = 0.0f, pitch = 0.0f, distance = 1.0f;
};
Look look_of(const CameraMark &c) {
  const float fx = c.target[0] - c.position[0], fy = c.target[1] - c.position[1], fz = c.target[2] - c.position[2];
  Look l;
  l.distance = std::max(1e-4f, std::sqrt(fx * fx + fy * fy + fz * fz));
  l.yaw = std::atan2(fx, fz);
  l.pitch = std::asin(std::clamp(fy / l.distance, -1.0f, 1.0f));
  return l;
}
Vec3 forward_of(float yaw, float pitch) { return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)}; }

// A wire frustum 0.8 m deep in the frame's shape, with a small triangle on its top edge (which way is up).
atm::gpu::MeshData frustum_lines(Vec3 at, Vec3 f, float fov_y, float aspect) {
  const Vec3 up{0.0f, 1.0f, 0.0f};
  Vec3 r{f.y * up.z - f.z * up.y, f.z * up.x - f.x * up.z, f.x * up.y - f.y * up.x};
  float rl = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
  if (rl < 1e-5f)
    r = {1.0f, 0.0f, 0.0f}, rl = 1.0f;
  r = {r.x / rl, r.y / rl, r.z / rl};
  const Vec3 u{r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x};
  const float depth = 0.8f, hh = depth * std::tan(fov_y * 0.5f), hw = hh * aspect;
  const auto pt = [&](float a, float b, float c) { return Vec3{at.x + f.x * a + r.x * b + u.x * c, at.y + f.y * a + r.y * b + u.y * c, at.z + f.z * a + r.z * b + u.z * c}; };
  const Vec3 pts[] = {at, pt(depth, -hw, -hh), pt(depth, hw, -hh), pt(depth, hw, hh), pt(depth, -hw, hh), pt(depth, -hw * 0.4f, hh * 1.1f), pt(depth, hw * 0.4f, hh * 1.1f),
                      pt(depth, 0.0f, hh * 1.5f)};
  atm::gpu::MeshData m;
  m.lines = true;
  for (const Vec3 &p : pts)
    m.positions.insert(m.positions.end(), {p.x, p.y, p.z});
  m.indices = {0, 1, 0, 2, 0, 3, 0, 4, 1, 2, 2, 3, 3, 4, 4, 1, 5, 6, 6, 7, 7, 5};
  return m;
}

} // namespace

SceneEvents SceneView::draw(SDL_Renderer *renderer, ImVec2 size, const std::string &selected, const std::function<void()> &overlay) {
  ATM_PROFILE_SCOPE("ui.viewport");
  SceneEvents events;
  ImGuiIO &io = ImGui::GetIO();
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  size.x = std::max(size.x, 8.0f);
  size.y = std::max(size.y, 8.0f);
  ImDrawList *dl = ImGui::GetWindowDrawList();
  aspect_hint_ = size.x / size.y;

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
  const bool any_camera = std::any_of(cameras_.begin(), cameras_.end(), [&](const CameraMark &c) { return c.id == selected; });
  if (!movable_ && !any_camera)
    handle_mode_ = Handle::Scale;

  const Placed *sel = nullptr;
  for (const Placed &p : placed_)
    if (p.id == selected && p.pickable)
      sel = &p;
  const CameraMark *sel_cam = nullptr;
  for (const CameraMark &c : cameras_)
    if (c.id == selected)
      sel_cam = &c;
  if (sel_cam && handle_mode_ == Handle::Scale)
    handle_mode_ = Handle::Move; // a camera has no size
  if (!sel)
    scaling_.clear();
  if (!sel && !sel_cam)
    moving_.clear();
  // Where an item is drawn: as saved, or as the handle holds it.
  const auto anchor_of = [&](const Placed &p) { return moving_ == p.id ? Vec3{live_position_[0], live_position_[1], live_position_[2]} : p.anchor; };
  const auto turn_of = [&](const Placed &p) { return moving_ == p.id ? live_turn_ * kPi / 180.0f : p.turn; };
  const auto scale_of = [&](const Placed &p) { return scaling_ == p.id ? live_scale_ : p.scale; };
  // A camera as the handle holds it: moved, and turned around up with its pitch kept.
  const auto camera_now = [&](const CameraMark &c, Vec3 &at, float &yaw, float &pitch) {
    const Look l = look_of(c);
    at = {c.position[0], c.position[1], c.position[2]};
    yaw = l.yaw;
    pitch = l.pitch;
    if (moving_ == c.id) {
      at = {live_position_[0], live_position_[1], live_position_[2]};
      yaw = live_turn_ * kPi / 180.0f;
    }
  };

  // The camera.
  const float cp = std::cos(pitch_), sp = std::sin(pitch_);
  const Vec3 target{target_[0], target_[1], target_[2]};
  const Vec3 eye{target.x + distance_ * cp * std::sin(yaw_), target.y + distance_ * sp, target.z + distance_ * cp * std::cos(yaw_)};
  const Mat4 view = atm::gpu::look_at(eye, target);
  const float aspect = size.x / size.y;
  const float near_m = std::max(0.01f, distance_ * 0.01f), far_m = std::max(200.0f, distance_ * 20.0f);
  const Mat4 projection = atm::gpu::perspective(fov_, aspect, near_m, far_m);
  shown_at_ = p0;
  shown_size_ = size;
  inverse_view_projection_ = atm::gpu::inverse(projection * view).m;

  // The picture, in the window's pixels; drawn again only when what it shows has changed.
  const int w = std::max(1, int(size.x * io.DisplayFramebufferScale.x + 0.5f)), h = std::max(1, int(size.y * io.DisplayFramebufferScale.y + 0.5f));
  char head[320];
  std::snprintf(head, sizeof head, "%d %d %.5f %.5f %.5f %.5f %.5f %.5f %.5f %s %.5f %s %.5f %.5f %.5f %.4f %d", w, h, target_[0], target_[1], target_[2], yaw_,
                pitch_, distance_, fov_, selected.c_str(), scaling_.empty() ? 0.0f : live_scale_, moving_.c_str(), live_position_[0], live_position_[1],
                live_position_[2], live_turn_, version_);
  std::string key = head;
  for (const CameraMark &c : cameras_) {
    char one[200];
    std::snprintf(one, sizeof one, "|%s %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f", c.id.c_str(), c.position[0], c.position[1], c.position[2], c.target[0], c.target[1],
                  c.target[2], c.fov_y, c.aspect);
    key += one;
  }
  for (const auto &l : paths_) {
    char one[120];
    std::snprintf(one, sizeof one, "/%.3f %.3f %.3f %.3f %.3f %.3f", l[0], l[1], l[2], l[3], l[4], l[5]);
    key += one;
  }
  key += talk_crossed_ ? "|talk!" : "|talk";
  for (const auto &l : talk_lines_) {
    char one[120];
    std::snprintf(one, sizeof one, "/%.3f %.3f %.3f %.3f %.3f %.3f", l[0], l[1], l[2], l[3], l[4], l[5]);
    key += one;
  }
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
    for (const Placed &p : placed_)
      if (!p.pickable) // a set: its floor is the ground, the grid just under it (on it, the two fight in the depth test)
        grid.model = atm::gpu::translation({0.0f, -0.05f, 0.0f});
    items.push_back(grid);
    for (size_t i = 0; i < placed_.size(); ++i) {
      const Placed &p = placed_[i];
      atm::gpu::DrawItem d;
      d.mesh = p.key;
      d.model = p.model(anchor_of(p), turn_of(p), scale_of(p));
      d.id = p.pickable ? uint32_t(i + 1) : 0u; // the set is picked as the ground
      for (const atm::gpu::ModelPart &part : p.parts) {
        d.first = part.first;
        d.count = part.count;
        d.color = part.color;
        if (sel == &p)
          for (int c = 0; c < 3; ++c)
            d.color[size_t(c)] = d.color[size_t(c)] * 0.65f + kAccent[size_t(c)] * 0.35f;
        if (p.ghost) // faint: most of the way to the background
          for (int c = 0; c < 3; ++c)
            d.color[size_t(c)] = d.color[size_t(c)] * 0.35f + kClear[size_t(c)] * 0.65f;
        items.push_back(d);
      }
    }
    if (!paths_.empty()) {
      atm::gpu::MeshData m;
      m.lines = true;
      for (const auto &l : paths_) {
        const uint32_t at = uint32_t(m.positions.size() / 3);
        m.positions.insert(m.positions.end(), {l[0], l[1] + 0.02f, l[2], l[3], l[4] + 0.02f, l[5]});
        m.indices.insert(m.indices.end(), {at, at + 1});
      }
      if (raster_->set_mesh(kPathMesh, m)) {
        atm::gpu::DrawItem d;
        d.mesh = kPathMesh;
        d.lit = false;
        d.color = kAccent;
        items.push_back(d);
      }
    }
    if (!talk_lines_.empty()) {
      atm::gpu::MeshData m;
      m.lines = true;
      for (const auto &l : talk_lines_) {
        const uint32_t at = uint32_t(m.positions.size() / 3);
        m.positions.insert(m.positions.end(), {l[0], l[1] + 0.015f, l[2], l[3], l[4] + 0.015f, l[5]});
        m.indices.insert(m.indices.end(), {at, at + 1});
      }
      if (raster_->set_mesh(kTalkMesh, m)) {
        atm::gpu::DrawItem d;
        d.mesh = kTalkMesh;
        d.lit = false;
        d.color = talk_crossed_ ? kTalkCrossed : kTalk;
        items.push_back(d);
      }
    }
    for (size_t j = 0; j < cameras_.size() && j < 200; ++j) {
      const CameraMark &c = cameras_[j];
      Vec3 at;
      float yaw = 0.0f, pitch = 0.0f;
      camera_now(c, at, yaw, pitch);
      const uint64_t mesh = kCameraMesh + j;
      if (!raster_->set_mesh(mesh, frustum_lines(at, forward_of(yaw, pitch), c.fov_y, c.aspect)))
        continue;
      atm::gpu::DrawItem d;
      d.mesh = mesh;
      d.lit = false;
      d.id = uint32_t(placed_.size() + 1 + j);
      d.color = sel_cam == &c ? kAccent : kCameraColour;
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

  // The handle on the selected item or camera, at its feet (before the button below, which would otherwise take the click).
  // Move works along the ground's axes, Turn around up; Ctrl snaps them to 10 cm and 15 degrees.
  ImGuizmo::BeginFrame();
  ImGuizmo::AllowAxisFlip(false); // the arrows point along +x, +y and +z, as the numbers in Properties count
  ImGuizmo::SetDrawlist(dl);
  ImGuizmo::SetOrthographic(false);
  ImGuizmo::SetRect(p0.x, p0.y, size.x, size.y);
  has_handle_ = false;
  if (sel || sel_cam) {
    Vec3 at_now;
    float turn_now = 0.0f, s = 1.0f, cam_pitch = 0.0f;
    std::string id;
    if (sel) {
      at_now = anchor_of(*sel);
      turn_now = turn_of(*sel);
      s = scale_of(*sel);
      id = sel->id;
    } else {
      camera_now(*sel_cam, at_now, turn_now, cam_pitch);
      id = sel_cam->id;
    }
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
    const Mat4 gl_projection = gl_perspective(fov_, aspect, near_m, far_m);
    const ImGuizmo::OPERATION op = handle_mode_ == Handle::Move ? ImGuizmo::TRANSLATE : handle_mode_ == Handle::Turn ? ImGuizmo::ROTATE_Y : ImGuizmo::SCALE;
    const float move_snap[3] = {0.1f, 0.1f, 0.1f}, turn_snap[3] = {15.0f, 15.0f, 15.0f};
    const float *snap = !io.KeyCtrl ? nullptr : handle_mode_ == Handle::Move ? move_snap : handle_mode_ == Handle::Turn ? turn_snap : nullptr;
    ImGuizmo::Manipulate(view.m.data(), gl_projection.m.data(), op, handle_mode_ == Handle::Scale ? ImGuizmo::LOCAL : ImGuizmo::WORLD, handle.m.data(),
                         nullptr, snap);
    if (ImGuizmo::IsUsing()) {
      if (handle_mode_ == Handle::Scale && sel) {
        // The axis moved most sets the size: the model keeps its proportions.
        float best = s, change = 0.0f;
        for (int axis = 0; axis < 3; ++axis) {
          const float len = std::sqrt(handle.at(0, axis) * handle.at(0, axis) + handle.at(1, axis) * handle.at(1, axis) + handle.at(2, axis) * handle.at(2, axis));
          if (len > 0.0f && std::abs(std::log(len / s)) > change) {
            change = std::abs(std::log(len / s));
            best = len;
          }
        }
        scaling_ = id;
        live_scale_ = std::clamp(best, 0.001f, 1000.0f);
      } else if (handle_mode_ != Handle::Scale) {
        if (moving_ != id) {
          live_position_[0] = at_now.x;
          live_position_[1] = at_now.y;
          live_position_[2] = at_now.z;
          live_turn_ = turn_now * 180.0f / kPi;
        }
        moving_ = id;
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
    } else if (scaling_ == id) {
      events.scaled = scaling_;
      events.new_scale = live_scale_;
      scaling_.clear();
    } else if (moving_ == id) {
      events.moved = moving_;
      for (int i = 0; i < 3; ++i)
        events.new_position[i] = live_position_[i];
      events.new_turn = live_turn_;
      moving_.clear(); // shown where it was let go of until the project says where it is now: a frame at most
      for (Placed &p : placed_)
        if (p.id == events.moved) {
          p.anchor = {live_position_[0], live_position_[1], live_position_[2]};
          p.turn = live_turn_ * kPi / 180.0f;
        }
      for (CameraMark &c : cameras_)
        if (c.id == events.moved) {
          const Look l = look_of(c);
          const Vec3 f = forward_of(live_turn_ * kPi / 180.0f, l.pitch);
          for (int i = 0; i < 3; ++i)
            c.position[i] = live_position_[i];
          c.target[0] = live_position_[0] + f.x * l.distance;
          c.target[1] = live_position_[1] + f.y * l.distance;
          c.target[2] = live_position_[2] + f.z * l.distance;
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
    if (d.x == 0.0f && d.y == 0.0f)
      return;
    yaw_ -= d.x * 0.008f;
    pitch_ = std::clamp(pitch_ + d.y * 0.008f, -1.5f, 1.5f);
    events.view_changed = true;
  };
  const auto pan = [&](ImVec2 d) {
    if (d.x == 0.0f && d.y == 0.0f)
      return;
    // Along the camera's right and up, by as much as the ground under the target moves on the screen.
    const float per_px = 2.0f * distance_ * std::tan(fov_ * 0.5f) / size.y;
    const float right[3] = {std::cos(yaw_), 0.0f, -std::sin(yaw_)};
    const float up[3] = {-sp * std::sin(yaw_), cp, -sp * std::cos(yaw_)};
    for (int i = 0; i < 3; ++i)
      target_[i] += (-d.x * right[i] + d.y * up[i]) * per_px;
    events.view_changed = true;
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
    else if (at < ids_.size() && ids_[at] > placed_.size() && ids_[at] - placed_.size() - 1 < cameras_.size())
      events.picked = cameras_[ids_[at] - placed_.size() - 1].id;
  }
  if (hovered && io.MouseWheel != 0.0f) {
    distance_ = std::clamp(distance_ * std::pow(0.85f, io.MouseWheel), 0.05f, 5000.0f);
    events.view_changed = true;
  }
  if ((hovered || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) && !io.WantTextInput && !io.KeyCtrl) {
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) {
      frame(sel ? selected : "");
      events.view_changed = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) {
      frame("");
      events.view_changed = true;
    }
    if ((movable_ || sel_cam) && ImGui::IsKeyPressed(ImGuiKey_W, false))
      handle_mode_ = Handle::Move;
    if ((movable_ || sel_cam) && ImGui::IsKeyPressed(ImGuiKey_E, false))
      handle_mode_ = Handle::Turn;
    if (!sel_cam && ImGui::IsKeyPressed(ImGuiKey_R, false))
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
