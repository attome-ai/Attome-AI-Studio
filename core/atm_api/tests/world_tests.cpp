// The World of a project: scenes that place the cast (scene.*), shots that are cameras on a scene (shot.*), their rules, and
// what happens to them when an entry of the cast is taken away.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <chrono>
#include <map>
#include <cstdlib>
#include <thread>

#include "atm/api/engine.hpp"
#include "atm/api/gen_mock.hpp"
#include "atm/media/media.hpp"
#include "atm/base/id.hpp"
#include "atm/base/rational.hpp"
#include "atm/gen/stand_in.hpp"
#include "atm/gen/world.hpp"
#include "atm/gpu/raster.hpp"

using atm::api::Engine;
using atm::api::json;
namespace fs = std::filesystem;

namespace {

json ok(Engine &e, const char *tool, json params) {
  auto r = e.call(tool, params);
  INFO(tool << ": " << (r ? "" : r.error().message));
  REQUIRE(r);
  return *r;
}

atm::Error err(Engine &e, const char *tool, json params) {
  auto r = e.call(tool, params);
  REQUIRE_FALSE(r);
  return r.error();
}

// A project with a cast of three: Mio (a character), the Harbour (a location) and a Chair (a prop).
struct World {
  fs::path dir = fs::temp_directory_path() / atm::new_id("attome-world");
  std::unique_ptr<Engine> engine;
  std::string project;

  World() {
    fs::create_directories(dir);
    project = (dir / "Film.attome").string();
    atm::api::EngineConfig cfg;
    cfg.models_dir = (dir / "models").string();
    engine = std::make_unique<Engine>(cfg);
    ok(*engine, "project.create", {{"path", project}, {"rate", "24"}});
    call("character.create", {{"name", "Mio"}});
    call("character.create", {{"name", "Harbour"}, {"kind", "location"}});
    call("character.create", {{"name", "Chair"}, {"kind", "prop"}});
  }
  ~World() {
    engine.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  json call(const char *tool, json params) {
    params["project"] = project;
    return ok(*engine, tool, std::move(params));
  }
  atm::Error fails(const char *tool, json params) {
    params["project"] = project;
    return err(*engine, tool, std::move(params));
  }
  void undo() { ok(*engine, "project.undo", {{"project", project}}); }
};

const json *placement_of(const json &scene, const std::string &name) {
  for (const json &p : scene["placements"])
    if (p["name"] == name)
      return &p;
  return nullptr;
}

} // namespace

TEST_CASE("world: a scene places the cast in a set, and is changed and removed in single edits", "[world]") {
  World w;
  CHECK(w.call("scene.list", json::object())["scenes"].empty());

  const json made = w.call("scene.create", {{"name", "Harbour at night"},
                                            {"set", "harbour"},
                                            {"place", json::array({"Mio", {{"entry", "Chair"}, {"position", {1.0, 0.0, 2.0}}, {"turn", 90}}, "Chair"})}});
  const std::string scene = made["id"];
  CHECK(scene.rfind("scn_", 0) == 0);
  CHECK(made["set"]["name"] == "Harbour");
  REQUIRE(made["placements"].size() == 3);
  // Without a position an entry stands in a row along x, 1 m apart around the middle: Mio first (-1), the second chair last (+1).
  const json *mio = placement_of(made, "Mio");
  REQUIRE(mio);
  CHECK((*mio)["position"] == json::array({-1.0, 0.0, 0.0}));
  CHECK((*mio)["kind"] == "character");
  int chairs = 0;
  for (const json &p : made["placements"])
    if (p["name"] == "Chair") {
      ++chairs;
      CHECK((p["position"] == json::array({1.0, 0.0, 2.0}) ? p["turn"] == 90 : p["position"] == json::array({1.0, 0.0, 0.0})));
    }
  CHECK(chairs == 2); // one prop placed twice

  // Refused: a set that is not a location, an entry not in the cast, a position that is not three numbers, a name twice.
  CHECK(w.fails("scene.create", {{"name", "Two"}, {"set", "Mio"}}).rule == "G_WORLD");
  CHECK(w.fails("scene.create", {{"name", "Two"}, {"place", json::array({"Nobody"})}}).rule == "G_WORLD");
  CHECK(w.fails("scene.create", {{"name", "Two"}, {"place", json::array({{{"entry", "Mio"}, {"position", {1, 2}}}})}}).rule == "E_PARAM");
  CHECK(w.fails("scene.create", {{"name", "HARBOUR AT NIGHT"}}).rule == "G_WORLD");
  CHECK(w.call("scene.list", json::object())["scenes"].size() == 1);

  // Moving Mio and taking both chairs out is one edit, so one Undo brings all of it back.
  const json moved = w.call("scene.update", {{"scene", "Harbour at night"},
                                             {"move", json::array({{{"placement", (*mio)["id"]}, {"position", {0.5, 0.0, 1.0}}, {"turn", -45}}})},
                                             {"unplace", json::array({"Chair"})}});
  REQUIRE(moved["placements"].size() == 1);
  CHECK(moved["placements"][0]["position"] == json::array({0.5, 0.0, 1.0}));
  CHECK(moved["placements"][0]["turn"] == -45);
  w.undo();
  const json back = w.call("scene.get", {{"scene", scene}});
  CHECK(back["placements"].size() == 3);
  CHECK((*placement_of(back, "Mio"))["position"] == json::array({-1.0, 0.0, 0.0}));

  CHECK(w.fails("scene.update", {{"scene", scene}, {"move", json::array({{{"placement", "plc_nothing"}}})}}).rule == "G_WORLD");
  CHECK(w.fails("scene.update", {{"scene", scene}}).rule == "G_WORLD"); // nothing to change
  CHECK(w.call("scene.update", {{"scene", scene}, {"set", nullptr}, {"name", "Harbour, dawn"}})["set"].is_null());
  CHECK(w.call("scene.get", {{"scene", "harbour, dawn"}})["id"] == scene);

  // Scenes keep the order they were made in.
  w.call("scene.create", {{"name", "Loft"}});
  const json scenes = w.call("scene.list", json::object())["scenes"];
  REQUIRE(scenes.size() == 2);
  CHECK(scenes[0]["id"] == scene);
  CHECK(scenes[1]["name"] == "Loft");

  CHECK(w.call("scene.delete", {{"scene", "Loft"}})["name"] == "Loft");
  CHECK(w.call("scene.list", json::object())["scenes"].size() == 1);
  w.undo();
  CHECK(w.call("scene.list", json::object())["scenes"].size() == 2);
  CHECK(w.fails("scene.get", {{"scene", "Nowhere"}}).rule == "G_WORLD");
}

TEST_CASE("world: shots are cameras on a scene, in order, with a default camera and a lens", "[world]") {
  World w;
  const std::string scene = w.call("scene.create", {{"name", "Harbour at night"}, {"place", json::array({"Mio"})}})["id"];

  const json first = w.call("shot.create", {{"scene", scene}});
  CHECK(first["name"] == "Shot 1");
  CHECK(first["id"].get<std::string>().rfind("sht_", 0) == 0);
  CHECK(first["camera"] == atm::gen::default_camera());
  const json close = w.call("shot.create", {{"scene", "harbour at night"}, {"name", "Close"}, {"camera", {{"position", {0.0, 1.5, 2.0}}, {"lens_mm", 85}}}});
  CHECK(close["camera"]["position"] == json::array({0.0, 1.5, 2.0}));
  CHECK(close["camera"]["target"] == atm::gen::default_camera()["target"]); // what is not given is the default
  CHECK(close["camera"]["lens_mm"] == 85);
  CHECK(w.call("shot.create", {{"scene", scene}})["name"] == "Shot 3");

  json shots = w.call("shot.list", json::object())["shots"];
  REQUIRE(shots.size() == 3);
  CHECK(shots[1]["name"] == "Close");
  CHECK(shots[1]["scene"] == scene);
  CHECK(w.call("scene.get", {{"scene", scene}})["shots"].size() == 3);

  // Refused: a lens out of range, a camera looking at its own place, a name twice in one scene, a scene that is not there.
  CHECK(w.fails("shot.create", {{"scene", scene}, {"camera", {{"lens_mm", 2}}}}).rule == "E_PARAM");
  CHECK(w.fails("shot.create", {{"scene", scene}, {"camera", {{"position", {0, 1, 0}}, {"target", {0, 1, 0}}}}}).rule == "G_WORLD");
  CHECK(w.fails("shot.create", {{"scene", scene}, {"name", "close"}}).rule == "G_WORLD");
  CHECK(w.fails("shot.create", {{"scene", "Nowhere"}}).rule == "G_WORLD");

  // A camera change lays the parts given over the camera there is.
  const json changed = w.call("shot.update", {{"shot", "Close"}, {"camera", {{"lens_mm", 50}}}});
  CHECK(changed["camera"]["lens_mm"] == 50);
  CHECK(changed["camera"]["position"] == json::array({0.0, 1.5, 2.0}));
  CHECK(w.call("shot.update", {{"shot", close["id"]}, {"name", "Close on Mio"}})["name"] == "Close on Mio");
  CHECK(w.call("shot.get", {{"shot", "close on mio"}})["camera"]["lens_mm"] == 50);

  // A shot taken out comes back in its place with Undo.
  w.call("shot.delete", {{"shot", "Close on Mio"}});
  CHECK(w.call("shot.list", {{"scene", scene}})["shots"].size() == 2);
  w.undo();
  shots = w.call("shot.list", {{"scene", scene}})["shots"];
  REQUIRE(shots.size() == 3);
  CHECK(shots[1]["name"] == "Close on Mio");

  // A name two scenes use needs the scene, or the ID.
  const std::string loft = w.call("scene.create", {{"name", "Loft"}})["id"];
  w.call("shot.create", {{"scene", loft}, {"name", "Shot 1"}});
  CHECK(w.fails("shot.get", {{"shot", "Shot 1"}}).rule == "G_WORLD");
  CHECK(w.call("shot.get", {{"shot", "Shot 1"}, {"scene", "Loft"}})["scene"] == loft);
  CHECK(w.call("shot.list", {{"scene", "Loft"}})["shots"].size() == 1);
  CHECK(w.call("shot.list", json::object())["shots"].size() == 4);

  // Taking the scene away takes its shots with it.
  w.call("scene.delete", {{"scene", "Harbour at night"}});
  CHECK(w.call("shot.list", json::object())["shots"].size() == 1);
}

TEST_CASE("world: an entry taken out of the cast leaves the scenes in the same edit, and Undo puts it back", "[world][cast]") {
  World w;
  const std::string scene =
      w.call("scene.create", {{"name", "Harbour at night"}, {"set", "Harbour"}, {"place", json::array({"Mio", "Chair", "Mio"})}})["id"];
  w.call("character.delete", {{"character", "Mio"}});
  json now = w.call("scene.get", {{"scene", scene}});
  CHECK(now["placements"].size() == 1);
  CHECK(now["placements"][0]["name"] == "Chair");
  w.call("character.delete", {{"character", "Harbour"}});
  CHECK(w.call("scene.get", {{"scene", scene}})["set"].is_null());

  w.undo();
  w.undo();
  now = w.call("scene.get", {{"scene", scene}});
  CHECK(now["placements"].size() == 3);
  CHECK(now["set"]["name"] == "Harbour");
}

TEST_CASE("world: what is written wrongly by hand is refused when the project is edited", "[world]") {
  World w;
  const json made = w.call("scene.create", {{"name", "Harbour at night"}, {"place", json::array({"Mio"})}});
  const std::string scene = made["id"], placement = made["placements"][0]["id"], mio = made["placements"][0]["entry"];
  const std::string shot = w.call("shot.create", {{"scene", scene}})["id"];
  const auto patch = [&](json ops) { return err(*w.engine, "project.patch", {{"project", w.project}, {"patch", {{"ops", std::move(ops)}}}}).rule; };

  CHECK(patch(json::array({{{"op", "add"}, {"path", scene + "/placements/$new:p"}, {"value", {{"entry", "chr_nobody"}}}}})) == "G_WORLD");
  CHECK(patch(json::array({{{"op", "replace"}, {"path", placement + "/position"}, {"value", "here"}}})) == "G_WORLD");
  CHECK(patch(json::array({{{"op", "replace"}, {"path", placement + "/turn"}, {"value", "left"}}})) == "G_WORLD");
  CHECK(patch(json::array({{{"op", "add"}, {"path", placement + "/pose"}, {"value", "dancing"}}})) == "G_WORLD");
  CHECK(patch(json::array({{{"op", "add"}, {"path", mio + "/stand_in"}, {"value", {{"height_m", 9}}}}})) == "G_CAST");
  CHECK(patch(json::array({{{"op", "add"}, {"path", mio + "/stand_in"}, {"value", {{"colours", {{"top", "red"}}}}}}})) == "G_CAST");
  CHECK(patch(json::array({{{"op", "replace"}, {"path", scene + "/name"}, {"value", ""}}})) == "G_WORLD");
  CHECK(patch(json::array({{{"op", "add"}, {"path", scene + "/set"}, {"value", mio}}})) == "G_WORLD"); // a character is no set
  CHECK(patch(json::array({{{"op", "replace"}, {"path", shot + "/camera/lens_mm"}, {"value", 9000}}})) == "G_WORLD");
  CHECK(patch(json::array({{{"op", "remove"}, {"path", shot + "/camera"}}})) == "G_WORLD");
  // Taking an entry out of the cast by hand, while it still stands in a scene, is refused (character.delete takes both).
  CHECK(patch(json::array({{{"op", "remove"}, {"path", mio}}})) == "G_WORLD");

  // The rules on their own.
  std::vector<atm::gen::Problem> found;
  atm::gen::check_world(json{{"scn_x", {{"name", "A"}, {"shots", {{"sht_a", {{"name", "One"}, {"camera", {{"position", {0, 1, 2}}, {"target", {0, 1, 2}}}}}},
                                                                    {"sht_b", {{"name", "one"}, {"camera", atm::gen::default_camera()}}}}}}},
                             {"scn_y", {{"name", "a"}}}},
                        json::object(), found);
  REQUIRE(found.size() == 3); // the camera on its own target, two shots named One, two scenes named A
  for (const auto &p : found)
    CHECK(p.rule == "G_WORLD");
}

namespace {

fs::path u8path(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }

// A box standing on the ground (w x h x d metres, its bottom middle at the origin) as a .glb, of one colour.
void write_box_glb(const fs::path &path, float w, float h, float d) {
  std::vector<float> pos;
  for (int i = 0; i < 8; ++i)
    pos.insert(pos.end(), {(i & 1) ? w / 2 : -w / 2, (i & 2) ? h : 0.0f, (i & 4) ? d / 2 : -d / 2});
  const uint16_t faces[6][4] = {{0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3}};
  std::vector<uint16_t> idx;
  for (const auto &f : faces)
    idx.insert(idx.end(), {f[0], f[1], f[2], f[0], f[2], f[3]});
  std::string bin(96 + 72, '\0');
  std::memcpy(bin.data(), pos.data(), 96);
  std::memcpy(bin.data() + 96, idx.data(), 72);
  std::string js = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
    "materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.6,0.1,0.1,1]}}],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],"buffers":[{"byteLength":168}],
    "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":96},{"buffer":0,"byteOffset":96,"byteLength":72}],
    "accessors":[{"bufferView":0,"componentType":5126,"count":8,"type":"VEC3","min":[-1,0,-1],"max":[1,2,1]},
                 {"bufferView":1,"componentType":5123,"count":36,"type":"SCALAR"}]})";
  while (js.size() % 4)
    js += ' ';
  std::string out = "glTF";
  const auto u32 = [&](uint32_t v) {
    for (int i = 0; i < 4; ++i)
      out.push_back(char(v >> (8 * i)));
  };
  u32(2);
  u32(uint32_t(12 + 8 + js.size() + 8 + bin.size()));
  u32(uint32_t(js.size()));
  u32(0x4E4F534A);
  out += js;
  u32(uint32_t(bin.size()));
  u32(0x004E4942);
  out += bin;
  std::ofstream(path, std::ios::binary).write(out.data(), std::streamsize(out.size()));
}

} // namespace

