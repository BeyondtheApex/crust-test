/**
 * @file BuiltinIRNodeGenerators.h
 * @brief Default IR node generators registered through the plugin registry.
 */

#pragma once

#ifdef CRUST_USE_VULKAN

namespace crust
{
  namespace gpu
  {

    /**
     * Register default generators for builtin IR nodes.
     *
     * This function is idempotent and intentionally uses the same registry as
     * external plugins. All builtin node dispatch goes through this registry.
     */
    void registerDefaultIRNodeGenerators();

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
