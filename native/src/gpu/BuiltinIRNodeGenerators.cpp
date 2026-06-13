/**
 * @file BuiltinIRNodeGenerators.cpp
 * @brief Default IR node generators registered through the plugin registry.
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/BuiltinIRNodeEmitters.h"
#include "gpu/BuiltinIRNodeGenerators.h"
#include "gpu/ir_plugin.h"
#include "generator/density_ir.h"
#include <memory>
#include <mutex>

namespace crust
{
  namespace gpu
  {
    namespace
    {
      using generator::IRNode;
      using generator::IRNodeType;

      class BuiltinDispatchGenerator final : public INodeCodeGenerator
      {
      public:
        using Fn = std::string (*)(const IRNode &, CodeGenContext &);

        BuiltinDispatchGenerator(const char *name, Fn fn) : m_name(name), m_fn(fn) {}

        std::string generate(const IRNode &node, CodeGenContext &ctx) override
        {
          return m_fn(node, ctx);
        }

        std::string getName() const override { return m_name; }

      private:
        std::string m_name;
        Fn m_fn;
      };

      void registerOne(IRNodeType type, const char *name, BuiltinDispatchGenerator::Fn fn)
      {
        NodeGeneratorRegistry::instance().registerGenerator(
            static_cast<uint8_t>(type),
            std::make_shared<BuiltinDispatchGenerator>(name, fn),
            false);
      }
    } // namespace

    void registerDefaultIRNodeGenerators()
    {
      static std::mutex mutex;
      std::lock_guard<std::mutex> lock(mutex);

      registerOne(IRNodeType::Constant, "builtin.Constant", emitConstantNode);
      registerOne(IRNodeType::YClampedGradient, "builtin.YClampedGradient", emitYClampedGradientNode);

      registerOne(IRNodeType::Noise, "builtin.Noise", emitNoiseNode);
      registerOne(IRNodeType::ShiftedNoise, "builtin.ShiftedNoise", emitNoiseNode);
      registerOne(IRNodeType::BlendedNoise, "builtin.BlendedNoise", emitNoiseNode);

      registerOne(IRNodeType::BlendAlpha, "builtin.BlendAlpha", emitBlendAlphaNode);
      registerOne(IRNodeType::BlendOffset, "builtin.BlendOffset", emitBlendOffsetNode);
      registerOne(IRNodeType::EndIsland, "builtin.EndIsland", emitEndIslandNode);

      registerOne(IRNodeType::Abs, "builtin.Abs", emitUnaryNode);
      registerOne(IRNodeType::Square, "builtin.Square", emitUnaryNode);
      registerOne(IRNodeType::Cube, "builtin.Cube", emitUnaryNode);
      registerOne(IRNodeType::HalfNegative, "builtin.HalfNegative", emitUnaryNode);
      registerOne(IRNodeType::QuarterNegative, "builtin.QuarterNegative", emitUnaryNode);
      registerOne(IRNodeType::Squeeze, "builtin.Squeeze", emitUnaryNode);
      registerOne(IRNodeType::Clamp, "builtin.Clamp", emitClampNode);

      registerOne(IRNodeType::Add, "builtin.Add", emitBinaryNode);
      registerOne(IRNodeType::Mul, "builtin.Mul", emitBinaryNode);
      registerOne(IRNodeType::Min, "builtin.Min", emitBinaryNode);
      registerOne(IRNodeType::Max, "builtin.Max", emitBinaryNode);

      registerOne(IRNodeType::RangeChoice, "builtin.RangeChoice", emitRangeChoiceNode);
      registerOne(IRNodeType::Spline, "builtin.Spline", emitSplineNode);
      registerOne(IRNodeType::Shift, "builtin.Shift", emitShiftNode);
      registerOne(IRNodeType::ShiftA, "builtin.ShiftA", emitShiftNode);
      registerOne(IRNodeType::ShiftB, "builtin.ShiftB", emitShiftNode);
      registerOne(IRNodeType::WeirdScaled, "builtin.WeirdScaled", emitWeirdScaledNode);
      registerOne(IRNodeType::BlendDensity, "builtin.BlendDensity", emitBlendDensityNode);

      registerOne(IRNodeType::Interpolated, "builtin.Interpolated", emitInterpolatedNode);
      registerOne(IRNodeType::FlatCache, "builtin.FlatCache", emitCache2DNode);
      registerOne(IRNodeType::Cache2D, "builtin.Cache2D", emitCache2DNode);
      registerOne(IRNodeType::CacheOnce, "builtin.CacheOnce", emitCacheOnceNode);
      registerOne(IRNodeType::CacheAllInCell, "builtin.CacheAllInCell", emitCacheAllInCellNode);

      registerOne(IRNodeType::Beardifier, "builtin.Beardifier", emitBeardifierNode);
      registerOne(IRNodeType::Reference, "builtin.Reference", emitReferenceNode);
      registerOne(IRNodeType::FindTopSurface, "builtin.FindTopSurface", emitFindTopSurfaceNode);
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
