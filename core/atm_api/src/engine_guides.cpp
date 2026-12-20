// shot.render: a shot's guides drawn from its camera with atm_gpu's Raster (docs/plans/world-and-3d-workspace.md, Step 4a):
// the colour picture, the depth and a mask per placement, the pictures a first frame and a video are made from. The scene
// is laid out as the editor's Camera view lays it out (gpu::stand, gpu::shot_camera, gen::lens_fov_y), so what is seen
// there is what is drawn here.
#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>

#include "atm/base/hash.hpp"
#include "atm/base/id.hpp"
#include "atm/gen/cast.hpp"
#include "atm/gen/models.hpp"
#include "atm/gen/stand_in.hpp"
#include "atm/gen/world.hpp"
#include "atm/media/media.hpp"
#include "engine_impl.hpp"

namespace atm::api {
namespace {

const json &object_at(const json &owner, const char *key) {
  static const json none = json::object();
  const auto it = owner.is_object() ? owner.find(key) : owner.end();
  return owner.is_object() && it != owner.end() && it->is_object() ? *it : none;
}

gpu::Vec3 point_of(const json &v, gpu::Vec3 fallback) {
  if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number())
    return fallback;
  return {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()};
}

float to_display(float linear) { return std::pow(std::clamp(linear, 0.0f, 1.0f), 1.0f / 2.2f); }

constexpr uint64_t kGroundMesh = 1;
constexpr std::array<float, 4> kSky{0.62f, 0.66f, 0.72f, 1.0f}, kGround{0.42f, 0.42f, 0.42f, 1.0f};

Result<void> write_grey(const std::string &path, const std::vector<uint8_t> &grey, int w, int h) {
  std::vector<uint8_t> bgrx(size_t(w) * size_t(h) * 4, 255);
  for (size_t i = 0; i < grey.size(); ++i)
    bgrx[i * 4] = bgrx[i * 4 + 1] = bgrx[i * 4 + 2] = grey[i];
  return media::write_png(path, bgrx.data(), w, h);
}

double r3(double v) { return std::round(v * 1000.0) / 1000.0; }

// Which way a placement faces, seen from the camera: its forward (+z turned by `turn`) against the way to the camera.
std::string facing_words(gpu::Vec3 eye, gpu::Vec3 at, float turn) {
  const float fx = std::sin(turn), fz = std::cos(turn);                // where it faces
  float tx = eye.x - at.x, tz = eye.z - at.z;                           // towards the camera, on the ground
  const float tl = std::sqrt(tx * tx + tz * tz);
  if (tl < 1e-4f)
    return "";
  tx /= tl;
  tz /= tl;
  const float cosine = std::clamp(fx * tx + fz * tz, -1.0f, 1.0f);
  const float degrees = std::acos(cosine) * 180.0f / 3.14159265f;
  // Left or right of the frame: the camera's right on the ground is (-tz, tx) seen from the camera, which looks along -t.
  const bool to_right = fx * (-tz) + fz * tx < 0.0f;
  const char *side = to_right ? "right" : "left";
  if (degrees < 30.0f)
    return "facing the camera";
  if (degrees < 70.0f)
    return std::string("turned three quarters towards the camera, facing frame ") + side;
  if (degrees < 110.0f)
    return std::string("in profile, facing frame ") + side;
  if (degrees < 150.0f)
    return std::string("turned three quarters away from the camera, towards frame ") + side;
  return "with the back to the camera";
}

// How much of a standing figure shows, from where its feet and the top of its head fall in the frame (0 top, 1 bottom).
std::string figure_words(float head_y, float feet_y) {
  if (feet_y <= 1.0f && head_y >= 0.0f)
    return "seen full figure, head to feet";
  const float span = std::max(1e-4f, feet_y - head_y), seen = (1.0f - std::max(0.0f, head_y)) / span; // the share from the top down
  if (head_y < 0.0f && feet_y <= 1.0f)
    return "seen from the shoulders down, the head out of the frame";
  if (seen > 0.72f)
    return "seen from the knees up";
  if (seen > 0.5f)
    return "seen from the waist up";
  if (seen > 0.32f)
    return "seen from the chest up";
  return "seen in a close-up of the face";
}

const char *third_words(double middle_x) { return middle_x < 0.36 ? "on the left of the frame" : middle_x > 0.64 ? "on the right of the frame" : "in the middle of the frame"; }

} // namespace

  // shot.render {project, shot, scene?, sequence?, width?, height?}
namespace {

// "the cup" for a placed thing of a plain name; a name of its own ("Grandpa's Chair") as it is written.
std::string the_thing(const json &scene, const json &cast, const std::string &placement) {
  const std::string name =
      object_at(cast, object_at(object_at(scene, "placements"), placement.c_str()).value("entry", std::string()).c_str()).value("name", placement);
  if (name.empty())
    return name;
  const bool plain = std::none_of(name.begin() + 1, name.end(), [](char c) { return std::isupper(static_cast<unsigned char>(c)) || c == '\''; });
  if (!plain)
    return name;
  std::string s = name;
  s[0] = char(std::tolower(static_cast<unsigned char>(s[0])));
  return "the " + s;
}

std::string capitalised(std::string s) {
  if (!s.empty())
    s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
  return s;
}

} // namespace

