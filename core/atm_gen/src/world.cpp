#include "atm/gen/world.hpp"
#include "atm/gen/cast.hpp"
#include "atm/gen/stand_in.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>

namespace atm::gen {
namespace {

std::string text_at(const json &owner, const char *key) {
  const auto it = owner.is_object() ? owner.find(key) : owner.end();
  return owner.is_object() && it != owner.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string lowered(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return out;
}

bool is_point(const json &v) {
  if (!v.is_array() || v.size() != 3)
    return false;
  for (const json &n : v)
    if (!n.is_number() || !std::isfinite(n.get<double>()))
      return false;
  return true;
}

const json &object_at(const json &owner, const char *key) {
  static const json none = json::object();
  const auto it = owner.is_object() ? owner.find(key) : owner.end();
  return owner.is_object() && it != owner.end() && it->is_object() ? *it : none;
}

} // namespace

std::string scene_id(const json &scenes, std::string_view id_or_name) {
  if (!scenes.is_object() || id_or_name.empty())
    return {};
  if (const auto it = scenes.find(std::string(id_or_name)); it != scenes.end() && it->is_object())
    return it.key();
  const std::string wanted = lowered(id_or_name);
  for (auto it = scenes.begin(); it != scenes.end(); ++it)
    if (it->is_object() && lowered(text_at(*it, "name")) == wanted)
      return it.key();
  return {};
}

ShotRef find_shot(const json &scenes, std::string_view id_or_name, std::string_view scene, bool *ambiguous) {
  if (ambiguous)
    *ambiguous = false;
  if (!scenes.is_object() || id_or_name.empty())
    return {};
  const std::string only = scene.empty() ? std::string() : scene_id(scenes, scene);
  if (!scene.empty() && only.empty())
    return {};
  const std::string key(id_or_name), wanted = lowered(id_or_name);
  ShotRef by_name;
  int named = 0;
  for (auto s = scenes.begin(); s != scenes.end(); ++s) {
    if (!s->is_object() || (!only.empty() && s.key() != only))
      continue;
    const json &shots = object_at(*s, "shots");
    if (const auto it = shots.find(key); it != shots.end() && it->is_object())
      return {s.key(), key};
    for (auto it = shots.begin(); it != shots.end(); ++it)
      if (it->is_object() && lowered(text_at(*it, "name")) == wanted) {
        if (named++ == 0)
          by_name = {s.key(), it.key()};
      }
  }
  if (named > 1) {
    if (ambiguous)
      *ambiguous = true;
    return {};
  }
  return by_name;
}

std::string shot_layout(const json &scene, const json &shot, const json &cast) {
  json what = {shot.value("camera", json::object()), shot.value("prompt", std::string()), scene.value("set", json()),
               shot.value("camera_end", json()), shot.value("span", json()),
               scene.value("placements", json::object())};
  if (shot.value("follow", json()).is_object())
    what.push_back(shot["follow"]); // a camera that follows (Step 12): a new path, new end guides
  for (auto p = object_at(scene, "placements").begin(); p != object_at(scene, "placements").end(); ++p) {
    const json &entry = object_at(cast, p->value("entry", std::string()).c_str());
    what.push_back(entry.value("model", json()));
    if (uses_stand_in(entry))
      what.push_back(stand_in_spec(entry)); // its figure: a new colour or height is a new first frame
  }
  return what.dump();
}

double lens_fov_y(double lens_mm, double aspect) {
  return 2.0 * std::atan(18.0 / (std::max(1.0, lens_mm) * std::max(1e-3, aspect)));
}

json default_camera() {
  return {{"position", {0.0, 1.6, 6.0}}, {"target", {0.0, 1.2, 0.0}}, {"lens_mm", kDefaultLensMm}};
}

std::vector<std::string> shots_in_order(const json &scene) {
  const json &shots = object_at(scene, "shots");
  std::vector<std::string> out;
  if (const auto order = scene.is_object() ? scene.find("shot_order") : scene.end(); scene.is_object() && order != scene.end() && order->is_array())
    for (const json &id : *order)
      if (id.is_string() && shots.contains(id.get<std::string>()) && std::find(out.begin(), out.end(), id.get<std::string>()) == out.end())
        out.push_back(id.get<std::string>());
  for (auto it = shots.begin(); it != shots.end(); ++it)
    if (it->is_object() && std::find(out.begin(), out.end(), it.key()) == out.end())
      out.push_back(it.key());
  return out;
}

namespace {

struct V3 {
  double x = 0, y = 0, z = 0;
};
V3 point_of(const json &v) { return is_point(v) ? V3{v[0].get<double>(), v[1].get<double>(), v[2].get<double>()} : V3{}; }
V3 minus(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 unit(V3 a) {
  const double n = std::sqrt(dot(a, a));
  return n > 1e-9 ? V3{a.x / n, a.y / n, a.z / n} : V3{0, 0, -1};
}

struct Cam {
  V3 at, target;
  double lens = kDefaultLensMm;
  std::string name;
};
Cam camera_of(const json &shot) {
  const json &c = object_at(shot, "camera");
  Cam cam;
  cam.at = point_of(c.value("position", default_camera()["position"]));
  cam.target = point_of(c.value("target", default_camera()["target"]));
  cam.lens = c.value("lens_mm", kDefaultLensMm);
  cam.name = text_at(shot, "name");
  return cam;
}

// A person standing at `p` in the camera's frame: their feet, middle or head (a close-up shows only the head).
bool sees(const Cam &cam, V3 p, double aspect) {
  const V3 f = unit(minus(cam.target, cam.at)), r = unit(cross(f, V3{0, 1, 0})), u = cross(r, f);
  const double half = std::tan(lens_fov_y(cam.lens, aspect) * 0.5);
  for (const double up : {0.3, 1.0, 1.5}) {
    const V3 d = minus(V3{p.x, p.y + up, p.z}, cam.at);
    const double z = dot(d, f);
    if (z > 0.2 && std::abs(dot(d, u) / z) <= half && std::abs(dot(d, r) / z) <= half * aspect)
      return true;
  }
  return false;
}

} // namespace

json scene_cuts(const json &scene, const json &cast, double aspect) {
  json out = json::array();
  const std::vector<std::string> order = shots_in_order(scene);
  const json &shots = object_at(scene, "shots");
  // The people placed, in the order of their placements' IDs (made in time order), with their names.
  std::vector<std::pair<std::string, V3>> people;
  std::vector<std::string> people_ids;
  const json &placements = object_at(scene, "placements");
  for (auto it = placements.begin(); it != placements.end(); ++it) {
    const json &entry = object_at(cast, text_at(*it, "entry").c_str());
    if (entry.empty() || entry.value("kind", std::string("character")) != "character")
      continue;
    people.emplace_back(text_at(entry, "name"), point_of(it->value("position", json::array({0, 0, 0}))));
    people_ids.push_back(it.key());
  }
  const auto index_of = [&](const std::string &placement) { return size_t(std::find(people_ids.begin(), people_ids.end(), placement) - people_ids.begin()); };
  std::vector<Cam> cams;
  for (const std::string &id : order)
    cams.push_back(camera_of(shots[id]));
  const auto add = [&](size_t i, const char *kind, const std::string &text) {
    out.push_back({{"before", order[i - 1]}, {"after", order[i]}, {"kind", kind}, {"text", text}});
  };
  for (size_t i = 1; i < cams.size(); ++i) {
    const Cam &a = cams[i - 1], &b = cams[i];
    const std::string cut = "\"" + a.name + "\" to \"" + b.name + "\": ";
    // The line: between the two who talk in the first line these shots carry (Step 11), else the first two people placed.
    size_t one = 0, two = 1;
    json carried = shot_lines(scene, shots[order[i]]);
    if (carried.empty())
      carried = shot_lines(scene, shots[order[i - 1]]);
    if (!carried.empty()) {
      const size_t s = index_of(text_at(carried[0], "who")), l = index_of(listener_of(scene, cast, carried[0]));
      if (s < people.size() && l < people.size() && s != l) {
        one = s;
        two = l;
      }
    }
    if (people.size() >= 2) {
      const V3 p = people[one].second, q = people[two].second, line = minus(q, p);
      const auto side = [&](V3 c) { return line.z * (c.x - p.x) - line.x * (c.z - p.z); };
      const double sa = side(a.at), sb = side(b.at), length = std::sqrt(line.x * line.x + line.z * line.z);
      if (length > 0.05 && std::abs(sa) / length > 0.3 && std::abs(sb) / length > 0.3 && (sa > 0) != (sb > 0))
        add(i, "line", cut + "the camera crosses the line between " + people[one].first + " and " + people[two].first +
                           ", so they swap sides on screen. Keep both cameras on one side of them, or show the camera moving across.");
    }
    const V3 gap = minus(b.at, a.at);
    const double cosine = dot(unit(minus(a.target, a.at)), unit(minus(b.target, b.at)));
    if (std::sqrt(dot(gap, gap)) < 0.5 && std::max(a.lens, b.lens) / std::max(1.0, std::min(a.lens, b.lens)) < 1.3 && cosine > std::cos(15.0 * 3.14159265358979 / 180.0))
      add(i, "jump", cut + "the two cameras are almost the same, so the cut will look like a jump. Move the camera or change the lens.");
    if (const json &sa = shots[order[i - 1]], &sb = shots[order[i]]; action_moves(scene, sa) && action_moves(scene, sb)) {
      const auto [a0, a1] = shot_span(sa);
      const auto [b0, b1] = shot_span(sb);
      if (std::min(a1, b1) - std::max(a0, b0) > 1e-6)
        add(i, "repeat", cut + "both show the same part of the scene's action, so it happens twice. Split the action over the shots "
                               "(Generate the scene offers it; scene.generate split_action), or give each shot its part with span.");
    }
    for (const json &line : shot_lines(scene, shots[order[i - 1]]))
      if (const json now = shot_lines(scene, shots[order[i]]); std::find(now.begin(), now.end(), line) != now.end()) {
        add(i, "line_twice", cut + "both carry the line \"" + text_at(line, "text") + "\", so it is said twice. Keep it in one of them, "
                                   "or trim the other at the cut.");
        break;
      }
    if (i + 1 < cams.size())
      for (const auto &[name, at] : people)
        if (sees(a, at, aspect) && !sees(b, at, aspect) && sees(cams[i + 1], at, aspect))
          add(i, "missing", cut + name + " is in the shots before and after \"" + b.name + "\" but not in it.");
  }
  return out;
}

namespace {

json full_camera(const json &given) {
  json c = default_camera();
  if (given.is_object())
    for (auto it = given.begin(); it != given.end(); ++it)
      c[it.key()] = *it;
  return c;
}
V3 lerp(V3 a, V3 b, double t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t}; }
json point_json(V3 p) {
  const auto r = [](double v) { return std::round(v * 10000.0) / 10000.0; };
  return json::array({r(p.x), r(p.y), r(p.z)});
}
double ground_length(V3 a) { return std::sqrt(a.x * a.x + a.z * a.z); }
constexpr double kPi = 3.14159265358979323846;

} // namespace

bool camera_moves(const json &shot) { return shot.is_object() && shot.value("camera_end", json()).is_object(); }

bool camera_arcs(const json &shot) {
  if (!camera_moves(shot))
    return false;
  const json a = full_camera(shot.value("camera", json())), b = full_camera(shot["camera_end"]);
  const V3 ts = point_of(a["target"]), te = point_of(b["target"]);
  if (std::sqrt(dot(minus(te, ts), minus(te, ts))) > 0.05)
    return false;
  const V3 ra = minus(point_of(a["position"]), ts), rb = minus(point_of(b["position"]), ts);
  const double la = ground_length(ra), lb = ground_length(rb);
  if (la < 0.1 || lb < 0.1 || std::abs(la - lb) > 0.1 * std::max(la, lb))
    return false;
  const double turn = std::acos(std::clamp((ra.x * rb.x + ra.z * rb.z) / (la * lb), -1.0, 1.0));
  return turn > 5.0 * kPi / 180.0;
}

json camera_at(const json &shot, double t) {
  const json a = full_camera(shot.value("camera", json()));
  if (!camera_moves(shot))
    return a;
  const json b = full_camera(shot["camera_end"]);
  t = std::clamp(t, 0.0, 1.0);
  const V3 ps = point_of(a["position"]), pe = point_of(b["position"]), ts = point_of(a["target"]), te = point_of(b["target"]);
  const V3 target = lerp(ts, te, t);
  V3 position = lerp(ps, pe, t);
  if (camera_arcs(shot)) { // round the target: the angle and the distance on the ground change evenly, the height too
    const V3 ra = minus(ps, ts), rb = minus(pe, ts);
    double from = std::atan2(ra.z, ra.x), to = std::atan2(rb.z, rb.x);
    if (to - from > kPi)
      to -= 2.0 * kPi;
    else if (from - to > kPi)
      to += 2.0 * kPi;
    const double angle = from + (to - from) * t, radius = ground_length(ra) + (ground_length(rb) - ground_length(ra)) * t;
    position = {ts.x + radius * std::cos(angle), ps.y + (pe.y - ps.y) * t, ts.z + radius * std::sin(angle)};
  }
  // The lens: its field of view changes evenly (a zoom), not its focal length.
  const double la = a.value("lens_mm", kDefaultLensMm), lb = b.value("lens_mm", kDefaultLensMm);
  const double fa = std::atan(18.0 / std::max(1.0, la)), fb = std::atan(18.0 / std::max(1.0, lb));
  const double lens = 18.0 / std::tan(fa + (fb - fa) * t);
  return {{"position", point_json(position)}, {"target", point_json(target)}, {"lens_mm", std::round(lens * 100.0) / 100.0}};
}

std::string camera_move_words(const json &shot, double seconds) {
  if (!camera_moves(shot))
    return {};
  const json a = full_camera(shot.value("camera", json())), b = full_camera(shot["camera_end"]);
  const V3 ps = point_of(a["position"]), pe = point_of(b["position"]), ts = point_of(a["target"]), te = point_of(b["target"]);
  // The start camera's own directions: forward on the ground, its right, up.
  const V3 look = minus(ts, ps), forward = unit(V3{look.x, 0.0, look.z}), right = unit(cross(forward, V3{0, 1, 0}));
  const V3 step = minus(pe, ps);
  std::vector<std::string> parts;
  double metres = std::sqrt(dot(step, step)), degrees = 0.0;
  if (camera_arcs(shot)) {
    const V3 ra = minus(ps, ts), rb = minus(pe, ts);
    degrees = std::acos(std::clamp((ra.x * rb.x + ra.z * rb.z) / (ground_length(ra) * ground_length(rb)), -1.0, 1.0)) * 180.0 / kPi;
    parts.push_back(dot(step, right) > 0 ? "arcs round to the right" : "arcs round to the left");
    metres = 0.0;
    if (std::abs(step.y) > 0.3)
      parts.push_back(step.y > 0 ? "cranes up" : "cranes down");
  } else {
    const double ahead = dot(step, forward), side = dot(step, right);
    if (std::abs(ahead) > 0.3)
      parts.push_back(ahead > 0 ? "pushes in" : "pulls back");
    if (std::abs(side) > 0.3)
      parts.push_back(side > 0 ? "tracks right" : "tracks left");
    if (std::abs(step.y) > 0.3)
      parts.push_back(step.y > 0 ? "cranes up" : "cranes down");
    // Turning where it looks: pan (round up) and tilt (up and down), measured on the way it looks from its own place.
    const V3 la = unit(minus(ts, ps)), lb = unit(minus(te, pe));
    const double ya = std::atan2(la.x, -la.z), yb = std::atan2(lb.x, -lb.z);
    double yaw = (yb - ya) * 180.0 / kPi;
    if (yaw > 180.0)
      yaw -= 360.0;
    else if (yaw < -180.0)
      yaw += 360.0;
    const double pitch = (std::asin(std::clamp(lb.y, -1.0, 1.0)) - std::asin(std::clamp(la.y, -1.0, 1.0))) * 180.0 / kPi;
    if (parts.empty() || metres < 0.3) { // a turn said only when the camera itself stays (else it follows what it looks at)
      if (std::abs(yaw) > 5.0)
        parts.push_back(yaw > 0 ? "pans right" : "pans left");
      if (std::abs(pitch) > 5.0)
        parts.push_back(pitch > 0 ? "tilts up" : "tilts down");
      degrees = std::max(std::abs(yaw), std::abs(pitch));
    }
  }
  const double la = a.value("lens_mm", kDefaultLensMm), lb = b.value("lens_mm", kDefaultLensMm);
  if (lb > la * 1.15)
    parts.push_back("zooms in");
  else if (la > lb * 1.15)
    parts.push_back("zooms out");
  if (parts.empty())
    return {};
  std::string text = "The camera ";
  seconds = std::max(0.5, seconds);
  if (metres / seconds < 0.6 && degrees / seconds < 12.0)
    text += "slowly ";
  for (size_t i = 0; i < parts.size(); ++i)
    text += (i == 0 ? "" : i + 1 == parts.size() ? " and " : ", ") + parts[i];
  return text + ".";
}

// ---- the scene's action (Step 10) --------------------------------------------------------------------------------------------------------

namespace {

double wrap180(double d) {
  while (d > 180.0)
    d -= 360.0;
  while (d <= -180.0)
    d += 360.0;
  return d;
}

// A ground vector turned by `degrees` the way turns go (0 faces +z, 90 faces +x).
V3 turned(V3 v, double degrees) {
  const double r = degrees * kPi / 180.0, c = std::cos(r), s = std::sin(r);
  return {v.x * c + v.z * s, v.y, v.z * c - v.x * s};
}

struct State {
  V3 at;
  double turn = 0.0;
  std::string pose = "standing";
};

double heading_of(V3 step) { return std::atan2(step.x, step.z) * 180.0 / kPi; }

// A placement's action (Steps 10 and 13): from its start through its `via` points to its end (a walk of straight legs, facing
// the way each leg goes), a stop of 0.8 s where it picks up its `take`, then the turn, then the hand (a put or a give, 1 s),
// then the end's pose; each part gets a share of the action's 0..1 by its length (the walk at 1.2 m/s, a turn 0.6 s, a pose 1 s).
struct Action {
  bool has_end = false;
  State start, end;
  std::vector<V3> path;         // the start, the via points, the end
  std::vector<double> reach;    // when each point of the path is reached
  std::vector<double> headings; // the way each leg goes (a leg too short to have one keeps the one before)
  int stop_at = -1;             // the point of the path where it stops to pick up its take
  double stop_from = 0.0, stop_to = 0.0;
  bool walks = false, turns = false, poses = false, hands = false;
  double walk_to = 1.0, turn_to = 1.0, hand_to = 1.0, heading = 0.0;
  double seconds = 0.0; // the whole action at its own pace
  std::string holds, take, leave, give_to; // leave: "put" | "give" | ""
};

Action action_of(const json &scene, const json &p) {
  Action a;
  a.start.at = point_of(p.value("position", json::array({0, 0, 0})));
  a.start.turn = p.value("turn", 0.0);
  a.start.pose = p.value("pose", std::string("standing"));
  a.end = a.start;
  a.holds = p.value("holds", json()).is_string() ? p["holds"].get<std::string>() : std::string();
  a.path = {a.start.at};
  a.reach = {0.0};
  const json e = p.value("end", json());
  if (!e.is_object())
    return a;
  a.has_end = true;
  if (is_point(e.value("position", json())))
    a.end.at = point_of(e["position"]);
  if (e.value("turn", json()).is_number())
    a.end.turn = e["turn"].get<double>();
  if (e.value("pose", json()).is_string())
    a.end.pose = e["pose"].get<std::string>();
  if (e.value("via", json()).is_array())
    for (const json &v : e["via"])
      if (is_point(v))
        a.path.push_back(point_of(v));
  a.path.push_back(a.end.at);
  a.take = e.value("take", json()).is_string() ? e["take"].get<std::string>() : std::string();
  const json leave = e.value("leave", json());
  if (leave == "put")
    a.leave = "put";
  else if (leave.is_object() && leave.value("give", json()).is_string()) {
    a.leave = "give";
    a.give_to = leave["give"].get<std::string>();
  }
  // The legs.
  const size_t legs = a.path.size() - 1;
  std::vector<double> length(legs);
  double metres = 0.0, ground = 0.0, last = a.start.turn;
  a.headings.resize(legs);
  for (size_t i = 0; i < legs; ++i) {
    const V3 step = minus(a.path[i + 1], a.path[i]);
    length[i] = std::sqrt(dot(step, step));
    metres += length[i];
    ground += ground_length(step);
    if (ground_length(step) > 0.01)
      last = heading_of(step);
    a.headings[i] = last;
  }
  a.walks = ground > 0.3;
  if (a.walks)
    for (size_t i = 0; i < legs; ++i) // a short first leg faces the way the walk goes
      if (ground_length(minus(a.path[i + 1], a.path[i])) > 0.01) {
        for (size_t j = 0; j < i; ++j)
          a.headings[j] = a.headings[i];
        break;
      }
  a.heading = legs > 0 ? a.headings[legs - 1] : a.start.turn;
  if (a.walks && !e.value("turn", json()).is_number())
    a.end.turn = a.heading; // no turn given: she ends facing the way she walked
  a.turns = std::abs(wrap180(a.end.turn - (a.walks ? a.heading : a.start.turn))) > 5.0;
  a.poses = a.end.pose != a.start.pose;
  a.hands = !a.leave.empty();
  // Where it stops to pick up its take: the point of the path nearest to the thing.
  if (const json &thing = object_at(object_at(scene, "placements"), a.take.c_str()); !a.take.empty() && !thing.empty()) {
    const V3 there = point_of(thing.value("position", json::array({0, 0, 0})));
    double nearest = 1e30;
    for (size_t i = 0; i < a.path.size(); ++i)
      if (const double d = ground_length(minus(a.path[i], there)); d < nearest - 1e-9) {
        nearest = d;
        a.stop_at = int(i);
      }
  }
  // The parts in seconds at their own pace, then as shares of 0..1.
  const double walk = metres > 0.01 ? std::max(0.5, metres / 1.2) : 0.0;
  double clock = 0.0;
  a.reach.assign(a.path.size(), 0.0);
  for (size_t i = 0; i < a.path.size(); ++i) {
    a.reach[i] = clock;
    if (int(i) == a.stop_at) {
      a.stop_from = clock;
      clock += 0.8;
      a.stop_to = clock;
    }
    if (i < legs && metres > 0.01)
      clock += walk * length[i] / metres;
  }
  const double walk_end = clock, turn_end = walk_end + (a.turns ? 0.6 : 0.0), hand_end = turn_end + (a.hands ? 1.0 : 0.0);
  const double total = hand_end + (a.poses ? 1.0 : 0.0);
  a.seconds = total;
  if (total > 0.0) {
    for (double &r : a.reach)
      r /= total;
    a.stop_from /= total;
    a.stop_to /= total;
    a.walk_to = walk_end / total;
    a.turn_to = turn_end / total;
    a.hand_to = hand_end / total;
  }
  return a;
}

// When it picks up its take, and when its hand part (put or give) happens: the middles of those parts.
double take_time(const Action &a) { return (a.stop_from + a.stop_to) * 0.5; }
double hand_time(const Action &a) { return (a.turn_to + a.hand_to) * 0.5; }

State state_at(const Action &a, double t) {
  if (!a.has_end)
    return a.start;
  t = std::clamp(t, 0.0, 1.0);
  if (t <= 0.0)
    return a.start;
  if (t >= 1.0)
    return a.end;
  State s;
  const double after_walk = a.walks ? a.heading : a.start.turn;
  if (t < a.walk_to) {
    s.at = a.path.back();
    s.turn = a.walks ? a.headings.front() : a.start.turn;
    s.pose = a.walks ? "walking" : a.start.pose;
    if (a.stop_at >= 0 && t >= a.stop_from && t < a.stop_to) { // stopped to pick something up
      s.at = a.path[size_t(a.stop_at)];
      s.turn = a.walks ? a.headings[size_t(std::max(0, a.stop_at - 1))] : a.start.turn;
      s.pose = a.walks ? "standing" : a.start.pose;
      return s;
    }
    for (size_t i = 0; i + 1 < a.path.size(); ++i) {
      const double from = int(i) == a.stop_at ? a.stop_to : a.reach[i], to = a.reach[i + 1];
      if (t < to || i + 2 == a.path.size()) {
        s.at = to > from ? lerp(a.path[i], a.path[i + 1], std::clamp((t - from) / (to - from), 0.0, 1.0)) : a.path[i + 1];
        if (a.walks)
          s.turn = a.headings[i];
        break;
      }
    }
    return s;
  }
  s.at = a.end.at;
  if (t < a.turn_to)
    s.turn = after_walk + wrap180(a.end.turn - after_walk) * (t - a.walk_to) / (a.turn_to - a.walk_to);
  else
    s.turn = a.end.turn;
  if (a.poses && t >= a.hand_to + (1.0 - a.hand_to) * 0.5)
    s.pose = a.end.pose;
  else
    s.pose = a.walks ? "standing" : a.start.pose; // after a walk, standing until the end's pose
  return s;
}

// The thing a person has in the hand: what they hold from the start, else what they pick up (one at a time, Step 13).
std::string own_thing(const Action &a) { return !a.holds.empty() ? a.holds : a.take; }

bool is_person(const json &cast, const json &placement) {
  const json &entry = object_at(cast, text_at(placement, "entry").c_str());
  return !entry.empty() && entry.value("kind", std::string("character")) == "character";
}

// A thing anyone holds or picks up in the scene's action: it is not where it was placed all through, so it is not named as a
// place to walk to.
bool thing_moves(const json &scene, const std::string &thing) {
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    if (p->value("holds", json()) == thing)
      return true;
    const json e = p->value("end", json());
    if (e.is_object() && e.value("take", json()) == thing)
      return true;
  }
  return false;
}

// A thing small enough to hold (its stand-in under 30 cm every way): not a place to walk to, pass, sit on or put things on.
bool small_thing(const json &entry) {
  if (entry.contains("model") || !entry.value("stand_in", json()).is_object())
    return false; // a model's size is not known here; a thing without a stand-in of its own is not taken as small
  const json size = stand_in_spec(entry).value("size_m", json());
  return size.is_array() && size.size() == 3 && std::all_of(size.begin(), size.end(), [](const json &v) { return v.is_number() && v.get<double>() < 0.3; });
}

// The nearest placed thing (not a person, not a place, not `except`, not one that is carried, not a small one) within `within` metres
// of `at`, by its placement ID; empty when none.
std::string support_near(const json &scene, const json &cast, V3 at, const std::string &except, double within) {
  std::string best;
  double nearest = within;
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    const json &entry = object_at(cast, text_at(*p, "entry").c_str());
    if (entry.empty() || entry.value("kind", std::string("character")) != "prop" || p.key() == except || thing_moves(scene, p.key()) ||
        small_thing(entry))
      continue;
    const double d = ground_length(minus(point_of(p->value("position", json::array({0, 0, 0}))), at));
    if (d < nearest) {
      nearest = d;
      best = p.key();
    }
  }
  return best;
}

double entry_height(const json &cast, const json &placement, double fallback) {
  const json &entry = object_at(cast, text_at(placement, "entry").c_str());
  const json spec = entry.empty() ? json() : stand_in_spec(entry);
  if (spec.is_object() && spec.value("height_m", json()).is_number())
    return spec["height_m"].get<double>();
  if (spec.is_object() && spec.value("size_m", json()).is_array() && spec["size_m"].size() == 3 && spec["size_m"][1].is_number())
    return spec["size_m"][1].get<double>();
  return fallback;
}

// Where a thing is and who has it at the action's time t (Step 13).
struct ThingState {
  V3 at;
  double turn = 0.0;
  std::string held_by, put_on; // put_on: the placement it was put down on ("" on the ground)
  bool put = false;
};

ThingState thing_state(const json &scene, const json &cast, const std::string &thing, double t) {
  const json &placements = object_at(scene, "placements");
  const json &own = object_at(placements, thing.c_str());
  ThingState st;
  st.at = point_of(own.value("position", json::array({0, 0, 0})));
  st.turn = own.value("turn", 0.0);
  struct Event {
    double t;
    std::string who;
    bool take;
  };
  std::vector<Event> events;
  std::map<std::string, Action> actions;
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    if (!is_person(cast, *p))
      continue;
    const Action act = action_of(scene, *p);
    if (act.holds == thing && st.held_by.empty())
      st.held_by = p.key();
    if (act.take == thing && act.stop_at >= 0)
      events.push_back({take_time(act), p.key(), true});
    if (act.hands && own_thing(act) == thing)
      events.push_back({hand_time(act), p.key(), false});
    actions.emplace(p.key(), act);
  }
  std::stable_sort(events.begin(), events.end(), [](const Event &a, const Event &b) { return a.t < b.t; });
  for (const Event &ev : events) {
    if (ev.t > t + 1e-12)
      break;
    if (ev.take) {
      st.held_by = ev.who;
      continue;
    }
    if (st.held_by != ev.who)
      continue; // a put or a give of a thing it no longer has
    const Action &act = actions.at(ev.who);
    const State by = state_at(act, ev.t);
    if (act.leave == "give") {
      st.held_by = act.give_to;
      continue;
    }
    // Put down: on the thing within a metre of where it stands, at its top; else on the ground 0.4 m in front of it.
    st.held_by.clear();
    st.put = true;
    const V3 front = turned(V3{0, 0, 1}, by.turn);
    const V3 spot{by.at.x + front.x * 0.4, by.at.y, by.at.z + front.z * 0.4};
    st.put_on = support_near(scene, cast, by.at, thing, 1.0);
    if (!st.put_on.empty()) {
      const json &under = object_at(placements, st.put_on.c_str());
      const V3 u = point_of(under.value("position", json::array({0, 0, 0})));
      const double reach = 0.25; // keep it on the thing: within a quarter metre of its middle, towards the one who puts it
      const V3 d = minus(spot, u);
      const double n = ground_length(d), k = n > reach ? reach / n : 1.0;
      st.at = {u.x + d.x * k, u.y + entry_height(cast, under, 0.75), u.z + d.z * k};
    } else
      st.at = {spot.x, 0.0, spot.z};
    st.turn = by.turn;
  }
  if (!st.held_by.empty()) { // in the right hand of whoever has it
    const json &holder = object_at(placements, st.held_by.c_str());
    const State by = state_at(actions.count(st.held_by) ? actions.at(st.held_by) : action_of(scene, holder), t);
    const V3 front = turned(V3{0, 0, 1}, by.turn), right = cross(front, V3{0, 1, 0});
    const double h = entry_height(cast, holder, 1.7), own_h = entry_height(cast, own, 0.2); // held at its middle
    st.at = {by.at.x + right.x * 0.25 + front.x * 0.1, by.at.y + h * (by.pose == "sitting" ? 0.3 : 0.42) - own_h * 0.5, by.at.z + right.z * 0.25 + front.z * 0.1};
    st.turn = by.turn;
  }
  return st;
}
// "the bench" for a plain name; a name of its own ("Grandpa's Chair") as it is written.
std::string the_name(const std::string &name) {
  if (name.empty())
    return name;
  const bool plain = std::none_of(name.begin() + 1, name.end(), [](char c) { return std::isupper(static_cast<unsigned char>(c)) || c == '\''; });
  if (!plain)
    return name;
  std::string s = name;
  s[0] = char(std::tolower(static_cast<unsigned char>(s[0])));
  return "the " + s;
}

