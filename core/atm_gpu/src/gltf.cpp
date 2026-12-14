// raster.hpp load_gltf and bounds: glTF 2.0 read with cgltf (third_party/cgltf, MIT). Needs no GPU.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>

#include "atm/base/profiler.hpp"
#include "atm/gpu/raster.hpp"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace atm::gpu {
namespace {

const char *cgltf_why(cgltf_result r) {
  switch (r) {
  case cgltf_result_data_too_short:
  case cgltf_result_unknown_format:
  case cgltf_result_invalid_json:
  case cgltf_result_invalid_gltf:
  case cgltf_result_legacy_gltf:
    return "it is not a glTF 2.0 file, or it is damaged";
  case cgltf_result_file_not_found:
    return "a file it names was not found";
  case cgltf_result_io_error:
    return "it could not be read";
  case cgltf_result_out_of_memory:
    return "there was not enough memory";
  default:
    return "it could not be read";
  }
}

// The triangles of one primitive as corner indices into its vertices (lists, strips and fans; points and lines give none).
std::vector<uint32_t> corners(const cgltf_primitive &p, size_t vertices) {
  std::vector<uint32_t> idx;
  const size_t n = p.indices ? p.indices->count : vertices;
  const auto at = [&](size_t i) { return p.indices ? uint32_t(cgltf_accessor_read_index(p.indices, i)) : uint32_t(i); };
  if (p.type == cgltf_primitive_type_triangles) {
    for (size_t i = 0; i < n / 3 * 3; ++i)
      idx.push_back(at(i));
  } else if (p.type == cgltf_primitive_type_triangle_strip) {
    for (size_t i = 0; i + 2 < n; ++i) {
      const bool odd = i % 2 == 1;
      idx.insert(idx.end(), {at(i), odd ? at(i + 2) : at(i + 1), odd ? at(i + 1) : at(i + 2)});
    }
  } else if (p.type == cgltf_primitive_type_triangle_fan) {
    for (size_t i = 1; i + 1 < n; ++i)
      idx.insert(idx.end(), {at(0), at(i), at(i + 1)});
  }
  return idx;
}

} // namespace

std::array<Vec3, 2> bounds(const MeshData &mesh) {
  if (mesh.positions.size() < 3)
    return {Vec3{0, 0, 0}, Vec3{0, 0, 0}};
  Vec3 lo{mesh.positions[0], mesh.positions[1], mesh.positions[2]}, hi = lo;
  for (size_t i = 0; i + 2 < mesh.positions.size(); i += 3) {
    lo = {std::min(lo.x, mesh.positions[i]), std::min(lo.y, mesh.positions[i + 1]), std::min(lo.z, mesh.positions[i + 2])};
    hi = {std::max(hi.x, mesh.positions[i]), std::max(hi.y, mesh.positions[i + 1]), std::max(hi.z, mesh.positions[i + 2])};
  }
  return {lo, hi};
}

