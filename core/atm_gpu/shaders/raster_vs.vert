#version 450
// raster.hpp: a mesh's vertices into the camera's picture. The normal goes on in world space for the light.

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;

layout(push_constant) uniform Draw {
  mat4 view_projection;
  mat4 model;
  vec4 color;
  uvec4 info; // x: the object ID, y: 1 when lit
} draw;

layout(location = 0) out vec3 world_normal;

void main() {
  world_normal = mat3(draw.model) * normal;
  gl_Position = draw.view_projection * (draw.model * vec4(position, 1.0));
}
