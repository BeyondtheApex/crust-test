#pragma once
#include "gpu/GpuCommon.h"

namespace crust {
namespace gpu {

// Forward declarations
struct ChunkColumnTaskGroup;
struct FrameContext;
struct MutableGpuResources;
class SectionGpuExecutor;

class SectionCommandRecorder {
public:
    /// Constructor takes a reference to the executor for accessing shared state
    explicit SectionCommandRecorder(SectionGpuExecutor& executor);

    /// Record frame commands (VE -> Phase1 -> Biome -> Phase2 -> Aquifer -> Phase3 -> staging copy)
    GpuResult recordFrameCommands(uint32_t frameIndex,
                                  const ChunkColumnTaskGroup* columns,
                                  size_t columnCount,
                                  bool isBeardifierBatch = false);

    /// Record transfer queue copy commands
    GpuResult recordTransferCommands(uint32_t frameIndex);

    /// Execute Phase 1/2 dispatch with FlatTaskBuilder
    GpuResult executeTwoPhaseDispatch(MutableGpuResources& res,
                                      const ChunkColumnTaskGroup* columns,
                                      size_t columnCount,
                                      bool isBeardifierBatch = false,
                                      FrameContext* frameContext = nullptr);

private:
    SectionGpuExecutor& m_exec;
};

} // namespace gpu
} // namespace crust
