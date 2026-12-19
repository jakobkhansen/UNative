#include "shadertool.h"
#include "smolv.h"
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

int main()
{
    const char* vertex = R"(
[[vk::constant_id(0)]] const int UNITY_RUNTIME_INSTANCING_ARRAY_SIZE = 2;
struct Instance { float4 offset; };
[[vk::binding(0, 0)]] cbuffer block_UnityInstancing_Test {
    Instance values[UNITY_RUNTIME_INSTANCING_ARRAY_SIZE];
};
float4 main(float4 position : POSITION0, uint id : SV_InstanceID) : SV_Position {
    return position + values[id].offset;
})";
    const char* fragment = R"(
float4 main() : SV_Target0 { return float4(1, 1, 1, 1); }
)";
    unsigned char* result = nullptr;
    int size = 0;
    int status = shadertool_compile_hlsl(
        reinterpret_cast<const unsigned char*>(vertex), static_cast<int>(std::strlen(vertex)),
        reinterpret_cast<const unsigned char*>(fragment), static_cast<int>(std::strlen(fragment)),
        &result, &size);
    if (status != 0) {
        if (result) std::cerr.write(reinterpret_cast<const char*>(result), size);
        shadertool_free(result);
        return 1;
    }
    if (size < 16) { shadertool_free(result); return 1; }
    uint32_t length = 0;
    std::memcpy(&length, result + 12, sizeof(length));
    if (length > static_cast<uint32_t>(size - 16)) { shadertool_free(result); return 1; }
    size_t decodedSize = smolv::GetDecodedBufferSize(result + 16, length);
    std::vector<uint32_t> words(decodedSize / sizeof(uint32_t));
    bool decoded = decodedSize > 0 && smolv::Decode(result + 16, length, words.data(), decodedSize);
    shadertool_free(result);
    if (!decoded) return 1;
    uint32_t constant = 0, fallback = 0;
    for (size_t at = 5; at < words.size(); at += words[at] >> 16)
        if ((words[at] & 0xffff) == 71 && words[at + 2] == 1 && words[at + 3] == 0)
            constant = words[at + 1];
    for (size_t at = 5; at < words.size(); at += words[at] >> 16)
        if ((words[at] & 0xffff) == 50 && words[at + 2] == constant)
            fallback = words[at + 3];
    if (!constant || fallback != 1024) {
        std::cerr << "instancing fallback is " << fallback << ", expected 1024\n";
        return 1;
    }
    std::cout << "Encoded instancing fallback is 1024\n";
    return 0;
}
