/**
 * @file WorldgenPipelineSpec.h
 * @brief Canonical configuration for the GPU worldgen pipeline.
 */

#pragma once

#include "gpu/SectionBatchQueue.h"
#include "gpu/SectionBatchSSBO.h"
#include <cstddef>
#include <cstdint>
#include <string>

namespace crust
{
  namespace gpu
  {

    /**
     * Constants that come from Minecraft worldgen rules or current backend ABI.
     *
     * Tunable values belong in WorldgenPipelineSpec. These constants are named
     * here so old literals do not keep spreading while the executor is split.
     */
    struct WorldgenRules
    {
      static constexpr uint32_t CHUNK_WIDTH = static_cast<uint32_t>(SectionColumnABI::CHUNK_WIDTH);
      static constexpr uint32_t SECTION_HEIGHT = static_cast<uint32_t>(SectionColumnABI::SECTION_HEIGHT);
      static constexpr uint32_t BLOCKS_PER_SECTION = CHUNK_WIDTH * SECTION_HEIGHT * CHUNK_WIDTH;
      static constexpr uint32_t BIOME_QUART_STEP = 4;
      static constexpr uint32_t BIOME_SAMPLES_PER_SECTION =
          (CHUNK_WIDTH / BIOME_QUART_STEP) *
          (SECTION_HEIGHT / BIOME_QUART_STEP) *
          (CHUNK_WIDTH / BIOME_QUART_STEP);
      static constexpr uint32_t BIOME_PALETTE_CAPACITY = 16;

      // Current ChunkColumnTaskGroup ABI uses a uint32 section mask and a fixed
      // sections[24] array. Raising this requires changing that backend layout.
      static constexpr uint32_t MAX_BACKEND_SECTIONS_PER_COLUMN = SECTIONS_PER_COLUMN;

      static constexpr uint32_t DEFAULT_FRAME_COUNT = 3;
      static constexpr size_t SECTION_OUTPUT_HEADER_BYTES = 128;
    };

    static_assert(WorldgenRules::MAX_BACKEND_SECTIONS_PER_COLUMN ==
                      static_cast<uint32_t>(SectionColumnABI::SECTIONS_PER_COLUMN),
                  "WorldgenRules must describe the current fixed column ABI");
    static_assert(WorldgenRules::BLOCKS_PER_SECTION ==
                      static_cast<uint32_t>(SectionColumnABI::BLOCKS_PER_SECTION),
                  "WorldgenRules block count must match SectionColumnABI");
    static_assert(WorldgenRules::BIOME_SAMPLES_PER_SECTION ==
                      SectionBatchABI::BIOME_SAMPLES_PER_OUTPUT_SECTION,
                  "WorldgenRules biome sample count must match Section output ABI");
    static_assert(WorldgenRules::BIOME_PALETTE_CAPACITY ==
                      SectionBatchABI::BIOME_PALETTE_CAPACITY,
                  "WorldgenRules biome palette capacity must match Section output ABI");

    struct WorldgenOptions
    {
      bool enableAquifer = true;
      bool enableOreVein = true;
      bool enableBiomeOutput = true;
      bool enableBlockGeneration = true;
      bool enableBeardifier = false;
      bool enableTransferQueue = true;
      bool enableTimelineSemaphore = true;
      bool enableShaderCache = true;
      bool useTwoPhaseDispatch = true;
    };

    struct WorldgenPipelineSpec
    {
      int32_t minY = 0;
      int32_t maxY = 0;
      int32_t height = 0;
      int32_t seaLevel = 0;
      int32_t lavaLevel = 0;

      uint32_t noiseSizeHorizontal = 0;
      uint32_t noiseSizeVertical = 0;
      uint32_t biomeSampleStep = WorldgenRules::BIOME_QUART_STEP;

      int64_t worldSeed = 0;

      struct Seed128
      {
        uint32_t loX = 0;
        uint32_t loY = 0;
        uint32_t hiX = 0;
        uint32_t hiY = 0;
      };

      Seed128 aquiferSeeds;
      Seed128 oreVeinSeeds;
      WorldgenOptions options;

