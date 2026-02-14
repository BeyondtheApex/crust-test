/**
 * @file IRCacheAnalyzer.h
 * @brief 統一緩存分析系統 - 分析所有 IR 的緩存節點並建立全局映射
 *
 * =============================================================================
 * 設計原理
 * =============================================================================
 *
 * 問題：
 * - Minecraft 的 NoiseRouter 有 15 個 DensityFunction (IR)
 * - 這些 IR 共享許多 FlatCache/Cache2D 子樹（如 continentalness、erosion 等）
 * - GPU 需要知道「某個 IR 的某個 FlatCache 節點對應緩存的哪個 slot」
 *
 * 解決方案：
 * - 全局分析所有 15 個 IR，識別所有 Cache2D 子樹
 * - 對相同子樹去重，分配唯一的 slot
 * - 編譯時查表生成正確的緩存讀取代碼
 *
 * =============================================================================
 * Cache2DPool 布局
 * =============================================================================
 *
 * Slot 0-6:   標準 2D 噪聲 (temperature, vegetation, continentalness, erosion, ridges, shift_x, shift_z)
 * Slot 7-10:  Large Biomes (可選)
 * Slot 11+:   自定義 Cache2D (從 IR 分析得到)
 *
 * =============================================================================
 */

#ifndef CRUST_IR_CACHE_ANALYZER_H
#define CRUST_IR_CACHE_ANALYZER_H

