/**
 * @file biome_bvh_test_glsl.h
 * @brief Legacy standalone BiomeBVH test shader generator.
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "gpu/biome_bvh_glsl.h"
#include <string>

namespace crust
{
  namespace gpu
  {

    inline std::string getBiomeBVHTestShader(int maxStackSize = 32)
    {
      return std::string(R"GLSL(#version 450

layout(local_size_x = 64) in;

layout(set = 0, binding = 0) readonly buffer InputData {
    int climates[];
} uInput;

layout(set = 0, binding = 1) writeonly buffer OutputData {
    uint biomeIds[];
} uOutput;

#define BVH_BINDING_BASE 2
#define BVH_MAX_STACK_SIZE )GLSL") + std::to_string(maxStackSize) + R"GLSL(
#include "worldgen/common/biome/bvh.glsl.in"

void main() {
    uint idx = gl_GlobalInvocationID.x;

    int climate[7];
    climate[0] = uInput.climates[idx * 7u + 0u];
    climate[1] = uInput.climates[idx * 7u + 1u];
    climate[2] = uInput.climates[idx * 7u + 2u];
    climate[3] = uInput.climates[idx * 7u + 3u];
    climate[4] = uInput.climates[idx * 7u + 4u];
    climate[5] = uInput.climates[idx * 7u + 5u];
    climate[6] = uInput.climates[idx * 7u + 6u];

    uOutput.biomeIds[idx] = findBiomeBVH(climate);
}
)GLSL";
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
