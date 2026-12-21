#version 450
layout(location = 0) in vec4 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec3 inLight;
layout(location = 3) in float inBlendAlpha;
layout(location = 4) in vec2 inLightmapUv;
layout(location = 0) out vec2 textureUv;
layout(location = 1) out vec3 lightColor;
layout(location = 2) out float blendAlpha;
layout(location = 3) out vec2 lightmapUv;
void main() {
    gl_Position = inPosition;
    textureUv = inUv;
    lightColor = inLight;
    blendAlpha = inBlendAlpha;
    lightmapUv = inLightmapUv;
}
