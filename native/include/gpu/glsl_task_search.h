/**
 * @file glsl_task_search.h
 * @brief 統一的任務查找 GLSL 代碼生成
 *
 * 提供所有 Phase 共用的任務查找邏輯：
 * - Phase 1 (Interp)
 * - Phase 1.5 (Biome)
 * - Phase 2 (Density Calculation)
 * - Phase 2.5 (Aquifer Grid)
 * - Phase 3 (Block Generation)
 *
 * 支持兩種模式：
 * 1. 動態遮罩 (默認): 使用二分查找 O(log N)
 * 2. 統一遮罩: 使用直接除法 O(1)，需在編譯時指定 pointsPerTask
 *
 * 統一遮罩優化原理：
 * 當所有任務的工作量相同 (如固定 sectionMask) 時，
 * 可以直接用 globalId / pointsPerTask 計算任務索引，避免二分查找。
 */

#pragma once

#include <string>
#include <sstream>
#include <cstdint>

namespace crust
{
  namespace gpu
  {
    namespace glsl
    {

      /**
       * @brief 任務查找配置
       *
       * 控制任務索引查找的實現方式：
       * - 動態模式 (useUniformMask = false): 使用二分查找
       * - 統一遮罩模式 (useUniformMask = true): 使用直接除法
       */
      struct TaskSearchConfig
      {
        bool useUniformMask = false; ///< 是否使用統一遮罩（固定任務大小）
        uint32_t pointsPerTask = 0;  ///< 每個任務的點數 (僅 useUniformMask=true 時有效)

        /// 創建動態模式配置（使用二分查找）
        static TaskSearchConfig dynamic() { return {false, 0}; }

        /// 創建統一遮罩模式配置（使用直接除法）
        static TaskSearchConfig uniform(uint32_t points) { return {true, points}; }
      };

      /**
       * @brief 生成二分查找函數的 GLSL 代碼
       *
       * 此函數在 PrefixSum 數組中查找 globalId 對應的任務索引。
       * 使用標準上界二分查找算法。
       *
       * 假設的 SSBO 結構:
       * ```glsl
       * layout(...) readonly buffer PrefixSumSSBO {
       *     uint taskCount;
       *     uint totalItems;
       *     uint prefixSum[];
       * } uPrefixSum;
       * ```
       *
       * @return GLSL 函數代碼字符串
       */
      inline std::string getBinarySearchGLSL()
      {
        return R"GLSL(
// ============================================================================
// 統一二分查找函數 (所有 Phase 共用)
// ============================================================================
// 找到任務索引 i 使得 prefixSum[i] <= globalId < prefixSum[i+1]
// 
// 複雜度: O(log N), 其中 N = taskCount
// 
// 前提條件:
//   - prefixSum[0] = 0
//   - prefixSum[taskCount] = totalItems
//   - prefixSum 單調遞增
// ============================================================================

uint binarySearchTask(uint globalId) {
    uint left = 0u;
    uint right = uPrefixSum.taskCount;
    
    while (left < right) {
        uint mid = (left + right) >> 1u;
        if (uPrefixSum.prefixSum[mid + 1u] <= globalId) {
            left = mid + 1u;
        } else {
            right = mid;
        }
    }
    return left;
}

)GLSL";
      }

