// The World of a project: scenes that place the cast (scene.*), shots that are cameras on a scene (shot.*), their rules, and
// what happens to them when an entry of the cast is taken away.
#include <catch2/catch_test_macros.hpp>

#include <filesystem>

#include "atm/api/engine.hpp"
#include "atm/base/id.hpp"
#include "atm/gen/world.hpp"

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