Result<json> Engine::Impl::shot_render(const json &params) {
  ATM_PROFILE_SCOPE("api.shot_render");
  ATM_TRY(Project *pr, project(params));
  const json &root = pr->doc.root();
  const std::string who = params.value("shot", std::string());
  bool ambiguous = false;
  const gen::ShotRef ref = gen::find_shot(object_at(root, "scenes"), who, params.value("scene", std::string()), &ambiguous);
  if (ambiguous)
    return fail(ErrorCode::InvalidArgument, "G_WORLD", "Several shots are named \"" + who + "\".", {}, "Give the shot's sht_ ID, or the scene it is in.");
  if (ref.shot.empty())
    return fail(ErrorCode::UnknownId, "G_WORLD", "\"" + who + "\" is not a shot.", {}, "See the shots with shot.list, or make one with shot.create.");
  const json &scene = object_at(root, "scenes")[ref.scene];
  const json &shot = object_at(scene, "shots")[ref.shot];
  const json &cast = object_at(root, "cast");

  ATM_TRY(const SequenceRef seq, sequence_of(root, params));
  const json canvas = seq.node->value("canvas", json::object());
  const int width = params.value("width", canvas.value("width", 1920)), height = params.value("height", canvas.value("height", 1080));
  if (width < 64 || height < 64 || width > 4096 || height > 4096)
    return bad_param("width", "and height must be from 64 to 4096");

  // The point of the shot drawn: its start, its end, or a point between (at: "start", "end" or 0 to 1): the camera there (Step 9) and
  // the scene's action at that point of the shot's span (Step 10).
  double at = 0.0;
  if (params.contains("at")) {
    const json &a = params["at"];
    if (a == "start")
      at = 0.0;
    else if (a == "end")
      at = 1.0;
    else if (a.is_number() && a.get<double>() >= 0.0 && a.get<double>() <= 1.0)
      at = a.get<double>();
    else
      return bad_param("at", "must be \"start\", \"end\" or a number from 0 (the start of the shot) to 1 (its end)");
  }
  const double action_t = gen::action_time(shot, at);

  // What stands in the scene: the set, then each placement; an entry with no 3D model is listed as not drawn.
  struct Item {
    std::string id, entry, name, path, kind, pose;
    bool placement = false, up_z = false;
    float top = 0.0f, bottom = 0.0f; // world heights of the drawn model
    float mid_x = 0.0f, mid_z = 0.0f, reach = 0.0f; // its footprint on the ground: the middle and the half width
    gpu::Vec3 at;
    float turn = 0.0f, scale = 1.0f;
  };
  std::vector<Item> items;
  json not_drawn = json::array();
  // A person without a model of their own is drawn by a stand-in figure in the placement's pose (stand_in.hpp).
  const auto item_of = [&](const std::string &id, const std::string &chr, bool placement, const std::string &pose) -> Result<bool> {
    const json &entry = object_at(cast, chr.c_str());
    Item it;
    if (gen::uses_stand_in(entry)) {
      std::string why;
      it.path = gen::stand_in_file(pr->dir, entry, pose, &why);
      if (it.path.empty())
        return fail(ErrorCode::IoError, "G_WORLD", why, {}, "Check that the project's folder can be written to.");
    } else {
      const std::string rel = gen::cast_model(entry);
      if (rel.empty())
        return false;
      const fs::path raw = to_path(rel);
      it.path = to_utf8(raw.is_absolute() ? raw : pr->dir / raw);
    }
    it.id = id;
    it.entry = chr;
    it.name = entry.value("name", chr);
    it.pose = pose;
    it.kind = entry.value("kind", std::string("character"));
    it.placement = placement;
    const json model = entry.value("model", json::object());
    it.up_z = model.value("up", std::string("y")) == "z";
    it.scale = model.value("scale", 1.0f);
    items.push_back(std::move(it));
    return true;
  };
  if (scene.value("set", json()).is_string())
    ATM_CHECK(item_of("set", scene["set"].get<std::string>(), false, "standing"));
  for (auto p = object_at(scene, "placements").begin(); p != object_at(scene, "placements").end(); ++p) {
    const std::string chr = p->value("entry", std::string());
    const json now = gen::where_at(scene, cast, p.key(), action_t); // where it is at this point of the action (a thing: in a hand, or put down)
    ATM_TRY(const bool drawn_here, item_of(p.key(), chr, true, now.value("pose", std::string("standing"))));
    if (!drawn_here) {
      not_drawn.push_back({{"placement", p.key()}, {"entry", chr}, {"name", object_at(cast, chr.c_str()).value("name", chr)}, {"why", "no 3D model"}});
      continue;
    }
    items.back().at = point_of(now.value("position", json()), {0.0f, 0.0f, 0.0f});
    items.back().turn = float(now.value("turn", 0.0) * 3.14159265358979 / 180.0);
  }

  const std::lock_guard<std::mutex> lock(raster_mutex);
  if (!raster && raster_error.empty()) {
    auto made = gpu::Raster::create();
    if (made)
      raster = std::move(*made);
    else
      raster_error = made.error().message;
  }
  if (!raster)
    return fail(ErrorCode::WorkerUnavailable, "G_ENGINE", "Shots are drawn on the graphics card, and none can draw here: " + raster_error, {},
                "Check the graphics driver (Vulkan); gpu.devices lists what the engine sees.");
  if (!raster->has_mesh(kGroundMesh))
    ATM_CHECK(raster->set_mesh(kGroundMesh, gpu::box_mesh({-60.0f, -0.02f, -60.0f}, {60.0f, 0.0f, 60.0f})));

  // The models, read when they are new or changed since the last call.
  std::vector<gpu::DrawItem> draw;
  gpu::DrawItem ground;
  ground.mesh = kGroundMesh;
  ground.color = kGround;
  ground.id = 0xFFFFu;
  draw.push_back(ground);
  json problems = json::array();
  std::vector<Item *> drawn; // drawn[i] has the ID i + 1
  for (Item &it : items) {
    std::error_code ec;
    const auto written = fs::last_write_time(to_path(it.path), ec);
    if (ec) {
      problems.push_back({{"entry", it.entry}, {"name", it.name}, {"why", "the model file is missing: " + it.path}});
      continue;
    }
    GuideModel &gm = guide_models[it.path];
    if (gm.key == 0 || gm.written != written || !raster->has_mesh(gm.key)) {
      auto loaded = gpu::load_gltf(it.path);
      if (!loaded) {
        problems.push_back({{"entry", it.entry}, {"name", it.name}, {"why", loaded.error().message}});
        guide_models.erase(it.path);
        continue;
      }
      gm.key = (std::hash<std::string>{}(it.path) | 0x100u);
      gm.written = written;
      gm.bounds = gpu::bounds(loaded->mesh);
      gm.parts = loaded->parts;
      for (gpu::ModelPart &part : gm.parts)
        part.color = {to_display(part.color[0]), to_display(part.color[1]), to_display(part.color[2]), 1.0f};
      ATM_CHECK(raster->set_mesh(gm.key, loaded->mesh));
    }
    gpu::DrawItem d;
    d.mesh = gm.key;
    d.model = gpu::stand(gm.bounds, it.up_z, it.at, it.turn, it.scale);
    it.top = -1e30f;
    it.bottom = 1e30f;
    float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
    for (int c = 0; c < 8; ++c) {
      const gpu::Vec3 corner = gpu::transform_point(d.model, {(c & 1) ? gm.bounds[1].x : gm.bounds[0].x, (c & 2) ? gm.bounds[1].y : gm.bounds[0].y,
                                                               (c & 4) ? gm.bounds[1].z : gm.bounds[0].z});
      it.top = std::max(it.top, corner.y);
      it.bottom = std::min(it.bottom, corner.y);
      x0 = std::min(x0, corner.x);
      x1 = std::max(x1, corner.x);
      z0 = std::min(z0, corner.z);
      z1 = std::max(z1, corner.z);
    }
    it.mid_x = (x0 + x1) * 0.5f;
    it.mid_z = (z0 + z1) * 0.5f;
    it.reach = std::max(x1 - x0, z1 - z0) * 0.5f;
    d.id = uint32_t(drawn.size() + 1);
    for (const gpu::ModelPart &part : gm.parts) { // each part in its own colour, all with the placement's ID
      d.first = part.first;
      d.count = part.count;
      d.color = part.color;
      draw.push_back(d);
    }
    drawn.push_back(&it);
  }

  const json camera = gen::camera_at(scene, shot, at); // a camera that follows someone goes with their walk (Step 12)
  const gpu::Vec3 eye = point_of(camera.value("position", json()), {0.0f, 1.6f, 6.0f});
  const gpu::Vec3 target = point_of(camera.value("target", json()), {0.0f, 1.2f, 0.0f});
  const double lens = camera.value("lens_mm", gen::kDefaultLensMm);
  const float aspect = float(width) / float(height);
  gpu::RasterView view;
  view.width = width;
  view.height = height;
  view.clear = kSky;
  float near_m = 0.0f, far_m = 0.0f;
  gpu::shot_camera(eye, target, float(gen::lens_fov_y(lens, aspect)), aspect, view.view, view.projection, &near_m, &far_m);
  gpu::RasterOut out;
  out.want_ids = true;
  out.want_depth = true;
  ATM_CHECK(raster->render(view, draw, out));
  const size_t n = size_t(width) * size_t(height);
  // A room that reaches the camera (Step 15c): when a room's stand-in stands in front of the camera and the camera is outside its floor,
  // the bare ground seen in front of the room is drawn in the room floor's colour, so its floor goes on to the bottom of the frame (in
  // FILM_LAB 67 the bare ground there became a counter and a sink). Only for rooms: a road or a field ends where it ends.
  size_t front_ground = 0, front_bare = 0, front_pixels = 0; // the bottom third of the frame: its ground pixels left bare, all of them
  bool room_reached = false;
  {
    float fx = target.x - eye.x, fy = target.y - eye.y, fz = target.z - eye.z;
    const float fl = std::max(1e-6f, std::sqrt(fx * fx + fy * fy + fz * fz));
    fx /= fl, fy /= fl, fz /= fl;
    float rx = -fz, rz = fx;
    const float rl = std::max(1e-6f, std::sqrt(rx * rx + rz * rz));
    rx /= rl, rz /= rl;
    const float ux = -rz * fy, uy = rz * fx - rx * fz, uz = rx * fy;
    const float th = std::tan(float(gen::lens_fov_y(lens, aspect)) * 0.5f), tw = th * aspect;
    const auto ground_at = [&](float px, float py, float &gx, float &gz) {
      const float sx = (2.0f * px / float(width) - 1.0f) * tw, sy = (1.0f - 2.0f * py / float(height)) * th;
      const float dx = fx + rx * sx + ux * sy, dy = fy + uy * sy, dz = fz + rz * sx + uz * sy;
      if (dy > -1e-5f)
        return false;
      const float t = -eye.y / dy;
      gx = eye.x + dx * t, gz = eye.z + dz * t;
      return true;
    };
    for (size_t k = 0; k < drawn.size(); ++k) {
      const Item *room = drawn[k];
      const json spec = room->kind == "location" ? gen::stand_in_spec(object_at(cast, room->entry.c_str())) : json();
      const json size = spec.is_object() ? spec.value("size_m", json()) : json();
      if (!spec.is_object() || spec.value("shape", std::string()) != "room" || !size.is_array() || size.size() != 3 || !size[0].is_number() || !size[2].is_number())
        continue;
      const float hw = size[0].get<float>() * 0.5f, hd = size[2].get<float>() * 0.5f, c = std::cos(room->turn), s = std::sin(room->turn);
      const auto local = [&](float x, float z, float &lx, float &lz) { // into the room's own axes
        const float ox = x - room->at.x, oz = z - room->at.z;
        lx = ox * c - oz * s, lz = ox * s + oz * c;
      };
      float ex, ez;
      local(eye.x, eye.z, ex, ez);
      if (std::abs(ex) < hw && std::abs(ez) < hd)
        continue; // the camera stands in the room
      // The colour of the room's floor as drawn (its pixels at height 0).
      double sum[3] = {0, 0, 0};
      size_t count = 0;
      for (size_t i = 0; i < n; i += 3)
        if (out.ids[i] == uint32_t(k + 1) && out.depth[i] < 1.0f) {
          float gx, gz;
          const int px = int(i % size_t(width)), py = int(i / size_t(width));
          if (!ground_at(px + 0.5f, py + 0.5f, gx, gz))
            continue;
          const float dxw = gx - eye.x, dzw = gz - eye.z, along = dxw * fx + (-eye.y) * fy + dzw * fz;
          const float d = out.depth[i], metres_here = near_m * far_m / (far_m - d * (far_m - near_m));
          if (std::abs(metres_here - along) > 0.02f * along + 0.02f)
            continue; // a wall
          for (int ch = 0; ch < 3; ++ch)
            sum[ch] += out.rgba[i * 4 + ch];
          ++count;
        }
      if (count < 20)
        continue; // its floor is not seen
      const uint8_t floor_colour[3] = {uint8_t(sum[0] / count), uint8_t(sum[1] / count), uint8_t(sum[2] / count)};
      for (int py = 0; py < height; ++py)
        for (int px = 0; px < width; ++px) {
          const size_t i = size_t(py) * size_t(width) + size_t(px);
          float gx, gz;
          if (out.ids[i] != 0xFFFFu || !ground_at(px + 0.5f, py + 0.5f, gx, gz))
            continue;
          // In front of the room: the way from the camera through this point goes on into the room's floor.
          float lx, lz;
          local(gx, gz, lx, lz);
          const float dx = lx - ex, dz = lz - ez;
          double enter = 0.0, leave = 1e30;
          bool hits = true;
          for (const auto [o, d, half] : {std::tuple{ex, dx, hw}, std::tuple{ez, dz, hd}}) {
            if (std::abs(d) < 1e-6f) {
              hits = hits && std::abs(o) < half;
              continue;
            }
            double a = (-half - o) / d, b = (half - o) / d;
            if (a > b)
              std::swap(a, b);
            enter = std::max(enter, a), leave = std::min(leave, b);
          }
          if (!hits || enter > leave || enter < 1.0) // 1: this point itself (the way is from the camera to it)
            continue;
          for (int ch = 0; ch < 3; ++ch)
            out.rgba[i * 4 + ch] = floor_colour[ch];
          out.ids[i] = uint32_t(k + 1); // the room's floor from now on (the lines, the areas)
          room_reached = true;
        }
    }
    bool place_drawn = false;
    for (const Item *it : drawn)
      place_drawn = place_drawn || it->kind == "location";
    for (int py = height * 2 / 3; py < height && place_drawn; ++py)
      for (int px = 0; px < width; ++px) {
        const uint32_t id = out.ids[size_t(py) * size_t(width) + size_t(px)];
        ++front_pixels;
        front_ground += id == 0xFFFFu ? 1 : 0;
      }
    front_bare = front_ground;
  }
  // The room in the guide (Step 14b): on the floor (the bare ground and a place's floor: whatever is drawn at height 0), lines a metre
  // apart that fade with distance, and a soft shadow under each person and thing, so the picture model sees how far the floor goes.
  const bool floor_lines = params.value("floor_lines", true), shadows = params.value("shadows", true);
  if (floor_lines || shadows) {
    float fx = target.x - eye.x, fy = target.y - eye.y, fz = target.z - eye.z;
    const float fl = std::max(1e-6f, std::sqrt(fx * fx + fy * fy + fz * fz));
    fx /= fl, fy /= fl, fz /= fl;
    float rx = -fz, rz = fx; // forward x up (0,1,0)
    const float rl = std::max(1e-6f, std::sqrt(rx * rx + rz * rz));
    rx /= rl, rz /= rl;
    const float ux = -rz * fy, uy = rz * fx - rx * fz, uz = rx * fy; // the camera's up: right x forward
    const float th = std::tan(float(gen::lens_fov_y(lens, aspect)) * 0.5f), tw = th * aspect;
    // Where a pixel's ray meets the floor; t is the distance along the view (as the depth buffer gives it).
    const auto floor_at = [&](float px, float py, float &gx, float &gz, float &t) {
      const float sx = (2.0f * px / float(width) - 1.0f) * tw, sy = (1.0f - 2.0f * py / float(height)) * th;
      const float dx = fx + rx * sx + ux * sy, dy = fy + uy * sy, dz = fz + rz * sx + uz * sy;
      if (dy > -1e-5f)
        return false;
      t = -eye.y / dy;
      gx = eye.x + dx * t;
      gz = eye.z + dz * t;
      return true;
    };
    std::vector<const Item *> casting;
    for (const Item *it : drawn)
      if (it->placement && it->kind != "location" && it->reach > 0.02f)
        casting.push_back(it);
    for (int py = 0; py < height; ++py)
      for (int px = 0; px < width; ++px) {
        const size_t i = size_t(py) * size_t(width) + size_t(px);
        const uint32_t id = out.ids[i];
        const bool place = id == 0xFFFFu || (id > 0 && id <= drawn.size() && drawn[id - 1]->kind == "location");
        float gx, gz, t;
        if (!place || out.depth[i] >= 1.0f || !floor_at(px + 0.5f, py + 0.5f, gx, gz, t))
          continue;
        const float d = out.depth[i], metres_here = near_m * far_m / (far_m - d * (far_m - near_m));
        if (std::abs(metres_here - t) > 0.02f * t + 0.02f)
          continue; // a wall, not the floor
        float dark = 0.0f;
        if (floor_lines) {
          float gx1, gz1, t1, gx2, gz2, t2;
          if (floor_at(px + 1.5f, py + 0.5f, gx1, gz1, t1) && floor_at(px + 0.5f, py + 1.5f, gx2, gz2, t2)) {
            const float wx = std::abs(gx1 - gx) + std::abs(gx2 - gx), wz = std::abs(gz1 - gz) + std::abs(gz2 - gz); // metres a pixel
            float line = 0.0f;
            for (const auto [v, w] : {std::pair{gx, wx}, std::pair{gz, wz}}) {
              if (w <= 0.0f || w > 1.0f / 8.0f) // lines closer than 8 pixels: left out, not a moire
                continue;
              const float off = std::abs(v - std::round(v)) / w; // pixels to the nearest line
              const float cover = std::clamp(1.0f - (off - std::max(0.5f, 0.015f / w)), 0.0f, 1.0f);
              line = std::max(line, cover * std::clamp((1.0f / 8.0f - w) / (1.0f / 16.0f), 0.0f, 1.0f));
            }
            dark = line * 0.16f * std::clamp(1.0f - (t - 6.0f) / 30.0f, 0.0f, 1.0f);
          }
        }
        if (shadows)
          for (const Item *it : casting) {
            const float ddx = gx - it->mid_x, ddz = gz - it->mid_z, r = std::max(0.15f, it->reach) * 1.15f;
            const float q = (ddx * ddx + ddz * ddz) / (r * r);
            if (q < 4.0f)
              dark = std::max(dark, 0.45f * std::exp(-q * 1.6f));
          }
        for (int c = 0; c < 3; ++c)
          out.rgba[i * 4 + c] = uint8_t(std::lround(out.rgba[i * 4 + c] * (1.0f - dark)));
      }
  }

  fs::path dir = pr->dir / ".attome" / "guides" / fs::path(std::u8string(ref.shot.begin(), ref.shot.end()));
  if (at > 0.0) // a point of the move: its own pictures, so the start's stay
    dir /= at >= 1.0 ? std::string("end") : "at_" + std::to_string(int(std::lround(at * 1000.0)));
  ATM_CHECK(storage::make_dirs(dir));
  // Colour: as drawn (RGBA, top row first) to BGRX.
  {
    std::vector<uint8_t> bgrx(n * 4);
    for (size_t i = 0; i < n; ++i) {
      bgrx[i * 4 + 0] = out.rgba[i * 4 + 2];
      bgrx[i * 4 + 1] = out.rgba[i * 4 + 1];
      bgrx[i * 4 + 2] = out.rgba[i * 4 + 0];
      bgrx[i * 4 + 3] = 255;
    }
    ATM_CHECK(media::write_png(to_utf8(dir / "colour.png"), bgrx.data(), width, height));
  }
  // Depth: the distance along the view, as inverse depth from the nearest to the farthest thing drawn (as depth estimators
  // give it: near is light, far is dark, the sky black).
  std::vector<float> metres(n, 0.0f);
  float nearest = 1e30f, farthest = 0.0f;
  for (size_t i = 0; i < n; ++i) {
    const float d = out.depth[i];
    if (d >= 1.0f)
      continue;
    metres[i] = near_m * far_m / (far_m - d * (far_m - near_m));
    nearest = std::min(nearest, metres[i]);
    farthest = std::max(farthest, metres[i]);
  }
  {
    std::vector<uint8_t> grey(n, 0);
    if (farthest > 0.0f) {
      const float a = 1.0f / nearest, b = 1.0f / std::max(farthest, nearest * 1.001f);
      for (size_t i = 0; i < n; ++i)
        if (metres[i] > 0.0f)
          grey[i] = uint8_t(std::clamp((1.0f / metres[i] - b) / (a - b), 0.0f, 1.0f) * 254.0f + 1.0f);
    }
    ATM_CHECK(write_grey(to_utf8(dir / "depth.png"), grey, width, height));
  }
  // The areas (Step 14a): what may change how much in the first frame. Black: a person or thing placed (keep where it is); grey: the
  // floor and a place's walls (keep the shape, paint the surface); white: the sky (paint freely). The keep areas grown and the edges
  // softened by a few pixels, so the people's outlines stay and there is no seam.
  size_t bare = 0;
  bool place_seen = false;
  {
    std::vector<float> area(n);
    for (size_t i = 0; i < n; ++i) {
      const uint32_t id = out.ids[i];
      const Item *it = id > 0 && id <= drawn.size() ? drawn[id - 1] : nullptr;
      if (id == 0)
        area[i] = 1.0f, ++bare;
      else if (id == 0xFFFFu)
        area[i] = 0.5f, ++bare;
      else if (it && (it->kind == "location" || !it->placement))
        area[i] = 0.5f, place_seen = true;
      else
        area[i] = 0.0f;
    }
    const int r = std::max(2, width / 200);
    std::vector<float> tmp(n);
    const auto pass = [&](bool horizontal, bool smallest) { // a min filter or a box blur, one way
      const int len = horizontal ? width : height, lines = horizontal ? height : width;
      for (int l = 0; l < lines; ++l)
        for (int k = 0; k < len; ++k) {
          float v = smallest ? 1.0f : 0.0f;
          int count = 0;
          for (int o = std::max(0, k - r); o <= std::min(len - 1, k + r); ++o) {
            const float a = area[horizontal ? size_t(l) * size_t(width) + size_t(o) : size_t(o) * size_t(width) + size_t(l)];
            v = smallest ? std::min(v, a) : v + a;
            ++count;
          }
          tmp[horizontal ? size_t(l) * size_t(width) + size_t(k) : size_t(k) * size_t(width) + size_t(l)] = smallest ? v : v / float(count);
        }
      area.swap(tmp);
    };
    pass(true, true), pass(false, true), pass(true, false), pass(false, false);
    std::vector<uint8_t> grey(n);
    for (size_t i = 0; i < n; ++i)
      grey[i] = uint8_t(std::lround(std::clamp(area[i], 0.0f, 1.0f) * 255.0f));
    ATM_CHECK(write_grey(to_utf8(dir / "areas.png"), grey, width, height));
  }
  // A mask per placement, where it is in the frame, and that in words for the prompt.
  const gpu::Mat4 view_projection = view.projection * view.view;
  const auto screen_y = [&](gpu::Vec3 p) { return (gpu::transform_point(view_projection, p).y + 1.0f) * 0.5f; };
  json placements = json::array();
  std::string framing, poses;
  for (size_t k = 0; k < drawn.size(); ++k) {
    const Item &it = *drawn[k];
    if (!it.placement)
      continue;
    std::vector<uint8_t> grey(n, 0);
    size_t count = 0;
    int left = width, top = height, right = -1, bottom = -1;
    float closest = 1e30f;
    for (size_t i = 0; i < n; ++i)
      if (out.ids[i] == uint32_t(k + 1)) {
        grey[i] = 255;
        ++count;
        const int x = int(i % size_t(width)), y = int(i / size_t(width));
        left = std::min(left, x);
        right = std::max(right, x);
        top = std::min(top, y);
        bottom = std::max(bottom, y);
        closest = std::min(closest, metres[i]);
      }
    const std::string file = "mask_" + it.id + ".png";
    ATM_CHECK(write_grey(to_utf8(dir / file), grey, width, height));
    json one = {{"placement", it.id}, {"entry", it.entry}, {"name", it.name}, {"mask", to_utf8(dir / file)},
                {"in_frame", count > 0}, {"covers", r3(double(count) / double(n))}};
    if (count > 0) {
      one["box"] = {r3(double(left) / width), r3(double(top) / height), r3(double(right + 1) / width), r3(double(bottom + 1) / height)};
      one["distance_m"] = std::round(closest * 100.0) / 100.0;
      // Cut by the frame's edge: seen to the border on some side.
      one["cut_by_edge"] = left == 0 || top == 0 || right == width - 1 || bottom == height - 1;
      std::string words = it.name + " is " + third_words((double(left) + double(right + 1)) * 0.5 / width);
      if (it.kind == "character") {
        if (const std::string pose = gen::pose_words(it.pose); !pose.empty())
          words += ", " + pose;
        words += ", " + figure_words(screen_y({it.at.x, it.top, it.at.z}), screen_y({it.at.x, it.bottom, it.at.z}));
        if (const std::string f = facing_words(eye, it.at, it.turn); !f.empty())
          words += ", " + f;
      }
      words += ".";
      one["framing"] = words;
      framing += (framing.empty() ? "" : " ") + words;
      // The pose as a sentence for the start of the prompt; one sitting sits on the nearest thing placed within a metre.
      if (it.kind == "character" && !gen::pose_words(it.pose).empty()) {
        std::string seat;
        float best = 1.0f;
        for (const Item *other : drawn)
          if (other != &it && other->placement && other->kind == "prop") {
            const float d = std::hypot(other->at.x - it.at.x, other->at.z - it.at.z);
            if (d < best) {
              best = d;
              seat = other->name;
            }
          }
        const std::string sentence = gen::pose_sentence(it.name, it.pose, it.pose == "sitting" ? seat : std::string());
        one["pose"] = it.pose;
        one["pose_words"] = sentence;
        poses += (poses.empty() ? "" : " ") + sentence;
      }
      // Things in the hand and things put down (Step 13), said first like a pose, so the first frame has them where they are.
      if (it.kind == "character") {
        if (const std::string thing = gen::held_by(scene, cast, it.id, action_t); !thing.empty()) {
          const std::string sentence = it.name + " holds " + the_thing(scene, cast, thing) + " in the right hand.";
          one["holds"] = thing;
          poses += (poses.empty() ? "" : " ") + sentence;
        }
      } else if (const json where = gen::thing_at(scene, cast, it.id, action_t); where.contains("put_on")) {
        const std::string sentence = capitalised(the_thing(scene, cast, it.id)) + " is " +
                                     (where["put_on"].is_string() ? "on " + the_thing(scene, cast, where["put_on"].get<std::string>()) : std::string("on the ground")) + ".";
        poses += (poses.empty() ? "" : " ") + sentence;
      }
    }
    placements.push_back(std::move(one));
  }
  for (const json &p : not_drawn)
    placements.push_back(json{{"placement", p["placement"]}, {"entry", p["entry"]}, {"name", p["name"]}, {"in_frame", false}, {"not_drawn", p["why"]}});
  json result = {{"shot", ref.shot}, {"scene", ref.scene}, {"name", shot.value("name", std::string())}, {"width", width}, {"height", height},
                 {"framing", framing}, {"poses", poses}, {"at", at}, {"action_at", action_t},
                 {"lens_mm", lens}, {"colour", to_utf8(dir / "colour.png")}, {"depth", to_utf8(dir / "depth.png")}, {"placements", std::move(placements)}};
  if (!problems.empty())
    result["problems"] = std::move(problems);
  result["areas"] = to_utf8(dir / "areas.png");
  result["bare"] = r3(double(bare) / double(n));
  // Nothing behind them (Step 14b): most of the frame bare ground and sky, and no place drawn: the picture model decides the room.
  if (!place_seen && double(bare) / double(n) > 0.5) {
    std::vector<std::string> people;
    for (const Item *it : drawn)
      if (it->placement && it->kind == "character")
        people.push_back(it->name);
    std::string whom = people.empty() ? "anyone" : people.back();
    for (size_t k = people.size() >= 2 ? people.size() - 1 : 0; k-- > 0;)
      whom = people[k] + (k + 2 == people.size() ? " and " : ", ") + whom;
    result["warnings"] = json::array({"Nothing is behind " + whom + " in this shot (" + std::to_string(int(std::lround(100.0 * double(bare) / double(n)))) +
                                      " % of the frame is bare ground and sky): the first frame will invent the room and how far away its walls are. "
                                      "Give the scene a place (a room's or a street's stand-in) to hold it."});
  }
  if (room_reached)
    result["room_reaches_camera"] = true;
  // Bare ground in front of a place that does not reach the camera (Step 15c): the first frame puts something there.
  if (front_pixels > 0 && double(front_bare) / double(front_pixels) > 0.1) {
    std::string place;
    for (const Item *it : drawn)
      if (it->kind == "location" && place.empty())
        place = it->name;
    if (!result.contains("warnings"))
      result["warnings"] = json::array();
    result["warnings"].push_back("The bottom of this shot (" + std::to_string(int(std::lround(100.0 * double(front_bare) / double(front_pixels)))) +
                                 " % of its lowest third) is bare ground in front of " + place +
                                 ": the first frame will put something there. Stand the camera in the place, or give it a floor that reaches the camera.");
  }
  (void)front_ground;
  return result;
}

