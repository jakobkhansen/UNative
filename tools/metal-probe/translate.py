import argparse
import concurrent.futures
import json
from pathlib import Path
import re
import subprocess
import struct
import time


class Unsupported(ValueError):
    pass


def closing(text, start, opener="(", closer=")"):
    depth = 0
    for index in range(start, len(text)):
        if text[index] == opener:
            depth += 1
        elif text[index] == closer:
            depth -= 1
            if depth == 0:
                return index
    raise Unsupported("unbalanced " + opener)


def split_arguments(text, template_types=True):
    result, start, stack = [], 0, []
    pairs = {")": "(", "]": "[", "}": "{", ">": "<"}
    for index, char in enumerate(text):
        if char in "([{" or char == "<" and template_types:
            stack.append(char)
        elif char in ")]}>" and stack and stack[-1] == pairs[char]:
            stack.pop()
        elif char == "," and not stack:
            result.append(text[start:index].strip())
            start = index + 1
    if text[start:].strip():
        result.append(text[start:].strip())
    return result


def rewrite_calls(text, pattern, replacement):
    while match := re.search(pattern, text):
        start = text.index("(", match.start())
        end = closing(text, start)
        args = split_arguments(text[start + 1:end], template_types=False)
        value = replacement(match, args)
        text = text[:match.start()] + value + text[end + 1:]
    return text


def templates(text):
    while match := re.search(r"template\s*<([^>]+)>\s*([^{}]+)\{", text):
        begin = text.index("{", match.start())
        end = closing(text, begin, "{", "}")
        body = text[match.end() - 1:end + 1]
        signature = match[2]
        parameter = re.fullmatch(r"\s*(typename|int)\s+(\w+)\s*", match[1])
        if not parameter:
            raise Unsupported("unsupported template parameter")
        generated = []
        for width in range(1, 5):
            declaration = signature + body
            if parameter[1] == "typename":
                declaration = re.sub(
                    r"\b" + parameter[2] + r"\b",
                    "uint" + (str(width) if width > 1 else ""),
                    declaration,
                )
            else:
                declaration = re.sub(
                    r"vec\s*<\s*(\w+)\s*,\s*" + parameter[2] + r"\s*>",
                    lambda m: m[1] + (str(width) if width > 1 else ""),
                    declaration,
                )
                declaration = re.sub(r"\b" + parameter[2] + r"\b", str(width), declaration)
            generated.append(declaration)
        if end + 1 < len(text) and text[end + 1] == ";":
            end += 1
        text = text[:match.start()] + "\n".join(generated) + text[end + 1:]
    return text


def semantic(attribute, field):
    if match := re.search(r"\buser\((\w+)\)", attribute):
        return match[1]
    if re.search(r"\battribute\(\d+\)", attribute):
        return field
    if re.search(r"\bcolor\(", attribute):
        match = re.search(r"(\d+)\)?\s*$", attribute)
        if not match:
            raise Unsupported("unknown color attachment")
        return "SV_Target" + match[1]
    for name, result in (
        ("position", "SV_Position"),
        ("depth", "SV_Depth"),
        ("front_facing", "SV_IsFrontFace"),
        ("render_target_array_index", "SV_RenderTargetArrayIndex"),
    ):
        if re.search(r"\b" + name + r"\b", attribute):
            return result
    raise Unsupported("unknown stage attribute: " + attribute)