double overlap(double a0, double a1, double b0, double b1) { return std::max(0.0, std::min(a1, b1) - std::max(a0, b0)); }

std::string pose_change_words(const std::string &from, const std::string &to) {
  if (to == "sitting")
    return "sits down";
  if (to == "standing" || to == "walking")
    return from == "sitting" ? "stands up" : "";
  if (to == "arms_crossed")
    return "crosses the arms";
  if (to == "hand_raised")
    return "raises the right hand high";
  if (to == "hand_to_face")
    return "holds a hand to the face";
  if (to == "looking_down")
    return "looks down";
  return "";
}

std::string joined(const std::vector<std::string> &parts) {
  std::string text;
  for (size_t i = 0; i < parts.size(); ++i)
    text += (i == 0 ? "" : i + 1 == parts.size() ? " and " : ", ") + parts[i];
  return text;
}

// The people a shot's camera follows (Step 12): its follow's who, as placement IDs; empty when it follows nobody.
std::vector<std::string> followed(const json &shot) {
  std::vector<std::string> out;
  const json f = shot.is_object() ? shot.value("follow", json()) : json();
  if (f.is_object() && f.value("who", json()).is_array())
    for (const json &w : f["who"])
      if (w.is_string())
        out.push_back(w.get<std::string>());
  return out;
}
std::string follow_how(const json &shot) {
  const json f = shot.is_object() ? shot.value("follow", json()) : json();
  return f.is_object() && f.value("how", json()) == "turn" ? "turn" : "move";
}
bool followed_by_moving_camera(const json &shot, const std::string &placement) {
  const std::vector<std::string> who = followed(shot);
  return follow_how(shot) == "move" && std::find(who.begin(), who.end(), placement) != who.end();
}