// The video model a shot is made with when none is named: one that is ready here and starts from a picture, the ones
// that also take the cast's pictures (references) first.
std::string Engine::Impl::shot_video_model() const {
  std::string fallback;
  for (const char *id : {"minimax-h3.singularity-ref2va.int8", "minimax-h3.fl2va.turbo8-int8", "fasth3.8step-v2.int8"})
    if (const gen::ModelDecl *d = gen::find_model(id); d && model_installed(id) && provider_for(providers, id, "generate_video"))
      return id;
  for (const std::string &id : gen::model_ids()) {
    const gen::ModelDecl *d = gen::find_model(id);
    if (!d || !d->does("generate_video") || !d->takes("start_image") || !provider_for(providers, id, "generate_video") ||
        (d->needs_files && !model_installed(id)))
      continue;
    if (d->takes("references"))
      return id;
    if (fallback.empty())
      fallback = id;
  }
  return fallback;
}

// The op that sets a clip's own sound level.
json clip_gain_op(const std::string &clip, const json &node, double gain_db) {
  const json audio = node.value("audio", json());
  if (audio.is_object())
    return {{"op", audio.contains("gain_db") ? "replace" : "add"}, {"path", clip + "/audio/gain_db"}, {"value", gain_db}};
  return {{"op", node.contains("audio") ? "replace" : "add"}, {"path", clip + "/audio"}, {"value", {{"gain_db", gain_db}}}};
}

namespace {

// Where each one in the frame is, in words: plain (each name with its description, for a still model) and with {Name}
// (which a clip expands from the cast, and follows its changes); the placed cast in the frame that has pictures.
struct ShotWords {
  std::string plain, cast, poses; // poses: said first in a prompt (pose_sentence)
  std::vector<std::string> characters;
};

ShotWords shot_words(const json &guides, const json &cast) {
  ShotWords w;
  w.poses = guides.value("poses", std::string());
  for (const json &p : guides.value("placements", json::array())) {
    if (!p.value("in_frame", false) || !p.contains("framing"))
      continue;
    const std::string name = p.value("name", std::string()), words = p.value("framing", std::string());
    std::string described = name;
    gen::cast_text(cast, name, described);
    const std::string rest = words.substr(std::min(words.size(), name.size()));
    w.plain += std::string(w.plain.empty() ? "" : " ") + described + rest;
    w.cast += std::string(w.cast.empty() ? "" : " ") + "{" + name + "}" + rest;
    const std::string id = p.value("entry", std::string());
    if (cast.contains(id) && !gen::cast_references(cast[id]).empty() && std::find(w.characters.begin(), w.characters.end(), id) == w.characters.end())
      w.characters.push_back(id);
  }
  return w;
}

json set_op(const std::string &owner_path, const json &owner, const char *key, json value) {
  return {{"op", owner.contains(key) ? "replace" : "add"}, {"path", owner_path + "/" + key}, {"value", std::move(value)}};
}

} // namespace

// The shot a call names, with copies of what the calls read (the project changes under them).
Result<ShotWork> Engine::Impl::shot_work(const json &params, bool need_prompt) {
  ShotWork w;
  ATM_TRY(Project *pr, project(params));
  w.pr = pr;
  w.project_ref = to_utf8(pr->dir);
  const std::string who = params.value("shot", std::string());
  bool ambiguous = false;
  w.ref = gen::find_shot(object_at(pr->doc.root(), "scenes"), who, params.value("scene", std::string()), &ambiguous);
  if (ambiguous)
    return fail(ErrorCode::InvalidArgument, "G_WORLD", "Several shots are named \"" + who + "\".", {}, "Give the shot's sht_ ID, or the scene it is in.");
  if (w.ref.shot.empty())
    return fail(ErrorCode::UnknownId, "G_WORLD", "\"" + who + "\" is not a shot.", {}, "See the shots with shot.list, or make one with shot.create.");
  w.scene = object_at(pr->doc.root(), "scenes")[w.ref.scene];
  w.shot = object_at(w.scene, "shots")[w.ref.shot];
  w.cast = object_at(pr->doc.root(), "cast");
  w.prompt = w.shot.value("prompt", std::string());
  if (params.contains("prompt")) {
    if (!params["prompt"].is_string())
      return bad_param("prompt", "must be a text: what happens in the shot");
    w.prompt = params["prompt"].get<std::string>();
  }
  if (need_prompt && w.prompt.empty())
    return bad_param("prompt", "is needed: what happens in the shot (give it here, or keep it on the shot with shot.update)");
  return w;
}

namespace {

// The layout a shot is made from, with the prompt it is made with (the hash a frame and a clip keep, to tell "changed since").
std::string layout_hash(const ShotWork &w) {
  json shot = w.shot;
  shot["prompt"] = w.prompt;
  return blake3_hex(gen::shot_layout(w.scene, shot, w.cast));
}

json prompt_ops(const ShotWork &w) {
  if (w.prompt == w.shot.value("prompt", std::string()))
    return json::array();
  return json::array({set_op(w.ref.shot, w.shot, "prompt", w.prompt)});
}

} // namespace

Result<json> Engine::Impl::frame_image(const json &guides, const std::string &prompt, const json &params, const std::string &path) {
  json image = {{"prompt", prompt}, {"start_image", guides.value("colour", std::string())}, {"output", path}};
  if (params.contains("seed"))
    image["seed"] = params["seed"];
  if (params.contains("image_model"))
    image["model"] = params["image_model"];
  const std::string areas = guides.value("areas", std::string());
  // Off unless asked: in FILM_LAB 67 any spread between the areas let the picture model invent (a third person, a closer framing);
  // the floor lines and shadows in the guide (14b) did what the map was for.
  if (!params.value("strength_map", false) || areas.empty()) {
    if (params.contains("strength"))
      image["strength"] = params["strength"];
    return image;
  }
  // The strengths per area: the things as FILM_LAB 56; the floor and the sky a little more (FILM_LAB 67's mildest, which still invents).
  const bool krea = image_model_of(image) == "krea2.turbo-int8";
  double things = params.value("strength", krea ? 0.65 : 0.8), floor = things + 0.05, sky = std::min(1.0, things + 0.1);
  if (const json given = params.value("strengths", json::object()); given.is_object()) {
    things = given.value("things", things);
    floor = given.value("floor", floor);
    sky = given.value("sky", sky);
  }
  for (const double v : {things, floor, sky})
    if (v < 0.05 || v > 1.0)
      return bad_param("strengths", "must each be between 0.05 (keep) and 1 (draw anew)");
  ATM_TRY(media::Still a, media::read_still(areas, 0, 0));
  std::vector<uint8_t> grey(size_t(a.width) * size_t(a.height));
  for (size_t i = 0; i < grey.size(); ++i) { // 0 things, 0.5 floor, 1 sky (the luma in NV12's limited range), between: blended
    const double v = std::clamp((int(a.nv12[i]) - 16) / 219.0, 0.0, 1.0);
    const double s = v < 0.5 ? things + (floor - things) * v * 2.0 : floor + (sky - floor) * (v - 0.5) * 2.0;
    grey[i] = uint8_t(std::lround(s * 255.0));
  }
  const std::string map = to_utf8(to_path(areas).parent_path() / (std::string("strength_") + (krea ? "krea2" : "zimage") + ".png"));
  ATM_CHECK(write_grey(map, grey, a.width, a.height));
  image["strength_map"] = map;
  return image;
}

