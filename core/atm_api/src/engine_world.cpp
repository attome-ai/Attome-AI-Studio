// The World of a project (atm_gen world.hpp): the Tools that make, change and remove scenes (where the entries of the cast
// stand) and shots (a camera on a scene). Every change is one project edit, so Undo takes it back.
#include <cmath>

#include "atm/gen/cast.hpp"
#include "atm/gen/stand_in.hpp"
#include "atm/gen/world.hpp"
#include "engine_impl.hpp"

namespace atm::api {
namespace {

const json &object_at(const json &owner, const char *key) {
  static const json none = json::object();
  const auto it = owner.is_object() ? owner.find(key) : owner.end();
  return owner.is_object() && it != owner.end() && it->is_object() ? *it : none;
}

bool is_point(const json &v) {
  if (!v.is_array() || v.size() != 3)
    return false;
  for (const json &n : v)
    if (!n.is_number() || !std::isfinite(n.get<double>()))
      return false;
  return true;
}

bool is_degrees(const json &v) { return v.is_number() && std::isfinite(v.get<double>()); }

tl::unexpected<Error> world_error(std::string message, std::string hint) {
  return fail(ErrorCode::InvalidArgument, "G_WORLD", std::move(message), {}, std::move(hint));
}

tl::unexpected<Error> no_scene(const std::string &who) {
  return fail(ErrorCode::UnknownId, "G_WORLD", "\"" + who + "\" is not a scene of the project.", {}, "See the scenes with scene.list, or make one with scene.create.");
}

// A shot as the Tools give it: its name, camera, prompt (what happens in it), its sound, its first frame, the clip made from it
// and the clip of its made sound.
json listed_shot(const std::string &id, const json &shot, const json &scene, const json &cast) {
  json out = {{"id", id}, {"name", shot.value("name", std::string())}, {"camera", shot.value("camera", json::object())},
              {"prompt", shot.value("prompt", std::string())}, {"sound", gen::shot_sound(scene, shot)}};
  for (const char *key : {"clip", "sound_clip"})
    if (shot.value(key, json()).is_string())
      out[key] = shot[key];
  for (const char *key : {"frame", "end_frame", "camera_end"})
    if (shot.value(key, json()).is_object())
      out[key] = shot[key];
  if (shot.value("keyframes", json()).is_array()) // World Step 15
    out["keyframes"] = shot["keyframes"];
  if (gen::camera_moves(shot))
    out["move"] = gen::camera_move_words(shot, 5.0);
  if (gen::camera_follows(shot)) { // Step 12: whom it follows, how, and the follow in words at the shot's length
    out["follow"] = shot["follow"];
    if (const std::string words = gen::camera_follow_words(scene, shot, cast, gen::shot_seconds(scene, shot)); !words.empty())
      out["move"] = words;
  }
  if (shot.value("span", json()).is_array())
    out["span"] = shot["span"];
  if (const std::string action = gen::action_words(scene, shot, cast, 5.0); !action.empty())
    out["action"] = action; // the scene's action in its span, as words at 5 s
  if (const json lines = gen::shot_lines(scene, shot); !lines.empty()) { // the lines it carries (Step 11), and the length they need
    json ids = json::array();
    for (const json &line : lines)
      ids.push_back(line["id"]);
    out["lines"] = std::move(ids);
    out["line_seconds"] = gen::lines_seconds(lines);
  }
  return out;
}

// A thing placed in the scene (a prop), by its plc_ ID or the name of its cast entry.
Result<std::string> thing_in(const json &scene, const json &cast, const json &given, const char *param) {
  const json &placements = object_at(scene, "placements");
  const auto thing = [&](const json &p) { return object_at(cast, p.value("entry", std::string()).c_str()).value("kind", std::string()) == "prop"; };
  if (given.is_string()) {
    const std::string what = given.get<std::string>();
    if (placements.contains(what) && thing(placements[what]))
      return what;
    if (const std::string chr = gen::cast_id(cast, what); !chr.empty())
      for (auto p = placements.begin(); p != placements.end(); ++p)
        if (p->value("entry", std::string()) == chr && thing(*p))
          return p.key();
  }
  return bad_param(param, "must be a thing placed in the scene: a plc_ ID from scene.get, or the name of a prop of the cast placed in it");
}

Result<std::string> person_in(const json &scene, const json &cast, const json &given, const char *param);

// Where a placement ends (Steps 10 and 13), laid over the end it has (or over its start): {position?, turn?, pose?, via?, take?,
// leave?}; null takes via, take or leave away.
Result<json> placement_end(json base, const json &given, const json &scene, const json &cast) {
  if (!given.is_object())
    return bad_param("end", "must be {position?, turn?, pose?, via?, take?, leave?}, or null when it does not move");
  if (given.contains("position")) {
    if (!is_point(given["position"]))
      return bad_param("position", "must be three numbers, x, y and z in metres");
    base["position"] = given["position"];
  }
  if (given.contains("turn")) {
    if (!is_degrees(given["turn"]))
      return bad_param("turn", "must be a number of degrees");
    base["turn"] = given["turn"];
  }
  if (given.contains("pose")) {
    if (!given["pose"].is_string() || !gen::known_pose(given["pose"].get<std::string>()))
      return bad_param("pose", "must be standing, walking, sitting, arms_crossed, hand_raised, hand_to_face or looking_down");
    base["pose"] = given["pose"];
  }
  if (given.contains("via")) { // the points walked through (Step 13)
    const json &via = given["via"];
    if (via.is_null() || (via.is_array() && via.empty()))
      base.erase("via");
    else {
      bool ok = via.is_array() && via.size() <= 8;
      for (const json &v : ok ? via : json::array())
        ok = ok && is_point(v);
      if (!ok)
        return bad_param("via", "must be a list of up to 8 points [x, y, z] in metres, walked through in order; null for a straight walk");
      base["via"] = via;
    }
  }
  if (given.contains("take")) {
    if (given["take"].is_null())
      base.erase("take");
    else {
      ATM_TRY(std::string thing, thing_in(scene, cast, given["take"], "take"));
      base["take"] = thing;
    }
  }
  if (given.contains("leave")) {
    const json &leave = given["leave"];
    if (leave.is_null() || leave == "keep")
      base.erase("leave");
    else if (leave == "put")
      base["leave"] = "put";
    else if (leave.is_object() && leave.contains("give")) {
      ATM_TRY(std::string to, person_in(scene, cast, leave["give"], "give"));
      base["leave"] = {{"give", to}};
    } else
      return bad_param("leave", "must be \"put\" (puts it down), {\"give\": a person placed in the scene} (hands it over), or null (keeps it)");
  }
  return base;
}

// The part of the action a shot shows: [from, to], 0 to 1, from before to.
bool span_ok(const json &v) {
  return v.is_array() && v.size() == 2 && v[0].is_number() && v[1].is_number() && v[0].get<double>() >= 0.0 && v[1].get<double>() <= 1.0 &&
         v[0].get<double>() < v[1].get<double>();
}

bool shot_sound_ok(const json &v) { return v.is_string() && (v == "none" || v == "model" || v == "made"); }

// A scene as the Tools give it: its placements with the name and kind of what they stand for, its shots in their order.
json listed_scene(const std::string &id, const json &scene, const json &cast) {
  const auto entry_of = [&](const std::string &chr) -> const json & {
    return object_at(cast, chr.c_str());
  };
  json set = nullptr;
  if (const std::string sid = scene.value("set", json()).is_string() ? scene["set"].get<std::string>() : std::string(); !sid.empty())
    set = {{"id", sid}, {"name", entry_of(sid).value("name", std::string())}};
  json placements = json::array();
  for (auto p = object_at(scene, "placements").begin(); p != object_at(scene, "placements").end(); ++p) {
    const std::string chr = p->value("entry", std::string());
    placements.push_back({{"id", p.key()},
                          {"entry", chr},
                          {"name", entry_of(chr).value("name", std::string())},
                          {"kind", entry_of(chr).value("kind", std::string("character"))},
                          {"position", p->value("position", json::array({0.0, 0.0, 0.0}))},
                          {"turn", p->value("turn", 0.0)},
                          {"pose", p->value("pose", std::string("standing"))}});
    if (p->value("end", json()).is_object())
      placements.back()["end"] = (*p)["end"];
    if (p->value("holds", json()).is_string())
      placements.back()["holds"] = (*p)["holds"];
  }
  json shots = json::array();
  const json &all = object_at(scene, "shots");
  for (const json &sid : scene.value("shot_order", json::array()))
    if (sid.is_string() && all.contains(sid.get<std::string>())) {
      const json &shot = all[sid.get<std::string>()];
      shots.push_back(listed_shot(sid.get<std::string>(), shot, scene, cast));
    }
  json out = {{"id", id}, {"name", scene.value("name", std::string())}, {"set", std::move(set)}, {"placements", std::move(placements)}, {"shots", std::move(shots)}};
  if (scene.value("lines", json()).is_array() && !scene["lines"].empty()) { // what is said (Step 11), with the names of who says it and to whom
    json lines = json::array();
    const auto name_of = [&](const std::string &pid) { return entry_of(object_at(object_at(scene, "placements"), pid.c_str()).value("entry", std::string())).value("name", std::string()); };
    for (const json &line : scene["lines"]) {
      json one = line;
      one["who_name"] = name_of(line.value("who", std::string()));
      if (const std::string to = gen::listener_of(scene, cast, line); !to.empty()) {
        one["listener"] = to; // the one it is said to: its `to`, else the one the speaker faces
        one["listener_name"] = name_of(to);
      }
      lines.push_back(std::move(one));
    }
    out["lines"] = std::move(lines);
  }
  return out;
}

// A person placed in the scene, by placement ID or by the name or ID of their cast entry (its first placement): who says a line, or
// who it is said to (Step 11).
Result<std::string> person_in(const json &scene, const json &cast, const json &given, const char *param) {
  const json &placements = object_at(scene, "placements");
  const auto person = [&](const json &p) { return object_at(cast, p.value("entry", std::string()).c_str()).value("kind", std::string("character")) == "character"; };
  if (given.is_string()) {
    const std::string what = given.get<std::string>();
    if (placements.contains(what) && person(placements[what]))
      return what;
    if (const std::string chr = gen::cast_id(cast, what); !chr.empty())
      for (auto p = placements.begin(); p != placements.end(); ++p)
        if (p->value("entry", std::string()) == chr && person(*p))
          return p.key();
  }
  return bad_param(param, "must be a person placed in the scene: a plc_ ID from scene.get, or the name of a person of the cast placed in it");
}

// A line laid over the line it was (or a new one): {who?, text?, tone?, language?, to?}; null takes tone, language or to away.
Result<json> line_of(json line, const json &scene, const json &cast, const json &given) {
  if (!given.is_object())
    return bad_param("lines", "each must be {who, text, tone?, language?, to?}");
  if (given.contains("who")) {
    ATM_TRY(std::string who, person_in(scene, cast, given["who"], "who"));
    line["who"] = who;
  }
  if (given.contains("text")) {
    if (!given["text"].is_string() || given["text"].get<std::string>().find_first_not_of(" \t\r\n") == std::string::npos)
      return bad_param("text", "must be the words that are said");
    line["text"] = given["text"];
  }
  for (const char *key : {"tone", "language"})
    if (given.contains(key)) {
      if (given[key].is_null() || (given[key].is_string() && given[key].get<std::string>().empty()))
        line.erase(key);
      else if (!given[key].is_string())
        return bad_param(key, "must be a text");
      else
        line[key] = given[key];
    }
  if (given.contains("to")) {
    if (given["to"].is_null())
      line.erase("to");
    else {
      ATM_TRY(std::string to, person_in(scene, cast, given["to"], "to"));
      line["to"] = to;
    }
  }
  if (!line.contains("who") || !line.contains("text"))
    return bad_param("add_line", "each new line needs who (a person placed in the scene) and text");
  if (line.contains("to") && line["to"] == line["who"])
    return bad_param("to", "must be another person than the one who says the line");
  return line;
}

// The lines a shot carries (Step 11): IDs of the scene's lines, kept in the scene's order.
Result<json> lines_param(const json &scene, const json &given) {
  if (!given.is_array())
    return bad_param("lines", "must be a list of the scene's line IDs (scene.get lists them), or null for none");
  for (const json &l : given) {
    bool found = false;
    for (const json &line : scene.value("lines", json::array()))
      found = found || (l.is_string() && line.value("id", std::string()) == l.get<std::string>());
    if (!found)
      return world_error(l.dump() + " is not a line of the scene.", "scene.get lists its lines with their IDs.");
  }
  json ordered = json::array();
  for (const json &line : scene.value("lines", json::array()))
    if (std::find(given.begin(), given.end(), line["id"]) != given.end())
      ordered.push_back(line["id"]);
  return ordered;
}

// The set a scene names: a location of the cast, by name or ID. Empty for null.
Result<std::string> set_of(const json &cast, const json &given) {
  if (given.is_null())
    return std::string();
  if (!given.is_string())
    return bad_param("set", "must be the name or ID of a location of the cast, or null");
  const std::string id = gen::cast_id(cast, given.get<std::string>());
  if (id.empty())
    return world_error("\"" + given.get<std::string>() + "\" is not in the cast.", "Add the place with character.create kind location, then name it as the set.");
  if (cast[id].value("kind", std::string("character")) != "location")
    return world_error(cast[id].value("name", id) + " is not a location, so it cannot be the set of a scene.",
                       "Give a cast entry of the kind location; people and things are placed with place.");
  return id;
}

bool pose_ok(const json &v) { return v.is_string() && gen::known_pose(v.get<std::string>()); }
tl::unexpected<Error> bad_pose() {
  return bad_param("pose", "must be standing, walking, sitting, arms_crossed, hand_raised, hand_to_face or looking_down");
}

// The scene with the placements a call adds, under their placeholders ("$new:p0", ...), so that what one of them holds, takes or gives
// (Step 13) may name another placed in the same call; the patch turns the placeholders into the new IDs.
json scene_with_new(json scene, const json &cast, const json &place) {
  if (!scene.value("placements", json()).is_object())
    scene["placements"] = json::object();
  for (size_t i = 0; i < place.size(); ++i) {
    const json &e = place[i].is_object() ? place[i].value("entry", json()) : place[i];
    if (e.is_string())
      if (const std::string id = gen::cast_id(cast, e.get<std::string>()); !id.empty())
        scene["placements"]["$new:p" + std::to_string(i)] = {{"entry", id}, {"position", place[i].is_object() ? place[i].value("position", json::array({0, 0, 0})) : json::array({0, 0, 0})}};
  }
  return scene;
}

// The ops that add placements: each without what it holds and its end first, then those (they may name a placement added before them in
// the same call, which must have its ID by then).
void add_placement_ops(json &ops, const std::string &parent, size_t i, json p, std::vector<json> &after) {
  const std::string ph = "$new:p" + std::to_string(i);
  for (const char *key : {"holds", "end"})
    if (p.contains(key)) {
      after.push_back({{"op", "add"}, {"path", ph + "/" + key}, {"value", p[key]}});
      p.erase(key);
    }
  ops.push_back({{"op", "add"}, {"path", parent + "/placements/" + ph}, {"value", std::move(p)}});
}

// One placement to add: {entry, position?, turn?, pose?}. `slot` places one without a position: in a row along x, 1 m apart.
Result<json> placement_of(const json &cast, const json &given, double slot, const json &scene) {
  const json &e = given.is_object() ? given.value("entry", json()) : given;
  if (!e.is_string())
    return bad_param("place", "items must be {entry, position?, turn?}, entry the name or ID of a cast entry");
  const std::string id = gen::cast_id(cast, e.get<std::string>());
  if (id.empty())
    return world_error("\"" + e.get<std::string>() + "\" is not in the cast.", "See who is there with character.list, or add it with character.create.");
  json p = {{"entry", id}, {"position", json::array({slot, 0.0, 0.0})}, {"turn", 0.0}};
  if (given.is_object()) {
    if (given.contains("position")) {
      if (!is_point(given["position"]))
        return bad_param("position", "must be three numbers, x, y and z in metres");
      p["position"] = given["position"];
    }
    if (given.contains("turn")) {
      if (!is_degrees(given["turn"]))
        return bad_param("turn", "must be a number of degrees");
      p["turn"] = given["turn"];
    }
    if (given.contains("pose")) {
      if (!pose_ok(given["pose"]))
        return bad_pose();
      if (given["pose"] != "standing")
        p["pose"] = given["pose"];
    }
    if (given.contains("end") && !given["end"].is_null()) {
      ATM_TRY(json end, placement_end(json::object(), given["end"], scene, cast));
      p["end"] = std::move(end);
    }
    if (given.contains("holds") && !given["holds"].is_null()) { // a thing in the hand from the start (Step 13)
      ATM_TRY(std::string thing, thing_in(scene, cast, given["holds"], "holds"));
      p["holds"] = thing;
    }
  }
  return p;
}

// A camera from what was given over what there is: position, target, lens_mm.
Result<json> camera_of(json camera, const json &given) {
  if (given.is_null())
    return camera;
  if (!given.is_object())
    return bad_param("camera", "must be {position?, target?, lens_mm?}");
  for (const char *key : {"position", "target"})
    if (given.contains(key)) {
      if (!is_point(given[key]))
        return bad_param(key, "must be three numbers, x, y and z in metres");
      camera[key] = given[key];
    }
  if (given.contains("lens_mm")) {
    const json &lens = given["lens_mm"];
    if (!lens.is_number() || !std::isfinite(lens.get<double>()) || lens.get<double>() < gen::kMinLensMm || lens.get<double>() > gen::kMaxLensMm)
      return bad_param("lens_mm", "must be a number from 4 to 1200");
    camera["lens_mm"] = lens;
  }
  if (camera.value("position", json()) == camera.value("target", json()))
    return world_error("The camera would look at the place it stands on.", "Put the target away from the position.");
  return camera;
}

// "add" for a field the object does not have, else "replace".
json set_field(const std::string &path, const json &owner, const char *key, json value) {
  return {{"op", owner.contains(key) ? "replace" : "add"}, {"path", path + "/" + key}, {"value", std::move(value)}};
}

// The shot a call names: params.shot (an ID, or a name) within params.scene when given.
Result<gen::ShotRef> shot_ref(const json &root, const json &params) {
  ATM_TRY(const std::string *who, string_param(params, "shot"));
  const json &scenes = object_at(root, "scenes");
  const std::string scene = params.value("scene", std::string());
  bool ambiguous = false;
  gen::ShotRef ref = gen::find_shot(scenes, *who, scene, &ambiguous);
  if (ambiguous)
    return world_error("Several shots are named \"" + *who + "\".", "Give the shot's sht_ ID, or the scene it is in.");
  if (ref.shot.empty())
    return fail(ErrorCode::UnknownId, "G_WORLD", "\"" + *who + "\" is not a shot" + (scene.empty() ? "" : " of the scene " + scene) + ".", {},
                "See the shots with shot.list, or make one with shot.create.");
  return ref;
}

} // namespace