// One person's part of the action in a shot: the words, and how fast the walk, the pick up, the hand and the pose change are.
struct PersonPart {
  std::string name, words, rest; // rest: the words after the name
  double walk_metres = 0.0, walk_seconds = 0.0, pose_seconds = -1.0, take_seconds = -1.0, hand_seconds = -1.0;
  std::string pose_change, take_words, hand_words;
};

std::string placed_name(const json &scene, const json &cast, const std::string &placement) {
  return text_at(object_at(cast, text_at(object_at(object_at(scene, "placements"), placement.c_str()), "entry").c_str()), "name");
}

// The way a piece of walk goes, as the camera at the shot's start sees it; `followed`: the camera goes with them (Step 12), so they
// stay in the frame and do not cross it.
std::string way_words(V3 step, V3 forward, V3 right, bool followed) {
  const double ahead = dot(step, forward), side = dot(step, right);
  if (std::abs(ahead) >= std::abs(side))
    return ahead < 0.0 ? "towards the camera" : "away from the camera";
  if (followed)
    return side > 0.0 ? "to the right" : "to the left";
  return side > 0.0 ? "across the frame from left to right" : "across the frame from right to left";
}

double distance_to_segment(V3 p, V3 a, V3 b) {
  const V3 ab{b.x - a.x, 0.0, b.z - a.z}, ap{p.x - a.x, 0.0, p.z - a.z};
  const double len = ab.x * ab.x + ab.z * ab.z, k = len > 1e-12 ? std::clamp((ap.x * ab.x + ap.z * ab.z) / len, 0.0, 1.0) : 0.0;
  return ground_length(V3{ap.x - ab.x * k, 0.0, ap.z - ab.z * k});
}

