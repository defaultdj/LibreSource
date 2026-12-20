#version 450
layout(set = 0, binding = 0) uniform sampler2D tint;
layout(set = 0, binding = 1) uniform sampler2D normalMap;
layout(location = 0) in vec2 uv;
layout(location = 1) in vec3 position;
layout(location = 2) in vec3 toEye;
layout(location = 0) out vec4 outColor;
layout(constant_id = 0) const bool attachmentIsSrgb = true;
layout(push_constant) uniform WaterSettings {
    float phase;
    float hasNormal;
    float above;
} water;

void main() {
    vec4 color = texelFetch(tint, ivec2(0), 0);
    vec3 view = normalize(toEye);
    vec3 normal = normalize(cross(dFdx(position), dFdy(position)));
    if (dot(normal, view) < 0.0) normal = -normal;
    if (water.hasNormal > 0.5) {
        // Scroll two samples from frame zero. Integer offsets make phase wrap seamless.
        vec2 a = texture(normalMap, uv + water.phase * vec2(2.0, 1.0)).rg;
        vec2 b = texture(normalMap, uv * 1.7 + water.phase * vec2(-1.0, 2.0)).rg;
        vec2 ripple = a + b - 1.0;
        vec3 axis = abs(normal.z) < 0.99 ? vec3(0, 0, 1) : vec3(0, 1, 0);
        vec3 tangent = normalize(cross(axis, normal));
        normal = normalize(normal + 0.35 * (ripple.x * tangent + ripple.y * cross(normal, tangent)));
    }
    // Approximate grazing highlights without a reflection or refraction pass.
    float grazing = pow(1.0 - clamp(dot(normal, view), 0.0, 1.0), 4.0);
    float highlight = pow(max(dot(normal, normalize(vec3(0.3, 0.4, 1.0))), 0.0), 18.0);
    vec3 linear = pow(color.rgb, vec3(2.2));
    linear += mix(0.035, 0.16, water.above) * grazing + 0.045 * highlight;
    outColor = vec4(attachmentIsSrgb ? linear : pow(linear, vec3(1.0 / 2.2)),
                    color.a * (1.0 + (1.0 - color.a) * grazing));
}
