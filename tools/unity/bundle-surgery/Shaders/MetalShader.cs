using System.Text;
using System.Text.RegularExpressions;

namespace BundleSurgery;

sealed class MetalShader
{
    public readonly string Source;
    public readonly Dictionary<string, string> InlineSamplers = new(StringComparer.Ordinal);
    public readonly HashSet<string> Textures = new(StringComparer.Ordinal);
    static readonly Regex Entry = new(@"\b(vertex|fragment)\s+(\w+)\s+(\w+)\s*\(");
    public MetalShader(string source) => Source = source;

    public MetalShader(byte[] program)
    {
        int start = program.AsSpan().IndexOf("#include <metal_stdlib>"u8);
        if (start < 0) throw new InvalidDataException("Metal program contains no source");
        int end = Array.IndexOf(program, (byte)0, start);
        Source = Encoding.UTF8.GetString(program, start, (end < 0 ? program.Length : end) - start);
    }

    public static Dictionary<string, int> Locations(MetalShader vertex, MetalShader fragment) =>
        Regex.Matches(vertex.Source + "\n" + fragment.Source, @"\buser\((\w+)\)")
            .Select(m => m.Groups[1].Value).Distinct().Order(StringComparer.Ordinal)
            .Select((name, index) => (name, index)).ToDictionary(p => p.name, p => p.index, StringComparer.Ordinal);

    public static string[] MissingVaryings(MetalShader vertex, MetalShader fragment)
    {
        string Body(string source, string type) => Regex.Match(source, @"\bstruct\s+" + type + @"\s*\{(.*?)\};", RegexOptions.Singleline).Groups[1].Value;
        var output = Regex.Matches(Body(vertex.Source, G(Entry.Match(vertex.Source), 2)), @"\buser\((\w+)\)")
            .Select(m => G(m, 1)).ToHashSet();
        var input = Regex.Match(fragment.Source, @"(\w+)\s+(\w+)\s*\[\[\s*stage_in\s*\]\]");
        return Regex.Matches(Body(fragment.Source, G(input, 1)), @"\b(\w+)\s*\[\[\s*user\((\w+)\)")
            .Where(m => !output.Contains(G(m, 2)) && Regex.IsMatch(fragment.Source, @"\b" + G(input, 2) + @"\." + G(m, 1) + @"\b"))
            .Select(m => G(m, 2)).Distinct().ToArray();
    }

    public static uint SamplerState(string description)
    {
        var fields = description.Split(',').Select(s => s.Split(new[] { "::" }, StringSplitOptions.None))
            .ToDictionary(s => s[0].Trim(), s => s.Length == 2 ? s[1].Trim() : throw new NotSupportedException("malformed Metal sampler"));
        var allowed = new HashSet<string> { "filter", "mip_filter", "address", "s_address", "t_address", "r_address", "compare_func" };
        if (fields.Keys.Any(k => !allowed.Contains(k))) throw new NotSupportedException("unsupported Metal sampler option");
        uint filter = fields.GetValueOrDefault("filter", "nearest") switch
        {
            "nearest" => 0,
            "linear" => fields.GetValueOrDefault("mip_filter", "nearest") == "linear" ? 2u : 1u,
            _ => throw new NotSupportedException("unsupported Metal sampler filter"),
        };
        uint bits = filter;
        string wrap = fields.GetValueOrDefault("address", "clamp_to_edge");
        var axes = new[] { "s_address", "t_address", "r_address" };
        for (int axis = 0; axis < axes.Length; axis++)
        {
            uint mode = fields.GetValueOrDefault(axes[axis], wrap) switch
            {
                "repeat" => 0,
                "clamp_to_edge" => 1,
                "mirrored_repeat" => 2,
                _ => throw new NotSupportedException("unsupported Metal sampler address"),
            };
            bits |= mode << (2 + 2 * axis);
        }
        if (fields.TryGetValue("compare_func", out var compare))
        {
            if (compare != "greater_equal") throw new NotSupportedException("unsupported Metal comparison sampler");
            bits |= 256;
        }
        return bits;
    }

