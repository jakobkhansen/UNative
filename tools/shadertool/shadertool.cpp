#include "shadertool.h"

#include "hlslcc.h"
#include "smolv.h"
#include <spirv_glsl.hpp>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>
#include <spirv-tools/libspirv.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

constexpr int kVersion = 3;
constexpr uint32_t kUnityInstancingCapacity = 1024;
constexpr int kGlVertexShader = 0x8B31;
constexpr int kGlFragmentShader = 0x8B30;

enum : uint32_t {
    OpName = 5,
    OpMemberName = 6,
    OpCapability = 17,
    OpTypeBool = 20,
    OpTypeInt = 21,
    OpTypeFloat = 22,
    OpTypeVector = 23,
    OpTypeMatrix = 24,
    OpTypeImage = 25,
    OpTypeSampler = 26,
    OpTypeSampledImage = 27,
    OpTypeArray = 28,
    OpTypeRuntimeArray = 29,
    OpTypeStruct = 30,
    OpTypePointer = 32,
    OpConstant = 43,
    OpSpecConstant = 50,
    OpVariable = 59,
    OpDecorate = 71,
    OpMemberDecorate = 72,
    OpKill = 252,
    OpTerminateInvocation = 4416,
    OpDemoteToHelperInvocation = 5380,

    DecorationSpecId = 1,
    DecorationBlock = 2,
    DecorationBufferBlock = 3,
    DecorationArrayStride = 6,
    DecorationMatrixStride = 7,
    DecorationBuiltIn = 11,
    DecorationLocation = 30,
    DecorationBinding = 33,
    DecorationDescriptorSet = 34,
    DecorationOffset = 35,
    DecorationComponent = 31,

    BuiltInLayer = 9,

    StorageInput = 1,
    StorageUniform = 2,
    StorageOutput = 3,
    StorageStorageBuffer = 12,

    DimBuffer = 5,
    CapabilityDrawParameters = 4427,
};

enum Kind : uint32_t {
    KindSampledImage = 0,
    KindUniformBuffer = 1,
    KindStorageBuffer = 2,
    KindStorageImage = 3,
    KindUniformTexelBuffer = 4,
    KindStorageTexelBuffer = 5,
    KindSampler = 6,
    KindImage = 7,
};

enum : uint32_t {
    ResultFragmentDiscards = 1,
    ResultVertexWritesLayer = 2,
    ResultFlexibleInstancing = 4,
};

enum : uint32_t {
    StageVertex = 0x04,
    StageFragment = 0x08,
};

struct Reflection : HLSLccReflection {
    std::string diagnostics;
    std::vector<std::pair<std::string, int>> inputs;

    void OnDiagnostics(const std::string& error, int, bool isError) override
    {
        if (!diagnostics.empty()) diagnostics += " | ";
        diagnostics += (isError ? "error: " : "warning: ") + error;
    }

    void OnInputBinding(const std::string& name, int bindIndex) override
    {
        for (const auto& input : inputs)
            if (input.first == name) return;
        inputs.emplace_back(name, bindIndex);
    }
};

struct Member {
    std::string path;
    uint32_t offset = 0, arrayStride = 0;
};

struct Resource {
    uint32_t set = 0, binding = 0;
    size_t bindingWord = 0, setWord = 0;
    Kind kind = KindSampledImage;
    std::string name;
    std::string sampler;
    uint32_t dim = 0, imageFlags = 0, count = 1;
    uint32_t blockSize = 0;
    std::vector<Member> members;
};

struct Varying {
    std::string name, type;
    uint32_t location = 0, component = 0;
};

struct Module {
    std::vector<uint32_t> words;
    std::vector<Resource> resources;
    std::vector<Varying> inputs, outputs;
    uint32_t outputMask = 0;
    bool discards = false;
    bool writesLayer = false;
    bool flexibleInstancing = false;
};

std::once_flag g_init;

std::string LiteralString(const std::vector<uint32_t>& w, size_t at, size_t end)
{
    std::string s;
    for (size_t i = at; i < end; ++i)
        for (int b = 0; b < 4; ++b) {
            char c = static_cast<char>((w[i] >> (8 * b)) & 0xFF);
            if (c == 0) return s;
            s += c;
        }
    return s;
}

struct Spirv {
    struct Type {
        uint32_t op;
        std::vector<uint32_t> operands;
    };
    struct Variable {
        uint32_t type, id, storage;
    };

    const std::vector<uint32_t>& w;
    std::map<uint32_t, std::string> names;
    std::map<std::pair<uint32_t, uint32_t>, std::string> memberNames;
    std::map<uint32_t, std::vector<std::pair<uint32_t, size_t>>> decorations;
    std::map<std::pair<uint32_t, uint32_t>, std::map<uint32_t, uint32_t>> memberDecorations;
    std::map<uint32_t, Type> types;
    std::map<uint32_t, uint32_t> constants;
    std::vector<Variable> variables;

    explicit Spirv(const std::vector<uint32_t>& words) : w(words) {}

    bool Decorated(uint32_t id, uint32_t which, size_t& at) const
    {
        auto it = decorations.find(id);
        if (it == decorations.end()) return false;
        for (const auto& d : it->second)
            if (d.first == which) {
                at = d.second;
                return true;
            }
        return false;
    }

