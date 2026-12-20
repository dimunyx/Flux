#version 450

layout(push_constant, std430) uniform Push {
  float viewportX;
  float viewportY;
  float sizeX;
  float sizeY;
  float radius;
  float colorR;
  float colorG;
  float colorB;
  float opacity;
} push;

layout(location = 0) in vec2 localPosition;
layout(location = 0) out vec4 fragmentColor;

vec3 srgbToLinear(vec3 color) {
  vec3 low = color / 12.92;
  vec3 high = pow((color + 0.055) / 1.055, vec3(2.4));
  return mix(high, low, lessThanEqual(color, vec3(0.04045)));
}

void main() {
  vec2 halfSize = vec2(push.sizeX, push.sizeY) * 0.5;
  float radius = clamp(push.radius, 0.0, min(halfSize.x, halfSize.y));
  vec2 corner = abs(localPosition - halfSize) - (halfSize - vec2(radius));
  float signedDistance = length(max(corner, vec2(0.0))) +
                         min(max(corner.x, corner.y), 0.0) - radius;
  // Exact single-pixel coverage ramp: rounded corners stay crisp instead of
  // turning into a soft, blurry fringe.
  float aa = max(fwidth(signedDistance), 0.0001);
  float alpha = clamp(0.5 - signedDistance / aa, 0.0, 1.0);
  vec3 linearColor = srgbToLinear(vec3(push.colorR, push.colorG, push.colorB));
  fragmentColor = vec4(linearColor, alpha * push.opacity);
}