      uint32_t frameCount = WorldgenRules::DEFAULT_FRAME_COUNT;
      uint32_t maxColumnsPerBatch = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
      uint32_t maxColumnsPerCall = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
      uint32_t maxSectionsPerBatch = SectionBatchLimits::MAX_SECTIONS_PER_BATCH;
      uint32_t regionPoolCapacity = 256;
      uint32_t veBatchSize = 16;

      uint32_t customCache2dCount = 0;
      uint32_t interpolatedNodeCount = 0;
      uint32_t cacheAllInCellNodeCount = 0;
      uint32_t densityOutputChannelCount = 3;

      bool recordIntermediateOutputs = false;
      bool dumpShaders = false;
      bool requireBitExact = true;

      uint32_t cellWidth() const { return noiseSizeHorizontal * WorldgenRules::BIOME_QUART_STEP; }
      uint32_t cellHeight() const { return noiseSizeVertical * WorldgenRules::BIOME_QUART_STEP; }
      int32_t sectionsPerColumn() const { return height / static_cast<int32_t>(WorldgenRules::SECTION_HEIGHT); }
      int32_t minSectionY() const { return minY / static_cast<int32_t>(WorldgenRules::SECTION_HEIGHT); }
      int32_t maxSectionY() const { return (maxY - 1) / static_cast<int32_t>(WorldgenRules::SECTION_HEIGHT); }
      uint32_t blockReadbackBytes() const { return WorldgenRules::BLOCKS_PER_SECTION * sizeof(uint16_t); }

      bool validate(std::string *error = nullptr) const
      {
        auto fail = [error](const char *message)
        {
          if (error)
            *error = message;
          return false;
        };

        if (maxY <= minY)
          return fail("maxY must be greater than minY");
        if (height != maxY - minY)
          return fail("height must equal maxY - minY");
        if (height % static_cast<int32_t>(WorldgenRules::SECTION_HEIGHT) != 0)
          return fail("height must be a multiple of section height");
        if (sectionsPerColumn() <= 0)
          return fail("sectionsPerColumn must be positive");
        if (sectionsPerColumn() > static_cast<int32_t>(WorldgenRules::MAX_BACKEND_SECTIONS_PER_COLUMN))
          return fail("current SectionGpuExecutor backend only supports 24 sections per column");
        if (noiseSizeHorizontal == 0 || noiseSizeVertical == 0)
          return fail("noise sizes must be non-zero");
        if (cellWidth() == 0 || cellHeight() == 0)
          return fail("density cell dimensions must be non-zero");
        if (WorldgenRules::CHUNK_WIDTH % cellWidth() != 0)
          return fail("chunk width must be divisible by density cell width");
        if (maxColumnsPerBatch == 0)
          return fail("maxColumnsPerBatch must be non-zero");
        if (maxColumnsPerBatch > SectionBatchLimits::MAX_COLUMNS_PER_BATCH)
          return fail("maxColumnsPerBatch exceeds SectionBatchLimits::MAX_COLUMNS_PER_BATCH");
        if (maxColumnsPerCall == 0)
          return fail("maxColumnsPerCall must be non-zero");
        if (maxSectionsPerBatch == 0 || maxSectionsPerBatch > SectionBatchLimits::MAX_SECTIONS_PER_BATCH)
          return fail("maxSectionsPerBatch exceeds SectionBatchLimits::MAX_SECTIONS_PER_BATCH");
        if (frameCount == 0 || frameCount > 5)
          return fail("frameCount must be in [1, 5]");
        if (!options.enableAquifer)
          return fail("enableAquifer must remain enabled in the current validated pipeline");
        if (!options.enableOreVein)
          return fail("enableOreVein must remain enabled in the current validated pipeline");
        if (!options.enableBiomeOutput)
          return fail("enableBiomeOutput must remain enabled in the current validated pipeline");
        if (!options.enableBlockGeneration)
          return fail("enableBlockGeneration must remain enabled in the current validated pipeline");
        return true;
      }
    };

  } // namespace gpu
} // namespace crust