  // scene.list {project}: every scene in order, with its placements and shots.
Result<json> Engine::Impl::scene_list(const json &params) {
  ATM_TRY(Project *pr, project(params));
  const json &root = pr->doc.root();
  const json &scenes = object_at(root, "scenes"), &cast = object_at(root, "cast");
  json out = json::array();
  for (const json &id : root.value("scene_order", json::array()))
    if (id.is_string() && scenes.contains(id.get<std::string>()))
      out.push_back(listed_scene(id.get<std::string>(), scenes[id.get<std::string>()], cast));
  return json{{"scenes", std::move(out)}};
}

  // scene.get {project, scene}: one scene, by its ID or name.
Result<json> Engine::Impl::scene_get(const json &params) {
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(const std::string *who, string_param(params, "scene"));
  const json &root = pr->doc.root();
  const std::string id = gen::scene_id(object_at(root, "scenes"), *who);
  if (id.empty())
    return no_scene(*who);
  return listed_scene(id, object_at(root, "scenes")[id], object_at(root, "cast"));
}

  // scene.create {project, name, set?, place?: [{entry, position?, turn?}]}: a new scene, last in the order.
Result<json> Engine::Impl::scene_create(const json &params) {
  ATM_PROFILE_SCOPE("api.scene_create");
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(const std::string *name, string_param(params, "name"));
  if (name->empty())
    return bad_param("name", "must not be empty");
  const json &root = pr->doc.root();
  const json &cast = object_at(root, "cast");
  if (!gen::scene_id(object_at(root, "scenes"), *name).empty())
    return world_error("The project already has a scene named \"" + *name + "\".", "Change it with scene.update, or pick another name.");
  json scene = {{"name", *name}, {"placements", json::object()}, {"shots", json::object()}, {"shot_order", json::array()}};
  if (params.contains("set")) {
    ATM_TRY(std::string set, set_of(cast, params["set"]));
    if (!set.empty())
      scene["set"] = set;
  }
  json ops = json::array({{{"op", "add"}, {"path", root.value("id", std::string()) + "/scenes/$new:s"}, {"value", std::move(scene)}}});
  if (params.contains("place")) {
    if (!params["place"].is_array())
      return bad_param("place", "must be a list of {entry, position?, turn?}");
    const json &place = params["place"];
    std::vector<json> after;
    for (size_t i = 0; i < place.size(); ++i) {
      ATM_TRY(json p, placement_of(cast, place[i], double(i) - double(place.size() - 1) / 2.0, scene_with_new(json::object(), cast, place)));
      add_placement_ops(ops, "$new:s", i, std::move(p), after);
    }
    for (json &op : after)
      ops.push_back(std::move(op));
  }
  ATM_TRY(json applied, project_patch({{"project", to_utf8(pr->dir)}, {"patch", {{"ops", std::move(ops)}, {"label", "Add the scene " + *name}}}}));
  const std::string id = applied["id_map"].value("$new:s", std::string());
  json out = listed_scene(id, object_at(pr->doc.root(), "scenes")[id], object_at(pr->doc.root(), "cast"));
  out["revision"] = applied["revision"];
  return out;
}