    uint32_t Decoration(uint32_t id, uint32_t which) const
    {
        size_t at = 0;
        return Decorated(id, which, at) && at < w.size() ? w[at] : 0;
    }

    uint32_t MemberDecoration(uint32_t type, uint32_t member, uint32_t which) const
    {
        auto it = memberDecorations.find({type, member});
        if (it == memberDecorations.end()) return 0;
        auto d = it->second.find(which);
        return d == it->second.end() ? 0 : d->second;
    }

    const Type* Find(uint32_t id) const
    {
        auto it = types.find(id);
        return it == types.end() ? nullptr : &it->second;
    }

    std::string Describe(uint32_t id) const
    {
        const Type* t = Find(id);
        if (!t) return "?";
        switch (t->op) {
            case OpTypeBool: return "bool";
            case OpTypeFloat: return "f" + std::to_string(t->operands.empty() ? 32 : t->operands[0]);
            case OpTypeInt: return std::string(t->operands.size() > 1 && t->operands[1] ? "i" : "u") + std::to_string(t->operands.empty() ? 32 : t->operands[0]);
            case OpTypeVector: return t->operands.size() < 2 ? "?" : Describe(t->operands[0]) + "x" + std::to_string(t->operands[1]);
            case OpTypeMatrix: return t->operands.size() < 2 ? "?" : Describe(t->operands[0]) + "m" + std::to_string(t->operands[1]);
            case OpTypeArray: {
                if (t->operands.size() < 2) return "?";
                auto length = constants.find(t->operands[1]);
                return Describe(t->operands[0]) + "[" + (length == constants.end() ? std::string("?") : std::to_string(length->second)) + "]";
            }
            case OpTypeStruct: return "struct";
        }
        return "?";
    }

    uint32_t Size(uint32_t id, uint32_t matrixStride) const
    {
        const Type* t = Find(id);
        if (!t) return 0;
        switch (t->op) {
            case OpTypeBool: return 4;
            case OpTypeInt:
            case OpTypeFloat: return t->operands.empty() ? 4 : t->operands[0] / 8;
            case OpTypeVector: return t->operands.size() < 2 ? 0 : t->operands[1] * Size(t->operands[0], 0);
            case OpTypeMatrix: return t->operands.size() < 2 ? 0 : t->operands[1] * (matrixStride ? matrixStride : Size(t->operands[0], 0));
            case OpTypeArray: {
                if (t->operands.size() < 2) return 0;
                auto length = constants.find(t->operands[1]);
                uint32_t stride = Decoration(id, DecorationArrayStride);
                return (length == constants.end() ? 1 : length->second) * (stride ? stride : Size(t->operands[0], matrixStride));
            }
            case OpTypeStruct: {
                uint32_t size = 0;
                for (uint32_t i = 0; i < t->operands.size(); ++i) {
                    uint32_t end = MemberDecoration(id, i, DecorationOffset) + Size(t->operands[i], MemberDecoration(id, i, DecorationMatrixStride));
                    if (end > size) size = end;
                }
                return size;
            }
        }
        return 0;
    }

    void Members(uint32_t structId, const std::string& prefix, std::vector<Member>& out) const
    {
        const Type* t = Find(structId);
        if (!t || t->op != OpTypeStruct) return;
        for (uint32_t i = 0; i < t->operands.size(); ++i) {
            auto name = memberNames.find({structId, i});
            Member m;
            m.path = prefix + (name == memberNames.end() ? std::to_string(i) : name->second);
            m.offset = MemberDecoration(structId, i, DecorationOffset);
            uint32_t element = t->operands[i];
            const Type* mt = Find(element);
            if (mt && (mt->op == OpTypeArray || mt->op == OpTypeRuntimeArray) && !mt->operands.empty()) {
                m.arrayStride = Decoration(element, DecorationArrayStride);
                element = mt->operands[0];
            }
            out.push_back(m);
            const Type* et = Find(element);
            if (et && et->op == OpTypeStruct) Members(element, m.path + ".", out);
        }
    }
};

