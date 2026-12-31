"""Mark the descriptor-array reads whose index can differ between invocations (game profile key android_nonuniform_arrays).

Vulkan lets the driver take the index into an array of images, samplers or sampled images to be the same across a subgroup,
unless the pointer and the values made from it carry the NonUniform decoration. The Ryujinx translator adds that decoration
only on a host that reports non-uniform indexing support; ours reports none, so an index computed per pixel reaches the
driver unmarked. On Adreno one element is then read for a whole wave: a game's shadow-map and material arrays
(shader f80a82b5ea3cbaa6) drew dark squares over rocks and walls.

lower(data) returns the SPIR-V module with
- NonUniform on every OpAccessChain / OpInBoundsAccessChain into such an array that has a non-constant index, and on each value
  derived from it (the results of OpLoad, OpCopyObject, OpImage and OpSampledImage that use it);
- the ShaderNonUniform capability and the ...ArrayNonUniformIndexing capability of each array kind reached that way;
- OpExtension SPV_EXT_descriptor_indexing when the module is older than SPIR-V 1.5.
Values that already carry the decoration are skipped, and a module with nothing left to mark is returned as it came.
The Vulkan device enables the Vulkan 1.2 features it reports (gfx_vk_core.c), descriptor indexing among them.
"""
import struct

from spv_module import decode, opcode, string_operand

DECORATION_NON_UNIFORM = 5300
CAP_SHADER_NON_UNIFORM = 5301
# ...ArrayNonUniformIndexing capabilities, by what the array holds
CAP_SAMPLED_IMAGES, CAP_STORAGE_IMAGES, CAP_UNIFORM_TEXEL_BUFFERS, CAP_STORAGE_TEXEL_BUFFERS = 5307, 5309, 5311, 5312
DESCRIPTOR_INDEXING = 'SPV_EXT_descriptor_indexing'

OP_EXTENSION, OP_CAPABILITY, OP_DECORATE = 10, 17, 71
OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_SAMPLED_IMAGE, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_TYPE_POINTER = 25, 26, 27, 28, 29, 32
OP_VARIABLE, OP_LOAD, OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT, OP_SAMPLED_IMAGE, OP_IMAGE = 59, 61, 65, 66, 83, 86, 100
FIRST_CONSTANT_OP, LAST_CONSTANT_OP = 41, 52   # OpConstantTrue .. OpSpecConstantOp
FIRST_TYPE_OP, LAST_TYPE_OP = 19, 39
STORAGE_UNIFORM_CONSTANT, DIM_BUFFER, SAMPLED_STORAGE = 0, 5, 2
ARRAY_TYPES = (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY)
DESCRIPTOR_TYPES = (OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_SAMPLED_IMAGE)


def _literal(text):   # a SPIR-V literal string: UTF-8, NUL-terminated, padded to whole words
    raw = text.encode() + b'\0'
    raw = raw.ljust(-(-len(raw) // 4) * 4, b'\0')
    return list(struct.unpack(f'<{len(raw) // 4}I', raw))


def _array_capability(types, element):   # the ...ArrayNonUniformIndexing capability of an array of this element type
    image = types.get(element[2]) if opcode(element) == OP_TYPE_SAMPLED_IMAGE else element
    if image is None or opcode(image) != OP_TYPE_IMAGE:
        return CAP_SAMPLED_IMAGES   # samplers
    storage = image[7] == SAMPLED_STORAGE
    if image[3] == DIM_BUFFER:
        return CAP_STORAGE_TEXEL_BUFFERS if storage else CAP_UNIFORM_TEXEL_BUFFERS
    return CAP_STORAGE_IMAGES if storage else CAP_SAMPLED_IMAGES


def _descriptor_arrays(code, types):   # variable id -> element type, for each UniformConstant array of images, samplers or sampled images
    found = {}
    for x in code:
        if opcode(x) != OP_VARIABLE or x[3] != STORAGE_UNIFORM_CONSTANT:
            continue
        pointer = types.get(x[1])
        if pointer is None or opcode(pointer) != OP_TYPE_POINTER:
            continue
        outer = types.get(pointer[3])
        if outer is None or opcode(outer) not in ARRAY_TYPES:
            continue
        element = outer
        while element is not None and opcode(element) in ARRAY_TYPES:
            element = types.get(element[2])
        if element is not None and opcode(element) in DESCRIPTOR_TYPES:
            found[x[2]] = element
    return found


def lower(data):
    header, code = decode(data)
    types = {x[1]: x for x in code if FIRST_TYPE_OP <= opcode(x) <= LAST_TYPE_OP}
    arrays = _descriptor_arrays(code, types)
    if not arrays:
        return data
    constants = {x[2] for x in code if FIRST_CONSTANT_OP <= opcode(x) <= LAST_CONSTANT_OP}

    # Pointers taken at a computed index, and which values each id is an operand of (the ones the mark follows)
    roots, needed, made_from = [], {CAP_SHADER_NON_UNIFORM}, {}
    for x in code:
        op = opcode(x)
        if op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN):
            if x[3] in arrays and not constants.issuperset(x[4:]):
                roots.append(x[2])
                needed.add(_array_capability(types, arrays[x[3]]))
            continue
        if op in (OP_LOAD, OP_COPY_OBJECT, OP_IMAGE):
            sources = x[3:4]
        elif op == OP_SAMPLED_IMAGE:
            sources = x[3:5]   # the image and the sampler
        else:
            continue
        for source in sources:
            made_from.setdefault(source, []).append(x[2])

    reached, pending = set(roots), list(roots)
    while pending:
        for value in made_from.get(pending.pop(), ()):
            if value not in reached:
                reached.add(value)
                pending.append(value)
    reached.difference_update(x[1] for x in code if opcode(x) == OP_DECORATE and x[2] == DECORATION_NON_UNIFORM)
    if not reached:
        return data

    present = {x[1] for x in code if opcode(x) == OP_CAPABILITY}
    added = [(2 << 16 | OP_CAPABILITY, cap) for cap in sorted(needed - present)]
    if header[1] < 0x10500 and not any(opcode(x) == OP_EXTENSION and string_operand(x[1:]) == DESCRIPTOR_INDEXING for x in code):
        name = _literal(DESCRIPTOR_INDEXING)
        added.append(((1 + len(name)) << 16 | OP_EXTENSION, *name))
    after_caps = 1 + max(i for i, x in enumerate(code) if opcode(x) == OP_CAPABILITY)
    first_type = next(i for i, x in enumerate(code) if FIRST_TYPE_OP <= opcode(x) <= LAST_TYPE_OP)   # where the annotations end
    decorations = [(3 << 16 | OP_DECORATE, value, DECORATION_NON_UNIFORM) for value in sorted(reached)]
    out = code[:after_caps] + added + code[after_caps:first_type] + decorations + code[first_type:]
    words = list(header)
    for x in out:
        words.extend(x)
    return struct.pack(f'<{len(words)}I', *words)
