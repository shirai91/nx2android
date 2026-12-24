"""NonUniform decoration of descriptor arrays read at a computed index (profile key android_nonuniform_arrays).

The translator marks such an index only when its host says it indexes non-uniformly (Ryujinx MarkNonUniform,
IGpuAccessor.QueryHostSupportsShaderNonUniformIndexing), which is left at the default, no. Vulkan takes an index without
NonUniform to be the same in every invocation of a subgroup. An Adreno fragment wave covers 8x8 pixels, so where neighbouring
pixels pick different array elements (Unreal Engine 4's forward lighting choosing a light's shadow map, a material table
indexed by the primitive) the whole block reads one pixel's descriptor: dark 8x8 blocks on Hogwarts Legacy's rock and walls.

lower(data): every access chain into an image, sampler or sampled-image array at an index that is not a constant, its load
and what is made of it (OpCopyObject, OpImage, OpSampledImage) are decorated NonUniform, with the capabilities and, before
SPIR-V 1.5, SPV_EXT_descriptor_indexing. The replay enables every Vulkan 1.2 feature the device reports (gfx_vk_core.c),
the non-uniform indexing ones among them. A module with nothing to mark comes back unchanged.
"""
import struct

from spv_module import decode, opcode

NON_UNIFORM = 5300
CAP_SHADER_NON_UNIFORM, CAP_SAMPLED_IMAGE, CAP_STORAGE_IMAGE, CAP_UNIFORM_TEXEL, CAP_STORAGE_TEXEL = 5301, 5307, 5309, 5311, 5312
OP_EXTENSION, OP_CAPABILITY, OP_DECORATE = 10, 17, 71
OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_SAMPLED_IMAGE, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_TYPE_POINTER = 25, 26, 27, 28, 29, 32
OP_VARIABLE, OP_LOAD, OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT, OP_SAMPLED_IMAGE, OP_IMAGE = 59, 61, 65, 66, 83, 86, 100
CONSTANT_OPS = set(range(41, 53))   # OpConstantTrue .. OpSpecConstantOp
EXTENSION = 'SPV_EXT_descriptor_indexing'


def _string(text):
    b = text.encode() + b'\0'
    b += b'\0' * (-len(b) % 4)
    return struct.unpack(f'<{len(b) // 4}I', b)


def lower(data):
    header, code = decode(data)
    types = {x[1]: x for x in code if 19 <= opcode(x) <= 39}
    consts = {x[2] for x in code if opcode(x) in CONSTANT_OPS}

    def element(t):
        while t in types and opcode(types[t]) in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY): t = types[t][2]
        return types.get(t)

    arrays = {}
    for x in code:
        if opcode(x) != OP_VARIABLE or x[3] != 0: continue   # UniformConstant only
        ptr = types.get(x[1])
        if ptr is None or opcode(ptr) != OP_TYPE_POINTER: continue
        t = types.get(ptr[3])
        el = element(ptr[3])
        if t is not None and opcode(t) in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY) and el is not None and opcode(el) in (OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_SAMPLED_IMAGE):
            arrays[x[2]] = el
    if not arrays: return data
    marked, caps = set(), {CAP_SHADER_NON_UNIFORM}
    for x in code:
        op = opcode(x)
        if op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[3] in arrays and any(i not in consts for i in x[4:]):
            marked.add(x[2])
            el = arrays[x[3]]
            img = types.get(el[2]) if opcode(el) == OP_TYPE_SAMPLED_IMAGE else el
            if opcode(img) == OP_TYPE_IMAGE:
                buf, storage = img[3] == 5, img[7] == 2   # Dim Buffer; Sampled 2: a storage image
                caps.add((CAP_STORAGE_TEXEL if storage else CAP_UNIFORM_TEXEL) if buf else (CAP_STORAGE_IMAGE if storage else CAP_SAMPLED_IMAGE))
            else:
                caps.add(CAP_SAMPLED_IMAGE)
        elif op in (OP_LOAD, OP_COPY_OBJECT, OP_IMAGE) and len(x) > 3 and x[3] in marked: marked.add(x[2])
        elif op == OP_SAMPLED_IMAGE and (x[3] in marked or x[4] in marked): marked.add(x[2])
    marked -= {x[1] for x in code if opcode(x) == OP_DECORATE and x[2] == NON_UNIFORM}
    if not marked: return data
    have_caps = {x[1] for x in code if opcode(x) == OP_CAPABILITY}
    have_ext = any(opcode(x) == OP_EXTENSION and struct.pack(f'<{len(x) - 1}I', *x[1:]).split(b'\0', 1)[0].decode() == EXTENSION for x in code)
    out = list(code)
    k = max(i for i, x in enumerate(out) if opcode(x) == OP_CAPABILITY) + 1
    new = [(2 << 16 | OP_CAPABILITY, c) for c in sorted(caps - have_caps)]
    if header[1] < 0x10500 and not have_ext:
        e = _string(EXTENSION); new.append(((1 + len(e)) << 16 | OP_EXTENSION, *e))
    out[k:k] = new
    d = next(i for i, x in enumerate(out) if 19 <= opcode(x) <= 39)   # annotations end where the types begin
    out[d:d] = [(3 << 16 | OP_DECORATE, i, NON_UNIFORM) for i in sorted(marked)]
    words = [*header]
    for x in out: words.extend(x)
    return struct.pack(f'<{len(words)}I', *words)
