#version 450
layout(location = 0) in vec3 inPosition;
layout(location = 0) out vec3 direction;
layout(push_constant) uniform SkyCamera {
    layout(offset = 16) mat4 viewProjection;
    layout(offset = 80) vec3 eye;
} camera;

void main() {
    // Keep the surface depth, but sample an infinitely distant sky.
    gl_Position = camera.viewProjection * vec4(inPosition, 1.0);
    vec3 ray = inPosition - camera.eye;
    direction = vec3(-ray.y, ray.z, ray.x);
}