TEST_CASE("world: shot.render draws a shot's guides from its camera, with a mask and a place in the frame for each placement", "[world][gpu]") {
  World w;
  write_box_glb(w.dir / "mio.glb", 0.5f, 1.7f, 0.3f);
  w.call("character.update", {{"character", "Mio"}, {"model", (w.dir / "mio.glb").string()}});
  w.call("character.update", {{"character", "Chair"}, {"model", (w.dir / "mio.glb").string()}});
  w.call("scene.create", {{"name", "Pier"},
                          {"place", json::array({{{"entry", "Mio"}, {"position", {0, 0, 0}}},
                                                 {{"entry", "Chair"}, {"position", {60, 0, 0}}},
                                                 {{"entry", "Harbour"}}})}});
  w.call("shot.create", {{"scene", "Pier"}, {"name", "Wide"}});
  auto r = w.engine->call("shot.render", {{"project", w.project}, {"shot", "Wide"}, {"width", 320}, {"height", 180}});
  if (!r && r.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << r.error().message);
    return;
  }
  INFO((r ? r->dump() : r.error().message));
  REQUIRE(r);
  CHECK((*r)["width"] == 320);
  CHECK(fs::is_regular_file(u8path((*r)["colour"].get<std::string>())));
  CHECK(fs::is_regular_file(u8path((*r)["depth"].get<std::string>())));
  const json *mio = nullptr, *chair = nullptr, *harbour = nullptr;
  for (const json &p : (*r)["placements"])
    (p["name"] == "Mio" ? mio : p["name"] == "Chair" ? chair : harbour) = &p;
  REQUIRE(mio);
  REQUIRE(chair);
  REQUIRE(harbour);
  // Mio stands where the camera looks (the default camera: 6 m in front, looking at the middle): in the middle of the frame,
  // whole, about 6 m away.
  CHECK((*mio)["in_frame"] == true);
  CHECK((*mio)["cut_by_edge"] == false);
  const json box = (*mio)["box"];
  CHECK(std::abs((box[0].get<double>() + box[2].get<double>()) / 2 - 0.5) < 0.02);
  CHECK((*mio)["covers"].get<double>() > 0.01);
  CHECK(std::abs((*mio)["distance_m"].get<double>() - 5.85) < 0.3);
  CHECK(fs::is_regular_file(u8path((*mio)["mask"].get<std::string>())));
  CHECK((*chair)["in_frame"] == false); // 60 m to the side
  CHECK_FALSE(harbour->contains("not_drawn")); // a place without a model is drawn by its stand-in (Step 7)
  CHECK((*harbour)["in_frame"] == true);
  // A longer lens: Mio covers more of the frame.
  w.call("shot.update", {{"shot", "Wide"}, {"camera", {{"lens_mm", 85}}}});
  const json tele = w.call("shot.render", {{"shot", "Wide"}, {"width", 320}, {"height", 180}});
  for (const json &p : tele["placements"])
    if (p["name"] == "Mio")
      CHECK(p["covers"].get<double>() > (*mio)["covers"].get<double>() * 4.0);
  CHECK(w.fails("shot.render", {{"shot", "Nope"}}).code == atm::ErrorCode::UnknownId);
}

TEST_CASE("world: shot.render says in words where each person is in the frame and which way they face", "[world][gpu]") {
  World w;
  write_box_glb(w.dir / "mio.glb", 0.5f, 1.7f, 0.3f);
  w.call("character.update", {{"character", "Mio"}, {"model", (w.dir / "mio.glb").string()}});
  // The default camera stands 6 m in front (+z) and looks at the middle: one Mio on the left facing it, one in the middle
  // turned to +x (the right of the frame), one on the right with her back to it.
  w.call("scene.create", {{"name", "Pier"},
                          {"place", json::array({{{"entry", "Mio"}, {"position", {-1.5, 0, 0}}, {"turn", 0}},
                                                 {{"entry", "Mio"}, {"position", {0, 0, 0}}, {"turn", 90}},
                                                 {{"entry", "Mio"}, {"position", {1.5, 0, 0}}, {"turn", 180}}})}});
  w.call("shot.create", {{"scene", "Pier"}, {"name", "Wide"}});
  auto r = w.engine->call("shot.render", {{"project", w.project}, {"shot", "Wide"}, {"width", 320}, {"height", 180}});
  if (!r && r.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << r.error().message);
    return;
  }
  REQUIRE(r);
  INFO(r->dump(2));
  std::vector<std::string> words;
  for (const json &p : (*r)["placements"])
    words.push_back(p.value("framing", std::string()));
  REQUIRE(words.size() == 3);
  std::sort(words.begin(), words.end(), [](const std::string &a, const std::string &b) { return a.find("left") < b.find("left"); });
  const auto has = [&](const std::string &needle) { return std::any_of(words.begin(), words.end(), [&](const std::string &s) { return s.find(needle) != std::string::npos; }); };
  CHECK(has("Mio is on the left of the frame, seen full figure, head to feet, facing the camera."));
  CHECK(has("Mio is in the middle of the frame, seen full figure, head to feet, in profile, facing frame right."));
  CHECK(has("Mio is on the right of the frame, seen full figure, head to feet, with the back to the camera."));
  // Closer, with a long lens: from the waist or chest up.
  w.call("shot.create", {{"scene", "Pier"}, {"name", "Close"}, {"camera", {{"position", {0, 1.5, 3}}, {"target", {0, 1.5, 0}}, {"lens_mm", 85}}}});
  const json close = w.call("shot.render", {{"shot", "Close"}, {"width", 320}, {"height", 180}});
  bool upper = false;
  for (const json &p : close["placements"])
    upper = upper || p.value("framing", std::string()).find("up") != std::string::npos;
  CHECK(upper);
  CHECK(close["framing"].get<std::string>().find("in profile") != std::string::npos);
}

