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

    void resetFrameSubmitState(FrameContext &frame)
    {
      frame.submitted = false;
      frame.transferSubmitted = false;
      frame.transferFailed = false;
    }

    void abortFrameSubmit(FrameContext &frame, GpuRegionCache2DPool *regionPool)
    {
      unpinFrameRegionSlots(frame, regionPool);
      resetFrameSubmitState(frame);
    }

    GpuResult restoreSignaledFrameFence(FrameContext &frame, VkDevice device)
    {
      if (frame.res.fence == VK_NULL_HANDLE)
        return GpuResult::Success;

      vkDestroyFence(device, frame.res.fence, nullptr);
      frame.res.fence = VK_NULL_HANDLE;

      VkFenceCreateInfo fenceInfo = {};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
      if (vkCreateFence(device, &fenceInfo, nullptr, &frame.res.fence) != VK_SUCCESS)
      {
        return GpuResult::ErrorFenceSignalFailed;
      }
      return GpuResult::Success;
    }

  } // namespace gpu
} // namespace crust
