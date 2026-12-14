// shot.render: a shot's guides drawn from its camera with atm_gpu's Raster (docs/plans/world-and-3d-workspace.md, Step 4a):
// the colour picture, the depth and a mask per placement, the pictures a first frame and a video are made from. The scene
// is laid out as the editor's Camera view lays it out (gpu::stand, gpu::shot_camera, gen::lens_fov_y), so what is seen
// there is what is drawn here.
#include <algorithm>
#include <cmath>

#include "atm/base/hash.hpp"
#include "atm/base/id.hpp"
#include "atm/gen/cast.hpp"
#include "atm/gen/models.hpp"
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
    std::string id, entry, name, path, kind;
    bool placement = false, up_z = false;
    float top = 0.0f, bottom = 0.0f; // world heights of the drawn model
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
    it.kind = entry.value("kind", std::string("character"));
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
      gm.colour = {to_display(loaded->color[0]), to_display(loaded->color[1]), to_display(loaded->color[2]), 1.0f};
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
  // A mask per placement, where it is in the frame, and that in words for the prompt.
  const gpu::Mat4 view_projection = view.projection * view.view;
  const auto screen_y = [&](gpu::Vec3 p) { return (gpu::transform_point(view_projection, p).y + 1.0f) * 0.5f; };
  json placements = json::array();
  std::string framing;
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
        words += ", " + figure_words(screen_y({it.at.x, it.top, it.at.z}), screen_y({it.at.x, it.bottom, it.at.z}));
        if (const std::string f = facing_words(eye, it.at, it.turn); !f.empty())
          words += ", " + f;
      }
      words += ".";
      one["framing"] = words;
      framing += (framing.empty() ? "" : " ") + words;
    }
    placements.push_back(std::move(one));
  }
  for (const json &p : not_drawn)
    placements.push_back(json{{"placement", p["placement"]}, {"entry", p["entry"]}, {"name", p["name"]}, {"in_frame", false}, {"not_drawn", p["why"]}});
  json result = {{"shot", ref.shot}, {"scene", ref.scene}, {"name", shot.value("name", std::string())}, {"width", width}, {"height", height},
                 {"framing", framing},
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

  // shot.generate {project, shot, scene?, prompt?, model?, image_model?, strength?, seconds?, megapixels?, seed?, run?}
Result<json> Engine::Impl::shot_generate(const json &params) {
  ATM_PROFILE_SCOPE("api.shot_generate");
  ATM_TRY(Project *pr, project(params));
  const std::string project_ref = to_utf8(pr->dir);
  const std::string who = params.value("shot", std::string());
  bool ambiguous = false;
  const gen::ShotRef ref = gen::find_shot(object_at(pr->doc.root(), "scenes"), who, params.value("scene", std::string()), &ambiguous);
  if (ambiguous)
    return fail(ErrorCode::InvalidArgument, "G_WORLD", "Several shots are named \"" + who + "\".", {}, "Give the shot's sht_ ID, or the scene it is in.");
  if (ref.shot.empty())
    return fail(ErrorCode::UnknownId, "G_WORLD", "\"" + who + "\" is not a shot.", {}, "See the shots with shot.list, or make one with shot.create.");
  // Copies: the project changes under us below.
  const json scene = object_at(pr->doc.root(), "scenes")[ref.scene];
  const json shot = object_at(scene, "shots")[ref.shot];
  const json cast = object_at(pr->doc.root(), "cast");
  std::string prompt = shot.value("prompt", std::string());
  if (params.contains("prompt")) {
    if (!params["prompt"].is_string())
      return bad_param("prompt", "must be a text: what happens in the shot");
    prompt = params["prompt"].get<std::string>();
  }
  if (prompt.empty())
    return bad_param("prompt", "is needed: what happens in the shot (give it here, or keep it on the shot with shot.update)");
  std::string model = params.value("model", std::string());
  if (model.empty())
    model = shot_video_model();
  if (model.empty())
    return fail(ErrorCode::ModelMissing, "E_MODEL_FILE", "No video model that starts from a picture is ready on this computer.", {},
                "gen.models lists them; MiniMax H3 Singularity also takes the cast's pictures (models.fetch, ask the user first).");
  const gen::ModelDecl *decl = gen::find_model(model);
  if (!decl || !decl->takes("start_image"))
    return bad_param("model", "must be a video model that starts from a picture (gen.models: accepts start_image)");

  // 1. The guides, from the shot's camera.
  json render_params = {{"project", project_ref}, {"shot", ref.shot}, {"scene", ref.scene}};
  if (params.contains("sequence"))
    render_params["sequence"] = params["sequence"];
  ATM_TRY(json guides, shot_render(render_params));

  // 2. The first frame: the colour guide drawn again as a picture, with the words of the shot, where each one is and how
  // they look. In the clip's prompt the names are {Name}, which the clip expands from the cast (and follows its changes).
  std::string where_plain, where_cast;
  std::vector<std::string> characters;
  for (const json &p : guides["placements"]) {
    if (!p.value("in_frame", false) || !p.contains("framing"))
      continue;
    const std::string name = p.value("name", std::string()), words = p.value("framing", std::string());
    std::string described = name;
    gen::cast_text(cast, name, described);
    const std::string rest = words.substr(std::min(words.size(), name.size()));
    where_plain += std::string(where_plain.empty() ? "" : " ") + described + rest;
    where_cast += std::string(where_cast.empty() ? "" : " ") + "{" + name + "}" + rest;
    const std::string id = p.value("entry", std::string());
    if (cast.contains(id) && !gen::cast_references(cast[id]).empty() && std::find(characters.begin(), characters.end(), id) == characters.end())
      characters.push_back(id);
  }
  const std::string frame = to_utf8(pr->dir / ".attome" / "frames" / fs::path(std::u8string(ref.shot.begin(), ref.shot.end())).concat("_" + new_id("f").substr(2, 10) + ".png"));
  json image_params = {{"prompt", prompt + (where_plain.empty() ? "" : "\n\n" + where_plain)}, {"start_image", guides["colour"]}, {"output", frame}};
  for (const char *key : {"strength", "seed"})
    if (params.contains(key))
      image_params[key] = params[key];
  if (params.contains("image_model"))
    image_params["model"] = params["image_model"];
  ATM_TRY(json first, gen_image(image_params));

  // 3. The clip: made the first time, then the same clip with the new first frame and words, run again (another Take).
  const std::string clip_prompt = prompt + (where_cast.empty() ? "" : "\n\n" + where_cast);
  const json link = {{"id", ref.shot}, {"layout", blake3_hex(gen::shot_layout(scene, shot, cast))}};
  std::string clip = shot.value("clip", json()).is_string() ? shot["clip"].get<std::string>() : std::string();
  const doc::NodeRef *existing = clip.empty() ? nullptr : pr->doc.find(clip);
  if (existing && existing->node->value("media_ref", json::object()).value("type", std::string()) != "workflow")
    existing = nullptr;
  json answer = {{"shot", ref.shot}, {"first_frame", frame}, {"framing", guides.value("framing", std::string())}, {"model", model},
                 {"image_model", first.value("model", std::string())}, {"guides", guides}};
  if (!existing) {
    json create = {{"project", project_ref}, {"prompt", clip_prompt}, {"model", model}, {"start_image", frame}, {"name", shot.value("name", ref.shot)},
                   {"shot_link", link}, {"label", "Generate the shot " + shot.value("name", ref.shot)}};
    for (const char *key : {"seconds", "megapixels", "seed", "sequence", "settings"})
      if (params.contains(key))
        create[key] = params[key];
    if (!characters.empty() && decl->takes("references"))
      create["characters"] = characters;
    json ops = json::array({{{"op", shot.contains("clip") ? "replace" : "add"}, {"path", ref.shot + "/clip"}, {"value", "$new:clip"}}});
    if (params.contains("prompt") && prompt != shot.value("prompt", std::string()))
      ops.push_back({{"op", shot.contains("prompt") ? "replace" : "add"}, {"path", ref.shot + "/prompt"}, {"value", prompt}});
    create["extra_ops"] = std::move(ops);
    ATM_TRY(json made, gen_create_clip(create));
    clip = made.value("clip", std::string());
    answer["made"] = made;
  } else {
    const json media = existing->node->value("media_ref", json::object());
    const json inputs = media.value("inputs", json::object());
    json ops = json::array({{{"op", inputs.contains("start_image") ? "replace" : "add"}, {"path", clip + "/media_ref/inputs/start_image"}, {"value", frame}},
                            {{"op", inputs.contains("prompt") ? "replace" : "add"}, {"path", clip + "/media_ref/inputs/prompt"}, {"value", clip_prompt}},
                            {{"op", media.contains("shot") ? "replace" : "add"}, {"path", clip + "/media_ref/shot"}, {"value", link}}});
    if (params.contains("seed") && inputs.contains("seed"))
      ops.push_back({{"op", "replace"}, {"path", clip + "/media_ref/inputs/seed"}, {"value", params["seed"]}});
    if (params.contains("prompt") && prompt != shot.value("prompt", std::string()))
      ops.push_back({{"op", shot.contains("prompt") ? "replace" : "add"}, {"path", ref.shot + "/prompt"}, {"value", prompt}});
    ATM_CHECK(project_patch({{"project", project_ref}, {"patch", {{"ops", std::move(ops)}, {"label", "Generate the shot " + shot.value("name", ref.shot) + " again"}}}}));
  }
  answer["clip"] = clip;

  // 4. Made: a job (jobs.get follows it); the finished clip gets a Take and selects it, the earlier ones stay.
  if (params.value("run", true)) {
    ATM_TRY(json job, gen_run({{"project", project_ref}, {"scope", "selected"}, {"clips", json::array({clip})}}));
    if (job.contains("job_id")) // as every Tool that starts a job answers (attome call waits for it)
      answer["job_id"] = job["job_id"];
    answer["job"] = job;
  }
  return answer;
}

} // namespace atm::api
