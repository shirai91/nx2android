"""spv_nonuniform.lower: descriptor arrays read at a computed index are decorated NonUniform (android_nonuniform_arrays)."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'nxnative/dm/android/tools'))
import spv_nonuniform

ASSEMBLY = '''OpCapability Shader
OpCapability SampledImageArrayDynamicIndexing
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %idx %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %idx Location 0
OpDecorate %idx Flat
OpDecorate %out Location 0
OpDecorate %tex DescriptorSet 0
OpDecorate %tex Binding 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%float = OpTypeFloat 32
%int = OpTypeInt 32 1
%uint = OpTypeInt 32 0
%float2 = OpTypeVector %float 2
%float4 = OpTypeVector %float 4
%n = OpConstant %uint 4
%c1 = OpConstant %int 1
%fhalf = OpConstant %float 0.5
%coord = OpConstantComposite %float2 %fhalf %fhalf
%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%sampled = OpTypeSampledImage %image
%arr = OpTypeArray %sampled %n
%parr = OpTypePointer UniformConstant %arr
%psampled = OpTypePointer UniformConstant %sampled
%pin = OpTypePointer Input %int
%pout = OpTypePointer Output %float4
%tex = OpVariable %parr UniformConstant
%idx = OpVariable %pin Input
%out = OpVariable %pout Output
%main = OpFunction %void None %fn
%label = OpLabel
%i = OpLoad %int %idx
%chain = OpAccessChain %psampled %tex INDEX
%loaded = OpLoad %sampled %chain
%color = OpImageSampleImplicitLod %float4 %loaded %coord
OpStore %out %color
OpReturn
OpFunctionEnd
'''


def tool(name):
    found = shutil.which(name)
    if found: return found
    base = Path(os.environ.get('APPDATA', '')) / 'nx2android/toolchains'
    hits = sorted(base.glob(f'android-ndk-*/shader-tools/*/{name}*'))
    return str(hits[-1]) if hits else None


AS, VAL, DIS = tool('spirv-as'), tool('spirv-val'), tool('spirv-dis')


@unittest.skipUnless(AS and VAL and DIS, 'requires NDK SPIR-V tools')
class NonUniformTest(unittest.TestCase):
    def assemble(self, index):
        with tempfile.TemporaryDirectory() as d:   # a file, not stdout: Windows stdout is text mode
            p = os.path.join(d, 'm.spv')
            subprocess.run([AS, '--target-env', 'spv1.3', '-o', p, '-'], input=ASSEMBLY.replace('INDEX', index).encode(), check=True)
            return Path(p).read_bytes()

    def run_tool(self, args, raw):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, 'm.spv')
            Path(p).write_bytes(raw)
            return subprocess.run([*args, p], capture_output=True, text=True)

    def test_dynamic_index_is_marked_and_valid(self):
        out = spv_nonuniform.lower(self.assemble('%i'))
        val = self.run_tool([VAL, '--target-env', 'vulkan1.1'], out)
        self.assertEqual(val.returncode, 0, val.stderr)
        dis = self.run_tool([DIS, '--raw-id'], out).stdout
        self.assertIn('OpCapability ShaderNonUniform', dis)
        self.assertIn('OpCapability SampledImageArrayNonUniformIndexing', dis)
        self.assertIn('OpExtension "SPV_EXT_descriptor_indexing"', dis)
        self.assertEqual(len([l for l in dis.splitlines() if 'OpDecorate' in l and l.endswith(' NonUniform')]), 2)   # the access chain and its load

    def test_constant_index_is_unchanged(self):
        raw = self.assemble('%c1')
        self.assertEqual(spv_nonuniform.lower(raw), raw)

    def test_second_pass_is_unchanged(self):
        once = spv_nonuniform.lower(self.assemble('%i'))
        self.assertEqual(spv_nonuniform.lower(once), once)


if __name__ == '__main__':
    unittest.main()