namespace {

// The checks of a first frame against its guides (Step 14c), on small copies (about 384 wide), with no model:
// unpainted: the share of the frame where the guide's bare floor or sky is still there as drawn (the same colours, no detail);
// layout: how much the frame's light and dark still follow the guide's (a correlation of 48 x 27 means; 1 = the same layout);
// per placement in the frame and over 0.5 % of it, the same inside its box (given, not a problem).
json frame_checks(const json &guides, const std::string &frame) {
  json out = json::object();
  auto g = media::read_still(guides.value("colour", std::string()), 384, 384);
  auto f = media::read_still(frame, 384, 384);
  auto a = media::read_still(guides.value("areas", std::string()), 384, 384);
  if (!g || !f || !a || g->width != f->width || g->height != f->height || a->width != g->width || a->height != g->height)
    return out; // pictures of other shapes: nothing to say
  const int w = g->width, h = g->height;
  const uint8_t *gy = g->nv12.data(), *fy = f->nv12.data(), *ay = a->nv12.data();
  const uint8_t *guv = gy + size_t(w) * size_t(h), *fuv = fy + size_t(w) * size_t(h);
  // Unpainted: 8 x 8 blocks of the bare areas still flat (the middle half of their light within 1.5), as light as the guide there
  // (within 13 of NV12's 219 steps) and of its colour. Measured on FILM_LAB 67's 48 frames: a painted wall, however smooth, has
  // more grain than that; the grey the picture model leaves keeps the guide's light give or take a tint.
  size_t left = 0;
  std::array<int, 64> lum{};
  for (int by = 0; by + 8 <= h; by += 8)
    for (int bx = 0; bx + 8 <= w; bx += 8) {
      double area = 0.0, fm = 0.0, gm = 0.0, uv = 0.0;
      int k = 0;
      for (int y = by; y < by + 8; ++y)
        for (int x = bx; x < bx + 8; ++x) {
          const size_t i = size_t(y) * size_t(w) + size_t(x);
          area += ay[i];
          fm += fy[i];
          gm += gy[i];
          lum[size_t(k++)] = fy[i];
        }
      for (int y = by / 2; y < by / 2 + 4; ++y)
        for (int x = bx / 2; x < bx / 2 + 4; ++x) {
          const size_t i = size_t(y) * size_t(w) + size_t(x) * 2;
          uv += std::abs(int(fuv[i]) - int(guv[i])) + std::abs(int(fuv[i + 1]) - int(guv[i + 1]));
        }
      if (area / 64.0 < 16 + 219 * 0.35)
        continue; // a person or a thing: not bare
      std::sort(lum.begin(), lum.end());
      const int middle_half = lum[47] - lum[16];
      if (middle_half <= 1 && std::abs(fm - gm) / 64.0 < 13.0 && uv / 16.0 < 8.0)
        left += 64;
    }
  const double unpainted = double(left) / double(size_t(w) * size_t(h));
  // The layout: the frame's and the guide's light in cells, correlated (over the whole frame, and inside each placement's box).
  constexpr int kCols = 48, kRows = 27;
  std::vector<double> gc(kCols * kRows, 0.0), fc(kCols * kRows, 0.0), nc(kCols * kRows, 0.0);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const int c = std::min(kRows - 1, y * kRows / h) * kCols + std::min(kCols - 1, x * kCols / w);
      const size_t i = size_t(y) * size_t(w) + size_t(x);
      gc[c] += gy[i];
      fc[c] += fy[i];
      nc[c] += 1.0;
    }
  const auto correlation = [&](double x0, double y0, double x1, double y1) {
    double n = 0, sg = 0, sf = 0, sgg = 0, sff = 0, sgf = 0;
    for (int r = 0; r < kRows; ++r)
      for (int c = 0; c < kCols; ++c) {
        const double cx = (c + 0.5) / kCols, cy = (r + 0.5) / kRows;
        if (cx < x0 || cx > x1 || cy < y0 || cy > y1 || nc[r * kCols + c] == 0.0)
          continue;
        const double vg = gc[r * kCols + c] / nc[r * kCols + c], vf = fc[r * kCols + c] / nc[r * kCols + c];
        n += 1, sg += vg, sf += vf, sgg += vg * vg, sff += vf * vf, sgf += vg * vf;
      }
    if (n < 6)
      return std::numeric_limits<double>::quiet_NaN();
    const double cov = sgf / n - sg / n * sf / n, vg = sgg / n - sg / n * sg / n, vf = sff / n - sf / n * sf / n;
    return vg < 1.0 || vf < 1.0 ? std::numeric_limits<double>::quiet_NaN() : cov / std::sqrt(vg * vf);
  };
  const double layout = correlation(0, 0, 1, 1);
  json problems = json::array(), each = json::array();
  if (unpainted > 0.03)
    problems.push_back("Part of the first frame (" + std::to_string(int(std::lround(unpainted * 100.0))) + " %) is still the guide's grey.");
  if (!std::isnan(layout) && layout < 0.35)
    problems.push_back("The first frame's layout is far from the guide's: it may be framed closer or wider, or the room changed.");
  for (const json &p : guides.value("placements", json::array())) {
    const json box = p.value("box", json());
    if (!p.value("in_frame", false) || p.value("covers", 0.0) < 0.005 || !box.is_array() || box.size() != 4)
      continue;
    const double r = correlation(box[0].get<double>(), box[1].get<double>(), box[2].get<double>(), box[3].get<double>());
    if (std::isnan(r))
      continue;
    // Said, not judged: in FILM_LAB 67 a low value was as often a thing in its place (a real table against a flat stand-in) as one gone.
    each.push_back({{"placement", p.value("placement", std::string())}, {"name", p.value("name", std::string())}, {"layout", r3(r)}});
  }
  out = {{"unpainted", r3(unpainted)}, {"layout", std::isnan(layout) ? json() : json(r3(layout))}, {"placements", each}, {"problems", problems}};
  return out;
}

} // namespace

Result<json> Engine::Impl::checked_frame(json image, const json &guides, int retries) {
  json best, tried = json::array();
  size_t best_problems = 0;
  const std::string first_path = image.value("output", std::string());
  for (int attempt = 0;; ++attempt) {
    ATM_TRY(json made, gen_image(image));
    const std::string path = image.value("output", std::string());
    json frame = {{"path", path}, {"seed", made.value("seed", json())}, {"image_model", made.value("model", std::string())}};
    if (made.contains("strength_map"))
      frame["strength_map"] = made["strength_map"];
    const json checks = frame_checks(guides, path);
    if (!checks.empty())
      frame["checks"] = checks;
    const size_t problems = checks.value("problems", json::array()).size();
    tried.push_back({{"path", path}, {"seed", frame["seed"]}, {"problems", checks.value("problems", json::array())}});
    if (best.is_null() || problems < best_problems) {
      best = frame;
      best_problems = problems;
    }
    if (best_problems == 0 || attempt >= retries || !made.value("seed", json()).is_number_integer())
      break;
    image["seed"] = made["seed"].get<int64_t>() + 1; // the next seed, a file of its own (both kept)
    const fs::path p = to_path(first_path);
    image["output"] = to_utf8(p.parent_path() / (p.stem().u8string() + u8"_" + std::u8string(1, char8_t('b' + attempt)) + p.extension().u8string()));
  }
  if (tried.size() > 1)
    best["tried"] = std::move(tried);
  return best;
}

Result<json> Engine::Impl::make_shot_frame(const ShotWork &w, const json &params, json &guides, json &ops) {
  json render_params = {{"project", w.project_ref}, {"shot", w.ref.shot}, {"scene", w.ref.scene}};
  for (const char *key : {"sequence", "floor_lines", "shadows"})
    if (params.contains(key))
      render_params[key] = params[key];
  ATM_TRY(json drawn, shot_render(render_params));
  guides = std::move(drawn);
  const ShotWords words = shot_words(guides, w.cast);
  const std::string path = to_utf8(w.pr->dir / ".attome" / "frames" /
                                   fs::path(std::u8string(w.ref.shot.begin(), w.ref.shot.end())).concat("_" + new_id("f").substr(2, 10) + ".png"));
  ATM_TRY(json image_params, frame_image(guides, (words.poses.empty() ? "" : words.poses + " ") + w.prompt + (words.plain.empty() ? "" : "\n\n" + words.plain), params, path));
  ATM_TRY(json frame, checked_frame(image_params, guides, params.value("retries", 1)));
  frame["layout"] = layout_hash(w);
  ops.push_back(set_op(w.ref.shot, w.shot, "frame", frame));
  return frame;
}

namespace {

// A job that ends with an edit: the work on its own thread, then `edit` on the engine's thread (the document has one writer);
// the job is done when the edit is in the project.
void finish_job(const std::shared_ptr<Job> &job, const Error *error, json result = json()) {
  std::lock_guard lock(job->mutex);
  job->seconds = std::chrono::duration<double>(Clock::now() - job->started).count();
  if (error) {
    job->error = *error;
    job->state.store(Job::failed);
    return;
  }
  job->result = std::move(result);
  job->units_done.store(job->units_total.load());
  job->state.store(Job::done);
}

} // namespace

  // shot.frame {project, shot, scene?, prompt?, seed?, strength?, image_model?}: the guides (at once) and one first frame (a job: a new
  // file each time), kept on the shot with the prompt given, in one edit when the picture is made.
Result<json> Engine::Impl::shot_frame(const json &params) {
  ATM_PROFILE_SCOPE("api.shot_frame");
  ATM_TRY(ShotWork w, shot_work(params, true));
  json render_params = {{"project", w.project_ref}, {"shot", w.ref.shot}, {"scene", w.ref.scene}};
  for (const char *key : {"sequence", "floor_lines", "shadows"})
    if (params.contains(key))
      render_params[key] = params[key];
  ATM_TRY(json guides, shot_render(render_params));
  const ShotWords words = shot_words(guides, w.cast);
  const std::string path = to_utf8(w.pr->dir / ".attome" / "frames" /
                                   fs::path(std::u8string(w.ref.shot.begin(), w.ref.shot.end())).concat("_" + new_id("f").substr(2, 10) + ".png"));
  ATM_TRY(json image_params, frame_image(guides, (words.poses.empty() ? "" : words.poses + " ") + w.prompt + (words.plain.empty() ? "" : "\n\n" + words.plain), params, path));
  auto job = std::make_shared<Job>();
  job->id = new_id("job");
  job->kind = "shot.frame";
  job->output = path;
  job->units_total.store(1);
  job->detail = "Making the first frame of " + w.shot.value("name", w.ref.shot);
  jobs[job->id] = job;
  const std::string layout = layout_hash(w), project_ref = w.project_ref, shot_id = w.ref.shot, name = w.shot.value("name", w.ref.shot);
  const std::string new_prompt = w.prompt != w.shot.value("prompt", std::string()) ? w.prompt : std::string();
  const int retries = params.value("retries", 1);
  job->thread = std::thread([this, job, image_params, guides, retries, layout, project_ref, shot_id, name, new_prompt, queue = finished] {
    prof::set_thread_name("atm-shot-frame");
    auto made = checked_frame(image_params, guides, retries);
    if (!made)
      return finish_job(job, &made.error());
    json frame = std::move(*made);
    frame["layout"] = layout;
    Finished f;
    f.project = project_ref;
    f.apply = [this, job, frame, project_ref, shot_id, name, new_prompt] {
      const auto pr = project({{"project", project_ref}});
      const doc::NodeRef *s = pr ? (*pr)->doc.find(shot_id) : nullptr;
      if (!s || !s->node) {
        const Error gone = Error{ErrorCode::NotFound, "G_WORLD", "The shot was taken away while its first frame was made.", {}, {}};
        return finish_job(job, &gone);
      }
      json ops = json::array({set_op(shot_id, *s->node, "frame", frame)});
      if (!new_prompt.empty())
        ops.push_back(set_op(shot_id, *s->node, "prompt", new_prompt));
      const auto applied = project_patch({{"project", project_ref}, {"patch", {{"ops", std::move(ops)}, {"label", "Make the first frame of " + name}}}});
      if (!applied)
        return finish_job(job, &applied.error());
      finish_job(job, nullptr, {{"shot", shot_id}, {"frame", frame}});
    };
    std::lock_guard lock(queue->mutex);
    queue->items.push_back(std::move(f));
  });
  return json{{"job_id", job->id}, {"shot", w.ref.shot}, {"path", path}, {"framing", guides.value("framing", std::string())}, {"guides", guides}};
}

namespace {

// ---- keyframes (Step 15a) ------------------------------------------------------------------------------------------------------------

std::string one_decimal(double v) {
  char text[32];
  std::snprintf(text, sizeof text, "%.1f", v);
  return text;
}

struct Picture {
  int w = 0, h = 0;
  std::vector<uint8_t> bgrx;
  const uint8_t *at(double x, double y) const { // a point given as 0..1 across and down: the nearest pixel
    const int px = std::clamp(int(x * w), 0, w - 1), py = std::clamp(int(y * h), 0, h - 1);
    return bgrx.data() + (size_t(py) * size_t(w) + size_t(px)) * 4;
  }
};
Result<Picture> read_picture(const std::string &path, int box_w = 0, int box_h = 0) {
  ATM_TRY(media::Still s, media::read_still(path, box_w, box_h));
  Picture p{s.width, s.height, std::vector<uint8_t>(size_t(s.width) * size_t(s.height) * 4)};
  media::nv12_to_bgrx(s.nv12.data(), s.width, s.height, p.bgrx.data());
  return p;
}
// A mask picture as on (1) and off (0), at its own size.
struct Mask {
  int w = 0, h = 0;
  std::vector<uint8_t> on;
  bool at(double x, double y) const {
    if (x < 0.0 || y < 0.0 || x >= 1.0 || y >= 1.0)
      return false;
    return on[size_t(std::min(h - 1, int(y * h))) * size_t(w) + size_t(std::min(w - 1, int(x * w)))] != 0;
  }
  std::array<double, 4> box() const { // x0, y0, x1, y1 as 0..1; all 0 when empty
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        if (on[size_t(y) * size_t(w) + size_t(x)])
          x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
    if (x1 < 0)
      return {0, 0, 0, 0};
    return {double(x0) / w, double(y0) / h, double(x1 + 1) / w, double(y1 + 1) / h};
  }
};
Result<Mask> read_mask(const std::string &path, int box_w = 0, int box_h = 0) {
  ATM_TRY(media::Still s, media::read_still(path, box_w, box_h));
  Mask m{s.width, s.height, std::vector<uint8_t>(size_t(s.width) * size_t(s.height))};
  for (size_t i = 0; i < m.on.size(); ++i)
    m.on[i] = s.nv12[i] > 125 ? 1 : 0;
  return m;
}

// A small copy's light (luma, 0..255), or how strongly it changes at each pixel (its edges), softened by `soften` passes of a
// five-point average.
std::vector<float> light_of(const media::Still &s) {
  std::vector<float> v(size_t(s.width) * size_t(s.height));
  for (size_t i = 0; i < v.size(); ++i)
    v[i] = float(s.nv12[i]);
  return v;
}
std::vector<float> edges_of(const media::Still &s, int soften) {
  const int w = s.width, h = s.height;
  std::vector<float> e(size_t(w) * size_t(h), 0.0f), t(e.size());
  const uint8_t *y = s.nv12.data();
  for (int r = 1; r + 1 < h; ++r)
    for (int c = 1; c + 1 < w; ++c) {
      const float gx = float(y[size_t(r) * w + c + 1]) - float(y[size_t(r) * w + c - 1]);
      const float gy = float(y[size_t(r + 1) * w + c]) - float(y[size_t(r - 1) * w + c]);
      e[size_t(r) * w + c] = std::sqrt(gx * gx + gy * gy);
    }
  for (int k = 0; k < soften; ++k) {
    for (int r = 0; r < h; ++r)
      for (int c = 0; c < w; ++c) {
        const auto at = [&](int rr, int cc) { return e[size_t((rr + h) % h) * w + size_t((cc + w) % w)]; };
        t[size_t(r) * w + c] = (at(r, c) + at(r - 1, c) + at(r + 1, c) + at(r, c - 1) + at(r, c + 1)) / 5.0f;
      }
    e.swap(t);
  }
  return e;
}

// Where someone drawn in the guide is in a picture made from it (no model): the scale (about the middle of their box) and the shift (as
// shares of the frame) at which the guide's values in their box, grown by 15 %, best match the picture's, and how well (a correlation).
// The picture model keeps roughly where people stand but not their sizes (FILM_LAB 68: 1.2 and 1.5 times the guide's). Scales 0.59 to 2,
// shifts up to a fifth of the frame. (Finding a thing this way failed: on FILM_LAB 68's 8 frames a table was found right in 2.)
struct Found {
  double scale = 1.0, dx = 0.0, dy = 0.0, score = -1.0, cx = 0.5, cy = 0.5;
  std::array<double, 4> box; // the box searched for, in the guide
  std::array<double, 2> to_frame(double x, double y) const { return {cx + scale * (x - cx) + dx, cy + scale * (y - cy) + dy}; }
  std::array<double, 4> frame_box() const {
    const auto a = to_frame(box[0], box[1]), b = to_frame(box[2], box[3]);
    return {a[0], a[1], b[0], b[1]};
  }
};
Found find_in_frame(const std::vector<float> &guide, int gw, int gh, const std::array<double, 4> &box, const std::vector<float> &frame, int fw, int fh) {
  Found best;
  best.box = box;
  if (box[2] <= box[0])
    return best;
  best.cx = (box[0] + box[2]) * 0.5;
  best.cy = (box[1] + box[3]) * 0.5;
  const double px = (box[2] - box[0]) * 0.15 + 2.0 / gw, py = (box[3] - box[1]) * 0.15 + 2.0 / gh;
  struct Point {
    double x, y;
    float v;
  };
  std::vector<Point> points;
  for (int y = std::max(0, int((box[1] - py) * gh)); y < std::min(gh, int((box[3] + py) * gh) + 1); ++y)
    for (int x = std::max(0, int((box[0] - px) * gw)); x < std::min(gw, int((box[2] + px) * gw) + 1); ++x)
      points.push_back({(x + 0.5) / gw, (y + 0.5) / gh, guide[size_t(y) * gw + x]});
  if (points.size() < 20)
    return best;
  double tm = 0.0;
  for (const Point &p : points)
    tm += p.v;
  tm /= double(points.size());
  double tv = 0.0;
  for (const Point &p : points)
    tv += (p.v - tm) * (p.v - tm);
  if (tv < 1e-6)
    return best;
  for (int k = -9; k <= 12; ++k) { // 0.59 to 2, twelve steps a doubling, 1 among them
    const double s = std::pow(2.0, k / 12.0);
    for (double dy = -0.2; dy <= 0.2001; dy += 2.0 / fh)
      for (double dx = -0.2; dx <= 0.2001; dx += 2.0 / fw) {
        double sf = 0.0, sff = 0.0, stf = 0.0;
        for (const Point &p : points) {
          const double qx = best.cx + s * (p.x - best.cx) + dx, qy = best.cy + s * (p.y - best.cy) + dy;
          float v = 0.0f;
          if (qx >= 0.0 && qy >= 0.0 && qx < 1.0 && qy < 1.0)
            v = frame[size_t(int(qy * fh)) * fw + size_t(int(qx * fw))];
          sf += v, sff += double(v) * v, stf += (p.v - tm) * v;
        }
        const double n = double(points.size()), fv = sff - sf * sf / n;
        if (fv < 1e-6)
          continue;
        const double r = stf / std::sqrt(tv * fv);
        if (r > best.score)
          best.scale = s, best.dx = dx, best.dy = dy, best.score = r;
      }
  }
  return best;
}

double overlap_share(const std::array<double, 4> &a, const std::array<double, 4> &b) { // intersection over union
  const double ix = std::max(0.0, std::min(a[2], b[2]) - std::max(a[0], b[0])), iy = std::max(0.0, std::min(a[3], b[3]) - std::max(a[1], b[1]));
  const double i = ix * iy, u = (a[2] - a[0]) * (a[3] - a[1]) + (b[2] - b[0]) * (b[3] - b[1]) - i;
  return u > 0.0 ? i / u : 0.0;
}

void box_blur(std::vector<float> &v, int w, int h, int r) {
  if (r < 1)
    return;
  std::vector<float> t(v.size());
  for (int pass = 0; pass < 2; ++pass) {
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        double s = 0.0;
        int n = 0;
        for (int k = -r; k <= r; ++k) {
          const int xx = pass == 0 ? x + k : x, yy = pass == 0 ? y : y + k;
          if (xx >= 0 && yy >= 0 && xx < w && yy < h)
            s += v[size_t(yy) * w + xx], ++n;
        }
        t[size_t(y) * w + x] = float(s / n);
      }
    v.swap(t);
  }
}

} // namespace