def translate(source):
    entry = re.search(r"\b(vertex|fragment)\s+(\w+)\s+(\w+)\s*\(", source)
    if not entry:
        raise Unsupported("no vertex or fragment entry")
    stage = "vert" if entry[1] == "vertex" else "frag"
    signature_end = closing(source, source.index("(", entry.start()))
    parameters = split_arguments(source[source.index("(", entry.start()) + 1:signature_end])
    prefix, body = source[:entry.start()], source[signature_end + 1:]
    declarations, arguments, assignments, resources, notes = [], [], [], [], []
    if re.search(r"\b(?:float|half)[234]x[234]\b", source):
        raise Unsupported("native Metal matrix types need a matrix-layout lowering pass")
    if re.search(r"\bhalf[234]?\b", source):
        notes.append("half-precision-promoted")
    input_type = None
    builtin_inputs = {}
    next_location = max([int(n) for n in re.findall(r"\battribute\((\d+)\)", source)], default=-1) + 1
    textures = {}
    compare_samplers = set(re.findall(r"\.sample_compare\(\s*(\w+)", source))
    inline_samplers = {}

    for parameter in parameters:
        if match := re.fullmatch(
            r"(?:const\s+)?(constant|device)\s+(\w+)\s*([&*])\s*(\w+)\s*"
            r"\[\[\s*buffer\((\d+)\)\s*\]\]", parameter
        ):
            space, kind, pointer, name, slot = match.groups()
            slot = int(slot)
            if space == "device":
                declarations.append(f"[[vk::binding({384 + slot}, 0)]] StructuredBuffer<{kind}> {name};")
                notes.append("storage-buffer")
            elif pointer == "*":
                wrapper = re.search(
                    r"\bstruct\s+" + re.escape(name) + r"_Type\s*\{\s*"
                    + re.escape(kind) + r"\s+\w+\s*\[(\d+)\]\s*;\s*\};", prefix
                )
                if not wrapper:
                    raise Unsupported("constant pointer has no bounded array wrapper")
                declarations.append(f"[[vk::binding({slot}, 0)]] cbuffer block_{name} {{ {kind} {name}[{wrapper[1]}]; }};")
                notes.append("constant-pointer-array-bound")
            else:
                declarations.append(f"[[vk::binding({slot}, 0)]] cbuffer block_{name} {{ {kind} {name}; }};")
            resources.append({"kind": space, "name": name, "slot": slot})
        elif match := re.fullmatch(
            r"(texture2d_array|texture2d|texture3d|texturecube|depth2d|depthcube)"
            r"\s*<\s*(\w+)(?:,\s*access::\w+\s*)?>\s+(\w+)\s*"
            r"\[\[\s*texture\((\d+)\)\s*\]\]", parameter
        ):
            kind, scalar, name, slot = match.groups()
            dims = {
                "texture2d": "Texture2D", "texture3d": "Texture3D", "texturecube": "TextureCube",
                "texture2d_array": "Texture2DArray", "depth2d": "Texture2D", "depthcube": "TextureCube",
            }
            value = scalar if kind.startswith("depth") else scalar + "4"
            declarations.append(f"[[vk::binding({128 + int(slot)}, 0)]] {dims[kind]}<{value}> {name};")
            textures[name] = kind
            resources.append({"kind": kind, "name": name, "slot": int(slot)})
        elif match := re.fullmatch(r"sampler\s+(\w+)\s*\[\[\s*sampler\s*\((\d+)\)\s*\]\]", parameter):
            name, slot = match.groups()
            kind = "SamplerComparisonState" if name in compare_samplers else "SamplerState"
            declarations.append(f"[[vk::binding({256 + int(slot)}, 0)]] {kind} {name};")
            resources.append({"kind": "sampler", "name": name, "slot": int(slot)})
        elif match := re.fullmatch(r"(\w+)\s+(\w+)\s*\[\[\s*stage_in\s*\]\]", parameter):
            input_type = match[1]
            arguments.append(f"{match[1]} {match[2]}")
        elif match := re.fullmatch(r"(\w+)\s+(\w+)\s*\[\[\s*(\w+)(.*?)\]\]", parameter):
            kind, name, attribute, rest = match.groups()
            if attribute in ("instance_id", "vertex_id", "front_facing", "position"):
                sem = {"instance_id": "SV_InstanceID", "vertex_id": "SV_VertexID",
                       "front_facing": "SV_IsFrontFace", "position": "SV_Position"}[attribute]
                arguments.append(f"{kind} {name} : {sem}")
                if attribute in ("instance_id", "vertex_id"):
                    notes.append("base-vertex-instance")
            elif attribute in ("base_instance", "base_vertex"):
                builtin = "BaseInstance" if attribute == "base_instance" else "BaseVertex"
                arguments.append(f"[[vk::location({next_location})]] {kind} {name} : TEXCOORD{next_location}")
                builtin_inputs[next_location] = builtin
                next_location += 1
                notes.append("shader-draw-parameters")
            else:
                raise Unsupported("unsupported entry argument: " + attribute)
        else:
            raise Unsupported("unrecognized entry parameter")

    def sampler(match):
        name, options = match.groups()
        binding = 512 + len(inline_samplers)
        inline_samplers[name] = options
        resources.append({"kind": "inline-sampler", "name": name, "binding": binding, "options": options})
        return f"[[vk::binding({binding}, 0)]] SamplerState {name};"

    sampler_pattern = r"constexpr\s+sampler\s+(\w+)\s*\(([^;]+)\)\s*;"
    prefix = re.sub(sampler_pattern, sampler, prefix)
    def local_sampler(match):
        declarations.append(sampler(match))
        return ""
    body = re.sub(sampler_pattern, local_sampler, body)
    prefix = re.sub(r"^\s*#include[^\n]*", "", prefix, flags=re.M)
    prefix = re.sub(r"\busing namespace metal\s*;", "", prefix)
    prefix = re.sub(r"constant\s+\w+\s+\w+\s*\[\[\s*function_constant\(\d+\)\s*\]\]\s*;", "", prefix)
    prefix = re.sub(r"constant\s+const\s+uint\s+rp_\w+\s*=[^;]*;", "", prefix)
    prefix = re.sub(r"\bconstant\b", "static const", prefix)
    prefix = templates(prefix)
    prefix = "static const bool has_base_vertex_instance = true;\n" + prefix

    attachment_count = 0
    def structure(match):
        nonlocal attachment_count
        name, content = match.groups()
        def field(f):
            nonlocal attachment_count
            kind, member, attribute = f.groups()
            sem = semantic(attribute, member)
            if name == input_type and sem.startswith("SV_Target"):
                slot = int(sem.removeprefix("SV_Target"))
                resource = f"attachment_{attachment_count}"
                declarations.append(
                    f"[[vk::input_attachment_index({slot})]] [[vk::binding({attachment_count}, 1)]] "
                    f"SubpassInput<{kind}> {resource};"
                )
                args = [a for a in arguments if a.startswith(name + " ")]
                instance = args[0].split()[1]
                assignments.append(f"{instance}.{member} = {resource}.SubpassLoad();")
                attachment_count += 1
                notes.append("input-attachment")
                return f"{kind} {member};"
            flat = "nointerpolation " if "flat" in attribute or kind.startswith(("uint", "int")) else ""
            location = re.search(r"\battribute\((\d+)\)", attribute)
            explicit = f"[[vk::location({location[1]})]] " if location else ""
            return f"{explicit}{flat}{kind} {member} : {sem};"
        content = re.sub(r"\b(\w+)\s+(\w+)\s*\[\[\s*(.*?)\s*\]\]\s*;", field, content)
        return f"struct {name}\n{{{content}}};"

    prefix = re.sub(r"struct\s+(\w+)\s*\{(.*?)\};", structure, prefix, flags=re.S)

    def sample(match, args):
        name, operation = match[1], match[2]
        if name not in textures:
            raise Unsupported("unknown texture in sample")
        kind = textures[name]
        if operation == "read":
            if kind != "texture2d" or len(args) != 2:
                raise Unsupported("unsupported texture read")
            return f"{name}.Load(int3(int2({args[0]}), int({args[1]})))"
        if len(args) < 2:
            raise Unsupported("missing sampler or coordinates")
        sampler_name, coordinates = args[:2]
        options = args[2:]
        if kind == "texture2d_array":
            if not options:
                raise Unsupported("missing array texture layer")
            coordinates = f"float3({coordinates}, {options.pop(0)})"
        if operation == "sample_compare":
            if not options:
                raise Unsupported("missing shadow reference")
            reference = options.pop(0)
            method = "SampleCmp"
            if options:
                if len(options) != 1 or not re.fullmatch(r"level\(\s*0(?:\.0*)?\s*\)", options[0]):
                    raise Unsupported("nonzero shadow comparison LOD")
                method = "SampleCmpLevelZero"
            return f"{name}.{method}({sampler_name}, {coordinates}, {reference})"
        method, tail = "Sample", ""
        if options:
            if len(options) > 2:
                raise Unsupported("unsupported sample offset/options")
            option = re.fullmatch(r"(level|bias|gradient2d)\s*\((.*)\)", options[0], re.S)
            if not option:
                raise Unsupported("unknown texture sample option")
            method = {"level": "SampleLevel", "bias": "SampleBias", "gradient2d": "SampleGrad"}[option[1]]
            tail = ", " + option[2]
            if len(options) == 2:
                if not re.fullmatch(r"int[23]\([^)]*\)", options[1]):
                    raise Unsupported("unsupported texture offset")
                tail += ", " + options[1]
        return f"{name}.{method}({sampler_name}, {coordinates}{tail})"

    body = rewrite_calls(body, r"\b(\w+)\.(sample_compare|sample|read)\s*\(", sample)
    code = prefix + "\n" + "\n".join(declarations) + "\n"
    code += entry[2] + " " + entry[3] + "(" + ", ".join(arguments) + ")\n"
    if assignments:
        start = body.index("{")
        body = body[:start + 1] + "\n" + "\n".join(assignments) + body[start + 1:]
    code += body
    helpers = []
    for original, ties_even in (("rint", True), ("round", False)):
        if not re.search(r"\b" + original + r"\s*\(", code):
            continue
        name = "msl_" + original
        code = re.sub(r"\b" + original + r"\b", name, code)
        for width in range(1, 5):
            kind = "float" + (str(width) if width > 1 else "")
            condition = "fraction >= 0.5"
            if ties_even:
                condition = "(fraction > 0.5) || ((fraction == 0.5) && (frac(whole * 0.5) != 0.0))"
            helpers.append(
                f"{kind} {name}({kind} value) {{\n"
                f"    {kind} magnitude = abs(value);\n"
                f"    {kind} whole = floor(magnitude);\n"
                f"    {kind} fraction = magnitude - whole;\n"
                f"    {kind} rounded = whole + (({condition}) ? 1.0 : 0.0);\n"
                "    return asfloat(asuint(rounded) | (asuint(value) & 0x80000000u));\n"
                "}\n"
            )
    code = "\n".join(helpers) + "\n" + code
    code = rewrite_calls(code, r"\bselect\s*\(", lambda _, args: f"(({args[2]}) ? ({args[1]}) : ({args[0]}))")
    code = rewrite_calls(
        code, r"\bas_type\s*<\s*(float|int|uint)([234]?)\s*>\s*\(",
        lambda m, args: f"as{m[1]}({args[0]})",
    )
    for source_name, target in (
        ("fract", "frac"), ("fma", "mad"), ("dfdx", "ddx"), ("dfdy", "ddy"),
        ("discard_fragment", "discard"), ("uint32_t", "uint"),
    ):
        code = re.sub(r"\b" + source_name + r"\b", target, code)
    code = code.replace("discard()", "discard")
    if re.search(r"\[\[\s*(?!vk::)", code) or "as_type<" in code or "access::" in code:
        raise Unsupported("untranslated Metal syntax remains")
    return code, {"stage": stage, "entry": entry[3], "resources": resources,
                  "builtinInputs": builtin_inputs, "caveats": sorted(set(notes))}


