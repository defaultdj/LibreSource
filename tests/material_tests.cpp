#include "libresource/material/keyvalues.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

int main() {
    try {
        const auto material = libresource::material::KeyValues::parse(R"KV(
            // comments and case-insensitive lookup
            LightmappedGeneric
            {
                "$basetexture" "brick/wall001a"
                "$surfaceprop" "Concrete"
                Proxies
                {
                    AnimatedTexture
                    {
                        "animatedtexturevar" "$basetexture"
                    }
                }
                "quoted" "a \"quote\" and \\ slash"
            }
        )KV");
        require(material.shader_name() == "LightmappedGeneric", "shader name parse failed");
        require(material.base_texture() == "brick/wall001a", "$basetexture lookup failed");
        const auto* surface = material.find("$SURFACEPROP");
        require(surface && surface->value == "Concrete", "case-insensitive key lookup failed");
        const auto* nested = material.find("animatedtexturevar");
        require(nested && nested->value == "$basetexture", "nested KeyValues object parse failed");
        const auto* quoted = material.find("quoted");
        require(quoted && quoted->value == "a \"quote\" and \\ slash", "escaped strings were not decoded");
        const auto bom_material = libresource::material::KeyValues::parse("\xef\xbb\xbfShader { \"$basetexture\" \"wall\" }");
        require(bom_material.shader_name() == "Shader" && bom_material.base_texture() == "wall", "UTF-8 BOM was not skipped");
        bool malformed_rejected = false;
        try { (void)libresource::material::KeyValues::parse("shader { \"key\" }"); }
        catch (const std::runtime_error&) { malformed_rejected = true; }
        require(malformed_rejected, "malformed KeyValues was not rejected");
        std::cout << "Material KeyValues tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Material test failed: " << error.what() << '\n';
        return 1;
    }
}