// The keyframes of a shot (Step 15): for each moment of gen::keyframe_times (or the seconds asked), a picture made from the first frame
// with the person moved there, behind the thing, and nothing else changed. Kept on the shot; reused while the first frame, the layout
// and the times have not changed.
Result<json> Engine::Impl::shot_keyframes(const ShotWork &w, const json &params, const json &frame, const json &guides, double seconds,
                                          json &ops, json &warnings) {
  json out = json::array();
  // Off unless asked (FILM_LAB 68: with a keyframe she went behind the table in 4 of 5 videos, against 0 of 3 without, but 2 of the 4
  // jumped or showed her twice, and a walk round a table stopped short).
  const json ask = params.value("keyframes", json("off"));
  if (ask == "off")
    return out;
  if (!ask.is_array() && ask != "auto")
    return bad_param("keyframes", "must be \"auto\", \"off\" or a list of seconds into the shot");
  std::vector<std::string> notes;
  json times = gen::keyframe_times(w.scene, w.shot, w.cast, seconds, ask.is_array() ? false : params.value("keyframe_lead", true), &notes);
  for (const std::string &note : notes) // Step 16c: already behind it at the start
    warnings.push_back(note);
  if (ask.is_array()) { // the seconds asked, for the first one behind a thing the shot has
    if (times.empty() && !ask.empty())
      return bad_param("keyframes", "has times, but nobody in this shot walks behind a thing (a keyframe shows that moment)");
    json asked = json::array();
    for (const json &s : ask) {
      if (!s.is_number() || s.get<double>() < 0.5 || s.get<double>() > seconds - 0.5)
        return bad_param("keyframes", "must each be seconds into the shot, from 0.5 to half a second before its end");
      json one = times[0];
      one["seconds"] = s;
      one["t"] = r3(s.get<double>() / seconds);
      asked.push_back(one);
    }
    times = std::move(asked);
  }
  if (times.empty())
    return out;
  const double strength = params.value("keyframe_strength", 0.65);
  if (strength < 0.3 || strength > 1.0)
    return bad_param("keyframe_strength", "must be from 0.3 to 1: how much her place may change");
  const std::string first = frame.value("path", std::string());
  const std::string layout = layout_hash(w);
  const json kept = w.shot.value("keyframes", json());
  // Reused: the same first frame, layout and times, and each file still there.
  bool reuse = kept.is_array() && kept.size() == times.size() && !params.value("new_frame", false) && !params.value("new_keyframes", false) &&
               !params.contains("keyframe_strength");
  for (size_t i = 0; reuse && i < times.size(); ++i) {
    std::error_code ec;
    reuse = kept[i].value("from", std::string()) == first && kept[i].value("layout", std::string()) == layout &&
            std::abs(kept[i].value("seconds", -1.0) - times[i].value("seconds", 0.0)) < 1e-6 && fs::exists(to_path(kept[i].value("path", std::string())), ec);
  }
  if (reuse)
    return kept;

  const auto start_mask = [&](const std::string &placement) {
    for (const json &p : guides.value("placements", json::array()))
      if (p.value("placement", std::string()) == placement)
        return p.value("mask", std::string());
    return std::string();
  };
  ATM_TRY(media::Still guide_small, media::read_still(guides.value("colour", std::string()), 320, 320));
  ATM_TRY(media::Still frame_small, media::read_still(first, 320, 320));
  ATM_TRY(Picture f, read_picture(first));
  for (size_t n = 0; n < times.size(); ++n) {
    const json &k = times[n];
    const std::string who = k.value("who", std::string()), behind = k.value("behind", std::string());
    const std::string what = k.value("words", std::string());
    const bool lead = k.value("lead", false);
    // 1. Where she is in the first frame, and how much bigger or smaller than in the guide: found by her light, and only when her edges
    // find her in the same place (FILM_LAB 68: where the two agreed, she was found right in 6 of 6 frames).
    const std::string her_mask = start_mask(who);
    if (her_mask.empty()) {
      warnings.push_back("No keyframe at " + one_decimal(k.value("seconds", 0.0)) + " s (" + what + "): she is not in the first frame's guide.");
      continue;
    }
    ATM_TRY(Mask her0_small, read_mask(her_mask, 320, 320));
    const auto her_box = her0_small.box();
    const Found her = find_in_frame(light_of(guide_small), guide_small.width, guide_small.height, her_box, light_of(frame_small), frame_small.width, frame_small.height);
    const Found her_edges = find_in_frame(edges_of(guide_small, 3), guide_small.width, guide_small.height, her_box, edges_of(frame_small, 3), frame_small.width,
                                          frame_small.height);
    const double agree = overlap_share(her.frame_box(), her_edges.frame_box());
    if (agree < params.value("keyframe_agree", 0.6)) {
      warnings.push_back("No keyframe at " + one_decimal(k.value("seconds", 0.0)) + " s (" + what + "): she could not be found for sure in the first frame. "
                         "The video is made without it; another first frame (new_frame, or a seed) may do.");
      continue;
    }
    // 2. The guide at that moment: where she is, as the guide draws her (the parts the guide's thing hides are not drawn).
    json render_params = {{"project", w.project_ref}, {"shot", w.ref.shot}, {"scene", w.ref.scene}, {"at", k.value("t", 0.5)},
                          {"width", guides.value("width", 1280)}, {"height", guides.value("height", 720)}};
    for (const char *key : {"sequence", "floor_lines", "shadows"})
      if (params.contains(key))
        render_params[key] = params[key];
    ATM_TRY(json at_guides, shot_render(render_params));
    std::string her_t_path;
    for (const json &p : at_guides.value("placements", json::array()))
      if (p.value("placement", std::string()) == who)
        her_t_path = p.value("mask", std::string());
    if (her_t_path.empty()) {
      warnings.push_back("No keyframe at " + one_decimal(k.value("seconds", 0.0)) + " s (" + what + "): she is not in the frame then.");
      continue;
    }
    ATM_TRY(Picture gt, read_picture(at_guides.value("colour", std::string())));
    ATM_TRY(Mask her_t, read_mask(her_t_path));
    const auto bt = her_t.box();
    if (bt[2] <= bt[0]) {
      warnings.push_back("No keyframe at " + one_decimal(k.value("seconds", 0.0)) + " s (" + what + "): she is hidden all through then.");
      continue;
    }
    // Where she is then, carried from the guide into the first frame by her own match (her start there, her size there). The parts of
    // her the guide's thing hides are not drawn: there the first frame stays, and it has its own (bigger or smaller) thing there.
    const int W = f.w, H = f.h;
    Picture start = f;
    std::vector<float> map(size_t(W) * size_t(H), 0.0f), old_area(size_t(W) * size_t(H), 0.0f);
    // 3. Her old spot: filled across, row by row, from the first frame on both sides of a wide box round where she was found.
    const auto o = her.frame_box();
    const double ow = o[2] - o[0];
    const int x0 = std::clamp(int((o[0] - std::max(0.03, ow * 0.3)) * W), 1, W - 2), x1 = std::clamp(int((o[2] + std::max(0.03, ow * 0.3)) * W), 1, W - 2);
    const int y0 = std::clamp(int((o[1] - 0.05) * H), 0, H - 1), y1 = std::clamp(int((o[3] + 0.03) * H), 0, H - 1);
    for (int y = y0; y <= y1 && x1 > x0; ++y) {
      const uint8_t *l = f.bgrx.data() + (size_t(y) * W + size_t(x0 - 1)) * 4, *r = f.bgrx.data() + (size_t(y) * W + size_t(x1 + 1)) * 4;
      for (int x = x0; x <= x1; ++x) {
        const double a = double(x - x0) / double(x1 - x0);
        uint8_t *d = start.bgrx.data() + (size_t(y) * W + size_t(x)) * 4;
        for (int c = 0; c < 3; ++c)
          d[c] = uint8_t(std::lround(l[c] * (1.0 - a) + r[c] * a));
        old_area[size_t(y) * W + x] = 1.0f;
      }
    }
    // 4. Her then.
    std::vector<float> her_area(size_t(W) * size_t(H), 0.0f);
    const auto q0 = her.to_frame(bt[0], bt[1]), q1 = her.to_frame(bt[2], bt[3]);
    for (int y = std::max(0, int(q0[1] * H)); y < std::min(H, int(q1[1] * H) + 1); ++y)
      for (int x = std::max(0, int(q0[0] * W)); x < std::min(W, int(q1[0] * W) + 1); ++x) {
        const double gx = her.cx + ((x + 0.5) / W - her.dx - her.cx) / her.scale, gy = her.cy + ((y + 0.5) / H - her.dy - her.cy) / her.scale;
        if (!her_t.at(gx, gy))
          continue;
        const uint8_t *s = gt.at(gx, gy);
        uint8_t *d = start.bgrx.data() + (size_t(y) * W + size_t(x)) * 4;
        d[0] = s[0], d[1] = s[1], d[2] = s[2];
        her_area[size_t(y) * W + x] = 1.0f;
      }
    // Her old body (Step 16b): where the first frame has her, carried by her own match; less the part her new place covers. A keyframe
    // where it is still her shows her twice in the video (FILM_LAB 68, seed 4).
    ATM_TRY(Mask her0, read_mask(her_mask));
    std::vector<uint8_t> old_body(size_t(W) * size_t(H), 0);
    size_t old_all = 0, old_free = 0;
    {
      const auto p0 = her.to_frame(her_box[0], her_box[1]), p1 = her.to_frame(her_box[2], her_box[3]);
      for (int y = std::max(0, int(p0[1] * H)); y < std::min(H, int(p1[1] * H) + 1); ++y)
        for (int x = std::max(0, int(p0[0] * W)); x < std::min(W, int(p1[0] * W) + 1); ++x) {
          const double gx = her.cx + ((x + 0.5) / W - her.dx - her.cx) / her.scale, gy = her.cy + ((y + 0.5) / H - her.dy - her.cy) / her.scale;
          if (!her0.at(gx, gy))
            continue;
          ++old_all;
          if (her_area[size_t(y) * W + x] > 0.0f)
            continue;
          old_body[size_t(y) * W + x] = 1;
          ++old_free;
        }
    }
    const bool check_old = old_all > 0 && double(old_free) >= 0.3 * double(old_all); // a short walk: her new place covers the old one
    // 5. How much each pixel may change: her place then, grown and softened, at `strength`; her old spot at 0.5 (0.75 when made again
    // because she was still there); the rest 0.
    const int r = std::max(4, W / 45);
    std::vector<float> grown(her_area.size(), 0.0f);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x)
        if (her_area[size_t(y) * W + x] > 0.0f)
          for (int yy = std::max(0, y - r); yy <= std::min(H - 1, y + r); yy += 2)
            for (int xx = std::max(0, x - r); xx <= std::min(W - 1, x + r); xx += 2)
              grown[size_t(yy) * W + xx] = 1.0f;
    box_blur(grown, W, H, r / 2);
    box_blur(old_area, W, H, std::max(2, W / 120));
    const ShotWords words = shot_words(at_guides, w.cast);
    std::vector<uint8_t> was(media::nv12_size(W, H));
    media::bgrx_to_nv12(f.bgrx.data(), W, H, was.data());
    const double limit = params.value("keyframe_outside", 6.0), still_limit = params.value("keyframe_still", 10.0);
    json one;
    for (int attempt = 0; attempt < 2; ++attempt) {
      const float old_strength = attempt == 0 ? 0.5f : 0.75f;
      std::vector<uint8_t> grey(map.size());
      for (size_t i = 0; i < map.size(); ++i) {
        map[i] = std::max(grown[i] * float(strength), old_area[i] * old_strength);
        grey[i] = uint8_t(std::lround(std::clamp(map[i], 0.0f, 1.0f) * 255.0f));
      }
      // 6. The picture: the first frame's model and seed (the next seed when made again), the words of that moment with what she does
      // there said first. The start picture and the map are kept beside it (name_start.png, name_strength.png).
      const std::string stem = to_utf8(w.pr->dir / ".attome" / "frames" /
                                       fs::path(std::u8string(w.ref.shot.begin(), w.ref.shot.end())).concat("_key" + std::to_string(n) + "_" + new_id("f").substr(2, 10)));
      const std::string path = stem + ".png", start_path = stem + "_start.png", map_path = stem + "_strength.png";
      ATM_CHECK(media::write_png(start_path, start.bgrx.data(), W, H));
      ATM_CHECK(write_grey(map_path, grey, W, H));
      json image = {{"prompt", what + " " + (words.poses.empty() ? "" : words.poses + " ") + w.prompt + (words.plain.empty() ? "" : "\n\n" + words.plain)},
                    {"start_image", start_path}, {"strength_map", map_path}, {"output", path}}; // the size: as the first frame was made
      if (frame.value("seed", json()).is_number_integer())
        image["seed"] = frame["seed"].get<int64_t>() + attempt;
      if (!frame.value("image_model", std::string()).empty())
        image["model"] = frame["image_model"];
      ATM_TRY(json made, gen_image(image));
      // 7. The checks. Outside what may change it must still be the first frame, or it is another room (Step 9's end picture).
      double outside = 0.0;
      {
        auto a = media::read_still(path, 384, 384), b = media::read_still(first, 384, 384);
        if (a && b && a->width == b->width && a->height == b->height) {
          double sum = 0.0;
          size_t count = 0;
          for (int y = 0; y < a->height; ++y)
            for (int x = 0; x < a->width; ++x) {
              const int mx = std::min(W - 1, x * W / a->width), my = std::min(H - 1, y * H / a->height);
              if (map[size_t(my) * W + mx] > 0.01f)
                continue;
              const size_t i = size_t(y) * a->width + x;
              sum += std::abs(int(a->nv12[i]) - int(b->nv12[i]));
              ++count;
            }
          outside = count ? sum / double(count) : 0.0;
        }
      }
      // She must be in it where she was put (FILM_LAB 68: at 0.8 the picture model once painted the wall over her), and not still
      // where she started (Step 16b): the mean change of light in each place against the first frame.
      double her_change = 0.0, old_change = -1.0;
      {
        auto a = media::read_still(path, W, H);
        if (a && a->width == W && a->height == H) {
          double sum = 0.0, old_sum = 0.0;
          size_t count = 0, old_count = 0;
          for (size_t i = 0; i < size_t(W) * size_t(H); ++i) {
            if (her_area[i] > 0.0f)
              sum += std::abs(int(a->nv12[i]) - int(was[i])), ++count;
            if (old_body[i])
              old_sum += std::abs(int(a->nv12[i]) - int(was[i])), ++old_count;
          }
          her_change = count ? sum / double(count) : 0.0;
          if (check_old && old_count)
            old_change = old_sum / double(old_count);
        }
      }
      one = {{"t", k["t"]}, {"seconds", k["seconds"]}, {"who", who}, {"behind", behind}, {"words", what}, {"path", path},
             {"seed", made.value("seed", json())}, {"from", first}, {"layout", layout},
             {"checks", {{"outside", r3(outside)}, {"found", r3(her.score)}, {"found_agree", r3(agree)}, {"scale", r3(her.scale)},
                         {"box", {r3(o[0]), r3(o[1]), r3(o[2]), r3(o[3])}}}}};
      if (lead)
        one["lead"] = true;
      one["checks"]["her_change"] = r3(her_change);
      if (old_change >= 0.0)
        one["checks"]["old_change"] = r3(old_change);
      if (attempt > 0)
        one["made_again"] = true;
      const bool still_there = old_change >= 0.0 && old_change < still_limit;
      if (still_there && attempt == 0)
        continue; // once more, her old spot changed harder
      if (her_change < 10.0) {
        warnings.push_back("The keyframe at " + one_decimal(k.value("seconds", 0.0)) + " s (" + what + ") does not show her where she was put: it is not used.");
        one["dropped"] = true;
        one["dropped_why"] = "she is not in it";
      } else if (still_there) {
        warnings.push_back("The keyframe at " + one_decimal(k.value("seconds", 0.0)) + " s (" + what + ") still has her where she started: it would show her twice, "
                           "and is not used.");
        one["dropped"] = true;
        one["dropped_why"] = "she would be there twice";
      } else if (outside > limit) {
        warnings.push_back("The keyframe at " + one_decimal(k.value("seconds", 0.0)) + " s (" + what + ") changed the room around her (" + one_decimal(outside) +
                           " steps of light on average): it is not used. The video is made without it.");
        one["dropped"] = true;
        one["dropped_why"] = "it changed the room";
      }
      break;
    }
    out.push_back(std::move(one));
  }
  ops.push_back(set_op(w.ref.shot, w.shot, "keyframes", out));
  return out;
}

  // shot.generate {project, shot, scene?, prompt?, model?, image_model?, strength?, seconds?, megapixels?, seed?, new_frame?, run?}
