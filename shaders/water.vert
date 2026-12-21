#version 450
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 0) out vec2 uv;
layout(location = 1) out vec3 position;
layout(location = 2) out vec3 toEye;
layout(push_constant) uniform WaterCamera {
    layout(offset = 16) mat4 viewProjection;
    layout(offset = 80) vec4 eye;
} camera;

void main() {
    gl_Position = camera.viewProjection * vec4(inPosition, 1.0);
    position = inPosition;
    uv = inUv;
    // Orthographic views provide a constant direction with w = 0.
    toEye = camera.eye.xyz - inPosition * camera.eye.w;
}