      /**
       * @brief 生成支持 Shared Memory 優化的 Group-Level 二分查找 GLSL 代碼
       *
       * 此版本使用 Shared Memory 讓工作組的第一個線程執行查找，
       * 其他線程共享結果，減少全局內存訪問。
       *
       * @param sharedVarPrefix 共享變量前綴 (例如 "s_" 或 "shared_")
       * @return GLSL 代碼字符串
       */
      inline std::string getBinarySearchWithSharedMemoryGLSL(const std::string &sharedVarPrefix = "s_")
      {
        std::ostringstream ss;

        ss << "// ============================================================================\n";
        ss << "// Group-Level 二分查找 (使用 Shared Memory 優化)\n";
        ss << "// ============================================================================\n\n";

        // Shared Memory 聲明
        ss << "shared uint " << sharedVarPrefix << "taskIdx;           // 工作組起始任務索引\n";
        ss << "shared uint " << sharedVarPrefix << "taskEndGlobalId;   // 當前任務的結束 globalId\n\n";

        // 二分查找函數
        ss << getBinarySearchGLSL();

        // Helper: 執行 Group-Level 查找
        ss << "// 執行 Group-Level 查找 (由 Thread 0 調用)\n";
        ss << "void groupLevelTaskSearch(uint groupStartGlobalId) {\n";
        ss << "    if (gl_LocalInvocationID.x == 0u) {\n";
        ss << "        " << sharedVarPrefix << "taskIdx = binarySearchTask(groupStartGlobalId);\n";
        ss << "        " << sharedVarPrefix << "taskEndGlobalId = uPrefixSum.prefixSum[" << sharedVarPrefix << "taskIdx + 1u];\n";
        ss << "    }\n";
        ss << "    barrier();\n";
        ss << "}\n\n";

        // Helper: 處理跨任務邊界
        ss << "// 處理跨任務邊界 (當 globalId 超出當前任務範圍時)\n";
        ss << "uint resolveTaskBoundary(uint globalId, uint initialTaskIdx) {\n";
        ss << "    uint taskIdx = initialTaskIdx;\n";
        ss << "    while (taskIdx < uPrefixSum.taskCount && globalId >= uPrefixSum.prefixSum[taskIdx + 1u]) {\n";
        ss << "        taskIdx++;\n";
        ss << "    }\n";
        ss << "    return taskIdx;\n";
        ss << "}\n\n";

        return ss.str();
      }

      /**
       * @brief 生成 PrefixSum SSBO 布局 GLSL 代碼
       *
       * @param binding SSBO 綁定點
       * @param setIndex Descriptor Set 索引
       * @param bufferName SSBO 名稱 (默認 "uPrefixSum")
       * @return GLSL 代碼字符串
       */
      inline std::string getPrefixSumSSBOLayoutGLSL(
          uint32_t binding,
          uint32_t setIndex = 0,
          const std::string &bufferName = "uPrefixSum")
      {
        std::ostringstream ss;

        ss << "// PrefixSum SSBO 布局\n";
        ss << "layout(std430, set = " << setIndex << ", binding = " << binding << ") readonly buffer PrefixSumSSBO {\n";
        ss << "    uint taskCount;    // 任務總數\n";
        ss << "    uint totalItems;   // 總工作項數 (用於邊界檢查)\n";
        ss << "    uint prefixSum[];  // 前綴和數組 [taskCount + 1]\n";
        ss << "} " << bufferName << ";\n\n";

        return ss.str();
      }

      /**
       * @brief 生成直接計算任務索引的 GLSL 代碼 (統一遮罩模式)
       *
       * 當所有任務的工作量相同時，可以直接用除法計算任務索引，
       * 複雜度 O(1)，無需二分查找。
       *
       * @param pointsPerTask 每個任務的點數 (必須 > 0)
       * @return GLSL 函數代碼字符串
       */
      inline std::string getDirectIndexGLSL(uint32_t pointsPerTask)
      {
        std::ostringstream ss;

        ss << R"GLSL(
// ============================================================================
// 直接計算任務索引 (統一遮罩模式)
// ============================================================================
// 當所有任務工作量相同時，直接用除法計算，O(1) 複雜度
// ============================================================================

)GLSL";

        ss << "const uint POINTS_PER_TASK = " << pointsPerTask << "u;\n\n";

