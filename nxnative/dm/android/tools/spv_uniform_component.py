"""Read a uniform vector whole when a fragment shader picks its component by a run-time index.

Turnip (Mesa, Gen8 V39 on an Adreno 740) returns another component for some pixels when `table[row][component]` of a uniform block has a component index
that differs between the pixels of a draw. LUNAR Remastered Collection's font shader picks its glyph page that way: letters were cut up and flickered,
and were whole with Qualcomm's driver. The whole row is read instead and the component chosen by comparisons, which gives the same value on every driver.
Only the Android exporter applies this pass, and only fragment shaders have the pattern changed.
"""
import struct

from spv_builder import Module, instruction
from spv_module import decode, opcode

ENTRY_POINT, CONSTANT, LOAD, ACCESS_CHAIN, SELECT, EXTRACT, IEQUAL = 15, 43, 61, 65, 169, 81, 170
FRAGMENT, UNIFORM = 4, 2


def lower(data):
    _, code = decode(data)
    if not any(opcode(i) == ENTRY_POINT and i[1] == FRAGMENT for i in code):
        return data
    m = Module(data)
    variables = {i[2]: i[1] for i in code if opcode(i) == 59}

    def vector_of(chain):
        """The vector type the chain's last index picks a component of, or None."""
        ty = m.types.get(variables.get(chain[3]))
        if ty is None or opcode(ty) != 32 or ty[2] != UNIFORM: return None
        ty = ty[3]
        for index in chain[4:-1]:
            shape = m.types[ty]
            if opcode(shape) == 30: ty = shape[2 + m.constants[index]]   # struct: a constant member
            elif opcode(shape) in (28, 29): ty = shape[2]                # array, runtime array
            else: return None
        return ty if opcode(m.types[ty]) == 23 else None

    chains = {i[2]: (i, vector_of(i)) for i in code if opcode(i) == ACCESS_CHAIN and len(i) > 5 and i[-1] not in m.constants}
    chains = {k: v for k, v in chains.items() if v[1] is not None}
    loads = {i[2] for i in code if opcode(i) == LOAD and i[3] in chains}
    if not loads:
        return data
    ints = {k for k, t in m.types.items() if opcode(t) == 21}
    index_type = {i[2]: i[1] for i in code if len(i) > 2 and i[1] in ints}

    body = []
    for inst in code:
        if opcode(inst) == LOAD and inst[2] in loads:
            chain, vector = chains[inst[3]]
            count = m.types[vector][3]; index = chain[-1]
            pointer = m.value(body, ACCESS_CHAIN, m.ty(32, UNIFORM, vector), *chain[3:-1])
            row = m.value(body, LOAD, vector, pointer, *inst[4:])
            picked = m.value(body, EXTRACT, inst[1], row, count - 1)
            for n in range(count - 2, -1, -1):
                same = m.value(body, IEQUAL, m.boolean, index, m.const(n, index_type[index]))
                value = m.value(body, EXTRACT, inst[1], row, n)
                args = (same, value, picked)
                if n: picked = m.value(body, SELECT, inst[1], *args)
                else: body.append(instruction(SELECT, inst[1], inst[2], *args))   # the load's own ID
        else:
            body.append(inst)   # an access chain left without a use is dead code

    start = next(n for n, i in enumerate(body) if opcode(i) == 54)
    body[start:start] = m.declarations
    words = list(m.header); words[3] = m.next_id
    for inst in body: words.extend(inst)
    return struct.pack(f'<{len(words)}I', *words)
