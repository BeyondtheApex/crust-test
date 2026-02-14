/**
 * @file IRCacheAnalyzer.cpp
 * @brief 統一緩存分析系統實現
 */

#include "gpu/IRCacheAnalyzer.h"
#include "gpu/GpuCommon.h"
#include <functional>
#include <algorithm>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // Cache2DAnalysisResult 實現
    // ============================================================================

    int Cache2DAnalysisResult::findSlot(IRType ir, uint32_t nodeIndex, uint8_t noiseTypeHint) const
    {
      // 1. 快速路徑：標準噪聲 (noiseTypeHint 0-6)
      if (noiseTypeHint != 255 && noiseTypeHint < STANDARD_CACHE2D_COUNT)
      {
        return static_cast<int>(noiseTypeHint);
      }

      // 2. 查找自定義緩存
      for (const auto &entry : customEntries)
      {
        for (const auto &ref : entry.references)
        {
          if (ref.irType == ir && ref.nodeIndex == nodeIndex)
          {
            return static_cast<int>(entry.slotIndex);
          }
        }
      }

      return -1; // 未找到
    }

    // ============================================================================
    // Cache3DAnalysisResult 實現
    // ============================================================================

    int Cache3DAnalysisResult::findInterpSlot(IRType ir, uint32_t nodeIndex) const
    {
      for (const auto &entry : interpEntries)
      {
        if (entry.irType == ir && entry.nodeIndex == nodeIndex)
        {
          return static_cast<int>(entry.slotIndex);
        }
      }
      return -1;
    }

    int Cache3DAnalysisResult::findCacheAllSlot(IRType ir, uint32_t nodeIndex) const
    {
      for (const auto &entry : cacheAllEntries)
      {
        if (entry.irType == ir && entry.nodeIndex == nodeIndex)
        {
          return static_cast<int>(entry.slotIndex);
        }
      }
      return -1;
    }

    int Cache3DAnalysisResult::findFirstInterpSlotForIR(IRType ir) const
    {
      for (const auto &entry : interpEntries)
      {
        if (entry.irType == ir)
        {
          return static_cast<int>(entry.slotIndex);
        }
      }
      return -1;
    }

    bool Cache3DAnalysisResult::hasInterpNode(IRType ir) const
    {
      return findFirstInterpSlotForIR(ir) >= 0;
    }

    // ============================================================================
    // IRCacheAnalyzer 實現
    // ============================================================================

    bool IRCacheAnalyzer::analyze(const IRSet &irSet)
    {
      m_irSet = irSet;
      m_cache2dResult = Cache2DAnalysisResult{};
      m_cache3dResult = Cache3DAnalysisResult{};
      m_subtreeHashToSlot.clear();

      GPU_LOG_INFO("[IRCacheAnalyzer] Starting analysis of NoiseRouter IRs");

      // ========================================================================
      // 第一遍：計算每個 IR 的噪聲偏移量
      // ========================================================================
      uint32_t currentNoiseOffset = 0;
      for (int i = 0; i < static_cast<int>(IRType::COUNT); i++)
      {
        IRType irType = static_cast<IRType>(i);
        const auto *ir = irSet.get(irType);

        m_cache2dResult.irNoiseOffsets[i] = currentNoiseOffset;

        if (ir)
        {
          currentNoiseOffset += static_cast<uint32_t>(ir->noiseData.size());
          GPU_LOG_DEBUG("[IRCacheAnalyzer] IR %d noise offset: %u (count: %zu)",
                        i, m_cache2dResult.irNoiseOffsets[i], ir->noiseData.size());
        }
      }

      // ========================================================================
      // 第二遍：分析所有 IR 的 Cache2D/FlatCache 節點
      // 注意：只跳過 Phase3 直接採樣 IR (Aquifer + VeinGap)
      // VeinToggle 和 VeinRidged 有 Interpolated 節點，需要分析
      // ========================================================================
      for (int i = 0; i < static_cast<int>(IRType::COUNT); i++)
      {
        IRType irType = static_cast<IRType>(i);

        // 跳過 Phase3 直接採樣 IR (Aquifer + VeinGap)
        if (isPhase3IRType(irType))
        {
          GPU_LOG_DEBUG("[IRCacheAnalyzer] Skipping Phase3 direct-sample IR %d for cache analysis", i);
          continue;
        }

        const auto *ir = irSet.get(irType);
        if (ir)
        {
          analyzeCache2DNodes(ir, irType);
        }
      }

      // ========================================================================
      // 第三遍：分析所有 IR 的 3D 緩存節點 (Interpolated / CacheAllInCell)
      // 注意：只跳過 Phase3 直接採樣 IR
      // VeinToggle 和 VeinRidged 包含 Interpolated 節點，需要分析
      // ========================================================================
      uint32_t interpSlotIndex = 0;
      uint32_t cacheAllSlotIndex = 0;

      for (int i = 0; i < static_cast<int>(IRType::COUNT); i++)
      {
        IRType irType = static_cast<IRType>(i);

        // 跳過 Phase3 直接採樣 IR
        if (isPhase3IRType(irType))
        {
          continue;
        }

        const auto *ir = irSet.get(irType);
        if (ir)
        {
          analyze3DCacheNodes(ir, irType, interpSlotIndex, cacheAllSlotIndex);
        }
      }

      // 日誌輸出
      GPU_LOG_INFO("[IRCacheAnalyzer] Analysis complete:");
      GPU_LOG_INFO("  - Total noise count: %u", currentNoiseOffset);
      GPU_LOG_INFO("  - Custom Cache2D: %zu (slot %d-%d)",
                   m_cache2dResult.customEntries.size(),
                   BUILTIN_CACHE2D_COUNT,
                   BUILTIN_CACHE2D_COUNT + static_cast<int>(m_cache2dResult.customEntries.size()) - 1);
      GPU_LOG_INFO("  - Interpolated: %zu", m_cache3dResult.interpEntries.size());
      GPU_LOG_INFO("  - CacheAllInCell: %zu", m_cache3dResult.cacheAllEntries.size());

      return true;
    }

    void IRCacheAnalyzer::analyzeCache2DNodes(const generator::DensityIR *ir, IRType irType)
    {
      using namespace generator;

      for (uint32_t i = 0; i < ir->nodes.size(); i++)
      {
        const IRNode &node = ir->nodes[i];

        // 只處理 FlatCache 和 Cache2D 節點
        if (node.type != IRNodeType::FlatCache && node.type != IRNodeType::Cache2D)
        {
          continue;
        }

        // 跳過已知的標準噪聲 (由 noiseTypeHint 標記)
        if (node.noiseTypeHint != 255 && node.noiseTypeHint < STANDARD_CACHE2D_COUNT)
        {
          // 標準噪聲，不需要加入自定義列表
          continue;
        }

        // 計算子樹 hash 進行去重
        uint64_t hash = computeSubtreeHash(ir, node.child1);

        // 檢查是否已存在
        auto it = m_subtreeHashToSlot.find(hash);
        if (it != m_subtreeHashToSlot.end())
        {
          // 已存在，添加引用
          uint32_t existingSlot = it->second;
          for (auto &entry : m_cache2dResult.customEntries)
          {
            if (entry.slotIndex == existingSlot)
            {
              entry.references.push_back({irType, i});
              break;
            }
          }
        }
        else
        {
          // 新的 Cache2D 子樹
          uint32_t newSlot = BUILTIN_CACHE2D_COUNT + static_cast<uint32_t>(m_cache2dResult.customEntries.size());
          m_subtreeHashToSlot[hash] = newSlot;

          CustomCache2DEntry entry;
          entry.slotIndex = newSlot;
          entry.subtreeHash = hash;
          entry.debugName = guessNoiseName(ir, node.child1);
          entry.sourceIR = irType;
          entry.sourceNodeIndex = i;
          entry.sourceChildIndex = node.child1;
          entry.references.push_back({irType, i});

          m_cache2dResult.customEntries.push_back(entry);

          GPU_LOG_DEBUG("[IRCacheAnalyzer] New custom Cache2D: slot=%d, ir=%d, node=%d, name='%s'",
                        newSlot, static_cast<int>(irType), i, entry.debugName.c_str());
        }
      }
    }

    void IRCacheAnalyzer::analyze3DCacheNodes(const generator::DensityIR *ir, IRType irType,
                                              uint32_t &interpSlotIndex,
                                              uint32_t &cacheAllSlotIndex)
    {
      using namespace generator;

      for (uint32_t i = 0; i < ir->nodes.size(); i++)
      {
        const IRNode &node = ir->nodes[i];

        switch (node.type)
        {
        case IRNodeType::Interpolated:
        {
          InterpolatedEntry entry;
          entry.slotIndex = interpSlotIndex++;
          entry.irType = irType;
          entry.nodeIndex = i;
          m_cache3dResult.interpEntries.push_back(entry);
          break;
        }

        case IRNodeType::CacheAllInCell:
        {
          CacheAllEntry entry;
          entry.slotIndex = cacheAllSlotIndex++;
          entry.irType = irType;
          entry.nodeIndex = i;
          m_cache3dResult.cacheAllEntries.push_back(entry);
          break;
        }

        default:
          break;
        }
      }
    }

    uint64_t IRCacheAnalyzer::computeSubtreeHash(const generator::DensityIR *ir, uint32_t nodeIndex) const
    {
      using namespace generator;

      if (nodeIndex >= ir->nodes.size())
      {
        return 0;
      }

      const IRNode &node = ir->nodes[nodeIndex];

      // 組合節點類型和類型特定數據
      uint64_t hash = static_cast<uint64_t>(node.type);

      // 遞歸處理子節點
      auto combineHash = [](uint64_t h1, uint64_t h2) -> uint64_t
      {
        return h1 ^ (h2 * 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
      };

      if (node.child1 != 0xFFFFFFFF)
      {
        hash = combineHash(hash, computeSubtreeHash(ir, node.child1));
      }
      if (node.child2 != 0xFFFFFFFF)
      {
        hash = combineHash(hash, computeSubtreeHash(ir, node.child2));
      }
      if (node.child3 != 0xFFFFFFFF)
      {
        hash = combineHash(hash, computeSubtreeHash(ir, node.child3));
      }
      if (node.child4 != 0xFFFFFFFF)
      {
        hash = combineHash(hash, computeSubtreeHash(ir, node.child4));
      }

      // 對於噪聲節點，包含噪聲索引
      if (node.type == IRNodeType::Noise || node.type == IRNodeType::ShiftedNoise)
      {
        hash = combineHash(hash, static_cast<uint64_t>(node.data.noise.noiseIndex));
      }

      // 對於常量節點，包含值
      if (node.type == IRNodeType::Constant)
      {
        uint64_t valueBits;
        memcpy(&valueBits, &node.data.constant.value, sizeof(double));
        hash = combineHash(hash, valueBits);
      }

      return hash;
    }

    std::string IRCacheAnalyzer::guessNoiseName(const generator::DensityIR *ir, uint32_t nodeIndex) const
    {
      using namespace generator;

      if (nodeIndex >= ir->nodes.size())
      {
        return "unknown";
      }

      const IRNode &node = ir->nodes[nodeIndex];

      switch (node.type)
      {
      case IRNodeType::ShiftedNoise:
        return "shifted_noise_" + std::to_string(nodeIndex);

      case IRNodeType::Noise:
        return "noise_" + std::to_string(node.data.noise.noiseIndex);

      case IRNodeType::Add:
        return "add_" + std::to_string(nodeIndex);

      case IRNodeType::Mul:
        return "mul_" + std::to_string(nodeIndex);

      case IRNodeType::Cache2D:
      case IRNodeType::FlatCache:
        if (node.child1 != 0xFFFFFFFF)
        {
          return "cache_" + guessNoiseName(ir, node.child1);
        }
        return "cache_" + std::to_string(nodeIndex);

      default:
        return "expr_" + std::to_string(nodeIndex);
      }
    }

    bool IRCacheAnalyzer::getCustomCache2DSource(uint32_t index,
                                                 const generator::DensityIR **outIR,
                                                 uint32_t *outNodeIndex) const
    {
      if (index >= m_cache2dResult.customEntries.size())
      {
        return false;
      }

      const auto &entry = m_cache2dResult.customEntries[index];
      *outIR = m_irSet.get(entry.sourceIR);
      *outNodeIndex = entry.sourceChildIndex; // 返回 FlatCache 的子節點索引

      return *outIR != nullptr;
    }

    std::unique_ptr<generator::DensityIR> IRCacheAnalyzer::createMergedNoiseIR() const
    {
      using namespace generator;

      auto mergedIR = std::make_unique<DensityIR>();

      // 遍歷所有 IR，合併噪聲數據
      // 策略：按 IR 順序直接追加（允許重複，保證正確性）
      for (size_t i = 0; i < static_cast<size_t>(IRType::COUNT); ++i)
      {
        const DensityIR *ir = m_irSet.get(static_cast<IRType>(i));
        if (!ir)
          continue;

        // 合併 NormalNoiseData
        for (const auto &noise : ir->noiseData)
        {
          mergedIR->noiseData.push_back(noise);
        }

        // 合併 BlendedNoiseData
        for (const auto &blended : ir->blendedNoiseData)
        {
          mergedIR->blendedNoiseData.push_back(blended);
        }

        // 合併 EndIslandData
        for (const auto &endIsland : ir->endIslandData)
        {
          mergedIR->endIslandData.push_back(endIsland);
        }

        // 合併 PerlinSimplexData
        for (const auto &perlinSimplex : ir->perlinSimplexData)
        {
          mergedIR->perlinSimplexData.push_back(perlinSimplex);
        }

        // 合併 Spline 數據
        for (const auto &spline : ir->splines)
        {
          mergedIR->splines.push_back(spline);
        }
      }

      GPU_LOG_INFO("[IRCacheAnalyzer] 合併 IR 完成: "
                   "noise=%zu, blended=%zu, endIsland=%zu, perlinSimplex=%zu, splines=%zu",
                   mergedIR->noiseData.size(),
                   mergedIR->blendedNoiseData.size(),
                   mergedIR->endIslandData.size(),
                   mergedIR->perlinSimplexData.size(),
                   mergedIR->splines.size());

      return mergedIR;
    }

  } // namespace gpu
} // namespace crust
