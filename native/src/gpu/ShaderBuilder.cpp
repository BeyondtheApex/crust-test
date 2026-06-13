/**
 * @file ShaderBuilder.cpp
 * @brief Shader source registry, preprocessing, hashing, and compilation.
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/ShaderBuilder.h"
#include "gpu/GpuCommon.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace crust
{
  namespace gpu
  {
    namespace
    {
      std::string trim(std::string value)
      {
        auto notSpace = [](unsigned char c)
        { return !std::isspace(c); };
        value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
        value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
        return value;
      }

      bool parseIncludeLine(const std::string &line, std::string *outName)
      {
        std::string s = trim(line);
        if (!s.starts_with("#include"))
          return false;

        s = trim(s.substr(8));
        if (s.size() < 2)
          return false;

        const char open = s.front();
        const char close = (open == '"') ? '"' : (open == '<' ? '>' : '\0');
        if (close == '\0')
          return false;

        const size_t end = s.find(close, 1);
        if (end == std::string::npos)
          return false;

        *outName = s.substr(1, end - 1);
        return true;
      }

      std::string readFileText(const std::filesystem::path &path, std::string *error)
      {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
          if (error)
            *error = "failed to open shader source file: " + path.string();
          return {};
        }

        std::ostringstream ss;
        ss << file.rdbuf();
        return ss.str();
      }

      bool writeTextFile(const std::string &path, const std::string &text, std::string *error)
      {
        if (path.empty())
          return true;

        std::filesystem::path fsPath(path);
        std::error_code ec;
        if (fsPath.has_parent_path())
          std::filesystem::create_directories(fsPath.parent_path(), ec);
        if (ec)
        {
          if (error)
            *error = "failed to create shader dump directory: " + ec.message();
          return false;
        }

        std::ofstream file(fsPath, std::ios::binary);
        if (!file.is_open())
        {
          if (error)
            *error = "failed to open shader dump file: " + path;
          return false;
        }

        file << text;
        return true;
      }
    } // namespace

    void ShaderSourceRegistry::addIncludeDirectory(std::string directory)
    {
      if (!directory.empty())
        m_includeDirectories.push_back(std::move(directory));
    }

    void ShaderSourceRegistry::registerSource(std::string name, std::string text, std::string origin)
    {
      if (origin.empty())
        origin = "virtual:" + name;
      ShaderSource source;
      source.name = std::move(name);
      source.text = std::move(text);
      source.origin = std::move(origin);
      m_sources[source.name] = std::move(source);
    }

    bool ShaderSourceRegistry::hasSource(const std::string &name) const
    {
      return m_sources.find(name) != m_sources.end();
    }

    bool ShaderSourceRegistry::resolve(const std::string &name, ShaderSource *outSource, std::string *error) const
    {
      auto it = m_sources.find(name);
      if (it != m_sources.end())
      {
        if (outSource)
          *outSource = it->second;
        return true;
      }

      std::filesystem::path direct(name);
      if (direct.is_absolute() && std::filesystem::exists(direct))
      {
        std::string fileError;
        std::string text = readFileText(direct, &fileError);
        if (!fileError.empty())
        {
          if (error)
            *error = fileError;
          return false;
        }
        if (outSource)
          *outSource = ShaderSource{name, std::move(text), direct.string()};
        return true;
      }

      for (const auto &dir : m_includeDirectories)
      {
        std::filesystem::path path = std::filesystem::path(dir) / name;
        if (!std::filesystem::exists(path))
          continue;

        std::string fileError;
        std::string text = readFileText(path, &fileError);
        if (!fileError.empty())
        {
          if (error)
            *error = fileError;
          return false;
        }
        if (outSource)
          *outSource = ShaderSource{name, std::move(text), path.string()};
        return true;
      }

      if (error)
        *error = "shader source not found: " + name;
      return false;
    }

    ShaderPreprocessResult ShaderPreprocessor::preprocessSource(
        const ShaderSourceRegistry &registry,
        const std::string &sourceName,
        const ShaderPreprocessOptions &options) const
    {
      ShaderPreprocessResult result;
      ShaderSource source;
      if (!registry.resolve(sourceName, &source, &result.errorMessage))
        return result;

      std::unordered_set<std::string> activeStack;
      std::unordered_set<std::string> includedOnce;
      result.success = preprocessRecursive(registry, source, options, activeStack, includedOnce, result);
      return result;
    }

    ShaderPreprocessResult ShaderPreprocessor::preprocessText(
        const ShaderSourceRegistry &registry,
        const std::string &sourceName,
        const std::string &sourceText,
        const ShaderPreprocessOptions &options) const
    {
      ShaderPreprocessResult result;
      ShaderSource source{sourceName, sourceText, "inline:" + sourceName};
      std::unordered_set<std::string> activeStack;
      std::unordered_set<std::string> includedOnce;
      result.success = preprocessRecursive(registry, source, options, activeStack, includedOnce, result);
      return result;
    }

    bool ShaderPreprocessor::preprocessRecursive(
        const ShaderSourceRegistry &registry,
        const ShaderSource &source,
        const ShaderPreprocessOptions &options,
        std::unordered_set<std::string> &activeStack,
        std::unordered_set<std::string> &includedOnce,
        ShaderPreprocessResult &result) const
    {
      if (options.includeOnce && includedOnce.find(source.name) != includedOnce.end())
        return true;

      if (activeStack.find(source.name) != activeStack.end())
      {
        result.errorMessage = "cyclic shader include detected at: " + source.name;
        return false;
      }

      activeStack.insert(source.name);
      includedOnce.insert(source.name);
      result.includedSources.push_back(source.name);

      if (options.emitLineMarkers)
      {
        result.text += "\n// @shader-source begin " + source.name + " (" + source.origin + ")\n";
      }

      std::istringstream input(source.text);
      std::string line;
      while (std::getline(input, line))
      {
        if (!line.empty() && line.back() == '\r')
          line.pop_back();

        std::string includeName;
        if (parseIncludeLine(line, &includeName))
        {
          ShaderSource includeSource;
          if (!registry.resolve(includeName, &includeSource, &result.errorMessage))
            return false;
          if (!preprocessRecursive(registry, includeSource, options, activeStack, includedOnce, result))
            return false;
          continue;
        }

        result.text += applyDefines(line, options.defines);
        result.text += "\n";
      }

      if (options.emitLineMarkers)
      {
        result.text += "// @shader-source end " + source.name + "\n";
      }

      activeStack.erase(source.name);
      return true;
    }

    std::string ShaderPreprocessor::applyDefines(
        const std::string &text,
        const std::unordered_map<std::string, std::string> &defines)
    {
      std::string result;
      result.reserve(text.size());

      size_t pos = 0;
      while (pos < text.size())
      {
        const size_t begin = text.find("${", pos);
        if (begin == std::string::npos)
        {
          result.append(text, pos, std::string::npos);
          break;
        }

        result.append(text, pos, begin - pos);
        const size_t end = text.find('}', begin + 2);
        if (end == std::string::npos)
        {
          result.append(text, begin, std::string::npos);
          break;
        }

        const std::string key = text.substr(begin + 2, end - begin - 2);
        auto it = defines.find(key);
        if (it != defines.end())
          result += it->second;
        else
          result.append(text, begin, end - begin + 1);

        pos = end + 1;
      }

      return result;
    }

    ShaderBuildResult ShaderBuilder::build(const ShaderBuildRequest &request) const
    {
      ShaderBuildResult result;

      ShaderPreprocessor preprocessor;
      ShaderPreprocessResult preprocessResult;
      if (!request.rootSourceText.empty())
      {
        preprocessResult = preprocessor.preprocessText(
            request.sources,
            request.rootSourceName.empty() ? request.shaderName : request.rootSourceName,
            request.rootSourceText,
            request.preprocessOptions);
      }
      else
      {
        preprocessResult = preprocessor.preprocessSource(
            request.sources,
            request.rootSourceName,
            request.preprocessOptions);
      }

      if (!preprocessResult.success)
      {
        result.errorMessage = preprocessResult.errorMessage;
        return result;
      }

      result.glslCode = std::move(preprocessResult.text);
      result.includedSources = std::move(preprocessResult.includedSources);
      result.glslHash = hashString(result.glslCode);
      result.variantKey = hashString(request.shaderName + "|" + request.entryPoint + "|" + result.glslHash);

      if (request.dumpGlsl)
      {
        std::string dumpError;
        if (!writeTextFile(request.dumpGlslPath, result.glslCode, &dumpError))
        {
          result.errorMessage = dumpError;
          return result;
        }
      }

      ShaderCompiler compiler;
      ShaderCompileResult compileResult = compiler.compile(result.glslCode, request.shaderType, request.entryPoint);
      if (!compileResult.success)
      {
        result.errorMessage = compileResult.errorMessage;
        return result;
      }

      result.spirvCode = std::move(compileResult.spirvCode);
      result.spirvHash = hashSpirv(result.spirvCode);
      result.success = true;
      return result;
    }

    uint64_t ShaderBuilder::fnv1a64(const void *data, size_t size)
    {
      const auto *bytes = static_cast<const uint8_t *>(data);
      uint64_t hash = 14695981039346656037ull;
      for (size_t i = 0; i < size; ++i)
      {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
      }
      return hash;
    }

    uint64_t ShaderBuilder::fnv1a64(const std::string &text)
    {
      return fnv1a64(text.data(), text.size());
    }

    std::string ShaderBuilder::hashHex(uint64_t hash)
    {
      std::ostringstream ss;
      ss << "fnv1a64:" << std::hex << std::setw(16) << std::setfill('0') << hash;
      return ss.str();
    }

    std::string ShaderBuilder::hashString(const std::string &text)
    {
      return hashHex(fnv1a64(normalizeForHash(text)));
    }

    std::string ShaderBuilder::hashSpirv(const std::vector<uint32_t> &spirv)
    {
      if (spirv.empty())
        return hashHex(fnv1a64("", 0));
      return hashHex(fnv1a64(spirv.data(), spirv.size() * sizeof(uint32_t)));
    }

    std::string ShaderBuilder::normalizeForHash(const std::string &text)
    {
      std::string normalized;
      normalized.reserve(text.size());

      std::istringstream input(text);
      std::string line;
      while (std::getline(input, line))
      {
        if (!line.empty() && line.back() == '\r')
          line.pop_back();
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t'))
          line.pop_back();
        normalized += line;
        normalized += '\n';
      }
      return normalized;
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
