/**
 * @file ShaderBuilder.h
 * @brief Shader source registry, preprocessing, hashing, and compilation.
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "gpu/PipelineSystem.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace crust
{
  namespace gpu
  {

    struct ShaderSource
    {
      std::string name;
      std::string text;
      std::string origin;
    };

    class ShaderSourceRegistry
    {
    public:
      void addIncludeDirectory(std::string directory);
      void registerSource(std::string name, std::string text, std::string origin = {});

      bool hasSource(const std::string &name) const;
      bool resolve(const std::string &name, ShaderSource *outSource, std::string *error = nullptr) const;

    private:
      std::unordered_map<std::string, ShaderSource> m_sources;
      std::vector<std::string> m_includeDirectories;
    };

    struct ShaderPreprocessOptions
    {
      std::unordered_map<std::string, std::string> defines;
      bool includeOnce = true;
      bool emitLineMarkers = true;
    };

    struct ShaderPreprocessResult
    {
      bool success = false;
      std::string text;
      std::string errorMessage;
      std::vector<std::string> includedSources;
    };

    class ShaderPreprocessor
    {
    public:
      ShaderPreprocessResult preprocessSource(
          const ShaderSourceRegistry &registry,
          const std::string &sourceName,
          const ShaderPreprocessOptions &options = {}) const;

      ShaderPreprocessResult preprocessText(
          const ShaderSourceRegistry &registry,
          const std::string &sourceName,
          const std::string &sourceText,
          const ShaderPreprocessOptions &options = {}) const;

    private:
      bool preprocessRecursive(
          const ShaderSourceRegistry &registry,
          const ShaderSource &source,
          const ShaderPreprocessOptions &options,
          std::unordered_set<std::string> &activeStack,
          std::unordered_set<std::string> &includedOnce,
          ShaderPreprocessResult &result) const;

      static std::string applyDefines(
          const std::string &text,
          const std::unordered_map<std::string, std::string> &defines);
    };

    struct ShaderBuildRequest
    {
      std::string shaderName = "shader";
      std::string entryPoint = "main";
      ShaderType shaderType = ShaderType::Compute;

      ShaderSourceRegistry sources;
      std::string rootSourceName;
      std::string rootSourceText;
      ShaderPreprocessOptions preprocessOptions;

      bool dumpGlsl = false;
      std::string dumpGlslPath;
    };

    struct ShaderBuildResult
    {
      bool success = false;
      std::string glslCode;
      std::vector<uint32_t> spirvCode;
      std::string errorMessage;
      std::string glslHash;
      std::string spirvHash;
      std::string variantKey;
      std::vector<std::string> includedSources;
    };

    class ShaderBuilder
    {
    public:
      ShaderBuildResult build(const ShaderBuildRequest &request) const;

      static uint64_t fnv1a64(const void *data, size_t size);
      static uint64_t fnv1a64(const std::string &text);
      static std::string hashHex(uint64_t hash);
      static std::string hashString(const std::string &text);
      static std::string hashSpirv(const std::vector<uint32_t> &spirv);
      static std::string normalizeForHash(const std::string &text);
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
