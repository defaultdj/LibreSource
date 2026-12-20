#version 450
layout(set = 0, binding = 0) uniform samplerCube sky;
layout(location = 0) in vec3 direction;
layout(location = 0) out vec4 outColor;
layout(constant_id = 0) const bool attachmentIsSrgb = true;

void main() {
    vec3 color = texture(sky, direction).rgb;
    outColor = vec4(attachmentIsSrgb ? pow(color, vec3(2.2)) : color, 1.0);
}
