#include "gpu/SectionFrameRing.h"

#include "gpu/GpuRegionCache2DPool.h"

namespace crust
{
  namespace gpu
  {

    void unpinFrameRegionSlots(FrameContext &frame, GpuRegionCache2DPool *regionPool)
    {
      if (!regionPool || frame.pinnedRegionSlots.empty())
        return;

      regionPool->unpinSlots(frame.pinnedRegionSlots.data(), frame.pinnedRegionSlots.size());
      frame.pinnedRegionSlots.clear();
    }

  } // namespace gpu
} // namespace crust
