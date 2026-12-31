#version 460

#if !REMASTER_DEPTH
layout(std140, set = 1, binding = 6) uniform ObjectData { uvec4 objectData[16]; };
layout(std140, set = 1, binding = 7) uniform Material { vec4 material[32]; };
layout(location = 0) in vec3 colour;
layout(location = 1) flat in vec4 normalCode;

layout(location = 0) out vec4 emission;
layout(location = 1) out vec4 albedo;
layout(location = 2) out vec4 normal;
layout(location = 3) out vec4 objectId;
layout(location = 4) out vec4 extra;
#endif

void main() {
#if !REMASTER_DEPTH
    uint id = objectData[5].y;
    float flags = float(uint(material[23].z) * 4u) + normalCode.w;
    // Opaque geometry. The deferred passes apply sun, shadow, sky light and fog.
    emission = vec4(0., 0., 0., 1.);
    albedo = vec4(colour, flags / 255.);
    normal = vec4(normalCode.xyz / 255., 1.);
    objectId = vec4(0., 0., float(id >> 8u), float(id & 255u)) / 255.;
    extra = vec4(0., 0., 0., 1.);
#endif
}
