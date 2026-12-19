#version 450
layout(set = 0, binding = 0) uniform sampler2D baseTexture;
layout(set = 0, binding = 1) uniform sampler2D secondaryTexture;
layout(location = 0) in vec2 textureUv;
layout(location = 1) in vec3 lightColor;
layout(location = 2) in float blendAlpha;
layout(location = 0) out vec4 outColor;
layout(push_constant) uniform MaterialSettings {
    float alphaTestEnabled;
    float alphaTestReference;
    float translucentEnabled;
} materialSettings;
void main() {
    vec4 base = texture(baseTexture, textureUv);
    vec4 base2 = texture(secondaryTexture, textureUv);
    float alpha = clamp(blendAlpha, 0.0, 1.0);
    vec3 linearBase = mix(pow(max(base2.rgb, vec3(0.0)), vec3(2.2)),
                          pow(max(base.rgb, vec3(0.0)), vec3(2.2)), alpha);
    // Keep the static preview readable where per-vertex lightmap sampling misses detail.
    // This ambient floor is a bring-up aid, not Source's final lighting model.
    vec3 previewLighting = max(lightColor, vec3(0.0)) * 0.88 + vec3(0.12);
    vec3 lit = linearBase * previewLighting;
    float outputAlpha = mix(base2.a, base.a, alpha);
    // Source uses its default strict zero-alpha test when the reference is zero.
    bool failsAlphaTest = materialSettings.alphaTestReference > 0.0
        ? outputAlpha < materialSettings.alphaTestReference
        : outputAlpha <= 0.0;
    if (materialSettings.alphaTestEnabled > 0.5 && failsAlphaTest)
        discard;
    float fragmentAlpha = materialSettings.translucentEnabled > 0.5 ? outputAlpha : 1.0;
    outColor = vec4(pow(lit, vec3(1.0 / 2.2)), fragmentAlpha);
}
