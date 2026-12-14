// raster.hpp: the matrices, and meshes drawn off screen on the GPU (colour, object IDs, depth).
#include <algorithm>
#include <cmath>
#include <cstdio>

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