// A piece of walk through `points` (where it is when the piece starts in the shot, the path's points passed, where it is when it
// ends) in `secs` seconds: "walks round the table to the door", "walks past the lamp", "walks towards the camera, then to the left".
// `goal`: the placement it walks to ("to", or "towards" when it gets there only in a later shot), empty when none.
std::string walk_piece_words(const json &scene, const json &cast, const std::vector<V3> &points, double secs, const std::string &goal, bool arrives,
                             V3 forward, V3 right, bool followed, double &metres) {
  metres = 0.0;
  std::vector<V3> legs; // legs within 30 degrees of each other are one
  for (size_t i = 0; i + 1 < points.size(); ++i) {
    const V3 step = minus(points[i + 1], points[i]);
    metres += ground_length(step);
    if (ground_length(step) < 0.05)
      continue;
    if (!legs.empty() && std::abs(wrap180(heading_of(step) - heading_of(legs.back()))) < 30.0)
      legs.back() = {legs.back().x + step.x, legs.back().y + step.y, legs.back().z + step.z};
    else
      legs.push_back(step);
  }
  const double speed = metres / std::max(0.2, secs);
  std::string text = speed < 0.8 ? "walks slowly" : speed < 1.8 ? "walks" : speed < 3.0 ? "hurries" : "runs";
  // Round a thing: the straight way from the piece's start to its end goes through (near) it, and the path goes round it; as the
  // camera sees it, behind it or in front of it when the path passes on its far or near side.
  std::string by;
  if (legs.size() > 1) {
    double best = 1e30;
    const json &placements = object_at(scene, "placements");
    for (auto p = placements.begin(); p != placements.end(); ++p) {
      const json &entry = object_at(cast, text_at(*p, "entry").c_str());
      if (entry.value("kind", std::string()) != "prop" || p.key() == goal || thing_moves(scene, p.key()))
        continue;
      const V3 c = point_of(p->value("position", json::array({0, 0, 0})));
      const double chord = distance_to_segment(c, points.front(), points.back());
      double path = 1e30;
      V3 nearest = points.front(); // the path's nearest point to it, of its points and its legs' middles
      for (size_t i = 0; i < points.size(); ++i) {
        const V3 middle = i + 1 < points.size() ? lerp(points[i], points[i + 1], 0.5) : points[i];
        if (i + 1 < points.size())
          path = std::min(path, distance_to_segment(c, points[i], points[i + 1]));
        for (const V3 &q : {points[i], middle})
          if (ground_length(minus(q, c)) < ground_length(minus(nearest, c)))
            nearest = q;
      }
      if (chord < 0.8 && path > chord + 0.2 && chord < best) {
        best = chord;
        const V3 side = minus(nearest, c);
        const double ahead = dot(side, forward), across = dot(side, right);
        const std::string name = the_name(text_at(entry, "name"));
        by = std::abs(ahead) > std::abs(across) ? (ahead > 0.0 ? "behind " : "in front of ") + name : "round " + name;
      }
    }
  }
  // Past a thing: a point it walks through within 1.5 m of one.
  if (by.empty())
    for (size_t i = 1; i + 1 < points.size() && by.empty(); ++i)
      if (const std::string near = support_near(scene, cast, points[i], goal, 1.5); !near.empty())
        by = "past " + the_name(placed_name(scene, cast, near));
  if (!by.empty())
    text += " " + by;
  if (!goal.empty())
    text += (arrives ? " to " : " towards ") + the_name(placed_name(scene, cast, goal));
  else if (by.empty()) {
    std::vector<std::string> ways; // the way of each leg as the camera sees it; two the same in a row are one
    for (const V3 &leg : legs)
      if (const std::string way = way_words(leg, forward, right, followed); ways.empty() || ways.back() != way)
        ways.push_back(way);
    for (size_t i = 0; i < ways.size() && i < 3; ++i)
      text += (i == 0 ? " " : ", then ") + ways[i];
  }
  return text;
}

std::vector<PersonPart> person_parts(const json &scene, const json &shot, const json &cast, double seconds) {
  std::vector<PersonPart> out;
  const auto [a, b] = shot_span(shot);
  seconds = std::max(0.5, seconds);
  const double per = seconds / std::max(1e-6, b - a); // seconds of the shot per unit of the action
  const json camera = camera_at(shot, 0.0);
  const V3 ps = point_of(camera["position"]), ts = point_of(camera["target"]);
  const V3 forward = unit(V3{ts.x - ps.x, 0.0, ts.z - ps.z}), right = unit(cross(forward, V3{0, 1, 0}));
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    if (!is_person(cast, *p) || !p->value("end", json()).is_object())
      continue;
    const Action act = action_of(scene, *p);
    PersonPart part;
    part.name = text_at(object_at(cast, text_at(*p, "entry").c_str()), "name");
    std::vector<std::string> parts;
    const bool followed = followed_by_moving_camera(shot, p.key());
    const std::string thing = own_thing(act), thing_words = thing.empty() ? std::string() : the_name(placed_name(scene, cast, thing));
    const bool takes = act.stop_at >= 0;
    const std::string take_from =
        takes ? support_near(scene, cast, point_of(object_at(placements, act.take.c_str()).value("position", json::array({0, 0, 0}))), act.take, 1.0) : std::string();
    const std::string end_goal = support_near(scene, cast, act.end.at, "", 1.0);
    std::string last_goal;
    // The walk: one piece, or two with the stop to pick something up between them.
    struct Piece {
      double from, to;
      std::string goal;
    };
    std::vector<Piece> pieces;
    if (takes)
      pieces = {{0.0, act.stop_from, take_from.empty() ? act.take : take_from}, {act.stop_to, act.walk_to, end_goal}};
    else
      pieces = {{0.0, act.walk_to, end_goal}};
    for (size_t k = 0; k < pieces.size(); ++k) {
      const Piece &piece = pieces[k];
      const double t0 = std::max(a, piece.from), t1 = std::min(b, piece.to);
      if (act.walks && t1 - t0 > 1e-6) {
        std::vector<V3> points = {state_at(act, t0).at};
        for (size_t i = 0; i < act.path.size(); ++i)
          if (act.reach[i] > t0 + 1e-9 && act.reach[i] < t1 - 1e-9)
            points.push_back(act.path[i]);
        points.push_back(state_at(act, t1).at);
        double metres = 0.0;
        const std::string words = walk_piece_words(scene, cast, points, (t1 - t0) * per, piece.goal, b >= piece.to - 1e-9, forward, right, followed, metres);
        if (metres > 0.05) {
          parts.push_back(words);
          part.walk_metres += metres;
          part.walk_seconds += (t1 - t0) * per;
          last_goal = piece.goal;
        }
      }
      // The pick up, after the first piece.
      if (k == 0 && takes && a < take_time(act) && b >= take_time(act)) {
        std::string words = "picks up " + the_name(placed_name(scene, cast, act.take));
        if (!take_from.empty() && last_goal != take_from)
          words += " from " + the_name(placed_name(scene, cast, take_from));
        parts.push_back(words);
        part.take_words = words;
        part.take_seconds = overlap(act.stop_from, act.stop_to, a, b) * per;
        last_goal.clear();
      }
    }
    // The turn after the walk.
    if (act.turns && overlap(act.walk_to, act.turn_to, a, b) > 1e-6) {
      const double t0 = std::max(a, act.walk_to), t1 = std::min(b, act.turn_to);
      const double delta = wrap180(state_at(act, t1).turn - (t0 <= act.walk_to ? (act.walks ? act.heading : act.start.turn) : state_at(act, t0).turn));
      if (std::abs(delta) > 135.0)
        parts.push_back("turns round");
      else if (std::abs(delta) > 45.0)
        parts.push_back(delta > 0.0 ? "turns left" : "turns right");
    }
    // The hand: puts it down, or hands it over.
    if (act.hands && !thing.empty() && a < hand_time(act) && b >= hand_time(act)) {
      std::string words;
      if (act.leave == "give")
        words = "hands " + thing_words + " to " + placed_name(scene, cast, act.give_to);
      else {
        words = "puts " + thing_words + " down";
        if (const std::string on = support_near(scene, cast, act.end.at, thing, 1.0); !on.empty())
          words += on == last_goal ? " on it" : " on " + the_name(placed_name(scene, cast, on));
      }
      parts.push_back(words);
      part.hand_words = words;
      part.hand_seconds = overlap(act.turn_to, act.hand_to, a, b) * per;
    }
    // The pose change, at the middle of its part.
    const double change = act.hand_to + (1.0 - act.hand_to) * 0.5;
    if (act.poses && a < change && b >= change) {
      std::string words = pose_change_words(act.walks ? "standing" : act.start.pose, act.end.pose);
      if (!words.empty()) {
        if (act.end.pose == "sitting") {
          if (const std::string seat = support_near(scene, cast, act.end.at, "", 1.0); !seat.empty())
            words += seat == last_goal ? " on it" : " on " + the_name(placed_name(scene, cast, seat));
        }
        parts.push_back(words);
        part.pose_change = words;
        part.pose_seconds = overlap(act.hand_to, 1.0, a, b) * per;
      }
    }
    if (parts.empty())
      continue;
    part.rest = joined(parts);
    part.words = part.name + " " + part.rest + ".";
    out.push_back(std::move(part));
  }
  return out;
}

} // namespace

json placement_at(const json &scene, const json &placement, double t) {
  const State s = state_at(action_of(scene, placement), t);
  return {{"position", point_json(s.at)}, {"turn", std::round(s.turn * 10.0) / 10.0}, {"pose", s.pose}};
}

json thing_at(const json &scene, const json &cast, const std::string &placement, double t) {
  const ThingState st = thing_state(scene, cast, placement, t);
  json out = {{"position", point_json(st.at)}, {"turn", std::round(st.turn * 10.0) / 10.0}};
  if (!st.held_by.empty())
    out["held_by"] = st.held_by;
  if (st.put)
    out["put_on"] = st.put_on.empty() ? json(nullptr) : json(st.put_on);
  return out;
}

json where_at(const json &scene, const json &cast, const std::string &placement, double t) {
  const json &p = object_at(object_at(scene, "placements"), placement.c_str());
  if (p.empty())
    return json();
  if (is_person(cast, p))
    return placement_at(scene, p, t);
  json out = thing_at(scene, cast, placement, t);
  out["pose"] = p.value("pose", std::string("standing"));
  return out;
}

std::string held_by(const json &scene, const json &cast, const std::string &person, double t) {
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p)
    if (!is_person(cast, *p) && thing_moves(scene, p.key()) && thing_state(scene, cast, p.key(), t).held_by == person)
      return p.key();
  return {};
}

bool placement_moves(const json &placement) { return placement.is_object() && placement.value("end", json()).is_object(); }

std::array<double, 2> shot_span(const json &shot) {
  const json span = shot.is_object() ? shot.value("span", json()) : json();
  if (span.is_array() && span.size() == 2 && span[0].is_number() && span[1].is_number()) {
    const double a = span[0].get<double>(), b = span[1].get<double>();
    if (a >= 0.0 && b <= 1.0 && a < b)
      return {a, b};
  }
  return {0.0, 1.0};
}

double action_time(const json &shot, double t) {
  const auto [a, b] = shot_span(shot);
  return a + (b - a) * std::clamp(t, 0.0, 1.0);
}

bool action_moves(const json &scene, const json &shot) {
  const auto [a, b] = shot_span(shot);
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    if (!placement_moves(*p))
      continue;
    const Action act = action_of(scene, *p);
    const State s0 = state_at(act, a), s1 = state_at(act, b);
    if (std::sqrt(dot(minus(s1.at, s0.at), minus(s1.at, s0.at))) > 0.01 || std::abs(wrap180(s1.turn - s0.turn)) > 1.0 || s0.pose != s1.pose)
      return true;
    // A walk there and back inside the span, or a pose that changes and changes back: none here (one end each).
  }
  return false;
}

bool shot_moves(const json &scene, const json &shot) { return camera_moves(shot) || action_moves(scene, shot); }