  // scene.update {project, scene, name?, set?, place?, move?, unplace?}: one edit. place adds placements ({entry, position?, turn?});
  // move changes them ({placement, position?, turn?}); unplace takes them out (a plc_ ID, or an entry: all of its placements).
Result<json> Engine::Impl::scene_update(const json &params) {
  ATM_PROFILE_SCOPE("api.scene_update");
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(const std::string *who, string_param(params, "scene"));
  const json &root = pr->doc.root();
  const json &scenes = object_at(root, "scenes"), &cast = object_at(root, "cast");
  const std::string id = gen::scene_id(scenes, *who);
  if (id.empty())
    return no_scene(*who);
  const json &scene = scenes[id];
  const json &placements = object_at(scene, "placements");
  json ops = json::array();
  std::vector<std::string> unplaced; // their lines go with them (Step 11)
  if (params.contains("name")) {
    if (!params["name"].is_string() || params["name"].get<std::string>().empty())
      return bad_param("name", "must be a text that is not empty");
    const std::string other = gen::scene_id(scenes, params["name"].get<std::string>());
    if (!other.empty() && other != id)
      return world_error("The project already has a scene named \"" + params["name"].get<std::string>() + "\".", "Pick another name.");
    ops.push_back(set_field(id, scene, "name", params["name"]));
  }
  if (params.contains("set")) {
    ATM_TRY(std::string set, set_of(cast, params["set"]));
    if (!set.empty())
      ops.push_back(set_field(id, scene, "set", set));
    else if (scene.contains("set"))
      ops.push_back({{"op", "remove"}, {"path", id + "/set"}});
  }
  if (params.contains("unplace")) {
    if (!params["unplace"].is_array())
      return bad_param("unplace", "must be a list of placement IDs or cast entries");
    for (const json &u : params["unplace"]) {
      if (!u.is_string())
        return bad_param("unplace", "must be a list of placement IDs or cast entries");
      const std::string what = u.get<std::string>();
      size_t taken = 0;
      if (placements.contains(what)) {
        ops.push_back({{"op", "remove"}, {"path", what}});
        unplaced.push_back(what);
        ++taken;
      } else if (const std::string chr = gen::cast_id(cast, what); !chr.empty()) {
        for (auto p = placements.begin(); p != placements.end(); ++p)
          if (p->value("entry", std::string()) == chr) {
            ops.push_back({{"op", "remove"}, {"path", p.key()}});
            unplaced.push_back(p.key());
            ++taken;
          }
      }
      if (taken == 0)
        return world_error("\"" + what + "\" is not placed in the scene " + scene.value("name", id) + ".", "See its placements with scene.get.");
    }
  }
  if (params.contains("move")) {
    if (!params["move"].is_array())
      return bad_param("move", "must be a list of {placement, position?, turn?, pose?, end?, holds?}");
    for (const json &m : params["move"]) {
      const std::string pid = m.is_object() ? m.value("placement", std::string()) : std::string();
      if (!placements.contains(pid))
        return world_error("\"" + pid + "\" is not a placement of the scene " + scene.value("name", id) + ".", "Give a plc_ ID from scene.get.");
      const json &p = placements[pid];
      if (m.contains("position")) {
        if (!is_point(m["position"]))
          return bad_param("position", "must be three numbers, x, y and z in metres");
        ops.push_back(set_field(pid, p, "position", m["position"]));
      }
      if (m.contains("turn")) {
        if (!is_degrees(m["turn"]))
          return bad_param("turn", "must be a number of degrees");
        ops.push_back(set_field(pid, p, "turn", m["turn"]));
      }
      if (m.contains("pose")) {
        if (!pose_ok(m["pose"]))
          return bad_pose();
        ops.push_back(set_field(pid, p, "pose", m["pose"]));
      }
      if (m.contains("end")) { // where it ends: laid over the end it has; null: it does not move
        if (m["end"].is_null()) {
          if (p.contains("end"))
            ops.push_back({{"op", "remove"}, {"path", pid + "/end"}});
        } else {
          ATM_TRY(json end, placement_end(p.value("end", json()).is_object() ? p["end"] : json::object(), m["end"], scene, cast));
          ops.push_back(set_field(pid, p, "end", std::move(end)));
        }
      }
      if (m.contains("holds")) { // a thing in the hand from the start (Step 13); null: nothing
        if (m["holds"].is_null()) {
          if (p.contains("holds"))
            ops.push_back({{"op", "remove"}, {"path", pid + "/holds"}});
        } else {
          ATM_TRY(std::string thing, thing_in(scene, cast, m["holds"], "holds"));
          ops.push_back(set_field(pid, p, "holds", thing));
        }
      }
    }
  }
  if (params.contains("place")) {
    if (!params["place"].is_array())
      return bad_param("place", "must be a list of {entry, position?, turn?}");
    const json &place = params["place"];
    std::vector<json> after;
    for (size_t i = 0; i < place.size(); ++i) {
      ATM_TRY(json p, placement_of(cast, place[i], double(i) - double(place.size() - 1) / 2.0, scene_with_new(scene, cast, place)));
      add_placement_ops(ops, id, i, std::move(p), after);
    }
    for (json &op : after)
      ops.push_back(std::move(op));
  }
  // The scene's lines (Step 11): added, changed, taken away and moved, kept as one list; the shots lose the lines that go.
  json lines = scene.value("lines", json()).is_array() ? scene["lines"] : json::array();
  json added = json::array();
  const auto line_at = [&](const json &given) -> long {
    const std::string lid = given.is_string() ? given.get<std::string>() : given.is_object() ? given.value("line", std::string()) : std::string();
    for (size_t i = 0; i < lines.size(); ++i)
      if (lines[i].value("id", std::string()) == lid)
        return long(i);
    return -1;
  };
  const bool lines_asked = params.contains("add_line") || params.contains("update_line") || params.contains("remove_line") ||
                           params.contains("move_line") || !unplaced.empty();
  for (const char *key : {"add_line", "update_line", "remove_line", "move_line"})
    if (params.contains(key) && !params[key].is_array())
      return bad_param(key, "must be a list");
  for (const json &given : params.value("update_line", json::array())) {
    const long i = line_at(given);
    if (i < 0)
      return world_error("\"" + (given.is_object() ? given.value("line", std::string()) : given.dump()) + "\" is not a line of the scene " + scene.value("name", id) + ".",
                         "scene.get lists its lines with their IDs.");
    json changed = given;
    changed.erase("line");
    ATM_TRY(json line, line_of(lines[size_t(i)], scene, cast, changed));
    lines[size_t(i)] = std::move(line);
  }
  for (const json &given : params.value("add_line", json::array())) {
    json fresh = given.is_object() ? given : json();
    const std::string after = fresh.is_object() ? fresh.value("after", std::string()) : std::string();
    if (fresh.is_object())
      fresh.erase("after");
    ATM_TRY(json line, line_of(json{{"id", new_id("lin")}}, scene, cast, fresh));
    added.push_back(line["id"]);
    const long at = after.empty() ? -1 : line_at(json(after));
    if (!after.empty() && at < 0)
      return world_error("\"" + after + "\" is not a line of the scene " + scene.value("name", id) + ".", "Give after as a line's ID, or leave it out to add at the end.");
    lines.insert(at < 0 ? lines.end() : lines.begin() + (at + 1), std::move(line));
  }
  for (const json &given : params.value("move_line", json::array())) {
    const long i = line_at(given);
    if (i < 0 || !given.is_object() || !given.value("index", json()).is_number_integer())
      return bad_param("move_line", "each must be {line, index}: a line's ID and where it goes in the list, 0 the first");
    json line = lines[size_t(i)];
    lines.erase(lines.begin() + i);
    const long to = std::clamp<long>(given["index"].get<long>(), 0, long(lines.size()));
    lines.insert(lines.begin() + to, std::move(line));
  }
  std::vector<std::string> gone;
  for (const json &given : params.value("remove_line", json::array())) {
    const long i = line_at(given);
    if (i < 0)
      return world_error(given.dump() + " is not a line of the scene " + scene.value("name", id) + ".", "scene.get lists its lines with their IDs.");
    gone.push_back(lines[size_t(i)]["id"]);
    lines.erase(lines.begin() + i);
  }
  for (const std::string &pid : unplaced) // a person taken out of the scene takes their lines; a line said to them is said to whoever is faced
    for (size_t i = lines.size(); i-- > 0;)
      if (lines[i].value("who", std::string()) == pid) {
        gone.push_back(lines[i]["id"]);
        lines.erase(lines.begin() + long(i));
      } else if (lines[i].value("to", std::string()) == pid)
        lines[i].erase("to");
  if (lines_asked && lines != scene.value("lines", json::array())) {
    if (lines.empty())
      ops.push_back({{"op", "remove"}, {"path", id + "/lines"}});
    else
      ops.push_back(set_field(id, scene, "lines", lines));
    for (auto h = object_at(scene, "shots").begin(); h != object_at(scene, "shots").end(); ++h) {
      if (!h->value("lines", json()).is_array())
        continue;
      json kept = json::array();
      for (const json &l : (*h)["lines"])
        if (std::find(gone.begin(), gone.end(), l.get<std::string>()) == gone.end())
          kept.push_back(l);
      if (kept != (*h)["lines"])
        ops.push_back(kept.empty() ? json{{"op", "remove"}, {"path", h.key() + "/lines"}} : set_field(h.key(), *h, "lines", kept));
    }
  } else if (params.contains("add_line") || params.contains("update_line") || params.contains("remove_line") || params.contains("move_line")) {
    if (ops.empty())
      return world_error("Nothing to change.", "The lines are already so.");
  }
  if (!unplaced.empty()) // a camera that follows someone taken out of the scene follows the others, or nobody (Step 12)
    for (auto h = object_at(scene, "shots").begin(); h != object_at(scene, "shots").end(); ++h) {
      const json f = h->value("follow", json());
      if (!f.is_object() || !f.value("who", json()).is_array())
        continue;
      json kept = json::array();
      for (const json &w : f["who"])
        if (std::find(unplaced.begin(), unplaced.end(), w.is_string() ? w.get<std::string>() : std::string()) == unplaced.end())
          kept.push_back(w);
      if (kept == f["who"])
        continue;
      json now = f;
      now["who"] = kept;
      ops.push_back(kept.empty() ? json{{"op", "remove"}, {"path", h.key() + "/follow"}} : set_field(h.key(), *h, "follow", now));
    }
  if (!unplaced.empty()) // a thing or a person taken out of the scene goes out of every hand (Step 13)
    for (auto p = placements.begin(); p != placements.end(); ++p) {
      if (std::find(unplaced.begin(), unplaced.end(), p.key()) != unplaced.end())
        continue;
      const auto gone_ = [&](const json &v) { return v.is_string() && std::find(unplaced.begin(), unplaced.end(), v.get<std::string>()) != unplaced.end(); };
      const bool holds_gone = gone_(p->value("holds", json()));
      if (holds_gone)
        ops.push_back({{"op", "remove"}, {"path", p.key() + "/holds"}});
      const json end = p->value("end", json());
      if (!end.is_object())
        continue;
      const bool take_gone = gone_(end.value("take", json()));
      if (take_gone)
        ops.push_back({{"op", "remove"}, {"path", p.key() + "/end/take"}});
      const bool has_thing = (p->value("holds", json()).is_string() && !holds_gone) || (end.value("take", json()).is_string() && !take_gone);
      const json leave = end.value("leave", json());
      if (!leave.is_null() && (!has_thing || (leave.is_object() && gone_(leave.value("give", json())))))
        ops.push_back({{"op", "remove"}, {"path", p.key() + "/end/leave"}});
    }
  if (ops.empty())
    return world_error("Nothing to change.", "Give name, set, place, move, unplace, add_line, update_line, remove_line or move_line.");
  const std::string label = "Change the scene " + scene.value("name", id);
  ATM_TRY(json applied, project_patch({{"project", to_utf8(pr->dir)}, {"patch", {{"ops", std::move(ops)}, {"label", label}}}}));
  json out = listed_scene(id, object_at(pr->doc.root(), "scenes")[id], object_at(pr->doc.root(), "cast"));
  out["revision"] = applied["revision"];
  if (applied.contains("id_map"))
    out["id_map"] = applied["id_map"];
  if (!added.empty())
    out["added_lines"] = std::move(added);
  return out;
}

