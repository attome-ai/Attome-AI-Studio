// raster.hpp: the matrices, and meshes drawn off screen on the GPU (colour, object IDs, depth).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "atm/gpu/raster.hpp"

using namespace atm::gpu;

namespace {

std::unique_ptr<Raster> raster_or_skip() {
  auto r = Raster::create();
  if (!r) {
    std::printf("[raster] no GPU raster here: %s\n", r.error().message.c_str());
    return nullptr;
  }
  return std::move(*r);
}

// A camera in front of the origin, a little above it, looking at the middle of a 1 m box standing on the ground.
RasterView camera(int w, int h) {
  RasterView v;
  v.width = w;
  v.height = h;
  v.view = look_at({0.0f, 1.5f, 4.0f}, {0.0f, 0.5f, 0.0f});
  v.projection = perspective(0.8f, float(w) / float(h), 0.1f, 100.0f);
  v.clear = {0.1f, 0.2f, 0.3f, 1.0f};
  return v;
}

// The box of pixels that have `id`: left, top, right, bottom (inclusive); right < left when there are none.
std::array<int, 4> extent(const RasterOut &out, uint32_t id) {
  std::array<int, 4> e{out.width, out.height, -1, -1};
  for (int y = 0; y < out.height; ++y)
    for (int x = 0; x < out.width; ++x)
      if (out.ids[size_t(y) * size_t(out.width) + size_t(x)] == id) {
        e[0] = std::min(e[0], x);
        e[1] = std::min(e[1], y);
        e[2] = std::max(e[2], x);
        e[3] = std::max(e[3], y);
      }
  return e;
}

} // namespace

TEST_CASE("raster: the camera's matrices put a point where a camera sees it", "[raster]") {
  const Mat4 view = look_at({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f});
  const Mat4 projection = perspective(1.0f, 2.0f, 0.5f, 50.0f);
  const Mat4 both = projection * view;
  // The point looked at is in the middle of the picture; one above it is higher up the picture (Vulkan: smaller y).
  const Vec3 middle = transform_point(both, {0.0f, 0.0f, 0.0f});
  CHECK(middle.x == Catch::Approx(0.0f).margin(1e-6));
  CHECK(middle.y == Catch::Approx(0.0f).margin(1e-6));
  CHECK(transform_point(both, {0.0f, 1.0f, 0.0f}).y < 0.0f);
  CHECK(transform_point(both, {1.0f, 0.0f, 0.0f}).x > 0.0f);
  // Depth: 0 at the near plane, 1 at the far one.
  CHECK(transform_point(both, {0.0f, 0.0f, 4.5f}).z == Catch::Approx(0.0f).margin(1e-5));
  CHECK(transform_point(both, {0.0f, 0.0f, -45.0f}).z == Catch::Approx(1.0f).margin(1e-5));
  // The inverse undoes it.
  const Mat4 back = inverse(both) * both;
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c)
      CHECK(back.at(r, c) == Catch::Approx(r == c ? 1.0f : 0.0f).margin(1e-4));
  // Turns and moves.
  const Vec3 turned = transform_point(rotation_y(1.57079633f), {1.0f, 0.0f, 0.0f});
  CHECK(turned.z == Catch::Approx(-1.0f).margin(1e-6));
  CHECK(transform_point(translation({1.0f, 2.0f, 3.0f}) * scaling({2.0f, 2.0f, 2.0f}), {1.0f, 1.0f, 1.0f}).y == Catch::Approx(4.0f));
  // The meshes made here.
  CHECK(box_mesh({0, 0, 0}, {1, 1, 1}).indices.size() == 36);
  CHECK(grid_lines(2.0f, 1.0f).positions.size() == 5 * 4 * 3); // 5 lines each way, 2 points of 3 numbers
}

namespace {

// A .glb written byte by byte: a JSON chunk and a binary chunk (glTF 2.0 container), padded to 4 bytes as the format says.
void write_glb(const std::filesystem::path &path, std::string json, std::vector<uint8_t> bin) {
  while (json.size() % 4)
    json += ' ';
  while (bin.size() % 4)
    bin.push_back(0);
  std::vector<uint8_t> out;
  const auto u32 = [&](uint32_t v) {
    for (int i = 0; i < 4; ++i)
      out.push_back(uint8_t(v >> (8 * i)));
  };
  out.insert(out.end(), {'g', 'l', 'T', 'F'});
  u32(2);
  u32(uint32_t(12 + 8 + json.size() + 8 + bin.size()));
  u32(uint32_t(json.size()));
  u32(0x4E4F534A); // JSON
  out.insert(out.end(), json.begin(), json.end());
  u32(uint32_t(bin.size()));
  u32(0x004E4942); // BIN
  out.insert(out.end(), bin.begin(), bin.end());
  std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(out.data()), std::streamsize(out.size()));
}

} // namespace

