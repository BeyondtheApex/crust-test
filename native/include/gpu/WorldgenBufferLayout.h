/**
 * @file WorldgenBufferLayout.h
 * @brief Buffer sizes, strides, and bindings derived from WorldgenPipelineSpec.
 */

#pragma once

#include "gpu/FlatTaskStructures.h"
#include "gpu/WorldgenPipelineSpec.h"
#include "memory/SectionData.h"
#include <cstddef>
#include <cstdint>
#include <string>

namespace crust
{
  namespace gpu
  {
    static_assert(WorldgenRules::BLOCKS_PER_SECTION == SectionBatchABI::BLOCKS_PER_OUTPUT_SECTION,
                  "WorldgenBufferLayout block stride must match Section output ABI");
    static_assert(WorldgenRules::BIOME_SAMPLES_PER_SECTION ==
                      SectionBatchABI::BIOME_SAMPLES_PER_OUTPUT_SECTION,
                  "WorldgenBufferLayout biome stride must match Section output ABI");

    struct WorldgenDescriptorBindings
    {
      struct Phase1
      {
        static constexpr uint32_t TASKS = 0;
        static constexpr uint32_t PREFIX_SUM = 1;
        static constexpr uint32_t INTERP_OUTPUT = 2;
        static constexpr uint32_t REGION_POOL = 3;
        static constexpr uint32_t GLOBAL_CONFIG = 4;
        static constexpr uint32_t COLUMN_INFO = 5;
      };

      struct Phase2
      {
        static constexpr uint32_t TASKS = 0;
        static constexpr uint32_t PREFIX_SUM = 1;
        static constexpr uint32_t COLUMN_INFO = 2;
        static constexpr uint32_t INTERP_INPUT = 3;
        static constexpr uint32_t REGION_POOL = 4;
        static constexpr uint32_t DENSITY_OUTPUT = 5;
        static constexpr uint32_t GLOBAL_CONFIG = 6;
        static constexpr uint32_t CACHE_ALL_IN_CELL = 7;
      };

      struct Phase3
      {
        static constexpr uint32_t DENSITY_INPUT = 1;
        static constexpr uint32_t BLOCK_OUTPUT = 2;
        static constexpr uint32_t REGION_POOL = 3;
        static constexpr uint32_t TASKS = 6;
        static constexpr uint32_t PREFIX_SUM = 7;
        static constexpr uint32_t AQUIFER_GRID = 8;
        static constexpr uint32_t COLUMN_INFO = 9;
      };

      struct Biome
      {
        static constexpr uint32_t TASKS = 0;
        static constexpr uint32_t PREFIX_SUM = 1;
        static constexpr uint32_t COLUMN_INFO = 2;
        static constexpr uint32_t REGION_POOL = 3;
        static constexpr uint32_t OUTPUT = 4;
        static constexpr uint32_t GLOBAL_CONFIG = 5;
        static constexpr uint32_t BVH = 6;
      };

      struct Aquifer
      {
        static constexpr uint32_t TASKS = 0;
        static constexpr uint32_t PREFIX_SUM = 1;
        static constexpr uint32_t OUTPUT = 2;
        static constexpr uint32_t REGION_POOL = 3;
        static constexpr uint32_t NOISE_DATA = 4;
        static constexpr uint32_t COLUMN_INFO = 5;
      };
    };

    struct WorldgenBufferLayout
    {
      uint32_t sectionsPerColumn = 0;
      uint32_t blocksPerSection = WorldgenRules::BLOCKS_PER_SECTION;
      uint32_t biomeSamplesPerSection = WorldgenRules::BIOME_SAMPLES_PER_SECTION;
      uint32_t biomePaletteCapacity = WorldgenRules::BIOME_PALETTE_CAPACITY;

      size_t sectionOutputStride = SECTION_TOTAL_SIZE;
      size_t sectionBlockOffset = SectionOffsets::BLOCK_DATA;
      size_t sectionBlockBytes = SECTION_BLOCK_DATA_SIZE;
      size_t sectionLightBytes = SECTION_LIGHT_DATA_SIZE;

      uint32_t maxColumnsPerBatch = 0;
      uint32_t maxSectionsPerBatch = 0;
      size_t maxSectionOutputBytes = 0;

      uint32_t densityValuesPerSection = WorldgenRules::BLOCKS_PER_SECTION;
      uint32_t densityChannelCount = 1;
      size_t densityChannelStrideBytes = 0;
      size_t densityOutputBytes = 0;

      size_t blockOutputBytes = 0;
      size_t blockStagingBytes = 0;

      size_t phase1TaskBytes = 0;
      size_t phase1PrefixSumBytes = 0;
      size_t phase2TaskBytes = 0;
      size_t phase2PrefixSumBytes = 0;
      size_t phase3TaskBytes = 0;
      size_t phase3PrefixSumBytes = 0;
      size_t columnInfoBytes = 0;
      size_t biomeTaskBytes = 0;
      size_t biomePrefixSumBytes = 0;