    public string Translate(Dictionary<string, int> locations, int stage)
    {
        var entry = Entry.Match(Source);
        if (!entry.Success) throw new InvalidDataException("no Metal entry point");
        int open = Source.IndexOf('(', entry.Index), close = Closing(Source, open);
        var parameters = Split(Source[(open + 1)..close], true);
        string prefix = Source[..entry.Index], body = Source[(close + 1)..];
        var declarations = new List<string>();
        var arguments = new List<string>();
        var textures = new Dictionary<string, string>();
        var comparisons = Regex.Matches(Source, @"\.sample_compare\(\s*(\w+)").Select(m => m.Groups[1].Value).ToHashSet();
        bool flexibleInstancing = false;
        foreach (var parameter in parameters)
        {
            var buffer = Regex.Match(parameter, @"^(?:const\s+)?(constant|device)\s+(\w+)\s*([&*])\s*(\w+)\s*\[\[\s*buffer\((\d+)\)\s*\]\]$");
            var texture = Regex.Match(parameter, @"^(texture2d_array|texture2d|texture3d|texturecube|depth2d|depthcube)\s*<\s*(\w+)(?:,\s*access::\w+\s*)?>\s+(\w+)\s*\[\[\s*texture\((\d+)\)\s*\]\]$");
            var sampler = Regex.Match(parameter, @"^sampler\s+(\w+)\s*\[\[\s*sampler\s*\((\d+)\)\s*\]\]$");
            var input = Regex.Match(parameter, @"^(\w+)\s+(\w+)\s*\[\[\s*stage_in\s*\]\]$");
            var builtin = Regex.Match(parameter, @"^(\w+)\s+(\w+)\s*\[\[\s*(\w+)(.*?)\]\]$");
            if (buffer.Success)
            {
                string space = G(buffer, 1), type = G(buffer, 2), pointer = G(buffer, 3), name = G(buffer, 4);
                int slot = int.Parse(G(buffer, 5));
                if (space == "device")
                    declarations.Add($"[[vk::binding({384 + slot}, {stage})]] StructuredBuffer<{type}> {name};");
                else if (pointer == "*")
                {
                    var wrapper = Regex.Match(prefix, @"\bstruct\s+" + Regex.Escape(name) + @"_Type\s*\{\s*" +
                        Regex.Escape(type) + @"\s+(\w+)\s*\[(\d+)\]\s*;\s*\};");
                    if (!wrapper.Success) throw new NotSupportedException($"constant pointer {name} has no bounded wrapper");
                    string array = G(wrapper, 1);
                    string arraySize = G(wrapper, 2);
                    if (name.StartsWith("UnityInstancing", StringComparison.Ordinal) && arraySize == "2")
                    {
                        flexibleInstancing = true;
                        arraySize = "UNITY_RUNTIME_INSTANCING_ARRAY_SIZE";
                    }
                    declarations.Add($"[[vk::binding({slot}, {stage})]] cbuffer block_{name} {{ {type} {array}[{arraySize}]; }};");
                    body = Regex.Replace(body, @"\b" + Regex.Escape(name) + @"\s*\[", array + "[");
                }
                else
                    declarations.Add($"[[vk::binding({slot}, {stage})]] cbuffer block_{name} {{ {type} {name}; }};");
            }
            else if (texture.Success)
            {
                string kind = G(texture, 1), scalar = G(texture, 2), name = G(texture, 3);
                string type = kind switch
                {
                    "texture2d" or "depth2d" => "Texture2D",
                    "texture3d" => "Texture3D",
                    "texturecube" or "depthcube" => "TextureCube",
                    "texture2d_array" => "Texture2DArray",
                    _ => throw new NotSupportedException(kind),
                };
                declarations.Add($"[[vk::binding({128 + int.Parse(G(texture, 4))}, {stage})]] {type}<{scalar}{(kind.StartsWith("depth") ? "" : "4")}> {name};");
                textures[name] = kind;
                Textures.Add(name);
            }
            else if (sampler.Success)
            {
                string name = G(sampler, 1);
                int slot = int.Parse(G(sampler, 2));
                declarations.Add($"[[vk::binding({256 + slot}, {stage})]] {(comparisons.Contains(name) ? "SamplerComparisonState" : "SamplerState")} {name};");
            }
            else if (input.Success)
                arguments.Add($"{G(input, 1)} {G(input, 2)}");
            else if (builtin.Success)
            {
                string type = G(builtin, 1), name = G(builtin, 2), attribute = G(builtin, 3);
                string? semantic = attribute switch
                {
                    "instance_id" => "SV_InstanceID",
                    "vertex_id" => "SV_VertexID",
                    "front_facing" => "SV_IsFrontFace",
                    "position" => "SV_Position",
                    _ => null,
                };
                if (semantic != null) arguments.Add($"{type} {name} : {semantic}");
                else if (attribute is "base_instance" or "base_vertex")
                {
                    string renamed = attribute == "base_instance" ? "un_BaseInstance" : "un_BaseVertex";
                    body = Regex.Replace(body, @"\b" + Regex.Escape(name) + @"\b", renamed);
                    declarations.Add($"static const {type} {renamed} = 0;");
                }
                else throw new NotSupportedException("Metal entry attribute " + attribute);
            }
            else throw new NotSupportedException("Metal entry parameter " + parameter);
        }
        string Inline(Match m)
        {
            string name = G(m, 1);
            int binding = 512 + InlineSamplers.Count;
            InlineSamplers[name] = G(m, 2);
            declarations.Add($"[[vk::binding({binding}, {stage})]] SamplerState {name};");
            return "";
        }
        const string inlinePattern = @"constexpr\s+sampler\s+(\w+)\s*\(([^;]+)\)\s*;";
        prefix = Regex.Replace(prefix, inlinePattern, Inline);
        body = Regex.Replace(body, inlinePattern, Inline);
        prefix = Regex.Replace(prefix, @"^\s*#include[^\n]*", "", RegexOptions.Multiline);
        prefix = Regex.Replace(prefix, @"\busing namespace metal\s*;", "");
        prefix = Regex.Replace(prefix, @"constant\s+\w+\s+\w+\s*\[\[\s*function_constant\(\d+\)\s*\]\]\s*;", "");
        prefix = Regex.Replace(prefix, @"constant\s+const\s+uint\s+rp_\w+\s*=[^;]*;", "");
        prefix = Regex.Replace(prefix, @"\bconstant\b", "static const");
        prefix = Templates(prefix);
        prefix = "static const bool has_base_vertex_instance = false;\n" + prefix;
        if (flexibleInstancing)
            prefix = "[[vk::constant_id(0)]] const int UNITY_RUNTIME_INSTANCING_ARRAY_SIZE = 2;\n" + prefix;
        prefix = Regex.Replace(prefix, @"\b(\w+)\s+(\w+)\s*\[\[\s*(.*?)\s*\]\]\s*;", m =>
        {
            string type = G(m, 1), name = G(m, 2), attribute = G(m, 3), semantic;
            string qualifiers = attribute.Contains("flat") || type.StartsWith("uint") || type.StartsWith("int") ? "nointerpolation " : "";
            var user = Regex.Match(attribute, @"\buser\((\w+)\)");
            var vertex = Regex.Match(attribute, @"\battribute\((\d+)\)");
            var color = Regex.Match(attribute, @"\bcolor\((?:rp_\w+_)?(\d+)\)");
            if (user.Success)
            {
                int location = locations[G(user, 1)];
                return $"[[vk::location({location})]] {qualifiers}{type} {name} : TEXCOORD{location};";
            }
            if (vertex.Success) return $"[[vk::location({G(vertex, 1)})]] {type} {name} : TEXCOORD{G(vertex, 1)};";
            if (color.Success) semantic = "SV_Target" + G(color, 1);
            else if (Regex.IsMatch(attribute, @"\bposition\b")) semantic = "SV_Position";
            else if (Regex.IsMatch(attribute, @"\bdepth\b")) semantic = "SV_Depth";
            else if (Regex.IsMatch(attribute, @"\bfront_facing\b")) semantic = "SV_IsFrontFace";
            else if (Regex.IsMatch(attribute, @"\brender_target_array_index\b")) semantic = "SV_RenderTargetArrayIndex";
            else throw new NotSupportedException("Metal stage attribute " + attribute);
            return $"{qualifiers}{type} {name} : {semantic};";
        }, RegexOptions.Singleline);
        if (Regex.IsMatch(Source, @"struct\s+Mtl_FragmentIn\s*\{[^}]*\[\[\s*color", RegexOptions.Singleline))
            throw new NotSupportedException("framebuffer-fetch shader needs its Grab variant on Vulkan");

        body = Calls(body, @"\b(\w+)\.(sample_compare|sample|read)\s*\(", (match, args) =>
        {
            string name = G(match, 1), operation = G(match, 2), kind = textures[name];
            if (operation == "read")
            {
                if (kind != "texture2d" || args.Count != 2) throw new NotSupportedException("Metal texture read");
                return $"{name}.Load(int3(int2({args[0]}), int({args[1]})))";
            }
            string sampler = args[0], coord = args[1];
            var options = args.Skip(2).ToList();
            if (kind == "texture2d_array")
            {
                coord = $"float3({coord}, {options[0]})";
                options.RemoveAt(0);
            }
            if (operation == "sample_compare")
            {
                string reference = options[0];
                options.RemoveAt(0);
                if (options.Count > 1 || options.Count == 1 && !Regex.IsMatch(options[0], @"^level\(\s*0(?:\.0*)?\s*\)$"))
                    throw new NotSupportedException("shadow comparison at nonzero LOD");
                return $"{name}.{(options.Count == 0 ? "SampleCmp" : "SampleCmpLevelZero")}({sampler}, {coord}, {reference})";
            }
            string method = "Sample", tail = "";
            if (options.Count > 0)
            {
                var option = Regex.Match(options[0], @"^(level|bias|gradient2d)\s*\((.*)\)$", RegexOptions.Singleline);
                if (!option.Success || options.Count > 2) throw new NotSupportedException("Metal sampling options");
                method = G(option, 1) switch { "level" => "SampleLevel", "bias" => "SampleBias", _ => "SampleGrad" };
                tail = ", " + G(option, 2);
                if (options.Count == 2) tail += ", " + options[1];
            }
            return $"{name}.{method}({sampler}, {coord}{tail})";
        });
        string code = prefix + "\n" + string.Join("\n", declarations) + "\n" +
            G(entry, 2) + " main(" + string.Join(", ", arguments) + ")\n" + body;
        var helpers = new StringBuilder();
        foreach (string original in new[] { "rint", "round" })
        {
            if (!Regex.IsMatch(code, @"\b" + original + @"\s*\(")) continue;
            code = Regex.Replace(code, @"\b" + original + @"\b", "msl_" + original);
            for (int width = 1; width <= 4; width++)
            {
                string type = "float" + (width == 1 ? "" : width.ToString());
                string test = original == "rint"
                    ? "(fraction > 0.5) || ((fraction == 0.5) && (frac(whole * 0.5) != 0.0))"
                    : "fraction >= 0.5";
                helpers.AppendLine($"{type} msl_{original}({type} value) {{ {type} magnitude = abs(value); {type} whole = floor(magnitude); {type} fraction = magnitude - whole; {type} rounded = whole + (({test}) ? 1.0 : 0.0); return asfloat(asuint(rounded) | (asuint(value) & 0x80000000u)); }}");
            }
        }
        code = helpers + code;
        code = Calls(code, @"\bselect\s*\(", (_, a) => $"(({a[2]}) ? ({a[1]}) : ({a[0]}))");
        code = Calls(code, @"\bas_type\s*<\s*(float|int|uint)([234]?)\s*>\s*\(", (m, a) => $"as{G(m, 1)}({a[0]})");
        foreach (var (from, to) in new[] { ("fract", "frac"), ("fma", "mad"), ("dfdx", "ddx"), ("dfdy", "ddy"), ("discard_fragment", "discard"), ("uint32_t", "uint") })
            code = Regex.Replace(code, @"\b" + from + @"\b", to);
        code = code.Replace("discard()", "discard");
        if (Regex.IsMatch(code, @"\[\[\s*(?!vk::)") || code.Contains("as_type<") || code.Contains("access::"))
            throw new NotSupportedException("untranslated Metal syntax");
        return code;
    }

