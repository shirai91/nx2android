using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    static class BranchElimination
    {
        public static bool RunPass(BasicBlock block)
        {
            if (block.HasBranch && IsRedundantBranch(block, (Operation)block.GetLastOp(), Next(block)))
            {
                block.Branch = null;

                return true;
            }

            return false;
        }

        private static bool IsRedundantBranch(BasicBlock block, Operation current, BasicBlock nextBlock)
        {
            // Here we check that:
            // - The current block ends with a branch.
            // - The next block only contains a branch.
            // - The branch on the next block is unconditional.
            // - Both branches are jumping to the same location.
            // - The target's phis take the same value from both blocks (below).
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

            return current.Dest == next.Dest && SamePhiSources(block.Branch, block, nextBlock);
        }

        // nxnative: the next block is empty only once its copies were propagated into the target's phis. Without its branch the current block
        // falls through into it and the target takes the next block's values on both paths. OCTOPATH TRAVELER's bokeh sprite vertex shader
        // (f4cadf41d03d6cf8: @!P0 SYNC; MOV R6, RZ; MOV R7, RZ; SYNC) then gave every sprite of a merged 2x2 tile size 0, not only three of
        // the four, and drew no bokeh in flat areas (#149; DebugMode, the Apple chain's, keeps the comments that make the next block not empty)
        private static bool SamePhiSources(BasicBlock target, BasicBlock block, BasicBlock nextBlock)
        {
            foreach (INode node in target.Operations)
            {
                if (node is not PhiNode phi)
                {
                    break;
                }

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

                if (!SameOperand(fromBlock, fromNext))
                {
                    return false;
                }
            }

            return true;
        }

        private static bool SameOperand(Operand a, Operand b)
        {
            if (a == null || b == null)
            {
                return a == b;
            }

            return a == b || (a.Type == OperandType.Constant && b.Type == OperandType.Constant && a.Value == b.Value);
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