TEST_CASE("raster: a glTF file is read as one mesh, with its nodes' moves and sizes, a colour per part and its bounds", "[raster][gltf]") {
  const auto dir = std::filesystem::temp_directory_path() / "attome-raster-gltf";
  std::filesystem::create_directories(dir);
  // One unit square (4 corners) used twice: as a list of 2 triangles under a node moved up 2 m, and as a strip under a node
  // made twice as big; the list again (same colour, so one part with the first). Two materials: two parts. Normals are
  // given for the list only, so the whole is drawn flat.
  const float square[12] = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0};
  const float up[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
  const uint16_t list[6] = {0, 1, 2, 0, 2, 3};
  const uint16_t strip[4] = {0, 1, 3, 2};
  std::vector<uint8_t> bin(sizeof square + sizeof up + sizeof list + sizeof strip);
  std::memcpy(bin.data(), square, sizeof square);
  std::memcpy(bin.data() + 48, up, sizeof up);
  std::memcpy(bin.data() + 96, list, sizeof list);
  std::memcpy(bin.data() + 108, strip, sizeof strip);
  const std::string json = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,2,1]}],
    "nodes":[{"mesh":0,"translation":[0,2,0]},{"mesh":1,"scale":[2,2,2]},{"mesh":0}],
    "materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.2,0.4,0.6,1]}},{"pbrMetallicRoughness":{"baseColorFactor":[0.9,0.1,0.1,1]}}],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2,"material":0}]},
              {"primitives":[{"attributes":{"POSITION":0},"indices":3,"mode":5,"material":1}]}],
    "buffers":[{"byteLength":116}],
    "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":48},
                   {"buffer":0,"byteOffset":96,"byteLength":12},{"buffer":0,"byteOffset":108,"byteLength":8}],
    "accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
                 {"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},
                 {"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"},
                 {"bufferView":3,"componentType":5123,"count":4,"type":"SCALAR"}]})";
  const auto glb = dir / "squares.glb";
  write_glb(glb, json, bin);
  auto model = load_gltf(glb.string());
  REQUIRE(model);
  CHECK(model->triangles == 6);
  CHECK(model->mesh.indices.size() == 18);
  CHECK(model->mesh.normals.empty()); // the strip has none
  CHECK(model->color[1] == Catch::Approx(0.4f));
  REQUIRE(model->parts.size() == 2);
  CHECK(model->parts[0].first == 0);
  CHECK(model->parts[0].count == 12); // both lists, one after the other
  CHECK(model->parts[0].color[2] == Catch::Approx(0.6f));
  CHECK(model->parts[1].first == 12);
  CHECK(model->parts[1].count == 6);
  CHECK(model->parts[1].color[0] == Catch::Approx(0.9f));
  const auto box = bounds(model->mesh);
  CHECK(box[0].y == Catch::Approx(0.0f));
  CHECK(box[1].y == Catch::Approx(3.0f)); // the moved square's top
  CHECK(box[1].x == Catch::Approx(2.0f)); // the doubled square's right side

  // Not glTF: refused with the file named.
  const auto junk = dir / "junk.glb";
  std::ofstream(junk, std::ios::binary) << "not a model at all";
  auto bad = load_gltf(junk.string());
  REQUIRE_FALSE(bad);
  CHECK(bad.error().message.find("junk.glb") != std::string::npos);
  CHECK_FALSE(load_gltf((dir / "missing.glb").string()));
  std::filesystem::remove_all(dir);
}

