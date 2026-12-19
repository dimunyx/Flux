#version 450

layout(location = 0) in vec4 vertex;

layout(push_constant, std430) uniform Push {
  float viewportX;
  float viewportY;
  float colorR;
  float colorG;
  float colorB;
  float opacity;
} push;

layout(location = 0) out vec2 texCoords;

void main() {
  vec2 position = vec2(
    vertex.x / push.viewportX * 2.0 - 1.0,
    vertex.y / push.viewportY * 2.0 - 1.0
  );
  gl_Position = vec4(position, 0.0, 1.0);
  texCoords = vertex.zw;
}