std::string action_words(const json &scene, const json &shot, const json &cast, double seconds) {
  // People who only walk the same way are said together: "Mara and Tomas walk towards the camera." (Step 12, walking side by side)
  const std::vector<PersonPart> parts = person_parts(scene, shot, cast, seconds);
  const auto plural = [](const std::string &rest) -> std::string {
    if (rest.find(',') != std::string::npos || rest.find(" and ") != std::string::npos)
      return {}; // more than a walk
    for (const auto &[one, many] : {std::pair<const char *, const char *>{"walks slowly ", "walk slowly "}, {"walks ", "walk "}, {"hurries ", "hurry "}, {"runs ", "run "}})
      if (rest.rfind(one, 0) == 0)
        return many + rest.substr(std::string(one).size());
    return {};
  };
  std::string text;
  std::vector<bool> said(parts.size(), false);
  for (size_t i = 0; i < parts.size(); ++i) {
    if (said[i])
      continue;
    std::vector<std::string> names = {parts[i].name};
    if (!plural(parts[i].rest).empty())
      for (size_t j = i + 1; j < parts.size(); ++j)
        if (!said[j] && parts[j].rest == parts[i].rest) {
          names.push_back(parts[j].name);
          said[j] = true;
        }
    text += (text.empty() ? "" : " ") + (names.size() > 1 ? joined(names) + " " + plural(parts[i].rest) + "." : parts[i].words);
  }
  return text;
}

std::vector<std::string> action_warnings(const json &scene, const json &shot, const json &cast, double seconds) {
  std::vector<std::string> out;
  const auto number = [](double v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f", v);
    return std::string(buf);
  };
  for (const PersonPart &part : person_parts(scene, shot, cast, seconds)) {
    if (part.walk_seconds > 0.0 && part.walk_metres / part.walk_seconds > 3.0)
      out.push_back(part.name + " goes " + number(part.walk_metres) + " m in " + number(part.walk_seconds) +
                    " s of the shot: this will look rushed. Give the shot more seconds, a shorter walk, or a smaller part of the action.");
    if (part.pose_seconds >= 0.0 && part.pose_seconds < 1.0)
      out.push_back(part.name + " " + part.pose_change + " in " + number(part.pose_seconds) +
                    " s: this will look rushed. Give the shot more seconds, or more of the action after the walk.");
    if (part.take_seconds >= 0.0 && part.take_seconds < 0.75) // Step 13: the hands need time too
      out.push_back(part.name + " " + part.take_words + " in " + number(part.take_seconds) +
                    " s: this will look rushed. Give the shot more seconds, or a smaller part of the action.");
    if (part.hand_seconds >= 0.0 && part.hand_seconds < 0.8)
      out.push_back(part.name + " " + part.hand_words + " in " + number(part.hand_seconds) +
                    " s: this will look rushed. Give the shot more seconds, or a smaller part of the action.");
  }
  // A give between two who are not near each other then (Step 13).
  const auto [a, b] = shot_span(shot);
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    if (!is_person(cast, *p))
      continue;
    const Action act = action_of(scene, *p);
    const json &to = object_at(placements, act.give_to.c_str());
    if (act.leave != "give" || to.empty() || own_thing(act).empty() || !(a < hand_time(act) && b >= hand_time(act)))
      continue;
    const V3 from = state_at(act, hand_time(act)).at, there = state_at(action_of(scene, to), hand_time(act)).at;
    if (const double apart = ground_length(minus(there, from)); apart > 1.2)
      out.push_back(placed_name(scene, cast, p.key()) + " and " + placed_name(scene, cast, act.give_to) + " are " + number(apart) +
                    " m apart when " + the_name(placed_name(scene, cast, own_thing(act))) +
                    " is handed over. Bring them within a metre of each other: move where one of them ends.");
  }
  return out;
}

json split_action(const json &scene) {
  json out = json::object();
  const std::vector<std::string> order = shots_in_order(scene);
  for (size_t i = 0; i < order.size(); ++i) {
    const auto r = [](double v) { return std::round(v * 1000.0) / 1000.0; };
    out[order[i]] = json::array({r(double(i) / double(order.size())), r(double(i + 1) / double(order.size()))});
  }
  return out;
}

// ---- a camera that follows someone (Step 12) --------------------------------------------------------------------------------------------

namespace {

// The middle of the people followed at the action's time `t`, on the ground; false when none of them is placed.
bool follow_middle(const json &scene, const json &shot, double t, V3 &out) {
  const json &placements = object_at(scene, "placements");
  V3 sum{0, 0, 0};
  int n = 0;
  for (const std::string &who : followed(shot)) {
    const json &p = object_at(placements, who.c_str());
    if (p.empty())
      continue;
    const V3 at = point_of(placement_at(scene, p, t)["position"]);
    sum = {sum.x + at.x, sum.y + at.y, sum.z + at.z};
    ++n;
  }
  if (n == 0)
    return false;
  out = {sum.x / n, sum.y / n, sum.z / n};
  return true;
}

std::string one_decimal_text(double v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.1f", v);
  return buf;
}

} // namespace

bool camera_follows(const json &shot) { return !followed(shot).empty(); }

json camera_at(const json &scene, const json &shot, double t) {
  if (!camera_follows(shot))
    return camera_at(shot, t);
  const json cam = full_camera(shot.value("camera", json()));
  V3 m0, mt;
  if (!follow_middle(scene, shot, action_time(shot, 0.0), m0) || !follow_middle(scene, shot, action_time(shot, t), mt))
    return cam;
  const V3 ps = point_of(cam["position"]), ts = point_of(cam["target"]);
  json out = cam;
  if (follow_how(shot) == "turn") { // stays where it stands and turns with them: they keep their place across the frame
    const V3 a = minus(m0, ps), b = minus(mt, ps);
    if (ground_length(a) > 0.1 && ground_length(b) > 0.1) {
      const double delta = wrap180((std::atan2(b.x, b.z) - std::atan2(a.x, a.z)) * 180.0 / kPi);
      const V3 look = turned(minus(ts, ps), delta);
      out["target"] = point_json(V3{ps.x + look.x, ps.y + look.y, ps.z + look.z});
    }
  } else { // moves with them: where it stands and what it looks at go along with the walk
    const V3 d = minus(mt, m0);
    out["position"] = point_json(V3{ps.x + d.x, ps.y + d.y, ps.z + d.z});
    out["target"] = point_json(V3{ts.x + d.x, ts.y + d.y, ts.z + d.z});
  }
  return out;
}

std::string camera_follow_words(const json &scene, const json &shot, const json &cast, double seconds) {
  if (!camera_follows(shot))
    return {};
  V3 m0, m1;
  if (!follow_middle(scene, shot, action_time(shot, 0.0), m0) || !follow_middle(scene, shot, action_time(shot, 1.0), m1))
    return {};
  const V3 walk = minus(m1, m0);
  if (ground_length(walk) < 0.3)
    return {}; // they do not walk in this shot: a still camera (follow_warnings says so)
  std::vector<std::string> names;
  const json &placements = object_at(scene, "placements");
  for (const std::string &who : followed(shot)) {
    const json &p = object_at(placements, who.c_str());
    if (const std::string name = text_at(object_at(cast, text_at(p, "entry").c_str()), "name"); !name.empty())
      names.push_back(name);
  }
  if (names.empty())
    return {};
  // Side by side: two or more who keep within 1.5 m of each other all the way.
  bool together = names.size() > 1;
  for (int i = 0; together && i <= 10; ++i) {
    std::vector<V3> at;
    for (const std::string &who : followed(shot))
      if (const json &p = object_at(placements, who.c_str()); !p.empty())
        at.push_back(point_of(placement_at(scene, p, action_time(shot, i / 10.0))["position"]));
    for (size_t a = 0; a < at.size(); ++a)
      for (size_t b = a + 1; b < at.size(); ++b)
        together = together && ground_length(minus(at[a], at[b])) <= 1.5;
  }
  const std::string who = joined(names) + (together ? (names.size() == 2 ? " as they walk side by side" : " as they walk together") : "");
  const bool slow = ground_length(walk) / std::max(0.5, seconds) < 0.8;
  if (follow_how(shot) == "turn")
    return std::string("The camera stays in place and ") + (slow ? "slowly " : "") + "pans to follow " + who + ".";
  const json cam = full_camera(shot.value("camera", json()));
  const V3 off = minus(point_of(cam["position"]), m0);
  const double along = ground_length(off) < 0.1 ? 0.0 : (off.x * walk.x + off.z * walk.z) / (ground_length(off) * ground_length(walk));
  const std::string pace = slow ? "slowly " : "";
  if (along > std::cos(50.0 * kPi / 180.0))
    return "The camera " + pace + "moves backwards ahead of " + who + ", leading the walk and keeping the same distance.";
  if (along < -std::cos(50.0 * kPi / 180.0))
    return "The camera " + pace + "follows behind " + who + ", keeping the same distance.";
  return "The camera " + pace + "tracks alongside " + who + ", keeping the same distance.";
}

double walk_seconds(const json &scene, const json &shot) {
  const auto [a, b] = shot_span(shot);
  double longest = 0.0;
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    if (!placement_moves(*p))
      continue;
    const Action act = action_of(scene, *p);
    longest = std::max(longest, act.seconds * (b - a));
  }
  return longest;
}

double shot_seconds(const json &scene, const json &shot) {
  const double lines = lines_seconds(shot_lines(scene, shot));
  const double action = std::ceil(walk_seconds(scene, shot) * 2.0 - 1e-9) / 2.0; // the shot's part of the action, at its own pace
  if (lines <= 0.0) // Step 14d: as long as the action takes (3 to 15 s); a shot where nobody moves 5 s
    return action <= 0.0 ? 5.0 : std::clamp(action, 3.0, 15.0);
  return std::max(lines, action);
}

std::vector<std::string> follow_warnings(const json &scene, const json &shot, const json &cast, double seconds) {
  std::vector<std::string> out;
  std::vector<std::string> names;
  const json &placements = object_at(scene, "placements");
  for (const std::string &who : followed(shot))
    names.push_back(text_at(object_at(cast, text_at(object_at(placements, who.c_str()), "entry").c_str()), "name"));
  const std::string who = joined(names);
  V3 m0, m1;
  if (camera_follows(shot) && follow_middle(scene, shot, action_time(shot, 0.0), m0) && follow_middle(scene, shot, action_time(shot, 1.0), m1)) {
    if (ground_length(minus(m1, m0)) < 0.3)
      out.push_back("The camera follows " + who + ", who " + (names.size() > 1 ? "do" : "does") +
                    " not walk in this shot: it will stand still. Give them an end (where they go), or a span of the action with the walk in it.");
    else if (follow_how(shot) == "turn")
      for (int i = 0; i <= 20; ++i) { // stays and turns: they must not walk into it or past it
        V3 m;
        follow_middle(scene, shot, action_time(shot, i / 20.0), m);
        const V3 cam = point_of(full_camera(shot.value("camera", json()))["position"]);
        if (ground_length(minus(m, cam)) < 1.0) {
          out.push_back(who + " come" + (names.size() > 1 ? "" : "s") + " within 1 m of the camera at " + std::to_string(i * 5) +
                        " % of the shot: a camera that stays and turns cannot keep them in the frame. Stand it further from the walk, or let it move with them.");
          break;
        }
      }
  }
  // Walking and talking (Step 11 with a walk): lines that go on well after the walk ends.
  const double lines = lines_seconds(shot_lines(scene, shot)), walk = walk_seconds(scene, shot);
  if (lines > 0.0 && walk > 0.0 && lines > walk + 2.0)
    out.push_back("The lines need " + one_decimal_text(lines) + " s and the walk takes " + one_decimal_text(walk) +
                  " s: the lines go on after the walk ends, and the model may stop the people or make up more walk. Make the walk longer, or share the lines with another shot.");
  (void)seconds;
  return out;
}