bool Analyze(Module& m, std::string& error)
{
    const std::vector<uint32_t>& w = m.words;
    if (w.size() < 5 || w[0] != 0x07230203) {
        error = "glslang produced no SPIR-V";
        return false;
    }

    Spirv s(w);
    for (size_t i = 5; i < w.size();) {
        const uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (count == 0 || i + count > w.size()) {
            error = "malformed SPIR-V";
            return false;
        }
        switch (op) {
            case OpName:
                s.names[w[i + 1]] = LiteralString(w, i + 2, i + count);
                break;
            case OpMemberName:
                if (count >= 4) s.memberNames[{w[i + 1], w[i + 2]}] = LiteralString(w, i + 3, i + count);
                break;
            case OpDecorate:
                if (count >= 3) s.decorations[w[i + 1]].emplace_back(w[i + 2], i + 3);
                break;
            case OpMemberDecorate:
                if (count >= 5) s.memberDecorations[{w[i + 1], w[i + 2]}][w[i + 3]] = w[i + 4];
                break;
            case OpTypeBool:
            case OpTypeInt:
            case OpTypeFloat:
            case OpTypeVector:
            case OpTypeMatrix:
            case OpTypeImage:
            case OpTypeSampler:
            case OpTypeSampledImage:
            case OpTypeArray:
            case OpTypeRuntimeArray:
            case OpTypeStruct:
            case OpTypePointer:
                s.types[w[i + 1]] = Spirv::Type{op, std::vector<uint32_t>(w.begin() + i + 2, w.begin() + i + count)};
                break;
            case OpConstant:
            case OpSpecConstant:
                if (count >= 4) s.constants[w[i + 2]] = w[i + 3];
                break;
            case OpVariable:
                if (count >= 4) s.variables.push_back({w[i + 1], w[i + 2], w[i + 3]});
                break;
            case OpKill:
            case OpTerminateInvocation:
            case OpDemoteToHelperInvocation:
                m.discards = true;
                break;
        }
        i += count;
    }

    for (const auto& d : s.decorations)
        for (const auto& one : d.second)
            if (one.first == DecorationBuiltIn && one.second < w.size() && w[one.second] == BuiltInLayer) m.writesLayer = true;
            else if (one.first == DecorationSpecId && one.second < w.size() && w[one.second] == 0 && s.constants.count(d.first))
                m.flexibleInstancing = true;

    for (const Spirv::Variable& v : s.variables) {
        size_t at = 0;
        if (v.storage == StorageInput || v.storage == StorageOutput) {
            if (!s.Decorated(v.id, DecorationLocation, at) || at >= w.size()) continue;
            Varying varying;
            varying.name = s.names[v.id];
            varying.location = w[at];
            varying.component = s.Decoration(v.id, DecorationComponent);
            const Spirv::Type* pointer = s.Find(v.type);
            varying.type = pointer && pointer->operands.size() >= 2 ? s.Describe(pointer->operands[1]) : "?";
            if (v.storage == StorageOutput) {
                if (varying.location < 32) m.outputMask |= 1u << varying.location;
                m.outputs.push_back(varying);
            } else {
                m.inputs.push_back(varying);
            }
            continue;
        }
        size_t setAt = 0, bindingAt = 0;
        if (!s.Decorated(v.id, DecorationDescriptorSet, setAt) || !s.Decorated(v.id, DecorationBinding, bindingAt)) continue;
        const Spirv::Type* pointer = s.Find(v.type);
        if (!pointer || pointer->op != OpTypePointer || pointer->operands.size() < 2) continue;

        Resource r;
        r.set = w[setAt];
        r.binding = w[bindingAt];
        r.bindingWord = bindingAt;
        r.setWord = setAt;
        uint32_t pointee = pointer->operands[1];
        for (;;) {
            const Spirv::Type* t = s.Find(pointee);
            if (!t) break;
            if (t->op == OpTypeArray) {
                auto length = s.constants.find(t->operands[1]);
                r.count *= length == s.constants.end() ? 1 : length->second;
                pointee = t->operands[0];
            } else if (t->op == OpTypeRuntimeArray) {
                r.count = 0;
                pointee = t->operands[0];
            } else {
                break;
            }
        }
        const Spirv::Type* ty = s.Find(pointee);
        if (!ty) continue;

        auto image = [&](uint32_t id) -> const Spirv::Type* {
            const Spirv::Type* it = s.Find(id);
            if (!it || it->op != OpTypeImage || it->operands.size() < 7) return nullptr;
            const std::vector<uint32_t>& o = it->operands;
            r.dim = o[1];
            r.imageFlags = (o[3] ? 1u : 0u) | (o[4] ? 2u : 0u) | (o[2] == 1 ? 4u : 0u);
            return it;
        };

        if (ty->op == OpTypeStruct) {
            size_t unused = 0;
            const bool block = s.Decorated(pointee, DecorationBlock, unused);
            const bool bufferBlock = s.Decorated(pointee, DecorationBufferBlock, unused);
            if (v.storage == StorageUniform && block) r.kind = KindUniformBuffer;
            else if ((v.storage == StorageUniform && bufferBlock) || v.storage == StorageStorageBuffer) r.kind = KindStorageBuffer;
            else continue;
            r.name = s.names[pointee];
            if (r.kind == KindUniformBuffer) {
                r.blockSize = s.Size(pointee, 0);
                s.Members(pointee, "", r.members);
            }
        } else if (ty->op == OpTypeSampledImage) {
            if (!image(ty->operands.empty() ? 0 : ty->operands[0])) continue;
            r.kind = r.dim == DimBuffer ? KindUniformTexelBuffer : KindSampledImage;
            r.name = s.names[v.id];
        } else if (ty->op == OpTypeImage) {
            const Spirv::Type* img = image(pointee);
            if (!img) continue;
            const bool storage = img->operands[5] == 2;
            r.kind = r.dim == DimBuffer ? (storage ? KindStorageTexelBuffer : KindUniformTexelBuffer) : (storage ? KindStorageImage : KindImage);
            r.name = s.names[v.id];
        } else if (ty->op == OpTypeSampler) {
            r.kind = KindSampler;
            r.name = s.names[v.id];
        } else {
            continue;
        }
        m.resources.push_back(r);
    }
    return true;
}
std::string FirstError(const std::string& log)
{
    size_t at = log.find("ERROR:");
    if (at == std::string::npos) return log;
    size_t end = log.find('\n', at);
    return log.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

bool Translate(const unsigned char* dxbc, int size, GLSLCrossDependencyData& dependencies, Reflection& reflection, std::string& glsl, int& shaderType, std::string& error)
{
    if (size < 32 || std::memcmp(dxbc, "DXBC", 4) != 0) {
        error = "not a DXBC container";
        return false;
    }
    uint32_t declared = 0;
    std::memcpy(&declared, dxbc + 24, 4);
    if (declared > static_cast<uint32_t>(size)) {
        error = "DXBC container is truncated";
        return false;
    }

    GLSLShader shader;
    HLSLccSamplerPrecisionInfo precisions;
    GlExtensions extensions = {};
    extensions.ARB_explicit_attrib_location = 1;
    extensions.ARB_explicit_uniform_location = 1;
    extensions.ARB_shading_language_420pack = 1;
    const unsigned flags = HLSLCC_FLAG_VULKAN_BINDINGS | HLSLCC_FLAG_UNIFORM_BUFFER_OBJECT | HLSLCC_FLAG_TRANSLATE_MATRICES;
    if (!TranslateHLSLFromMem(reinterpret_cast<const char*>(dxbc), flags, LANG_440, &extensions, &dependencies, precisions, reflection, &shader)) {
        error = "hlslcc: " + (reflection.diagnostics.empty() ? std::string("translation failed") : reflection.diagnostics);
        return false;
    }
    glsl = shader.sourceCode;
    shaderType = shader.shaderType;
    return true;
}

bool Compile(EShLanguage stage, const std::string& glsl, std::vector<uint32_t>& spirv, std::string& error, bool hlsl = false)
{
    const char* source = glsl.c_str();
    glslang::TShader shader(stage);
    shader.setStrings(&source, 1);
    shader.setPreamble("#extension GL_EXT_texture_shadow_lod : enable\n");
    shader.setEnvInput(hlsl ? glslang::EShSourceHlsl : glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
    if (hlsl) {
        shader.setEntryPoint("main");
        shader.setSourceEntryPoint("main");
        shader.setAutoMapBindings(true);
        shader.setAutoMapLocations(true);
    } else shader.setTextureSamplerTransformMode(EShTexSampTransUpgradeTextureRemoveSampler);
    const EShMessages messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules | (hlsl ? EShMsgReadHlsl : 0));
    if (!shader.parse(GetDefaultResources(), 100, false, messages)) {
        error = "glslang: " + FirstError(shader.getInfoLog());
        return false;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages) || (hlsl && !program.mapIO())) {
        error = "glslang link: " + FirstError(program.getInfoLog());
        return false;
    }
    glslang::SpvOptions options;
    options.disableOptimizer = false;
    spv::SpvBuildLogger logger;
    glslang::GlslangToSpv(*program.getIntermediate(stage), spirv, &logger, &options);

    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
    std::string invalid;
    tools.SetMessageConsumer([&](spv_message_level_t, const char*, const spv_position_t&, const char* message) {
        if (invalid.empty()) invalid = message;
    });
    if (!hlsl && !tools.Validate(spirv)) {
        error = "invalid SPIR-V: " + invalid;
        return false;
    }
    return true;
}

