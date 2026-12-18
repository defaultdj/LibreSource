#version 450
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec3 inLight;
layout(location = 0) out vec2 textureUv;
layout(location = 1) out vec3 lightColor;
void main() {
    gl_Position = vec4(inPosition, 1.0);
    textureUv = inUv;
    lightColor = inLight;
}