      static WorldgenBufferLayout fromSpec(const WorldgenPipelineSpec &spec)
      {
        WorldgenBufferLayout layout;
        layout.sectionsPerColumn = static_cast<uint32_t>(spec.sectionsPerColumn());
        layout.blocksPerSection = WorldgenRules::BLOCKS_PER_SECTION;
        layout.biomeSamplesPerSection = WorldgenRules::BIOME_SAMPLES_PER_SECTION;
        layout.biomePaletteCapacity = WorldgenRules::BIOME_PALETTE_CAPACITY;

        layout.sectionOutputStride = SECTION_TOTAL_SIZE;
        layout.sectionBlockOffset = SectionOffsets::BLOCK_DATA;
        layout.sectionBlockBytes = SECTION_BLOCK_DATA_SIZE;
        layout.sectionLightBytes = SECTION_LIGHT_DATA_SIZE;

        layout.maxColumnsPerBatch = spec.maxColumnsPerBatch;
        layout.maxSectionsPerBatch = spec.maxSectionsPerBatch;
        layout.maxSectionOutputBytes = layout.maxSectionsPerBatch * layout.sectionOutputStride;

        layout.densityValuesPerSection = WorldgenRules::BLOCKS_PER_SECTION;
        layout.densityChannelCount = spec.densityOutputChannelCount;
        layout.densityChannelStrideBytes =
            layout.densityValuesPerSection * layout.maxSectionsPerBatch * sizeof(float);
        layout.densityOutputBytes = layout.densityChannelStrideBytes * layout.densityChannelCount;

        layout.blockOutputBytes = layout.maxSectionsPerBatch * layout.blocksPerSection * sizeof(uint16_t);
        layout.blockStagingBytes = layout.blockOutputBytes;

        layout.phase1TaskBytes = layout.maxColumnsPerBatch * COLUMN_INTERP_TASK_SIZE;
        layout.phase1PrefixSumBytes = prefixSumBytes(layout.maxColumnsPerBatch);
        layout.phase2TaskBytes = layout.maxSectionsPerBatch * SECTION_DENSITY_TASK_SIZE;
        layout.phase2PrefixSumBytes = prefixSumBytes(layout.maxSectionsPerBatch);
        layout.phase3TaskBytes = layout.maxSectionsPerBatch * SECTION_BLOCK_TASK_SIZE;
        layout.phase3PrefixSumBytes = prefixSumBytes(layout.maxSectionsPerBatch);
        layout.columnInfoBytes = layout.maxColumnsPerBatch * COLUMN_INFO_SIZE;
        layout.biomeTaskBytes = layout.maxSectionsPerBatch * BIOME_SECTION_TASK_SIZE;
        layout.biomePrefixSumBytes = prefixSumBytes(layout.maxSectionsPerBatch);
        return layout;
      }

      static constexpr size_t prefixSumBytes(uint32_t maxTasks)
      {
        return (2u + static_cast<size_t>(maxTasks) + 1u) * sizeof(uint32_t);
      }

      size_t densityChannelStrideFloats() const
      {
        return static_cast<size_t>(densityValuesPerSection) * maxSectionsPerBatch;
      }

      size_t densityOutputBytesFor(uint32_t channelCount) const
      {
        return densityChannelStrideFloats() * channelCount * sizeof(float);
      }

      size_t phase1InterpBytes(uint32_t cellCountXZ, uint32_t activeCellCountY, uint32_t interpNodeCount) const
      {
        const size_t cornersPerColumn =
            static_cast<size_t>(cellCountXZ + 1u) *
            static_cast<size_t>(cellCountXZ + 1u) *
            static_cast<size_t>(activeCellCountY + 1u);
        return cornersPerColumn * maxColumnsPerBatch * interpNodeCount * sizeof(float);
      }

      size_t cacheAllInCellBytes(uint32_t cacheAllNodeCount, size_t floatsPerNode) const
      {
        return static_cast<size_t>(cacheAllNodeCount) * floatsPerNode * maxColumnsPerBatch * sizeof(float);
      }

      bool validate(const WorldgenPipelineSpec &spec, std::string *error = nullptr) const
      {
        auto fail = [error](const char *message)
        {
          if (error)
            *error = message;
          return false;
        };

        if (sectionsPerColumn != static_cast<uint32_t>(spec.sectionsPerColumn()))
          return fail("layout sectionsPerColumn does not match spec");
        if (blocksPerSection != WorldgenRules::BLOCKS_PER_SECTION)
          return fail("layout blocksPerSection does not match rules");
        if (sectionOutputStride != SECTION_TOTAL_SIZE)
          return fail("layout sectionOutputStride does not match SectionData");
        if (sectionBlockOffset != SectionOffsets::BLOCK_DATA)
          return fail("layout sectionBlockOffset does not match SectionData");
        if (sectionBlockBytes != SECTION_BLOCK_DATA_SIZE)
          return fail("layout sectionBlockBytes does not match SectionData");
        if (maxColumnsPerBatch != spec.maxColumnsPerBatch)
          return fail("layout maxColumnsPerBatch does not match spec");
        if (maxSectionsPerBatch != spec.maxSectionsPerBatch)
          return fail("layout maxSectionsPerBatch does not match spec");
        if (densityOutputBytes != densityOutputBytesFor(densityChannelCount))
          return fail("layout densityOutputBytes does not match channel layout");
        if (blockOutputBytes != maxSectionsPerBatch * blocksPerSection * sizeof(uint16_t))
          return fail("layout blockOutputBytes does not match section capacity");
        return true;
      }

