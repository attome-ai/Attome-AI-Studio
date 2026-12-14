// The parts of raster.hpp that are plain arithmetic on the CPU: the matrices and the meshes made here. Built with and
// without the Vulkan SDK.
#include "atm/gpu/raster.hpp"

#include <algorithm>
#include <cmath>

namespace atm::gpu {
namespace {

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 normalized(Vec3 v) {
  const float n = std::sqrt(dot(v, v));
  return n > 0.0f ? Vec3{v.x / n, v.y / n, v.z / n} : v;
}

} // namespace

Mat4 operator*(const Mat4 &a, const Mat4 &b) {
  Mat4 out;
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      float sum = 0.0f;
      for (int k = 0; k < 4; ++k)
        sum += a.at(r, k) * b.at(k, c);
      out.at(r, c) = sum;
    }
  return out;
}

Vec3 transform_point(const Mat4 &m, Vec3 p) {
  const float x = m.at(0, 0) * p.x + m.at(0, 1) * p.y + m.at(0, 2) * p.z + m.at(0, 3);
  const float y = m.at(1, 0) * p.x + m.at(1, 1) * p.y + m.at(1, 2) * p.z + m.at(1, 3);
  const float z = m.at(2, 0) * p.x + m.at(2, 1) * p.y + m.at(2, 2) * p.z + m.at(2, 3);
  const float w = m.at(3, 0) * p.x + m.at(3, 1) * p.y + m.at(3, 2) * p.z + m.at(3, 3);
  return w != 0.0f ? Vec3{x / w, y / w, z / w} : Vec3{x, y, z};
}

Mat4 translation(Vec3 t) {
  Mat4 m;
  m.at(0, 3) = t.x;
  m.at(1, 3) = t.y;
  m.at(2, 3) = t.z;
  return m;
}

Mat4 scaling(Vec3 s) {
  Mat4 m;
  m.at(0, 0) = s.x;
  m.at(1, 1) = s.y;
  m.at(2, 2) = s.z;
  return m;
}

Mat4 rotation_x(float a) {
  Mat4 m;
  m.at(1, 1) = std::cos(a);
  m.at(1, 2) = -std::sin(a);
  m.at(2, 1) = std::sin(a);
  m.at(2, 2) = std::cos(a);
  return m;
}

Mat4 rotation_y(float a) {
  Mat4 m;
  m.at(0, 0) = std::cos(a);
  m.at(0, 2) = std::sin(a);
  m.at(2, 0) = -std::sin(a);
  m.at(2, 2) = std::cos(a);
  return m;
}

Mat4 look_at(Vec3 eye, Vec3 target, Vec3 up) {
  const Vec3 f = normalized(sub(target, eye));
  Vec3 s = normalized(cross(f, up));
  if (dot(s, s) == 0.0f) // looking straight along `up`: any side will do
    s = normalized(cross(f, Vec3{0.0f, 0.0f, 1.0f}));
  const Vec3 u = cross(s, f);
  Mat4 m;
  m.at(0, 0) = s.x, m.at(0, 1) = s.y, m.at(0, 2) = s.z, m.at(0, 3) = -dot(s, eye);
  m.at(1, 0) = u.x, m.at(1, 1) = u.y, m.at(1, 2) = u.z, m.at(1, 3) = -dot(u, eye);
  m.at(2, 0) = -f.x, m.at(2, 1) = -f.y, m.at(2, 2) = -f.z, m.at(2, 3) = dot(f, eye);
  return m;
}

Mat4 perspective(float fov_y, float aspect, float near_m, float far_m) {
  const float f = 1.0f / std::tan(fov_y * 0.5f);
  Mat4 m;
  m.at(0, 0) = f / aspect;
  m.at(1, 1) = -f; // Vulkan's y points down the picture
  m.at(2, 2) = far_m / (near_m - far_m);
  m.at(2, 3) = near_m * far_m / (near_m - far_m);
  m.at(3, 2) = -1.0f;
  m.at(3, 3) = 0.0f;
  return m;
}

