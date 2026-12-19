#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>
#include <spirv-tools/libspirv.hpp>

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
    if (argc != 5 || (std::string(argv[1]) != "vert" && std::string(argv[1]) != "frag")) {
        std::cerr << "usage: shaderprobe <vert|frag> <entry> <input.hlsl> <output.spv>\n";
        return 2;
    }
    std::ifstream input(argv[3], std::ios::binary);
    if (!input) {
        std::cerr << "cannot open input\n";
        return 1;
    }
    std::string code((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    glslang::InitializeProcess();
    EShLanguage stage = std::string(argv[1]) == "vert" ? EShLangVertex : EShLangFragment;
    glslang::TShader shader(stage);
    const char* text = code.c_str();
    shader.setStrings(&text, 1);
    shader.setEntryPoint(argv[2]);
    shader.setSourceEntryPoint(argv[2]);
    shader.setEnvInput(glslang::EShSourceHlsl, stage, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
    shader.setAutoMapBindings(true);
    shader.setAutoMapLocations(true);
    auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules | EShMsgReadHlsl);
    if (!shader.parse(GetDefaultResources(), 100, false, messages)) {
        std::cerr << shader.getInfoLog();
        return 1;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages) || !program.mapIO()) {
        std::cerr << program.getInfoLog();
        return 1;
    }
    std::vector<unsigned> words;
    glslang::SpvOptions options;
    options.disableOptimizer = false;
    spv::SpvBuildLogger logger;
    glslang::GlslangToSpv(*program.getIntermediate(stage), words, &logger, &options);
    spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_1);
    validator.SetMessageConsumer([](spv_message_level_t, const char*, const spv_position_t&, const char* message) {
        std::cerr << message << '\n';
    });
    if (!validator.Validate(words)) return 1;
    std::ofstream output(argv[4], std::ios::binary);
    output.write(reinterpret_cast<const char*>(words.data()), words.size() * sizeof(unsigned));
    if (!output) {
        std::cerr << "cannot write output\n";
        return 1;
    }
    std::cout << "compiled and validated " << words.size() * sizeof(unsigned) << " bytes\n";
    return 0;
}
