#version 450
layout(set = 0, binding = 0) uniform sampler2D baseTexture;
layout(set = 0, binding = 1) uniform sampler2D secondaryTexture;
layout(set = 0, binding = 2) uniform sampler2D lightmapAtlas;
layout(location = 0) in vec2 textureUv;
layout(location = 1) in vec3 lightColor;
layout(location = 2) in float blendAlpha;
layout(location = 3) in vec2 lightmapUv;
layout(location = 0) out vec4 outColor;
layout(constant_id = 0) const bool attachmentIsSrgb = true;
layout(push_constant) uniform MaterialSettings {
    float alphaTestEnabled;
    float alphaTestReference;
    float translucentEnabled;
    uint lightingMode;
} materialSettings;
void main() {
    vec4 base = texture(baseTexture, textureUv);
    vec4 base2 = texture(secondaryTexture, textureUv);
    float alpha = clamp(blendAlpha, 0.0, 1.0);
    vec3 linearBase = mix(pow(max(base2.rgb, vec3(0.0)), vec3(2.2)),
                          pow(max(base.rgb, vec3(0.0)), vec3(2.2)), alpha);
    // Negative UVs select vertex lighting. The atlas has a single linear mip.
    vec3 lighting = lightmapUv.x < 0.0 ? lightColor : textureLod(lightmapAtlas, lightmapUv, 0.0).rgb;
    // Keep a small inspection fill while preserving contrast in dim interiors.
    vec3 previewLighting = mix(max(lighting, vec3(0.0)), vec3(1.0), 0.035);
    float outputAlpha = mix(base2.a, base.a, alpha);
    // Opaque self-illuminated materials use base alpha as the emission mask.
    float emission = materialSettings.lightingMode == 1u ? 1.0 :
                     materialSettings.lightingMode == 2u ? outputAlpha : 0.0;
    vec3 lit = linearBase * mix(previewLighting, vec3(1.0), emission);
    bool failsAlphaTest = materialSettings.alphaTestReference > 0.0
        ? outputAlpha < materialSettings.alphaTestReference
        : outputAlpha <= 0.0;
    if (materialSettings.alphaTestEnabled > 0.5 && failsAlphaTest)
        discard;
    float fragmentAlpha = materialSettings.translucentEnabled > 0.5 ? outputAlpha : 1.0;
    vec3 encoded = attachmentIsSrgb ? lit : pow(lit, vec3(1.0 / 2.2));
    outColor = vec4(encoded, fragmentAlpha);
}
