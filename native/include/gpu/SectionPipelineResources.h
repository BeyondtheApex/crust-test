#pragma once
#include "gpu/GpuCommon.h"

// Forward declare DensityIR from crust::generator namespace
namespace crust { namespace generator { class DensityIR; } }

namespace crust { namespace gpu {
class SectionGpuExecutor;

class SectionPipelineResources {
public:
    explicit SectionPipelineResources(SectionGpuExecutor& exec);

    GpuResult createDescriptorSetLayouts();
    GpuResult createPipelineLayouts();
    GpuResult createBuffers();
    GpuResult uploadNoiseData(const crust::generator::DensityIR& ir);
    GpuResult createTwoPhaseResources(const crust::generator::DensityIR& ir);
    GpuResult createPhase3Resources();
    GpuResult enableBlockGeneration();

private:
    SectionGpuExecutor& m_exec;
};

}} // namespaces
