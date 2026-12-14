// shot.render: a shot's guides drawn from its camera with atm_gpu's Raster (docs/plans/world-and-3d-workspace.md, Step 4a):
// the colour picture, the depth and a mask per placement, the pictures a first frame and a video are made from. The scene
// is laid out as the editor's Camera view lays it out (gpu::stand, gpu::shot_camera, gen::lens_fov_y), so what is seen
// there is what is drawn here.
#include <algorithm>
#include <cmath>

#include "atm/gen/cast.hpp"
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

} // namespace

  // shot.render {project, shot, scene?, sequence?, width?, height?}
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

  // What stands in the scene: the set, then each placement; an entry with no 3D model is listed as not drawn.
  struct Item {
    std::string id, entry, name, path;
    bool placement = false, up_z = false;
    gpu::Vec3 at;
    float turn = 0.0f, scale = 1.0f;
  };
  std::vector<Item> items;
  json not_drawn = json::array();
  const auto item_of = [&](const std::string &id, const std::string &chr, bool placement) -> bool {
    const json &entry = object_at(cast, chr.c_str());
    const std::string rel = gen::cast_model(entry);
    if (rel.empty())
      return false;
    const fs::path raw = to_path(rel);
    Item it;
    it.id = id;
    it.entry = chr;
    it.name = entry.value("name", chr);
    it.path = to_utf8(raw.is_absolute() ? raw : pr->dir / raw);
    it.placement = placement;
    const json model = entry.value("model", json::object());
    it.up_z = model.value("up", std::string("y")) == "z";
    it.scale = model.value("scale", 1.0f);
    items.push_back(std::move(it));
    return true;
  };
  if (scene.value("set", json()).is_string())
    item_of("set", scene["set"].get<std::string>(), false);
  for (auto p = object_at(scene, "placements").begin(); p != object_at(scene, "placements").end(); ++p) {
    const std::string chr = p->value("entry", std::string());
    if (!item_of(p.key(), chr, true)) {
      not_drawn.push_back({{"placement", p.key()}, {"entry", chr}, {"name", object_at(cast, chr.c_str()).value("name", chr)}, {"why", "no 3D model"}});
      continue;
    }
    items.back().at = point_of(p->value("position", json()), {0.0f, 0.0f, 0.0f});
    items.back().turn = float(p->value("turn", 0.0) * 3.14159265358979 / 180.0);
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
  std::vector<const Item *> drawn; // drawn[i] has the ID i + 1
  for (const Item &it : items) {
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
      gm.colour = {to_display(loaded->color[0]), to_display(loaded->color[1]), to_display(loaded->color[2]), 1.0f};
      ATM_CHECK(raster->set_mesh(gm.key, loaded->mesh));
    }
    gpu::DrawItem d;
    d.mesh = gm.key;
    d.model = gpu::stand(gm.bounds, it.up_z, it.at, it.turn, it.scale);
    d.color = gm.colour;
    d.id = uint32_t(drawn.size() + 1);
    draw.push_back(d);
    drawn.push_back(&it);
  }

  // The camera, as the Camera view has it.
  const json camera = shot.value("camera", json::object());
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

  const fs::path dir = pr->dir / ".attome" / "guides" / fs::path(std::u8string(ref.shot.begin(), ref.shot.end()));
  ATM_CHECK(storage::make_dirs(dir));
  const size_t n = size_t(width) * size_t(height);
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
  // A mask per placement, and where it is in the frame.
  json placements = json::array();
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
    }
    placements.push_back(std::move(one));
  }
  for (const json &p : not_drawn)
    placements.push_back(json{{"placement", p["placement"]}, {"entry", p["entry"]}, {"name", p["name"]}, {"in_frame", false}, {"not_drawn", p["why"]}});
  json result = {{"shot", ref.shot}, {"scene", ref.scene}, {"name", shot.value("name", std::string())}, {"width", width}, {"height", height},
                 {"lens_mm", lens}, {"colour", to_utf8(dir / "colour.png")}, {"depth", to_utf8(dir / "depth.png")}, {"placements", std::move(placements)}};
  if (!problems.empty())
    result["problems"] = std::move(problems);
  return result;
}

} // namespace atm::api
