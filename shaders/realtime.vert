#version 450
layout(constant_id = 0) const bool hasLightmap = false;
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec3 inLight;
layout(location = 3) in float inBlendAlpha;
layout(location = 4) in vec2 inLightmapUv;
layout(location = 0) out vec2 textureUv;
layout(location = 1) out vec3 lightColor;
layout(location = 2) out float blendAlpha;
layout(location = 3) out vec2 lightmapUv;
layout(push_constant) uniform CameraData {
    layout(offset = 16) mat4 viewProjection;
} camera;
void main() {
    gl_Position = camera.viewProjection * vec4(inPosition, 1.0);
    textureUv = inUv;
    lightColor = inLight;
    blendAlpha = inBlendAlpha;
    lightmapUv = hasLightmap ? inLightmapUv : vec2(-1.0);
}
