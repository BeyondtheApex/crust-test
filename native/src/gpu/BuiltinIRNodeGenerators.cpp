/**
 * @file BuiltinIRNodeGenerators.cpp
 * @brief Default IR node generators registered through the plugin registry.
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/BuiltinIRNodeGenerators.h"
#include "gpu/ir_plugin.h"
#include "generator/density_ir.h"
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>

namespace crust
{
  namespace gpu
  {
    namespace
    {
      using generator::IRNode;
      using generator::IRNodeType;

      class ConstantGenerator final : public INodeCodeGenerator
      {
      public:
        std::string generate(const IRNode &node, CodeGenContext &ctx) override
        {
          std::string var = ctx.newTempVar();
          std::ostringstream oss;
          oss << std::fixed << std::setprecision(8) << node.data.constant.value;
          ctx.emit("    float " + var + " = " + oss.str() + ";");
          return var;
        }

        std::string getName() const override { return "builtin.Constant"; }
      };

      class YClampedGradientGenerator final : public INodeCodeGenerator
      {
      public:
        std::string generate(const IRNode &node, CodeGenContext &ctx) override
        {
          std::string var = ctx.newTempVar();
          const float fromY = static_cast<float>(node.data.yGradient.fromY);
          const float toY = static_cast<float>(node.data.yGradient.toY);
          const float fromVal = static_cast<float>(node.data.yGradient.fromValue);
          const float toVal = static_cast<float>(node.data.yGradient.toValue);

          std::ostringstream oss;
          oss << std::fixed << std::setprecision(6);
          oss << "    float " << var << " = mix("
              << fromVal << ", " << toVal << ", "
              << "clamp((y - " << fromY << ") / " << (toY - fromY) << ", 0.0, 1.0));";
          ctx.emit(oss.str());
          return var;
        }

        std::string getName() const override { return "builtin.YClampedGradient"; }
      };

      class UnaryGenerator final : public INodeCodeGenerator
      {
      public:
        std::string generate(const IRNode &node, CodeGenContext &ctx) override
        {
          std::string inputVar = ctx.visitChild(node.child1);
          std::string var = ctx.newTempVar();

          std::string op;
          switch (node.type)
          {
          case IRNodeType::Abs:
            op = "abs(" + inputVar + ")";
            break;
          case IRNodeType::Square:
            op = inputVar + " * " + inputVar;
            break;
          case IRNodeType::Cube:
            op = inputVar + " * " + inputVar + " * " + inputVar;
            break;
          case IRNodeType::HalfNegative:
            op = "(" + inputVar + " < 0.0 ? " + inputVar + " * 0.5 : " + inputVar + ")";
            break;
          case IRNodeType::QuarterNegative:
            op = "(" + inputVar + " < 0.0 ? " + inputVar + " * 0.25 : " + inputVar + ")";
            break;
          case IRNodeType::Squeeze:
          {
            std::string d = "clamp(" + inputVar + ", -1.0, 1.0)";
            op = "(" + d + " * 0.5 - " + d + " * " + d + " * " + d + " / 24.0)";
            break;
          }
          default:
            op = inputVar;
            break;
          }

          ctx.emit("    float " + var + " = " + op + ";");
          return var;
        }

        std::string getName() const override { return "builtin.Unary"; }
      };

      class BinaryGenerator final : public INodeCodeGenerator
      {
      public:
        std::string generate(const IRNode &node, CodeGenContext &ctx) override
        {
          std::string leftVar = ctx.visitChild(node.child1);
          std::string rightVar = ctx.visitChild(node.child2);
          std::string var = ctx.newTempVar();

          std::string op;
          switch (node.type)
          {
          case IRNodeType::Add:
            op = leftVar + " + " + rightVar;
            break;
          case IRNodeType::Mul:
            op = leftVar + " * " + rightVar;
            break;
          case IRNodeType::Min:
            op = "min(" + leftVar + ", " + rightVar + ")";
            break;
          case IRNodeType::Max:
            op = "max(" + leftVar + ", " + rightVar + ")";
            break;
          default:
            op = leftVar;
            break;
          }

          ctx.emit("    float " + var + " = " + op + ";");
          return var;
        }

        std::string getName() const override { return "builtin.Binary"; }
      };

      class ClampGenerator final : public INodeCodeGenerator
      {
      public:
        std::string generate(const IRNode &node, CodeGenContext &ctx) override
        {
          std::string inputVar = ctx.visitChild(node.child1);
          std::string var = ctx.newTempVar();
          std::ostringstream oss;
          oss << std::fixed << std::setprecision(8);
          oss << "    float " << var << " = clamp(" << inputVar
              << ", " << node.data.clamp.minValue
              << ", " << node.data.clamp.maxValue << ");";
          ctx.emit(oss.str());
          return var;
        }

        std::string getName() const override { return "builtin.Clamp"; }
      };

      class RangeChoiceGenerator final : public INodeCodeGenerator
      {
      public:
        std::string generate(const IRNode &node, CodeGenContext &ctx) override
        {
          std::string inputVar = ctx.visitChild(node.child1);
          std::string inRangeVar = ctx.visitChild(node.child2);
          std::string outRangeVar = ctx.visitChild(node.child3);
          std::string var = ctx.newTempVar();

          std::ostringstream oss;
          oss << std::fixed << std::setprecision(8);
          oss << "    float " << var << " = (" << inputVar
              << " >= " << node.data.rangeChoice.minInclusive
              << " && " << inputVar << " < " << node.data.rangeChoice.maxExclusive
              << ") ? " << inRangeVar << " : " << outRangeVar << ";";
          ctx.emit(oss.str());
          return var;
        }

        std::string getName() const override { return "builtin.RangeChoice"; }
      };

      void registerOne(IRNodeType type, std::shared_ptr<INodeCodeGenerator> generator)
      {
        NodeGeneratorRegistry::instance().registerGenerator(
            static_cast<uint8_t>(type),
            std::move(generator),
            false);
      }
    } // namespace

    void registerDefaultIRNodeGenerators()
    {
      static std::mutex mutex;
      std::lock_guard<std::mutex> lock(mutex);

      auto &registry = NodeGeneratorRegistry::instance();
      if (registry.hasGenerator(static_cast<uint8_t>(IRNodeType::Constant)) &&
          registry.hasGenerator(static_cast<uint8_t>(IRNodeType::YClampedGradient)) &&
          registry.hasGenerator(static_cast<uint8_t>(IRNodeType::Squeeze)) &&
          registry.hasGenerator(static_cast<uint8_t>(IRNodeType::Max)) &&
          registry.hasGenerator(static_cast<uint8_t>(IRNodeType::RangeChoice)))
      {
        return;
      }

      {
        auto unary = std::make_shared<UnaryGenerator>();
        auto binary = std::make_shared<BinaryGenerator>();

        registerOne(IRNodeType::Constant, std::make_shared<ConstantGenerator>());
        registerOne(IRNodeType::YClampedGradient, std::make_shared<YClampedGradientGenerator>());

        registerOne(IRNodeType::Abs, unary);
        registerOne(IRNodeType::Square, unary);
        registerOne(IRNodeType::Cube, unary);
        registerOne(IRNodeType::HalfNegative, unary);
        registerOne(IRNodeType::QuarterNegative, unary);
        registerOne(IRNodeType::Squeeze, unary);

        registerOne(IRNodeType::Add, binary);
        registerOne(IRNodeType::Mul, binary);
        registerOne(IRNodeType::Min, binary);
        registerOne(IRNodeType::Max, binary);

        registerOne(IRNodeType::Clamp, std::make_shared<ClampGenerator>());
        registerOne(IRNodeType::RangeChoice, std::make_shared<RangeChoiceGenerator>());
      }
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
