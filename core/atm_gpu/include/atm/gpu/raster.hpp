#pragma once
// atm_gpu: 3D meshes drawn off screen with Vulkan's graphics pipeline (no window, no swapchain): the colour, the depth and
// an object ID per pixel, read back to the CPU. The World viewport draws its scene with it; the guides a shot is
// generated from (depth, outlines, which object is where) come from the same code, headless, in the daemon
// (docs/plans/world-and-3d-workspace.md).
//
// The world is right-handed, y up, in metres. A Raster owns its own device and queue (a Context of its own), so it never
// shares a queue with the video renderer's threads. One thread uses a Raster at a time.

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "atm/base/error.hpp"
#include "atm/gpu/gpu.hpp"

namespace atm::gpu {

// A 4 x 4 matrix, column-major (m[column * 4 + row]), as GLSL reads it.
struct Mat4 {
  std::array<float, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  float &at(int row, int column) { return m[size_t(column * 4 + row)]; }
  float at(int row, int column) const { return m[size_t(column * 4 + row)]; }
};
struct Vec3 {
  float x = 0.0f, y = 0.0f, z = 0.0f;
};

Mat4 operator*(const Mat4 &a, const Mat4 &b);
Vec3 transform_point(const Mat4 &m, Vec3 p); // with the divide by w
Mat4 translation(Vec3 t);
Mat4 scaling(Vec3 s);
Mat4 rotation_x(float radians);
Mat4 rotation_y(float radians);
// A camera at `eye` looking at `target` (right-handed, `up` roughly up).
Mat4 look_at(Vec3 eye, Vec3 target, Vec3 up = {0.0f, 1.0f, 0.0f});
// A perspective projection for Vulkan: clip y points down the picture, depth 0 at `near` and 1 at `far`.
// `fov_y` is the vertical field of view in radians; `aspect` is width / height.
Mat4 perspective(float fov_y, float aspect, float near_m, float far_m);
// The general inverse; the identity when `m` cannot be inverted.
Mat4 inverse(const Mat4 &m);

// A mesh as the CPU has it: positions (x, y, z per vertex), normals (the same count, or empty: flat normals are made per
// triangle, which splits the vertices), and indices (empty: the vertices in order). Lines: two indices (or vertices) per
// line, drawn without light.
struct MeshData {
  std::vector<float> positions, normals;
  std::vector<uint32_t> indices;
  bool lines = false;
};

// The ground grid: lines every `step` metres out to `half_extent` on the plane y = 0.
MeshData grid_lines(float half_extent, float step);
// A box from `lo` to `hi` (flat normals), for tests and as a stand-in for an entry whose model has not loaded.
MeshData box_mesh(Vec3 lo, Vec3 hi);
// The smallest box holding a mesh's vertices ({0,0,0} twice for an empty one).
std::array<Vec3, 2> bounds(const MeshData &mesh);

// Where a model stands in a scene (the editor's viewport and the guides of a shot use the same): the file's axes turned so
// that y is up (`up_z`: the file's up is +z), its bottom middle at `at`, turned by `turn` radians around up (0 faces +z)
// and scaled by `scale` about that point. `file_bounds` is bounds() of the file's mesh.
Mat4 stand(const std::array<Vec3, 2> &file_bounds, bool up_z, Vec3 at, float turn, float scale);
// The camera of a shot: where it is, what it looks at, its vertical field of view (radians), as view and projection
// for a picture of this aspect (width / height). Near and far follow the distance to the target (given back when asked).
void shot_camera(Vec3 position, Vec3 target, float fov_y, float aspect, Mat4 &view, Mat4 &projection, float *near_m = nullptr,
                 float *far_m = nullptr);

// A glTF 2.0 file (.glb, or .gltf with its buffers inside as data: URIs or beside it) as one mesh: every triangle of the
// default scene with its nodes' transforms applied, in the file's units and axes (glTF: metres, y up). Textures, skins
// and animation are not read. Each part is a run of the mesh's corners with one material's base colour (linear; a light
// grey where there is none); neighbouring parts of the same colour are one. `color` is the first part's.
// Normals are the file's, or none (drawn flat) when any part lacks them.
struct ModelPart {
  uint32_t first = 0, count = 0; // corners (indices, three to a triangle), as DrawItem takes them
  std::array<float, 4> color{0.8f, 0.8f, 0.8f, 1.0f};
};
struct ModelData {
  MeshData mesh;
  std::array<float, 4> color{0.8f, 0.8f, 0.8f, 1.0f};
  std::vector<ModelPart> parts;
  size_t triangles = 0;
};
Result<ModelData> load_gltf(const std::string &path);

// One mesh in the scene: where it is (`model`), its colour (linear 0..1, alpha kept as given), and the ID its pixels get
// (0 is the background). `lit`: shaded by one light from above and in front; else flat (lines always are). `first` and
// `count` draw only those corners of the mesh (a part of a model: ModelPart); count 0 draws it all.
struct DrawItem {
  uint64_t mesh = 0;
  uint32_t first = 0, count = 0;
  Mat4 model;
  std::array<float, 4> color{0.8f, 0.8f, 0.8f, 1.0f};
  uint32_t id = 0;
  bool lit = true;
};

struct RasterView {
  int width = 0, height = 0;
  Mat4 view, projection;
  std::array<float, 4> clear{0.0f, 0.0f, 0.0f, 1.0f};
};

// What a render gives back. rgba: width x height x 4 bytes, top row first. ids and depth only when asked for: an object
// ID per pixel (0 where nothing is), and the depth buffer as written (0 at near, 1 at far and where nothing is).
struct RasterOut {
  bool want_ids = true, want_depth = false;
  int width = 0, height = 0;
  std::vector<uint8_t> rgba;
  std::vector<uint32_t> ids;
  std::vector<float> depth;
};

class Raster {
public:
  // A Raster on the GPU (`device` as Context::create takes it). Fails when there is no GPU path, or the device has no
  // queue that draws.
  static Result<std::unique_ptr<Raster>> create(int device = -1);
  ~Raster();
  const Info &info() const;

  // A mesh kept on the GPU under `key` until it is replaced or forgotten.
  Result<void> set_mesh(uint64_t key, const MeshData &mesh);
  void forget(uint64_t key);
  bool has_mesh(uint64_t key) const;

  // Draws `items` (meshes not kept are skipped) and reads the picture back. timing->total_us and download_us (copying
  // the picture out of the mapped memory) are filled when given.
  Result<void> render(const RasterView &view, const std::vector<DrawItem> &items, RasterOut &out, Timing *timing = nullptr);

  struct Impl;

private:
  Raster() = default;
  std::unique_ptr<Context> context_;
  std::unique_ptr<Impl> impl_;
};

} // namespace atm::gpu