  // scene.delete {project, scene}: take a scene out, with its placements and shots.
Result<json> Engine::Impl::scene_delete(const json &params) {
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(const std::string *who, string_param(params, "scene"));
  const json &scenes = object_at(pr->doc.root(), "scenes");
  const std::string id = gen::scene_id(scenes, *who);
  if (id.empty())
    return no_scene(*who);
  const std::string name = scenes[id].value("name", id);
  ATM_TRY(json applied, project_patch({{"project", to_utf8(pr->dir)},
                                       {"patch", {{"ops", json::array({{{"op", "remove"}, {"path", id}}})}, {"label", "Remove the scene " + name}}}}));
  return json{{"removed", id}, {"name", name}, {"revision", applied["revision"]}};
}

  // shot.list {project, scene?}: the shots of one scene, or of all of them, in order.
Result<json> Engine::Impl::shot_list(const json &params) {
  ATM_TRY(Project *pr, project(params));
  const json &root = pr->doc.root();
  const json &scenes = object_at(root, "scenes");
  std::string only;
  if (params.contains("scene")) {
    if (!params["scene"].is_string())
      return bad_param("scene", "must be the name or ID of a scene");
    only = gen::scene_id(scenes, params["scene"].get<std::string>());
    if (only.empty())
      return no_scene(params["scene"].get<std::string>());
  }
  json out = json::array();
  for (const json &sid : root.value("scene_order", json::array())) {
    if (!sid.is_string() || !scenes.contains(sid.get<std::string>()) || (!only.empty() && sid != only))
      continue;
    const json one = listed_scene(sid.get<std::string>(), scenes[sid.get<std::string>()], object_at(root, "cast"));
    for (json shot : one["shots"]) {
      shot["scene"] = sid;
      shot["scene_name"] = one["name"];
      out.push_back(std::move(shot));
    }
  }
  return json{{"shots", std::move(out)}};
}

// A shot's follow (Step 12) laid over the one it has: {who?: [people, by plc_ ID or cast name], how?: "move" | "turn"}.
Result<json> follow_of(json follow, const json &scene, const json &cast, const json &given) {
  if (!given.is_object())
    return bad_param("follow", "must be {who: [the people it follows], how: \"move\" | \"turn\"}, or null for a camera that does not follow");
  if (!follow.is_object())
    follow = {{"how", "move"}};
  if (given.contains("who")) {
    const json list = given["who"].is_string() ? json::array({given["who"]}) : given["who"];
    if (!list.is_array() || list.empty())
      return bad_param("who", "must name the people the camera follows: plc_ IDs from scene.get, or names of the cast placed in the scene");
    json who = json::array();
    for (const json &w : list) {
      ATM_TRY(std::string pid, person_in(scene, cast, w, "who"));
      if (std::find(who.begin(), who.end(), pid) == who.end())
        who.push_back(pid);
    }
    follow["who"] = std::move(who);
  }
  if (given.contains("how")) {
    if (given["how"] != "move" && given["how"] != "turn")
      return bad_param("how", "must be \"move\" (the camera goes along with them) or \"turn\" (it stays where it stands and pans with them)");
    follow["how"] = given["how"];
  }
  if (!follow.value("who", json()).is_array())
    return bad_param("who", "must name the people the camera follows");
  return follow;
}

