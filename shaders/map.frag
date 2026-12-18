#version 450
layout(set = 0, binding = 0) uniform sampler2D baseTexture;
layout(location = 0) in vec2 textureUv;
layout(location = 1) in vec3 lightColor;
layout(location = 0) out vec4 outColor;
void main() {
    vec4 base = texture(baseTexture, textureUv);
    vec3 linearBase = pow(max(base.rgb, vec3(0.0)), vec3(2.2));
    // Keep the static preview readable where per-vertex lightmap sampling misses detail.
    // This ambient floor is a bring-up aid, not Source's final lighting model.
    vec3 previewLighting = max(lightColor, vec3(0.0)) * 0.88 + vec3(0.12);
    vec3 lit = linearBase * previewLighting;
    outColor = vec4(pow(lit, vec3(1.0 / 2.2)), base.a);
}