        ss << R"GLSL(uint binarySearchTask(uint globalId) {
    return globalId / POINTS_PER_TASK;
}

)GLSL";

        return ss.str();
      }

      /**
       * @brief 根據配置生成任務查找 GLSL 代碼
       *
       * 這是統一入口函數，根據 TaskSearchConfig 自動選擇實現：
       * - 動態模式: 生成二分查找代碼
       * - 統一遮罩模式: 生成直接除法代碼
       *
       * @param config 任務查找配置
       * @return GLSL 函數代碼字符串
       */
      inline std::string getTaskSearchGLSL(const TaskSearchConfig &config)
      {
        if (config.useUniformMask && config.pointsPerTask > 0)
        {
          return getDirectIndexGLSL(config.pointsPerTask);
        }
        return getBinarySearchGLSL();
      }

      /**
       * @brief 根據配置生成 PrefixSum SSBO 布局 GLSL 代碼 (可選)
       *
       * 統一遮罩模式下仍然需要 PrefixSum SSBO 來獲取 taskCount 和 totalItems，
       * 但不會使用 prefixSum 數組進行查找。
       *
       * @param config 任務查找配置
       * @param binding SSBO 綁定點
       * @param setIndex Descriptor Set 索引
       * @param bufferName SSBO 名稱
       * @return GLSL 代碼字符串
       */
      inline std::string getPrefixSumSSBOLayoutGLSL(
          const TaskSearchConfig &config,
          uint32_t binding,
          uint32_t setIndex = 0,
          const std::string &bufferName = "uPrefixSum")
      {
        std::ostringstream ss;

        if (config.useUniformMask)
        {
          // 統一遮罩模式下，可以使用簡化的 SSBO 布局（不需要 prefixSum 數組）
          ss << "// PrefixSum SSBO 布局 (統一遮罩模式 - 簡化版)\n";
          ss << "layout(std430, set = " << setIndex << ", binding = " << binding << ") readonly buffer PrefixSumSSBO {\n";
          ss << "    uint taskCount;    // 任務總數\n";
          ss << "    uint totalItems;   // 總工作項數 (用於邊界檢查)\n";
          ss << "    uint prefixSum[];  // 未使用 (統一遮罩模式下)\n";
          ss << "} " << bufferName << ";\n\n";
        }
        else
        {
          // 動態模式下，需要完整的 prefixSum 數組
          ss << "// PrefixSum SSBO 布局\n";
          ss << "layout(std430, set = " << setIndex << ", binding = " << binding << ") readonly buffer PrefixSumSSBO {\n";
          ss << "    uint taskCount;    // 任務總數\n";
          ss << "    uint totalItems;   // 總工作項數 (用於邊界檢查)\n";
          ss << "    uint prefixSum[];  // 前綴和數組 [taskCount + 1]\n";
          ss << "} " << bufferName << ";\n\n";
        }

        return ss.str();
      }

      // ============================================================================
      // 模組化 Shared Memory 實現 (各階段可組合使用)
      // ============================================================================

      /**
       * @brief 生成 Shared Memory 變量聲明 (僅聲明，不含函數)
       *
       * 統一命名為 s_taskIdx 和 s_taskStartOffset
       *
       * @return GLSL 聲明代碼
       */
      inline std::string getSharedMemoryDeclGLSL()
      {
        return R"GLSL(
// === Shared Memory: 工作組級別任務查找 ===
shared uint s_taskIdx;          // 工作組起始任務索引
shared uint s_taskStartOffset;  // 當前任務的起始偏移量

)GLSL";
      }

      /**
       * @brief 生成 Group-Level 查找代碼片段 (用於 main 函數內)
       *
       * 此代碼執行以下操作:
       * 1. Thread 0 執行二分查找，存入 shared memory
       * 2. barrier() 同步
       * 3. 各線程從 shared memory 讀取初始任務索引
       *
       * 假設:
       * - binarySearchTask() 函數已定義
       * - s_taskIdx, s_taskStartOffset 已聲明
       * - globalId 變量已定義
       *
       * @param globalIdVar 全局 ID 變量名 (默認 "globalId")
       * @return GLSL 代碼片段
       */
      inline std::string getGroupLevelSearchCodeGLSL(const std::string &globalIdVar = "globalId")
      {
        std::ostringstream ss;

        ss << "    // === Group-Level Binary Search ===\n";
        ss << "    // 工作組的第一個線程執行二分查找，結果存入 shared memory\n";
        ss << "    uint groupStartGlobalId = gl_WorkGroupID.x * gl_WorkGroupSize.x;\n";
        ss << "    if (gl_LocalInvocationID.x == 0u) {\n";
        ss << "        s_taskIdx = binarySearchTask(groupStartGlobalId);\n";
        ss << "        s_taskStartOffset = uPrefixSum.prefixSum[s_taskIdx];\n";
        ss << "    }\n";
        ss << "    barrier();\n\n";

        return ss.str();
      }

      /**
       * @brief 生成跨任務邊界處理代碼 (用於 main 函數內)
       *
       * 大多數線程使用 shared memory 中的任務索引，
       * 只有跨任務邊界的線程需要額外線性查找。
       *
       * @param globalIdVar 全局 ID 變量名
       * @param taskIdxVar 輸出的任務索引變量名
       * @return GLSL 代碼片段
       */
      inline std::string getTaskBoundaryResolveCodeGLSL(
          const std::string &globalIdVar = "globalId",
          const std::string &taskIdxVar = "taskIdx")
      {
        std::ostringstream ss;

        ss << "    // === 跨界處理 ===\n";
        ss << "    // 大多數線程不會進入循環 (任務 pointCount >> workGroupSize)\n";
        ss << "    uint " << taskIdxVar << " = s_taskIdx;\n";
        ss << "    while (" << taskIdxVar << " < uPrefixSum.taskCount && " << globalIdVar << " >= uPrefixSum.prefixSum[" << taskIdxVar << " + 1u]) {\n";
        ss << "        " << taskIdxVar << "++;\n";
        ss << "    }\n";
        ss << "    uint taskStartOffset = uPrefixSum.prefixSum[" << taskIdxVar << "];\n\n";

        return ss.str();
      }

      /**
       * @brief 生成完整的 Shared Memory 任務查找代碼 (聲明 + 函數 + 使用模板)
       *
       * 這是一個便捷函數，組合了所有必要的代碼：
       * - Shared Memory 聲明
       * - 二分查找函數
       * - (不含 main 內代碼，各階段自行調用 getGroupLevelSearchCodeGLSL)
       *
       * @return GLSL 代碼
       */
      inline std::string getSharedMemoryTaskSearchGLSL()
      {
        std::ostringstream ss;

        ss << getSharedMemoryDeclGLSL();
        ss << getBinarySearchGLSL();

        return ss.str();
      }

      /**
       * @brief 生成統一遮罩模式下的 Shared Memory 代碼
       *
       * 統一遮罩模式下，任務索引可以直接計算，但仍使用 shared memory
       * 確保工作組內一致性，避免多餘的除法計算。
       *
       * @param pointsPerTask 每個任務的點數
       * @return GLSL 代碼
       */
      inline std::string getSharedMemoryUniformMaskGLSL(uint32_t pointsPerTask)
      {
        std::ostringstream ss;

        ss << "// === Shared Memory: 統一遮罩模式 ===\n";
        ss << "shared uint s_taskIdx;\n";
        ss << "shared uint s_taskStartOffset;\n\n";

        ss << "const uint POINTS_PER_TASK = " << pointsPerTask << "u;\n\n";

        ss << R"GLSL(
// 統一遮罩模式: 直接計算任務索引 O(1)
uint binarySearchTask(uint globalId) {
    return globalId / POINTS_PER_TASK;
}

)GLSL";

        return ss.str();
      }

      /**
       * @brief 根據配置生成完整的 Shared Memory 任務查找代碼
       *
       * @param config 任務查找配置
       * @return GLSL 代碼
       */
      inline std::string getSharedMemoryTaskSearchGLSL(const TaskSearchConfig &config)
      {
        if (config.useUniformMask && config.pointsPerTask > 0)
        {
          return getSharedMemoryUniformMaskGLSL(config.pointsPerTask);
        }
        return getSharedMemoryTaskSearchGLSL();
      }

    } // namespace glsl
  } // namespace gpu
} // namespace crust