      uint64_t hash() const
      {
        uint64_t h = 14695981039346656037ull;
        auto mix = [&h](uint64_t value)
        {
          h ^= value;
          h *= 1099511628211ull;
        };

        mix(sectionsPerColumn);
        mix(blocksPerSection);
        mix(biomeSamplesPerSection);
        mix(biomePaletteCapacity);
        mix(sectionOutputStride);
        mix(sectionBlockOffset);
        mix(sectionBlockBytes);
        mix(sectionLightBytes);
        mix(maxColumnsPerBatch);
        mix(maxSectionsPerBatch);
        mix(maxSectionOutputBytes);
        mix(densityValuesPerSection);
        mix(densityChannelCount);
        mix(densityChannelStrideBytes);
        mix(densityOutputBytes);
        mix(blockOutputBytes);
        mix(blockStagingBytes);
        mix(phase1TaskBytes);
        mix(phase1PrefixSumBytes);
        mix(phase2TaskBytes);
        mix(phase2PrefixSumBytes);
        mix(phase3TaskBytes);
        mix(phase3PrefixSumBytes);
        mix(columnInfoBytes);
        mix(biomeTaskBytes);
        mix(biomePrefixSumBytes);
        return h;
      }

      uint64_t descriptorHash() const
      {
        uint64_t h = 14695981039346656037ull;
        auto mix = [&h](uint64_t value)
        {
          h ^= value;
          h *= 1099511628211ull;
        };

        mix(WorldgenDescriptorBindings::Phase1::TASKS);
        mix(WorldgenDescriptorBindings::Phase1::PREFIX_SUM);
        mix(WorldgenDescriptorBindings::Phase1::INTERP_OUTPUT);
        mix(WorldgenDescriptorBindings::Phase1::REGION_POOL);
        mix(WorldgenDescriptorBindings::Phase1::GLOBAL_CONFIG);
        mix(WorldgenDescriptorBindings::Phase1::COLUMN_INFO);
        mix(WorldgenDescriptorBindings::Phase2::TASKS);
        mix(WorldgenDescriptorBindings::Phase2::PREFIX_SUM);
        mix(WorldgenDescriptorBindings::Phase2::COLUMN_INFO);
        mix(WorldgenDescriptorBindings::Phase2::INTERP_INPUT);
        mix(WorldgenDescriptorBindings::Phase2::REGION_POOL);
        mix(WorldgenDescriptorBindings::Phase2::DENSITY_OUTPUT);
        mix(WorldgenDescriptorBindings::Phase2::GLOBAL_CONFIG);
        mix(WorldgenDescriptorBindings::Phase2::CACHE_ALL_IN_CELL);
        mix(WorldgenDescriptorBindings::Phase3::DENSITY_INPUT);
        mix(WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT);
        mix(WorldgenDescriptorBindings::Phase3::REGION_POOL);
        mix(WorldgenDescriptorBindings::Phase3::TASKS);
        mix(WorldgenDescriptorBindings::Phase3::PREFIX_SUM);
        mix(WorldgenDescriptorBindings::Phase3::AQUIFER_GRID);
        mix(WorldgenDescriptorBindings::Phase3::COLUMN_INFO);
        mix(WorldgenDescriptorBindings::Biome::TASKS);
        mix(WorldgenDescriptorBindings::Biome::PREFIX_SUM);
        mix(WorldgenDescriptorBindings::Biome::COLUMN_INFO);
        mix(WorldgenDescriptorBindings::Biome::REGION_POOL);
        mix(WorldgenDescriptorBindings::Biome::OUTPUT);
        mix(WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG);
        mix(WorldgenDescriptorBindings::Biome::BVH);
        mix(WorldgenDescriptorBindings::Aquifer::TASKS);
        mix(WorldgenDescriptorBindings::Aquifer::PREFIX_SUM);
        mix(WorldgenDescriptorBindings::Aquifer::OUTPUT);
        mix(WorldgenDescriptorBindings::Aquifer::REGION_POOL);
        mix(WorldgenDescriptorBindings::Aquifer::NOISE_DATA);
        mix(WorldgenDescriptorBindings::Aquifer::COLUMN_INFO);
        return h;
      }
    };

  } // namespace gpu
} // namespace crust