Result<json> Engine::Impl::shot_generate(const json &params) {
  ATM_PROFILE_SCOPE("api.shot_generate");
  ATM_TRY(ShotWork w, shot_work(params, true));
  std::string model = params.value("model", std::string());
  if (model.empty())
    model = shot_video_model();
  if (model.empty())
    return fail(ErrorCode::ModelMissing, "E_MODEL_FILE", "No video model that starts from a picture is ready on this computer.", {},
                "gen.models lists them; MiniMax H3 Singularity also takes the cast's pictures (models.fetch, ask the user first).");
  const gen::ModelDecl *decl = gen::find_model(model);
  if (!decl || !decl->takes("start_image"))
    return bad_param("model", "must be a video model that starts from a picture (gen.models: accepts start_image)");
  const std::string name = w.shot.value("name", w.ref.shot);
  const std::string sound = gen::shot_sound(w.scene, w.shot); // "model" for a shot with lines: the voices are the model's sound

  // 1. The first frame: the shot's own when it was made from this layout and these words (shot.frame), else a new one.
  const std::string layout = layout_hash(w);
  const json kept = w.shot.value("frame", json());
  std::error_code ec;
  const bool reuse = kept.is_object() && kept.value("layout", std::string()) == layout && !params.value("new_frame", false) &&
                     !params.contains("strength") && !params.contains("image_model") && !params.contains("strengths") && !params.contains("strength_map") &&
                     fs::exists(to_path(kept.value("path", std::string())), ec);
  json guides, ops = prompt_ops(w), frame;
  if (reuse) {
    json render_params = {{"project", w.project_ref}, {"shot", w.ref.shot}, {"scene", w.ref.scene}};
    for (const char *key : {"sequence", "floor_lines", "shadows"})
      if (params.contains(key))
        render_params[key] = params[key];
    ATM_TRY(json drawn, shot_render(render_params)); // the words of where each one is (the pictures are drawn again: milliseconds)
    guides = std::move(drawn);
    frame = kept;
  } else {
    ATM_TRY(json made, make_shot_frame(w, params, guides, ops));
    frame = std::move(made);
  }
  const ShotWords words = shot_words(guides, w.cast);
  const std::string first = frame.value("path", std::string());

  // A shot that moves: its camera (Step 9) or the people in it (Step 10). The moves in words, how it ends (the end's framing), and on
  // asking an end frame made from the end's guides with the first frame's seed, given to the video model as the picture to end on.
  const bool moves = gen::shot_moves(w.scene, w.shot);
  // People who talk (Step 11): a shot with lines lasts as long as they take (and as the walk, Step 12), unless seconds is given.
  const json lines = gen::shot_lines(w.scene, w.shot);
  const double seconds = params.contains("seconds") ? params.value("seconds", 5.0) : gen::shot_seconds(w.scene, w.shot);
  const std::string move = gen::camera_follows(w.shot) ? gen::camera_follow_words(w.scene, w.shot, w.cast, seconds) : gen::camera_move_words(w.shot, seconds);
  const std::string action = gen::action_words(w.scene, w.shot, w.cast, seconds);
  json warnings = json::array();
  for (const json &warn : guides.value("warnings", json::array())) // the guides' own (nothing behind them, Step 14b)
    warnings.push_back(warn);
  if (frame.contains("checks")) // what the first frame's checks found (Step 14c)
    for (const json &problem : frame["checks"].value("problems", json::array()))
      warnings.push_back(problem);
  for (const std::string &warn : gen::action_warnings(w.scene, w.shot, w.cast, seconds))
    warnings.push_back(warn);
  for (const std::string &warn : gen::line_warnings(w.scene, w.shot, w.cast, params.contains("seconds") ? seconds : 0.0))
    warnings.push_back(warn);
  for (const std::string &warn : gen::follow_warnings(w.scene, w.shot, w.cast, seconds))
    warnings.push_back(warn);
  // A thing someone holds or picks up (Step 13) that is too small in the frame to be seen at the size the video is made.
  for (const json &p : guides.value("placements", json::array())) {
    const std::string pid = p.value("placement", std::string());
    bool in_hand = false;
    for (auto q = object_at(w.scene, "placements").begin(); q != object_at(w.scene, "placements").end(); ++q)
      in_hand = in_hand || q->value("holds", json()) == pid || (q->value("end", json()).is_object() && (*q)["end"].value("take", json()) == pid);
    const json box = p.value("box", json());
    if (in_hand && box.is_array() && box.size() == 4 && box[3].get<double>() - box[1].get<double>() < 0.02)
      warnings.push_back(p.value("name", pid) + " is under 2 % of the frame's height: the video will hardly show it, or lose it. A closer shot, or a longer lens.");
  }
  json end_guides = json::object(), end_frame = json();
  if (moves) {
    json render_params = {{"project", w.project_ref}, {"shot", w.ref.shot}, {"scene", w.ref.scene}, {"at", "end"}};
    for (const char *key : {"sequence", "floor_lines", "shadows"})
      if (params.contains(key))
        render_params[key] = params[key];
    ATM_TRY(json drawn, shot_render(render_params));
    end_guides = std::move(drawn);
  }
  const ShotWords end_words = moves ? shot_words(end_guides, w.cast) : ShotWords{};
  if (moves && params.value("end_frame", false)) {
    const json kept_end = w.shot.value("end_frame", json());
    std::error_code ec2;
    if (kept_end.is_object() && kept_end.value("layout", std::string()) == layout && !params.value("new_frame", false) &&
        fs::exists(to_path(kept_end.value("path", std::string())), ec2)) {
      end_frame = kept_end;
    } else {
      const std::string path = to_utf8(w.pr->dir / ".attome" / "frames" /
                                       fs::path(std::u8string(w.ref.shot.begin(), w.ref.shot.end())).concat("_end_" + new_id("f").substr(2, 10) + ".png"));
      json end_params = params;
      if (frame.value("seed", json()).is_number_integer())
        end_params["seed"] = frame["seed"];
      ATM_TRY(json image_params, frame_image(end_guides, (end_words.poses.empty() ? "" : end_words.poses + " ") + w.prompt + (end_words.plain.empty() ? "" : "\n\n" + end_words.plain),
                                             end_params, path));
      ATM_TRY(json made, gen_image(image_params));
      end_frame = {{"path", path}, {"seed", made.value("seed", json())}, {"layout", layout}, {"image_model", made.value("model", std::string())}};
      ops.push_back(set_op(w.ref.shot, w.shot, "end_frame", end_frame));
    }
  }
  const std::string last = end_frame.is_object() ? end_frame.value("path", std::string()) : std::string();
  // Keyframes (Step 15): the moments someone is behind a thing, as pictures made from the first frame, shown to the video model there.
  json keyframes = json::array(), keyframes_used = json::array();
  if (gen::action_moves(w.scene, w.shot)) {
    ATM_TRY(json made, shot_keyframes(w, params, frame, guides, seconds, ops, warnings));
    keyframes = std::move(made);
    for (const json &k : keyframes)
      if (!k.value("dropped", false))
        keyframes_used.push_back({{"path", k["path"]}, {"at", k["seconds"]}});
    if (!keyframes_used.empty() && !decl->takes("keyframes")) {
      warnings.push_back("The video model " + model + " cannot be shown pictures inside the clip: the keyframes are made but not used. A MiniMax H3 model takes them.");
      keyframes_used = json::array();
    }
  }

  // 2. The clip: made the first time, then the same clip with the new first frame and words, run again (another Take).
  // The start pose first (a model takes a pose said first, Step 5), the words of the shot, the action, then the camera's move.
  std::string body = (words.poses.empty() ? "" : words.poses + " ") + w.prompt;
  if (!action.empty())
    body += " " + action;
  if (!move.empty())
    body = params.value("move_words", std::string("after")) == "first" ? move + " " + body : body + " " + move;
  std::string where = words.cast;
  if (moves && !end_words.cast.empty())
    where = (words.cast.empty() ? "" : "At the start: " + words.cast + "\n") + "At the end: " + end_words.cast;
  std::string clip_prompt = body + (where.empty() ? "" : "\n\n" + where);
  std::vector<std::string> characters = words.characters;
  for (const std::string &id : end_words.characters)
    if (std::find(characters.begin(), characters.end(), id) == characters.end())
      characters.push_back(id);
  // With lines: the structured prompt MiniMax H3 reads (gen.dialogue_prompt), its subjects the people in the frame and the speakers out of
  // it, each with their pictures and their voice sample; who speaks to whom and where they are from the 3D (gen::shot_dialogue).
  json voices = json::array(), dialogue = json::object();
  if (!lines.empty()) {
    const double aspect = guides.value("height", 0) > 0 ? double(guides.value("width", 16)) / double(guides["height"].get<int>()) : 16.0 / 9.0;
    dialogue = gen::shot_dialogue(w.scene, w.shot, w.cast, aspect);
    std::vector<std::pair<std::string, std::string>> tags; // a person's name, their <Subject N>
    json subjects = json::array();
    for (const json &one : dialogue["subjects"]) {
      const std::string who = one.value("name", std::string());
      tags.emplace_back(who, "<Subject " + std::to_string(subjects.size() + 1) + ">");
      subjects.push_back({{"character", one.value("entry", std::string())},
                          {"description", "{" + who + "}" + (one.value("in_frame", false) ? "" : ", heard from off screen and never seen in the picture")}});
    }
    const auto tagged = [&](std::string text) {
      for (const auto &[who, tag] : tags) {
        for (size_t at = text.find("{" + who + "}"); at != std::string::npos; at = text.find("{" + who + "}", at + tag.size()))
          text.replace(at, who.size() + 2, tag);
        const auto letter = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '{'; };
        for (size_t at = text.find(who); at != std::string::npos; at = text.find(who, at + 1))
          if ((at == 0 || !letter(text[at - 1])) && (at + who.size() >= text.size() || !letter(text[at + who.size()]))) {
            text.replace(at, who.size(), tag);
            at += tag.size() - 1;
          }
      }
      return text;
    };
    std::string doing = tagged((words.poses.empty() ? "" : words.poses + " ") + action);
    if (const std::string talk = dialogue.value("talk", std::string()); !talk.empty())
      doing += (doing.empty() ? "" : " ") + talk;
    const json spec = {{"project", w.project_ref}, {"setting", w.prompt}, {"subjects", subjects}, {"continuous", true},
                       {"shots", json::array({{{"camera", tagged(where) + (move.empty() ? "" : " " + move)}, {"action", doing}, {"lines", dialogue["lines"]}}})}};
    ATM_TRY(json written, gen_dialogue_prompt(spec));
    clip_prompt = written.value("prompt", clip_prompt);
    std::vector<std::string> spoken;
    for (const json &id : written.value("characters", json::array()))
      spoken.push_back(id.get<std::string>());
    for (const std::string &id : characters) // a thing in the frame with pictures of its own, after the people
      if (std::find(spoken.begin(), spoken.end(), id) == spoken.end())
        spoken.push_back(id);
    characters = std::move(spoken);
    voices = written.value("voices", json::array());
  }
  json link = {{"id", w.ref.shot}, {"layout", layout}};
  std::string clip = w.shot.value("clip", json()).is_string() ? w.shot["clip"].get<std::string>() : std::string();
  const doc::NodeRef *existing = clip.empty() ? nullptr : w.pr->doc.find(clip);
  if (existing && existing->node->value("media_ref", json::object()).value("type", std::string()) != "workflow")
    existing = nullptr;
  if (params.value("new_clip", false))
    existing = nullptr; // a new clip (another version beside the one there is), with the cast and voices of now
  json answer = {{"shot", w.ref.shot}, {"first_frame", first}, {"frame_reused", reuse}, {"framing", guides.value("framing", std::string())}, {"move", move},
                 {"action", action}, {"model", model}, {"image_model", frame.value("image_model", std::string())}, {"sound", sound}, {"guides", guides},
                 {"seconds", seconds}};
  if (!lines.empty()) {
    answer["lines"] = lines.size();
    answer["talk"] = dialogue.value("talk", std::string());
  }
  // The people and voices a clip is made with stay its own (its Character nodes): kept on its link, to tell when the lines need others.
  const json cast_used = {{"characters", characters}, {"voices", voices}};
  const json had = existing ? existing->node->value("media_ref", json::object()).value("shot", json::object()).value("cast", json()) : json();
  if (existing && !lines.empty() && had != cast_used)
    warnings.push_back("The shot's clip was made with other people or voices than the shot's lines need now; it keeps those. "
                       "To make it with the new ones, generate again with new_clip (the clip there is stays).");
  link["cast"] = existing ? had : cast_used;
  if (!existing) {
    json create = {{"project", w.project_ref}, {"prompt", clip_prompt}, {"model", model}, {"start_image", first}, {"name", name},
                   {"shot_link", link}, {"label", "Generate the shot " + name}, {"with_audio", sound == "model"}};
    for (const char *key : {"seconds", "megapixels", "seed", "sequence", "settings", "at"})
      if (params.contains(key))
        create[key] = params[key];
    if (!characters.empty() && decl->takes("references")) {
      create["characters"] = characters;
      if (!lines.empty())
        create["voices"] = voices; // only the ones who speak (an empty list: no voice sample, the model picks voices)
    }
    if (!params.contains("seconds") && !lines.empty())
      create["seconds"] = seconds;
    if (!last.empty())
      create["end_image"] = last;
    if (!keyframes_used.empty())
      create["keyframes"] = keyframes_used;
    ops.push_back({{"op", w.shot.contains("clip") ? "replace" : "add"}, {"path", w.ref.shot + "/clip"}, {"value", "$new:clip"}});
    create["extra_ops"] = std::move(ops);
    ATM_TRY(json made, gen_create_clip(create));
    clip = made.value("clip", std::string());
    answer["made"] = made;
  } else {
    const json &node = *existing->node;
    const json media = node.value("media_ref", json::object());
    const json inputs = media.value("inputs", json::object());
    ops.push_back({{"op", inputs.contains("start_image") ? "replace" : "add"}, {"path", clip + "/media_ref/inputs/start_image"}, {"value", first}});
    if (!last.empty())
      ops.push_back({{"op", inputs.contains("end_image") ? "replace" : "add"}, {"path", clip + "/media_ref/inputs/end_image"}, {"value", last}});
    else if (inputs.contains("end_image"))
      ops.push_back({{"op", "remove"}, {"path", clip + "/media_ref/inputs/end_image"}});
    json key_paths = json::array(), key_at = json::array();
    const json face = media.value("workflow", json::object()).value("exposed", json::object()).value("inputs", json::object());
    if (!keyframes_used.empty() && (!face.contains("keyframes") || !face.contains("keyframe_at")))
      warnings.push_back("The shot's clip was made with a workflow that takes no keyframes, so they are not used. Generate again with new_clip "
                         "(the clip there is stays) to make one that does.");
    else
      for (const json &k : keyframes_used)
        key_paths.push_back(k["path"]), key_at.push_back(k["at"]);
    for (const auto &[port, value] : {std::pair<const char *, json>{"keyframes", key_paths}, {"keyframe_at", key_at}}) {
      const std::string at = clip + "/media_ref/inputs/" + port;
      if (!value.empty())
        ops.push_back({{"op", inputs.contains(port) ? "replace" : "add"}, {"path", at}, {"value", value}});
      else if (inputs.contains(port))
        ops.push_back({{"op", "remove"}, {"path", at}});
    }
    ops.push_back({{"op", inputs.contains("prompt") ? "replace" : "add"}, {"path", clip + "/media_ref/inputs/prompt"}, {"value", clip_prompt}});
    ops.push_back({{"op", media.contains("shot") ? "replace" : "add"}, {"path", clip + "/media_ref/shot"}, {"value", link}});
    ops.push_back(clip_gain_op(clip, node, sound == "model" ? 0.0 : -96.0));
    if (params.contains("seed") && inputs.contains("seed"))
      ops.push_back({{"op", "replace"}, {"path", clip + "/media_ref/inputs/seed"}, {"value", params["seed"]}});
    ATM_CHECK(project_patch({{"project", w.project_ref}, {"patch", {{"ops", std::move(ops)}, {"label", "Generate the shot " + name + " again"}}}}));
  }
  answer["clip"] = clip;
  if (!last.empty())
    answer["end_frame"] = last;
  if (!keyframes.empty())
    answer["keyframes"] = keyframes;
  if (!warnings.empty())
    answer["warnings"] = std::move(warnings);

  // 3. Made: a job (jobs.get follows it); the finished clip gets a Take and selects it, the earlier ones stay.
  if (params.value("run", true)) {
    ATM_TRY(json job, gen_run({{"project", w.project_ref}, {"scope", "selected"}, {"clips", json::array({clip})}}));
    if (job.contains("job_id")) // as every Tool that starts a job answers (attome call waits for it)
      answer["job_id"] = job["job_id"];
    answer["job"] = job;
  }
  return answer;
}

  // scene.generate {project, scene, shots?, model?, seconds?, megapixels?, seed?, new_frames?, check_only?, sequence?}: every shot of a
  // scene in its order, as one job (the plan, Step 8). On the call: the shots, the cuts (gen::scene_cuts) and what each needs. On the
  // job's thread: the first frames that are missing or out of date, one after another. Then, on the engine's thread (Finished.apply):
  // the frames on their shots, each shot's clip as shot.generate makes it (placed after the clip of the shot before), and one gen.run;
  // the job follows that run to its end. Every edit is one task: one Undo.