    static string Templates(string text)
    {
        var pattern = new Regex(@"template\s*<([^>]+)>\s*([^{}]+)\{");
        for (var m = pattern.Match(text); m.Success; m = pattern.Match(text))
        {
            int begin = text.IndexOf('{', m.Index), end = Closing(text, begin, '{', '}');
            string body = text[(m.Index + m.Length - 1)..(end + 1)], signature = G(m, 2);
            var parameter = Regex.Match(G(m, 1), @"^\s*(typename|int)\s+(\w+)\s*$");
            if (!parameter.Success) throw new NotSupportedException("Metal template parameter");
            var generated = new List<string>();
            for (int width = 1; width <= 4; width++)
            {
                string declaration = signature + body;
                if (G(parameter, 1) == "typename")
                    declaration = Regex.Replace(declaration, @"\b" + G(parameter, 2) + @"\b", "uint" + (width == 1 ? "" : width.ToString()));
                else
                {
                    declaration = Regex.Replace(declaration, @"vec\s*<\s*(\w+)\s*,\s*" + G(parameter, 2) + @"\s*>", n => G(n, 1) + (width == 1 ? "" : width.ToString()));
                    declaration = Regex.Replace(declaration, @"\b" + G(parameter, 2) + @"\b", width.ToString());
                }
                generated.Add(declaration);
            }
            if (end + 1 < text.Length && text[end + 1] == ';') end++;
            text = text[..m.Index] + string.Join("\n", generated) + text[(end + 1)..];
        }
        return text;
    }