Result<ModelData> load_gltf(const std::string &path) {
  ATM_PROFILE_SCOPE("gpu.load_gltf");
  cgltf_options options{};
  cgltf_data *data = nullptr;
  // Read here rather than by cgltf (fopen), so a path with letters outside the system code page opens on Windows. The
  // project keeps .gltf files self-contained (data: URIs), so the path given to load_buffers is never opened for them.
  std::ifstream file(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
  if (!file)
    return fail(ErrorCode::NotFound, "G_MODEL", "The 3D model " + path + " cannot be shown: the file cannot be opened.");
  const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  cgltf_result r = cgltf_parse(&options, bytes.data(), bytes.size(), &data);
  if (r == cgltf_result_success)
    r = cgltf_load_buffers(&options, data, path.c_str());
  if (r == cgltf_result_success)
    r = cgltf_validate(data);
  std::unique_ptr<cgltf_data, void (*)(cgltf_data *)> keep(data, cgltf_free);
  if (r != cgltf_result_success)
    return fail(ErrorCode::InvalidArgument, "G_MODEL", "The 3D model " + path + " cannot be shown: " + cgltf_why(r) + ".");
  for (cgltf_size i = 0; i < data->extensions_required_count; ++i) {
    const std::string ext = data->extensions_required[i];
    if (ext != "KHR_materials_emissive_strength" && ext != "KHR_texture_transform" && ext.rfind("KHR_materials_", 0) != 0)
      return fail(ErrorCode::Unsupported, "G_MODEL",
                  "The 3D model " + path + " needs " + ext + (ext.find("compression") != std::string::npos ? " (compressed geometry)" : "") +
                      ", which is not read here. Export it again without compression (in Blender: File > Export > glTF 2.0, Compression off).");
  }

  ModelData out;
  bool all_normals = true;
  std::vector<float> normals;
  const std::function<void(const cgltf_node *)> visit = [&](const cgltf_node *node) {
    if (node->mesh) {
      float world[16];
      cgltf_node_transform_world(node, world);
      Mat4 m;
      std::copy(world, world + 16, m.m.begin());
      Mat4 normal_m = inverse(m); // its transpose, read column for row below
      for (cgltf_size pi = 0; pi < node->mesh->primitives_count; ++pi) {
        const cgltf_primitive &p = node->mesh->primitives[pi];
        const cgltf_accessor *pos = nullptr, *nrm = nullptr;
        for (cgltf_size a = 0; a < p.attributes_count; ++a) {
          if (p.attributes[a].type == cgltf_attribute_type_position && p.attributes[a].index == 0)
            pos = p.attributes[a].data;
          if (p.attributes[a].type == cgltf_attribute_type_normal && p.attributes[a].index == 0)
            nrm = p.attributes[a].data;
        }
        if (!pos || pos->count == 0)
          continue;
        const std::vector<uint32_t> idx = corners(p, pos->count);
        if (idx.empty())
          continue;
        std::vector<float> pv(pos->count * 3), nv;
        if (cgltf_accessor_unpack_floats(pos, pv.data(), pv.size()) != pv.size())
          continue;
        if (nrm && nrm->count == pos->count) {
          nv.resize(nrm->count * 3);
          if (cgltf_accessor_unpack_floats(nrm, nv.data(), nv.size()) != nv.size())
            nv.clear();
        }
        if (nv.empty())
          all_normals = false;
        std::array<float, 4> color{0.8f, 0.8f, 0.8f, 1.0f};
        if (p.material && p.material->has_pbr_metallic_roughness) {
          const cgltf_float *c = p.material->pbr_metallic_roughness.base_color_factor;
          color = {c[0], c[1], c[2], c[3]};
        }
        const uint32_t first = uint32_t(out.mesh.indices.size());
        if (!out.parts.empty() && out.parts.back().color == color && out.parts.back().first + out.parts.back().count == first)
          out.parts.back().count += uint32_t(idx.size());
        else
          out.parts.push_back({first, uint32_t(idx.size()), color});
        const uint32_t base = uint32_t(out.mesh.positions.size() / 3);
        for (size_t v = 0; v < pos->count; ++v) {
          const Vec3 w = transform_point(m, {pv[v * 3], pv[v * 3 + 1], pv[v * 3 + 2]});
          out.mesh.positions.insert(out.mesh.positions.end(), {w.x, w.y, w.z});
          float n[3] = {0.0f, 0.0f, 0.0f};
          if (!nv.empty()) {
            for (int r2 = 0; r2 < 3; ++r2)
              n[r2] = normal_m.at(0, r2) * nv[v * 3] + normal_m.at(1, r2) * nv[v * 3 + 1] + normal_m.at(2, r2) * nv[v * 3 + 2];
            const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len > 0.0f)
              n[0] /= len, n[1] /= len, n[2] /= len;
          }
          normals.insert(normals.end(), {n[0], n[1], n[2]});
        }
        for (const uint32_t i : idx)
          if (i < pos->count)
            out.mesh.indices.push_back(base + i);
          else
            out.mesh.indices.push_back(base); // an index past the vertices: a degenerate corner rather than a crash
        out.triangles += idx.size() / 3;
      }
    }
    for (cgltf_size c = 0; c < node->children_count; ++c)
      visit(node->children[c]);
  };
  const cgltf_scene *scene = data->scene ? data->scene : (data->scenes_count ? &data->scenes[0] : nullptr);
  if (scene) {
    for (cgltf_size i = 0; i < scene->nodes_count; ++i)
      visit(scene->nodes[i]);
  } else {
    for (cgltf_size i = 0; i < data->nodes_count; ++i)
      if (!data->nodes[i].parent)
        visit(&data->nodes[i]);
  }
  if (out.triangles == 0)
    return fail(ErrorCode::InvalidArgument, "G_MODEL", "The 3D model " + path + " has no triangles to show.");
  if (all_normals)
    out.mesh.normals = std::move(normals);
  out.color = out.parts.front().color;
  return out;
}

} // namespace atm::gpu
