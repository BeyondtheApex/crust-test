/**
 * @file glsl_task_search.h
 * @brief 任务查找配置结构 (CPU 端)
 *
 * GLSL 实现已迁移到:
 *   - worldgen/common/task_search/binary_search.glsl
 *   - worldgen/common/task_search/shared_memory.glsl
 *   - worldgen/common/task_search/group_level.glsl.in
 *   - worldgen/common/task_search/fixed_size_group_level.glsl.in
 *
 * 使用方式: 在 GLSL 代码中使用 #include 引入
 */

#ifndef CRUST_GPU_GLSL_TASK_SEARCH_H
#define CRUST_GPU_GLSL_TASK_SEARCH_H

#include <cstdint>

namespace crust
{
  namespace gpu
  {
    namespace glsl
    {

      /**
       * @brief 任务查找配置
       */
      struct TaskSearchConfig
      {
        bool useUniformMask = false;
        uint32_t pointsPerTask = 0;

        static TaskSearchConfig dynamic() { return {false, 0}; }

        static TaskSearchConfig uniform(uint32_t points) { return {true, points}; }
      };

      inline bool isPowerOfTwo(uint32_t n)
      {
        return n > 0 && (n & (n - 1)) == 0;
      }

      inline uint32_t log2PowerOfTwo(uint32_t n)
      {
        uint32_t result = 0;
        while (n > 1)
        {
          n >>= 1;
          result++;
        }
        return result;
      }

    } // namespace glsl
  } // namespace gpu
} // namespace crust

#endif // CRUST_GPU_GLSL_TASK_SEARCH_H