  // shot.get {project, shot, scene?}
Result<json> Engine::Impl::shot_get(const json &params) {
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(gen::ShotRef ref, shot_ref(pr->doc.root(), params));
  const json &scene = object_at(pr->doc.root(), "scenes")[ref.scene];
  const json &shot = object_at(scene, "shots")[ref.shot];
  json out = listed_shot(ref.shot, shot, scene, object_at(pr->doc.root(), "cast"));
  out["scene"] = ref.scene;
  out["scene_name"] = scene.value("name", std::string());
  return out;
}

  // shot.create {project, scene, name?, camera?}: a new shot, last of its scene. Without a name it is "Shot N"; without a
  // camera it gets the default one (gen::default_camera), and the camera given is laid over that.
Result<json> Engine::Impl::shot_create(const json &params) {
  ATM_PROFILE_SCOPE("api.shot_create");
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(const std::string *who, string_param(params, "scene"));
  const json &scenes = object_at(pr->doc.root(), "scenes");
  const std::string sid = gen::scene_id(scenes, *who);
  if (sid.empty())
    return no_scene(*who);
  const json &shots = object_at(scenes[sid], "shots");
  std::string name;
  if (params.contains("name")) {
    if (!params["name"].is_string() || params["name"].get<std::string>().empty())
      return bad_param("name", "must be a text that is not empty");
    name = params["name"].get<std::string>();
    if (!gen::find_shot(scenes, name, sid).shot.empty())
      return world_error("The scene already has a shot named \"" + name + "\".", "Pick another name.");
  } else {
    for (size_t n = shots.size() + 1; name.empty() || !gen::find_shot(scenes, name, sid).shot.empty(); ++n)
      name = "Shot " + std::to_string(n);
  }
  ATM_TRY(json camera, camera_of(gen::default_camera(), params.value("camera", json())));
  json value = {{"name", name}, {"camera", camera}};
  if (params.contains("camera_end") && !params["camera_end"].is_null()) {
    ATM_TRY(json end, camera_of(camera, params["camera_end"]));
    value["camera_end"] = std::move(end);
  }
  if (params.contains("span") && !params["span"].is_null()) {
    if (!span_ok(params["span"]))
      return bad_param("span", "must be [from, to], 0 to 1, from before to: the part of the scene's action the shot shows");
    value["span"] = params["span"];
  }
  if (params.contains("follow") && !params["follow"].is_null()) {
    if (value.contains("camera_end"))
      return world_error("A camera that follows someone has no camera end.", "Give follow or camera_end, not both: a camera that follows ends where the walk does.");
    ATM_TRY(json follow, follow_of(json(), scenes[sid], object_at(pr->doc.root(), "cast"), params["follow"]));
    value["follow"] = std::move(follow);
  }
  if (params.contains("prompt")) {
    if (!params["prompt"].is_string())
      return bad_param("prompt", "must be a text: what happens in the shot");
    value["prompt"] = params["prompt"];
  }
  if (params.contains("lines") && !params["lines"].is_null()) {
    ATM_TRY(json lines, lines_param(scenes[sid], params["lines"]));
    if (!lines.empty())
      value["lines"] = std::move(lines);
  }
  if (params.contains("sound")) {
    if (!shot_sound_ok(params["sound"]))
      return bad_param("sound", "must be \"none\" (the video model's sound muted), \"model\" (kept) or \"made\" (made from the picture by shot.sound)");
    value["sound"] = params["sound"];
  }
  ATM_TRY(json applied, project_patch({{"project", to_utf8(pr->dir)},
                                       {"patch", {{"ops", json::array({{{"op", "add"}, {"path", sid + "/shots/$new:h"},
                                                                        {"value", value}}})},
                                                  {"label", "Add the shot " + name}}}}));
  json out = listed_shot(applied["id_map"].value("$new:h", std::string()), value, object_at(object_at(pr->doc.root(), "scenes"), sid.c_str()),
                         object_at(pr->doc.root(), "cast"));
  out["scene"] = sid;
  out["revision"] = applied["revision"];
  return out;
}