bool IsIdentifier(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

size_t Identifier(const std::string& s, size_t at, std::string& out)
{
    while (at < s.size() && s[at] == ' ') ++at;
    size_t end = at;
    while (end < s.size() && IsIdentifier(s[end])) ++end;
    out = s.substr(at, end - at);
    while (end < s.size() && s[end] == ' ') ++end;
    return end;
}

bool IsCombinedSuffix(const std::string& s)
{
    static const char* const suffixes[] = {
        "1D", "1DArray", "2D", "2DArray", "2DMS", "2DMSArray", "3D", "Cube", "CubeArray", "Buffer", "2DRect",
        "1DShadow", "1DArrayShadow", "2DShadow", "2DArrayShadow", "CubeShadow", "CubeArrayShadow", "2DRectShadow",
    };
    for (const char* suffix : suffixes)
        if (s == suffix) return true;
    return false;
}

void CombineSamplers(std::string& glsl, const std::map<std::string, std::string>* aliases = nullptr)
{
    std::map<std::string, std::string> combined;
    for (size_t at = glsl.find("sampler"); at != std::string::npos; at = glsl.find("sampler", at + 1)) {
        size_t start = at;
        if (start > 0 && (glsl[start - 1] == 'i' || glsl[start - 1] == 'u')) --start;
        if (start > 0 && IsIdentifier(glsl[start - 1])) continue;
        size_t typeEnd = at + 7;
        while (typeEnd < glsl.size() && IsIdentifier(glsl[typeEnd])) ++typeEnd;
        if (!IsCombinedSuffix(glsl.substr(at + 7, typeEnd - at - 7))) continue;
        size_t p = typeEnd;
        while (p < glsl.size() && glsl[p] == ' ') ++p;
        if (p >= glsl.size() || glsl[p] != '(') continue;
        std::string name, sampler;
        p = Identifier(glsl, p + 1, name);
        if (name.empty() || p >= glsl.size() || glsl[p] != ',') continue;
        p = Identifier(glsl, p + 1, sampler);
        if (sampler.empty() || p >= glsl.size() || glsl[p] != ')') continue;
        combined.emplace(name, glsl.substr(start, typeEnd - start));
        const auto alias = aliases ? aliases->find(name + "," + sampler) : std::map<std::string, std::string>::const_iterator{};
        glsl.replace(start, p + 1 - start, aliases && alias != aliases->end() ? alias->second : name);
        at = start;
    }
    for (const auto& entry : combined) {
        std::string texture = entry.second;
        texture.replace(texture.find("sampler"), 7, "texture");
        const size_t shadow = texture.rfind("Shadow");
        if (shadow != std::string::npos && shadow + 6 == texture.size()) texture.erase(shadow);
        const std::string declared = " " + texture + " " + entry.first + ";";
        const size_t at = glsl.find(declared);
        if (at != std::string::npos) glsl.replace(at, declared.size(), " " + entry.second + " " + entry.first + ";");
    }
}
bool FlipY(std::string& glsl)
{
    const size_t at = glsl.rfind("void main()");
    if (at == std::string::npos) return false;
    glsl.replace(at, 11, "void hlslcc_main()");
    glsl += "void main()\n{\n    hlslcc_main();\n    gl_Position.y = -gl_Position.y;\n}\n";
    return true;
}

struct Writer {
    std::vector<unsigned char> b;

    void u32(uint32_t v)
    {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xFF));
    }

    void bytes(const void* p, size_t n)
    {
        u32(static_cast<uint32_t>(n));
        const unsigned char* c = static_cast<const unsigned char*>(p);
        b.insert(b.end(), c, c + n);
    }

    void str(const std::string& s) { bytes(s.data(), s.size()); }
};

