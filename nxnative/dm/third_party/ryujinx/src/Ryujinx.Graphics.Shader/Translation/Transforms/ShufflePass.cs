using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation.Optimizations;
using System.Collections.Generic;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Translation.Transforms
{
    class ShufflePass : ITransformPass
    {
        public static bool IsEnabled(IGpuAccessor gpuAccessor, ShaderStage stage, TargetLanguage targetLanguage, FeatureFlags usedFeatures)
        {
            return usedFeatures.HasFlag(FeatureFlags.Shuffle);
        }

        public static LinkedListNode<INode> RunPass(TransformContext context, LinkedListNode<INode> node)
        {
            Operation operation = (Operation)node.Value;

            HelperFunctionName functionName = operation.Inst switch
            {
                Instruction.Shuffle => HelperFunctionName.Shuffle,
                Instruction.ShuffleDown => HelperFunctionName.ShuffleDown,
                Instruction.ShuffleUp => HelperFunctionName.ShuffleUp,
                Instruction.ShuffleXor => HelperFunctionName.ShuffleXor,
                _ => HelperFunctionName.Invalid,
            };

            if (functionName == HelperFunctionName.Invalid || operation.SourcesCount != 3 || operation.DestsCount != 2)
            {
                return node;
            }

            if (TryReplaceWithQuadBroadcast(context, node, operation) is LinkedListNode<INode> quadNode)
            {
                return quadNode;
            }

            int functionId = context.Hfm.GetOrCreateShuffleFunctionId(functionName, context.GpuAccessor.QueryHostSubgroupSize());

            Operand result = operation.GetDest(0);
            Operand valid = operation.GetDest(1);
            Operand value = operation.GetSource(0);
            Operand index = operation.GetSource(1);
            Operand mask = operation.GetSource(2);

            operation.Dest = null;

            Operand[] callArgs = [Const(functionId), value, index, mask, valid];

            LinkedListNode<INode> newNode = node.List.AddBefore(node, new Operation(Instruction.Call, 0, result, callArgs));

            Utils.DeleteNode(node, operation);

            return newNode;
        }

        // nx2android: a fragment shader's SHFL.IDX that reads a fixed lane of its own pixel quad is a quad broadcast. NVN's compiler writes ddx / ddy of a value it
        // needs in both directions that way (two lanes read, then FSWZADD). At a triangle's edge those lanes are helper invocations, and Vulkan promises them
        // to derivatives and quad operations only, not to a subgroup shuffle: Turnip did not run them, so Tales of Berseria Remastered's shadow map shader
        // (963fd24765ae7c14, depth plus a slope bias from such a ddx / ddy) wrote garbage along every triangle edge and the sun shone through in dashed lines.
        private static LinkedListNode<INode> TryReplaceWithQuadBroadcast(TransformContext context, LinkedListNode<INode> node, Operation operation)
        {
            Operand index = operation.GetSource(1);
            Operand mask = operation.GetSource(2);

            if (operation.Inst != Instruction.Shuffle ||
                context.Stage != ShaderStage.Fragment ||
                !context.GpuAccessor.QueryHostSupportsQuadBroadcast() ||
                index.Type != OperandType.Constant ||
                mask.Type != OperandType.Constant)
            {
                return null;
            }

            // The segment mask keeps the lane's own bits 2-4, the index gives bits 0-1; a lane past the clamp is the helper function's "not valid" case.
            int lane = index.Value & 3;

            if (((mask.Value >> 8) & 0x1f) != 0x1c || lane > (mask.Value & 3))
            {
                return null;
            }

            Operand result = operation.GetDest(0);
            Operand valid = operation.GetDest(1);
            Operand value = operation.GetSource(0);

            operation.Dest = null;

            LinkedListNode<INode> newNode = node.List.AddBefore(node, new Operation(Instruction.QuadBroadcast, result, value, Const(lane)));

            if (valid != null)
            {
                newNode = node.List.AddAfter(newNode, new Operation(Instruction.Copy, valid, Const(IrConsts.True)));
            }

            Utils.DeleteNode(node, operation);

            return newNode;
        }
    }
}