Mat4 inverse(const Mat4 &mat) {
  const auto &m = mat.m;
  std::array<float, 16> inv{};
  inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
  inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
  inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
  inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
  inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
  inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
  inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
  inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
  inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
  inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
  inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
  inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
  inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
  inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
  inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
  inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
  const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
  if (det == 0.0f || !std::isfinite(det))
    return Mat4{};
  Mat4 out;
  for (size_t i = 0; i < 16; ++i)
    out.m[i] = inv[i] / det;
  return out;
}

MeshData grid_lines(float half_extent, float step) {
  MeshData g;
  g.lines = true;
  if (step <= 0.0f || half_extent <= 0.0f)
    return g;
  const int n = int(std::floor(half_extent / step));
  for (int i = -n; i <= n; ++i) {
    const float t = float(i) * step;
    for (const float v : {t, 0.0f, -half_extent, t, 0.0f, half_extent, -half_extent, 0.0f, t, half_extent, 0.0f, t})
      g.positions.push_back(v);
  }
  return g;
}

Mat4 stand(const std::array<Vec3, 2> &file_bounds, bool up_z, Vec3 at, float turn, float scale) {
  const Mat4 upright = up_z ? rotation_x(-3.14159265358979f / 2.0f) : Mat4{};
  Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
  for (int i = 0; i < 8; ++i) {
    const Vec3 c = transform_point(upright, {(i & 1) ? file_bounds[1].x : file_bounds[0].x, (i & 2) ? file_bounds[1].y : file_bounds[0].y,
                                             (i & 4) ? file_bounds[1].z : file_bounds[0].z});
    lo = {std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z)};
    hi = {std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z)};
  }
  const Vec3 base{(lo.x + hi.x) * 0.5f, lo.y, (lo.z + hi.z) * 0.5f};
  return translation(at) * rotation_y(turn) * scaling({scale, scale, scale}) * translation({-base.x, -base.y, -base.z}) * upright;
}

void shot_camera(Vec3 position, Vec3 target, float fov_y, float aspect, Mat4 &view, Mat4 &projection, float *near_m, float *far_m) {
  const float dx = position.x - target.x, dy = position.y - target.y, dz = position.z - target.z;
  const float d = std::max(1e-3f, std::sqrt(dx * dx + dy * dy + dz * dz));
  const float n = std::max(0.01f, d * 0.01f), f = std::max(200.0f, d * 20.0f);
  view = look_at(position, target);
  projection = perspective(fov_y, aspect, n, f);
  if (near_m)
    *near_m = n;
  if (far_m)
    *far_m = f;
}

MeshData box_mesh(Vec3 lo, Vec3 hi) {
  MeshData b;
  // Each face: its normal and its four corners.
  const float x0 = lo.x, y0 = lo.y, z0 = lo.z, x1 = hi.x, y1 = hi.y, z1 = hi.z;
  const float faces[6][3 + 12] = {
      {1, 0, 0, x1, y0, z0, x1, y1, z0, x1, y1, z1, x1, y0, z1},  {-1, 0, 0, x0, y0, z1, x0, y1, z1, x0, y1, z0, x0, y0, z0},
      {0, 1, 0, x0, y1, z0, x0, y1, z1, x1, y1, z1, x1, y1, z0},  {0, -1, 0, x0, y0, z1, x0, y0, z0, x1, y0, z0, x1, y0, z1},
      {0, 0, 1, x0, y0, z1, x1, y0, z1, x1, y1, z1, x0, y1, z1},  {0, 0, -1, x1, y0, z0, x0, y0, z0, x0, y1, z0, x1, y1, z0}};
  for (const auto &f : faces) {
    const uint32_t first = uint32_t(b.positions.size() / 3);
    for (int c = 0; c < 4; ++c) {
      for (int k = 0; k < 3; ++k) {
        b.positions.push_back(f[3 + c * 3 + k]);
        b.normals.push_back(f[k]);
      }
    }
    for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u})
      b.indices.push_back(first + i);
  }
  return b;
}

} // namespace atm::gpu