int Emit(const std::vector<unsigned char>& data, unsigned char** out, int* outSize, int code)
{
    *out = static_cast<unsigned char*>(std::malloc(data.empty() ? 1 : data.size()));
    if (!*out) {
        *outSize = 0;
        return 2;
    }
    if (!data.empty()) std::memcpy(*out, data.data(), data.size());
    *outSize = static_cast<int>(data.size());
    return code;
}

int Fail(const std::string& message, unsigned char** out, int* outSize)
{
    return Emit(std::vector<unsigned char>(message.begin(), message.end()), out, outSize, 1);
}

void Dump(const std::string& vsGlsl, const std::string& fsGlsl, const std::string& message)
{
    const char* dir = std::getenv("SHADERTOOL_DUMP");
    if (!dir || !*dir) return;
    static std::atomic<int> next{0};
    const std::string base = std::string(dir) + "/failed-" + std::to_string(next++);
    for (const auto& file : {std::make_pair(base + ".vert", &vsGlsl), std::make_pair(base + ".frag", &fsGlsl), std::make_pair(base + ".txt", &message)}) {
        if (FILE* f = std::fopen(file.first.c_str(), "wb")) {
            std::fwrite(file.second->data(), 1, file.second->size(), f);
            std::fclose(f);
        }
    }
}

struct UniformLayout {
    uint32_t size, alignment;
};

UniformLayout Std140(spirv_cross::CompilerGLSL& compiler, uint32_t id)
{
    const auto& type = compiler.get_type(id);
    auto round = [](uint32_t size, uint32_t alignment) { return (size + alignment - 1) / alignment * alignment; };
    if (!type.array.empty()) {
        auto element = Std140(compiler, type.parent_type);
        uint32_t alignment = std::max(16u, element.alignment);
        uint32_t stride = round(element.size, alignment);
        compiler.set_decoration(id, spv::DecorationArrayStride, stride);
        uint32_t count = type.array.back();
        if (!type.array_size_literal.back()) count = compiler.get_constant(count).scalar();
        return {stride * count, alignment};
    }
    if (type.basetype == spirv_cross::SPIRType::Struct) {
        uint32_t offset = 0, alignment = 16;
        for (uint32_t i = 0; i < type.member_types.size(); i++) {
            const auto member = Std140(compiler, type.member_types[i]);
            offset = round(offset, member.alignment);
            compiler.set_member_decoration(id, i, spv::DecorationOffset, offset);
            const auto& memberType = compiler.get_type(type.member_types[i]);
            if (memberType.columns > 1) compiler.set_member_decoration(id, i, spv::DecorationMatrixStride, 16);
            offset += member.size;
            alignment = std::max(alignment, member.alignment);
        }
        return {round(offset, alignment), alignment};
    }
    uint32_t scalar = std::max(4u, type.width / 8);
    if (type.columns > 1) return {16u * type.columns, 16};
    return {scalar * type.vecsize, scalar * (type.vecsize == 3 ? 4u : type.vecsize)};
}

using ImageNames = std::map<std::string, std::pair<std::string, std::string>>;

struct HlslNames {
    ImageNames images;
    std::map<std::string, std::string> uniforms;
    std::map<std::string, std::map<std::string, std::string>> members;
};

std::string IdentifierBytes(const std::string& name)
{
    static const char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(name.size() * 2);
    for (unsigned char c : name) {
        result += hex[c >> 4];
        result += hex[c & 15];
    }
    return result;
}

