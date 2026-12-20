#version 450

layout(set = 0, binding = 0) uniform sampler2D imageTexture;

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

layout(location = 0) in vec2 texCoords;
layout(location = 0) out vec4 fragmentColor;

vec3 srgbToLinear(vec3 color) {
  vec3 low = color / 12.92;
  vec3 high = pow((color + 0.055) / 1.055, vec3(2.4));
  return mix(high, low, lessThanEqual(color, vec3(0.04045)));
}

void main() {
  if (push.circular > 0.5 && distance(texCoords, vec2(0.5)) > 0.5) {
    discard;
  }
  vec4 color = texture(imageTexture, texCoords);
  vec3 linearColor;
  if (push.themed > 0.5) {
    vec3 tint = srgbToLinear(vec3(push.tintR, push.tintG, push.tintB));
    linearColor = tint * color.a;
  } else {
    float alpha = color.a > 0.0 ? color.a : 1.0;
    vec3 straight = clamp(color.rgb / alpha, 0.0, 1.0);
    linearColor = srgbToLinear(straight) * color.a;
  }
  float opacity = push.opacity;
  fragmentColor = vec4(linearColor * opacity, color.a * opacity);
}