json keyframe_times(const json &scene, const json &shot, const json &cast, double seconds, bool lead, std::vector<std::string> *notes) {
  struct Run {
    double t = 0.0, score = 1e30;
    std::string who, behind;
    bool walking = false;
  };
  std::vector<Run> runs;
  seconds = std::max(0.5, seconds);
  constexpr int kSteps = 60;
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    if (!is_person(cast, *p) || !placement_moves(*p))
      continue;
    const Action act = action_of(scene, *p);
    const auto walking_at = [&](double t) { // moving then (Step 16a: the words say so)
      const V3 a = state_at(act, action_time(shot, std::max(0.0, t - 1.0 / kSteps))).at, b = state_at(act, action_time(shot, std::min(1.0, t + 1.0 / kSteps))).at;
      return ground_length(minus(a, b)) > 0.01;
    };
    for (auto x = placements.begin(); x != placements.end(); ++x) {
      const json &entry = object_at(cast, text_at(*x, "entry").c_str());
      if (entry.value("kind", std::string()) != "prop" || thing_moves(scene, x.key()) || small_thing(entry) || entry_height(cast, *x, 0.75) < 0.4)
        continue;
      const json spec = stand_in_spec(entry);
      const json size = spec.is_object() ? spec.value("size_m", json()) : json();
      const double half = size.is_array() && size.size() == 3 && size[0].is_number() && size[2].is_number()
                              ? std::max(size[0].get<double>(), size[2].get<double>()) * 0.5
                              : 0.6;
      const V3 c = point_of(x->value("position", json::array({0, 0, 0})));
      // Already on its far side, near it, when the shot starts (Step 16c): the first frame shows her beyond it, and the video keeps her
      // there without help; a keyframe did harm (FILM_LAB 68, Around).
      {
        const json cam = camera_at(scene, shot, 0.0);
        const V3 at = point_of(cam["position"]), target = point_of(cam["target"]);
        const V3 f = unit(V3{target.x - at.x, 0.0, target.z - at.z});
        const V3 me = state_at(act, action_time(shot, 0.0)).at;
        const double zt = dot(minus(c, at), f), zp = dot(minus(me, at), f);
        if (zt > 0.3 && zp > zt + 0.3 && ground_length(minus(me, c)) < half + 2.0) {
          if (notes)
            notes->push_back(placed_name(scene, cast, p.key()) + " starts behind " + the_name(placed_name(scene, cast, x.key())) + ": no keyframe.");
          continue;
        }
      }
      Run run;
      bool in = false;
      const auto close = [&] {
        if (in && run.score < 1e29)
          runs.push_back(run);
        in = false;
        run = Run{};
      };
      for (int i = 0; i <= kSteps; ++i) {
        const double t = double(i) / kSteps;
        const json cam = camera_at(scene, shot, t);
        const V3 at = point_of(cam["position"]), target = point_of(cam["target"]);
        const V3 f = unit(V3{target.x - at.x, 0.0, target.z - at.z}), r = unit(cross(f, V3{0, 1, 0}));
        const V3 me = state_at(act, action_time(shot, t)).at;
        const double zt = dot(minus(c, at), f), zp = dot(minus(me, at), f);
        bool behind = false;
        double lateral = 1e30;
        if (zt > 0.3 && zp > zt + 0.3) { // farther from the camera than the thing: seen in line with it?
          lateral = std::abs(dot(minus(me, at), r) * zt / zp - dot(minus(c, at), r));
          behind = lateral < half + 0.1 && ground_length(minus(me, c)) < half + 2.0;
        }
        if (!behind) {
          close();
          continue;
        }
        in = true;
        // The keyframe goes where she is most hidden, and not in the first or last second (the first frame and the end hold those).
        const double s = t * seconds;
        if (s >= 1.0 && s <= seconds - 1.0 && lateral < run.score) {
          run.score = lateral;
          run.t = t;
          run.who = p.key();
          run.behind = x.key();
          run.walking = walking_at(t);
        }
      }
      close();
    }
  }
  std::sort(runs.begin(), runs.end(), [](const Run &a, const Run &b) { return a.score < b.score; });
  if (runs.size() > 2)
    runs.resize(2);
  std::sort(runs.begin(), runs.end(), [](const Run &a, const Run &b) { return a.t < b.t; });
  json out = json::array();
  const auto entry = [&](double t, const Run &r, bool is_lead) {
    const std::string who = placed_name(scene, cast, r.who), thing = the_name(placed_name(scene, cast, r.behind));
    json one = {{"t", std::round(t * 1000.0) / 1000.0},
                {"seconds", std::round(t * seconds * 100.0) / 100.0},
                {"who", r.who},
                {"behind", r.behind},
                {"words", is_lead ? who + ", walking towards " + thing + "."
                                  : who + (r.walking ? ", walking," : "") + " is behind " + thing + ", half hidden by it."}};
    if (is_lead)
      one["lead"] = true;
    return one;
  };
  // The lead-in (Step 16a): halfway between the start of her walk in the shot and the first time behind, when that is 1.5 s or more,
  // so the video model sees her already on the way (FILM_LAB 68: with only the far picture she stood, then jumped).
  if (lead && !runs.empty()) {
    const Run &r = runs.front();
    const Action act = action_of(scene, object_at(placements, r.who.c_str()));
    const V3 at0 = state_at(act, action_time(shot, 0.0)).at;
    double t0 = 0.0;
    for (int i = 1; i <= kSteps && double(i) / kSteps < r.t; ++i)
      if (ground_length(minus(state_at(act, action_time(shot, double(i) / kSteps)).at, at0)) > 0.05) {
        t0 = double(i - 1) / kSteps;
        break;
      }
    const double tl = (t0 + r.t) * 0.5;
    if ((r.t - t0) * seconds >= 1.5 && tl * seconds >= 1.0)
      out.push_back(entry(tl, r, true));
  }
  for (const Run &r : runs)
    out.push_back(entry(r.t, r, false));
  return out;
}

// ---- people who talk (Step 11)------------------------------------------------------------------------------------------------------------

json shot_lines(const json &scene, const json &shot) {
  json out = json::array();
  const json ids = shot.is_object() ? shot.value("lines", json()) : json();
  const json all = scene.is_object() ? scene.value("lines", json()) : json();
  if (!ids.is_array() || !all.is_array())
    return out;
  for (const json &line : all)
    if (line.is_object() && line.value("id", json()).is_string() && std::find(ids.begin(), ids.end(), line["id"]) != ids.end())
      out.push_back(line);
  return out;
}

std::string shot_sound(const json &scene, const json &shot) {
  const std::string set = text_at(shot, "sound");
  if (set == "none" || set == "model" || set == "made")
    return set;
  return shot_lines(scene, shot).empty() ? "none" : "model";
}

namespace {

size_t word_count(const std::string &text) {
  size_t words = 0;
  bool in_word = false;
  for (const unsigned char c : text) {
    const bool blank = c == ' ' || c == '\t' || c == '\n' || c == '\r';
    if (!blank && !in_word)
      ++words;
    in_word = !blank;
  }
  return words;
}

// A person placed in the scene, where they are at the action's time t.
struct Person {
  std::string placement, entry, name;
  V3 at;
  double turn = 0.0;
};

std::vector<Person> people_at(const json &scene, const json &cast, double t) {
  std::vector<Person> out;
  const json &placements = object_at(scene, "placements");
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    const json &entry = object_at(cast, text_at(*p, "entry").c_str());
    if (entry.empty() || entry.value("kind", std::string("character")) != "character")
      continue;
    const json now = placement_at(scene, *p, t);
    out.push_back({p.key(), text_at(*p, "entry"), text_at(entry, "name"), point_of(now["position"]), now.value("turn", 0.0)});
  }
  return out;
}

const Person *person(const std::vector<Person> &people, const std::string &placement) {
  for (const Person &p : people)
    if (p.placement == placement)
      return &p;
  return nullptr;
}

// How far a person turns away from looking at `other`, in degrees (0: straight at them).
double looks_away(const Person &p, V3 other) {
  const V3 to = minus(other, p.at);
  if (ground_length(to) < 1e-6)
    return 0.0;
  const double towards = std::atan2(to.x, to.z) * 180.0 / kPi;
  return std::abs(wrap180(towards - p.turn));
}

// Where a person is across the camera's frame: -1 the left edge, 1 the right (beyond for outside it), at chest height.
double across(const Cam &cam, V3 p, double aspect) {
  const V3 f = unit(minus(cam.target, cam.at)), r = unit(cross(f, V3{0, 1, 0}));
  const V3 d = minus(V3{p.x, p.y + 1.2, p.z}, cam.at);
  const double z = std::max(1e-3, dot(d, f));
  return dot(d, r) / z / (std::tan(lens_fov_y(cam.lens, aspect) * 0.5) * aspect);
}

Cam start_camera(const json &shot) { return camera_of(json{{"camera", camera_at(shot, 0.0)}, {"name", text_at(shot, "name")}}); }

std::string one_decimal(double v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.1f", v);
  return buf;
}

} // namespace

double lines_seconds(const json &lines) {
  if (!lines.is_array() || lines.empty())
    return 0.0;
  double s = 1.0 + 0.4 * double(lines.size() - 1);
  for (const json &line : lines)
    s += double(word_count(text_at(line, "text"))) / 2.6;
  return std::ceil(std::max(4.0, s) * 2.0 - 1e-9) / 2.0; // at least 4 s: in 3 s the model starts late and ends the line on the cut
}

std::string listener_of(const json &scene, const json &cast, const json &line, double t) {
  const std::vector<Person> people = people_at(scene, cast, t);
  const std::string who = text_at(line, "who"), to = text_at(line, "to");
  if (!to.empty() && to != who && person(people, to))
    return to;
  const Person *speaker = person(people, who);
  if (!speaker)
    return {};
  std::string faced, nearest;
  double best_angle = 90.0, best_distance = 1e30;
  for (const Person &p : people) {
    if (p.placement == who)
      continue;
    if (const double a = looks_away(*speaker, p.at); a < best_angle) {
      best_angle = a;
      faced = p.placement;
    }
    if (const double d = ground_length(minus(p.at, speaker->at)); d < best_distance) {
      best_distance = d;
      nearest = p.placement;
    }
  }
  return faced.empty() ? nearest : faced;
}

