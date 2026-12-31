using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System;
using System.Collections.Generic;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    // nxnative, DM_SHADER_LMEM_HANDLES=1 (set by a game profile; off by default): texture and image handles that pass through the shader's local memory.
    // NVN's compiler can spill a handle it read from c[2] to l[] (STL) and read it back (LDL) right before the texture instruction. BindlessElimination finds a handle
    // only by following SSA values, which stop at a local memory load, so such an access found no c[2] word and was removed. Hogwarts Legacy's Niagara GPU particle
    // shaders lost their particle data reads that way (c8974ea070ce1208: a spell effect left a bright disc on screen).
    // The pass replaces the handle of a bindless access, when it is a load of l[] at a constant offset, by the c[2] word that word of l[] can hold: the set of values
    // a word can hold is the union of what every store to it writes, followed through phis and through further loads of l[] (a worklist over offsets, so chains and
    // cycles of spills end). It acts only when that set is exactly one c[2] texture word. An undefined value (a path with no store) adds nothing: the hardware would read
    // an unwritten word there. Any store at a computed address makes every word unknown, so the shader keeps the old path.
    // The local memory is shared by the shader's functions, so a function's own stores are the whole set only when no other function of the shader stores to l[]
    // (soleWriter, found by TranslatorContext before the functions are optimized). Helper functions that later passes add never use l[].
    static class LocalMemoryHandles
    {
        internal static readonly bool Enabled = Environment.GetEnvironmentVariable("DM_SHADER_LMEM_HANDLES") == "1";

        // The functions of a shader (indices into cfgs) whose code stores to the shader's local memory
        public static HashSet<int> FindWriters(ControlFlowGraph[] cfgs, int localMemoryId)
        {
            HashSet<int> writers = new();

            for (int function = 0; function < cfgs.Length && localMemoryId >= 0; function++)
            {
                foreach (BasicBlock block in cfgs[function].Blocks)
                {
                    foreach (INode node in block.Operations)
                    {
                        if (node is Operation operation && operation.Inst == Instruction.Store && IsLocalMemory(operation, localMemoryId))
                        {
                            writers.Add(function);
                        }
                    }
                }
            }

            return writers;
        }

        // Whether function is the only function of the shader that stores to l[] (writers from FindWriters; null when the pass is off)
        public static bool IsSoleWriter(HashSet<int> writers, int function)
        {
            return writers != null && writers.Count == 1 && writers.Contains(function);
        }

        public static void RunPass(BasicBlock[] blocks, ResourceManager resourceManager, IGpuAccessor gpuAccessor, bool soleWriter)
        {
            int localMemoryId = resourceManager.LocalMemoryId;

            if (localMemoryId < 0 || !soleWriter || !TryCollectStores(blocks, localMemoryId, out Dictionary<int, List<Operand>> storesByOffset))
            {
                return;
            }

            int replaced = 0;

            foreach (BasicBlock block in blocks)
            {
                foreach (INode node in block.Operations)
                {
                    if (node is not TextureOperation texOp || (texOp.Flags & TextureFlags.Bindless) == 0)
                    {
                        continue;
                    }

                    if (ConstantOffsetLoad(texOp.GetSource(0), localMemoryId) is int offset && SingleWord(offset, storesByOffset, localMemoryId) is Operand word)
                    {
                        texOp.SetSource(0, word);
                        replaced++;
                    }
                }
            }

            if (replaced != 0)
            {
                gpuAccessor.Log($"Texture handles read back from local memory: {replaced}.");
            }
        }

        private static bool IsLocalMemory(Operation operation, int localMemoryId)
        {
            return operation.StorageKind == StorageKind.LocalMemory && operation.SourcesCount != 0 &&
                   operation.GetSource(0).Type == OperandType.Constant && operation.GetSource(0).Value == localMemoryId;
        }

        // Every value stored at each constant offset of l[]; false when a store's address is not a constant (it may write any word)
        private static bool TryCollectStores(BasicBlock[] blocks, int localMemoryId, out Dictionary<int, List<Operand>> storesByOffset)
        {
            storesByOffset = new();

            foreach (BasicBlock block in blocks)
            {
                foreach (INode node in block.Operations)
                {
                    if (node is not Operation store || store.Inst != Instruction.Store || !IsLocalMemory(store, localMemoryId))
                    {
                        continue;
                    }

                    // The (memory, offset, value) form of a local memory store
                    if (store.SourcesCount != 3 || store.GetSource(1).Type != OperandType.Constant)
                    {
                        return false;
                    }

                    int offset = store.GetSource(1).Value;

                    if (!storesByOffset.TryGetValue(offset, out List<Operand> values))
                    {
                        values = new List<Operand>();
                        storesByOffset.Add(offset, values);
                    }

                    values.Add(store.GetSource(2));
                }
            }

            return storesByOffset.Count != 0;
        }

        // The offset of l[] that value was loaded from, when it is a (memory, constant offset) load of l[]
        private static int? ConstantOffsetLoad(Operand value, int localMemoryId)
        {
            if (value.AsgOp is Operation load && load.Inst == Instruction.Load && IsLocalMemory(load, localMemoryId) &&
                load.SourcesCount == 2 && load.GetSource(1).Type == OperandType.Constant)
            {
                return load.GetSource(1).Value;
            }

            return null;
        }

        // The one c[2] texture word that the l[] word at offset can hold, or null when it can hold anything else, several words, or nothing stored
        private static Operand SingleWord(int offset, Dictionary<int, List<Operand>> storesByOffset, int localMemoryId)
        {
            Operand word = null;
            HashSet<int> seen = new() { offset };
            Queue<int> offsets = new();
            offsets.Enqueue(offset);

            while (offsets.Count != 0)
            {
                if (!storesByOffset.TryGetValue(offsets.Dequeue(), out List<Operand> values))
                {
                    return null;   // a word of l[] nothing stores to
                }

                foreach (Operand value in values)
                {
                    foreach (Operand leaf in BindlessElimination.PhiLeaves(value))
                    {
                        if (leaf.Type == OperandType.Undefined)
                        {
                            continue;
                        }

                        if (BindlessElimination.IsTableWord(leaf))
                        {
                            if (word != null && word.Value != leaf.Value)
                            {
                                return null;
                            }

                            word = leaf;
                        }
                        else if (ConstantOffsetLoad(leaf, localMemoryId) is int next)
                        {
                            if (seen.Add(next))
                            {
                                offsets.Enqueue(next);
                            }
                        }
                        else
                        {
                            return null;
                        }
                    }
                }
            }

            return word;
        }
    }
}
