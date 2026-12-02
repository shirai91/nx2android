using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System;
using System.Collections.Generic;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    static class BranchElimination
    {
        public static bool RunPass(BasicBlock block, bool keepPhiBranches = false)
        {
            if (block.HasBranch && IsRedundantBranch((Operation)block.GetLastOp(), Next(block)) && !(keepPhiBranches && PhisDiffer(block, Next(block))))
            {
                block.Branch = null;

                return true;
            }

            return false;
        }

        private static bool IsRedundantBranch(Operation current, BasicBlock nextBlock)
        {
            // Here we check that:
            // - The current block ends with a branch.
            // - The next block only contains a branch.
            // - The branch on the next block is unconditional.
            // - Both branches are jumping to the same location.
            // In this case, the branch on the current block can be removed,
            // as the next block is going to jump to the same place anyway.

            if (nextBlock?.Operations.First?.Value is not Operation next)
            {
                return false;
            }

            if (next.Inst != Instruction.Branch)
            {
                return false;
            }

            return current.Dest == next.Dest;
        }

        // nxnative (IGpuAccessor.QueryKeepBranchesIntoDifferingPhis, game profile option, default off): the branch is not redundant when a phi at its target takes
        // a different value from this block than from the next block. Copy propagation can leave the next block with only its branch (its predicate stores folded
        // into the phi), and the removed edge then took the next block's values. STAR OCEAN First Departure R's alpha test (fragment shader 6651c2603050a0a1): each
        // compare case's "@!P1 BRA" to the SYNC was removed, the fall-through "P0 = P1 = false" always ran, and the river was discarded in full
        private static bool PhisDiffer(BasicBlock block, BasicBlock nextBlock)
        {
            if (nextBlock == null)
            {
                return false;
            }

            for (LinkedListNode<INode> node = block.Branch.Operations.First; node?.Value is PhiNode phi; node = node.Next)
            {
                Operand fromBlock = null;
                Operand fromNext = null;

                for (int index = 0; index < phi.SourcesCount; index++)
                {
                    if (phi.GetBlock(index) == block)
                    {
                        fromBlock = phi.GetSource(index);
                    }
                    else if (phi.GetBlock(index) == nextBlock)
                    {
                        fromNext = phi.GetSource(index);
                    }
                }

                if (fromBlock != null && !SameValue(fromBlock, fromNext))
                {
                    return true;
                }
            }

            return false;
        }

        private static bool SameValue(Operand a, Operand b)
        {
            return a == b || (b != null && a.Type == OperandType.Constant && b.Type == OperandType.Constant && a.Value == b.Value);
        }

        private static BasicBlock Next(BasicBlock block)
        {
            block = block.Next;

            while (block != null && block.Operations.Count == 0)
            {
                if (block.HasBranch)
                {
                    throw new InvalidOperationException("Found a bogus empty block that \"ends with a branch\".");
                }

                block = block.Next;
            }

            return block;
        }
    }
}