TEST_CASE("world: shot.generate makes a shot's clip from a first frame, linked to the shot, and again as another Take; shot.frame and the shot's sound", "[world][gpu][gen]") {
  _putenv_s("ATTOME_MOCK_ENGINE", "1"); // gen.image under the mock engine: the start picture as it is
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-shotgen");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  write_box_glb(dir / "mio.glb", 0.5f, 1.7f, 0.3f);
  std::vector<uint8_t> grey(64 * 64 * 4, 150);
  REQUIRE(atm::media::write_png((dir / "mio_face.png").string(), grey.data(), 64, 64));
  ok(e, "character.create", {{"project", project}, {"name", "Mio"}, {"description", "a woman in a red coat"}, {"model", (dir / "mio.glb").string()},
                             {"references", json::array({(dir / "mio_face.png").string()})}});
  ok(e, "scene.create", {{"project", project}, {"name", "Pier"}, {"place", json::array({{{"entry", "Mio"}}})}});
  ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "Wide"}});
  CHECK(err(e, "shot.generate", {{"project", project}, {"shot", "Wide"}}).rule == "E_PARAM"); // no prompt yet
  auto r = e.call("shot.generate", {{"project", project}, {"shot", "Wide"}, {"prompt", "Mio waits by the water."}, {"seconds", 0.5}});
  if (!r && r.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << r.error().message);
    return;
  }
  INFO((r ? r->dump(2).substr(0, 3000) : r.error().message));
  REQUIRE(r);
  const std::string clip = (*r)["clip"];
  CHECK((*r)["model"] == atm::api::kMockModel);
  CHECK(fs::is_regular_file(u8path((*r)["first_frame"].get<std::string>())));
  const auto wait = [&](const json &started) {
    REQUIRE(started["job_id"].is_string());
    for (int i = 0; i < 3000; ++i) {
      json state = ok(e, "jobs.get", {{"job_id", started["job_id"]}});
      if (state["state"] != "running") {
        (void)ok(e, "gen.status", {{"project", project}});
        return state;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return json{{"state", "timeout"}};
  };
  CHECK(wait((*r)["job"])["state"] == "done");
  // The shot keeps its prompt and its clip; the clip its shot, its first frame and the words with {Mio} (read from the cast).
  const json shot = ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}});
  CHECK(shot["clip"] == clip);
  CHECK(shot["prompt"] == "Mio waits by the water.");
  json got = ok(e, "project.get", {{"project", project}, {"id", clip}})["object"];
  CHECK(got["name"] == "Wide");
  CHECK(got["media_ref"]["shot"]["id"] == shot["id"]);
  CHECK(got["media_ref"]["inputs"]["start_image"] == (*r)["first_frame"]);
  const std::string words = got["media_ref"]["inputs"]["prompt"];
  CHECK(words.find("Mio waits by the water.") == 0);
  CHECK(words.find("{Mio} is in the middle of the frame") != std::string::npos);
  CHECK(got["media_ref"]["workflow"].dump().find("attome.character") != std::string::npos); // her pictures as references
  CHECK(got["media_ref"]["takes"].size() == 1);
  // The model's own sound is muted (a shot without lines, sound "none").
  CHECK(shot["sound"] == "none");
  CHECK(got["audio"]["gain_db"].get<double>() <= -60.0);
  // Again with nothing changed: the same clip from the same first frame (the shot keeps it), another Take; the first one stays.
  const json kept = ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}})["frame"];
  CHECK(kept["path"] == (*r)["first_frame"]);
  const json again = ok(e, "shot.generate", {{"project", project}, {"shot", "Wide"}, {"seed", 99}});
  CHECK(again["clip"] == clip);
  CHECK(again["frame_reused"] == true);
  CHECK(again["first_frame"] == (*r)["first_frame"]);
  CHECK(wait(again["job"])["state"] == "done");
  got = ok(e, "project.get", {{"project", project}, {"id", clip}})["object"];
  CHECK(got["media_ref"]["takes"].size() == 2);
  // shot.frame: a first frame on its own, kept on the shot (one Undo), and the next shot.generate starts from it.
  const json framing = ok(e, "shot.frame", {{"project", project}, {"shot", "Wide"}, {"seed", 5}});
  CHECK(framing["framing"].get<std::string>().find("Mio") != std::string::npos);
  const json frame_job = wait(framing);
  REQUIRE(frame_job["state"] == "done");
  const json framed = frame_job["result"];
  CHECK(framed["frame"]["path"] == framing["path"]);
  CHECK(framed["frame"]["path"] != (*r)["first_frame"]);
  CHECK(fs::is_regular_file(u8path(framed["frame"]["path"].get<std::string>())));
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}})["frame"]["path"] == framed["frame"]["path"]);
  ok(e, "project.undo", {{"project", project}});
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}})["frame"]["path"] == (*r)["first_frame"]);
  ok(e, "project.redo", {{"project", project}});
  json third = ok(e, "shot.generate", {{"project", project}, {"shot", "Wide"}, {"run", false}});
  CHECK(third["frame_reused"] == true);
  CHECK(third["first_frame"] == framed["frame"]["path"]);
  got = ok(e, "project.get", {{"project", project}, {"id", clip}})["object"];
  CHECK(got["media_ref"]["inputs"]["start_image"] == framed["frame"]["path"]);
  // A changed shot (its camera, or its words) makes a new first frame; so does new_frame.
  ok(e, "shot.update", {{"project", project}, {"shot", "Wide"}, {"camera", {{"lens_mm", 50}}}});
  third = ok(e, "shot.generate", {{"project", project}, {"shot", "Wide"}, {"run", false}});
  CHECK(third["frame_reused"] == false);
  CHECK(third["first_frame"] != framed["frame"]["path"]);
  const json fourth = ok(e, "shot.generate", {{"project", project}, {"shot", "Wide"}, {"run", false}, {"new_frame", true}});
  CHECK(fourth["frame_reused"] == false);
  CHECK(fourth["first_frame"] != third["first_frame"]);
  // The shot's sound: "model" keeps the clip's own sound at once and when made again; a wrong value is refused.
  CHECK(err(e, "shot.update", {{"project", project}, {"shot", "Wide"}, {"sound", "loud"}}).rule == "E_PARAM");
  CHECK(ok(e, "shot.update", {{"project", project}, {"shot", "Wide"}, {"sound", "model"}})["sound"] == "model");
  got = ok(e, "project.get", {{"project", project}, {"id", clip}})["object"];
  CHECK(got["audio"]["gain_db"].get<double>() == 0.0);
  CHECK(ok(e, "shot.generate", {{"project", project}, {"shot", "Wide"}, {"run", false}})["sound"] == "model");
  got = ok(e, "project.get", {{"project", project}, {"id", clip}})["object"];
  CHECK(got["audio"]["gain_db"].get<double>() == 0.0);
  ok(e, "shot.update", {{"project", project}, {"shot", "Wide"}, {"sound", "none"}});
  got = ok(e, "project.get", {{"project", project}, {"id", clip}})["object"];
  CHECK(got["audio"]["gain_db"].get<double>() <= -60.0);
  // shot.sound needs the sound effects model; without it, it says so and changes nothing.
  ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "Empty"}});
  CHECK(err(e, "shot.sound", {{"project", project}, {"shot", "Empty"}}).rule == "G_NOT_MADE");
  CHECK(err(e, "shot.sound", {{"project", project}, {"shot", "Wide"}}).rule == "E_MODEL_FILE");
  CHECK(!ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}}).contains("sound_clip"));
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: scene.generate makes a scene's shots in order, one after another on the timeline, as one task; the cuts", "[world][gpu][gen]") {
  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-scenegen");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  ok(e, "character.create", {{"project", project}, {"name", "Mio"}, {"description", "a woman in a red coat"}});
  ok(e, "character.create", {{"project", project}, {"name", "Ana"}, {"description", "a woman in a green coat"}});
  ok(e, "scene.create", {{"project", project}, {"name", "Pier"}, {"place", json::array({{{"entry", "Mio"}, {"position", {-1, 0, 0}}}, {{"entry", "Ana"}, {"position", {1, 0, 0}}}})}});
  const auto shot = [&](const char *name, json position, json target, double lens) {
    ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", name}, {"prompt", "They talk."},
                          {"camera", {{"position", position}, {"target", target}, {"lens_mm", lens}}}});
  };
  shot("Wide", {0, 1.6, 6}, {0, 1.0, 0}, 28);
  shot("Wide again", {0.2, 1.6, 6}, {0, 1.0, 0}, 32); // almost the same camera: a jump
  shot("Ana close", {1.2, 1.6, 2}, {1, 1.4, 0}, 85);  // Mio not in it, but in the shots on both sides of it
  shot("Reverse", {0, 1.6, -6}, {0, 1.0, 0}, 28);     // across the line between them

  // The cuts, without making anything.
  const json check = ok(e, "scene.generate", {{"project", project}, {"scene", "Pier"}, {"check_only", true}});
  CHECK(check["shots"] == json::array({"Wide", "Wide again", "Ana close", "Reverse"}));
  std::map<std::string, std::string> kinds;
  for (const json &c : check["cuts"])
    kinds[c["kind"]] += ok(e, "shot.get", {{"project", project}, {"shot", c["after"]}})["name"].get<std::string>() + ";";
  CHECK(kinds["jump"] == "Wide again;");
  CHECK(kinds["missing"] == "Ana close;");
  CHECK(kinds["line"] == "Reverse;");
  CHECK_FALSE(ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}}).contains("clip"));
  // A good pair: no cut found.
  const json good = ok(e, "scene.generate", {{"project", project}, {"scene", "Pier"}, {"check_only", true}, {"shots", {"Wide", "Ana close"}}});
  INFO(good.dump());
  CHECK(good["cuts"].empty());
  // Refused before anything is made.
  CHECK(err(e, "scene.generate", {{"project", project}, {"scene", "Nope"}}).rule == "G_WORLD");
  ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "No words"}});
  CHECK(err(e, "scene.generate", {{"project", project}, {"scene", "Pier"}}).rule == "E_PARAM");
  ok(e, "shot.delete", {{"project", project}, {"shot", "No words"}});

  auto r = e.call("scene.generate", {{"project", project}, {"scene", "Pier"}, {"seconds", 0.5}});
  if (!r && r.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << r.error().message);
    return;
  }
  INFO((r ? r->dump(2).substr(0, 2000) : r.error().message));
  REQUIRE(r);
  CHECK((*r)["frames_to_make"] == 4);
  const auto wait = [&](const std::string &id) {
    for (int i = 0; i < 6000; ++i) {
      json state = ok(e, "jobs.get", {{"job_id", id}});
      if (state["state"] != "running")
        return state;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return json{{"state", "timeout"}};
  };
  const json done = wait((*r)["job_id"]);
  INFO(done.dump(2).substr(0, 2000));
  REQUIRE(done["state"] == "done");
  (void)ok(e, "gen.status", {{"project", project}});
  // Each shot has its frame and its clip, the clips one after another in the scene's order.
  std::vector<std::string> clips;
  std::string end = "0";
  for (const char *name : {"Wide", "Wide again", "Ana close", "Reverse"}) {
    const json s = ok(e, "shot.get", {{"project", project}, {"shot", name}});
    INFO(name);
    REQUIRE(s["clip"].is_string());
    CHECK(s["frame"].is_object());
    clips.push_back(s["clip"]);
    const json c = ok(e, "project.get", {{"project", project}, {"id", s["clip"]}})["object"];
    CHECK(c["name"] == name);
    const auto in = atm::Rational::parse(c["timing"]["record_in"].get<std::string>());
    REQUIRE(in);
    CHECK(in->to_string() == end);
    end = add(*in, *atm::Rational::parse(c["timing"]["duration"].get<std::string>()))->to_string();
    CHECK(c["media_ref"]["takes"].size() == 1);
  }
  CHECK(done["result"]["clips"] == json(clips));
  // Again with nothing changed: no new frames, the same clips, a second Take each.
  const json again = ok(e, "scene.generate", {{"project", project}, {"scene", "Pier"}, {"seconds", 0.5}, {"seed", 7}});
  CHECK(again["frames_to_make"] == 0);
  REQUIRE(wait(again["job_id"])["state"] == "done");
  (void)ok(e, "gen.status", {{"project", project}});
  for (size_t i = 0; i < clips.size(); ++i)
    CHECK(ok(e, "project.get", {{"project", project}, {"id", clips[i]}})["object"]["media_ref"]["takes"].size() == 2);
  // One Undo of the task takes back the frames and the clips of a run (after the Takes that came in, each its own step).
  ok(e, "shot.update", {{"project", project}, {"shot", "Reverse"}, {"camera", {{"lens_mm", 35}}}}); // a frame out of date: made again
  const json third = ok(e, "scene.generate", {{"project", project}, {"scene", "Pier"}, {"seconds", 0.5}, {"shots", {"Reverse"}}});
  CHECK(third["frames_to_make"] == 1);
  REQUIRE(wait(third["job_id"])["state"] == "done");
  (void)ok(e, "gen.status", {{"project", project}});
  const json frame_before = ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}})["frame"];
  const json new_frame = ok(e, "shot.get", {{"project", project}, {"shot", "Reverse"}})["frame"];
  bool whole = false;
  for (int i = 0; i < 8 && !whole; ++i)
    whole = ok(e, "project.undo", {{"project", project}, {"whole_task", true}})["undone"].size() > 1; // the run's: frame and clip together
  CHECK(whole);
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Reverse"}})["frame"] != new_frame);
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}})["frame"] == frame_before);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: a camera that moves in its shot: the path, the move in words, the end guides and an end frame (Step 9)", "[world][gpu][gen]") {
  using atm::gen::camera_at;
  using atm::gen::camera_move_words;
  const auto shot_of = [](json start, json end) { return json{{"camera", start}, {"camera_end", end}}; };
  const auto cam = [](json p, json t, double lens = 35.0) { return json{{"position", p}, {"target", t}, {"lens_mm", lens}}; };
  // The path: straight, half way at the middle; an arc round the target keeps its distance on the ground.
  const json push = shot_of(cam({0, 1.6, 6}, {0, 1.2, 0}), cam({0, 1.6, 3.5}, {0, 1.2, 0}));
  CHECK(camera_at(push, 0.5)["position"] == json::array({0.0, 1.6, 4.75}));
  CHECK(camera_at(push, 0.0)["position"] == json::array({0.0, 1.6, 6.0}));
  CHECK_FALSE(atm::gen::camera_arcs(push));
  const json arc = shot_of(cam({0, 1.5, 4}, {0, 1, 0}), cam({4, 1.5, 0}, {0, 1, 0}));
  CHECK(atm::gen::camera_arcs(arc));
  const json mid = camera_at(arc, 0.5)["position"];
  CHECK(std::abs(std::hypot(mid[0].get<double>(), mid[2].get<double>()) - 4.0) < 0.01);
  CHECK(std::abs(mid[0].get<double>() - mid[2].get<double>()) < 0.01); // 45 degrees round
  const json zoom = shot_of(cam({0, 1.6, 6}, {0, 1.2, 0}, 35), cam({0, 1.6, 6}, {0, 1.2, 0}, 70));
  const double half = camera_at(zoom, 0.5)["lens_mm"];
  CHECK(half > 35.0);
  CHECK(half < 52.5); // the field of view changes evenly, not the focal length
  CHECK(camera_at(json{{"camera", cam({1, 2, 3}, {0, 1, 0})}}, 0.7)["position"] == json::array({1, 2, 3})); // still
  // The words.
  CHECK(camera_move_words(push, 5.0) == "The camera slowly pushes in.");
  CHECK(camera_move_words(push, 2.0) == "The camera pushes in.");
  CHECK(camera_move_words(shot_of(cam({0, 1.6, 6}, {0, 1.2, 0}), cam({0, 3.0, 4}, {0, 1.2, 0})), 5.0) == "The camera slowly pushes in and cranes up.");
  CHECK(camera_move_words(arc, 5.0).find("arcs round to the right") != std::string::npos);
  CHECK(camera_move_words(shot_of(cam({4, 1.5, 0}, {0, 1, 0}), cam({0, 1.5, 4}, {0, 1, 0})), 5.0).find("arcs round to the left") != std::string::npos);
  CHECK(camera_move_words(shot_of(cam({0, 1.6, 6}, {0, 1.2, 0}), cam({0, 1.6, 6}, {2, 1.2, 0})), 5.0) == "The camera slowly pans right.");
  CHECK(camera_move_words(shot_of(cam({0, 1.6, 6}, {0, 1.2, 0}), cam({-2, 1.6, 6}, {-2, 1.2, 0})), 5.0) == "The camera slowly tracks left.");
  CHECK(camera_move_words(zoom, 5.0) == "The camera slowly zooms in.");
  CHECK(camera_move_words(json{{"camera", cam({0, 1, 2}, {0, 1, 0})}}, 5.0).empty());

  // The Tools: camera_end kept over the start, said in words, checked, taken away; a new layout.
  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-move");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  std::vector<uint8_t> grey(64 * 64 * 4, 150);
  REQUIRE(atm::media::write_png((dir / "mio_face.png").string(), grey.data(), 64, 64));
  ok(e, "character.create", {{"project", project}, {"name", "Mio"}, {"description", "a woman in a red coat"}, {"references", json::array({(dir / "mio_face.png").string()})}});
  ok(e, "scene.create", {{"project", project}, {"name", "Pier"}, {"place", json::array({{{"entry", "Mio"}}})}});
  ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "Push"}, {"prompt", "Mio waits."}, {"camera", cam({0, 1.5, 6}, {0, 1.0, 0})}});
  const std::string layout_still = atm::gen::shot_layout(json::object(), ok(e, "shot.get", {{"project", project}, {"shot", "Push"}}), json::object());
  json got = ok(e, "shot.update", {{"project", project}, {"shot", "Push"}, {"camera_end", {{"position", {0, 1.5, 3.5}}}}});
  CHECK(got["camera_end"]["target"] == json::array({0.0, 1.0, 0.0})); // laid over the start
  CHECK(got["move"] == "The camera slowly pushes in.");
  CHECK(atm::gen::shot_layout(json::object(), ok(e, "shot.get", {{"project", project}, {"shot", "Push"}}), json::object()) != layout_still);
  CHECK(err(e, "shot.update", {{"project", project}, {"shot", "Push"}, {"camera_end", {{"lens_mm", 2}}}}).rule == "E_PARAM");
  CHECK(err(e, "shot.update", {{"project", project}, {"shot", "Push"}, {"camera_end", {{"position", {0, 1.0, 0}}}}}).rule == "G_WORLD"); // on its target
  ok(e, "project.undo", {{"project", project}}); // the move undone: a still camera
  CHECK_FALSE(ok(e, "shot.get", {{"project", project}, {"shot", "Push"}}).contains("camera_end"));
  ok(e, "project.redo", {{"project", project}});
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Push"}}).contains("camera_end"));

  // The guides at the end: nearer, so Mio covers more of the frame; a picture of its own.
  auto start = e.call("shot.render", {{"project", project}, {"shot", "Push"}});
  if (!start && start.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << start.error().message);
    return;
  }
  REQUIRE(start);
  const json end = ok(e, "shot.render", {{"project", project}, {"shot", "Push"}, {"at", "end"}});
  CHECK(end["colour"] != (*start)["colour"]);
  CHECK(end["placements"][0]["covers"].get<double>() > (*start)["placements"][0]["covers"].get<double>() * 1.5);
  CHECK(err(e, "shot.render", {{"project", project}, {"shot", "Push"}, {"at", 2}}).rule == "E_PARAM");

  // shot.generate: the move after the action, how it starts and ends, and the end frame as the clip's end picture.
  const json made = ok(e, "shot.generate", {{"project", project}, {"shot", "Push"}, {"seconds", 0.5}, {"run", false}, {"end_frame", true}});
  CHECK(made["move"] == "The camera pushes in."); // 2.5 m in half a second
  const json shot = ok(e, "shot.get", {{"project", project}, {"shot", "Push"}});
  REQUIRE(shot["end_frame"].is_object());
  CHECK(fs::is_regular_file(u8path(shot["end_frame"]["path"].get<std::string>())));
  const json clip = ok(e, "project.get", {{"project", project}, {"id", made["clip"]}})["object"];
  CHECK(clip["media_ref"]["inputs"]["end_image"] == shot["end_frame"]["path"]);
  const std::string words = clip["media_ref"]["inputs"]["prompt"];
  CHECK(words.find("Mio waits. The camera pushes in.") == 0);
  CHECK(words.find("At the start: {Mio}") != std::string::npos);
  CHECK(words.find("At the end: {Mio}") != std::string::npos);
  // The move's words first; without end_frame the end picture goes.
  ok(e, "shot.generate", {{"project", project}, {"shot", "Push"}, {"seconds", 0.5}, {"run", false}, {"move_words", "first"}});
  const json again = ok(e, "project.get", {{"project", project}, {"id", made["clip"]}})["object"];
  CHECK(again["media_ref"]["inputs"]["prompt"].get<std::string>().find("The camera pushes in. Mio waits.") == 0);
  CHECK_FALSE(again["media_ref"]["inputs"].contains("end_image"));
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: people who move in a shot: the scene's action, a shot's part of it, the words, the cuts and the guides (Step 10)", "[world][gpu][gen]") {
  using atm::gen::placement_at;
  // The action of one placement: a walk of 3.5 m to the bench, a turn to the camera, then sitting down.
  const json mio = {{"entry", "chr_mio"}, {"position", {-2, 0, 0}}, {"turn", 0}, {"end", {{"position", {1.5, 0, 0.4}}, {"turn", 0}, {"pose", "sitting"}}}};
  CHECK(placement_at(json::object(), mio, 0.0)["position"] == json::array({-2.0, 0.0, 0.0}));
  CHECK(placement_at(json::object(), mio, 0.0)["pose"] == "standing");
  const json walking = placement_at(json::object(), mio, 0.3);
  CHECK(walking["pose"] == "walking");
  CHECK(walking["position"][0].get<double>() > -2.0);
  CHECK(walking["position"][0].get<double>() < 1.5);
  CHECK(std::abs(walking["turn"].get<double>() - 83.5) < 0.5); // facing the way she walks
  CHECK(placement_at(json::object(), mio, 0.7)["pose"] == "standing");          // the walk done, turning
  CHECK(placement_at(json::object(), mio, 1.0)["pose"] == "sitting");
  CHECK(placement_at(json::object(), mio, 1.0)["position"] == json::array({1.5, 0.0, 0.4}));
  CHECK(placement_at(json::object(), json{{"position", {1, 0, 2}}, {"turn", 30}}, 0.5)["position"] == json::array({1.0, 0.0, 2.0})); // no end: still

  // The words, from a scene with the bench and a second person who walks to nowhere in particular.
  const json cast = {{"chr_mio", {{"name", "Mio"}, {"kind", "character"}}},
                     {"chr_ana", {{"name", "Ana"}, {"kind", "character"}}},
                     {"chr_bench", {{"name", "Bench"}, {"kind", "prop"}}}};
  json scene = {{"name", "Pier"}, {"placements", {{"plc_mio", mio}, {"plc_bench", {{"entry", "chr_bench"}, {"position", {1.5, 0, 0}}}}}}};
  const json whole = {{"camera", {{"position", {0, 1.6, 6}}, {"target", {0, 1.2, 0}}, {"lens_mm", 35}}}};
  CHECK(atm::gen::action_moves(scene, whole));
  CHECK(atm::gen::action_words(scene, whole, cast, 5.0) == "Mio walks to the bench, turns right and sits down on it.");
  CHECK(atm::gen::action_warnings(scene, whole, cast, 5.0).empty());
  const auto rushed = atm::gen::action_warnings(scene, whole, cast, 1.0);
  REQUIRE(rushed.size() == 2); // 3.5 m in 0.6 s, and sitting down in 0.2 s
  CHECK(rushed[0].find("rushed") != std::string::npos);
  CHECK(atm::gen::action_words(scene, whole, cast, 1.0).find("Mio runs to the bench") == 0);
  json first = whole, second = whole;
  first["span"] = {0.0, 0.5};
  second["span"] = {0.5, 1.0};
  CHECK(atm::gen::action_words(scene, first, cast, 5.0) == "Mio walks slowly towards the bench.");
  CHECK(atm::gen::action_words(scene, second, cast, 5.0) == "Mio walks slowly to the bench, turns right and sits down on it.");
  json after = whole;
  after["span"] = {0.95, 1.0};
  CHECK_FALSE(atm::gen::action_moves(scene, after)); // she is already sitting
  CHECK(atm::gen::action_words(scene, after, cast, 5.0).empty());
  scene["placements"]["plc_ana"] = {{"entry", "chr_ana"}, {"position", {-2, 0, -2}}, {"end", {{"position", {2, 0, -2}}, {"turn", 90}}}};
  CHECK(atm::gen::action_words(scene, whole, cast, 5.0).find("Ana walks across the frame from left to right.") != std::string::npos);
  scene["placements"]["plc_ana"]["end"] = {{"position", {-2, 0, 3}}, {"turn", 0}};
  CHECK(atm::gen::action_words(scene, whole, cast, 5.0).find("Ana walks towards the camera.") != std::string::npos);
  // The checks.
  std::vector<atm::gen::Problem> problems;
  json bad = {{"scn_1", {{"name", "Pier"}, {"placements", {{"plc_1", {{"entry", "chr_mio"}, {"end", {{"pose", "flying"}}}}}}},
                         {"shots", {{"sht_1", {{"name", "A"}, {"camera", whole["camera"]}, {"span", {0.6, 0.2}}}}}}}}};
  atm::gen::check_world(bad, cast, problems);
  REQUIRE(problems.size() == 2);
  CHECK(problems[0].path == "plc_1/end/pose");
  CHECK(problems[1].path == "sht_1/span");

  // The Tools: an end given, laid over, said; a shot's span; the repeat cut and split_action; the guides at the end; the prompt.
  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-action");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  ok(e, "character.create", {{"project", project}, {"name", "Mio"}, {"description", "a woman in a red coat"}});
  ok(e, "character.create", {{"project", project}, {"name", "Bench"}, {"kind", "prop"}, {"description", "a wooden bench"}});
  json made_scene = ok(e, "scene.create", {{"project", project}, {"name", "Pier"},
                                           {"place", json::array({{{"entry", "Mio"}, {"position", {-2, 0, 0}}, {"end", {{"position", {1.5, 0, 0.4}}}}},
                                                                  {{"entry", "Bench"}, {"position", {1.5, 0, 0}}}})}});
  std::string mio_id;
  for (const json &p : made_scene["placements"])
    if (p["name"] == "Mio")
      mio_id = p["id"];
  REQUIRE(!mio_id.empty());
  ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "Wide"}, {"prompt", "Dusk on the pier."}, {"camera", whole["camera"]}});
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}})["action"] == "Mio walks slowly to the bench."); // 3.5 m in all of 5 s
  json moved = ok(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"move", json::array({{{"placement", mio_id}, {"end", {{"pose", "sitting"}, {"turn", 0}}}}})}});
  for (const json &p : moved["placements"])
    if (p["id"] == mio_id)
      CHECK(p["end"] == json{{"position", {1.5, 0, 0.4}}, {"turn", 0}, {"pose", "sitting"}}); // laid over the end it had
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}})["action"] == "Mio walks to the bench, turns right and sits down on it.");
  CHECK(err(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"move", json::array({{{"placement", mio_id}, {"end", {{"pose", "flying"}}}}})}}).rule == "E_PARAM");
  CHECK(err(e, "shot.update", {{"project", project}, {"shot", "Wide"}, {"span", {0.5, 0.5}}}).rule == "E_PARAM");
  ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "Side"}, {"prompt", "Dusk on the pier."},
                        {"camera", {{"position", {5, 1.4, 1}}, {"target", {0, 1.0, 0}}, {"lens_mm", 35}}}});
  json check = ok(e, "scene.generate", {{"project", project}, {"scene", "Pier"}, {"check_only", true}, {"model", "attome-mock"}});
  bool repeat = false;
  for (const json &c : check["cuts"])
    repeat = repeat || c["kind"] == "repeat";
  CHECK(repeat); // both shots show the whole walk
  check = ok(e, "scene.generate", {{"project", project}, {"scene", "Pier"}, {"check_only", true}, {"split_action", true}, {"model", "attome-mock"}});
  for (const json &c : check["cuts"])
    CHECK(c["kind"] != "repeat");
  CHECK(check["spans"].size() == 2);
  CHECK_FALSE(ok(e, "shot.get", {{"project", project}, {"shot", "Wide"}}).contains("span")); // only checked: nothing changed
  const json spanned = ok(e, "shot.update", {{"project", project}, {"shot", "Side"}, {"span", {0.8, 1.0}}});
  CHECK(spanned["span"] == json::array({0.8, 1.0}));
  CHECK(spanned["action"] == "Mio sits down on the bench.");
  CHECK_FALSE(ok(e, "shot.update", {{"project", project}, {"shot", "Side"}, {"span", nullptr}}).contains("span"));

  // The guides: at the start she stands at the lamp's side of the frame, at the end she sits by the bench, nearer the right.
  auto start = e.call("shot.render", {{"project", project}, {"shot", "Wide"}});
  if (!start && start.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << start.error().message);
    return;
  }
  REQUIRE(start);
  const json end = ok(e, "shot.render", {{"project", project}, {"shot", "Wide"}, {"at", "end"}});
  const auto box_of = [&](const json &guides) {
    for (const json &p : guides["placements"])
      if (p["placement"] == mio_id)
        return p;
    return json();
  };
  CHECK(box_of(end)["box"][0].get<double>() > box_of(*start)["box"][0].get<double>() + 0.2);
  CHECK(box_of(end)["framing"].get<std::string>().find("sitting") != std::string::npos);
  CHECK(box_of(*start)["framing"].get<std::string>().find("sitting") == std::string::npos);
  CHECK(end["action_at"] == 1.0);

  // shot.generate: the start pose, the shot's words, the action, how it starts and ends; the rushed warning on a short shot.
  const json made = ok(e, "shot.generate", {{"project", project}, {"shot", "Wide"}, {"seconds", 5}, {"run", false}, {"model", "attome-mock"}});
  CHECK(made["action"] == "Mio walks to the bench, turns right and sits down on it.");
  const json clip = ok(e, "project.get", {{"project", project}, {"id", made["clip"]}})["object"];
  const std::string words = clip["media_ref"]["inputs"]["prompt"];
  CHECK(words.find("Dusk on the pier. Mio walks to the bench, turns right and sits down on it.") == 0);
  CHECK(words.find("At the start: {Mio}") != std::string::npos);
  CHECK(words.find("At the end: {Mio}") != std::string::npos);
  const json quick = ok(e, "shot.generate", {{"project", project}, {"shot", "Wide"}, {"seconds", 1}, {"run", false}, {"model", "attome-mock"}});
  // The action's two warnings; the others are the first frame's (Step 14: the mock's frame is the guide itself, all of it unpainted;
  // nothing behind Mio on the bare pier).
  size_t action_warned = 0;
  for (const json &warn : quick["warnings"]) {
    const std::string text = warn;
    if (text.rfind("Nothing is behind", 0) != 0 && text.rfind("Part of the first frame", 0) != 0 && text.rfind("The first frame's layout", 0) != 0)
      ++action_warned;
  }
  CHECK(action_warned == 2);
  // split_action for real: the spans set in the same task as what is made (one Undo takes it all).
  ok(e, "scene.generate", {{"project", project}, {"scene", "Pier"}, {"split_action", true}, {"model", "attome-mock"}, {"seconds", 1}});
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Side"}})["span"] == json::array({0.5, 1.0}));
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: people who talk: the scene's lines, the ones a shot carries, the words from the 3D, the warnings and the cuts (Step 11)", "[world][gpu][gen]") {
  // Two people a metre and a half apart who face each other; Mio has a voice sample, Ren has none.
  const json cast = {{"chr_mio", {{"name", "Mio"}, {"kind", "character"}, {"voice", "cast/mio.wav"}}},
                     {"chr_ren", {{"name", "Ren"}, {"kind", "character"}}},
                     {"chr_ana", {{"name", "Ana"}, {"kind", "character"}}}};
  json scene = {{"name", "Pier"},
                {"placements", {{"plc_mio", {{"entry", "chr_mio"}, {"position", {-0.8, 0, 0}}, {"turn", 90}}},
                                {"plc_ren", {{"entry", "chr_ren"}, {"position", {0.8, 0, 0}}, {"turn", -90}}}}},
                {"lines", json::array({{{"id", "lin_1"}, {"who", "plc_mio"}, {"text", "You came back."}, {"tone", "quiet"}},
                                       {{"id", "lin_2"}, {"who", "plc_ren"}, {"text", "I said I would."}},
                                       {{"id", "lin_3"}, {"who", "plc_mio"}, {"text", "Sit with me."}}})}};
  json two = {{"name", "Two"}, {"camera", {{"position", {0, 1.6, 3.5}}, {"target", {0, 1.2, 0}}, {"lens_mm", 35}}}, {"lines", {"lin_2", "lin_1"}}};
  const json over = {{"name", "On Mio"}, {"camera", {{"position", {2.4, 1.6, 1.1}}, {"target", {-0.8, 1.4, 0}}, {"lens_mm", 35}}}, {"lines", {"lin_1"}}};
  const json close = {{"name", "Close on Ren"}, {"camera", {{"position", {-0.3, 1.5, 0.6}}, {"target", {0.8, 1.5, 0}}, {"lens_mm", 50}}}, {"lines", {"lin_3"}}};
  scene["shots"] = {{"sht_1", two}, {"sht_2", over}, {"sht_3", close}};
  scene["shot_order"] = {"sht_1", "sht_2", "sht_3"};

  // The lines a shot carries, in the scene's order; the length they need; who each is said to.
  const json carried = atm::gen::shot_lines(scene, two);
  REQUIRE(carried.size() == 2);
  CHECK(carried[0]["id"] == "lin_1");
  CHECK(atm::gen::lines_seconds(carried) == 4.5); // 7 words at 2.6 a second, 0.4 between, 1 more
  CHECK(atm::gen::lines_seconds(json::array()) == 0.0);
  CHECK(atm::gen::lines_seconds(json::array({{{"text", "Yes."}}})) == 4.0); // the shortest (FILM_LAB 64: in 3 s the line ends on the cut)
  CHECK(atm::gen::shot_sound(scene, two) == "model");
  CHECK(atm::gen::shot_sound(scene, json{{"name", "Quiet"}}) == "none");
  CHECK(atm::gen::listener_of(scene, cast, scene["lines"][0]) == "plc_ren"); // the one she faces
  CHECK(atm::gen::listener_of(scene, cast, json{{"who", "plc_mio"}}) == "plc_ren");

  // The words. The two-shot: both seen, Mio on the left, each looks at the other.
  json talk = atm::gen::shot_dialogue(scene, two, cast, 16.0 / 9.0);
  INFO(talk.dump(2));
  REQUIRE(talk["subjects"].size() == 2);
  CHECK(talk["subjects"][0]["name"] == "Mio");
  CHECK(talk["subjects"][0]["side"] == "left");
  CHECK(talk["subjects"][1]["side"] == "right");
  CHECK(talk["lines"][0] == json{{"subject", 1}, {"text", "You came back."}, {"tone", "quiet"}});
  CHECK(talk["lines"][1]["subject"] == 2);
  CHECK(talk["talk"] == "<Subject 1> looks at <Subject 2> and speaks to them. <Subject 2> looks at <Subject 1> and speaks to them.");
  // Over Ren's shoulder: he is nearer the camera, at the edge of the frame and out of focus.
  talk = atm::gen::shot_dialogue(scene, over, cast, 16.0 / 9.0);
  CHECK(talk["talk"] == "<Subject 2> is at the right edge of the frame, nearer the camera and out of focus; <Subject 1> looks at <Subject 2> and speaks to them. "
                       "<Subject 2> does not speak.");
  // Close on Ren while Mio speaks behind the camera: her voice from off screen.
  talk = atm::gen::shot_dialogue(scene, close, cast, 16.0 / 9.0);
  REQUIRE(talk["subjects"].size() == 2);
  CHECK(talk["subjects"][0]["name"] == "Ren");
  CHECK(talk["subjects"][1]["in_frame"] == false);
  CHECK(talk["talk"] == "The voice of <Subject 2> is heard from off screen; <Subject 2> is never seen in the picture, and <Subject 1> listens. <Subject 1> does not speak.");
  CHECK(atm::gen::shot_dialogue(scene, json{{"name", "Quiet"}, {"camera", two["camera"]}}, cast, 16.0 / 9.0)["subjects"].empty());

  // The warnings: Ren has no voice; a length too short or too long; facing away; too many lines.
  auto warned = atm::gen::line_warnings(scene, two, cast, 0.0);
  REQUIRE(warned.size() == 1);
  CHECK(warned[0].find("Ren speaks but has no voice sample") == 0);
  CHECK(atm::gen::line_warnings(scene, two, cast, 2.0).back().find("the last words will be cut") != std::string::npos);
  CHECK(atm::gen::line_warnings(scene, two, cast, 12.0).back().find("made-up words") != std::string::npos);
  json turned = scene;
  turned["placements"]["plc_ren"]["turn"] = 90; // Ren looks away from her
  warned = atm::gen::line_warnings(turned, two, cast, 0.0);
  REQUIRE(warned.size() == 2);
  CHECK(warned[1] == "Ren speaks to Mio but faces away from them. Turn Ren towards Mio, or say why in the prompt.");
  json many = scene;
  many["lines"].push_back({{"id", "lin_4"}, {"who", "plc_ren"}, {"text", "Yes."}});
  CHECK(atm::gen::line_warnings(many, json{{"lines", {"lin_1", "lin_2", "lin_3", "lin_4"}}}, cast, 0.0)[0].find("carries 4 lines") != std::string::npos);

  // Sharing the lines out: one run of a speaker in each shot, in order.
  const json shared = atm::gen::split_lines(scene);
  CHECK(shared["sht_1"] == json::array({"lin_1"}));
  CHECK(shared["sht_2"] == json::array({"lin_2"})); // and On Mio's own lin_1 is taken away from it
  CHECK(shared["sht_3"] == json::array({"lin_3"}));
  json short_scene = scene;
  short_scene["shot_order"] = {"sht_1", "sht_2"};
  short_scene["shots"].erase("sht_3");
  CHECK(atm::gen::split_lines(short_scene)["sht_1"] == json::array({"lin_1", "lin_2"})); // three runs over two shots

  // The cuts: the same line in two shots in a row; the line between the two who talk (not the first two placed).
  bool twice = false;
  for (const json &c : atm::gen::scene_cuts(scene, cast, 16.0 / 9.0))
    twice = twice || (c["kind"] == "line_twice" && c["after"] == "sht_2");
  CHECK(twice);
  json crossing = scene;
  crossing["placements"]["plc_a_ana"] = {{"entry", "chr_ana"}, {"position", {0, 0, -12}}};
  const json across = {{"name", "Across"}, {"camera", {{"position", {0, 1.6, -5}}, {"target", {0, 1.2, 0}}}}};
  crossing["shots"] = json::object();
  crossing["shots"]["sht_1"] = two;
  crossing["shots"]["sht_2"] = across;
  crossing["shot_order"] = {"sht_1", "sht_2"};
  const auto line_cut = [&](const json &s) {
    for (const json &c : atm::gen::scene_cuts(s, cast, 16.0 / 9.0))
      if (c["kind"] == "line")
        return c["text"].get<std::string>();
    return std::string();
  };
  CHECK(line_cut(crossing).find("between Mio and Ren") != std::string::npos);
  crossing["shots"]["sht_1"].erase("lines");
  CHECK(line_cut(crossing).empty()); // no lines: the first two placed, Ana and Mio, and the cameras are on their line

  // The rules.
  std::vector<atm::gen::Problem> problems;
  json bad = {{"scn_1", scene}};
  bad["scn_1"]["lines"].push_back({{"id", "lin_1"}, {"who", "plc_ren"}, {"text", "Twice"}});
  bad["scn_1"]["lines"].push_back({{"id", "lin_5"}, {"who", "plc_nobody"}, {"text", " "}, {"to", "plc_mio"}});
  bad["scn_1"]["shots"]["sht_1"]["lines"] = {"lin_9"};
  atm::gen::check_world(bad, cast, problems);
  std::vector<std::string> paths;
  for (const auto &p : problems)
    paths.push_back(p.path);
  CHECK(paths == std::vector<std::string>{"scn_1/lines", "scn_1/lines/lin_5/who", "scn_1/lines/lin_5/text", "sht_1/lines"});

  // The Tools.
  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-talk");
  fs::create_directories(dir);
  std::ofstream(dir / "mio.wav", std::ios::binary) << "voice-of-mio";
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  ok(e, "character.create", {{"project", project}, {"name", "Mio"}, {"description", "a woman in a red coat"}, {"voice", (dir / "mio.wav").string()}});
  ok(e, "character.create", {{"project", project}, {"name", "Ren"}, {"description", "a man in a grey jacket"}});
  ok(e, "scene.create", {{"project", project}, {"name", "Pier"},
                         {"place", json::array({{{"entry", "Mio"}, {"position", {-0.8, 0, 0}}, {"turn", 90}},
                                                {{"entry", "Ren"}, {"position", {0.8, 0, 0}}, {"turn", -90}}})}});
  json added = ok(e, "scene.update", {{"project", project}, {"scene", "Pier"},
                                      {"add_line", json::array({{{"who", "Mio"}, {"text", "You came back."}, {"tone", "quiet"}},
                                                                {{"who", "Ren"}, {"text", "I said I would."}},
                                                                {{"who", "Mio"}, {"text", "Sit with me."}}})}});
  REQUIRE(added["added_lines"].size() == 3);
  const std::string l1 = added["added_lines"][0], l2 = added["added_lines"][1], l3 = added["added_lines"][2];
  REQUIRE(added["lines"].size() == 3);
  CHECK(added["lines"][0]["who_name"] == "Mio");
  CHECK(added["lines"][0]["listener_name"] == "Ren");
  CHECK(err(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"add_line", json::array({{{"who", "Nobody"}, {"text", "Hi."}}})}}).rule == "E_PARAM");
  CHECK(err(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"add_line", json::array({{{"who", "Mio"}, {"text", " "}}})}}).rule == "E_PARAM");
  CHECK(err(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"add_line", json::array({{{"who", "Mio"}, {"text", "Hi."}, {"to", "Mio"}}})}}).rule == "E_PARAM");
  json changed = ok(e, "scene.update", {{"project", project}, {"scene", "Pier"},
                                        {"update_line", json::array({{{"line", l2}, {"tone", "tired"}}})},
                                        {"move_line", json::array({{{"line", l3}, {"index", 0}}})}});
  CHECK(changed["lines"][0]["id"] == l3);
  CHECK(changed["lines"][2]["tone"] == "tired");
  ok(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"move_line", json::array({{{"line", l3}, {"index", 9}}})}}); // to the end again
  json shot = ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "Two"}, {"prompt", "Dusk on the pier."}, {"camera", two["camera"]},
                                    {"lines", {l2, l1}}});
  CHECK(shot["lines"] == json::array({l1, l2}));
  CHECK(shot["line_seconds"] == 4.5);
  CHECK(shot["sound"] == "model");
  CHECK(err(e, "shot.update", {{"project", project}, {"shot", "Two"}, {"lines", {"lin_nothing"}}}).rule == "G_WORLD");
  ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "On Mio"}, {"prompt", "Dusk on the pier."}, {"camera", over["camera"]}});
  json check = ok(e, "scene.generate", {{"project", project}, {"scene", "Pier"}, {"check_only", true}, {"split_lines", true}, {"model", "attome-mock"}});
  CHECK(check["lines"].size() == 2);
  bool no_voice = false;
  for (const json &w : check["warnings"])
    no_voice = no_voice || w.get<std::string>().find("Ren speaks but has no voice sample") != std::string::npos;
  CHECK(no_voice);
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Two"}})["lines"].size() == 2); // only checked
  // Ren taken out: his line goes, from the scene and from the shot; Undo brings both back.
  ok(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"unplace", {"Ren"}}});
  CHECK(ok(e, "scene.get", {{"project", project}, {"scene", "Pier"}})["lines"].size() == 2);
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Two"}})["lines"] == json::array({l1}));
  ok(e, "project.undo", {{"project", project}});
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Two"}})["lines"] == json::array({l1, l2}));
  ok(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"remove_line", {l3}}});
  CHECK(ok(e, "scene.get", {{"project", project}, {"scene", "Pier"}})["lines"].size() == 2);

  // shot.generate: H3's dialogue prompt from the 3D, as long as the lines.
  auto r = e.call("shot.render", {{"project", project}, {"shot", "Two"}});
  if (!r && r.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << r.error().message);
    return;
  }
  REQUIRE(r);
  const json made = ok(e, "shot.generate", {{"project", project}, {"shot", "Two"}, {"run", false}, {"model", "attome-mock"}});
  CHECK(made["seconds"] == 4.5);
  CHECK(made["sound"] == "model");
  CHECK(made["lines"] == 2);
  const json clip = ok(e, "project.get", {{"project", project}, {"id", made["clip"]}})["object"];
  const std::string words = clip["media_ref"]["inputs"]["prompt"];
  INFO(words);
  CHECK(words.find("subject_definitions:\n<Subject 1> is {Mio}") == 0);
  CHECK(words.find("<Subject 2> is {Ren}") != std::string::npos);
  CHECK(words.find("[Shot 1]: <Subject 1> is on the left of the frame") != std::string::npos); // the framing, with the subjects' tags
  CHECK(words.find("<Subject 1> looks at <Subject 2> and speaks to them.") != std::string::npos);
  CHECK(words.find("<Subject 1> says: <d>[English] You came back.</d> their tone is quiet.") != std::string::npos);
  CHECK(words.find("Dusk on the pier.") != std::string::npos);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: a camera that follows someone: its path, the words, the warnings, walking and talking (Step 12)", "[world][gpu][gen]") {
  using atm::gen::camera_at;
  using atm::gen::camera_follow_words;
  // Mara walks 6 m along +x (5 s at 1.2 m/s); Ana stands still.
  const json cast = {{"chr_mara", {{"name", "Mara"}, {"kind", "character"}}},
                     {"chr_ren", {{"name", "Ren"}, {"kind", "character"}}},
                     {"chr_ana", {{"name", "Ana"}, {"kind", "character"}}},
                     {"chr_bench", {{"name", "Bench"}, {"kind", "prop"}}}};
  json scene = {{"name", "Pier"},
                {"placements", {{"plc_mara", {{"entry", "chr_mara"}, {"position", {-3, 0, 0}}, {"turn", 90}, {"end", {{"position", {3, 0, 0}}}}}},
                                {"plc_ana", {{"entry", "chr_ana"}, {"position", {0, 0, -4}}}},
                                {"plc_bench", {{"entry", "chr_bench"}, {"position", {0, 0, -6}}}}}}};
  const auto shot_of = [](json position, json target, json follow) {
    return json{{"camera", {{"position", position}, {"target", target}, {"lens_mm", 35}}}, {"follow", follow}};
  };
  const json mara = {{"who", {"plc_mara"}}, {"how", "move"}};
  // Alongside: the camera 3 m to her side goes with her, its target too.
  const json side = shot_of({-3, 1.5, 3}, {-3, 1.2, 0}, mara);
  CHECK(atm::gen::camera_follows(side));
  CHECK(camera_at(scene, side, 0.0)["position"] == json::array({-3.0, 1.5, 3.0}));
  CHECK(camera_at(scene, side, 0.5)["position"] == json::array({0.0, 1.5, 3.0}));
  CHECK(camera_at(scene, side, 1.0)["position"] == json::array({3.0, 1.5, 3.0}));
  CHECK(camera_at(scene, side, 1.0)["target"] == json::array({3.0, 1.2, 0.0}));
  CHECK(camera_at(side, 1.0)["position"] == json::array({-3.0, 1.5, 3.0})); // without the scene: the camera as it is
  CHECK(camera_follow_words(scene, side, cast, 5.0) == "The camera tracks alongside Mara, keeping the same distance.");
  CHECK(camera_follow_words(scene, side, cast, 10.0) == "The camera slowly tracks alongside Mara, keeping the same distance.");
  // Ahead of her, and behind.
  CHECK(camera_follow_words(scene, shot_of({0, 1.5, 0}, {-3, 1.2, 0}, mara), cast, 5.0) ==
        "The camera moves backwards ahead of Mara, leading the walk and keeping the same distance.");
  CHECK(camera_follow_words(scene, shot_of({-6, 1.6, 0}, {-3, 1.2, 0}, mara), cast, 5.0) == "The camera follows behind Mara, keeping the same distance.");
  // Stays and turns: where it stands stays, what it looks at turns with her.
  const json pan = shot_of({0, 1.5, 4}, {-3, 1.2, 0}, {{"who", {"plc_mara"}}, {"how", "turn"}});
  CHECK(camera_at(scene, pan, 1.0)["position"] == json::array({0.0, 1.5, 4.0}));
  const json pan_end = camera_at(scene, pan, 1.0)["target"];
  CHECK(std::abs(pan_end[0].get<double>() - 3.0) < 0.01);
  CHECK(std::abs(pan_end[2].get<double>() - 0.0) < 0.01);
  CHECK(camera_follow_words(scene, pan, cast, 5.0) == "The camera stays in place and pans to follow Mara.");
  // The walk as the camera that goes with her sees it (not "across the frame": she stays in it); across the frame for a camera that stays.
  CHECK(atm::gen::action_words(scene, side, cast, 5.0) == "Mara walks to the right.");
  CHECK(atm::gen::action_words(scene, pan, cast, 5.0).find("Mara walks across the frame") == 0);
  // Two side by side.
  json two_scene = scene;
  two_scene["placements"]["plc_ren"] = {{"entry", "chr_ren"}, {"position", {-3, 0, 1}}, {"turn", 90}, {"end", {{"position", {3, 0, 1}}}}};
  const json two = shot_of({0, 1.5, 0.5}, {-3, 1.2, 0.5}, {{"who", {"plc_mara", "plc_ren"}}});
  CHECK(atm::gen::action_words(two_scene, two, cast, 5.0) == "Mara and Ren walk towards the camera.");
  CHECK(camera_follow_words(two_scene, two, cast, 5.0) ==
        "The camera moves backwards ahead of Mara and Ren as they walk side by side, leading the walk and keeping the same distance.");
  // The warnings: following someone who does not walk; a camera that stays while she walks past it; walking and talking.
  CHECK(atm::gen::follow_warnings(scene, side, cast, 5.0).empty());
  const auto still = atm::gen::follow_warnings(scene, shot_of({0, 1.5, 3}, {0, 1.2, -4}, {{"who", {"plc_ana"}}}), cast, 5.0);
  REQUIRE(still.size() == 1);
  CHECK(still[0].find("Ana, who does not walk") != std::string::npos);
  CHECK(camera_follow_words(scene, shot_of({0, 1.5, 3}, {0, 1.2, -4}, {{"who", {"plc_ana"}}}), cast, 5.0).empty());
  const auto past = atm::gen::follow_warnings(scene, shot_of({0, 1.5, 0.5}, {-3, 1.2, 0}, {{"who", {"plc_mara"}}, {"how", "turn"}}), cast, 5.0);
  REQUIRE(past.size() == 1);
  CHECK(past[0].find("within 1 m of the camera") != std::string::npos);
  CHECK(std::abs(atm::gen::walk_seconds(scene, side) - 5.0) < 1e-6);
  CHECK(atm::gen::shot_seconds(scene, side) == 5.0); // no lines: the default
  scene["lines"] = json::array({{{"id", "lin_1"}, {"who", "plc_mara"}, {"text", "Yes."}}});
  json talking = side;
  talking["lines"] = {"lin_1"};
  CHECK(atm::gen::shot_seconds(scene, talking) == 5.0); // the walk is longer than the line (4 s)
  CHECK(atm::gen::follow_warnings(scene, talking, cast, 5.0).empty());
  scene["lines"][0]["text"] = "I kept thinking about the last time we stood here, and how nothing about this place has changed since then, not one board.";
  CHECK(atm::gen::shot_seconds(scene, talking) > 9.0); // the lines are longer
  const auto long_lines = atm::gen::follow_warnings(scene, talking, cast, 10.0);
  REQUIRE(long_lines.size() == 1);
  CHECK(long_lines[0].find("the lines go on after the walk ends") != std::string::npos);
  // The checks: a follow of something that is not a person, a follow and a camera end both.
  std::vector<atm::gen::Problem> problems;
  json bad = {{"scn_1", {{"name", "Pier"}, {"placements", scene["placements"]},
                         {"shots", {{"sht_1", {{"name", "A"}, {"camera", side["camera"]}, {"follow", {{"who", {"plc_bench"}}}}}},
                                    {"sht_2", {{"name", "B"}, {"camera", side["camera"]}, {"follow", mara}, {"camera_end", side["camera"]}}},
                                    {"sht_3", {{"name", "C"}, {"camera", side["camera"]}, {"follow", {{"who", {"plc_mara"}}, {"how", "spin"}}}}}}}}}};
  atm::gen::check_world(bad, cast, problems);
  REQUIRE(problems.size() == 3);
  CHECK(problems[0].path == "sht_1/follow");
  CHECK(problems[1].path == "sht_2/follow");
  CHECK(problems[2].path == "sht_3/follow/how");
  // The layout hash: a follow makes a new first frame's layout.
  CHECK(atm::gen::shot_layout(scene, side, cast) != atm::gen::shot_layout(scene, json{{"camera", side["camera"]}}, cast));

  // The Tools.
  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-follow");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  ok(e, "character.create", {{"project", project}, {"name", "Mara"}, {"description", "a woman in a red coat"}});
  ok(e, "character.create", {{"project", project}, {"name", "Ana"}, {"description", "a woman in a green coat"}});
  json made_scene = ok(e, "scene.create", {{"project", project}, {"name", "Pier"},
                                           {"place", json::array({{{"entry", "Mara"}, {"position", {-3, 0, 0}}, {"turn", 90}, {"end", {{"position", {3, 0, 0}}}}},
                                                                  {{"entry", "Ana"}, {"position", {0, 0, -4}}}})}});
  std::string mara_id;
  for (const json &p : made_scene["placements"])
    if (p["name"] == "Mara")
      mara_id = p["id"];
  REQUIRE(!mara_id.empty());
  json made_shot = ok(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "Side"}, {"prompt", "Dusk on the pier."},
                                         {"camera", side["camera"]}, {"follow", {{"who", {"Mara"}}}}});
  CHECK(made_shot["follow"] == json{{"who", {mara_id}}, {"how", "move"}});
  CHECK(made_shot["move"] == "The camera tracks alongside Mara, keeping the same distance.");
  CHECK(made_shot["action"] == "Mara walks to the right.");
  CHECK(err(e, "shot.update", {{"project", project}, {"shot", "Side"}, {"follow", {{"who", {"Nobody"}}}}}).rule == "E_PARAM");
  CHECK(err(e, "shot.update", {{"project", project}, {"shot", "Side"}, {"follow", {{"how", "spin"}}}}).rule == "E_PARAM");
  CHECK(err(e, "shot.create", {{"project", project}, {"scene", "Pier"}, {"name", "Both"}, {"camera_end", side["camera"]}, {"follow", {{"who", {"Mara"}}}}}).rule == "G_WORLD");
  CHECK(ok(e, "shot.update", {{"project", project}, {"shot", "Side"}, {"follow", {{"how", "turn"}}}})["move"] == "The camera stays in place and pans to follow Mara.");
  // A camera end takes the follow away, and a follow the camera end.
  json ended = ok(e, "shot.update", {{"project", project}, {"shot", "Side"}, {"camera_end", {{"position", {0, 1.5, 3}}}}});
  CHECK_FALSE(ended.contains("follow"));
  CHECK(ended.contains("camera_end"));
  json followed = ok(e, "shot.update", {{"project", project}, {"shot", "Side"}, {"follow", {{"who", {mara_id}}, {"how", "move"}}}});
  CHECK(followed.contains("follow"));
  CHECK_FALSE(followed.contains("camera_end"));
  // shot.generate: the follow said as the camera's move, the walk without the camera's direction.
  const json made = ok(e, "shot.generate", {{"project", project}, {"shot", "Side"}, {"run", false}, {"model", "attome-mock"}});
  const std::string words = ok(e, "project.get", {{"project", project}, {"id", made["clip"]}})["object"]["media_ref"]["inputs"]["prompt"];
  CHECK(words.find("Dusk on the pier. Mara walks to the right. The camera tracks alongside Mara, keeping the same distance.") == 0);
  // The guides: she keeps her place across the frame from the start to the end.
  auto start = e.call("shot.render", {{"project", project}, {"shot", "Side"}});
  if (start || start.error().code != atm::ErrorCode::WorkerUnavailable) {
    REQUIRE(start);
    const json end = ok(e, "shot.render", {{"project", project}, {"shot", "Side"}, {"at", "end"}});
    const auto box_of = [&](const json &guides) {
      for (const json &p : guides["placements"])
        if (p["placement"] == mara_id)
          return p["box"];
      return json();
    };
    REQUIRE(box_of(*start).is_array());
    REQUIRE(box_of(end).is_array());
    CHECK(std::abs(box_of(end)[0].get<double>() - box_of(*start)[0].get<double>()) < 0.1);
  } else
    WARN("no GPU raster here: " << start.error().message);
  // Unplacing her takes her out of the follow (it follows nobody then); Undo brings it back.
  ok(e, "scene.update", {{"project", project}, {"scene", "Pier"}, {"unplace", json::array({mara_id})}});
  CHECK_FALSE(ok(e, "shot.get", {{"project", project}, {"shot", "Side"}}).contains("follow"));
  ok(e, "project.undo", {{"project", project}});
  CHECK(ok(e, "shot.get", {{"project", project}, {"shot", "Side"}}).contains("follow"));
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: paths through points and things in hand: where they are, the words, the checks (Step 13)", "[world][gpu][gen]") {
  using atm::gen::action_warnings;
  using atm::gen::action_words;
  using atm::gen::placement_at;
  using atm::gen::thing_at;
  const json cast = {{"chr_mara", {{"name", "Mara"}, {"kind", "character"}}},
                     {"chr_tomas", {{"name", "Tomas"}, {"kind", "character"}}},
                     {"chr_table", {{"name", "Table"}, {"kind", "prop"}, {"stand_in", {{"shape", "box"}, {"size_m", {1.2, 0.75, 0.8}}}}}},
                     {"chr_cup", {{"name", "Cup"}, {"kind", "prop"}, {"stand_in", {{"shape", "box"}, {"size_m", {0.08, 0.1, 0.08}}}}}},
                     {"chr_bench", {{"name", "Bench"}, {"kind", "prop"}, {"stand_in", {{"shape", "box"}, {"size_m", {1.5, 0.45, 0.5}}}}}},
                     {"chr_bag", {{"name", "Bag"}, {"kind", "prop"}}},
                     {"chr_door", {{"name", "Door"}, {"kind", "prop"}}}};
  const json camera = {{"camera", {{"position", {0, 1.6, -8}}, {"target", {0, 1.2, 0}}, {"lens_mm", 35}}}};

  // A path round the table to the door: the legs, facing the way each goes.
  json scene = {{"name", "Room"},
                {"placements", {{"plc_table", {{"entry", "chr_table"}, {"position", {0, 0, 0}}}},
                                {"plc_door", {{"entry", "chr_door"}, {"position", {0, 0, 4}}}},
                                {"plc_mara", {{"entry", "chr_mara"}, {"position", {0, 0, -3}},
                                              {"end", {{"position", {0, 0, 3.5}}, {"via", {{1.5, 0, -1.5}, {1.5, 0, 1.5}}}}}}}}}};
  const json &mara = scene["placements"]["plc_mara"];
  const json middle = placement_at(scene, mara, 0.5); // on the second leg, along +z
  CHECK(middle["position"][0] == 1.5);
  CHECK(middle["turn"] == 0.0);
  CHECK(middle["pose"] == "walking");
  CHECK(placement_at(scene, mara, 0.1)["turn"] == 45.0); // the first leg goes +x and +z
  CHECK(placement_at(scene, mara, 1.0)["position"] == json::array({0.0, 0.0, 3.5}));
  CHECK(action_words(scene, camera, cast, 7.0) == "Mara walks round the table to the door.");
  // Without the door, the legs are said by the camera.
  const json open = {{"name", "Room"},
                     {"placements", {{"plc_mara", {{"entry", "chr_mara"}, {"position", {0, 0, 0}}, {"end", {{"position", {-3, 0, 3}}, {"via", {{0, 0, 3}}}}}}}}}};
  CHECK(action_words(open, camera, cast, 5.0) == "Mara walks away from the camera, then across the frame from left to right.");
  json straight_on = open; // two legs the same way as the camera sees them are said once
  straight_on["placements"]["plc_mara"]["end"] = {{"position", {0.5, 0, 6}}, {"via", {{1, 0, 3}}}};
  CHECK(action_words(straight_on, camera, cast, 5.0) == "Mara walks away from the camera.");
  // Past a thing: a point on the way near it.
  json past = scene;
  past["placements"]["plc_bench"] = {{"entry", "chr_bench"}, {"position", {2.5, 0, -1.5}}};
  past["placements"]["plc_mara"]["end"]["via"] = json::array({{1.5, 0, -1.5}});
  past["placements"]["plc_mara"]["end"]["position"] = {3, 0, 3};
  past["placements"].erase("plc_door");
  CHECK(action_words(past, camera, cast, 6.0).find("Mara walks past the bench") == 0);
  // The walk takes the whole path's length.
  CHECK(atm::gen::walk_seconds(scene, camera) > 6.0);

  // Picking up the cup from the table, putting it down on the bench.
  json hands = {{"name", "Room"},
                {"placements", {{"plc_table", {{"entry", "chr_table"}, {"position", {0, 0, 0}}}},
                                {"plc_cup", {{"entry", "chr_cup"}, {"position", {0.3, 0.75, 0}}}},
                                {"plc_bench", {{"entry", "chr_bench"}, {"position", {3, 0, 2.5}}}},
                                {"plc_mara", {{"entry", "chr_mara"}, {"position", {0, 0, -3}},
                                              {"end", {{"position", {2.5, 0, 2.5}}, {"via", {{1.2, 0, -1.5}, {1.2, 0, 0}, {1.2, 0, 1.5}}},
                                                       {"take", "plc_cup"}, {"leave", "put"}}}}}}}};
  CHECK(action_words(hands, camera, cast, 7.5) == "Mara walks to the table, picks up the cup, walks to the bench and puts the cup down on it.");
  CHECK(action_warnings(hands, camera, cast, 7.5).empty());
  CHECK(thing_at(hands, cast, "plc_cup", 0.0)["position"] == json::array({0.3, 0.75, 0.0}));
  CHECK_FALSE(thing_at(hands, cast, "plc_cup", 0.0).contains("held_by"));
  const json carried = thing_at(hands, cast, "plc_cup", 0.7);
  CHECK(carried["held_by"] == "plc_mara");
  CHECK(std::abs(carried["position"][1].get<double>() - (1.7 * 0.42 - 0.05)) < 0.01); // at the hand, held at its middle
  CHECK(atm::gen::held_by(hands, cast, "plc_mara", 0.7) == "plc_cup");
  CHECK(atm::gen::held_by(hands, cast, "plc_mara", 0.1).empty());
  const json put = thing_at(hands, cast, "plc_cup", 1.0);
  CHECK(put["put_on"] == "plc_bench");
  CHECK(std::abs(put["position"][1].get<double>() - 0.45) < 0.01); // on top of the bench
  CHECK(std::abs(put["position"][0].get<double>() - 3.0) <= 0.26);
  CHECK(atm::gen::where_at(hands, cast, "plc_cup", 1.0)["position"] == put["position"]);
  // Split in two: the second shot starts with the cup in the hand and goes on to the bench.
  json second = camera;
  second["span"] = {0.6, 1.0};
  CHECK(action_words(hands, second, cast, 4.0) == "Mara walks to the bench and puts the cup down on it.");
  // Rushed: picking up and putting down in too short a shot.
  const auto rushed = action_warnings(hands, camera, cast, 2.0);
  CHECK(std::count_if(rushed.begin(), rushed.end(), [](const std::string &w) { return w.find("picks up the cup") != std::string::npos; }) == 1);
  CHECK(std::count_if(rushed.begin(), rushed.end(), [](const std::string &w) { return w.find("puts the cup down") != std::string::npos; }) == 1);
  // Put down with nothing under it: on the ground in front.
  json ground = hands;
  ground["placements"].erase("plc_bench");
  CHECK(thing_at(ground, cast, "plc_cup", 1.0)["put_on"].is_null());
  CHECK(thing_at(ground, cast, "plc_cup", 1.0)["position"][1] == 0.0);

  // Handing the bag to Tomas.
  json give = {{"name", "Hall"},
               {"placements", {{"plc_bag", {{"entry", "chr_bag"}, {"position", {5, 0, 5}}}},
                               {"plc_tomas", {{"entry", "chr_tomas"}, {"position", {3, 0, 0}}, {"turn", -90}}},
                               {"plc_mara", {{"entry", "chr_mara"}, {"position", {0, 0, 0}}, {"turn", 90}, {"holds", "plc_bag"},
                                             {"end", {{"position", {2, 0, 0}}, {"leave", {{"give", "plc_tomas"}}}}}}}}}};
  const json front = {{"camera", {{"position", {1, 1.6, 6}}, {"target", {1, 1.2, 0}}, {"lens_mm", 35}}}};
  CHECK(action_words(give, front, cast, 3.0) == "Mara walks across the frame from left to right and hands the bag to Tomas.");
  CHECK(thing_at(give, cast, "plc_bag", 0.0)["held_by"] == "plc_mara");
  CHECK(thing_at(give, cast, "plc_bag", 1.0)["held_by"] == "plc_tomas");
  CHECK(action_warnings(give, front, cast, 3.0).empty());
  give["placements"]["plc_tomas"]["position"] = {5, 0, 0};
  const auto apart = action_warnings(give, front, cast, 3.0);
  REQUIRE(apart.size() == 1);
  CHECK(apart[0].find("Mara and Tomas are 3.0 m apart") == 0);
  // A small thing is not a place to walk to; a bag is guessed as a bag's size.
  json small = give;
  small["placements"]["plc_cup"] = {{"entry", "chr_cup"}, {"position", {2.3, 0, 0.3}}};
  CHECK(action_words(small, front, cast, 3.0).find("to the cup") == std::string::npos);
  CHECK(atm::gen::guess_stand_in("prop", "Bag", "a brown leather bag")["size_m"] == json::array({0.4, 0.3, 0.15}));

  // The checks.
  const auto problems_of = [&](json placements) {
    std::vector<atm::gen::Problem> problems;
    atm::gen::check_world(json{{"scn_1", {{"name", "Room"}, {"placements", std::move(placements)}}}}, cast, problems);
    return problems;
  };
  CHECK(problems_of(hands["placements"]).empty());
  CHECK(problems_of(give["placements"]).empty());
  json bad = hands["placements"];
  bad["plc_mara"]["end"]["via"] = json::array({{1, 0}});
  CHECK(problems_of(bad).at(0).path == "plc_mara/end/via");
  bad = hands["placements"];
  bad["plc_mara"]["end"]["take"] = "plc_table";
  bad["plc_mara"]["end"].erase("via");
  CHECK(problems_of(bad).at(0).path == "plc_mara/end/take"); // the table is 3 m from her straight path
  bad = hands["placements"];
  bad["plc_mara"]["end"]["take"] = "plc_mara";
  CHECK(problems_of(bad).at(0).path == "plc_mara/end/take"); // not a thing
  bad = hands["placements"];
  bad["plc_mara"]["holds"] = "plc_bench";
  CHECK(problems_of(bad).at(0).message.find("one thing at a time") != std::string::npos);
  bad = hands["placements"];
  bad["plc_mara"]["end"]["leave"] = {{"give", "plc_mara"}};
  CHECK(problems_of(bad).at(0).path == "plc_mara/end/leave");
  bad = hands["placements"];
  bad["plc_mara"]["end"].erase("take");
  CHECK(problems_of(bad).at(0).message.find("nothing in the hand") != std::string::npos);
  bad = give["placements"];
  bad["plc_tomas"]["holds"] = "plc_bag";
  CHECK(problems_of(bad).at(0).message.find("Two people") != std::string::npos);

  // The Tools.
  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-hands");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  ok(e, "character.create", {{"project", project}, {"name", "Mara"}, {"description", "a woman in a red coat"}});
  ok(e, "character.create", {{"project", project}, {"name", "Tomas"}, {"description", "a man in a grey coat"}});
  ok(e, "character.create", {{"project", project}, {"name", "Bag"}, {"kind", "prop"}, {"description", "a brown leather bag"}});
  json made = ok(e, "scene.create", {{"project", project}, {"name", "Hall"},
                                     {"place", json::array({{{"entry", "Mara"}, {"position", {0, 0, 0}}, {"turn", 90}},
                                                            {{"entry", "Tomas"}, {"position", {3, 0, 0}}, {"turn", -90}},
                                                            {{"entry", "Bag"}, {"position", {5, 0, 5}}}})}});
  std::map<std::string, std::string> id;
  for (const json &p : made["placements"])
    id[p["name"]] = p["id"];
  // In one call: she holds the bag and hands it to Tomas, all three placed in that call.
  const json one = ok(e, "scene.create", {{"project", project}, {"name", "Hall 2"},
                                          {"place", json::array({{{"entry", "Mara"}, {"position", {0, 0, 0}}, {"turn", 90}, {"holds", "Bag"},
                                                                  {"end", {{"position", {2, 0, 0}}, {"leave", {{"give", "Tomas"}}}}}},
                                                                 {{"entry", "Tomas"}, {"position", {3, 0, 0}}, {"turn", -90}},
                                                                 {{"entry", "Bag"}, {"position", {5, 0, 5}}}})}});
  std::map<std::string, std::string> id2;
  for (const json &p : one["placements"])
    id2[p["name"]] = p["id"];
  for (const json &p : one["placements"])
    if (p["name"] == "Mara") {
      CHECK(p["holds"] == id2["Bag"]);
      CHECK(p["end"]["leave"] == json{{"give", id2["Tomas"]}});
    }
  // holds and the end's via, take and leave by name; the answer lists them by ID.
  json moved = ok(e, "scene.update", {{"project", project}, {"scene", "Hall"},
                                      {"move", json::array({{{"placement", id["Mara"]}, {"holds", "Bag"},
                                                             {"end", {{"position", {2, 0, 0}}, {"via", {{1, 0, 0.5}}}, {"leave", {{"give", "Tomas"}}}}}}})}});
  for (const json &p : moved["placements"])
    if (p["id"] == id["Mara"]) {
      CHECK(p["holds"] == id["Bag"]);
      CHECK(p["end"]["via"] == json::array({{1, 0, 0.5}}));
      CHECK(p["end"]["leave"] == json{{"give", id["Tomas"]}});
    }
  CHECK(err(e, "scene.update", {{"project", project}, {"scene", "Hall"}, {"move", json::array({{{"placement", id["Mara"]}, {"holds", "Tomas"}}})}}).rule == "E_PARAM");
  CHECK(err(e, "scene.update", {{"project", project}, {"scene", "Hall"}, {"move", json::array({{{"placement", id["Mara"]}, {"end", {{"via", {{1, 2}}}}}}})}}).rule == "E_PARAM");
  CHECK(err(e, "scene.update", {{"project", project}, {"scene", "Hall"}, {"move", json::array({{{"placement", id["Mara"]}, {"end", {{"leave", "throw"}}}}})}}).rule == "E_PARAM");
  // A take too far from the path is refused by the check.
  CHECK(err(e, "scene.update", {{"project", project}, {"scene", "Hall"}, {"move", json::array({{{"placement", id["Tomas"]}, {"end", {{"take", "Bag"}}}}})}}).rule == "G_WORLD");
  // The guides: she holds the bag at the start, he at the end; said first, like a pose.
  ok(e, "shot.create", {{"project", project}, {"scene", "Hall"}, {"name", "Front"}, {"prompt", "A hall."}, {"camera", front["camera"]}});
  auto start = e.call("shot.render", {{"project", project}, {"shot", "Front"}});
  if (start || start.error().code != atm::ErrorCode::WorkerUnavailable) {
    REQUIRE(start);
    CHECK((*start)["poses"].get<std::string>().find("Mara holds the bag in the right hand.") != std::string::npos);
    const json end = ok(e, "shot.render", {{"project", project}, {"shot", "Front"}, {"at", "end"}});
    CHECK(end["poses"].get<std::string>().find("Tomas holds the bag in the right hand.") != std::string::npos);
  } else
    WARN("no GPU raster here: " << start.error().message);
  // shot.generate: the hands in the words.
  const json generated = ok(e, "shot.generate", {{"project", project}, {"shot", "Front"}, {"run", false}, {"model", "attome-mock"}});
  const std::string words = ok(e, "project.get", {{"project", project}, {"id", generated["clip"]}})["object"]["media_ref"]["inputs"]["prompt"];
  CHECK(words.find("hands the bag to Tomas.") != std::string::npos);
  // Unplacing the bag takes it out of her hand and her give; Undo brings both back.
  ok(e, "scene.update", {{"project", project}, {"scene", "Hall"}, {"unplace", json::array({id["Bag"]})}});
  json after = ok(e, "scene.get", {{"project", project}, {"scene", "Hall"}});
  for (const json &p : after["placements"])
    if (p["id"] == id["Mara"]) {
      CHECK_FALSE(p.contains("holds"));
      CHECK_FALSE(p["end"].contains("leave"));
      CHECK(p["end"].contains("via"));
    }
  ok(e, "project.undo", {{"project", project}});
  after = ok(e, "scene.get", {{"project", project}, {"scene", "Hall"}});
  for (const json &p : after["placements"])
    if (p["id"] == id["Mara"])
      CHECK(p["holds"] == id["Bag"]);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: a first frame that keeps the room: the areas, floor lines and shadows, the checks, the length of a shot (Step 14)", "[world][gpu][gen]") {
  // How long a shot is without lines: its part of the action at its own pace, 3 to 15 s; 5 s when nobody moves.
  const json still = {{"placements", {{"plc_mara", {{"entry", "chr_mara"}, {"position", {0, 0, 0}}}}}}};
  const json shot = {{"camera", {{"position", {0, 1.6, -8}}, {"target", {0, 1.2, 0}}}}};
  CHECK(atm::gen::shot_seconds(still, shot) == 5.0);
  json walk = still;
  walk["placements"]["plc_mara"]["end"] = {{"position", {6, 0, 0}}};
  const double natural = atm::gen::walk_seconds(walk, shot);
  CHECK(atm::gen::shot_seconds(walk, shot) == std::max(3.0, std::ceil(natural * 2.0 - 1e-9) / 2.0));
  walk["placements"]["plc_mara"]["end"] = {{"position", {1, 0, 0}}};
  CHECK(atm::gen::shot_seconds(walk, shot) == 3.0); // a short walk: at least 3 s
  walk["placements"]["plc_mara"]["end"] = {{"position", {40, 0, 0}}};
  CHECK(atm::gen::shot_seconds(walk, shot) == 15.0); // a long one: the models' longest

  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-room");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  ok(e, "character.create", {{"project", project}, {"name", "Mara"}, {"description", "a woman in a red coat"}});
  ok(e, "character.create", {{"project", project}, {"name", "Table"}, {"kind", "prop"}, {"description", "a wooden table"}});
  ok(e, "character.create", {{"project", project}, {"name", "Kitchen"}, {"kind", "location"}, {"description", "a kitchen"}});
  ok(e, "character.update", {{"project", project}, {"character", "Kitchen"}, {"stand_in", {{"shape", "room"}, {"size_m", {9, 2.8, 5}}}}});
  ok(e, "scene.create", {{"project", project}, {"name", "Room"},
                         {"place", json::array({{{"entry", "Mara"}, {"position", {1, 0, 0}}}, {{"entry", "Table"}, {"position", {-1, 0, 0}}}})}});
  ok(e, "shot.create", {{"project", project}, {"scene", "Room"}, {"name", "Wide"}, {"prompt", "A kitchen."},
                        {"camera", {{"position", {0, 1.6, 6}}, {"target", {0, 1.0, 0}}, {"lens_mm", 28}}}});
  // gen.image takes a strength per area only with a start picture, and not with one strength as well.
  CHECK(err(e, "gen.image", {{"prompt", "x"}, {"strength_map", project}, {"output", (dir / "x.png").string()}}).rule == "E_PARAM");

  auto drawn = e.call("shot.render", {{"project", project}, {"shot", "Wide"}});
  if (!drawn && drawn.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("No graphics card that draws here: the guides are not checked.");
    std::error_code ec;
    fs::remove_all(dir, ec);
    return;
  }
  REQUIRE(drawn);
  const json g = *drawn;
  // The areas: Mara and the table dark, the sky white, the floor between.
  const auto areas = atm::media::read_still(g["areas"].get<std::string>(), 0, 0);
  REQUIRE(areas);
  const auto luma = [&](double x, double y) {
    return int(areas->nv12[size_t(y * (areas->height - 1)) * size_t(areas->width) + size_t(x * (areas->width - 1))]);
  };
  json mara_box;
  for (const json &p : g["placements"])
    if (p["name"] == "Mara")
      mara_box = p["box"];
  REQUIRE(mara_box.is_array());
  CHECK(luma((mara_box[0].get<double>() + mara_box[2].get<double>()) / 2, (mara_box[1].get<double>() + mara_box[3].get<double>()) / 2) < 40);
  CHECK(luma(0.5, 0.02) > 220);
  CHECK(luma(0.5, 0.97) > 90);
  CHECK(luma(0.5, 0.97) < 160);
  // Nothing behind her: said, and how much is bare.
  REQUIRE(g.contains("warnings"));
  CHECK(g["warnings"][0].get<std::string>().find("Nothing is behind Mara") == 0);
  CHECK(g["bare"].get<double>() > 0.5);
  // Floor lines and shadows change the colour guide's floor only.
  const auto colour_of = [&](const json &params) {
    json p = params;
    p["project"] = project;
    p["shot"] = "Wide";
    const json r = ok(e, "shot.render", p);
    const auto still_pic = atm::media::read_still(r["colour"].get<std::string>(), 0, 0);
    REQUIRE(still_pic);
    return still_pic->nv12;
  };
  const auto with = colour_of(json::object()), without = colour_of({{"floor_lines", false}, {"shadows", false}});
  REQUIRE(with.size() == without.size());
  const size_t w = areas->width, h = areas->height;
  size_t floor_changed = 0, sky_changed = 0;
  for (size_t y = 0; y < h; ++y)
    for (size_t x = 0; x < w; ++x) {
      const size_t i = y * w + x;
      if (with[i] != without[i])
        (y < h / 8 ? sky_changed : floor_changed)++;
    }
  CHECK(floor_changed > 100);
  CHECK(sky_changed == 0);
  // A room's stand-in as the scene's set: something behind her, no note.
  ok(e, "scene.update", {{"project", project}, {"scene", "Room"}, {"set", "Kitchen"}});
  const json roomed = ok(e, "shot.render", {{"project", project}, {"shot", "Wide"}});
  CHECK(!roomed.contains("warnings"));
  CHECK(roomed["bare"].get<double>() < g["bare"].get<double>());
  ok(e, "scene.update", {{"project", project}, {"scene", "Room"}, {"set", nullptr}});

  // A first frame: from a strength per area (asked for); the mock gives the guide back, so the check finds it all unpainted, and one more is
  // made with the next seed (both kept).
  const auto wait = [&](const json &started) {
    REQUIRE(started["job_id"].is_string());
    for (int i = 0; i < 3000; ++i) {
      json state = ok(e, "jobs.get", {{"job_id", started["job_id"]}});
      if (state["state"] != "running") {
        (void)ok(e, "gen.status", {{"project", project}});
        return state;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return json{{"state", "timeout"}};
  };
  json done = wait(ok(e, "shot.frame", {{"project", project}, {"shot", "Wide"}, {"seed", 7}, {"strength_map", true}}));
  REQUIRE(done["state"] == "done");
  json frame = done["result"]["frame"];
  CHECK(fs::is_regular_file(u8path(frame["strength_map"].get<std::string>())));
  CHECK(frame["checks"]["unpainted"].get<double>() > 0.5);
  CHECK(frame["checks"]["layout"].get<double>() > 0.95); // the guide itself
  CHECK(frame["checks"]["problems"][0].get<std::string>().find("still the guide's grey") != std::string::npos);
  REQUIRE(frame["tried"].size() == 2);
  CHECK(frame["tried"][1]["seed"] == 8);
  for (const json &one : frame["tried"])
    CHECK(fs::is_regular_file(u8path(one["path"].get<std::string>())));
  // No retry, no map (the default): one file, one strength.
  done = wait(ok(e, "shot.frame", {{"project", project}, {"shot", "Wide"}, {"retries", 0}}));
  frame = done["result"]["frame"];
  CHECK(!frame.contains("tried"));
  CHECK(!frame.contains("strength_map"));
  CHECK(err(e, "shot.frame", {{"project", project}, {"shot", "Wide"}, {"strength_map", true}, {"strengths", {{"sky", 1.5}}}}).rule == "E_PARAM");
  // shot.generate says what the checks found, with the guides' note.
  const json made = ok(e, "shot.generate", {{"project", project}, {"shot", "Wide"}, {"run", false}, {"model", "attome-mock"}});
  bool grey_said = false, behind_said = false;
  for (const json &warn : made.value("warnings", json::array())) {
    grey_said = grey_said || warn.get<std::string>().find("still the guide's grey") != std::string::npos;
    behind_said = behind_said || warn.get<std::string>().find("Nothing is behind") == 0;
  }
  CHECK(grey_said);
  CHECK(behind_said);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: keyframes of a walk behind a thing, and a room that reaches the camera (Step 15)", "[world][gpu][gen]") {
  // The moments worth a keyframe: she walks behind the table, as the camera sees it.
  const json cast = {{"chr_mara", {{"name", "Mara"}, {"kind", "character"}}},
                     {"chr_table", {{"name", "Table"}, {"kind", "prop"}, {"stand_in", {{"shape", "table"}, {"size_m", {1.4, 0.75, 0.8}}}}}}};
  const json camera = {{"camera", {{"position", {0, 1.6, -6}}, {"target", {0, 1.0, 0.5}}, {"lens_mm", 28}}}};
  json scene = {{"placements",
                 {{"plc_table", {{"entry", "chr_table"}, {"position", {0, 0, 0}}}},
                  {"plc_mara", {{"entry", "chr_mara"}, {"position", {-2.6, 0, -0.2}},
                                {"end", {{"position", {2.6, 0, 1.1}}, {"via", {{-1.2, 0, 1.0}, {1.2, 0, 1.0}}}}}}}}}};
  json times = atm::gen::keyframe_times(scene, camera, cast, 6.0, false);
  REQUIRE(times.size() == 1);
  CHECK(times[0]["who"] == "plc_mara");
  CHECK(times[0]["behind"] == "plc_table");
  CHECK(times[0]["t"].get<double>() > 0.3);
  CHECK(times[0]["t"].get<double>() < 0.7);
  CHECK(times[0]["seconds"].get<double>() >= 1.0);
  CHECK(times[0]["words"] == "Mara, walking, is behind the table, half hidden by it.");
  CHECK(atm::gen::keyframe_times(scene, camera, cast, 1.5, false).empty()); // no time outside the first and last second
  json in_front = scene;
  in_front["placements"]["plc_mara"]["end"] = {{"position", {2.6, 0, -1.5}}};
  in_front["placements"]["plc_mara"]["position"] = {-2.6, 0, -1.5};
  CHECK(atm::gen::keyframe_times(in_front, camera, cast, 6.0, false).empty());
  json three = scene; // behind three tables in a row: the two most hidden, in time order
  three["placements"]["plc_t2"] = {{"entry", "chr_table"}, {"position", {-2.2, 0, 0}}};
  three["placements"]["plc_t3"] = {{"entry", "chr_table"}, {"position", {2.2, 0, 0}}};
  three["placements"]["plc_mara"] = {{"entry", "chr_mara"}, {"position", {-4.5, 0, 1.0}}, {"end", {{"position", {4.5, 0, 1.0}}}}};
  times = atm::gen::keyframe_times(three, camera, cast, 10.0, false);
  REQUIRE(times.size() == 2);
  CHECK(times[0]["t"].get<double>() < times[1]["t"].get<double>());

  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-keys");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  ok(e, "character.create", {{"project", project}, {"name", "Mara"}, {"description", "a woman in a red coat"}});
  ok(e, "character.create", {{"project", project}, {"name", "Table"}, {"kind", "prop"}, {"description", "a wooden table"}});
  ok(e, "character.update", {{"project", project}, {"character", "Table"}, {"stand_in", {{"shape", "table"}, {"size_m", {1.4, 0.75, 0.8}}}}});
  ok(e, "character.create", {{"project", project}, {"name", "Kitchen"}, {"kind", "location"}, {"description", "a kitchen"}});
  ok(e, "character.update", {{"project", project}, {"character", "Kitchen"}, {"stand_in", {{"shape", "room"}, {"size_m", {9, 2.8, 5}}}}});
  ok(e, "character.create", {{"project", project}, {"name", "Street"}, {"kind", "location"}, {"description", "a street"}});
  ok(e, "character.update", {{"project", project}, {"character", "Street"}, {"stand_in", {{"shape", "street"}, {"size_m", {9, 0, 5}}}}});
  ok(e, "scene.create", {{"project", project}, {"name", "Round"}, {"place", json::array({{{"entry", "Table"}, {"position", {0, 0, 0}}}})}});
  ok(e, "scene.update", {{"project", project}, {"scene", "Round"},
                         {"place", json::array({{{"entry", "Mara"}, {"position", {-2.6, 0, -0.2}}, {"turn", 90},
                                                 {"end", {{"position", {2.6, 0, 1.1}}, {"via", {{-1.2, 0, 1.0}, {1.2, 0, 1.0}}}}}}})}});
  ok(e, "shot.create", {{"project", project}, {"scene", "Round"}, {"name", "Round"}, {"prompt", "A kitchen."}, {"camera", camera["camera"]}});
  auto drawn = e.call("shot.render", {{"project", project}, {"shot", "Round"}});
  if (!drawn && drawn.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("No graphics card that draws here: the keyframes are not checked.");
    std::error_code ec;
    fs::remove_all(dir, ec);
    return;
  }
  REQUIRE(drawn);

  // Off by default: none made.
  const json base = {{"project", project}, {"shot", "Round"}, {"run", false}, {"model", "attome-mock"}, {"retries", 0}, {"keyframe_lead", false}};
  json p = base;
  json made = ok(e, "shot.generate", p);
  CHECK(!made.contains("keyframes"));
  // auto: one, from the first frame (the mock's is the guide, so she is found), its start picture and map beside it, given to the clip.
  p["keyframes"] = "auto";
  made = ok(e, "shot.generate", p);
  REQUIRE(made.contains("keyframes"));
  REQUIRE(made["keyframes"].size() == 1);
  json key = made["keyframes"][0];
  CHECK(!key.value("dropped", false));
  const std::string key_path = key["path"].get<std::string>();
  CHECK(fs::is_regular_file(u8path(key_path)));
  CHECK(fs::is_regular_file(u8path(key_path.substr(0, key_path.size() - 4) + "_start.png")));
  CHECK(key["checks"]["found_agree"].get<double>() > 0.6);
  CHECK(key["checks"]["her_change"].get<double>() >= 10.0);
  CHECK(key["checks"]["outside"].get<double>() < 6.0);
  const auto map = atm::media::read_still(key_path.substr(0, key_path.size() - 4) + "_strength.png", 0, 0);
  REQUIRE(map);
  CHECK(int(map->nv12[0]) <= 17); // nothing may change in the corner (NV12's black is 16)
  json clip = ok(e, "project.get", {{"project", project}, {"id", made["clip"]}})["object"]["media_ref"]["inputs"];
  REQUIRE(clip.contains("keyframes"));
  CHECK(clip["keyframes"][0] == key_path);
  CHECK(clip["keyframe_at"][0] == key["seconds"]);
  // Asked again with nothing changed: the same keyframe.
  made = ok(e, "shot.generate", p);
  CHECK(made["keyframes"][0]["path"] == key_path);
  // One that changed the room is not used (here: any change counts), and the clip loses its keyframes.
  p["keyframe_outside"] = 0.0;
  p["new_keyframes"] = true;
  made = ok(e, "shot.generate", p);
  CHECK(made["keyframes"][0]["dropped"] == true);
  bool said = false;
  for (const json &warn : made.value("warnings", json::array()))
    said = said || warn.get<std::string>().find("changed the room") != std::string::npos;
  CHECK(said);
  clip = ok(e, "project.get", {{"project", project}, {"id", made["clip"]}})["object"]["media_ref"]["inputs"];
  CHECK(!clip.contains("keyframes"));
  // The seconds given: at those.
  p = base;
  p["keyframes"] = json::array({2.0});
  made = ok(e, "shot.generate", p);
  CHECK(made["keyframes"][0]["seconds"] == 2.0);
  p["keyframes"] = json::array({0.1});
  CHECK(err(e, "shot.generate", p).rule == "E_PARAM");
  p["keyframes"] = "sometimes";
  CHECK(err(e, "shot.generate", p).rule == "E_PARAM");
  // gen.create_clip takes them for a model that does, and checks them.
  CHECK(err(e, "gen.create_clip", {{"project", project}, {"prompt", "x"}, {"model", "attome-mock"}, {"keyframes", {{{"path", key_path}}}}}).rule == "E_PARAM");
  ok(e, "gen.create_clip", {{"project", project}, {"prompt", "x"}, {"model", "attome-mock"}, {"keyframes", {{{"path", key_path}, {"at", 1.5}}}}});

  // A room in front of a camera outside it: its floor goes on to the bottom of the frame. A street does not.
  ok(e, "scene.create", {{"project", project}, {"name", "Rooms"},
                         {"place", json::array({{{"entry", "Kitchen"}, {"position", {0, 0, 0.5}}, {"turn", 180}}, {{"entry", "Table"}, {"position", {0, 0, 0}}}})}});
  ok(e, "shot.create", {{"project", project}, {"scene", "Rooms"}, {"name", "Room wide"}, {"prompt", "A kitchen."}, {"camera", camera["camera"]}});
  const auto bottom_luma = [&](const json &r) {
    const auto still_pic = atm::media::read_still(r["colour"].get<std::string>(), 0, 0);
    REQUIRE(still_pic);
    return int(still_pic->nv12[size_t(still_pic->height - 2) * size_t(still_pic->width) + size_t(still_pic->width / 2)]);
  };
  const json room = ok(e, "shot.render", {{"project", project}, {"shot", "Room wide"}});
  CHECK(room.value("room_reaches_camera", false));
  ok(e, "shot.create", {{"project", project}, {"scene", "Round"}, {"name", "Bare"}, {"prompt", "A kitchen."}, {"camera", camera["camera"]}});
  const json bare = ok(e, "shot.render", {{"project", project}, {"shot", "Bare"}, {"floor_lines", false}});
  const json room_plain = ok(e, "shot.render", {{"project", project}, {"shot", "Room wide"}, {"floor_lines", false}});
  CHECK(bottom_luma(room_plain) != bottom_luma(bare)); // the room's floor colour, not the grey ground
  ok(e, "scene.create", {{"project", project}, {"name", "Streets"},
                         {"place", json::array({{{"entry", "Street"}, {"position", {0, 0, 0.5}}}, {{"entry", "Table"}, {"position", {0, 0, 0}}}})}});
  ok(e, "shot.create", {{"project", project}, {"scene", "Streets"}, {"name", "Street wide"}, {"prompt", "A street."}, {"camera", camera["camera"]}});
  const json street = ok(e, "shot.render", {{"project", project}, {"shot", "Street wide"}});
  CHECK(!street.contains("room_reaches_camera"));
  bool bottom_said = false;
  for (const json &warn : street.value("warnings", json::array()))
    bottom_said = bottom_said || warn.get<std::string>().find("bare ground in front of Street") != std::string::npos;
  CHECK(bottom_said);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: keyframes that do not jump: the lead-in, none when she starts behind, her old spot checked (Step 16)", "[world][gpu][gen]") {
  const json cast = {{"chr_mara", {{"name", "Mara"}, {"kind", "character"}}},
                     {"chr_table", {{"name", "Table"}, {"kind", "prop"}, {"stand_in", {{"shape", "table"}, {"size_m", {1.4, 0.75, 0.8}}}}}}};
  const json camera = {{"camera", {{"position", {0, 1.6, -6}}, {"target", {0, 1.0, 0.5}}, {"lens_mm", 28}}}};
  const json scene = {{"placements",
                       {{"plc_table", {{"entry", "chr_table"}, {"position", {0, 0, 0}}}},
                        {"plc_mara", {{"entry", "chr_mara"}, {"position", {-2.6, 0, -0.2}},
                                      {"end", {{"position", {2.6, 0, 1.1}}, {"via", {{-1.2, 0, 1.0}, {1.2, 0, 1.0}}}}}}}}}};
  // The lead-in: halfway from the start of her walk to the moment behind.
  json times = atm::gen::keyframe_times(scene, camera, cast, 6.0);
  REQUIRE(times.size() == 2);
  CHECK(times[0].value("lead", false));
  CHECK(times[0]["words"] == "Mara, walking towards the table.");
  CHECK(!times[1].value("lead", false));
  CHECK(std::abs(times[0]["t"].get<double>() - times[1]["t"].get<double>() / 2.0) < 0.03);
  CHECK(atm::gen::keyframe_times(scene, camera, cast, 6.0, false).size() == 1);
  CHECK(atm::gen::keyframe_times(scene, camera, cast, 3.0).size() == 1); // 1.3 s to get there: no lead-in
  json three = scene; // two behind and a lead-in at most
  three["placements"]["plc_t2"] = {{"entry", "chr_table"}, {"position", {-2.2, 0, 0}}};
  three["placements"]["plc_t3"] = {{"entry", "chr_table"}, {"position", {2.2, 0, 0}}};
  three["placements"]["plc_mara"] = {{"entry", "chr_mara"}, {"position", {-4.5, 0, 1.0}}, {"end", {{"position", {4.5, 0, 1.0}}}}};
  CHECK(atm::gen::keyframe_times(three, camera, cast, 10.0).size() <= 3);
  // Starting behind the table and going round it: none, and why.
  json around = scene;
  around["placements"]["plc_mara"] = {{"entry", "chr_mara"}, {"position", {-1.6, 0, 1.0}},
                                      {"end", {{"position", {1.6, 0, -1.6}}, {"via", {{1.2, 0, 1.0}, {1.3, 0, -0.6}}}}}};
  std::vector<std::string> notes;
  CHECK(atm::gen::keyframe_times(around, camera, cast, 6.0, true, &notes).empty());
  REQUIRE(notes.size() == 1);
  CHECK(notes[0] == "Mara starts behind the table: no keyframe.");

  _putenv_s("ATTOME_MOCK_ENGINE", "1");
  struct Unset {
    ~Unset() { _putenv_s("ATTOME_MOCK_ENGINE", ""); }
  } unset;
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-keys16");
  fs::create_directories(dir);
  atm::api::EngineConfig cfg;
  cfg.models_dir = (dir / "models").string();
  cfg.providers = {std::make_shared<atm::api::MockProvider>()};
  Engine e(cfg);
  const std::string project = (dir / "Film.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}, {"canvas", "320x176"}});
  ok(e, "character.create", {{"project", project}, {"name", "Mara"}, {"description", "a woman in a red coat"}});
  ok(e, "character.create", {{"project", project}, {"name", "Table"}, {"kind", "prop"}, {"description", "a wooden table"}});
  ok(e, "character.update", {{"project", project}, {"character", "Table"}, {"stand_in", {{"shape", "table"}, {"size_m", {1.4, 0.75, 0.8}}}}});
  ok(e, "scene.create", {{"project", project}, {"name", "Round"}, {"place", json::array({{{"entry", "Table"}, {"position", {0, 0, 0}}}})}});
  ok(e, "scene.update", {{"project", project}, {"scene", "Round"},
                         {"place", json::array({{{"entry", "Mara"}, {"position", {-2.6, 0, -0.2}}, {"turn", 90},
                                                 {"end", {{"position", {2.6, 0, 1.1}}, {"via", {{-1.2, 0, 1.0}, {1.2, 0, 1.0}}}}}}})}});
  ok(e, "shot.create", {{"project", project}, {"scene", "Round"}, {"name", "Round"}, {"prompt", "A kitchen."}, {"camera", camera["camera"]}});
  auto drawn = e.call("shot.render", {{"project", project}, {"shot", "Round"}});
  if (!drawn && drawn.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("No graphics card that draws here: the keyframes are not checked.");
    std::error_code ec;
    fs::remove_all(dir, ec);
    return;
  }
  REQUIRE(drawn);
  json p = {{"project", project}, {"shot", "Round"}, {"run", false}, {"model", "attome-mock"}, {"retries", 0}, {"keyframes", "auto"}};
  json made = ok(e, "shot.generate", p);
  REQUIRE(made["keyframes"].size() == 2);
  CHECK(made["keyframes"][0].value("lead", false));
  CHECK(made["keyframes"][0]["checks"].contains("old_change")); // her old spot looked at
  for (const json &k : made["keyframes"]) {
    CHECK(!k.value("dropped", false));
    CHECK(!k.value("made_again", false)); // the start picture's old spot is filled: she is gone from it
  }
  json clip = ok(e, "project.get", {{"project", project}, {"id", made["clip"]}})["object"]["media_ref"]["inputs"];
  REQUIRE(clip["keyframe_at"].size() == 2);
  CHECK(clip["keyframe_at"][0].get<double>() < clip["keyframe_at"][1].get<double>());
  // Still there (here: any likeness counts): made once more with the next seed, then not used, and said.
  p["keyframe_still"] = 1000.0;
  p["new_keyframes"] = true;
  made = ok(e, "shot.generate", p);
  for (const json &k : made["keyframes"])
    if (k["checks"].contains("old_change")) {
      CHECK(k.value("made_again", false));
      CHECK(k["dropped_why"] == "she would be there twice");
    }
  bool said = false;
  for (const json &warn : made.value("warnings", json::array()))
    said = said || warn.get<std::string>().find("would show her twice") != std::string::npos;
  CHECK(said);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("world: a person without a model stands in the guides as a figure in their colours and pose, and the words say the pose", "[world][gpu]") {
  World w;
  // The stand-in as the Tools keep it: given fields over the defaults, colours one by one, null back to the defaults.
  w.call("character.update", {{"character", "Mio"}, {"stand_in", {{"height_m", 1.6}, {"hair", "long"}, {"colours", {{"top", "#a51c1a"}}}}}});
  json mio = w.call("character.get", {{"character", "Mio"}});
  CHECK(mio["stand_in"]["height_m"] == 1.6);
  CHECK(mio["stand_in"]["colours"]["top"] == "#a51c1a");
  CHECK(mio["stand_in"]["colours"]["skin"] == atm::gen::stand_in_spec(json::object())["colours"]["skin"]);
  w.call("character.update", {{"character", "Mio"}, {"stand_in", {{"colours", {{"hair", "#3e281c"}}}}}});
  mio = w.call("character.get", {{"character", "Mio"}});
  CHECK(mio["stand_in"]["colours"]["top"] == "#a51c1a"); // kept
  CHECK(mio["stand_in"]["colours"]["hair"] == "#3e281c");
  CHECK(w.fails("character.update", {{"character", "Mio"}, {"stand_in", {{"build", "huge"}}}}).rule == "G_CAST");
  CHECK(w.call("character.get", {{"character", "Chair"}})["stand_in"]["shape"] == "chair"); // a prop has a shape, guessed from its name

  // The figure as a file: one part per colour, as tall as asked, a new file for another pose.
  const fs::path project_dir = u8path(w.project);
  const std::string standing = atm::gen::stand_in_file(project_dir, mio, "standing"), sitting = atm::gen::stand_in_file(project_dir, mio, "sitting");
  REQUIRE_FALSE(standing.empty());
  CHECK(standing != sitting);
  CHECK(atm::gen::stand_in_file(project_dir, mio, "standing") == standing); // made once
  auto model = atm::gpu::load_gltf(standing);
  REQUIRE(model);
  CHECK(model->parts.size() == 6); // skin, hair, eyes, top, bottom, shoes
  const auto box = atm::gpu::bounds(model->mesh);
  CHECK(std::abs(box[1].y - 1.6f) < 0.01f); // to the top of the hair
  CHECK(box[0].y > -0.01f);
  auto seated = atm::gpu::load_gltf(sitting);
  REQUIRE(seated);
  CHECK(atm::gpu::bounds(seated->mesh)[1].y < box[1].y - 0.3f);

  // In a scene: a pose kept on the placement, listed, changed with move.
  write_box_glb(w.dir / "chair.glb", 0.5f, 0.45f, 0.5f);
  w.call("character.update", {{"character", "Chair"}, {"model", (w.dir / "chair.glb").string()}});
  const json scene = w.call("scene.create", {{"name", "Pier"},
                                             {"place", json::array({{{"entry", "Mio"}, {"position", {0, 0, 0}}, {"pose", "sitting"}},
                                                                    {{"entry", "Chair"}, {"position", {0.1, 0, -0.3}}}})}});
  const std::string plc = (*placement_of(scene, "Mio"))["id"];
  CHECK((*placement_of(scene, "Mio"))["pose"] == "sitting");
  CHECK(w.fails("scene.update", {{"scene", "Pier"}, {"move", json::array({{{"placement", plc}, {"pose", "flying"}}})}}).code == atm::ErrorCode::InvalidArgument);
  w.call("shot.create", {{"scene", "Pier"}, {"name", "Wide"}});
  auto r = w.engine->call("shot.render", {{"project", w.project}, {"shot", "Wide"}, {"width", 320}, {"height", 180}});
  if (!r && r.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << r.error().message);
    return;
  }
  REQUIRE(r);
  INFO(r->dump(2));
  const json seat = *placement_of(*r, "Mio");
  CHECK((*r)["poses"] == "Mio sits on the chair."); // said first in the prompts, the seat named
  CHECK(atm::gen::pose_sentence("Mio", "sitting", "Grandpa's Chair") == "Mio sits on Grandpa's Chair.");
  CHECK(atm::gen::pose_sentence("Mio", "standing").empty());
  CHECK(seat["in_frame"] == true); // drawn, though Mio has no model
  CHECK(seat["framing"].get<std::string>().find("Mio is in the middle of the frame, sitting, ") == 0);
  w.call("scene.update", {{"scene", "Pier"}, {"move", json::array({{{"placement", plc}, {"pose", "standing"}}})}});
  const json stood_render = w.call("shot.render", {{"shot", "Wide"}, {"width", 320}, {"height", 180}});
  const json stood = *placement_of(stood_render, "Mio");
  CHECK(stood_render["poses"] == "");
  CHECK(stood["framing"].get<std::string>().find("sitting") == std::string::npos);
  CHECK(stood["box"][1].get<double>() < seat["box"][1].get<double>() - 0.03); // standing, the head is higher in the frame
  w.undo();
  CHECK((*placement_of(w.call("scene.get", {{"scene", "Pier"}}), "Mio"))["pose"] == "sitting");
  // A model of its own wins over the stand-in.
  write_box_glb(w.dir / "mio.glb", 0.5f, 1.7f, 0.3f);
  w.call("character.update", {{"character", "Mio"}, {"model", (w.dir / "mio.glb").string()}});
  CHECK(w.call("character.get", {{"character", "Mio"}})["stand_in"].is_null());
}

TEST_CASE("world: a thing or a place without a model stands in as a simple shape of its size (Step 7)", "[world]") {
  // The guess from the words, once, when the entry is made.
  using atm::gen::guess_stand_in;
  CHECK(guess_stand_in("prop", "Bench", "") == json{{"shape", "bench"}});
  CHECK(guess_stand_in("prop", "Lamp post", "an iron lamp post")["lamp"] == true);
  CHECK(guess_stand_in("prop", "Lamp post", "an iron lamp post")["colour"] == "#3a3d42");
  CHECK(guess_stand_in("prop", "Old bus", "")["size_m"] == json::array({11.0, 3.2, 2.55}));
  CHECK(guess_stand_in("prop", "Carpet", "a red carpet") == json{{"colour", "#a51c1a"}}); // "car" is not inside "carpet"
  CHECK(guess_stand_in("prop", "Benches", "")["shape"] == "bench");
  CHECK(guess_stand_in("prop", "Lamp", "a brass oil lamp")["shape"] == "cylinder"); // a lamp is small...
  CHECK(guess_stand_in("prop", "Lamp", "a street lamp by the quay")["shape"] == "post"); // ...unless the words say a street lamp
  CHECK(guess_stand_in("prop", "Table", "with a lamp on it")["shape"] == "table");     // the name first
  CHECK(guess_stand_in("prop", "Thing", "") == json::object());
  CHECK(guess_stand_in("location", "Kitchen", "")["shape"] == "room");
  CHECK(guess_stand_in("location", "Harbour road", "")["shape"] == "street");
  CHECK(guess_stand_in("location", "Beach", "")["shape"] == "ground");
  CHECK(guess_stand_in("character", "Car", "") == json::object());

  World w;
  // The Tools: the guess is kept on the entry; a new shape without a size takes the shape's size; the rules per kind.
  w.call("character.create", {{"name", "Bench"}, {"kind", "prop"}, {"description", "a wooden park bench"}});
  json bench = w.call("character.get", {{"character", "Bench"}});
  CHECK(bench["stand_in"]["shape"] == "bench");
  CHECK(bench["stand_in"]["size_m"] == json::array({1.6, 0.85, 0.5}));
  CHECK(bench["stand_in"]["colour"] == "#8b5a2b");
  w.call("character.update", {{"character", "Bench"}, {"stand_in", {{"size_m", {2.0, 0.9, 0.6}}}}});
  CHECK(w.call("character.get", {{"character", "Bench"}})["stand_in"]["size_m"] == json::array({2.0, 0.9, 0.6}));
  w.call("character.update", {{"character", "Bench"}, {"stand_in", {{"shape", "table"}}}});
  bench = w.call("character.get", {{"character", "Bench"}});
  CHECK(bench["stand_in"]["shape"] == "table");
  CHECK(bench["stand_in"]["size_m"] == json::array({1.2, 0.75, 0.8}));
  CHECK(bench["stand_in"]["colour"] == "#8b5a2b"); // kept
  w.call("character.update", {{"character", "Bench"}, {"stand_in", {{"shape", "bench"}}}});
  CHECK(w.fails("character.update", {{"character", "Bench"}, {"stand_in", {{"shape", "sofa"}}}}).rule == "G_CAST");
  CHECK(w.fails("character.update", {{"character", "Bench"}, {"stand_in", {{"size_m", {0.0, 1.0, 1.0}}}}}).rule == "G_CAST");
  CHECK(w.fails("character.update", {{"character", "Bench"}, {"stand_in", {{"height_m", 1.7}}}}).rule == "G_CAST"); // a person's field
  CHECK(w.fails("character.update", {{"character", "Mio"}, {"stand_in", {{"shape", "bench"}}}}).rule == "G_CAST");   // a thing's field
  // What is given at the start goes over the guess.
  w.call("character.create", {{"name", "Grey bench"}, {"kind", "prop"}, {"stand_in", {{"colour", "#8a8a8a"}}}});
  CHECK(w.call("character.get", {{"character", "Grey bench"}})["stand_in"]["shape"] == "bench");
  CHECK(w.call("character.get", {{"character", "Grey bench"}})["stand_in"]["colour"] == "#8a8a8a");
  // Another kind: the stand-in of the old kind goes; a place gets one guessed.
  w.call("character.create", {{"name", "Old street"}, {"kind", "prop"}});
  w.call("character.update", {{"character", "Old street"}, {"kind", "location"}});
  CHECK(w.call("character.get", {{"character", "Old street"}})["stand_in"]["shape"] == "street");
  // The rules of the whole project.
  CHECK(atm::gen::stand_in_problem(json{{"shape", "car"}, {"colour", "red"}}, nullptr, "prop") != "");
  CHECK(atm::gen::stand_in_problem(json{{"shape", "room"}, {"colours", {{"walls", "#ffffff"}}}}, nullptr, "location") == "");
  CHECK(atm::gen::stand_in_problem(json{{"colours", {{"sky", "#ffffff"}}}}, nullptr, "location") != "");

  // The files: each shape stands on the ground and is the size asked, to a centimetre.
  const auto load = [&](const std::vector<uint8_t> &glb, const std::string &name) {
    const fs::path file = w.dir / (name + ".glb");
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char *>(glb.data()), std::streamsize(glb.size()));
    return atm::gpu::load_gltf(file.string());
  };
  for (const std::string_view shape : atm::gen::kThingShapes) {
    const json spec = {{"shape", shape}, {"size_m", {1.3, 0.9, 0.7}}, {"colour", "#336699"}, {"lamp", shape == "post"}};
    auto model = load(atm::gen::thing_glb(spec), "thing_" + std::string(shape));
    INFO(shape);
    REQUIRE(model);
    const auto box = atm::gpu::bounds(model->mesh);
    CHECK(std::abs(box[0].y) < 0.011f);
    CHECK(std::abs(box[1].y - 0.9f) < 0.011f);
    if (shape != "post" && shape != "door") { // a post is a pole with its lamp, a door has a handle
      CHECK(std::abs(box[1].x - box[0].x - 1.3f) < 0.011f);
      CHECK(std::abs(box[1].z - box[0].z - 0.7f) < 0.011f);
    }
    CHECK(model->parts.front().color[2] > model->parts.front().color[0]); // blue: its colour
  }
  for (const std::string_view shape : atm::gen::kPlaceShapes) {
    auto model = load(atm::gen::place_glb({{"shape", shape}, {"size_m", {10, 3, 8}}}), "place_" + std::string(shape));
    INFO(shape);
    REQUIRE(model);
    CHECK(model->parts.size() == (shape == "ground" ? 1u : 2u));
  }

  // In a shot: the bench is drawn where it stands and named in the framing; a real model wins over the stand-in.
  w.call("scene.create", {{"name", "Park"}, {"place", json::array({{{"entry", "Bench"}, {"position", {0, 0, 0}}}})}});
  w.call("shot.create", {{"scene", "Park"}, {"name", "Close"}, {"camera", {{"position", {0, 0.8, 4}}, {"target", {0, 0.4, 0}}, {"lens_mm", 35}}}});
  auto r = w.engine->call("shot.render", {{"project", w.project}, {"shot", "Close"}, {"width", 320}, {"height", 180}});
  if (!r && r.error().code == atm::ErrorCode::WorkerUnavailable) {
    WARN("no GPU raster here: " << r.error().message);
    return;
  }
  REQUIRE(r);
  REQUIRE((*r)["placements"].size() == 1);
  const json &drawn = (*r)["placements"][0];
  CHECK_FALSE(drawn.contains("not_drawn"));
  CHECK(drawn["in_frame"] == true);
  CHECK(drawn["covers"].get<double>() > 0.05);
  CHECK((*r)["framing"].get<std::string>().find("Bench") != std::string::npos);
  CHECK(fs::exists(u8path(w.project) / ".attome" / "stand_ins"));
  bool thing_file = false;
  for (const auto &f : fs::directory_iterator(u8path(w.project) / ".attome" / "stand_ins"))
    thing_file = thing_file || f.path().filename().string().rfind("thing_bench_", 0) == 0;
  CHECK(thing_file);
  // The layout of the shot changes with the stand-in (a new first frame is made for a new size or colour).
  const auto layout = [&] {
    const json scenes = w.engine->call("project.get", {{"project", w.project}, {"id", w.call("scene.get", {{"scene", "Park"}})["id"]}}).value();
    json cast = json::object();
    for (const char *who : {"Bench", "Mio"}) {
      const std::string id = w.call("character.get", {{"character", who}})["id"];
      cast[id] = w.engine->call("project.get", {{"project", w.project}, {"id", id}}).value()["object"];
    }
    const json scene = scenes.contains("object") ? scenes["object"] : scenes;
    const json &shots = scene["shots"];
    return atm::gen::shot_layout(scene, shots.begin().value(), cast);
  };
  const std::string layout_before = layout();
  w.call("character.update", {{"character", "Bench"}, {"stand_in", {{"colour", "#204060"}}}});
  CHECK(layout() != layout_before);
  // Undo takes the colour back.
  w.call("project.undo", json::object());
  CHECK(w.call("character.get", {{"character", "Bench"}})["stand_in"]["colour"] == "#8b5a2b");
  // A set that is a place: drawn round everything.
  w.call("character.create", {{"name", "Kitchen"}, {"kind", "location"}});
  w.call("scene.update", {{"scene", "Park"}, {"set", "Kitchen"}});
  CHECK(w.engine->call("shot.render", {{"project", w.project}, {"shot", "Close"}, {"width", 320}, {"height", 180}}));
  bool place_file = false;
  for (const auto &f : fs::directory_iterator(u8path(w.project) / ".attome" / "stand_ins"))
    place_file = place_file || f.path().filename().string().rfind("place_room_", 0) == 0;
  CHECK(place_file);
}