void NameUniformMembers(spirv_cross::CompilerGLSL& compiler, uint32_t id,
    const std::string& aliasPrefix, const std::string& originalPrefix,
    std::map<std::pair<uint32_t, uint32_t>, std::string>& originals,
    std::map<std::string, std::string>& paths)
{
    const auto& type = compiler.get_type(id);
    if (!type.array.empty()) {
        NameUniformMembers(compiler, type.parent_type, aliasPrefix, originalPrefix, originals, paths);
        return;
    }
    if (type.basetype != spirv_cross::SPIRType::Struct) return;
    for (uint32_t i = 0; i < type.member_types.size(); i++) {
        auto key = std::make_pair(id, i);
        auto found = originals.find(key);
        const auto original = found == originals.end() ? compiler.get_member_name(id, i) : found->second;
        originals[key] = original;
        const auto alias = "un_member_" + std::to_string(i) + "_" + IdentifierBytes(original);
        const auto path = aliasPrefix + alias;
        const auto originalPath = originalPrefix + original;
        paths[path] = originalPath;
        compiler.set_member_name(id, i, alias);
        NameUniformMembers(compiler, type.member_types[i], path + ".", originalPath + ".", originals, paths);
    }
}

bool LowerHlsl(EShLanguage stage, const unsigned char* source, int size, std::string& glsl, std::string& error, HlslNames& names)
{
    std::vector<uint32_t> words;
    if (!Compile(stage, std::string(reinterpret_cast<const char*>(source), size), words, error, true)) return false;
    try {
        spirv_cross::CompilerGLSL compiler(std::move(words));
        const auto resources = compiler.get_shader_resources();
        std::map<std::pair<uint32_t, uint32_t>, std::string> originalMembers;
        uint32_t uniformIndex = 0;
        for (const auto& buffer : resources.uniform_buffers) {
            Std140(compiler, buffer.base_type_id);
            const auto original = compiler.get_name(buffer.base_type_id);
            const auto alias = "un_uniform_" + std::to_string(uniformIndex++) + "_" + IdentifierBytes(original);
            names.uniforms[alias] = original;
            NameUniformMembers(compiler, buffer.base_type_id, "", "", originalMembers, names.members[alias]);
            compiler.set_name(buffer.base_type_id, alias);
        }
        compiler.build_dummy_sampler_for_combined_images();
        compiler.build_combined_image_samplers();
        uint32_t binding = 1024;
        std::map<std::string, std::string> aliases;
        for (const auto& sampler : compiler.get_combined_image_samplers()) {
            const auto image = compiler.get_name(sampler.image_id);
            const auto state = compiler.get_name(sampler.sampler_id);
            const auto name = "un_combined_" + std::to_string(binding) + "_" +
                IdentifierBytes(image) + "_" + IdentifierBytes(state);
            aliases[image + "," + state] = name;
            names.images[name] = {image, state};
            compiler.set_name(sampler.combined_id, name);
            compiler.set_decoration(sampler.combined_id, spv::DecorationDescriptorSet, stage == EShLangVertex ? 0 : 1);
            compiler.set_decoration(sampler.combined_id, spv::DecorationBinding, binding++);
        }
        auto options = compiler.get_common_options();
        options.version = 450;
        options.es = false;
        options.vulkan_semantics = true;
        options.vertex.flip_vert_y = stage == EShLangVertex;
        compiler.set_common_options(options);
        glsl = compiler.compile();
        CombineSamplers(glsl, &aliases);
        return true;
    } catch (const spirv_cross::CompilerError& e) {
        error = std::string("SPIRV-Cross: ") + e.what();
        return false;
    }
}

}  // namespace

extern "C" SHADERTOOL_API int shadertool_version(void)
{
    return kVersion;
}

extern "C" SHADERTOOL_API void shadertool_free(unsigned char* p)
{
    std::free(p);
}