  // shot.update {project, shot, scene?, name?, camera?, prompt?}: camera is laid over the one there is.
Result<json> Engine::Impl::shot_update(const json &params) {
  ATM_PROFILE_SCOPE("api.shot_update");
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(gen::ShotRef ref, shot_ref(pr->doc.root(), params));
  const json &scenes = object_at(pr->doc.root(), "scenes");
  const json &shot = object_at(scenes[ref.scene], "shots")[ref.shot];
  json ops = json::array();
  if (params.contains("name")) {
    if (!params["name"].is_string() || params["name"].get<std::string>().empty())
      return bad_param("name", "must be a text that is not empty");
    const std::string other = gen::find_shot(scenes, params["name"].get<std::string>(), ref.scene).shot;
    if (!other.empty() && other != ref.shot)
      return world_error("The scene already has a shot named \"" + params["name"].get<std::string>() + "\".", "Pick another name.");
    ops.push_back(set_field(ref.shot, shot, "name", params["name"]));
  }
  if (params.contains("camera")) {
    json base = shot.value("camera", json::object());
    if (!base.is_object())
      base = json::object();
    const json defaults = gen::default_camera();
    for (auto it = defaults.begin(); it != defaults.end(); ++it)
      if (!base.contains(it.key()))
        base[it.key()] = *it;
    ATM_TRY(json camera, camera_of(std::move(base), params["camera"]));
    ops.push_back(set_field(ref.shot, shot, "camera", std::move(camera)));
  }
  // Where a moving camera ends: laid over the end there is, or over the start for a new one; null for a still camera.
  if (params.contains("camera_end")) {
    if (params["camera_end"].is_null()) {
      if (shot.contains("camera_end"))
        ops.push_back({{"op", "remove"}, {"path", ref.shot + "/camera_end"}});
    } else {
      if (params.contains("follow") && !params["follow"].is_null())
        return world_error("A camera that follows someone has no camera end.", "Give follow or camera_end, not both: a camera that follows ends where the walk does.");
      json base = shot.value("camera_end", json()).is_object() ? shot["camera_end"] : gen::camera_at(shot, 0.0);
      ATM_TRY(json end, camera_of(std::move(base), params["camera_end"]));
      ops.push_back(set_field(ref.shot, shot, "camera_end", std::move(end)));
      if (shot.contains("follow")) // one or the other: a camera end takes the follow away
        ops.push_back({{"op", "remove"}, {"path", ref.shot + "/follow"}});
    }
  }
  if (params.contains("follow")) { // Step 12: whom the camera follows, and how; null: nobody
    if (params["follow"].is_null()) {
      if (shot.contains("follow"))
        ops.push_back({{"op", "remove"}, {"path", ref.shot + "/follow"}});
    } else {
      ATM_TRY(json follow, follow_of(shot.value("follow", json()), scenes[ref.scene], object_at(pr->doc.root(), "cast"), params["follow"]));
      ops.push_back(set_field(ref.shot, shot, "follow", std::move(follow)));
      if (shot.contains("camera_end") && !params.contains("camera_end")) // one or the other: a follow takes the camera end away
        ops.push_back({{"op", "remove"}, {"path", ref.shot + "/camera_end"}});
    }
  }
  if (params.contains("span")) { // the part of the scene's action the shot shows; null: all of it
    if (params["span"].is_null()) {
      if (shot.contains("span"))
        ops.push_back({{"op", "remove"}, {"path", ref.shot + "/span"}});
    } else if (!span_ok(params["span"]))
      return bad_param("span", "must be [from, to], 0 to 1, from before to: the part of the scene's action the shot shows");
    else
      ops.push_back(set_field(ref.shot, shot, "span", params["span"]));
  }
  if (params.contains("prompt")) {
    if (!params["prompt"].is_string())
      return bad_param("prompt", "must be a text: what happens in the shot");
    ops.push_back(set_field(ref.shot, shot, "prompt", params["prompt"]));
  }
  if (params.contains("lines")) { // the scene's lines it carries; null or [] for none
    json lines = json::array();
    if (!params["lines"].is_null()) {
      ATM_TRY(json given, lines_param(scenes[ref.scene], params["lines"]));
      lines = std::move(given);
    }
    if (!lines.empty())
      ops.push_back(set_field(ref.shot, shot, "lines", std::move(lines)));
    else if (shot.contains("lines"))
      ops.push_back({{"op", "remove"}, {"path", ref.shot + "/lines"}});
  }
  if (params.contains("sound")) {
    if (!shot_sound_ok(params["sound"]))
      return bad_param("sound", "must be \"none\" (the video model's sound muted), \"model\" (kept) or \"made\" (made from the picture by shot.sound)");
    ops.push_back(set_field(ref.shot, shot, "sound", params["sound"]));
    // The clip made from the shot hears it at once: its own sound kept for "model", muted otherwise.
    const std::string clip = shot.value("clip", json()).is_string() ? shot["clip"].get<std::string>() : std::string();
    if (const doc::NodeRef *c = clip.empty() ? nullptr : pr->doc.find(clip); c && c->node)
      ops.push_back(clip_gain_op(clip, *c->node, params["sound"] == "model" ? 0.0 : -96.0));
  }
  if (ops.empty())
    return world_error("Nothing to change.", "Give name, camera, camera_end, follow, span, prompt, lines or sound.");
  ATM_TRY(json applied, project_patch({{"project", to_utf8(pr->dir)},
                                       {"patch", {{"ops", std::move(ops)}, {"label", "Change the shot " + shot.value("name", ref.shot)}}}}));
  const json &now = object_at(object_at(pr->doc.root(), "scenes")[ref.scene], "shots")[ref.shot];
  json out = listed_shot(ref.shot, now, object_at(pr->doc.root(), "scenes")[ref.scene], object_at(pr->doc.root(), "cast"));
  out["scene"] = ref.scene;
  out["revision"] = applied["revision"];
  return out;
}

  // shot.delete {project, shot, scene?}
Result<json> Engine::Impl::shot_delete(const json &params) {
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(gen::ShotRef ref, shot_ref(pr->doc.root(), params));
  const std::string name = object_at(object_at(pr->doc.root(), "scenes")[ref.scene], "shots")[ref.shot].value("name", ref.shot);
  ATM_TRY(json applied, project_patch({{"project", to_utf8(pr->dir)},
                                       {"patch", {{"ops", json::array({{{"op", "remove"}, {"path", ref.shot}}})}, {"label", "Remove the shot " + name}}}}));
  return json{{"removed", ref.shot}, {"name", name}, {"scene", ref.scene}, {"revision", applied["revision"]}};
}

} // namespace atm::api
