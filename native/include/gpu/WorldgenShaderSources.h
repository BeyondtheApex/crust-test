/**
 * @file WorldgenShaderSources.h
 * @brief Embedded worldgen shader template registration.
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "gpu/ShaderBuilder.h"

namespace crust
{
  namespace gpu
  {

    /**
     * Register shader templates and common GLSL snippets embedded in the binary.
     *
     * This is the default path for both development and release builds. File-backed
     * shader lookup is reserved for explicit debugging tools.
     */
    void registerEmbeddedWorldgenShaderSources(ShaderSourceRegistry &registry);

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