    static string Calls(string text, string pattern, Func<Match, List<string>, string> replace)
    {
        var regex = new Regex(pattern);
        for (var m = regex.Match(text); m.Success; m = regex.Match(text))
        {
            int start = text.IndexOf('(', m.Index), end = Closing(text, start);
            text = text[..m.Index] + replace(m, Split(text[(start + 1)..end], false)) + text[(end + 1)..];
        }
        return text;
    }

    static List<string> Split(string text, bool templates)
    {
        var result = new List<string>();
        var stack = new Stack<char>();
        int start = 0;
        for (int i = 0; i < text.Length; i++)
        {
            char c = text[i];
            if (c is '(' or '[' or '{' || c == '<' && templates) stack.Push(c);
            else if (stack.Count > 0 && (c == ')' && stack.Peek() == '(' || c == ']' && stack.Peek() == '[' ||
                     c == '}' && stack.Peek() == '{' || c == '>' && stack.Peek() == '<')) stack.Pop();
            else if (c == ',' && stack.Count == 0) { result.Add(text[start..i].Trim()); start = i + 1; }
        }
        if (!string.IsNullOrWhiteSpace(text[start..])) result.Add(text[start..].Trim());
        return result;
    }

    static int Closing(string text, int start, char open = '(', char close = ')')
    {
        int depth = 0;
        for (int i = start; i < text.Length; i++)
        {
            if (text[i] == open) depth++;
            else if (text[i] == close && --depth == 0) return i;
        }
        throw new InvalidDataException("unbalanced Metal source");
    }

    static string G(Match match, int group) => match.Groups[group].Value;
}
