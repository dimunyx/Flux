#version 450

layout(set = 0, binding = 0) uniform sampler2D glyphTexture;

layout(push_constant, std430) uniform Push {
  float viewportX;
  float viewportY;
  float colorR;
  float colorG;
  float colorB;
  float opacity;
} push;

layout(location = 0) in vec2 texCoords;
layout(location = 0) out vec4 fragmentColor;

vec3 srgbToLinear(vec3 color) {
  vec3 low = color / 12.92;
  vec3 high = pow((color + 0.055) / 1.055, vec3(2.4));
  return mix(high, low, lessThanEqual(color, vec3(0.04045)));
}

void main() {
  float coverage = texture(glyphTexture, texCoords).r;
  vec3 linearColor = srgbToLinear(vec3(push.colorR, push.colorG, push.colorB));
  fragmentColor = vec4(linearColor, coverage * push.opacity);
}
