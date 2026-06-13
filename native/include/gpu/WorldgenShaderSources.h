/**
 * @file WorldgenShaderSources.h
 * @brief Embedded worldgen shader template registration.
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "gpu/ShaderBuilder.h"
#include <utility>
#include <vector>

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

    struct WorldgenVirtualShaderSource
    {
      std::string name;
      std::string text;
      std::string origin;
    };

    struct WorldgenShaderBuildDescriptor
    {
      std::string shaderName;
      std::string rootSourceName;
      std::string rootSourceText;
      ShaderType shaderType = ShaderType::Compute;
      std::string entryPoint = "main";
      bool dumpGlsl = false;
      std::string dumpGlslPath;
      ShaderPreprocessOptions preprocessOptions;
      std::vector<WorldgenVirtualShaderSource> virtualSources;

      void define(std::string name, std::string value)
      {
        preprocessOptions.defines[std::move(name)] = std::move(value);
      }

      void virtualSource(std::string name, std::string text, std::string origin)
      {
        virtualSources.push_back({std::move(name), std::move(text), std::move(origin)});
      }
    };

    inline ShaderBuildRequest makeWorldgenShaderBuildRequest(const WorldgenShaderBuildDescriptor &desc)
    {
      ShaderBuildRequest request;
      request.shaderName = desc.shaderName;
      request.rootSourceName = desc.rootSourceName;
      request.rootSourceText = desc.rootSourceText;
      request.shaderType = desc.shaderType;
      request.entryPoint = desc.entryPoint;
      request.dumpGlsl = desc.dumpGlsl;
      request.dumpGlslPath = desc.dumpGlslPath;
      request.preprocessOptions = desc.preprocessOptions;

      registerEmbeddedWorldgenShaderSources(request.sources);
      for (const auto &source : desc.virtualSources)
      {
        request.sources.registerSource(source.name, source.text, source.origin);
      }
      return request;
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
