#version 450

layout(set = 0, binding = 0) uniform sampler2D sourceTexture;

layout(push_constant, std430) uniform Push {
  float viewportX;
  float viewportY;
  float texelSizeX;
  float texelSizeY;
  float amount;
} push;

layout(location = 0) in vec2 texCoords;
layout(location = 0) out vec4 fragmentColor;

void main() {
  vec2 stepSize = vec2(push.texelSizeX, push.texelSizeY) * 3.5;
  vec3 center = texture(sourceTexture, texCoords).rgb * 0.25;
  vec3 axial =
      (texture(sourceTexture, texCoords + vec2(stepSize.x, 0.0)).rgb +
       texture(sourceTexture, texCoords - vec2(stepSize.x, 0.0)).rgb +
       texture(sourceTexture, texCoords + vec2(0.0, stepSize.y)).rgb +
       texture(sourceTexture, texCoords - vec2(0.0, stepSize.y)).rgb) * 0.125;
  vec3 diagonal =
      (texture(sourceTexture, texCoords + stepSize).rgb +
       texture(sourceTexture, texCoords - stepSize).rgb +
       texture(sourceTexture, texCoords + vec2(stepSize.x, -stepSize.y)).rgb +
       texture(sourceTexture, texCoords + vec2(-stepSize.x, stepSize.y)).rgb) *
      0.0625;
  vec3 blurred = center + axial + diagonal;
  vec3 original = texture(sourceTexture, texCoords).rgb;
  fragmentColor =
      vec4(mix(original, blurred, clamp(push.amount, 0.0, 1.0)), 1.0);
}