json shot_dialogue(const json &scene, const json &shot, const json &cast, double aspect) {
  json out = {{"subjects", json::array()}, {"lines", json::array()}, {"talk", ""}};
  const json lines = shot_lines(scene, shot);
  if (lines.empty())
    return out;
  const double t = action_time(shot, 0.0);
  const std::vector<Person> people = people_at(scene, cast, t);
  const Cam cam = start_camera(shot);
  // The subjects: the people in the frame, then the speakers out of it.
  std::vector<const Person *> subjects;
  std::vector<bool> seen;
  for (const Person &p : people)
    if (sees(cam, p.at, aspect)) {
      subjects.push_back(&p);
      seen.push_back(true);
    }
  for (const json &line : lines)
    if (const Person *p = person(people, text_at(line, "who")); p && std::find(subjects.begin(), subjects.end(), p) == subjects.end()) {
      subjects.push_back(p);
      seen.push_back(false);
    }
  const auto number = [&](const Person *p) { return int(std::find(subjects.begin(), subjects.end(), p) - subjects.begin()) + 1; };
  const auto tag = [&](const Person *p) { return "<Subject " + std::to_string(number(p)) + ">"; };
  const auto side_of = [&](const Person &p) {
    const double x = across(cam, p.at, aspect);
    return x < -0.33 ? "left" : x > 0.33 ? "right" : "middle";
  };
  const auto distance = [&](const Person &p) { return std::sqrt(dot(minus(p.at, cam.at), minus(p.at, cam.at))); };
  for (size_t i = 0; i < subjects.size(); ++i)
    out["subjects"].push_back({{"placement", subjects[i]->placement}, {"entry", subjects[i]->entry}, {"name", subjects[i]->name},
                               {"in_frame", bool(seen[i])}, {"side", side_of(*subjects[i])}, {"distance_m", std::round(distance(*subjects[i]) * 100.0) / 100.0}});
  // The lines, and the words of who speaks to whom (once for each speaker and listener).
  std::vector<std::string> talk, said;
  std::vector<const Person *> speakers;
  for (const json &line : lines) {
    const Person *s = person(people, text_at(line, "who"));
    if (!s)
      continue;
    json one = {{"subject", number(s)}, {"text", text_at(line, "text")}};
    for (const char *key : {"tone", "language"})
      if (!text_at(line, key).empty())
        one[key] = text_at(line, key);
    out["lines"].push_back(std::move(one));
    const Person *l = person(people, listener_of(scene, cast, line, t));
    const std::string pair = s->placement + ">" + (l ? l->placement : "");
    if (std::find(said.begin(), said.end(), pair) != said.end())
      continue;
    said.push_back(pair);
    if (std::find(speakers.begin(), speakers.end(), s) == speakers.end())
      speakers.push_back(s);
    const bool s_seen = seen[size_t(number(s) - 1)];
    const auto l_at = l ? std::find(subjects.begin(), subjects.end(), l) : subjects.end();
    const bool l_seen = l_at != subjects.end() && seen[size_t(l_at - subjects.begin())];
    if (!s_seen) {
      talk.push_back("The voice of " + tag(s) + " is heard from off screen; " + tag(s) + " is never seen in the picture" +
                     (l_seen ? ", and " + tag(l) + " listens" : "") + ".");
    } else if (l && l_seen) {
      std::string words = tag(s) + " looks at " + tag(l) + " and speaks to them.";
      if (distance(*l) + 0.5 < distance(*s) && std::string(side_of(*l)) != "middle")
        words = tag(l) + " is at the " + side_of(*l) + " edge of the frame, nearer the camera and out of focus; " + words;
      talk.push_back(words);
    } else if (l) {
      const double x = across(cam, l->at, aspect);
      talk.push_back(tag(s) + " looks off to the " + std::string(x < 0 ? "left" : "right") + " of the frame and speaks to " + l->name +
                     ", who is not in the picture.");
    } else {
      talk.push_back(tag(s) + " speaks.");
    }
  }
  for (size_t i = 0; i < subjects.size(); ++i)
    if (seen[i] && std::find(speakers.begin(), speakers.end(), subjects[i]) == speakers.end())
      talk.push_back(tag(subjects[i]) + " does not speak.");
  std::string text;
  for (const std::string &w : talk)
    text += (text.empty() ? "" : " ") + w;
  out["talk"] = text;
  return out;
}

std::vector<std::string> line_warnings(const json &scene, const json &shot, const json &cast, double seconds) {
  std::vector<std::string> out;
  const json lines = shot_lines(scene, shot);
  if (lines.empty())
    return out;
  const double t = action_time(shot, 0.0);
  const std::vector<Person> people = people_at(scene, cast, t);
  if (lines.size() > 3)
    out.push_back("The shot carries " + std::to_string(lines.size()) + " lines: three at most is what one shot says well. Give some to the next shot.");
  std::vector<std::string> speakers;
  for (const json &line : lines) {
    const std::string who = text_at(line, "who");
    if (std::find(speakers.begin(), speakers.end(), who) != speakers.end())
      continue;
    speakers.push_back(who);
    const Person *s = person(people, who);
    if (!s)
      continue;
    if (gen::cast_voice(object_at(cast, s->entry.c_str())).empty())
      out.push_back(s->name + " speaks but has no voice sample, so the model picks a voice: it may change from shot to shot. Give the cast "
                              "entry a voice (a few seconds of that voice alone).");
    if (const Person *l = person(people, listener_of(scene, cast, line, t)); l && looks_away(*s, l->at) > 100.0)
      out.push_back(s->name + " speaks to " + l->name + " but faces away from them. Turn " + s->name + " towards " + l->name + ", or say why in the prompt.");
  }
  if (speakers.size() > 3)
    out.push_back(std::to_string(speakers.size()) + " people speak in the shot: the model takes three voices at most.");
  const double need = lines_seconds(lines);
  if (need > 14.0)
    out.push_back("The lines need about " + one_decimal(need) + " s, longer than one shot of the model (14 s). Share them over two shots.");
  if (seconds > 0.0 && seconds + 0.25 < need)
    out.push_back("The lines need about " + one_decimal(need) + " s, and the shot is " + one_decimal(seconds) + " s: the last words will be cut.");
  else if (seconds > 0.0 && seconds > need + 3.0)
    out.push_back("The shot is " + one_decimal(seconds) + " s and its lines take about " + one_decimal(need) +
                  " s: the model fills the rest with made-up words. Make it shorter, and carry the action on in a shot where nobody speaks.");
  return out;
}

json split_lines(const json &scene) {
  json out = json::object();
  const std::vector<std::string> order = shots_in_order(scene);
  if (order.empty())
    return out;
  // Runs of one speaker, in order.
  std::vector<std::vector<std::string>> runs;
  std::string last;
  for (const json &line : scene.is_object() ? scene.value("lines", json::array()) : json::array()) {
    if (!line.is_object() || !line.value("id", json()).is_string())
      continue;
    const std::string who = text_at(line, "who");
    if (runs.empty() || who != last)
      runs.emplace_back();
    runs.back().push_back(line["id"].get<std::string>());
    last = who;
  }
  const size_t shots = order.size(), count = runs.size();
  for (size_t i = 0; i < shots; ++i)
    out[order[i]] = json::array();
  for (size_t r = 0; r < count; ++r) // run r to shot r * shots / count: the first shots speak, a later one may only listen
    for (const std::string &id : runs[r])
      out[order[r * shots / count]].push_back(id);
  return out;
}

