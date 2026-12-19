import struct
import unittest

from translate import Unsupported, apply_builtin_inputs, split_arguments, translate


class TranslatorTests(unittest.TestCase):
    def test_nested_arguments(self):
        self.assertEqual(split_arguments("a, pair<float, int>, vec2(1, 2), b"),
                         ["a", "pair<float, int>", "vec2(1, 2)", "b"])
        self.assertEqual(split_arguments("a < b, c, d", template_types=False), ["a < b", "c", "d"])

    def test_distinct_rounding_modes(self):
        source = """
        struct Output { float4 color [[color(0)]]; };
        fragment Output draw(float4 pos [[position]]) {
            Output result;
            result.color = rint(pos) + round(pos);
            return result;
        }
        """
        code, _ = translate(source)
        self.assertIn("msl_rint(pos) + msl_round(pos)", code)
        self.assertIn("fraction >= 0.5", code)
        self.assertIn("frac(whole * 0.5)", code)

    def test_sample_and_boolean_select(self):
        source = """
        #include <metal_stdlib>
        using namespace metal;
        struct Input { float2 uv [[user(TEXCOORD0)]]; };
        struct Output { float4 color [[color(0)]]; };
        fragment Output draw(
            sampler state [[sampler(0)]],
            texture2d<float, access::sample> image [[texture(0)]],
            Input input [[stage_in]]) {
            Output output;
            output.color = select(float4(0), image.sample(state, input.uv), bool4(true));
            return output;
        }
        """
        code, info = translate(source)
        self.assertEqual(info["stage"], "frag")
        self.assertIn("Texture2D<float4> image", code)
        self.assertIn("image.Sample(state, input.uv)", code)
        self.assertIn("float4 color : SV_Target0;", code)
        self.assertNotIn("select(", code)

    def test_shadow_level_zero(self):
        source = """
        struct Output { float4 color [[color(0)]]; };
        fragment Output draw(sampler state [[sampler(0)]],
            depth2d<float> shadow [[texture(0)]]) {
            Output output;
            output.color = shadow.sample_compare(state, float2(0), 0.5, level(0.0));
            return output;
        }
        """
        code, _ = translate(source)
        self.assertIn("SamplerComparisonState state", code)
        self.assertIn("shadow.SampleCmpLevelZero(state, float2(0), 0.5)", code)

    def test_unbounded_constant_pointer_rejected(self):
        source = """
        struct Parameters { float4 value; };
        struct Output { float4 position [[position]]; };
        vertex Output draw(constant Parameters* data [[buffer(0)]]) {
            Output output; output.position = data[0].value; return output;
        }
        """
        with self.assertRaisesRegex(Unsupported, "bounded array"):
            translate(source)

    def test_base_instance_is_flagged(self):
        source = """
        struct Output { float4 position [[position]]; };
        vertex Output draw(uint instance [[instance_id]],
            uint base [[base_instance, function_constant(4)]]) {
            Output output; output.position = float4(instance - base); return output;
        }
        """
        code, info = translate(source)
        self.assertIn("shader-draw-parameters", info["caveats"])
        self.assertEqual(info["builtinInputs"], {0: "BaseInstance"})
        self.assertIn("[[vk::location(0)]]", code)

    def test_builtin_remapping_only_changes_inputs(self):
        words = [
            0x07230203, 0x00010300, 0, 20, 0,
            (2 << 16) | 17, 1,
            (4 << 16) | 71, 7, 30, 9,
            (4 << 16) | 71, 8, 30, 9,
            (4 << 16) | 59, 4, 7, 1,
            (4 << 16) | 59, 4, 8, 3,
        ]
        output = apply_builtin_inputs(struct.pack("<" + "I" * len(words), *words), {9: "BaseInstance"})
        modified = list(struct.unpack("<" + "I" * (len(output) // 4), output))
        self.assertIn(4427, modified)
        self.assertEqual(modified[9:13], [(4 << 16) | 71, 7, 11, 4425])
        self.assertEqual(modified[13:17], [(4 << 16) | 71, 8, 30, 9])


if __name__ == "__main__":
    unittest.main()
