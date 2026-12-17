// stand_in.hpp: a simple figure written as a .glb, from ellipsoids, round-ended tubes and boxes. The shapes and the poses
// were tried in FILM_LAB experiment 58 (a Python writer of the same figure).
#include "atm/gen/stand_in.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <random>

#include "atm/base/hash.hpp"

namespace atm::gen {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct V {
  double x = 0, y = 0, z = 0;
};
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double &comp(V &v, int k) { return k == 0 ? v.x : k == 1 ? v.y : v.z; }
double comp(const V &v, int k) { return k == 0 ? v.x : k == 1 ? v.y : v.z; }
V unit(V a) {
  const double l = std::sqrt(dot(a, a));
  return l > 0 ? a * (1.0 / l) : V{0, 1, 0};
}

// The triangles of one colour.
struct Part {
  std::vector<V> pos, nrm;
  std::vector<uint32_t> idx;
  void ellipsoid(V c, V r, int n = 14) {
    const uint32_t base = uint32_t(pos.size()), w = uint32_t(2 * n + 1);
    for (int i = 0; i <= n; ++i) {
      const double th = kPi * i / n;
      for (int j = 0; j <= 2 * n; ++j) {
        const double ph = 2 * kPi * j / (2 * n);
        const V u{std::sin(th) * std::cos(ph), std::cos(th), std::sin(th) * std::sin(ph)};
        pos.push_back({c.x + u.x * r.x, c.y + u.y * r.y, c.z + u.z * r.z});
        nrm.push_back(unit({u.x / r.x, u.y / r.y, u.z / r.z}));
      }
    }
    for (uint32_t i = 0; i < uint32_t(n); ++i)
      for (uint32_t j = 0; j < uint32_t(2 * n); ++j) {
        const uint32_t a = base + i * w + j, b = base + (i + 1) * w + j;
        idx.insert(idx.end(), {a, a + 1, b, a + 1, b + 1, b});
      }
  }
  void capsule(V p0, V p1, double r, int n = 12) {
    const V axis = p1 - p0;
    const double length = std::sqrt(dot(axis, axis));
    const V z = unit(axis);
    V x = std::abs(z.z) < 0.9 ? cross(z, {0, 0, 1}) : cross(z, {1, 0, 0});
    x = unit(x);
    const V y = cross(z, x);
    struct Ring {
      double off, radius, nz;
    };
    std::vector<Ring> rings;
    for (int i = 0; i <= n / 2; ++i) {
      const double a = -kPi / 2 + kPi / 2 * i / (n / 2);
      rings.push_back({r * std::sin(a), r * std::cos(a), std::sin(a)});
    }
    for (int i = 0; i <= n / 2; ++i) {
      const double a = kPi / 2 * i / (n / 2);
      rings.push_back({length + r * std::sin(a), r * std::cos(a), std::sin(a)});
    }
    const uint32_t base = uint32_t(pos.size()), w = uint32_t(n + 1);
    for (const Ring &ring : rings)
      for (int j = 0; j <= n; ++j) {
        const double ph = 2 * kPi * j / n;
        const V radial = x * std::cos(ph) + y * std::sin(ph);
        pos.push_back(p0 + z * ring.off + radial * ring.radius);
        nrm.push_back(unit(radial * std::sqrt(std::max(0.0, 1 - ring.nz * ring.nz)) + z * ring.nz));
      }
    for (uint32_t i = 0; i + 1 < uint32_t(rings.size()); ++i)
      for (uint32_t j = 0; j < uint32_t(n); ++j) {
        const uint32_t a = base + i * w + j, b = base + (i + 1) * w + j;
        idx.insert(idx.end(), {a, b, a + 1, a + 1, b, b + 1});
      }
  }
  void box(V lo, V hi) {
    for (int axis = 0; axis < 3; ++axis)
      for (int sgn = -1; sgn <= 1; sgn += 2) {
        V nv;
        comp(nv, axis) = sgn;
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        V c[4];
        const int corners[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        for (int k = 0; k < 4; ++k) {
          comp(c[k], axis) = comp(sgn > 0 ? hi : lo, axis);
          comp(c[k], u) = comp(corners[k][0] ? hi : lo, u);
          comp(c[k], v) = comp(corners[k][1] ? hi : lo, v);
        }
        const uint32_t base = uint32_t(pos.size());
        for (const V &p : c) {
          pos.push_back(p);
          nrm.push_back(nv);
        }
        if (dot(cross(c[1] - c[0], c[2] - c[0]), nv) > 0)
          idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        else
          idx.insert(idx.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
      }
  }
  // A closed cylinder standing on `base` (its axis along y, or along z when `along_z`), radii rx and rz, `length` long.
  void cylinder(V base, double rx, double rz, double length, bool along_z = false, int n = 20) {
    const auto at = [&](double a, double r1, double r2, double t) {
      return along_z ? V{base.x + r1 * std::cos(a), base.y + r2 * std::sin(a), base.z + t} : V{base.x + r1 * std::cos(a), base.y + t, base.z + r2 * std::sin(a)};
    };
    const auto out_n = [&](double a) { return along_z ? unit(V{std::cos(a) / rx, std::sin(a) / rz, 0}) : unit(V{std::cos(a) / rx, 0, std::sin(a) / rz}); };
    const uint32_t base_i = uint32_t(pos.size());
    for (int j = 0; j <= n; ++j) { // the side
      const double a = 2 * kPi * j / n;
      pos.push_back(at(a, rx, rz, 0));
      nrm.push_back(out_n(a));
      pos.push_back(at(a, rx, rz, length));
      nrm.push_back(out_n(a));
    }
    for (uint32_t j = 0; j < uint32_t(n); ++j) {
      const uint32_t a = base_i + 2 * j;
      if (along_z)
        idx.insert(idx.end(), {a, a + 2, a + 1, a + 1, a + 2, a + 3});
      else
        idx.insert(idx.end(), {a, a + 1, a + 2, a + 1, a + 3, a + 2});
    }
    for (int cap = 0; cap < 2; ++cap) { // the ends
      const V axis = along_z ? V{0, 0, cap ? 1.0 : -1.0} : V{0, cap ? 1.0 : -1.0, 0};
      const uint32_t centre = uint32_t(pos.size());
      pos.push_back(at(0, 0, 0, cap ? length : 0));
      nrm.push_back(axis);
      for (int j = 0; j <= n; ++j) {
        pos.push_back(at(2 * kPi * j / n, rx, rz, cap ? length : 0));
        nrm.push_back(axis);
      }
      for (uint32_t j = 0; j < uint32_t(n); ++j) {
        const uint32_t a = centre + 1 + j;
        const bool up = (cap == 1) != along_z;
        if (up)
          idx.insert(idx.end(), {centre, a + 1, a});
        else
          idx.insert(idx.end(), {centre, a, a + 1});
      }
    }
  }
  // An open elliptical cone from ring c0 (radii x, z) down to ring c1: a coat or a dress below the waist.
  void skirt(V c0, double r0x, double r0z, V c1, double r1x, double r1z, int n = 20) {
    const uint32_t base = uint32_t(pos.size()), w = uint32_t(n + 1);
    for (int ring = 0; ring < 2; ++ring) {
      const V c = ring ? c1 : c0;
      const double rx = ring ? r1x : r0x, rz = ring ? r1z : r0z;
      for (int j = 0; j <= n; ++j) {
        const double ph = 2 * kPi * j / n;
        pos.push_back({c.x + rx * std::cos(ph), c.y, c.z + rz * std::sin(ph)});
        nrm.push_back(unit({std::cos(ph) / rx, 0, std::sin(ph) / rz}));
      }
    }
    for (uint32_t j = 0; j < uint32_t(n); ++j) {
      const uint32_t a = base + j, b = base + w + j;
      idx.insert(idx.end(), {a, a + 1, b, a + 1, b + 1, b});
    }
  }
  // Turns what was added since `from` around the x axis through `pivot` (positive: the front goes down).
  void pitch(size_t from, V pivot, double radians) {
    const double c = std::cos(radians), s = std::sin(radians);
    for (size_t i = from; i < pos.size(); ++i) {
      const V p = pos[i] - pivot, n = nrm[i];
      pos[i] = pivot + V{p.x, p.y * c - p.z * s, p.y * s + p.z * c};
      nrm[i] = {n.x, n.y * c - n.z * s, n.y * s + n.z * c};
    }
  }
};

// "#rrggbb" to linear light (glTF's base colour), alpha 1.
std::array<double, 4> linear_of(const std::string &hex) {
  std::array<double, 4> out{0.6, 0.6, 0.6, 1.0};
  if (hex.size() != 7 || hex[0] != '#')
    return out;
  for (int k = 0; k < 3; ++k) {
    const int v = std::stoi(hex.substr(size_t(1 + k * 2), 2), nullptr, 16);
    out[size_t(k)] = std::pow(v / 255.0, 2.2);
  }
  return out;
}

bool is_hex_colour(const json &v) {
  if (!v.is_string())
    return false;
  const std::string s = v.get<std::string>();
  return s.size() == 7 && s[0] == '#' && std::all_of(s.begin() + 1, s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

const json &defaults() {
  static const json d = {{"height_m", 1.7}, {"build", "medium"}, {"hair", "short"}, {"top_length", "hip"},
                         {"colours", {{"skin", "#d9b49a"}, {"hair", "#3b2a20"}, {"top", "#6b7280"}, {"bottom", "#374151"}, {"shoes", "#1f1f1f"}}}};
  return d;
}

// Things: each shape's size [width (x), height, depth (z)] and colour when nothing else is said.
struct ThingDefault {
  std::string_view shape;
  double w, h, d;
  const char *colour;
};
constexpr ThingDefault kThingDefaults[] = {
    {"box", 0.5, 0.5, 0.5, "#8a8a8a"},   {"cylinder", 0.5, 0.9, 0.5, "#8a8a8a"}, {"bench", 1.6, 0.85, 0.5, "#8a8a8a"},
    {"chair", 0.5, 0.9, 0.5, "#8a8a8a"}, {"table", 1.2, 0.75, 0.8, "#8a8a8a"},   {"post", 0.25, 3.5, 0.25, "#2b2b2b"},
    {"door", 0.9, 2.1, 0.1, "#8a8a8a"},  {"car", 4.3, 1.5, 1.8, "#4a5568"},      {"tree", 2.5, 5.0, 2.5, "#3f6b35"}};
const ThingDefault &thing_default(std::string_view shape) {
  for (const ThingDefault &t : kThingDefaults)
    if (t.shape == shape)
      return t;
  return kThingDefaults[0];
}
struct PlaceDefault {
  std::string_view shape;
  double w, h, d;
};
constexpr PlaceDefault kPlaceDefaults[] = {{"ground", 30, 0, 30}, {"room", 6, 3, 5}, {"street", 40, 0, 14}};
const PlaceDefault &place_default(std::string_view shape) {
  for (const PlaceDefault &p : kPlaceDefaults)
    if (p.shape == shape)
      return p;
  return kPlaceDefaults[0];
}
const json &place_colours() {
  static const json c = {{"ground", "#77776e"}, {"floor", "#8a7f70"}, {"walls", "#c9c3b8"}, {"road", "#3d3f44"}, {"pavement", "#8f8f8a"}};
  return c;
}

bool size_ok(const json &v, double lo, double hi) {
  if (!v.is_array() || v.size() != 3)
    return false;
  for (const json &x : v)
    if (!x.is_number() || x.get<double>() < lo || x.get<double>() > hi)
      return false;
  return true;
}

std::string lower(std::string_view text) {
  std::string out(text);
  for (char &c : out)
    c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// True when `word` is in `text` as a whole word, or its plural ("benches", "lamps"); not inside another ("carpet").
bool has_word(const std::string &text, std::string_view word) {
  const auto letter = [&](size_t i) { return i < text.size() && std::isalpha(static_cast<unsigned char>(text[i])) != 0; };
  for (size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
    if (at > 0 && letter(at - 1))
      continue;
    size_t end = at + word.size();
    if (text.compare(end, 2, "es") == 0 && !letter(end + 2))
      end += 2;
    else if (end < text.size() && text[end] == 's' && !letter(end + 1))
      end += 1;
    if (!letter(end))
      return true;
  }
  return false;
}

void put_glb(std::vector<uint8_t> &out, const std::vector<std::pair<std::string, std::pair<std::array<double, 4>, Part>>> &parts) {
  std::vector<uint8_t> bin;
  json views = json::array(), accessors = json::array(), prims = json::array(), materials = json::array();
  const auto add_view = [&](const void *data, size_t bytes, int target) {
    views.push_back({{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", bytes}, {"target", target}});
    const auto *b = static_cast<const uint8_t *>(data);
    bin.insert(bin.end(), b, b + bytes);
    while (bin.size() % 4)
      bin.push_back(0);
    return views.size() - 1;
  };
  for (const auto &[name, coloured] : parts) {
    const auto &[colour, part] = coloured;
    if (part.idx.empty())
      continue;
    std::vector<float> p, n;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < part.pos.size(); ++i) {
      const float v[3] = {float(part.pos[i].x), float(part.pos[i].y), float(part.pos[i].z)};
      for (int k = 0; k < 3; ++k) {
        p.push_back(v[k]);
        lo[k] = std::min(lo[k], v[k]);
        hi[k] = std::max(hi[k], v[k]);
      }
      n.insert(n.end(), {float(part.nrm[i].x), float(part.nrm[i].y), float(part.nrm[i].z)});
    }
    const size_t pv = add_view(p.data(), p.size() * 4, 34962), nv = add_view(n.data(), n.size() * 4, 34962),
                 iv = add_view(part.idx.data(), part.idx.size() * 4, 34963);
    const size_t a = accessors.size();
    accessors.push_back({{"bufferView", pv}, {"componentType", 5126}, {"count", part.pos.size()}, {"type", "VEC3"},
                         {"min", {lo[0], lo[1], lo[2]}}, {"max", {hi[0], hi[1], hi[2]}}});
    accessors.push_back({{"bufferView", nv}, {"componentType", 5126}, {"count", part.nrm.size()}, {"type", "VEC3"}});
    accessors.push_back({{"bufferView", iv}, {"componentType", 5125}, {"count", part.idx.size()}, {"type", "SCALAR"}});
    materials.push_back({{"name", name},
                         {"pbrMetallicRoughness", {{"baseColorFactor", {colour[0], colour[1], colour[2], colour[3]}}, {"metallicFactor", 0.0}, {"roughnessFactor", 0.8}}}});
    prims.push_back({{"attributes", {{"POSITION", a}, {"NORMAL", a + 1}}}, {"indices", a + 2}, {"material", materials.size() - 1}});
  }
  const json doc = {{"asset", {{"version", "2.0"}, {"generator", "Attome stand-in"}}},
                    {"scene", 0},
                    {"scenes", {{{"nodes", {0}}}}},
                    {"nodes", {{{"mesh", 0}, {"name", "stand_in"}}}},
                    {"meshes", {{{"primitives", prims}}}},
                    {"materials", materials},
                    {"buffers", {{{"byteLength", bin.size()}}}},
                    {"bufferViews", views},
                    {"accessors", accessors}};
  std::string js = doc.dump();
  while (js.size() % 4)
    js.push_back(' ');
  const auto u32 = [&](uint32_t v) {
    for (int k = 0; k < 4; ++k)
      out.push_back(uint8_t(v >> (8 * k)));
  };
  out.clear();
  u32(0x46546C67); // glTF
  u32(2);
  u32(uint32_t(12 + 8 + js.size() + 8 + bin.size()));
  u32(uint32_t(js.size()));
  u32(0x4E4F534A); // JSON
  out.insert(out.end(), js.begin(), js.end());
  u32(uint32_t(bin.size()));
  u32(0x004E4942); // BIN
  out.insert(out.end(), bin.begin(), bin.end());
}

} // namespace

bool known_pose(std::string_view pose) { return std::find(kPoses.begin(), kPoses.end(), pose) != kPoses.end(); }

std::string pose_words(std::string_view pose) {
  if (pose == "walking")
    return "walking";
  if (pose == "sitting")
    return "sitting";
  if (pose == "arms_crossed")
    return "with arms crossed";
  if (pose == "hand_raised")
    return "with the right hand raised high";
  if (pose == "hand_to_face")
    return "with a hand to the face";
  if (pose == "looking_down")
    return "looking down";
  return "";
}

std::string pose_sentence(std::string_view name, std::string_view pose, std::string_view seat) {
  const std::string n(name);
  if (pose == "sitting") {
    if (seat.empty())
      return n + " is sitting.";
    // "the bench" for a plain name; a name of its own ("Grandpa's Chair") as it is written.
    const bool plain = std::none_of(seat.begin() + 1, seat.end(), [](char c) { return std::isupper(static_cast<unsigned char>(c)) || c == '\''; });
    std::string s(seat);
    if (plain) {
      s[0] = char(std::tolower(static_cast<unsigned char>(s[0])));
      s = "the " + s;
    }
    return n + " sits on " + s + ".";
  }
  if (pose == "walking")
    return n + " is walking.";
  if (pose == "arms_crossed")
    return n + " stands with arms crossed.";
  if (pose == "hand_raised")
    return n + " raises the right hand high, palm open.";
  if (pose == "hand_to_face")
    return n + " holds a hand to the face.";
  if (pose == "looking_down")
    return n + " looks down.";
  return "";
}

std::string pose_label(std::string_view pose) {
  std::string out(pose.empty() ? std::string_view("standing") : pose);
  std::replace(out.begin(), out.end(), '_', ' ');
  if (!out.empty())
    out[0] = char(std::toupper(static_cast<unsigned char>(out[0])));
  return out;
}

bool uses_stand_in(const json &entry) {
  if (!entry.is_object())
    return false;
  const auto model = entry.find("model");
  return model == entry.end() || !model->is_object() || !model->value("path", json()).is_string() || model->value("path", std::string()).empty();
}

json stand_in_spec(const json &entry) {
  const std::string kind = entry.is_object() ? entry.value("kind", std::string("character")) : std::string("character");
  if (kind == "prop" || kind == "location") {
    const json given = entry.is_object() && entry.contains("stand_in") && entry["stand_in"].is_object() ? entry["stand_in"] : json::object();
    std::string shape = given.value("shape", std::string());
    if (kind == "prop") {
      if (std::find(kThingShapes.begin(), kThingShapes.end(), shape) == kThingShapes.end())
        shape = "box";
      const ThingDefault &d = thing_default(shape);
      json spec = {{"shape", shape}, {"size_m", {d.w, d.h, d.d}}, {"colour", d.colour}, {"lamp", false}};
      if (given.contains("size_m") && size_ok(given["size_m"], 0.02, 50.0))
        spec["size_m"] = given["size_m"];
      if (given.contains("colour") && is_hex_colour(given["colour"]))
        spec["colour"] = given["colour"];
      if (given.contains("lamp") && given["lamp"].is_boolean())
        spec["lamp"] = given["lamp"];
      return spec;
    }
    if (std::find(kPlaceShapes.begin(), kPlaceShapes.end(), shape) == kPlaceShapes.end())
      shape = "ground";
    const PlaceDefault &d = place_default(shape);
    json spec = {{"shape", shape}, {"size_m", {d.w, d.h, d.d}}, {"colours", place_colours()}};
    if (given.contains("size_m") && size_ok(given["size_m"], 0.0, 200.0))
      spec["size_m"] = given["size_m"];
    if (const auto c = given.find("colours"); c != given.end() && c->is_object())
      for (auto it = c->begin(); it != c->end(); ++it)
        if (spec["colours"].contains(it.key()) && is_hex_colour(*it))
          spec["colours"][it.key()] = *it;
    return spec;
  }
  json spec = defaults();
  const auto given = entry.is_object() ? entry.find("stand_in") : entry.end();
  if (!entry.is_object() || given == entry.end() || !given->is_object())
    return spec;
  for (const char *key : {"height_m", "build", "hair", "top_length"})
    if (given->contains(key) && stand_in_problem(json{{key, (*given)[key]}}).empty())
      spec[key] = (*given)[key];
  if (const auto colours = given->find("colours"); colours != given->end() && colours->is_object())
    for (auto it = colours->begin(); it != colours->end(); ++it)
      if (spec["colours"].contains(it.key()) && is_hex_colour(*it))
        spec["colours"][it.key()] = *it;
  return spec;
}

std::string stand_in_problem(const json &s, std::string *path, std::string_view kind) {
  const auto at = [&](const std::string &p, std::string why) {
    if (path)
      *path = p;
    return why;
  };
  if (kind == "prop") {
    if (!s.is_object())
      return at("", "must be {shape, size_m, colour}");
    for (auto it = s.begin(); it != s.end(); ++it) {
      const std::string &k = it.key();
      if (k == "shape") {
        if (!it->is_string() || std::find(kThingShapes.begin(), kThingShapes.end(), it->get<std::string>()) == kThingShapes.end())
          return at(k, "must be one of box, cylinder, bench, chair, table, post, door, car, tree");
      } else if (k == "size_m") {
        if (!size_ok(*it, 0.02, 50.0))
          return at(k, "must be [width, height, depth] in metres, each from 0.02 to 50");
      } else if (k == "colour") {
        if (!is_hex_colour(*it))
          return at(k, "must be a colour written \"#rrggbb\"");
      } else if (k == "lamp") {
        if (!it->is_boolean())
          return at(k, "must be true or false (a lamp on top of a post)");
      } else {
        return at(k, "is not a field of a thing's stand-in: give shape, size_m, colour or lamp");
      }
    }
    return {};
  }
  if (kind == "location") {
    if (!s.is_object())
      return at("", "must be {shape, size_m, colours}");
    for (auto it = s.begin(); it != s.end(); ++it) {
      const std::string &k = it.key();
      if (k == "shape") {
        if (!it->is_string() || std::find(kPlaceShapes.begin(), kPlaceShapes.end(), it->get<std::string>()) == kPlaceShapes.end())
          return at(k, "must be ground, room or street");
      } else if (k == "size_m") {
        if (!size_ok(*it, 0.0, 200.0))
          return at(k, "must be [width, height, depth] in metres, each from 0 to 200");
      } else if (k == "colours") {
        if (!it->is_object())
          return at(k, "must be {ground, floor, walls, road, pavement}, each \"#rrggbb\"");
        for (auto c = it->begin(); c != it->end(); ++c) {
          if (!place_colours().contains(c.key()))
            return at("colours." + c.key(), "is not a colour of a place: give ground, floor, walls, road or pavement");
          if (!is_hex_colour(*c))
            return at("colours." + c.key(), "must be a colour written \"#rrggbb\"");
        }
      } else {
        return at(k, "is not a field of a place's stand-in: give shape, size_m or colours");
      }
    }
    return {};
  }
  if (!s.is_object())
    return at("", "must be {height_m, build, hair, top_length, colours}");
  for (auto it = s.begin(); it != s.end(); ++it) {
    const std::string &k = it.key();
    if (k == "height_m") {
      if (!it->is_number() || it->get<double>() < 0.4 || it->get<double>() > 2.5)
        return at(k, "must be a height in metres from 0.4 to 2.5");
    } else if (k == "build") {
      if (*it != "slim" && *it != "medium" && *it != "broad")
        return at(k, "must be \"slim\", \"medium\" or \"broad\"");
    } else if (k == "hair") {
      if (*it != "none" && *it != "short" && *it != "shoulder" && *it != "long")
        return at(k, "must be \"none\", \"short\", \"shoulder\" or \"long\"");
    } else if (k == "top_length") {
      if (*it != "hip" && *it != "knee")
        return at(k, "must be \"hip\" or \"knee\" (a coat or a dress to the knees)");
    } else if (k == "colours") {
      if (!it->is_object())
        return at(k, "must be {skin, hair, top, bottom, shoes}, each \"#rrggbb\"");
      for (auto c = it->begin(); c != it->end(); ++c) {
        if (!defaults()["colours"].contains(c.key()))
          return at("colours." + c.key(), "is not a colour of a stand-in: give skin, hair, top, bottom or shoes");
        if (!is_hex_colour(*c))
          return at("colours." + c.key(), "must be a colour written \"#rrggbb\"");
      }
    } else {
      return at(k, "is not a field of a stand-in: give height_m, build, hair, top_length or colours");
    }
  }
  return {};
}

std::vector<uint8_t> stand_in_glb(const json &given, std::string_view pose) {
  const json spec = stand_in_spec(json{{"stand_in", given}});
  const double s = spec["height_m"].get<double>() / 1.745; // the shapes below are 1.745 m to the top of the hair
  const std::string build = spec["build"], hair = spec["hair"], length = spec["top_length"];
  const double B = build == "slim" ? 0.88 : build == "broad" ? 1.15 : 1.0;
  const bool sit = pose == "sitting", walk = pose == "walking";
  const double drop = sit ? 0.4 : 0.0; // the hips come down from 0.9 to 0.5 m
  const double hip_y = 0.9 - drop, sh_y = 1.40 - drop;
  const auto P = [&](double x, double y, double z) { return V{x * s, y * s, z * s}; };
  const auto R = [&](double x, double y, double z) { return V{x * s, y * s, z * s}; };

  Part skin, hairp, eyes, top, bottom, shoes;
  // The head, the face (+z is the front) and the hair, turned down together for looking_down.
  const V head{0, 1.615 - drop, 0};
  const size_t skin0 = skin.pos.size(), hair0 = hairp.pos.size(), eyes0 = eyes.pos.size();
  skin.ellipsoid(P(head.x, head.y, head.z), R(0.082, 0.112, 0.098));
  skin.ellipsoid(P(0, head.y - 0.01, 0.096), R(0.016, 0.024, 0.022), 8); // the nose
  for (const double ex : {-0.032, 0.032})
    eyes.ellipsoid(P(ex, head.y + 0.022, 0.083), R(0.012, 0.008, 0.01), 8);
  if (hair != "none")
    hairp.ellipsoid(P(0, head.y + 0.022, -0.012), R(0.09, 0.108, 0.1));
  if (hair == "shoulder")
    hairp.ellipsoid(P(0, head.y - 0.1, -0.045), R(0.105, 0.13, 0.065));
  else if (hair == "long")
    hairp.ellipsoid(P(0, head.y - 0.2, -0.05), R(0.11, 0.24, 0.06));
  if (pose == "looking_down") {
    const V neck = P(0, 1.53 - drop, 0);
    skin.pitch(skin0, neck, 0.5);
    hairp.pitch(hair0, neck, 0.5);
    eyes.pitch(eyes0, neck, 0.5);
  }
  // Neck, body, shoulders and hips.
  skin.capsule(P(0, 1.42 - drop, 0), P(0, 1.53 - drop, 0), 0.048 * s);
  top.ellipsoid(P(0, 1.2 - drop, 0), R(0.19 * B, 0.27, 0.115 * B));
  top.ellipsoid(P(0, 1.38 - drop, 0), R(0.21 * B, 0.07, 0.11 * B));
  top.ellipsoid(P(0, hip_y + 0.03, 0), R(0.18 * B, 0.1, 0.12 * B));
  // Arms: shoulder, elbow, wrist; side -1 is the figure's right (it faces +z, so its right is -x).
  for (const int side : {-1, 1}) {
    const V sh{0.2 * B * side, sh_y, 0};
    V el{0.235 * B * side, sh_y - 0.27, 0.01}, wr{0.245 * B * side, sh_y - 0.52, 0.04};
    if (sit) {
      el = {0.22 * B * side, sh_y - 0.26, 0.06};
      wr = {0.16 * side, sh_y - 0.4, 0.28}; // the hands on the thighs
    } else if (walk) {
      const double swing = side == -1 ? 1.0 : -1.0; // the right arm forward, the left back (the left leg is forward)
      el = {0.23 * B * side, sh_y - 0.26, 0.08 * swing};
      wr = {0.24 * B * side, sh_y - 0.5, 0.2 * swing};
    } else if (pose == "arms_crossed") {
      el = {0.21 * B * side, sh_y - 0.28, 0.07};
      wr = {-0.11 * side, sh_y - 0.2, 0.16};
    } else if (pose == "hand_raised" && side == -1) {
      el = {0.33 * side, sh_y + 0.12, 0.06};
      wr = {0.36 * side, sh_y + 0.38, 0.08};
    } else if (pose == "hand_to_face" && side == -1) {
      el = {0.2 * B * side, sh_y - 0.22, 0.16};
      wr = {0.06 * side, head.y - 0.07, 0.11};
    }
    top.capsule(P(sh.x, sh.y, sh.z), P(el.x, el.y, el.z), 0.047 * s * B);
    top.capsule(P(el.x, el.y, el.z), P(wr.x, wr.y, wr.z), 0.042 * s * B);
    const V d = unit(wr - el);
    const V hand = wr + d * 0.05;
    skin.ellipsoid(P(hand.x, hand.y, hand.z), R(0.035, 0.035, 0.035), 8);
  }
  // Legs: hip, knee, ankle, and a shoe.
  for (const int side : {-1, 1}) {
    const V hp{0.095 * side, hip_y, 0};
    V kn{0.1 * side, 0.48, 0.01}, an{0.1 * side, 0.08, 0};
    if (sit) {
      kn = {0.11 * side, hip_y + 0.02, 0.45};
      an = {0.11 * side, 0.08, 0.47};
    } else if (walk) {
      const double step = side == 1 ? 1.0 : -1.0; // the left leg forward
      kn = {0.1 * side, 0.49, 0.12 * step};
      an = {0.1 * side, step > 0 ? 0.08 : 0.13, 0.22 * step};
    }
    bottom.capsule(P(hp.x, hp.y, hp.z), P(kn.x, kn.y, kn.z), 0.07 * s * B);
    bottom.capsule(P(kn.x, kn.y, kn.z), P(an.x, an.y, an.z), 0.055 * s * B);
    const double lift = an.y - 0.08;
    shoes.box(P(an.x - 0.045, lift, an.z - 0.06), P(an.x + 0.045, lift + 0.08, an.z + 0.16));
  }
  if (length == "knee") {
    if (sit)
      top.box(P(-0.2 * B, hip_y, -0.12), P(0.2 * B, hip_y + 0.06, 0.4)); // over the lap
    else
      top.skirt(P(0, hip_y + 0.05, 0), 0.19 * s * B, 0.13 * s * B, P(0, 0.5, 0), (walk ? 0.25 : 0.23) * s * B, (walk ? 0.2 : 0.16) * s * B);
  }
  const json &c = spec["colours"];
  std::vector<uint8_t> out;
  put_glb(out, {{"skin", {linear_of(c["skin"]), skin}},
                {"hair", {linear_of(c["hair"]), hairp}},
                {"eyes", {linear_of("#0f0c0a"), eyes}},
                {"top", {linear_of(c["top"]), top}},
                {"bottom", {linear_of(c["bottom"]), bottom}},
                {"shoes", {linear_of(c["shoes"]), shoes}}});
  return out;
}

std::vector<uint8_t> thing_glb(const json &given) {
  const json spec = stand_in_spec(json{{"kind", "prop"}, {"stand_in", given}});
  const std::string shape = spec["shape"];
  const double w = spec["size_m"][0], h = spec["size_m"][1], d = spec["size_m"][2];
  const double x0 = -w / 2, x1 = w / 2, z0 = -d / 2, z1 = d / 2;
  Part body, dark, light;
  if (shape == "box" || shape == "door") {
    body.box({x0, 0, z0}, {x1, h, z1});
    if (shape == "door") // a handle, so it has a front (+z)
      dark.box({x1 - 0.14 * w, 0.47 * h, z1}, {x1 - 0.06 * w, 0.5 * h, z1 + 0.04});
  } else if (shape == "cylinder") {
    body.cylinder({0, 0, 0}, w / 2, d / 2, h);
  } else if (shape == "bench" || shape == "chair") {
    // A seat at sitting height, four legs and a back at the rear (-z); the front is +z.
    const double seat = std::min(0.46, h * 0.55), slab = std::max(0.03, h * 0.05), leg = std::clamp(w * 0.04, 0.03, 0.06);
    body.box({x0, seat - slab, z0}, {x1, seat, z1});
    for (const double lx : {x0, x1 - leg})
      for (const double lz : {z0, z1 - leg})
        body.box({lx, 0, lz}, {lx + leg, seat - slab, lz + leg});
    body.box({x0, seat, z0}, {x1, h, z0 + std::max(0.03, d * 0.1)});
  } else if (shape == "table") {
    const double top = std::max(0.03, h * 0.05), leg = std::clamp(std::min(w, d) * 0.06, 0.03, 0.08);
    body.box({x0, h - top, z0}, {x1, h, z1});
    for (const double lx : {x0 + 0.02, x1 - leg - 0.02})
      for (const double lz : {z0 + 0.02, z1 - leg - 0.02})
        body.box({lx, 0, lz}, {lx + leg, h - top, lz + leg});
  } else if (shape == "post") {
    const double r = std::max(0.02, std::min(w, d) * 0.22);
    body.cylinder({0, 0, 0}, r * 1.8, r * 1.8, std::min(0.3, h * 0.1)); // the foot
    body.cylinder({0, 0, 0}, r, r, h * (spec["lamp"].get<bool>() ? 0.9 : 1.0));
    if (spec["lamp"].get<bool>())
      light.box({x0, h * 0.9, z0}, {x1, h, z1});
  } else if (shape == "car") {
    // The length along x, the front at +x; a body, a cabin set back and in, four wheels.
    const double wheel = std::min(h * 0.22, w * 0.09);
    body.box({x0, wheel * 0.8, z0}, {x1, h * 0.58, z1});
    body.box({x0 + w * 0.22, h * 0.58, z0 + d * 0.06}, {x1 - w * 0.3, h, z1 - d * 0.06});
    for (const double cx : {x0 + w * 0.18, x1 - w * 0.18})
      for (const int side : {-1, 1})
        dark.cylinder({cx, wheel, side > 0 ? z1 - 0.18 * d : z0}, wheel, wheel, 0.18 * d, true);
  } else if (shape == "tree") {
    const double trunk = std::max(0.05, w * 0.07);
    dark.cylinder({0, 0, 0}, trunk, trunk, h * 0.5);
    body.ellipsoid({0, h * 0.66, 0}, {w / 2, h * 0.34, d / 2});
  }
  std::vector<uint8_t> out;
  put_glb(out, {{"body", {linear_of(spec["colour"]), body}},
                {"dark", {linear_of(shape == "tree" ? "#5a3d2b" : "#1c1c1c"), dark}},
                {"light", {linear_of("#f2e6c8"), light}}});
  return out;
}

std::vector<uint8_t> place_glb(const json &given) {
  const json spec = stand_in_spec(json{{"kind", "location"}, {"stand_in", given}});
  const std::string shape = spec["shape"];
  const double w = std::max(0.5, spec["size_m"][0].get<double>()), h = spec["size_m"][1], d = std::max(0.5, spec["size_m"][2].get<double>());
  const double x0 = -w / 2, x1 = w / 2, z0 = -d / 2, z1 = d / 2;
  const json &c = spec["colours"];
  Part a, b;
  std::string ca = c["ground"], cb = c["walls"];
  if (shape == "ground") {
    a.box({x0, -0.02, z0}, {x1, 0, z1});
  } else if (shape == "room") {
    // A floor, and walls at the back (-z) and both sides; the front is open for the camera.
    const double wall = 0.1, top = std::max(2.2, h);
    a.box({x0, -0.02, z0}, {x1, 0, z1});
    b.box({x0, 0, z0 - wall}, {x1, top, z0});
    b.box({x0 - wall, 0, z0 - wall}, {x0, top, z1});
    b.box({x1, 0, z0 - wall}, {x1 + wall, top, z1});
    ca = c["floor"];
  } else { // street: the road along x in the middle half, a raised pavement each side
    const double road = d * 0.5;
    a.box({x0, -0.02, -road / 2}, {x1, 0, road / 2});
    b.box({x0, -0.02, z0}, {x1, 0.12, -road / 2});
    b.box({x0, -0.02, road / 2}, {x1, 0.12, z1});
    ca = c["road"];
    cb = c["pavement"];
  }
  std::vector<uint8_t> out;
  put_glb(out, {{"floor", {linear_of(ca), a}}, {"walls", {linear_of(cb), b}}});
  return out;
}

json guess_stand_in(std::string_view kind, std::string_view name, std::string_view description) {
  const std::string n = lower(name), all = lower(std::string(name) + " " + std::string(description));
  if (kind == "location") {
    std::string shape = "ground";
    for (const char *word : {"street", "road", "alley", "avenue", "lane", "crossing", "boulevard"})
      if (has_word(all, word))
        shape = "street";
    for (const char *word : {"room", "kitchen", "office", "bedroom", "bathroom", "hall", "cafe", "café", "bar", "shop", "studio",
                             "apartment", "flat", "classroom", "library", "restaurant", "interior", "inside", "corridor"})
      if (has_word(all, word))
        shape = "room";
    return {{"shape", shape}};
  }
  if (kind != "prop")
    return json::object();
  // The name first ("Lamp post" is a post even if its description says "on a bench"), then the description.
  struct Rule {
    const char *word, *shape;
    double w, h, d; // 0: the shape's own size
    bool lamp;
  };
  static const Rule rules[] = {
      {"lamp post", "post", 0, 0, 0, true}, {"lamppost", "post", 0, 0, 0, true}, {"street light", "post", 0, 0, 0, true},
      {"streetlight", "post", 0, 0, 0, true}, {"desk lamp", "cylinder", 0.2, 0.45, 0.2, false}, {"table lamp", "cylinder", 0.3, 0.55, 0.3, false},
      {"street lamp", "post", 0, 0, 0, true}, {"lantern", "cylinder", 0.2, 0.35, 0.2, false},
      {"lamp", "cylinder", 0.25, 0.45, 0.25, false}, {"pole", "post", 0, 0, 0, false}, {"post", "post", 0, 0, 0, false},
      {"bench", "bench", 0, 0, 0, false}, {"pew", "bench", 0, 0, 0, false}, {"sofa", "bench", 2.0, 0.85, 0.9, false},
      {"couch", "bench", 2.0, 0.85, 0.9, false}, {"armchair", "chair", 0.85, 0.95, 0.85, false}, {"stool", "cylinder", 0.38, 0.7, 0.38, false},
      {"chair", "chair", 0, 0, 0, false}, {"seat", "chair", 0, 0, 0, false}, {"desk", "table", 1.4, 0.75, 0.7, false},
      {"counter", "box", 2.0, 0.95, 0.6, false}, {"table", "table", 0, 0, 0, false}, {"bed", "box", 1.6, 0.55, 2.05, false},
      {"door", "door", 0, 0, 0, false}, {"gate", "door", 1.2, 1.5, 0.08, false}, {"truck", "car", 7.0, 3.0, 2.5, false},
      {"bus", "car", 11.0, 3.2, 2.55, false}, {"van", "car", 5.0, 2.0, 2.0, false}, {"taxi", "car", 0, 0, 0, false},
      {"car", "car", 0, 0, 0, false}, {"tree", "tree", 0, 0, 0, false}, {"palm", "tree", 3.0, 7.0, 3.0, false},
      {"bush", "tree", 1.2, 1.0, 1.2, false}, {"barrel", "cylinder", 0.6, 0.9, 0.6, false}, {"bin", "cylinder", 0.5, 0.9, 0.5, false},
      {"bottle", "cylinder", 0.08, 0.3, 0.08, false}, {"cup", "cylinder", 0.09, 0.1, 0.09, false}, {"mug", "cylinder", 0.09, 0.1, 0.09, false},
      {"vase", "cylinder", 0.2, 0.4, 0.2, false}, {"pillar", "cylinder", 0.6, 3.5, 0.6, false}, {"column", "cylinder", 0.6, 3.5, 0.6, false},
      {"suitcase", "box", 0.5, 0.7, 0.25, false}, {"briefcase", "box", 0.45, 0.33, 0.1, false}, {"backpack", "box", 0.32, 0.45, 0.18, false},
      {"rucksack", "box", 0.32, 0.45, 0.18, false}, {"handbag", "box", 0.3, 0.22, 0.12, false}, {"bag", "box", 0.4, 0.3, 0.15, false},
      {"book", "box", 0.16, 0.24, 0.04, false}, {"phone", "box", 0.08, 0.16, 0.02, false}, {"envelope", "box", 0.22, 0.11, 0.02, false},
      {"letter", "box", 0.21, 0.3, 0.02, false}, {"glass", "cylinder", 0.08, 0.14, 0.08, false}, {"bowl", "cylinder", 0.18, 0.08, 0.18, false},
      {"plate", "cylinder", 0.26, 0.03, 0.26, false}, {"bouquet", "cylinder", 0.2, 0.5, 0.2, false}, {"crate", "box", 0.6, 0.6, 0.6, false}, {"fridge", "box", 0.7, 1.8, 0.7, false},
      {"wardrobe", "box", 1.2, 2.0, 0.6, false}, {"shelf", "box", 1.0, 1.8, 0.35, false}, {"box", "box", 0, 0, 0, false}};
  // The first rule the name has, else the description's; a longer phrase of the description with the name's word in it goes over
  // it ("Lamp", "a street lamp": a lamp post).
  const auto first = [&](const std::string &text) -> const Rule * {
    for (const Rule &r : rules)
      if (has_word(text, r.word))
        return &r;
    return nullptr;
  };
  const Rule *rule = first(n);
  if (rule)
    for (const Rule *r = rules; r < rule; ++r)
      if (std::string_view(r->word).find(rule->word) != std::string_view::npos && has_word(all, r->word)) {
        rule = r;
        break;
      }
  if (!rule)
    rule = first(all);
  json out = json::object();
  if (rule) {
    out["shape"] = rule->shape;
    if (rule->w > 0)
      out["size_m"] = {rule->w, rule->h, rule->d};
    if (rule->lamp)
      out["lamp"] = true;
  }
  // A colour said in the words.
  struct Colour {
    const char *word, *hex;
  };
  static const Colour colours[] = {{"wooden", "#8b5a2b"}, {"wood", "#8b5a2b"}, {"oak", "#9c6b3c"}, {"pine", "#b8894f"},
                                   {"metal", "#5f646b"},  {"iron", "#3a3d42"},  {"steel", "#7a8088"}, {"stone", "#8d8a82"},
                                   {"concrete", "#9a9892"}, {"red", "#a51c1a"},  {"blue", "#2a4d8f"}, {"green", "#3f6b35"},
                                   {"yellow", "#d8b13a"}, {"white", "#e6e3dc"}, {"black", "#1f1f1f"}, {"grey", "#7d7d7d"},
                                   {"gray", "#7d7d7d"},   {"brown", "#6b4a2f"}, {"orange", "#d2691e"}, {"silver", "#b8bcc2"}};
  for (const Colour &c : colours)
    if (has_word(all, c.word)) {
      out["colour"] = c.hex;
      break;
    }
  return out;
}

std::string stand_in_file(const std::filesystem::path &project_dir, const json &entry, std::string_view pose, std::string *error) {
  const json spec = stand_in_spec(entry);
  const std::string kind = entry.is_object() ? entry.value("kind", std::string("character")) : std::string("character");
  const bool thing = kind == "prop", place = kind == "location";
  const std::string p = thing || place ? std::string() : known_pose(pose) ? std::string(pose) : std::string("standing");
  // The last number: this file's way of drawing (a change of the shapes makes new files).
  const std::string hash = blake3_hex(spec.dump() + "|" + p + (thing ? "|t1" : place ? "|p1" : "|2"));
  const std::filesystem::path dir = project_dir / ".attome" / "stand_ins";
  const std::string stem = thing ? "thing_" + spec["shape"].get<std::string>() : place ? "place_" + spec["shape"].get<std::string>() : p;
  const std::filesystem::path file = dir / (stem + "_" + hash.substr(3, 16) + ".glb");
  const auto utf8 = [](const std::filesystem::path &f) {
    const std::u8string u = f.u8string();
    return std::string(u.begin(), u.end());
  };
  std::error_code ec;
  if (std::filesystem::exists(file, ec))
    return utf8(file);
  std::filesystem::create_directories(dir, ec);
  const std::vector<uint8_t> bytes = thing ? thing_glb(spec) : place ? place_glb(spec) : stand_in_glb(spec, p);
  // Written beside it and then renamed, so the editor and the engine never read half a file.
  std::random_device rd;
  const std::filesystem::path part = file.string() + "." + std::to_string(rd()) + ".part";
  {
    std::ofstream f(part, std::ios::binary);
    f.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    if (!f) {
      if (error)
        *error = "The stand-in could not be written to " + utf8(dir) + ".";
      std::filesystem::remove(part, ec);
      return {};
    }
  }
  std::filesystem::rename(part, file, ec);
  if (ec && !std::filesystem::exists(file)) {
    if (error)
      *error = "The stand-in figure could not be written to " + utf8(dir) + ": " + ec.message();
    std::filesystem::remove(part, ec);
    return {};
  }
  std::filesystem::remove(part, ec);
  return utf8(file);
}

} // namespace atm::gen
