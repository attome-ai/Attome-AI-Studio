// shot.render: a shot's guides drawn from its camera with atm_gpu's Raster (docs/plans/world-and-3d-workspace.md, Step 4a):
// the colour picture, the depth and a mask per placement, the pictures a first frame and a video are made from. The scene
// is laid out as the editor's Camera view lays it out (gpu::stand, gpu::shot_camera, gen::lens_fov_y), so what is seen
// there is what is drawn here.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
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
    for (int c = 0; c < 8; ++c) {
      const gpu::Vec3 corner = gpu::transform_point(d.model, {(c & 1) ? gm.bounds[1].x : gm.bounds[0].x, (c & 2) ? gm.bounds[1].y : gm.bounds[0].y,
                                                               (c & 4) ? gm.bounds[1].z : gm.bounds[0].z});
      it.top = std::max(it.top, corner.y);
      it.bottom = std::min(it.bottom, corner.y);
    }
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

  fs::path dir = pr->dir / ".attome" / "guides" / fs::path(std::u8string(ref.shot.begin(), ref.shot.end()));
  if (at > 0.0) // a point of the move: its own pictures, so the start's stay
    dir /= at >= 1.0 ? std::string("end") : "at_" + std::to_string(int(std::lround(at * 1000.0)));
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

Result<json> Engine::Impl::make_shot_frame(const ShotWork &w, const json &params, json &guides, json &ops) {
  json render_params = {{"project", w.project_ref}, {"shot", w.ref.shot}, {"scene", w.ref.scene}};
  if (params.contains("sequence"))
    render_params["sequence"] = params["sequence"];
  ATM_TRY(json drawn, shot_render(render_params));
  guides = std::move(drawn);
  const ShotWords words = shot_words(guides, w.cast);
  const std::string path = to_utf8(w.pr->dir / ".attome" / "frames" /
                                   fs::path(std::u8string(w.ref.shot.begin(), w.ref.shot.end())).concat("_" + new_id("f").substr(2, 10) + ".png"));
  json image_params = {{"prompt", (words.poses.empty() ? "" : words.poses + " ") + w.prompt + (words.plain.empty() ? "" : "\n\n" + words.plain)}, {"start_image", guides["colour"]}, {"output", path}};
  for (const char *key : {"strength", "seed"})
    if (params.contains(key))
      image_params[key] = params[key];
  if (params.contains("image_model"))
    image_params["model"] = params["image_model"];
  ATM_TRY(json made, gen_image(image_params));
  json frame = {{"path", path}, {"seed", made.value("seed", json())}, {"layout", layout_hash(w)}, {"image_model", made.value("model", std::string())}};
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
  if (params.contains("sequence"))
    render_params["sequence"] = params["sequence"];
  ATM_TRY(json guides, shot_render(render_params));
  const ShotWords words = shot_words(guides, w.cast);
  const std::string path = to_utf8(w.pr->dir / ".attome" / "frames" /
                                   fs::path(std::u8string(w.ref.shot.begin(), w.ref.shot.end())).concat("_" + new_id("f").substr(2, 10) + ".png"));
  json image_params = {{"prompt", (words.poses.empty() ? "" : words.poses + " ") + w.prompt + (words.plain.empty() ? "" : "\n\n" + words.plain)}, {"start_image", guides["colour"]}, {"output", path}};
  for (const char *key : {"strength", "seed"})
    if (params.contains(key))
      image_params[key] = params[key];
  if (params.contains("image_model"))
    image_params["model"] = params["image_model"];
  auto job = std::make_shared<Job>();
  job->id = new_id("job");
  job->kind = "shot.frame";
  job->output = path;
  job->units_total.store(1);
  job->detail = "Making the first frame of " + w.shot.value("name", w.ref.shot);
  jobs[job->id] = job;
  const std::string layout = layout_hash(w), project_ref = w.project_ref, shot_id = w.ref.shot, name = w.shot.value("name", w.ref.shot);
  const std::string new_prompt = w.prompt != w.shot.value("prompt", std::string()) ? w.prompt : std::string();
  job->thread = std::thread([this, job, image_params, path, layout, project_ref, shot_id, name, new_prompt, queue = finished] {
    prof::set_thread_name("atm-shot-frame");
    auto made = gen_image(image_params);
    if (!made)
      return finish_job(job, &made.error());
    const json frame = {{"path", path}, {"seed", made->value("seed", json())}, {"layout", layout}, {"image_model", made->value("model", std::string())}};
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
                     !params.contains("strength") && !params.contains("image_model") &&
                     fs::exists(to_path(kept.value("path", std::string())), ec);
  json guides, ops = prompt_ops(w), frame;
  if (reuse) {
    json render_params = {{"project", w.project_ref}, {"shot", w.ref.shot}, {"scene", w.ref.scene}};
    if (params.contains("sequence"))
      render_params["sequence"] = params["sequence"];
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
    if (params.contains("sequence"))
      render_params["sequence"] = params["sequence"];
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
      json image_params = {{"prompt", (end_words.poses.empty() ? "" : end_words.poses + " ") + w.prompt + (end_words.plain.empty() ? "" : "\n\n" + end_words.plain)},
                           {"start_image", end_guides["colour"]}, {"output", path}};
      if (frame.value("seed", json()).is_number_integer())
        image_params["seed"] = frame["seed"];
      for (const char *key : {"strength"})
        if (params.contains(key))
          image_params[key] = params[key];
      if (params.contains("image_model"))
        image_params["model"] = params["image_model"];
      ATM_TRY(json made, gen_image(image_params));
      end_frame = {{"path", path}, {"seed", made.value("seed", json())}, {"layout", layout}, {"image_model", made.value("model", std::string())}};
      ops.push_back(set_op(w.ref.shot, w.shot, "end_frame", end_frame));
    }
  }
  const std::string last = end_frame.is_object() ? end_frame.value("path", std::string()) : std::string();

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
    json image;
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
      if (params.contains("sequence"))
        render_params["sequence"] = params["sequence"];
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
      f.image = {{"prompt", (words.poses.empty() ? "" : words.poses + " ") + w.prompt + (words.plain.empty() ? "" : "\n\n" + words.plain)},
                 {"start_image", guides["colour"]}, {"output", f.path}};
      if (params.contains("seed"))
        f.image["seed"] = params["seed"];
      else if (end && start_ok && kept.value("seed", json()).is_number_integer())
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
  for (const char *key : {"seconds", "megapixels", "seed", "sequence", "settings", "end_frame", "move_words"})
    if (params.contains(key))
      shot_params[key] = params[key];
  shot_params["model"] = model;
  const std::string project_ref = to_utf8(pr->dir), scene_name = scene.value("name", scene_id);
  job->thread = std::thread([this, job, frames, order, scene_id, scene_name, project_ref, shot_params, task, cuts, queue = finished]() mutable {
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
      auto image = gen_image(frames[i].image);
      if (!image)
        return finish_job(job, &image.error());
      made[i] = {{"path", frames[i].path}, {"seed", image->value("seed", json())}, {"layout", frames[i].layout}, {"image_model", image->value("model", std::string())}};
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