TEST_CASE("raster: a box drawn on the GPU lands where the camera sees it, with its ID and depth", "[gpu][raster]") {
  auto raster = raster_or_skip();
  if (!raster)
    SKIP("no GPU raster here");
  REQUIRE(raster->set_mesh(1, box_mesh({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f})));
  REQUIRE(raster->set_mesh(2, grid_lines(5.0f, 1.0f)));
  CHECK(raster->has_mesh(1));

  DrawItem box;
  box.mesh = 1;
  box.id = 7;
  box.color = {0.9f, 0.5f, 0.2f, 1.0f};
  DrawItem grid;
  grid.mesh = 2;
  grid.id = 9;
  grid.color = {0.5f, 0.5f, 0.5f, 1.0f};
  RasterOut out;
  out.want_depth = true;
  Timing timing;
  REQUIRE(raster->render(camera(320, 240), {grid, box}, out, &timing));
  REQUIRE(out.rgba.size() == 320u * 240u * 4u);
  REQUIRE(out.ids.size() == 320u * 240u);
  REQUIRE(out.depth.size() == 320u * 240u);
  std::printf("[raster] %s: 320 x 240, a box and a grid: %.0f us (reading back %.0f us)\n", raster->info().device.c_str(), timing.total_us, timing.download_us);

  // The box is in the middle, as wide on the left as on the right (the camera is on its axis), and the grid is around it.
  const auto at = [&](int x, int y) { return size_t(y) * 320u + size_t(x); };
  CHECK(out.ids[at(160, 140)] == 7);
  const auto e = extent(out, 7);
  REQUIRE(e[2] >= e[0]);
  CHECK(std::abs((e[0] + e[2]) - 319) <= 2);
  CHECK(e[2] - e[0] > 40);
  CHECK(extent(out, 9)[2] >= 0);
  // A corner is the background: its colour, ID 0, depth 1. The box's pixels are nearer.
  CHECK(out.ids[at(2, 2)] == 0);
  CHECK(std::abs(int(out.rgba[at(2, 2) * 4 + 0]) - 26) <= 1); // 0.1 * 255 = 25.5: the GPU may round either way
  CHECK(std::abs(int(out.rgba[at(2, 2) * 4 + 2]) - 77) <= 1); // 0.3 * 255 = 76.5
  CHECK(out.depth[at(2, 2)] == 1.0f);
  CHECK(out.depth[at(160, 140)] > 0.0f);
  CHECK(out.depth[at(160, 140)] < 1.0f);
  // Lit: the top of the box (it faces the light) is brighter than its front.
  const int top_y = e[1] + 2, front_y = e[3] - 2;
  CHECK(out.ids[at(160, top_y)] == 7);
  CHECK(out.rgba[at(160, top_y) * 4] > out.rgba[at(160, front_y) * 4]);

  // A nearer box hides the one behind it; the one behind still shows where it is not hidden.
  REQUIRE(raster->set_mesh(3, box_mesh({-1.5f, 0.0f, -0.5f}, {1.5f, 2.0f, 0.5f})));
  DrawItem behind;
  behind.mesh = 3;
  behind.id = 8;
  behind.model = translation({0.0f, 0.0f, -3.0f});
  REQUIRE(raster->render(camera(320, 240), {behind, box}, out));
  CHECK(out.ids[at(160, 140)] == 7);
  CHECK(extent(out, 8)[2] > extent(out, 7)[2]);

  // Some corners only (a part of a model): the box's front face, its fifth of six (corners 24 to 29).
  DrawItem front = box;
  front.id = 12;
  front.first = 24;
  front.count = 6;
  REQUIRE(raster->render(camera(320, 240), {front}, out));
  CHECK(out.ids[at(160, front_y)] == 12);
  CHECK(out.ids[at(160, top_y)] == 0); // the top is not drawn
  front.first = 1000; // past the end: nothing
  REQUIRE(raster->render(camera(320, 240), {front}, out));
  CHECK(extent(out, 12)[2] < 0);

  // Another size, a mesh without normals (made flat), and one forgotten (skipped).
  MeshData tri;
  tri.positions = {-1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f};
  REQUIRE(raster->set_mesh(4, tri));
  raster->forget(1);
  CHECK_FALSE(raster->has_mesh(1));
  DrawItem flat;
  flat.mesh = 4;
  flat.id = 11;
  out.want_depth = false;
  REQUIRE(raster->render(camera(64, 48), {box, flat}, out));
  CHECK(out.width == 64);
  CHECK(out.depth.empty());
  CHECK(extent(out, 11)[2] >= 0);
  CHECK(extent(out, 7)[2] < 0);
}

TEST_CASE("raster: a mesh written wrongly, or a picture of no size, is refused", "[gpu][raster]") {
  auto raster = raster_or_skip();
  if (!raster)
    SKIP("no GPU raster here");
  MeshData bad;
  bad.positions = {0.0f, 1.0f};
  CHECK_FALSE(raster->set_mesh(1, bad));
  bad.positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  bad.indices = {0, 1, 3};
  CHECK_FALSE(raster->set_mesh(1, bad));
  bad.indices.clear();
  bad.normals = {0, 0, 1};
  CHECK_FALSE(raster->set_mesh(1, bad));
  RasterOut out;
  CHECK_FALSE(raster->render(camera(0, 10), {}, out));
  CHECK(raster->render(camera(8, 8), {}, out)); // nothing to draw: the background
  CHECK(std::all_of(out.ids.begin(), out.ids.end(), [](uint32_t id) { return id == 0; }));
}
