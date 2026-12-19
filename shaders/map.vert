#version 450
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec3 inLight;
layout(location = 3) in float inBlendAlpha;
layout(location = 0) out vec2 textureUv;
layout(location = 1) out vec3 lightColor;
layout(location = 2) out float blendAlpha;
layout(push_constant) uniform CameraSettings {
    float sinYaw;
    float cosYaw;
    float sinElevation;
    float cosElevation;
    float centerX;
    float centerY;
    float pixelsPerUnit;
    float width;
    float height;
    float maxDepth;
    float depthSpan;
} cameraSettings;
void main() {
    float horizontalDepth = cameraSettings.cosYaw * inPosition.x + cameraSettings.sinYaw * inPosition.y;
    float screenX = cameraSettings.sinYaw * inPosition.x - cameraSettings.cosYaw * inPosition.y;
    float screenY = cameraSettings.sinElevation * horizontalDepth - cameraSettings.cosElevation * inPosition.z;
    float depth = cameraSettings.cosElevation * horizontalDepth + cameraSettings.sinElevation * inPosition.z;
    float clipX = (screenX - cameraSettings.centerX) * cameraSettings.pixelsPerUnit * 2.0 / cameraSettings.width;
    // Vulkan's positive-height viewport maps positive NDC Y toward the bottom.
    // screenY is already camera-space screen-down (world Z projects negative).
    float clipY = (screenY - cameraSettings.centerY) * cameraSettings.pixelsPerUnit * 2.0 / cameraSettings.height;
    float clipZ = 0.05 + 0.9 * (cameraSettings.maxDepth - depth) / cameraSettings.depthSpan;
    gl_Position = vec4(clipX, clipY, clipZ, 1.0);
    textureUv = inUv;
    lightColor = inLight;
    blendAlpha = inBlendAlpha;
}
