/**
 * @file glsl_math_utils.h
 * @brief 統一的 GLSL 數學輔助函數生成器
 *
 * 這個文件提供所有 GPU shader 共用的數學函數 GLSL 代碼生成。
 * 所有需要使用 floorDiv, floorMod 等函數的 shader 都應該通過這個文件獲取。
 *
 */

#ifndef CRUST_GPU_GLSL_MATH_UTILS_H
#define CRUST_GPU_GLSL_MATH_UTILS_H

#ifdef CRUST_USE_VULKAN

#include <string>

namespace crust
{
  namespace gpu
  {
    namespace glsl
    {

      // ============================================================================
      // 標誌位，用於追蹤哪些函數已經生成
      // ============================================================================

      /**
       * @brief GLSL 數學函數生成選項
       */
      struct MathUtilsOptions
      {
        bool includeFloorDiv = true;     ///< 包含 floorDivInt, floorModInt
        bool includeIvec4Helper = false; ///< 包含 ivec4GetRP 輔助函數
      };

      // ============================================================================
      // GLSL 數學函數代碼
      // ============================================================================

      /**
       * @brief 生成 floorDiv 和 floorMod 函數
       *
       * 這個實現精確匹配 Java Math.floorDiv 的行為：
       * - 對於正數：與普通除法相同
       * - 對於負數：向負無窮方向取整
       *
       * 例如：
       * - floorDiv(7, 4) = 1  (與 7/4 = 1 相同)
       * - floorDiv(-7, 4) = -2 (不是 -1，因為要向負無窮取整)
       * - floorDiv(-10, 4) = -3
       *
       * @return GLSL 代碼字符串
       */
      inline std::string getFloorDivGLSL()
      {
        return R"GLSL(
// ============================================================================
// floorDiv / floorMod - 向下取整除法和取模
// 精確匹配 Java Math.floorDiv / Math.floorMod 行為
// ============================================================================

int floorDivInt(int a, int b) {
    // 使用位運算實現，避免條件分支
    // 原理：當 a 和 b 異號且有餘數時，需要額外減 1
    int q = a / b;
    int r = a - q * b;
    return q - int((r != 0) && ((r ^ b) < 0));
}

int floorModInt(int a, int b) {
    // 結果始終非負（當 b > 0 時）
    return ((a % b) + b) % b;
}

)GLSL";
      }

      /**
       * @brief 生成 ivec4 動態索引讀取輔助函數
       *
       * GLSL 不支持對 vec4/ivec4 使用動態索引，需要使用分支。
       * 這個輔助函數提供一個乾淨的接口。
       *
       * @return GLSL 代碼字符串
       */
      inline std::string getIvec4HelperGLSL()
      {
        return R"GLSL(
// ============================================================================
// ivec4 動態索引讀取輔助函數
// GLSL 不支持 v[idx] 語法對 vec4 使用動態索引
// ============================================================================

int ivec4Get(ivec4 v, int idx) {
    if (idx == 0) return v.x;
    if (idx == 1) return v.y;
    if (idx == 2) return v.z;
    return v.w;
}

)GLSL";
      }

      /**
       * @brief 生成所有數學輔助函數
       *
       * @param options 生成選項
       * @return GLSL 代碼字符串
       */
      inline std::string getMathUtilsGLSL(const MathUtilsOptions &options = MathUtilsOptions{})
      {
        std::string result;

        if (options.includeFloorDiv)
        {
          result += getFloorDivGLSL();
        }

        if (options.includeIvec4Helper)
        {
          result += getIvec4HelperGLSL();
        }

        return result;
      }

    } // namespace glsl
  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN

#endif // CRUST_GPU_GLSL_MATH_UTILS_H