// Result record, little-endian; bytes/str are a u32 length and the data:
//
//   u32   magic "STR1"
//   u32   flags (1 = fragment discards, 2 = vertex writes gl_Layer, 4 = flexible instancing)
//   u32   fragment output mask, one bit per render target written
//   bytes vertex program, SMOL-V
//   bytes fragment program, SMOL-V
//   u32   vertex inputs, then each: u32 location, str name ("in_TEXCOORD0")
//   u32   resources, then each: u32 stages (4 vertex, 8 fragment), u32 kind,
//         u32 set, u32 binding, u32 image dim, u32 image flags (1 arrayed,
//         2 multisampled, 4 depth), u32 array size, str name, str sampler, u32 block
//         size, then for the vertex and the fragment stage: u32 members, then
//         each: str path ("a.b" inside structs), u32 offset, u32 array stride
//   str   HLSLcc diagnostics
static int CompilePair(
    const unsigned char* vs, int vsSize,
    const unsigned char* fs, int fsSize,
    unsigned char** out, int* outSize, bool metal)
{
    if (!out || !outSize) return 2;
    std::call_once(g_init, [] { glslang::InitializeProcess(); });

    GLSLCrossDependencyData dependencies;
    Reflection vsReflection, fsReflection;
    std::string vsGlsl, fsGlsl, error;
    HlslNames sourceNames[2];
    int vsType = 0, fsType = 0;
    if (metal) {
        if (!LowerHlsl(EShLangVertex, vs, vsSize, vsGlsl, error, sourceNames[0])) {
            Dump(std::string(reinterpret_cast<const char*>(vs), vsSize), std::string(reinterpret_cast<const char*>(fs), fsSize), error);
            return Fail("vertex: " + error, out, outSize);
        }
        if (!LowerHlsl(EShLangFragment, fs, fsSize, fsGlsl, error, sourceNames[1])) {
            Dump(std::string(reinterpret_cast<const char*>(vs), vsSize), std::string(reinterpret_cast<const char*>(fs), fsSize), error);
            return Fail("fragment: " + error, out, outSize);
        }
    } else {
        if (!Translate(fs, fsSize, dependencies, fsReflection, fsGlsl, fsType, error)) return Fail("fragment: " + error, out, outSize);
        if (fsType != kGlFragmentShader) return Fail("fragment: not a fragment program", out, outSize);
        if (!Translate(vs, vsSize, dependencies, vsReflection, vsGlsl, vsType, error)) return Fail("vertex: " + error, out, outSize);
        if (vsType != kGlVertexShader) return Fail("vertex: not a vertex program", out, outSize);
        if (!FlipY(vsGlsl)) return Fail("vertex: no main() to wrap", out, outSize);
        CombineSamplers(vsGlsl);
        CombineSamplers(fsGlsl);
    }

    Module vertex, fragment;
    if (!Compile(EShLangVertex, vsGlsl, vertex.words, error)) {
        Dump(vsGlsl, fsGlsl, "vertex: " + error);
        return Fail("vertex: " + error, out, outSize);
    }
    if (!Compile(EShLangFragment, fsGlsl, fragment.words, error)) {
        Dump(vsGlsl, fsGlsl, "fragment: " + error);
        return Fail("fragment: " + error, out, outSize);
    }
    if (!Analyze(vertex, error)) return Fail("vertex: " + error, out, outSize);
    if (!Analyze(fragment, error)) return Fail("fragment: " + error, out, outSize);
    if (metal) {
        for (const Module* module : {&vertex, &fragment})
            for (size_t at = 5; at < module->words.size(); at += module->words[at] >> 16)
                if ((module->words[at] & 0xffff) == OpCapability && module->words[at + 1] == CapabilityDrawParameters)
                    return Fail("shader requires DrawParameters, which the Unity Vulkan device does not enable", out, outSize);
        for (const Varying& input : vertex.inputs) vsReflection.inputs.emplace_back(input.name, input.location);
        for (Module* m : {&vertex, &fragment}) {
            for (Resource& resource : m->resources) {
                const auto& names = sourceNames[m == &vertex ? 0 : 1];
                auto original = names.images.find(resource.name);
                if (original != names.images.end()) {
                    resource.name = original->second.first;
                    resource.sampler = original->second.second;
                }
                auto uniform = names.uniforms.find(resource.name);
                if (uniform != names.uniforms.end()) {
                    const auto& paths = names.members.at(resource.name);
                    for (auto& member : resource.members) {
                        auto path = paths.find(member.path);
                        if (path == paths.end()) return Fail("uniform member name was lost: " + member.path, out, outSize);
                        member.path = path->second;
                    }
                    resource.name = uniform->second;
                }
                if (resource.name.compare(0, 6, "block_") == 0) {
                    resource.name.erase(0, 6);
                    const std::string prefix = resource.name + ".";
                    resource.members.erase(std::remove_if(resource.members.begin(), resource.members.end(),
                        [&](const Member& member) { return member.path == resource.name; }), resource.members.end());
                    for (auto& member : resource.members)
                        if (member.path.compare(0, prefix.size(), prefix) == 0) member.path.erase(0, prefix.size());
                }
            }
        }
    }

    for (const Varying& in : fragment.inputs) {
        const Varying* match = nullptr;
        for (const Varying& o : vertex.outputs)
            if (metal ? o.location == in.location : o.name == in.name) match = &o;
        if (!match) {
            error = "fragment reads " + in.name + ", which the vertex program does not write";
            Dump(vsGlsl, fsGlsl, error);
            return Fail(error, out, outSize);
        }
        if (match->location != in.location || match->component != in.component || match->type != in.type)
            return Fail("varying " + in.name + " is " + match->type + " at " + std::to_string(match->location) + "." + std::to_string(match->component) +
                " in the vertex program and " + in.type + " at " + std::to_string(in.location) + "." + std::to_string(in.component) + " in the fragment program", out, outSize);
    }

    std::map<std::tuple<uint32_t, std::string, std::string>, uint32_t> slots;
    uint32_t nextBinding[2] = {};
    for (Module* module : {&vertex, &fragment}) {
        for (Resource& resource : module->resources) {
            const uint32_t set = resource.kind == KindUniformBuffer ? 1 : 0;
            const auto key = std::make_tuple(static_cast<uint32_t>(resource.kind), resource.name, resource.sampler);
            auto found = slots.find(key);
            if (found == slots.end()) found = slots.emplace(key, nextBinding[set]++).first;
            resource.set = set;
            resource.binding = found->second;
            module->words[resource.setWord] = set;
            module->words[resource.bindingWord] = resource.binding;
        }
    }

    struct Merged {
        Resource resource;
        uint32_t stages = 0, blockSize = 0;
        std::vector<Member> members[2];
    };
    std::map<std::pair<uint32_t, uint32_t>, Merged> merged;
    for (Module* m : {&vertex, &fragment}) {
        const uint32_t stage = m == &vertex ? StageVertex : StageFragment;
        for (Resource& r : m->resources) {
            const uint32_t binding = r.binding;
            Merged& slot = merged[{r.set, binding}];
            if (slot.stages && (slot.resource.kind != r.kind || slot.resource.name != r.name))
                return Fail("set " + std::to_string(r.set) + " binding " + std::to_string(binding) + " is '" + slot.resource.name + "' in one stage and '" + r.name + "' in the other", out, outSize);
            if (slot.stages && r.kind == KindUniformBuffer) {
                if (slot.resource.blockSize != r.blockSize || slot.resource.members.size() != r.members.size())
                    return Fail("shared constant buffer has different stage layouts: " + r.name, out, outSize);
                for (size_t i = 0; i < r.members.size(); i++)
                    if (slot.resource.members[i].path != r.members[i].path ||
                        slot.resource.members[i].offset != r.members[i].offset ||
                        slot.resource.members[i].arrayStride != r.members[i].arrayStride)
                        return Fail("shared constant buffer member layout differs: " + r.name + "." + r.members[i].path, out, outSize);
            }
            slot.resource = r;
            slot.stages |= stage;
            slot.blockSize = std::max(slot.blockSize, r.blockSize);
            slot.members[stage == StageVertex ? 0 : 1] = r.members;
        }
    }

    for (Module* module : {&vertex, &fragment}) {
        if (module->flexibleInstancing) {
            std::set<uint32_t> arraySizes;
            for (size_t at = 5; at < module->words.size(); at += module->words[at] >> 16)
                if ((module->words[at] & 0xffff) == OpDecorate &&
                    module->words[at + 2] == DecorationSpecId && module->words[at + 3] == 0)
                    arraySizes.insert(module->words[at + 1]);
            for (size_t at = 5; at < module->words.size(); at += module->words[at] >> 16)
                if ((module->words[at] & 0xffff) == OpSpecConstant && arraySizes.count(module->words[at + 2]))
                    module->words[at + 3] = kUnityInstancingCapacity;
        }
        spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_1);
        validator.SetMessageConsumer([&](spv_message_level_t, const char*, const spv_position_t&, const char* message) {
            error = message;
        });
        if (!validator.Validate(module->words)) return Fail("final shader validation: " + error, out, outSize);
    }
    smolv::ByteArray vsSmolv, fsSmolv;
    if (!smolv::Encode(vertex.words.data(), vertex.words.size() * 4, vsSmolv, 0)) return Fail("vertex: SMOL-V encoding failed", out, outSize);
    if (!smolv::Encode(fragment.words.data(), fragment.words.size() * 4, fsSmolv, 0)) return Fail("fragment: SMOL-V encoding failed", out, outSize);

    Writer w;
    w.u32(0x31525453);
    w.u32((fragment.discards ? ResultFragmentDiscards : 0u) | (vertex.writesLayer ? ResultVertexWritesLayer : 0u) |
        ((vertex.flexibleInstancing || fragment.flexibleInstancing) ? ResultFlexibleInstancing : 0u));
    w.u32(fragment.outputMask);
    w.bytes(vsSmolv.data(), vsSmolv.size());
    w.bytes(fsSmolv.data(), fsSmolv.size());
    w.u32(static_cast<uint32_t>(vsReflection.inputs.size()));
    for (const auto& input : vsReflection.inputs) {
        w.u32(static_cast<uint32_t>(input.second));
        w.str(input.first);
    }
    w.u32(static_cast<uint32_t>(merged.size()));
    for (const auto& entry : merged) {
        const Resource& r = entry.second.resource;
        w.u32(entry.second.stages);
        w.u32(r.kind);
        w.u32(r.set);
        w.u32(r.binding);
        w.u32(r.dim);
        w.u32(r.imageFlags);
        w.u32(r.count);
        w.str(r.name);
        w.str(r.sampler);
        w.u32(entry.second.blockSize);
        for (const std::vector<Member>& members : entry.second.members) {
            w.u32(static_cast<uint32_t>(members.size()));
            for (const Member& member : members) {
                w.str(member.path);
                w.u32(member.offset);
                w.u32(member.arrayStride);
            }
        }
    }
    std::string diagnostics = vsReflection.diagnostics;
    if (!fsReflection.diagnostics.empty()) diagnostics += (diagnostics.empty() ? "" : " | ") + fsReflection.diagnostics;
    w.str(diagnostics);
    return Emit(w.b, out, outSize, 0);
}

extern "C" SHADERTOOL_API int shadertool_compile(
    const unsigned char* vs, int vsSize, const unsigned char* fs, int fsSize,
    unsigned char** out, int* outSize)
{
    return CompilePair(vs, vsSize, fs, fsSize, out, outSize, false);
}

extern "C" SHADERTOOL_API int shadertool_compile_hlsl(
    const unsigned char* vs, int vsSize, const unsigned char* fs, int fsSize,
    unsigned char** out, int* outSize)
{
    return CompilePair(vs, vsSize, fs, fsSize, out, outSize, true);
}