void check_world(const json &scenes, const json &cast, std::vector<Problem> &out) {
  if (!scenes.is_object())
    return;
  const auto in_cast = [&](const json &v) -> const json * {
    if (!v.is_string() || !cast.is_object())
      return nullptr;
    const auto it = cast.find(v.get<std::string>());
    return it != cast.end() && it->is_object() ? &*it : nullptr;
  };
  std::map<std::string, std::string> scene_names; // lowered name -> the first scene that has it
  for (auto s = scenes.begin(); s != scenes.end(); ++s) {
    const auto add = [&](const std::string &path, const std::string &target, std::string message, std::string hint) {
      out.push_back(Problem{"G_WORLD", path, target, std::move(message), std::move(hint)});
    };
    const std::string &sid = s.key();
    if (!s->is_object()) {
      add(sid, sid, "The scene " + sid + " must be an object.", "Give it a name.");
      continue;
    }
    const std::string name = text_at(*s, "name");
    if (name.empty())
      add(sid + "/name", sid, "The scene " + sid + " has no name.", "Give it a name: it is how the editor and agents ask for it.");
    else if (const auto [first, fresh] = scene_names.emplace(lowered(name), sid); !fresh)
      add(sid + "/name", sid, "Two scenes are named \"" + name + "\": " + first->second + " and " + sid + ".", "Give each its own name.");
    if (const auto set = s->find("set"); set != s->end() && !set->is_null()) {
      const json *entry = in_cast(*set);
      if (!entry)
        add(sid + "/set", sid, "The set of the scene \"" + name + "\" is not an entry of the cast.",
            "Name a location of the cast (character.list kind location), or take the set away.");
      else if (text_at(*entry, "kind") != "location")
        add(sid + "/set", sid, "The set of the scene \"" + name + "\" is " + text_at(*entry, "name") + ", which is not a location.",
            "Use an entry of the kind location; a person or a thing is placed in the scene instead.");
    }
    for (auto p = object_at(*s, "placements").begin(); p != object_at(*s, "placements").end(); ++p) {
      const std::string &pid = p.key();
      if (!p->is_object()) {
        add(pid, pid, "The placement " + pid + " must be an object.", "Write {\"entry\": \"chr_…\", \"position\": [0, 0, 0], \"turn\": 0}.");
        continue;
      }
      if (!in_cast(p->value("entry", json())))
        add(pid + "/entry", pid, "A placement in the scene \"" + name + "\" stands for something that is not in the cast.",
            "Name an entry of the cast (chr_…), or take the placement away.");
      if (const auto pos = p->find("position"); pos != p->end() && !is_point(*pos))
        add(pid + "/position", pid, "The position of " + pid + " must be three numbers, x, y and z in metres.", "Write [0, 0, 0] for the middle of the scene.");
      if (const auto turn = p->find("turn"); turn != p->end() && (!turn->is_number() || !std::isfinite(turn->get<double>())))
        add(pid + "/turn", pid, "The turn of " + pid + " must be a number of degrees.", "0 faces +z; 90 faces +x.");
      if (const auto pose = p->find("pose"); pose != p->end() && (!pose->is_string() || !known_pose(pose->get<std::string>())))
        add(pid + "/pose", pid, "The pose of " + pid + " is not one of the poses.",
            "Use standing, walking, sitting, arms_crossed, hand_raised, hand_to_face or looking_down.");
      if (const auto end = p->find("end"); end != p->end() && !end->is_null()) {
        if (!end->is_object())
          add(pid + "/end", pid, "Where " + pid + " ends must be {position?, turn?, pose?}.", "Write {\"position\": [1, 0, 2]}; null when it does not move.");
        else {
          if (const auto pos = end->find("position"); pos != end->end() && !is_point(*pos))
            add(pid + "/end/position", pid, "The end position of " + pid + " must be three numbers, x, y and z in metres.", "Write [1, 0, 2].");
          if (const auto turn = end->find("turn"); turn != end->end() && (!turn->is_number() || !std::isfinite(turn->get<double>())))
            add(pid + "/end/turn", pid, "The end turn of " + pid + " must be a number of degrees.", "0 faces +z; 90 faces +x.");
          if (const auto pose = end->find("pose"); pose != end->end() && (!pose->is_string() || !known_pose(pose->get<std::string>())))
            add(pid + "/end/pose", pid, "The end pose of " + pid + " is not one of the poses.",
                "Use standing, walking, sitting, arms_crossed, hand_raised, hand_to_face or looking_down.");
        }
      }
    }
    // Paths and things (Step 13): via points, what a person holds, takes and leaves; one thing at a time, one holder for a thing.
    {
      const json &placements = object_at(*s, "placements");
      const auto kind_of = [&](const json &v) -> std::string {
        if (!v.is_string() || !placements.contains(v.get<std::string>()))
          return {};
        const json *entry = in_cast(placements[v.get<std::string>()].value("entry", json()));
        return entry ? entry->value("kind", std::string("character")) : std::string();
      };
      std::map<std::string, std::string> holder; // thing -> the first person who holds or takes it
      for (auto p = placements.begin(); p != placements.end(); ++p) {
        if (!p->is_object())
          continue;
        const std::string &pid = p.key();
        const json *me = in_cast(p->value("entry", json()));
        const std::string who = me ? text_at(*me, "name") : pid;
        const bool person = me && me->value("kind", std::string("character")) == "character";
        const json end = p->value("end", json());
        std::vector<std::pair<std::string, std::string>> things; // (what, the path of the field)
        if (const auto h = p->find("holds"); h != p->end() && !h->is_null()) {
          if (!person || kind_of(*h) != "prop")
            add(pid + "/holds", pid, "What " + who + " holds must be a thing placed in the scene, held by a person.",
                "Name a placement of a prop (plc_…), or take holds away.");
          else
            things.emplace_back(h->get<std::string>(), pid + "/holds");
        }
        const json no_end = json::object();
        const json &end_ = end.is_object() ? end : no_end;
        if (const auto via = end_.find("via"); via != end_.end() && !via->is_null()) {
          bool ok = via->is_array() && via->size() <= 8;
          for (const json &v : ok ? *via : json::array())
            ok = ok && is_point(v);
          if (!ok)
            add(pid + "/end/via", pid, "The points " + who + " walks through must be a list of up to 8 points, three numbers each.",
                "Write [[1, 0, 2], [2, 0, 3]]; null when the walk is straight.");
        }
        if (const auto take = end_.find("take"); take != end_.end() && !take->is_null()) {
          if (!person || kind_of(*take) != "prop")
            add(pid + "/end/take", pid, "What " + who + " picks up must be a thing placed in the scene.", "Name a placement of a prop (plc_…), or take it away.");
          else {
            things.emplace_back(take->get<std::string>(), pid + "/end/take");
            // It must be within reach of the path: within a metre of the start, a via point or the end.
            const json &thing = placements[take->get<std::string>()];
            const V3 there = point_of(thing.value("position", json::array({0, 0, 0})));
            std::vector<V3> path = {point_of(p->value("position", json::array({0, 0, 0})))};
            if (end_.value("via", json()).is_array())
              for (const json &v : end_["via"])
                if (is_point(v))
                  path.push_back(point_of(v));
            path.push_back(is_point(end_.value("position", json())) ? point_of(end_["position"]) : path.front());
            double nearest = 1e30;
            for (const V3 &at : path)
              nearest = std::min(nearest, ground_length(minus(at, there)));
            if (nearest > 1.0) {
              char buf[32];
              std::snprintf(buf, sizeof buf, "%.1f", nearest);
              const json *te = in_cast(thing.value("entry", json()));
              add(pid + "/end/take", pid, (te ? text_at(*te, "name") : take->get<std::string>()) + " is " + buf + " m from " + who + "'s path.",
                  "Add a point on the way beside it (end.via), or move it within a metre of the path.");
            }
          }
        }
        if (const auto leave = end_.find("leave"); leave != end_.end() && !leave->is_null()) {
          const bool put = *leave == "put";
          const bool give = leave->is_object() && leave->size() == 1 && kind_of(leave->value("give", json())) == "character" &&
                            leave->value("give", std::string()) != pid;
          if (!put && !give)
            add(pid + "/end/leave", pid, "What " + who + " does at the end with the thing must be \"put\" or {\"give\": a person placed in the scene}.",
                "Write \"put\" to put it down, {\"give\": \"plc_…\"} to hand it to someone else; null to keep it.");
          else if (things.empty())
            add(pid + "/end/leave", pid, who + " has nothing in the hand to put down or hand over.", "Give them holds or end.take first.");
        }
        if (things.size() > 1)
          add(things[1].second, pid, who + " already holds something: one thing at a time.", "Take holds away, or end.take: a person holds one thing at a time.");
        for (const auto &[what, path] : things)
          if (const auto [first, fresh] = holder.emplace(what, pid); !fresh && first->second != pid)
            add(path, pid, "Two people hold or pick up the same thing.", "Let one of them have it, and hand it over with end.leave {give}.");
      }
    }
    std::vector<std::string> line_ids; // the scene's lines (Step 11): who says them is a person placed in the scene
    if (const auto lines = s->find("lines"); lines != s->end() && !lines->is_null()) {
      if (!lines->is_array())
        add(sid + "/lines", sid, "The lines of the scene \"" + name + "\" must be a list.", "Write [{\"id\": \"lin_…\", \"who\": \"plc_…\", \"text\": \"…\"}].");
      else
        for (const json &line : *lines) {
          const std::string lid = text_at(line, "id");
          const auto person_placed = [&](const std::string &pid) {
            const json &p = object_at(object_at(*s, "placements"), pid.c_str());
            const json *entry = p.empty() ? nullptr : in_cast(p.value("entry", json()));
            return entry && entry->value("kind", std::string("character")) == "character";
          };
          if (!line.is_object() || lid.empty() || std::find(line_ids.begin(), line_ids.end(), lid) != line_ids.end()) {
            add(sid + "/lines", sid, "A line of the scene \"" + name + "\" has no ID of its own.", "Give each line an id (scene.update add_line does).");
            continue;
          }
          line_ids.push_back(lid);
          if (!person_placed(text_at(line, "who")))
            add(sid + "/lines/" + lid + "/who", sid, "The line " + lid + " is said by someone who is not a person placed in the scene \"" + name + "\".",
                "Name the placement of the person who says it (scene.get lists them).");
          if (text_at(line, "text").find_first_not_of(" \t\r\n") == std::string::npos)
            add(sid + "/lines/" + lid + "/text", sid, "The line " + lid + " has no words.", "Write what is said.");
          for (const char *key : {"tone", "language"})
            if (line.contains(key) && !line[key].is_string())
              add(sid + "/lines/" + lid + "/" + key, sid, std::string("The ") + key + " of the line " + lid + " must be a text.", "Write it in words, or leave it out.");
          if (line.contains("to") && !line["to"].is_null() && (!person_placed(text_at(line, "to")) || text_at(line, "to") == text_at(line, "who")))
            add(sid + "/lines/" + lid + "/to", sid, "The line " + lid + " is said to someone who is not another person placed in the scene.",
                "Name the placement of the one it is said to, or leave it out (the one the speaker faces).");
        }
    }
    std::map<std::string, std::string> shot_names;
    for (auto h = object_at(*s, "shots").begin(); h != object_at(*s, "shots").end(); ++h) {
      const std::string &hid = h.key();
      if (!h->is_object()) {
        add(hid, hid, "The shot " + hid + " must be an object.", "Give it a name and a camera.");
        continue;
      }
      const std::string shot = text_at(*h, "name");
      if (shot.empty())
        add(hid + "/name", hid, "The shot " + hid + " has no name.", "Give it a name, such as \"Wide\" or \"Close on Mio\".");
      else if (const auto [first, fresh] = shot_names.emplace(lowered(shot), hid); !fresh)
        add(hid + "/name", hid, "Two shots of the scene \"" + name + "\" are named \"" + shot + "\": " + first->second + " and " + hid + ".",
            "Give each shot of a scene its own name.");
      if (const auto prompt = h->find("prompt"); prompt != h->end() && !prompt->is_string())
        add(hid + "/prompt", hid, "The prompt of the shot \"" + shot + "\" must be a text.", "Write what happens in the shot.");
      if (const auto clip = h->find("clip"); clip != h->end() && !clip->is_string())
        add(hid + "/clip", hid, "The clip of the shot \"" + shot + "\" must be a clip's ID.", "shot.generate sets it; take it away to make a new clip.");
      if (const auto sound = h->find("sound"); sound != h->end() && (!sound->is_string() || (*sound != "none" && *sound != "model" && *sound != "made")))
        add(hid + "/sound", hid, "The sound of the shot \"" + shot + "\" must be \"none\", \"model\" or \"made\".",
            "none: the video model's sound muted; model: kept; made: made from the picture with shot.sound.");
      if (const auto sc = h->find("sound_clip"); sc != h->end() && !sc->is_string())
        add(hid + "/sound_clip", hid, "The sound clip of the shot \"" + shot + "\" must be a clip's ID.", "shot.sound sets it.");
      if (const auto frame = h->find("frame"); frame != h->end() && (!frame->is_object() || !frame->value("path", json()).is_string()))
        add(hid + "/frame", hid, "The first frame of the shot \"" + shot + "\" must be {path, seed, layout}.", "shot.frame sets it; take it away to make a new one.");
      if (const auto span = h->find("span"); span != h->end() && !span->is_null()) {
        const bool ok = span->is_array() && span->size() == 2 && (*span)[0].is_number() && (*span)[1].is_number() && (*span)[0].get<double>() >= 0.0 &&
                        (*span)[1].get<double>() <= 1.0 && (*span)[0].get<double>() < (*span)[1].get<double>();
        if (!ok)
          add(hid + "/span", hid, "The part of the action the shot \"" + shot + "\" shows must be [from, to], 0 to 1, from before to.",
              "Write [0, 0.5] for the first half of the scene's action; null for all of it.");
      }
      if (const auto lines = h->find("lines"); lines != h->end() && !lines->is_null()) {
        bool ok = lines->is_array();
        for (const json &l : ok ? *lines : json::array())
          ok = ok && l.is_string() && std::find(line_ids.begin(), line_ids.end(), l.get<std::string>()) != line_ids.end();
        if (!ok)
          add(hid + "/lines", hid, "The lines of the shot \"" + shot + "\" must be IDs of the scene's lines.", "shot.update lines: [\"lin_…\"]; null for none.");
      }
      if (const auto follow = h->find("follow"); follow != h->end() && !follow->is_null()) { // Step 12
        const json who = follow->is_object() ? follow->value("who", json()) : json();
        bool ok = who.is_array() && !who.empty();
        for (const json &w : ok ? who : json::array()) {
          const json &p = w.is_string() ? object_at(object_at(*s, "placements"), w.get<std::string>().c_str()) : json::object();
          const json *entry = p.empty() ? nullptr : in_cast(p.value("entry", json()));
          ok = ok && entry && entry->value("kind", std::string("character")) == "character";
        }
        if (!ok)
          add(hid + "/follow", hid, "The camera of the shot \"" + shot + "\" follows someone who is not a person placed in the scene.",
              "Write {\"who\": [\"plc_…\"], \"how\": \"move\"}: the people it follows (scene.get lists them); null for none.");
        else if (follow->contains("how") && follow->value("how", json()) != "move" && follow->value("how", json()) != "turn")
          add(hid + "/follow/how", hid, "How the camera of the shot \"" + shot + "\" follows must be \"move\" or \"turn\".",
              "move: it goes along with them; turn: it stays where it stands and pans with them.");
        if (h->value("camera_end", json()).is_object())
          add(hid + "/follow", hid, "The shot \"" + shot + "\" has both a camera that follows and a camera end.",
              "Take one away: a camera that follows ends where the walk does.");
      }
      const auto cam = h->find("camera");
      if (cam == h->end() || !cam->is_object()) {
        add(hid + "/camera", hid, "The shot \"" + shot + "\" has no camera.", "Write {\"position\": [0, 1.6, 6], \"target\": [0, 1.2, 0], \"lens_mm\": 35}.");
        continue;
      }
      const json position = cam->value("position", json()), target = cam->value("target", json());
      if (!is_point(position) || !is_point(target))
        add(hid + "/camera", hid, "The camera of the shot \"" + shot + "\" needs a position and a target, three numbers each.",
            "Write {\"position\": [0, 1.6, 6], \"target\": [0, 1.2, 0]}: where it is and what it looks at, in metres.");
      else if (position == target)
        add(hid + "/camera/target", hid, "The camera of the shot \"" + shot + "\" looks at the place it stands on.", "Put the target away from the position.");
      if (const auto lens = cam->find("lens_mm"); lens != cam->end() &&
          (!lens->is_number() || !std::isfinite(lens->get<double>()) || lens->get<double>() < kMinLensMm || lens->get<double>() > kMaxLensMm))
        add(hid + "/camera/lens_mm", hid, "The lens of the shot \"" + shot + "\" must be 4 to 1200 mm.", "35 is a normal view, 85 a portrait, 18 a wide one.");
      if (const auto end = h->find("camera_end"); end != h->end() && !end->is_null()) {
        const json full = end->is_object() ? full_camera(*end) : json();
        if (!end->is_object() || !is_point(full.value("position", json())) || !is_point(full.value("target", json())))
          add(hid + "/camera_end", hid, "Where the camera of the shot \"" + shot + "\" ends needs a position and a target, three numbers each.",
              "Write camera_end as the camera: {\"position\": [0, 1.6, 3], \"target\": [0, 1.2, 0], \"lens_mm\": 35}; null for a still camera.");
        else if (full["position"] == full["target"])
          add(hid + "/camera_end/target", hid, "The camera of the shot \"" + shot + "\" ends looking at the place it stands on.", "Put the target away from the position.");
        else if (!full["lens_mm"].is_number() || !std::isfinite(full["lens_mm"].get<double>()) || full["lens_mm"].get<double>() < kMinLensMm ||
                 full["lens_mm"].get<double>() > kMaxLensMm)
          add(hid + "/camera_end/lens_mm", hid, "The lens the shot \"" + shot + "\" ends on must be 4 to 1200 mm.", "35 is a normal view, 85 a portrait.");
      }
    }
  }
}

} // namespace atm::gen
