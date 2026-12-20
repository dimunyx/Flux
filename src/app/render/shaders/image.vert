#version 450

layout(location = 0) in vec4 vertex;

layout(push_constant, std430) uniform Push {
  float viewportX;
  float viewportY;
  float opacity;
  float circular;
  float tintR;
  float tintG;
  float tintB;
  float themed;
  float centerX;
  float centerY;
  float rotation;
} push;

layout(location = 0) out vec2 texCoords;

void main() {
  vec2 center = vec2(push.centerX, push.centerY);
  vec2 relative = vertex.xy - center;
  float cosine = cos(push.rotation);
  float sine = sin(push.rotation);
  vec2 rotated = vec2(relative.x * cosine - relative.y * sine,
                      relative.x * sine + relative.y * cosine) + center;
  vec2 position = vec2(
    rotated.x / push.viewportX * 2.0 - 1.0,
    rotated.y / push.viewportY * 2.0 - 1.0
  );
  gl_Position = vec4(position, 0.0, 1.0);
  texCoords = vertex.zw;
}
