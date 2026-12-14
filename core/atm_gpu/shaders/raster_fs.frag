#version 450
// raster.hpp: the colour of a mesh (its base colour, lit by one light from above and in front) and its ID.

layout(location = 0) in vec3 world_normal;

layout(push_constant) uniform Draw {
  mat4 view_projection;
  mat4 model;
  vec4 color;
  uvec4 info; // x: the object ID, y: 1 when lit
} draw;

layout(location = 0) out vec4 color;
layout(location = 1) out uint id;

void main() {
  vec3 c = draw.color.rgb;
  if (draw.info.y != 0u) {
    // The normal as the mesh gives it (glTF writes them); the winding is not trusted, so nothing is culled or flipped.
    vec3 n = normalize(world_normal);
    // From above, the right and a little in front, so a box's three visible sides differ. Both sides of a face are lit
    // alike (abs): a downloaded model's winding, and so which way its flat normals face, is not trusted.
    const vec3 light = normalize(vec3(0.55, 0.75, 0.35));
    c *= 0.3 + 0.7 * abs(dot(n, light));
  }
  color = vec4(c, draw.color.a);
  id = draw.info.x;
}
