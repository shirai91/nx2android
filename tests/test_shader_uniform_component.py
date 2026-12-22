"""A fragment shader's run-time component index into a uniform vector becomes a whole-row read and selects (dm/android/tools/spv_uniform_component.py)."""
from pathlib import Path
import shutil
import subprocess
import sys
import unittest

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/tools'
sys.path.insert(0, str(TOOLS))
from spv_module import decode, opcode  # noqa: E402
import spv_uniform_component as pass_  # noqa: E402

# glslc reads the row whole by itself: the translator's form, a pointer to the component, in assembly
ASSEMBLY = """
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint {model} %main "main" %in %out
{mode}
OpDecorate %rows ArrayStride 16
OpDecorate %block Block
OpMemberDecorate %block 0 Offset 0
OpMemberDecorate %block 1 Offset 64
OpDecorate %table DescriptorSet 0
OpDecorate %table Binding 0
OpDecorate %in Location 0
OpDecorate %in Flat
OpDecorate %out Location 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%int = OpTypeInt 32 1
%uint = OpTypeInt 32 0
%float = OpTypeFloat 32
%vec4 = OpTypeVector %float 4
%uvec4 = OpTypeVector %uint 4
%n = OpConstant %uint 4
%rows = OpTypeArray %vec4 %n
%block = OpTypeStruct %rows %uvec4
%p_block = OpTypePointer Uniform %block
%p_float = OpTypePointer Uniform %float
%p_uint = OpTypePointer Uniform %uint
%p_in = OpTypePointer Input %int
%p_out = OpTypePointer Output %vec4
%table = OpVariable %p_block Uniform
%in = OpVariable %p_in Input
%out = OpVariable %p_out Output
%i0 = OpConstant %int 0
%i1 = OpConstant %int 1
%i2 = OpConstant %int 2
%i3 = OpConstant %int 3
%main = OpFunction %void None %fn
%entry = OpLabel
%i = OpLoad %int %in
%row = OpShiftRightLogical %int %i %i2
%c = OpBitwiseAnd %int %i %i3
%pa = OpAccessChain %p_float %table %i0 %row {component}
%a = OpLoad %float %pa
%pb = OpAccessChain %p_uint %table %i1 {component}
%b = OpLoad %uint %pb
%bf = OpConvertUToF %float %b
%pd = OpAccessChain %p_float %table %i0 %row %i1
%d = OpLoad %float %pd
%o = OpCompositeConstruct %vec4 %a %bf %d %d
OpStore %out %o
OpReturn
OpFunctionEnd
"""


def assembled(model='Fragment', component='%c'):
    text = ASSEMBLY.format(model=model, component=component, mode='OpExecutionMode %main OriginUpperLeft' if model == 'Fragment' else '')
    if model != 'Fragment': text = text.replace('OpDecorate %in Flat\n', '')
    return subprocess.check_output(['spirv-as', '--target-env', 'vulkan1.1', '-', '-o', '-'], input=text.encode())


def dynamic_component_loads(spv):
    code = decode(spv)[1]
    constants = {i[2] for i in code if opcode(i) == 43}
    scalars = {i[1] for i in code if opcode(i) in (21, 22)}
    pointers = {i[1] for i in code if opcode(i) == 32 and i[2] == 2 and i[3] in scalars}
    chains = {i[2] for i in code if opcode(i) == 65 and i[1] in pointers and i[-1] not in constants}
    return sum(1 for i in code if opcode(i) == 61 and i[3] in chains)


@unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'requires NDK SPIR-V tools on PATH')
class UniformComponent(unittest.TestCase):
    def test_fragment_reads_whole_rows(self):
        raw = assembled(); self.assertEqual(dynamic_component_loads(raw), 2)
        lowered = pass_.lower(raw)
        self.assertEqual(dynamic_component_loads(lowered), 0)
        self.assertEqual(sum(opcode(i) == 169 for i in decode(lowered)[1]), 6)   # three selects for each of the two reads
        r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', '-'], input=lowered, capture_output=True)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual(pass_.lower(lowered), lowered)

    def test_other_shaders_unchanged(self):
        vertex = assembled('Vertex'); self.assertEqual(pass_.lower(vertex), vertex)
        plain = assembled(component='%i2'); self.assertEqual(pass_.lower(plain), plain)


if __name__ == '__main__':
    unittest.main()
