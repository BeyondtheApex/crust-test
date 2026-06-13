/**
 * @file glsl_math_utils.h
 * @brief 统一的 GLSL 数学辅助函数配置
 *
 * GLSL 实现已迁移到:
 *   - worldgen/common/math/floor_div.glsl
 *   - worldgen/common/math/ivec4.glsl
 *
 * 使用方式: 在 GLSL 代码中使用 #include 引入
 */

#ifndef CRUST_GPU_GLSL_MATH_UTILS_H
#define CRUST_GPU_GLSL_MATH_UTILS_H

#ifdef CRUST_USE_VULKAN

namespace crust
{
  namespace gpu
  {
    namespace glsl
    {

      /**
       * @brief GLSL 数学函数生成选项 (保留用于向后兼容)
       */
      struct MathUtilsOptions
      {
        bool includeFloorDiv = true;
        bool includeIvec4Helper = false;
      };

    } // namespace glsl
  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN

#endif // CRUST_GPU_GLSL_MATH_UTILS_H