#include "generator/density_ir.h"
#include <vector>
#include <unordered_map>
#include <memory>
#include <string>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // IR 類型枚舉
    // ============================================================================

    /**
     * @brief NoiseRouter 中的 DensityFunction 類型
     *
     * 對應 Java CrustWorld.VEIRType 枚舉：
     * - 0-6: 2D 噪聲 (Temperature, Vegetation, Continentalness, Erosion, Ridges, ShiftX, ShiftZ)
     * - 7: PreliminarySurfaceLevel (Java 稱為 INITIAL_DENSITY)
     * - 8-9: Aquifer 相關 (LavaNoise, Floodedness)
     * - 10-12: 額外 Aquifer (BarrierNoise, FluidSpread, ???)
     * - 13-15: OreVein (VeinToggle, VeinRidged, VeinGap)
     * - FinalDensity: 主密度函數 (densityIR_)
     */
    enum class IRType : uint8_t
    {
      // 2D 噪聲 (用於生物群系，與 VE Cache2DGrid 對應)
      Temperature = 0,
      Vegetation = 1, // = Humidity
      Continentalness = 2,
      Erosion = 3,
      Ridges = 4,
      ShiftX = 5,
      ShiftZ = 6,

      // 表面高度 (2D)
      PreliminarySurfaceLevel = 7, // Java: INITIAL_DENSITY

      // Aquifer 相關 (用於水下生成)
      LavaNoise = 8,
      Floodedness = 9,
      BarrierNoise = 10,
      FluidSpread = 11,

      // OreVein 礦脈 (用於礦脈生成)
      VeinToggle = 12,
      VeinRidged = 13,
      VeinGap = 14,

      // 主密度函數
      FinalDensity = 15,

      // 3D Climate 函數 (depth 用於 biome 查詢)
      Depth = 16,

      COUNT = 17
    };

    /**
     * @brief 判斷是否為 Phase3 直接採樣 IR 類型
     *
     * Phase3 直接採樣 IR 是那些在 Phase3 Block Generation 階段直接從 NoiseData
     * 採樣計算的 IR，它們沒有 Interpolated 節點包裝，網格與插值階段不匹配。
     *
     * 注意：veinToggle 和 veinRidged 雖然用於 OreVein 計算，但它們被
     * yLimitedInterpolatable() 包裝，包含 Interpolated 節點。
     * 這些 IR 在 Phase 2 計算完整的 DensityFunction，輸出到多通道採樣網格。
     *
     * Phase3 直接採樣 IR:
     * - Aquifer 相關: LavaNoise, Floodedness, BarrierNoise, FluidSpread (無 Interpolated)
     * - OreVein 相關: 只有 VeinGap (無 Interpolated)
     *
     * Phase2 多通道輸出 IR:
     * - VeinToggle: yLimitedInterpolatable(noise(ORE_VEININESS)) → channel 1
     * - VeinRidged: 包含 yLimitedInterpolatable(noise(ORE_VEIN_A/B)) → channel 2
     *
     * @param irType IR 類型
     * @return 如果是 Phase3 直接採樣 IR 返回 true
     */
    constexpr bool isPhase3IRType(IRType irType)
    {
      // Aquifer 相關 (IRType 8-11): LavaNoise, Floodedness, BarrierNoise, FluidSpread
      // 只有 VeinGap (IRType 14) 是 Phase3 直接採樣
      // VeinToggle (12) 和 VeinRidged (13) 在 Phase 2 計算，輸出到採樣網格
      return (irType >= IRType::LavaNoise && irType <= IRType::FluidSpread) ||
             (irType == IRType::VeinGap);
    }

    // ============================================================================
    // 標準噪聲常量
    // ============================================================================

    /// 標準 2D 噪聲數量 (slot 0-6)
    constexpr uint32_t STANDARD_CACHE2D_COUNT = 7;

    /// Large Biomes 噪聲數量 (slot 7-10, 可選)
    constexpr uint32_t LARGE_BIOMES_CACHE2D_COUNT = 4;

    /// 內建 2D 噪聲總數
    constexpr uint32_t BUILTIN_CACHE2D_COUNT = STANDARD_CACHE2D_COUNT + LARGE_BIOMES_CACHE2D_COUNT;

    // ============================================================================
    // 分析結果結構
    // ============================================================================

    /**
     * @brief Cache2D 節點引用位置
     */
    struct Cache2DReference
    {
      IRType irType;      ///< 來自哪個 IR
      uint32_t nodeIndex; ///< 節點在 IR 中的索引
    };

    /**
     * @brief 自定義 Cache2D 條目
     */
    struct CustomCache2DEntry
    {
      uint32_t slotIndex;    ///< 在 Cache2DPool 中的位置 (11+)
      uint64_t subtreeHash;  ///< 子樹的唯一標識
      std::string debugName; ///< 調試用名稱

      // 源 IR 位置 (用於編譯計算函數)
      IRType sourceIR;
      uint32_t sourceNodeIndex;
      uint32_t sourceChildIndex; ///< FlatCache 的子節點索引

      // 所有引用位置
      std::vector<Cache2DReference> references;
    };

    /**
     * @brief Cache2D 分析結果
     */
    struct Cache2DAnalysisResult
    {
      // 自定義 Cache2D 條目 (slot 11+)
      std::vector<CustomCache2DEntry> customEntries;

      // IR 噪聲偏移量 (用於編譯時索引映射)
      // irNoiseOffsets[IRType] = 該 IR 在合併 noiseData 中的起始索引
      uint32_t irNoiseOffsets[static_cast<size_t>(IRType::COUNT)] = {0};

      // 總 Cache2D 數量 (BUILTIN + custom)
      uint32_t totalCount() const
      {
        return BUILTIN_CACHE2D_COUNT + static_cast<uint32_t>(customEntries.size());
      }

      /**
       * @brief 獲取指定 IR 的噪聲偏移量
       */
      uint32_t getNoiseOffset(IRType irType) const
      {
        return irNoiseOffsets[static_cast<size_t>(irType)];
      }

      /**
       * @brief 查找給定 IR 節點的 Cache2D slot
       * @param ir IR 類型
       * @param nodeIndex 節點索引
       * @param noiseTypeHint 節點的 noiseTypeHint (用於標準噪聲快速查找)
       * @return slot index, 或 -1 如果不在緩存中
       */
      int findSlot(IRType ir, uint32_t nodeIndex, uint8_t noiseTypeHint) const;
    };

    /**
     * @brief Interpolated 緩存條目
     */
    struct InterpolatedEntry
    {
      uint32_t slotIndex; ///< 在 Interpolated SSBO 中的位置
      IRType irType;      ///< 來自哪個 IR
      uint32_t nodeIndex; ///< 節點在 IR 中的索引
    };

    /**
     * @brief CacheAllInCell 緩存條目
     */
    struct CacheAllEntry
    {
      uint32_t slotIndex;
      IRType irType;
      uint32_t nodeIndex;
    };

    /**
     * @brief 3D 緩存分析結果
     */
    struct Cache3DAnalysisResult
    {
      std::vector<InterpolatedEntry> interpEntries;
      std::vector<CacheAllEntry> cacheAllEntries;

      int findInterpSlot(IRType ir, uint32_t nodeIndex) const;
      int findCacheAllSlot(IRType ir, uint32_t nodeIndex) const;

      /**
       * @brief 查找指定 IR 類型的第一個 Interpolated 槽位
       *
       * 用於通用化處理：任何 IR 如果包含 Interpolated 節點，
       * 都可以通過此方法獲取其槽位索引，然後從 Interpolated Cache 讀取。
       *
       * @param ir IR 類型
       * @return 槽位索引，如果該 IR 沒有 Interpolated 節點則返回 -1
       */
      int findFirstInterpSlotForIR(IRType ir) const;

      /**
       * @brief 檢查指定 IR 是否有 Interpolated 節點
       */
      bool hasInterpNode(IRType ir) const;
    };

    // ============================================================================
    // IRCacheAnalyzer 類
    // ============================================================================

    /**
     * @brief IR 集合輸入
     */
    struct IRSet
    {
      const generator::DensityIR *irs[static_cast<size_t>(IRType::COUNT)];

      const generator::DensityIR *get(IRType type) const
      {
        return irs[static_cast<size_t>(type)];
      }

      void set(IRType type, const generator::DensityIR *ir)
      {
        irs[static_cast<size_t>(type)] = ir;
      }
    };

    /**
     * @brief 統一緩存分析器
     *
     * 分析所有 15 個 IR，建立全局緩存映射表。
     *
     * 使用流程：
     * 1. 創建實例
     * 2. 調用 analyze() 分析所有 IR
     * 3. VEExecutor 使用 getCache2DResult() 確定要計算哪些緩存
     * 4. IRCompiler 使用結果查找 FlatCache 的 slot
     */
    class IRCacheAnalyzer
    {
    public:
      IRCacheAnalyzer() = default;
      ~IRCacheAnalyzer() = default;

      /**
       * @brief 分析所有 IR，建立緩存映射
       * @param irSet 15 個 IR 的集合
       * @return 是否成功
       */
      bool analyze(const IRSet &irSet);

      /**
       * @brief 獲取 Cache2D 分析結果
       */
      const Cache2DAnalysisResult &getCache2DResult() const { return m_cache2dResult; }

      /**
       * @brief 獲取 3D 緩存分析結果
       */
      const Cache3DAnalysisResult &getCache3DResult() const { return m_cache3dResult; }

      /**
       * @brief 獲取 IR 集合
       */
      const IRSet &getIRSet() const { return m_irSet; }

      /**
       * @brief 獲取自定義 Cache2D 數量
       */
      uint32_t getCustomCache2DCount() const
      {
        return static_cast<uint32_t>(m_cache2dResult.customEntries.size());
      }

      /**
       * @brief 獲取需要編譯的自定義 Cache2D IR
       * @param index 自定義緩存索引 (0-based)
       * @param outIR 輸出 IR 指針
       * @param outNodeIndex 輸出節點索引
       * @return 是否成功
       */
      bool getCustomCache2DSource(uint32_t index,
                                  const generator::DensityIR **outIR,
                                  uint32_t *outNodeIndex) const;

      /**
       * @brief 創建合併後的噪聲 IR
       *
       * 合併所有 IR 的噪聲數據，用於 GPU 上傳。
       * @return 合併後的 IR (調用者負責釋放)
       */
      std::unique_ptr<generator::DensityIR> createMergedNoiseIR() const;

    private:
      // 分析單個 IR 的 Cache2D 節點
      void analyzeCache2DNodes(const generator::DensityIR *ir, IRType irType);

      // 分析單個 IR 的 3D 緩存節點
      void analyze3DCacheNodes(const generator::DensityIR *ir, IRType irType,
                               uint32_t &interpSlotIndex,
                               uint32_t &cacheAllSlotIndex);

      // 計算子樹 hash
      uint64_t computeSubtreeHash(const generator::DensityIR *ir, uint32_t nodeIndex) const;

      // 猜測噪聲名稱 (用於調試)
      std::string guessNoiseName(const generator::DensityIR *ir, uint32_t nodeIndex) const;

      // IR 集合
      IRSet m_irSet{};

      // 分析結果
      Cache2DAnalysisResult m_cache2dResult;
      Cache3DAnalysisResult m_cache3dResult;

      // 用於去重的 hash 映射
      std::unordered_map<uint64_t, uint32_t> m_subtreeHashToSlot;
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_IR_CACHE_ANALYZER_H
