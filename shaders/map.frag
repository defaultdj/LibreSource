#version 450
layout(set = 0, binding = 0) uniform sampler2D baseTexture;
layout(location = 0) in vec2 textureUv;
layout(location = 1) in vec3 lightColor;
layout(location = 0) out vec4 outColor;
void main() {
    vec4 base = texture(baseTexture, textureUv);
    vec3 linearBase = pow(max(base.rgb, vec3(0.0)), vec3(2.2));
    vec3 lit = linearBase * max(lightColor, vec3(0.0));
    outColor = vec4(pow(lit, vec3(1.0 / 2.2)), base.a);
}