def apply_builtin_inputs(binary, builtins):
    if not builtins:
        return binary
    if len(binary) < 20 or len(binary) % 4:
        raise Unsupported("truncated SPIR-V")
    words = list(struct.unpack("<" + "I" * (len(binary) // 4), binary))
    if words[0] != 0x07230203:
        raise Unsupported("invalid SPIR-V magic")
    instructions, inputs, capabilities = [], set(), set()
    index = 5
    while index < len(words):
        length, opcode = words[index] >> 16, words[index] & 0xffff
        if not length or index + length > len(words):
            raise Unsupported("invalid SPIR-V instruction")
        instructions.append((index, length, opcode))
        if opcode == 59 and length >= 4 and words[index + 3] == 1:
            inputs.add(words[index + 2])
        if opcode == 17:
            capabilities.add(words[index + 1])
        index += length
    changed = False
    for index, length, opcode in instructions:
        if opcode != 71 or length != 4 or words[index + 1] not in inputs or words[index + 2] != 30:
            continue
        builtin = builtins.get(words[index + 3])
        if not builtin:
            continue
        words[index + 2] = 11
        words[index + 3] = {"BaseVertex": 4424, "BaseInstance": 4425}[builtin]
        changed = True
    if changed and 4427 not in capabilities:
        words[5:5] = [(2 << 16) | 17, 4427]
    return struct.pack("<" + "I" * len(words), *words)


def compile_one(path, output, compiler, validator):
    result = {"source": path.name}
    try:
        code, info = translate(path.read_text())
        result.update(info)
        hlsl = output / (path.stem + ".hlsl")
        spv = output / (path.stem + ".spv")
        hlsl.write_text(code)
        command = [str(compiler), "-x", "hlsl", "-fshader-stage=" + info["stage"],
                   "-fentry-point=" + info["entry"], "--target-env=vulkan1.1", "-O0",
                   str(hlsl), "-o", str(spv)]
        process = subprocess.run(command, capture_output=True, text=True)
        if process.returncode:
            result["error"] = "compile: " + process.stderr.strip()
            return result
        spv.write_bytes(apply_builtin_inputs(spv.read_bytes(), info["builtinInputs"]))
        process = subprocess.run([str(validator), "--target-env", "vulkan1.1", str(spv)],
                                 capture_output=True, text=True)
        if process.returncode:
            result["error"] = "validation: " + process.stderr.strip()
            return result
        result["spirvBytes"] = spv.stat().st_size
    except Unsupported as error:
        result["error"] = "translate: " + str(error)
    return result


def main():
    parser = argparse.ArgumentParser(description="Prototype for compiler-generated MSL, not a general Metal compiler.")
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--glslc", type=Path, required=True)
    parser.add_argument("--spirv-val", type=Path, required=True)
    parser.add_argument("--limit", type=int)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    inputs = sorted(args.source.glob("*.metal")) if args.source.is_dir() else [args.source]
    if args.limit:
        inputs = inputs[:args.limit]
    args.output.mkdir(parents=True, exist_ok=True)
    started = time.perf_counter()
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results = list(pool.map(lambda path: compile_one(path, args.output, args.glslc, args.spirv_val), inputs))
    (args.output / "results.json").write_text(json.dumps(results, indent=2))
    failed = [r for r in results if "error" in r]
    summary = {"tested": len(results), "compiledAndValidated": len(results) - len(failed),
               "failed": len(failed), "seconds": round(time.perf_counter() - started, 2)}
    print(json.dumps(summary))
    for result in failed[:8]:
        print(result["source"], result["error"][:700])
    return int(bool(failed))


if __name__ == "__main__":
    raise SystemExit(main())
