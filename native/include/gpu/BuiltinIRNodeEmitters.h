/**
 * @file BuiltinIRNodeEmitters.h
 * @brief Builtin IR node GLSL emitters used by the default plugin registry.
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "generator/density_ir.h"
#include <string>

namespace crust
{
  namespace gpu
  {
    class CodeGenContext;

    std::string emitConstantNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitYClampedGradientNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitUnaryNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitBinaryNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitClampNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitNoiseNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitRangeChoiceNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitSplineNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitBlendAlphaNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitBlendOffsetNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitShiftNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitWeirdScaledNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitEndIslandNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitReferenceNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitBlendDensityNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitBeardifierNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitFindTopSurfaceNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitCache2DNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitInterpolatedNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitCacheAllInCellNode(const generator::IRNode &node, CodeGenContext &ctx);
    std::string emitCacheOnceNode(const generator::IRNode &node, CodeGenContext &ctx);

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