Result<json> Engine::Impl::scene_generate(const json &params) {
  ATM_PROFILE_SCOPE("api.scene_generate");
  ATM_TRY(Project *pr, project(params));
  const json &scenes = object_at(pr->doc.root(), "scenes");
  const std::string asked = params.value("scene", std::string());
  const std::string scene_id = gen::scene_id(scenes, asked);
  if (scene_id.empty())
    return fail(ErrorCode::UnknownId, "G_WORLD", "\"" + asked + "\" is not a scene.", {}, "See the scenes with scene.list.");
  const json scene = scenes[scene_id];
  const json cast = object_at(pr->doc.root(), "cast");
  std::vector<std::string> order = gen::shots_in_order(scene);
  if (params.contains("shots")) {
    if (!params["shots"].is_array())
      return bad_param("shots", "must be a list of shot names or IDs of the scene");
    std::vector<std::string> picked;
    for (const json &one : params["shots"]) {
      const gen::ShotRef ref = one.is_string() ? gen::find_shot(scenes, one.get<std::string>(), scene_id) : gen::ShotRef{};
      if (ref.shot.empty())
        return fail(ErrorCode::UnknownId, "G_WORLD", one.dump() + " is not a shot of the scene.", {}, "See its shots with shot.list.");
      picked.push_back(ref.shot);
    }
    std::erase_if(order, [&](const std::string &id) { return std::find(picked.begin(), picked.end(), id) == picked.end(); });
  }
  if (order.empty())
    return fail(ErrorCode::InvalidArgument, "G_WORLD", "The scene \"" + scene.value("name", scene_id) + "\" has no shots to make.", {},
                "Add one with shot.create.");
  double aspect = 16.0 / 9.0;
  if (const auto seq = sequence_of(pr->doc.root(), params)) {
    const json canvas = seq->node->value("canvas", json::object());
    if (canvas.value("height", 0) > 0)
      aspect = double(canvas.value("width", 1920)) / double(canvas.value("height", 1080));
  }
  // split_action: each shot shows its own equal part of the scene's action, in order (one task with what is made).
  json split_ops = json::array();
  json scene_now = scene;
  if (params.value("split_action", false)) {
    const json spans = gen::split_action(scene);
    for (auto it = spans.begin(); it != spans.end(); ++it) {
      const json &shot = scene["shots"][it.key()];
      split_ops.push_back(set_op(it.key(), shot, "span", *it));
      scene_now["shots"][it.key()]["span"] = *it;
    }
  }
  // split_lines (Step 11): the scene's lines shared out over the shots in order, a new speaker in a new shot where there are enough.
  json shared_lines = json();
  if (params.value("split_lines", false) && scene.value("lines", json()).is_array() && !scene["lines"].empty()) {
    shared_lines = gen::split_lines(scene);
    for (auto it = shared_lines.begin(); it != shared_lines.end(); ++it) {
      const json &shot = scene["shots"][it.key()];
      if (shot.value("lines", json::array()) == *it)
        continue;
      if (it->empty()) {
        split_ops.push_back({{"op", "remove"}, {"path", it.key() + "/lines"}});
        scene_now["shots"][it.key()].erase("lines");
      } else {
        split_ops.push_back(set_op(it.key(), shot, "lines", *it));
        scene_now["shots"][it.key()]["lines"] = *it;
      }
    }
  }
  json picked = scene_now; // the cuts between the shots that are made, in their order
  picked["shot_order"] = order;
  picked["shots"] = json::object();
  for (const std::string &id : order)
    picked["shots"][id] = scene_now["shots"][id];
  const json cuts = gen::scene_cuts(picked, cast, aspect);
  json names = json::array();
  for (const std::string &id : order)
    names.push_back(scene["shots"][id].value("name", id));
  json answer = {{"scene", scene_id}, {"shots", names}, {"cuts", cuts}};
  json warnings = json::array();
  for (const std::string &id : order) {
    const json &shot = scene_now["shots"][id];
    const double seconds = params.contains("seconds") ? params.value("seconds", 5.0) : gen::shot_seconds(scene_now, shot);
    for (const std::string &warn : gen::action_warnings(scene_now, shot, cast, seconds))
      warnings.push_back("\"" + shot.value("name", id) + "\": " + warn);
    for (const std::string &warn : gen::line_warnings(scene_now, shot, cast, params.contains("seconds") ? seconds : 0.0))
      warnings.push_back("\"" + shot.value("name", id) + "\": " + warn);
    for (const std::string &warn : gen::follow_warnings(scene_now, shot, cast, seconds))
      warnings.push_back("\"" + shot.value("name", id) + "\": " + warn);
  }
  if (!warnings.empty())
    answer["warnings"] = warnings;
  if (params.value("split_action", false))
    answer["spans"] = gen::split_action(scene);
  if (!shared_lines.is_null())
    answer["lines"] = shared_lines;
  if (params.value("check_only", false))
    return answer;

  // Refused before anything is made: no model, a shot without words, a run of the project already going.
  std::string model = params.value("model", std::string());
  if (model.empty())
    model = shot_video_model();
  if (model.empty())
    return fail(ErrorCode::ModelMissing, "E_MODEL_FILE", "No video model that starts from a picture is ready on this computer.", {},
                "gen.models lists them; MiniMax H3 Singularity also takes the cast's pictures (models.fetch, ask the user first).");
  if (const gen::ModelDecl *decl = gen::find_model(model); !decl || !decl->takes("start_image"))
    return bad_param("model", "must be a video model that starts from a picture (gen.models: accepts start_image)");
  for (const auto &[id, job] : jobs)
    if ((job->kind == "gen.run" || job->kind == "scene.generate") && job->output == to_utf8(pr->dir) && job->state.load() == Job::running)
      return fail(ErrorCode::InvalidArgument, "G_BUSY", "This project is already being generated.", {}, "Follow it with jobs.get " + id + ", or stop it with jobs.cancel.");
  const std::string task = call_task.empty() ? "scene_" + new_id("t").substr(4) : call_task;
  if (!split_ops.empty()) { // the spans and lines first (the frames are made at their starts), in the task of what is made
    const std::string before = call_task;
    call_task = task;
    auto split = project_patch({{"project", to_utf8(pr->dir)}, {"patch", {{"ops", split_ops}, {"label", "Share the action and the lines over the shots"}}}});
    call_task = before;
    if (!split)
      return tl::unexpected(split.error());
  }
  struct FrameWork {
    std::string shot, name, path, layout;
    json image, guides;
    bool end = false; // the end frame of a shot that moves (end_frame), made with the seed of the shot's first frame
  };
  std::vector<FrameWork> frames;
  const bool new_frames = params.value("new_frames", false);
  for (const std::string &id : order) {
    json one = {{"project", to_utf8(pr->dir)}, {"shot", id}, {"scene", scene_id}};
    ATM_TRY(ShotWork w, shot_work(one, true));
    const std::string layout = layout_hash(w);
    const json kept = w.shot.value("frame", json());
    std::error_code ec;
    const auto current = [&](const json &k) {
      return !new_frames && k.is_object() && k.value("layout", std::string()) == layout && fs::exists(to_path(k.value("path", std::string())), ec);
    };
    const bool start_ok = current(kept);
    const bool end_wanted = params.value("end_frame", false) && gen::shot_moves(w.scene, w.shot), end_ok = current(w.shot.value("end_frame", json()));
    for (const bool end : {false, true}) {
      if (end ? (!end_wanted || end_ok) : start_ok)
        continue; // up to date: shot.generate uses it
      json render_params = {{"project", w.project_ref}, {"shot", id}, {"scene", scene_id}};
      for (const char *key : {"sequence", "floor_lines", "shadows"})
        if (params.contains(key))
          render_params[key] = params[key];
      if (end)
        render_params["at"] = "end";
      ATM_TRY(json guides, shot_render(render_params));
      const ShotWords words = shot_words(guides, w.cast);
      FrameWork f;
      f.shot = id;
      f.end = end;
      f.name = w.shot.value("name", id);
      f.layout = layout;
      f.path = to_utf8(w.pr->dir / ".attome" / "frames" / fs::path(std::u8string(id.begin(), id.end())).concat((end ? "_end_" : "_") + new_id("f").substr(2, 10) + ".png"));
      ATM_TRY(f.image, frame_image(guides, (words.poses.empty() ? "" : words.poses + " ") + w.prompt + (words.plain.empty() ? "" : "\n\n" + words.plain), params, f.path));
      f.guides = guides;
      if (!params.contains("seed") && end && start_ok && kept.value("seed", json()).is_number_integer())
        f.image["seed"] = kept["seed"]; // the end as the start was made
      frames.push_back(std::move(f));
    }
  }

  auto job = std::make_shared<Job>();
  job->id = new_id("job");
  job->kind = "scene.generate";
  job->output = to_utf8(pr->dir);
  constexpr int64_t kVideoUnits = 1000; // the run's part of the progress
  job->units_total.store(int64_t(frames.size()) + kVideoUnits);
  job->detail = frames.empty() ? "Starting the videos" : "Making the first frame of " + frames.front().name;
  jobs[job->id] = job;
  json shot_params = json::object();
  for (const char *key : {"seconds", "megapixels", "seed", "sequence", "settings", "end_frame", "move_words", "keyframes", "keyframe_strength", "keyframe_lead"})
    if (params.contains(key))
      shot_params[key] = params[key];
  shot_params["model"] = model;
  const std::string project_ref = to_utf8(pr->dir), scene_name = scene.value("name", scene_id);
  const int retries = params.value("retries", 1);
  job->thread = std::thread([this, job, frames, order, scene_id, scene_name, project_ref, shot_params, task, cuts, retries, queue = finished]() mutable {
    prof::set_thread_name("atm-scene-generate");
    // 1. The first frames, one after another.
    std::vector<json> made(frames.size());
    for (size_t i = 0; i < frames.size(); ++i) {
      if (job->cancel.load()) {
        job->state.store(Job::cancelled);
        return;
      }
      {
        std::lock_guard lock(job->mutex);
        job->detail = std::string(frames[i].end ? "Making the end frame of " : "Making the first frame of ") + frames[i].name + " (" + std::to_string(i + 1) +
                      " of " + std::to_string(frames.size()) + ")";
      }
      if (frames[i].end && !frames[i].image.contains("seed") && i > 0 && frames[i - 1].shot == frames[i].shot && made[i - 1].value("seed", json()).is_number_integer())
        frames[i].image["seed"] = made[i - 1]["seed"]; // the start made just before: the same seed
      auto image = checked_frame(frames[i].image, frames[i].guides, retries);
      if (!image)
        return finish_job(job, &image.error());
      made[i] = std::move(*image);
      made[i]["layout"] = frames[i].layout;
      job->units_done.store(int64_t(i + 1));
    }
    // 2. On the engine's thread: the frames, the clips in order, one gen.run.
    auto started = std::make_shared<std::promise<Result<json>>>();
    std::future<Result<json>> answer = started->get_future();
    Finished f;
    f.project = project_ref;
    f.apply = [this, started, frames, made, order, scene_id, project_ref, shot_params, task]() {
      const std::string before = call_task;
      call_task = task;
      struct Restore {
        std::string &slot, value;
        ~Restore() { slot = value; }
      } restore{call_task, before};
      started->set_value([&]() -> Result<json> {
        ATM_TRY(Project *p, project({{"project", project_ref}}));
        json ops = json::array();
        for (size_t i = 0; i < frames.size(); ++i) {
          const doc::NodeRef *s = p->doc.find(frames[i].shot);
          if (!s || !s->node)
            return fail(ErrorCode::NotFound, "G_WORLD", "The shot " + frames[i].name + " was taken away while the scene was made.", {}, {});
          ops.push_back(set_op(frames[i].shot, *s->node, frames[i].end ? "end_frame" : "frame", made[i]));
        }
        if (!ops.empty())
          ATM_CHECK(project_patch({{"project", project_ref}, {"patch", {{"ops", std::move(ops)}, {"label", "Make the first frames of the scene"}}}}));
        json clips = json::array();
        std::string after; // where the clip of the shot before ends
        for (const std::string &id : order) {
          json one = shot_params;
          one["project"] = project_ref;
          one["shot"] = id;
          one["scene"] = scene_id;
          one["run"] = false;
          if (!after.empty())
            one["at"] = after;
          ATM_TRY(json shot, shot_generate(one));
          const std::string clip = shot.value("clip", std::string());
          clips.push_back(clip);
          after.clear();
          if (const doc::NodeRef *c = p->doc.find(clip); c && c->node) {
            const json timing = c->node->value("timing", json::object());
            const auto in = Rational::parse(timing.value("record_in", std::string("0")));
            const auto length = Rational::parse(timing.value("duration", std::string("0")));
            if (in && length)
              if (const auto end = add(*in, *length))
                after = end->to_string();
          }
        }
        ATM_TRY(json run, gen_run({{"project", project_ref}, {"scope", "selected"}, {"clips", clips}}));
        return json{{"clips", clips}, {"run", run}};
      }());
    };
    {
      std::lock_guard lock(queue->mutex);
      queue->items.push_back(std::move(f));
    }
    while (answer.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready)
      if (job->cancel.load()) {
        job->state.store(Job::cancelled);
        return;
      }
    Result<json> placed = answer.get();
    if (!placed)
      return finish_job(job, &placed.error());
    // 3. The videos: the run's progress is the job's; cancelling the job cancels the run.
    const std::string run_id = (*placed)["run"].value("job_id", std::string());
    std::shared_ptr<Job> run;
    {
      auto found = std::make_shared<std::promise<std::shared_ptr<Job>>>();
      std::future<std::shared_ptr<Job>> got = found->get_future();
      Finished look;
      look.project = project_ref;
      look.apply = [this, found, run_id] { found->set_value(jobs.contains(run_id) ? jobs[run_id] : nullptr); };
      if (!run_id.empty()) {
        {
          std::lock_guard lock(queue->mutex);
          queue->items.push_back(std::move(look));
        }
        while (got.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready)
          if (job->cancel.load()) {
            job->state.store(Job::cancelled);
            return;
          }
        run = got.get();
      }
    }
    const int64_t frames_done = int64_t(frames.size());
    if (run) {
      bool told = false;
      const auto stop_after = std::chrono::steady_clock::now() + std::chrono::hours(24);
      while (run->state.load() == Job::running && std::chrono::steady_clock::now() < stop_after) {
        if (job->cancel.load() && !told) {
          run->cancel.store(true);
          told = true;
        }
        const int64_t total = run->units_total.load(), done = run->units_done.load();
        job->units_done.store(frames_done + (total > 0 ? done * kVideoUnits / total : 0));
        {
          std::string detail;
          {
            std::lock_guard lock(run->mutex);
            detail = run->detail;
          }
          std::lock_guard lock(job->mutex);
          job->detail = detail.empty() ? "Making the videos of " + scene_name : detail;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
      if (run->state.load() == Job::cancelled || job->cancel.load()) {
        job->state.store(Job::cancelled);
        return;
      }
      if (run->state.load() == Job::failed) {
        Error e;
        {
          std::lock_guard lock(run->mutex);
          e = run->error;
        }
        return finish_job(job, &e);
      }
    }
    finish_job(job, nullptr, {{"scene", scene_id}, {"clips", (*placed)["clips"]}, {"run_job", run_id}, {"cuts", cuts}, {"frames_made", frames.size()}});
  });
  answer["job_id"] = job->id;
  answer["frames_to_make"] = int64_t(frames.size());
  answer["task_id"] = task;
  return answer;
}

  // shot.sound {project, shot, scene?, prompt?, seed?, size?}: the sound of what happens in the shot's Take (sfx.from_video, no voices; a
  // job of about a minute), then under its clip on an audio track at the level of a place's air; it replaces the shot's earlier made
  // sound on the timeline (its file stays in the media). The shot's sound becomes "made". One undo.
Result<json> Engine::Impl::shot_sound(const json &params) {
  ATM_PROFILE_SCOPE("api.shot_sound");
  ATM_TRY(ShotWork w, shot_work(params, false));
  const std::string name = w.shot.value("name", w.ref.shot);
  const std::string clip = w.shot.value("clip", json()).is_string() ? w.shot["clip"].get<std::string>() : std::string();
  const doc::NodeRef *c = clip.empty() ? nullptr : w.pr->doc.find(clip);
  const json media = c && c->node ? c->node->value("media_ref", json::object()) : json::object();
  const std::string selected = media.value("selected", std::string());
  const json takes = media.value("takes", json::object());
  const json outputs = takes.is_object() && takes.contains(selected) ? takes[selected].value("outputs", json::object()) : json::object();
  const std::string relative = outputs.contains("video") && outputs["video"].is_object() ? outputs["video"].value("path", std::string()) : std::string();
  if (relative.empty())
    return fail(ErrorCode::InvalidArgument, "G_NOT_MADE", "The shot \"" + name + "\" has no video yet, so there is nothing to hear.", {},
                "Make it first with shot.generate.");
  if (!model_installed("hunyuan-foley.xxl") && !model_installed("hunyuan-foley.xl"))
    return fail(ErrorCode::ModelMissing, "E_MODEL_FILE", "The sound effects model (HunyuanVideo-Foley) is not on this computer.", {},
                "models.fetch {id: \"hunyuan-foley.xl\"} (10.6 GB) or \"hunyuan-foley.xxl\" (15.0 GB); ask the user first.");
  fs::path video = to_path(relative);
  if (video.is_relative())
    video = w.pr->dir / video;
  const std::string output = to_utf8(w.pr->dir / ".attome" / "sfx" / ("shot_" + w.ref.shot + "_" + new_id("f").substr(2, 8) + ".wav"));
  json sfx = {{"path", to_utf8(video)}, {"output", output}};
  if (!w.prompt.empty())
    sfx["prompt"] = w.prompt;
  for (const char *key : {"seed", "size", "steps"})
    if (params.contains(key))
      sfx[key] = params[key];
  auto job = std::make_shared<Job>();
  job->id = new_id("job");
  job->kind = "shot.sound";
  job->output = output;
  job->units_total.store(1);
  job->detail = "Making the sound of " + name;
  jobs[job->id] = job;
  const std::string record_in = c->node->value("timing", json::object()).value("record_in", std::string("0"));
  const std::string project_ref = w.project_ref, shot_id = w.ref.shot, sequence = params.value("sequence", std::string());
  job->thread = std::thread([this, job, sfx, output, record_in, project_ref, shot_id, clip, name, sequence, queue = finished] {
    prof::set_thread_name("atm-shot-sound");
    auto made = sfx_from_video(sfx);
    if (!made)
      return finish_job(job, &made.error());
    const double lufs = made->value("lufs", -30.0);
    Finished f;
    f.project = project_ref;
    f.apply = [this, job, output, lufs, record_in, project_ref, shot_id, clip, name, sequence] {
      const auto fail_with = [&](const Error &e) { finish_job(job, &e); };
      auto added = media_import({{"project", project_ref}, {"paths", json::array({output})}});
      if (!added)
        return fail_with(added.error());
      const std::string asset = (*added).value("assets", json::array()).empty() ? std::string() : (*added)["assets"][0].value("id", std::string());
      constexpr double kPlaceLufs = -30.0; // the air of a place under a shot without lines (the skill film: audio.match lufs -30)
      const double gain = std::round(std::clamp(kPlaceLufs - lufs, -40.0, 24.0) * 10.0) / 10.0;
      const std::string task = "shot_sound_" + new_id("t");
      const auto pr = project({{"project", project_ref}});
      const doc::NodeRef *s = pr ? (*pr)->doc.find(shot_id) : nullptr;
      if (!s || !s->node || asset.empty())
        return fail_with(Error{ErrorCode::NotFound, "G_WORLD", "The shot was taken away while its sound was made.", {}, {}});
      json edits = json::array();
      const json shot_now = *s->node;
      const std::string old = shot_now.value("sound_clip", json()).is_string() ? shot_now["sound_clip"].get<std::string>() : std::string();
      if (!old.empty() && (*pr)->doc.find(old))
        edits.push_back({{"op", "delete"}, {"clip", old}});
      edits.push_back({{"op", "add_clip"}, {"id", "$new:sound"}, {"asset", asset}, {"at", record_in}, {"gain_db", gain}, {"name", name + " sound"}});
      json edit = {{"project", project_ref}, {"ops", std::move(edits)}, {"label", "Make the sound of " + name}, {"task_id", task}};
      if (!sequence.empty())
        edit["sequence"] = sequence;
      auto placed = timeline_edit(edit);
      if (!placed)
        return fail_with(placed.error());
      const std::string sound_clip = (*placed).value("id_map", json::object()).value("$new:sound", std::string());
      json ops = json::array({set_op(shot_id, shot_now, "sound_clip", sound_clip), set_op(shot_id, shot_now, "sound", "made")});
      if (const doc::NodeRef *cn = (*pr)->doc.find(clip); cn && cn->node)
        ops.push_back(clip_gain_op(clip, *cn->node, -96.0)); // the model's own sound stays out
      auto applied = project_patch({{"project", project_ref}, {"patch", {{"ops", std::move(ops)}, {"label", "Make the sound of " + name}}}, {"task_id", task}});
      if (!applied)
        return fail_with(applied.error());
      finish_job(job, nullptr, {{"shot", shot_id}, {"clip", clip}, {"sound_clip", sound_clip}, {"path", output}, {"asset_id", asset}, {"gain_db", gain}, {"lufs", lufs}});
    };
    std::lock_guard lock(queue->mutex);
    queue->items.push_back(std::move(f));
  });
  return json{{"job_id", job->id}, {"shot", w.ref.shot}, {"clip", clip}, {"path", output}};
}

} // namespace atm::api
