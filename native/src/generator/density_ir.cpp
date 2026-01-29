/**
 * @file density_ir.cpp
 * @brief Implementation of DensityIR serialization and evaluation
 */

#include "generator/density_ir.h"
#include <cstring>
#include <cmath>
#include <stdexcept>
#include <sstream>
#include <algorithm>

namespace crust
{
  namespace generator
  {

    namespace
    {
      constexpr uint32_t MAGIC = 0x52494443; // 'CDIR'
      constexpr uint32_t VERSION = 1;
    }

    // =============================================================================
    // Binary Serialization
    // =============================================================================

    std::unique_ptr<DensityIR> DensityIR::fromBinary(const uint8_t *data, size_t size)
    {
      if (size < 48)
      { // Minimum header size (v1)
        throw std::runtime_error("DensityIR: Buffer too small for header");
      }

      const auto *header = reinterpret_cast<const DensityIRHeader *>(data);

      if (header->magic != MAGIC)
      {
        throw std::runtime_error("DensityIR: Invalid magic number");
      }
      if (header->version < 1 || header->version > 6)
      {
        throw std::runtime_error("DensityIR: Unsupported version");
      }

      bool isV2Plus = (header->version >= 2);
      bool isV3 = (header->version >= 3);
      bool isV4 = (header->version >= 4);
      bool isV5 = (header->version >= 5);
      bool isV6 = (header->version >= 6);
      size_t headerSize = isV6 ? 112 : (isV5 ? 96 : (isV4 ? 80 : (isV2Plus ? 64 : 48)));

      if (size < headerSize)
      {
        throw std::runtime_error("DensityIR: Buffer too small for header");
      }

      auto ir = std::make_unique<DensityIR>();
      ir->rootIndex = header->rootIndex;
      ir->minValue = header->minValue;
      ir->maxValue = header->maxValue;

      size_t offset = headerSize;

      // Read nodes
      size_t nodesSize = header->nodeCount * sizeof(IRNode);
      if (offset + nodesSize > size)
      {
        throw std::runtime_error("DensityIR: Buffer too small for nodes");
      }
      ir->nodes.resize(header->nodeCount);
      std::memcpy(ir->nodes.data(), data + offset, nodesSize);
      offset += nodesSize;

      // Read noise params
      size_t noisesSize = header->noiseCount * sizeof(NoiseParams);
      if (offset + noisesSize > size)
      {
        throw std::runtime_error("DensityIR: Buffer too small for noises");
      }
      ir->noises.resize(header->noiseCount);
      std::memcpy(ir->noises.data(), data + offset, noisesSize);
      offset += noisesSize;

      // Read splines
      size_t splinesSize = header->splineCount * sizeof(SplineEntry);
      if (offset + splinesSize > size)
      {
        throw std::runtime_error("DensityIR: Buffer too small for splines");
      }
      ir->splines.resize(header->splineCount);
      std::memcpy(ir->splines.data(), data + offset, splinesSize);
      offset += splinesSize;

      // Read spline points
      size_t pointsSize = header->splinePointCount * sizeof(SplinePoint);
      if (offset + pointsSize > size)
      {
        throw std::runtime_error("DensityIR: Buffer too small for spline points");
      }
      ir->splinePoints.resize(header->splinePointCount);
      std::memcpy(ir->splinePoints.data(), data + offset, pointsSize);
      offset += pointsSize;

      // Read full noise data (v2+)
      if (isV2Plus && header->noiseDataOffset > 0 && header->noiseDataSize > 0)
      {
        ir->parseNoiseData(data, size, header->noiseDataOffset, header->noiseCount);
      }

      // Read BlendedNoise data (v3)
      if (isV3 && header->blendedNoiseCount > 0 && header->blendedNoiseOffset > 0)
      {
        ir->parseBlendedNoiseData(data, size, header->blendedNoiseOffset, header->blendedNoiseCount);
      }

      // Read EndIsland data (v4)
      if (isV4 && header->endIslandCount > 0 && header->endIslandOffset > 0)
      {
        ir->parseEndIslandData(data, size, header->endIslandOffset, header->endIslandCount);
      }

      // Read PerlinSimplexNoise data (v5)
      if (isV5 && header->perlinSimplexCount > 0 && header->perlinSimplexOffset > 0)
      {
        ir->parsePerlinSimplexData(data, size, header->perlinSimplexOffset, header->perlinSimplexCount);
      }

      // Read BiomeSearchTree data (v6)
      if (isV6 && header->biomeEntryCount > 0 && header->biomeEntryOffset > 0)
      {
        ir->parseBiomeSearchTree(data, size, header->biomeEntryOffset, header->biomeEntryCount);
      }

      return ir;
    }

    std::vector<uint8_t> DensityIR::toBinary() const
    {
      size_t totalSize = sizeof(DensityIRHeader) + nodes.size() * sizeof(IRNode) + noises.size() * sizeof(NoiseParams) + splines.size() * sizeof(SplineEntry) + splinePoints.size() * sizeof(SplinePoint);

      std::vector<uint8_t> buffer(totalSize);

      auto *header = reinterpret_cast<DensityIRHeader *>(buffer.data());
      header->magic = MAGIC;
      header->version = VERSION;
      header->nodeCount = static_cast<uint32_t>(nodes.size());
      header->noiseCount = static_cast<uint32_t>(noises.size());
      header->splineCount = static_cast<uint32_t>(splines.size());
      header->splinePointCount = static_cast<uint32_t>(splinePoints.size());
      header->rootIndex = rootIndex;
      header->noiseDataOffset = 0; // v1 format: no noise data
      header->minValue = minValue;
      header->maxValue = maxValue;

      size_t offset = sizeof(DensityIRHeader);

      std::memcpy(buffer.data() + offset, nodes.data(), nodes.size() * sizeof(IRNode));
      offset += nodes.size() * sizeof(IRNode);

      std::memcpy(buffer.data() + offset, noises.data(), noises.size() * sizeof(NoiseParams));
      offset += noises.size() * sizeof(NoiseParams);

      std::memcpy(buffer.data() + offset, splines.data(), splines.size() * sizeof(SplineEntry));
      offset += splines.size() * sizeof(SplineEntry);

      std::memcpy(buffer.data() + offset, splinePoints.data(), splinePoints.size() * sizeof(SplinePoint));

      return buffer;
    }

    // =============================================================================
    // CPU Evaluation
    // =============================================================================

    namespace
    {
      // Linear interpolation helper (double version)
      inline double lerp(double t, double a, double b)
      {
        return a + t * (b - a);
      }

      // Linear interpolation helper (float version - matches Java Mth.lerp for float)
      inline float lerpf(float t, float a, float b)
      {
        return a + t * (b - a);
      }

      // Spaghetti rarity mapping for TYPE1 (3D caves)
      // Based on NoiseRouterData.QuantizedSpaghettiRarity.getSpaghettiRarity3D
      inline double getSpaghettiRarity3D(double value)
      {
        if (value < -0.5)
          return 0.75;
        if (value < 0.0)
          return 1.0;
        if (value < 0.5)
          return 1.5;
        return 2.0;
      }

      // Spaghetti rarity mapping for TYPE2 (2D caves)
      // Based on NoiseRouterData.QuantizedSpaghettiRarity.getSphaghettiRarity2D
      inline double getSpaghettiRarity2D(double value)
      {
        if (value < -0.75)
          return 0.5;
        if (value < -0.5)
          return 0.75;
        if (value < 0.5)
          return 1.0;
        if (value < 0.75)
          return 2.0;
        return 3.0;
      }
    }

    double DensityIR::evaluate(int x, int y, int z,
                               std::function<double(uint32_t, double, double, double)> noiseSampler) const
    {
      if (nodes.empty())
      {
        return 0.0;
      }
      return evaluateNode(rootIndex, x, y, z, noiseSampler);
    }

    double DensityIR::evaluate(int x, int y, int z) const
    {
      // Use internal noise data
      auto internalSampler = [this](uint32_t noiseIdx, double nx, double ny, double nz) -> double
      {
        return this->sampleNoise(noiseIdx, nx, ny, nz);
      };
      std::function<double(uint32_t, double, double, double)> sampler = internalSampler;
      return evaluateNode(rootIndex, x, y, z, sampler);
    }

    double DensityIR::evaluateNode(uint32_t nodeIdx, int x, int y, int z,
                                   std::function<double(uint32_t, double, double, double)> &noiseSampler) const
    {
      if (nodeIdx >= nodes.size())
      {
        return 0.0;
      }

      const auto &node = nodes[nodeIdx];

      switch (node.type)
      {
      // === Leaf Nodes ===
      case IRNodeType::Constant:
        return node.data.constant.value;

      case IRNodeType::YClampedGradient:
      {
        double t = std::clamp(
            static_cast<double>(y),
            static_cast<double>(node.data.yGradient.fromY),
            static_cast<double>(node.data.yGradient.toY));
        double range = static_cast<double>(node.data.yGradient.toY - node.data.yGradient.fromY);
        if (range == 0.0)
          return node.data.yGradient.fromValue;
        double ratio = (t - node.data.yGradient.fromY) / range;
        return node.data.yGradient.fromValue + ratio * (node.data.yGradient.toValue - node.data.yGradient.fromValue);
      }

      case IRNodeType::Noise:
      {
        double sx = static_cast<double>(x) * node.data.noise.xzScale;
        double sy = static_cast<double>(y) * node.data.noise.yScale;
        double sz = static_cast<double>(z) * node.data.noise.xzScale;
        return noiseSampler(node.data.noise.noiseIndex, sx, sy, sz);
      }

      case IRNodeType::BlendAlpha:
        return 1.0;

      case IRNodeType::BlendOffset:
        return 0.0;

      case IRNodeType::EndIsland:
      {
        // Use the EndIsland data to compute the density
        uint32_t endIslandIdx = node.data.endIsland.endIslandIndex;
        if (endIslandIdx < endIslandData.size())
        {
          return endIslandData[endIslandIdx].compute(x, z);
        }
        return 0.0; // Fallback if no data
      }

      // === Unary Operators ===
      case IRNodeType::Abs:
      {
        double input = evaluateNode(node.child1, x, y, z, noiseSampler);
        return std::abs(input);
      }

      case IRNodeType::Square:
      {
        double input = evaluateNode(node.child1, x, y, z, noiseSampler);
        return input * input;
      }

      case IRNodeType::Cube:
      {
        double input = evaluateNode(node.child1, x, y, z, noiseSampler);
        return input * input * input;
      }

      case IRNodeType::HalfNegative:
      {
        double input = evaluateNode(node.child1, x, y, z, noiseSampler);
        return input > 0.0 ? input : input * 0.5;
      }

      case IRNodeType::QuarterNegative:
      {
        double input = evaluateNode(node.child1, x, y, z, noiseSampler);
        return input > 0.0 ? input : input * 0.25;
      }

      case IRNodeType::Squeeze:
      {
        double input = evaluateNode(node.child1, x, y, z, noiseSampler);
        double d = std::clamp(input, -1.0, 1.0);
        return d / 2.0 - d * d * d / 24.0;
      }

      case IRNodeType::Clamp:
      {
        double input = evaluateNode(node.child1, x, y, z, noiseSampler);
        return std::clamp(input, node.data.clamp.minValue, node.data.clamp.maxValue);
      }

      // === Binary Operators ===
      case IRNodeType::Add:
      {
        double a = evaluateNode(node.child1, x, y, z, noiseSampler);
        double b = evaluateNode(node.child2, x, y, z, noiseSampler);
        return a + b;
      }

      case IRNodeType::Mul:
      {
        double a = evaluateNode(node.child1, x, y, z, noiseSampler);
        if (a == 0.0)
          return 0.0;
        double b = evaluateNode(node.child2, x, y, z, noiseSampler);
        return a * b;
      }

      case IRNodeType::Min:
      {
        double a = evaluateNode(node.child1, x, y, z, noiseSampler);
        double b = evaluateNode(node.child2, x, y, z, noiseSampler);
        return std::min(a, b);
      }

      case IRNodeType::Max:
      {
        double a = evaluateNode(node.child1, x, y, z, noiseSampler);
        double b = evaluateNode(node.child2, x, y, z, noiseSampler);
        return std::max(a, b);
      }

      // === Complex Nodes ===
      case IRNodeType::RangeChoice:
      {
        double input = evaluateNode(node.child1, x, y, z, noiseSampler);
        if (input >= node.data.rangeChoice.minInclusive &&
            input < node.data.rangeChoice.maxExclusive)
        {
          return evaluateNode(node.child2, x, y, z, noiseSampler); // whenInRange
        }
        else
        {
          return evaluateNode(node.child3, x, y, z, noiseSampler); // whenOutOfRange
        }
      }

      case IRNodeType::Spline:
      {
        return evaluateSpline(node, x, y, z, noiseSampler);
      }

      case IRNodeType::WeirdScaled:
      {
        return evaluateWeirdScaled(node, x, y, z, noiseSampler);
      }

      case IRNodeType::ShiftedNoise:
      {
        // Evaluate shift functions
        double shiftX = evaluateNode(node.child1, x, y, z, noiseSampler);
        double shiftY = evaluateNode(node.child2, x, y, z, noiseSampler);
        double shiftZ = evaluateNode(node.child3, x, y, z, noiseSampler);

        // Java: d0 = blockX * xzScale + shiftX.compute(context)
        // Note: xzScale is applied to blockX, NOT to the shift!
        double sx = static_cast<double>(x) * node.data.noise.xzScale + shiftX;
        double sy = static_cast<double>(y) * node.data.noise.yScale + shiftY;
        double sz = static_cast<double>(z) * node.data.noise.xzScale + shiftZ;
        return noiseSampler(node.data.noise.noiseIndex, sx, sy, sz);
      }

      case IRNodeType::Shift:
      case IRNodeType::ShiftA:
      case IRNodeType::ShiftB:
      {
        // These return noise values that are used as offsets
        // Vanilla ShiftNoise.compute(x, y, z) = offsetNoise().getValue(x*0.25, y*0.25, z*0.25) * 4.0
        // ShiftA: compute(blockX, 0.0, blockZ) -> getValue(blockX*0.25, 0.0, blockZ*0.25) * 4.0
        // ShiftB: compute(blockZ, blockX, 0.0) -> getValue(blockZ*0.25, blockX*0.25, 0.0) * 4.0
        // Shift:  compute(blockX, blockY, blockZ) -> getValue(blockX*0.25, blockY*0.25, blockZ*0.25) * 4.0
        constexpr double scale = 0.25;
        double sx, sy, sz;
        if (node.type == IRNodeType::Shift)
        {
          sx = static_cast<double>(x) * scale;
          sy = static_cast<double>(y) * scale;
          sz = static_cast<double>(z) * scale;
        }
        else if (node.type == IRNodeType::ShiftA)
        {
          // ShiftA: compute(blockX, 0.0, blockZ)
          sx = static_cast<double>(x) * scale;
          sy = 0.0;
          sz = static_cast<double>(z) * scale;
        }
        else
        {
          // ShiftB: compute(blockZ, blockX, 0.0)
          sx = static_cast<double>(z) * scale;
          sy = static_cast<double>(x) * scale;
          sz = 0.0;
        }
        return noiseSampler(node.data.noise.noiseIndex, sx, sy, sz) * 4.0;
      }

      case IRNodeType::BlendDensity:
        // Just pass through the input for now
        return evaluateNode(node.child1, x, y, z, noiseSampler);

      case IRNodeType::Beardifier:
        // Beardifier is structure-dependent, return 0 without structures
        return 0.0;

      case IRNodeType::BlendedNoise:
      {
        // BlendedNoise uses internal data for evaluation
        uint32_t noiseIdx = node.data.noise.noiseIndex;
        if (noiseIdx < blendedNoiseData.size())
        {
          return blendedNoiseData[noiseIdx].compute(x, y, z);
        }
        return 0.0;
      }

      case IRNodeType::FindTopSurface:
      {
        // FindTopSurface: search from upperBound down to lowerBound for first Y where density > 0
        // child1 = density function
        // child2 = upperBound function
        // data.findTopSurface.lowerBound = minimum Y
        // data.findTopSurface.cellHeight = step size

        // Step 1: Compute starting Y from upperBound
        double upperBoundValue = evaluateNode(node.child2, x, y, z, noiseSampler);
        int cellHeight = node.data.findTopSurface.cellHeight;
        int lowerBound = node.data.findTopSurface.lowerBound;

        // Round down to cell boundary: floor(upperBound / cellHeight) * cellHeight
        int startY = static_cast<int>(std::floor(upperBoundValue / cellHeight)) * cellHeight;

        // If start is already below lowerBound, return lowerBound
        if (startY <= lowerBound)
        {
          return static_cast<double>(lowerBound);
        }

        // Step 2: Search downward for first Y where density > 0
        for (int searchY = startY; searchY >= lowerBound; searchY -= cellHeight)
        {
          double density = evaluateNode(node.child1, x, searchY, z, noiseSampler);
          if (density > 0.0)
          {
            return static_cast<double>(searchY);
          }
        }

        // Not found, return lowerBound
        return static_cast<double>(lowerBound);
      }

      // === Cache markers - just pass through ===
      case IRNodeType::Interpolated:
      case IRNodeType::FlatCache:
      case IRNodeType::Cache2D:
      case IRNodeType::CacheOnce:
      case IRNodeType::CacheAllInCell:
        return evaluateNode(node.child1, x, y, z, noiseSampler);

      default:
        return 0.0;
      }
    }

    // =============================================================================
    // Spline Evaluation
    // =============================================================================

    double DensityIR::evaluateSpline(const IRNode &node, int x, int y, int z,
                                     std::function<double(uint32_t, double, double, double)> &noiseSampler) const
    {
      uint32_t splineIdx = node.data.spline.splineIndex;
      if (splineIdx >= splines.size())
      {
        return 0.0;
      }

      // Get coordinate value from child1
      double coord = evaluateNode(node.child1, x, y, z, noiseSampler);

      const SplineEntry &spline = splines[splineIdx];
      uint32_t pointCount = spline.pointCount;

      if (pointCount == 0)
        return 0.0;

      uint32_t baseOffset = spline.pointOffset;

      // Find interval using binary search (or linear for small counts)
      int interval = -1;
      for (uint32_t i = 0; i < pointCount - 1; i++)
      {
        const SplinePoint &p = splinePoints[baseOffset + i];
        const SplinePoint &pNext = splinePoints[baseOffset + i + 1];
        if (coord >= p.location && coord < pNext.location)
        {
          interval = static_cast<int>(i);
          break;
        }
      }

      // Linear extrapolation for out-of-range values
      // Match Java precision: linearExtend uses float arithmetic
      if (interval < 0)
      {
        if (coord < splinePoints[baseOffset].location)
        {
          // Left extrapolation
          const SplinePoint &p0 = splinePoints[baseOffset];
          float v0 = static_cast<float>(evaluateNode(p0.valueIndex, x, y, z, noiseSampler));
          float d = p0.derivative;
          // Java: return f == 0.0F ? value : value + f * (coordinate - locations[index]);
          if (d == 0.0f)
          {
            return static_cast<double>(v0);
          }
          return static_cast<double>(v0 + d * (static_cast<float>(coord) - p0.location));
        }
        else
        {
          // Right extrapolation
          const SplinePoint &pLast = splinePoints[baseOffset + pointCount - 1];
          float vLast = static_cast<float>(evaluateNode(pLast.valueIndex, x, y, z, noiseSampler));
          float d = pLast.derivative;
          if (d == 0.0f)
          {
            return static_cast<double>(vLast);
          }
          return static_cast<double>(vLast + d * (static_cast<float>(coord) - pLast.location));
        }
      }

      // Hermite cubic interpolation
      const SplinePoint &p0 = splinePoints[baseOffset + interval];
      const SplinePoint &p1 = splinePoints[baseOffset + interval + 1];

      float loc0 = p0.location;
      float loc1 = p1.location;
      float intervalSize = loc1 - loc0;

      if (intervalSize == 0.0f)
      {
        return evaluateNode(p0.valueIndex, x, y, z, noiseSampler);
      }

      // IMPORTANT: Match Java CubicSpline precision
      // Java CubicSpline.Multipoint.apply() uses float for all intermediate calculations
      // then casts to double at the end in DensityFunctions.Spline.compute()
      float v0 = static_cast<float>(evaluateNode(p0.valueIndex, x, y, z, noiseSampler));
      float v1 = static_cast<float>(evaluateNode(p1.valueIndex, x, y, z, noiseSampler));

      float d0 = p0.derivative;
      float d1 = p1.derivative;

      float t = (static_cast<float>(coord) - loc0) / intervalSize;

      // Hermite basis functions (all float to match Java)
      // Java: float f8 = f4 * (f2 - f1) - (f7 - f6);
      // Java: float f9 = -f5 * (f2 - f1) + (f7 - f6);
      float h8 = d0 * intervalSize - (v1 - v0);
      float h9 = -d1 * intervalSize + (v1 - v0);

      // Java: Mth.lerp(f3, f6, f7) + f3 * (1.0F - f3) * Mth.lerp(f3, f8, f9)
      // Return as double (matching DensityFunctions.Spline.compute() cast)
      return static_cast<double>(lerpf(t, v0, v1) + t * (1.0f - t) * lerpf(t, h8, h9));
    }

    double DensityIR::evaluateWeirdScaled(const IRNode &node, int x, int y, int z,
                                          std::function<double(uint32_t, double, double, double)> &noiseSampler) const
    {
      // Evaluate input to get rarity value
      double input = evaluateNode(node.child1, x, y, z, noiseSampler);

      // Get scale based on mapper type
      double scale;
      if (node.data.weirdScaled.mapperType == 0)
      {
        // TYPE1 - spaghetti rarity 3D
        scale = getSpaghettiRarity3D(input);
      }
      else
      {
        // TYPE2 - spaghetti rarity 2D
        scale = getSpaghettiRarity2D(input);
      }

      // Sample noise at scaled coordinates
      double noise = noiseSampler(node.data.weirdScaled.noiseIndex,
                                  x / scale, y / scale, z / scale);

      return scale * std::abs(noise);
    }

    // =============================================================================
    // GLSL Shader Compilation
    // =============================================================================
    // GPU Shader Compilation (Moved to gpu/ module)
    // =============================================================================

    // NOTE: compileToGLSL() and compileToHLSL() have been removed.
    // GPU shader compilation is now handled by the gpu/ module.
    // See: native/src/gpu/ir_compiler.h

    // =============================================================================
    // Function Registry
    // =============================================================================

    void DensityFunctionRegistry::registerFunction(const std::string &name, std::unique_ptr<DensityIR> ir)
    {
      uint32_t id = getOrCreateId(name);
      if (id >= functions_.size())
      {
        functions_.resize(id + 1);
      }
      functions_[id] = std::move(ir);
    }

    const DensityIR *DensityFunctionRegistry::getFunction(const std::string &name) const
    {
      auto it = nameToId_.find(name);
      if (it == nameToId_.end())
        return nullptr;
      return getFunction(it->second);
    }

    const DensityIR *DensityFunctionRegistry::getFunction(uint32_t id) const
    {
      if (id >= functions_.size())
        return nullptr;
      return functions_[id].get();
    }

    uint32_t DensityFunctionRegistry::getOrCreateId(const std::string &name)
    {
      auto it = nameToId_.find(name);
      if (it != nameToId_.end())
      {
        return it->second;
      }
      uint32_t newId = static_cast<uint32_t>(nameToId_.size());
      nameToId_[name] = newId;
      return newId;
    }

    // =============================================================================
    // Noise Data Parsing and Evaluation
    // =============================================================================

    // Helper to read a value from buffer
    template <typename T>
    static T readValue(const uint8_t *data, size_t &offset)
    {
      T value;
      std::memcpy(&value, data + offset, sizeof(T));
      offset += sizeof(T);
      return value;
    }

    void DensityIR::parseNoiseData(const uint8_t *data, size_t size, uint32_t noiseOffset, uint32_t noiseCount)
    {
      noiseData.resize(noiseCount);
      size_t offset = noiseOffset;

      for (uint32_t i = 0; i < noiseCount; i++)
      {
        if (offset + 32 > size)
          break; // Minimum size for NormalNoiseData header

        NormalNoiseData &nnd = noiseData[i];
        nnd.xzScale = readValue<double>(data, offset);
        nnd.yScale = readValue<double>(data, offset);
        nnd.valueFactor = readValue<double>(data, offset);
        nnd.maxValue = readValue<double>(data, offset);

        // Read first PerlinNoise
        auto readPerlin = [&](PerlinNoiseData &pnd)
        {
          if (offset + 24 > size)
            return;

          pnd.firstOctave = readValue<int32_t>(data, offset);
          pnd.octaveCount = readValue<int32_t>(data, offset);
          pnd.lowestFreqInputFactor = readValue<double>(data, offset);
          pnd.lowestFreqValueFactor = readValue<double>(data, offset);

          // Read amplitudes
          pnd.amplitudes.resize(pnd.octaveCount);
          for (int32_t j = 0; j < pnd.octaveCount; j++)
          {
            if (offset + 8 > size)
              break;
            pnd.amplitudes[j] = readValue<double>(data, offset);
          }

          // Read validity flags
          std::vector<uint8_t> validFlags(pnd.octaveCount);
          for (int32_t j = 0; j < pnd.octaveCount; j++)
          {
            if (offset + 1 > size)
              break;
            validFlags[j] = readValue<uint8_t>(data, offset);
          }

          // Align to 8 bytes
          int padBytes = (8 - (pnd.octaveCount % 8)) % 8;
          offset += padBytes;

          // Read octave data
          pnd.octaves.resize(pnd.octaveCount);
          for (int32_t j = 0; j < pnd.octaveCount; j++)
          {
            if (validFlags[j] && offset + 280 <= size)
            {
              ImprovedNoiseOctave &oct = pnd.octaves[j];
              std::memcpy(oct.permutation, data + offset, 256);
              offset += 256;
              oct.xo = readValue<double>(data, offset);
              oct.yo = readValue<double>(data, offset);
              oct.zo = readValue<double>(data, offset);
            }
          }
        };

        readPerlin(nnd.first);
        readPerlin(nnd.second);
      }
    }

    void DensityIR::parseBlendedNoiseData(const uint8_t *data, size_t size, uint32_t blendedOffset, uint32_t count)
    {
      size_t offset = blendedOffset;

      // Helper to read PerlinNoise data
      auto readPerlin = [&](PerlinNoiseData &pnd)
      {
        if (offset + 24 > size)
          return;

        pnd.firstOctave = readValue<int32_t>(data, offset);
        pnd.octaveCount = readValue<int32_t>(data, offset);
        pnd.lowestFreqInputFactor = readValue<double>(data, offset);
        pnd.lowestFreqValueFactor = readValue<double>(data, offset);

        // Read amplitudes
        pnd.amplitudes.resize(pnd.octaveCount);
        for (int32_t j = 0; j < pnd.octaveCount; j++)
        {
          if (offset + 8 > size)
            break;
          pnd.amplitudes[j] = readValue<double>(data, offset);
        }

        // Read validity flags
        std::vector<uint8_t> validFlags(pnd.octaveCount);
        for (int32_t j = 0; j < pnd.octaveCount; j++)
        {
          if (offset + 1 > size)
            break;
          validFlags[j] = readValue<uint8_t>(data, offset);
        }

        // Align to 8 bytes
        int padBytes = (8 - (pnd.octaveCount % 8)) % 8;
        offset += padBytes;

        // Read octave data
        pnd.octaves.resize(pnd.octaveCount);
        for (int32_t j = 0; j < pnd.octaveCount; j++)
        {
          if (validFlags[j] && offset + 280 <= size)
          {
            ImprovedNoiseOctave &oct = pnd.octaves[j];
            std::memcpy(oct.permutation, data + offset, 256);
            offset += 256;
            oct.xo = readValue<double>(data, offset);
            oct.yo = readValue<double>(data, offset);
            oct.zo = readValue<double>(data, offset);
          }
        }
      };

      for (uint32_t i = 0; i < count; i++)
      {
        if (offset + 4 > size)
          break;

        // Read noise index for this BlendedNoise
        uint32_t noiseIdx = readValue<uint32_t>(data, offset);

        // Ensure blendedNoiseData is large enough
        if (noiseIdx >= blendedNoiseData.size())
        {
          blendedNoiseData.resize(noiseIdx + 1);
        }

        BlendedNoiseData &bnd = blendedNoiseData[noiseIdx];

        // Read scale parameters (64 bytes = 8 doubles)
        if (offset + 64 > size)
          break;
        bnd.xzScale = readValue<double>(data, offset);
        bnd.yScale = readValue<double>(data, offset);
        bnd.xzFactor = readValue<double>(data, offset);
        bnd.yFactor = readValue<double>(data, offset);
        bnd.smearScaleMultiplier = readValue<double>(data, offset);
        bnd.xzMultiplier = readValue<double>(data, offset);
        bnd.yMultiplier = readValue<double>(data, offset);
        bnd.maxValue = readValue<double>(data, offset);

        // Read the three PerlinNoise instances
        readPerlin(bnd.minLimitNoise);
        readPerlin(bnd.maxLimitNoise);
        readPerlin(bnd.mainNoise);
      }
    }

    // Perlin noise gradient function
    static double grad(int hash, double x, double y, double z)
    {
      int h = hash & 15;
      double u = h < 8 ? x : y;
      double v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
      return ((h & 1) == 0 ? u : -u) + ((h & 2) == 0 ? v : -v);
    }

    // Smooth interpolation
    static double smoothstep(double t)
    {
      return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    }

    // Linear interpolation for Perlin noise
    static double perlinLerp(double t, double a, double b)
    {
      return a + t * (b - a);
    }

    double ImprovedNoiseOctave::sample(double x, double y, double z) const
    {
      // Apply offset
      double fx = x + xo;
      double fy = y + yo;
      double fz = z + zo;

      // Get integer coordinates
      int X = static_cast<int>(std::floor(fx)) & 255;
      int Y = static_cast<int>(std::floor(fy)) & 255;
      int Z = static_cast<int>(std::floor(fz)) & 255;

      // Get fractional coordinates
      fx -= std::floor(fx);
      fy -= std::floor(fy);
      fz -= std::floor(fz);

      // Smooth curves
      double u = smoothstep(fx);
      double v = smoothstep(fy);
      double w = smoothstep(fz);

      // Hash coordinates
      int A = permutation[X] + Y;
      int AA = permutation[A & 255] + Z;
      int AB = permutation[(A + 1) & 255] + Z;
      int B = permutation[(X + 1) & 255] + Y;
      int BA = permutation[B & 255] + Z;
      int BB = permutation[(B + 1) & 255] + Z;

      // Blend
      return perlinLerp(w,
                        perlinLerp(v,
                                   perlinLerp(u, grad(permutation[AA & 255], fx, fy, fz),
                                              grad(permutation[BA & 255], fx - 1, fy, fz)),
                                   perlinLerp(u, grad(permutation[AB & 255], fx, fy - 1, fz),
                                              grad(permutation[BB & 255], fx - 1, fy - 1, fz))),
                        perlinLerp(v,
                                   perlinLerp(u, grad(permutation[(AA + 1) & 255], fx, fy, fz - 1),
                                              grad(permutation[(BA + 1) & 255], fx - 1, fy, fz - 1)),
                                   perlinLerp(u, grad(permutation[(AB + 1) & 255], fx, fy - 1, fz - 1),
                                              grad(permutation[(BB + 1) & 255], fx - 1, fy - 1, fz - 1))));
    }

    double ImprovedNoiseOctave::sampleWithYScale(double x, double y, double z, double yScale, double yMax) const
    {
      // Apply offset - match Minecraft's ImprovedNoise.noise(x, y, z, yScale, yMax)
      double d0 = x + xo;
      double d1 = y + yo;
      double d2 = z + zo;

      // Get integer grid coordinates
      int gridX = static_cast<int>(std::floor(d0));
      int gridY = static_cast<int>(std::floor(d1));
      int gridZ = static_cast<int>(std::floor(d2));

      // Get fractional deltas
      double deltaX = d0 - std::floor(d0);
      double deltaY = d1 - std::floor(d1);
      double deltaZ = d2 - std::floor(d2);

      // Compute d6 (yScale adjustment) - this is the "weird" part
      double d6 = 0.0;
      if (yScale != 0.0)
      {
        double d7 = (yMax >= 0.0 && yMax < deltaY) ? yMax : deltaY;
        d6 = std::floor(d7 / yScale + 1.0E-7) * yScale;
      }

      // weirdDeltaY is used for gradient computation, but deltaY is used for smoothstep
      double weirdDeltaY = deltaY - d6;

      // Smoothstep uses original deltaY, NOT weirdDeltaY
      double u = smoothstep(deltaX);
      double v = smoothstep(deltaY); // Original deltaY for interpolation
      double w = smoothstep(deltaZ);

      // Hash coordinates using grid positions
      int X = gridX & 255;
      int Y = gridY & 255;
      int Z = gridZ & 255;

      int i = permutation[X];
      int j = permutation[(X + 1) & 255];
      int k = permutation[(i + Y) & 255];
      int l = permutation[(i + Y + 1) & 255];
      int i1 = permutation[(j + Y) & 255];
      int j1 = permutation[(j + Y + 1) & 255];

      // Gradient dot products using weirdDeltaY
      double d00 = grad(permutation[(k + Z) & 255], deltaX, weirdDeltaY, deltaZ);
      double d01 = grad(permutation[(i1 + Z) & 255], deltaX - 1.0, weirdDeltaY, deltaZ);
      double d10 = grad(permutation[(l + Z) & 255], deltaX, weirdDeltaY - 1.0, deltaZ);
      double d11 = grad(permutation[(j1 + Z) & 255], deltaX - 1.0, weirdDeltaY - 1.0, deltaZ);
      double d02 = grad(permutation[(k + Z + 1) & 255], deltaX, weirdDeltaY, deltaZ - 1.0);
      double d03 = grad(permutation[(i1 + Z + 1) & 255], deltaX - 1.0, weirdDeltaY, deltaZ - 1.0);
      double d12 = grad(permutation[(l + Z + 1) & 255], deltaX, weirdDeltaY - 1.0, deltaZ - 1.0);
      double d13 = grad(permutation[(j1 + Z + 1) & 255], deltaX - 1.0, weirdDeltaY - 1.0, deltaZ - 1.0);

      // Trilinear interpolation using smoothstep values (with original deltaY)
      return perlinLerp(w,
                        perlinLerp(v,
                                   perlinLerp(u, d00, d01),
                                   perlinLerp(u, d10, d11)),
                        perlinLerp(v,
                                   perlinLerp(u, d02, d03),
                                   perlinLerp(u, d12, d13)));
    }

    // PerlinNoise.wrap() - prevents precision issues at large coordinates
    // Same as Java's PerlinNoise.wrap()
    inline double perlinWrap(double value)
    {
      constexpr double ROUND_OFF = 3.3554432E7;
      return value - std::floor(value / ROUND_OFF + 0.5) * ROUND_OFF;
    }

    double PerlinNoiseData::getValue(double x, double y, double z) const
    {
      if (octaveCount == 0)
        return 0.0;

      double value = 0.0;
      double inputF = lowestFreqInputFactor;
      double valueF = lowestFreqValueFactor;

      for (int32_t i = 0; i < octaveCount; i++)
      {
        if (i < static_cast<int32_t>(amplitudes.size()) && amplitudes[i] != 0.0 &&
            i < static_cast<int32_t>(octaves.size()))
        {
          // Apply wrap() to prevent precision issues at large coordinates
          // This matches Java's PerlinNoise.getValue()
          double noise = octaves[i].sample(
              perlinWrap(x * inputF),
              perlinWrap(y * inputF),
              perlinWrap(z * inputF));
          value += amplitudes[i] * valueF * noise;
        }
        inputF *= 2.0;
        valueF /= 2.0;
      }

      return value;
    }

    // INPUT_FACTOR from NormalNoise.java
    static constexpr double NORMAL_NOISE_INPUT_FACTOR = 1.0181268882175227;

    double NormalNoiseData::getValue(double x, double y, double z) const
    {
      // Note: The caller (evaluateNode for Noise case) has already applied xzScale and yScale
      // So the incoming x, y, z are already scaled coordinates.
      // We should NOT apply xzScale/yScale again here!

      // First PerlinNoise uses the coordinates directly
      double firstVal = first.getValue(x, y, z);

      // Second PerlinNoise uses INPUT_FACTOR scaled coordinates
      // This matches Minecraft's NormalNoise.getValue() implementation
      double sx2 = x * NORMAL_NOISE_INPUT_FACTOR;
      double sy2 = y * NORMAL_NOISE_INPUT_FACTOR;
      double sz2 = z * NORMAL_NOISE_INPUT_FACTOR;
      double secondVal = second.getValue(sx2, sy2, sz2);

      return (firstVal + secondVal) * valueFactor;
    }

    double DensityIR::sampleNoise(uint32_t noiseIdx, double x, double y, double z) const
    {
      if (noiseIdx >= noiseData.size())
      {
        return 0.0;
      }
      return noiseData[noiseIdx].getValue(x, y, z);
    }

    // =============================================================================
    // BlendedNoise Evaluation
    // =============================================================================

    // Note: perlinWrap() is defined above PerlinNoiseData::getValue()

    double BlendedNoiseData::compute(int blockX, int blockY, int blockZ) const
    {
      // Compute scaled coordinates - matches Minecraft BlendedNoise.compute()
      double d0 = static_cast<double>(blockX) * xzMultiplier;
      double d1 = static_cast<double>(blockY) * yMultiplier;
      double d2 = static_cast<double>(blockZ) * xzMultiplier;

      // Main noise coordinates (scaled by factor)
      double d3 = d0 / xzFactor;
      double d4 = d1 / yFactor;
      double d5 = d2 / xzFactor;

      // Smear parameters
      double d6 = yMultiplier * smearScaleMultiplier;
      double d7 = d6 / yFactor;

      // Sample main noise (8 octaves)
      // Note: getOctaveNoise(i) returns noiseLevels[length - 1 - i], so we need to reverse index
      double d10 = 0.0;
      double d11 = 1.0;
      int mainOctaveCount = static_cast<int>(mainNoise.octaveCount);

      for (int i = 0; i < 8; i++)
      {
        // Reverse index to match Java's getOctaveNoise() behavior
        // getOctaveNoise(i) returns noiseLevels[length - 1 - i]
        int octIdx = mainOctaveCount - 1 - i;
        if (octIdx >= 0 && octIdx < mainOctaveCount &&
            octIdx < static_cast<int>(mainNoise.octaves.size()) &&
            octIdx < static_cast<int>(mainNoise.amplitudes.size()) &&
            mainNoise.amplitudes[octIdx] != 0.0)
        { // Check amplitude to verify octave validity
          // Use sampleWithYScale which correctly separates weirdDeltaY for gradient
          // and original deltaY for smoothstep interpolation
          double noiseVal = mainNoise.octaves[octIdx].sampleWithYScale(
              perlinWrap(d3 * d11),
              perlinWrap(d4 * d11),
              perlinWrap(d5 * d11),
              d7 * d11, // yScale
              d4 * d11  // yMax
          );
          d10 += noiseVal / d11;
        }
        d11 /= 2.0;
      }

      // Interpolation factor from main noise
      double d16 = (d10 / 10.0 + 1.0) / 2.0;
      bool flag1 = d16 >= 1.0; // Skip minLimit if interpolation is 1.0
      bool flag2 = d16 <= 0.0; // Skip maxLimit if interpolation is 0.0

      // Sample limit noises (16 octaves each)
      double d8 = 0.0; // minLimit
      double d9 = 0.0; // maxLimit
      d11 = 1.0;
      int minLimitOctaveCount = static_cast<int>(minLimitNoise.octaveCount);
      int maxLimitOctaveCount = static_cast<int>(maxLimitNoise.octaveCount);

      for (int j = 0; j < 16; j++)
      {
        double d12 = perlinWrap(d0 * d11);
        double d13 = perlinWrap(d1 * d11);
        double d14 = perlinWrap(d2 * d11);
        double d15 = d6 * d11;

        // Sample minLimitNoise if needed
        if (!flag1)
        {
          // Reverse index to match Java's getOctaveNoise() behavior
          int octIdx = minLimitOctaveCount - 1 - j;
          if (octIdx >= 0 && octIdx < minLimitOctaveCount &&
              octIdx < static_cast<int>(minLimitNoise.octaves.size()) &&
              octIdx < static_cast<int>(minLimitNoise.amplitudes.size()) &&
              minLimitNoise.amplitudes[octIdx] != 0.0)
          { // Check amplitude to verify octave validity
            // Use sampleWithYScale for correct yScale handling
            double noiseVal = minLimitNoise.octaves[octIdx].sampleWithYScale(
                d12, d13, d14,
                d15,     // yScale
                d1 * d11 // yMax
            );
            d8 += noiseVal / d11;
          }
        }

        // Sample maxLimitNoise if needed
        if (!flag2)
        {
          // Reverse index to match Java's getOctaveNoise() behavior
          int octIdx = maxLimitOctaveCount - 1 - j;
          if (octIdx >= 0 && octIdx < maxLimitOctaveCount &&
              octIdx < static_cast<int>(maxLimitNoise.octaves.size()) &&
              octIdx < static_cast<int>(maxLimitNoise.amplitudes.size()) &&
              maxLimitNoise.amplitudes[octIdx] != 0.0)
          { // Check amplitude to verify octave validity
            // Use sampleWithYScale for correct yScale handling
            double noiseVal = maxLimitNoise.octaves[octIdx].sampleWithYScale(
                d12, d13, d14,
                d15,     // yScale
                d1 * d11 // yMax
            );
            d9 += noiseVal / d11;
          }
        }

        d11 /= 2.0;
      }

      // clampedLerp(d8 / 512.0, d9 / 512.0, d16) / 128.0
      double minVal = d8 / 512.0;
      double maxVal = d9 / 512.0;
      double t = std::clamp(d16, 0.0, 1.0);
      return (minVal + t * (maxVal - minVal)) / 128.0;
    }

    // =============================================================================
    // SimplexNoise Implementation
    // =============================================================================

    namespace
    {
      // Gradient vectors for simplex noise (same as Minecraft)
      constexpr int SIMPLEX_GRADIENT[16][3] = {
          {1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0}, {1, 0, 1}, {-1, 0, 1}, {1, 0, -1}, {-1, 0, -1}, {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1}, {1, 1, 0}, {0, -1, 1}, {-1, 1, 0}, {0, -1, -1}};

      constexpr double SQRT_3 = 1.7320508075688772;
      constexpr double F2 = 0.5 * (SQRT_3 - 1.0); // ~0.366
      constexpr double G2 = (3.0 - SQRT_3) / 6.0; // ~0.211

      inline double simplexDot(const int *gradient, double x, double y, double z)
      {
        return gradient[0] * x + gradient[1] * y + gradient[2] * z;
      }
    }

    double SimplexNoiseData::getCornerNoise3D(int gradientIndex, double x, double y, double z, double offset) const
    {
      double d1 = offset - x * x - y * y - z * z;
      if (d1 < 0.0)
      {
        return 0.0;
      }
      d1 *= d1;
      return d1 * d1 * simplexDot(SIMPLEX_GRADIENT[gradientIndex], x, y, z);
    }

    double SimplexNoiseData::getValue(double x, double y) const
    {
      // 2D Simplex noise following Minecraft's SimplexNoise.getValue(double, double)
      double s = (x + y) * F2;
      int i = static_cast<int>(std::floor(x + s));
      int j = static_cast<int>(std::floor(y + s));
      double t = static_cast<double>(i + j) * G2;
      double X0 = static_cast<double>(i) - t;
      double Y0 = static_cast<double>(j) - t;
      double x0 = x - X0;
      double y0 = y - Y0;

      // Determine which simplex we're in
      int i1, j1;
      if (x0 > y0)
      {
        i1 = 1;
        j1 = 0;
      }
      else
      {
        i1 = 0;
        j1 = 1;
      }

      double x1 = x0 - static_cast<double>(i1) + G2;
      double y1 = y0 - static_cast<double>(j1) + G2;
      double x2 = x0 - 1.0 + 2.0 * G2;
      double y2 = y0 - 1.0 + 2.0 * G2;

      int ii = i & 0xFF;
      int jj = j & 0xFF;
      int gi0 = p(ii + p(jj)) % 12;
      int gi1 = p(ii + i1 + p(jj + j1)) % 12;
      int gi2 = p(ii + 1 + p(jj + 1)) % 12;

      // Calculate contributions from corners
      double n0 = getCornerNoise3D(gi0, x0, y0, 0.0, 0.5);
      double n1 = getCornerNoise3D(gi1, x1, y1, 0.0, 0.5);
      double n2 = getCornerNoise3D(gi2, x2, y2, 0.0, 0.5);

      return 70.0 * (n0 + n1 + n2);
    }

    double SimplexNoiseData::getValue(double x, double y, double z) const
    {
      // 3D Simplex noise following Minecraft's SimplexNoise.getValue(double, double, double)
      constexpr double F3 = 1.0 / 3.0; // Skewing factor for 3D
      constexpr double G3 = 1.0 / 6.0; // Unskewing factor for 3D

      // Skew the input space to determine which simplex cell we're in
      double s = (x + y + z) * F3;
      int i = static_cast<int>(std::floor(x + s));
      int j = static_cast<int>(std::floor(y + s));
      int k = static_cast<int>(std::floor(z + s));

      // Unskew the cell origin back to (x, y, z) space
      double t = static_cast<double>(i + j + k) * G3;
      double X0 = static_cast<double>(i) - t;
      double Y0 = static_cast<double>(j) - t;
      double Z0 = static_cast<double>(k) - t;

      // The x,y,z distances from the cell origin
      double x0 = x - X0;
      double y0 = y - Y0;
      double z0 = z - Z0;

      // Determine which simplex we are in (6 possible tetrahedra)
      int i1, j1, k1; // Offsets for second corner
      int i2, j2, k2; // Offsets for third corner

      if (x0 >= y0)
      {
        if (y0 >= z0)
        {
          // X Y Z order
          i1 = 1;
          j1 = 0;
          k1 = 0;
          i2 = 1;
          j2 = 1;
          k2 = 0;
        }
        else if (x0 >= z0)
        {
          // X Z Y order
          i1 = 1;
          j1 = 0;
          k1 = 0;
          i2 = 1;
          j2 = 0;
          k2 = 1;
        }
        else
        {
          // Z X Y order
          i1 = 0;
          j1 = 0;
          k1 = 1;
          i2 = 1;
          j2 = 0;
          k2 = 1;
        }
      }
      else
      {
        if (y0 < z0)
        {
          // Z Y X order
          i1 = 0;
          j1 = 0;
          k1 = 1;
          i2 = 0;
          j2 = 1;
          k2 = 1;
        }
        else if (x0 < z0)
        {
          // Y Z X order
          i1 = 0;
          j1 = 1;
          k1 = 0;
          i2 = 0;
          j2 = 1;
          k2 = 1;
        }
        else
        {
          // Y X Z order
          i1 = 0;
          j1 = 1;
          k1 = 0;
          i2 = 1;
          j2 = 1;
          k2 = 0;
        }
      }

      // Offsets for corners in (x,y,z) coords
      double x1 = x0 - static_cast<double>(i1) + G3;
      double y1 = y0 - static_cast<double>(j1) + G3;
      double z1 = z0 - static_cast<double>(k1) + G3;
      double x2 = x0 - static_cast<double>(i2) + 2.0 * G3;
      double y2 = y0 - static_cast<double>(j2) + 2.0 * G3;
      double z2 = z0 - static_cast<double>(k2) + 2.0 * G3;
      double x3 = x0 - 1.0 + 3.0 * G3;
      double y3 = y0 - 1.0 + 3.0 * G3;
      double z3 = z0 - 1.0 + 3.0 * G3;

      // Hash coordinates to gradient indices
      int ii = i & 0xFF;
      int jj = j & 0xFF;
      int kk = k & 0xFF;
      int gi0 = p(ii + p(jj + p(kk))) % 12;
      int gi1 = p(ii + i1 + p(jj + j1 + p(kk + k1))) % 12;
      int gi2 = p(ii + i2 + p(jj + j2 + p(kk + k2))) % 12;
      int gi3 = p(ii + 1 + p(jj + 1 + p(kk + 1))) % 12;

      // Calculate noise contributions from the four corners
      double n0 = getCornerNoise3D(gi0, x0, y0, z0, 0.6);
      double n1 = getCornerNoise3D(gi1, x1, y1, z1, 0.6);
      double n2 = getCornerNoise3D(gi2, x2, y2, z2, 0.6);
      double n3 = getCornerNoise3D(gi3, x3, y3, z3, 0.6);

      // Sum up and scale the result to cover [-1, 1]
      return 32.0 * (n0 + n1 + n2 + n3);
    }

    // =============================================================================
    // PerlinSimplexNoise Implementation
    // =============================================================================

    double PerlinSimplexNoiseData::getValue(double x, double y, bool useNoiseOffsets) const
    {
      double result = 0.0;
      double freqFactor = highestFreqInputFactor;
      double valueFactor = highestFreqValueFactor;

      for (int32_t i = 0; i < octaveCount && i < MAX_OCTAVES; i++)
      {
        if (octaveValid[i])
        {
          const auto &octave = octaves[i];
          double ox = useNoiseOffsets ? octave.xo : 0.0;
          double oy = useNoiseOffsets ? octave.yo : 0.0;
          result += octave.getValue(x * freqFactor + ox, y * freqFactor + oy) * valueFactor;
        }
        freqFactor /= 2.0;
        valueFactor *= 2.0;
      }

      return result;
    }

    // =============================================================================
    // EndIsland Implementation
    // =============================================================================

    float EndIslandData::getHeightValue(int x, int z) const
    {
      int i = x / 2;
      int j = z / 2;
      int k = x % 2;
      int l = z % 2;

      // Base value: distance from center
      float f = 100.0f - std::sqrt(static_cast<float>(x * x + z * z)) * 8.0f;
      f = std::clamp(f, -100.0f, 80.0f);

      // Check surrounding 25x25 grid for islands
      for (int i1 = -12; i1 <= 12; i1++)
      {
        for (int j1 = -12; j1 <= 12; j1++)
        {
          int64_t k1 = static_cast<int64_t>(i + i1);
          int64_t l1 = static_cast<int64_t>(j + j1);

          // Skip if too close to center or noise above threshold
          if (k1 * k1 + l1 * l1 > 4096L &&
              islandNoise.getValue(static_cast<double>(k1), static_cast<double>(l1)) < -0.9)
          {
            // Calculate island size based on coordinates
            float f1 = (std::abs(static_cast<float>(k1)) * 3439.0f +
                        std::abs(static_cast<float>(l1)) * 147.0f);
            f1 = std::fmod(f1, 13.0f) + 9.0f;

            float f2 = static_cast<float>(k - i1 * 2);
            float f3 = static_cast<float>(l - j1 * 2);
            float f4 = 100.0f - std::sqrt(f2 * f2 + f3 * f3) * f1;
            f4 = std::clamp(f4, -100.0f, 80.0f);
            f = std::max(f, f4);
          }
        }
      }

      return f;
    }

    double EndIslandData::compute(int blockX, int blockZ) const
    {
      // Match Minecraft's EndIslandDensityFunction.compute()
      // It divides block coordinates by 8 before calling getHeightValue
      return (static_cast<double>(getHeightValue(blockX / 8, blockZ / 8)) - 8.0) / 128.0;
    }

    // =============================================================================
    // EndIsland Data Parsing
    // =============================================================================

    void DensityIR::parseEndIslandData(const uint8_t *data, size_t size, uint32_t offset, uint32_t count)
    {
      // Each EndIslandData contains:
      // - 512 int32_t permutation values (2048 bytes)
      // - 3 double values: xo, yo, zo (24 bytes)
      // Total: 2072 bytes per entry
      constexpr size_t ENTRY_SIZE = 512 * sizeof(int32_t) + 3 * sizeof(double);

      if (offset + count * ENTRY_SIZE > size)
      {
        throw std::runtime_error("DensityIR: Buffer too small for EndIsland data");
      }

      endIslandData.resize(count);
      const uint8_t *ptr = data + offset;

      for (uint32_t i = 0; i < count; i++)
      {
        auto &entry = endIslandData[i];

        // Read permutation table (512 int32_t values)
        const int32_t *permPtr = reinterpret_cast<const int32_t *>(ptr);
        for (int j = 0; j < 512; j++)
        {
          entry.islandNoise.permutation[j] = permPtr[j];
        }
        ptr += 512 * sizeof(int32_t);

        // Read xo, yo, zo
        std::memcpy(&entry.islandNoise.xo, ptr, sizeof(double));
        ptr += sizeof(double);
        std::memcpy(&entry.islandNoise.yo, ptr, sizeof(double));
        ptr += sizeof(double);
        std::memcpy(&entry.islandNoise.zo, ptr, sizeof(double));
        ptr += sizeof(double);
      }
    }

    // =============================================================================
    // PerlinSimplexNoise Data Parsing
    // =============================================================================

    void DensityIR::parsePerlinSimplexData(const uint8_t *data, size_t size, uint32_t offset, uint32_t count)
    {
      // PerlinSimplexNoiseData format (v5):
      // Header: 24 bytes
      //   - highestFreqInputFactor: double (8 bytes)
      //   - highestFreqValueFactor: double (8 bytes)
      //   - octaveCount: int32_t (4 bytes)
      //   - padding: 4 bytes
      // octaveValid flags: 16 bytes (one uint8_t per octave, MAX_OCTAVES=16)
      // Per valid octave: 2072 bytes each
      //   - permutation: 512 int32_t (2048 bytes)
      //   - xo, yo, zo: 3 doubles (24 bytes)

      perlinSimplexData.resize(count);
      const uint8_t *ptr = data + offset;

      for (uint32_t i = 0; i < count; i++)
      {
        auto &entry = perlinSimplexData[i];

        // Read frequency factors
        std::memcpy(&entry.highestFreqInputFactor, ptr, sizeof(double));
        ptr += sizeof(double);
        std::memcpy(&entry.highestFreqValueFactor, ptr, sizeof(double));
        ptr += sizeof(double);

        // Read octave count
        std::memcpy(&entry.octaveCount, ptr, sizeof(int32_t));
        ptr += sizeof(int32_t);

        // Skip padding
        ptr += 4;

        // Clamp octave count to max
        int32_t octavesToRead = std::min(entry.octaveCount,
                                         static_cast<int32_t>(PerlinSimplexNoiseData::MAX_OCTAVES));

        // Read all octaveValid flags (16 bytes)
        for (int j = 0; j < PerlinSimplexNoiseData::MAX_OCTAVES; j++)
        {
          entry.octaveValid[j] = (ptr[j] != 0);
        }
        ptr += PerlinSimplexNoiseData::MAX_OCTAVES; // 16 bytes

        // Read data for each valid octave
        for (int32_t j = 0; j < octavesToRead; j++)
        {
          if (entry.octaveValid[j])
          {
            auto &octave = entry.octaves[j];

            // Read permutation table (512 int32_t values)
            const int32_t *permPtr = reinterpret_cast<const int32_t *>(ptr);
            for (int k = 0; k < 512; k++)
            {
              octave.permutation[k] = permPtr[k];
            }
            ptr += 512 * sizeof(int32_t);

            // Read xo, yo, zo
            std::memcpy(&octave.xo, ptr, sizeof(double));
            ptr += sizeof(double);
            std::memcpy(&octave.yo, ptr, sizeof(double));
            ptr += sizeof(double);
            std::memcpy(&octave.zo, ptr, sizeof(double));
            ptr += sizeof(double);
          }
        }
      }
    }

    // =============================================================================
    // BiomeSearchTree Implementation
    // =============================================================================

    int64_t BiomeParameterPoint::fitness(const ClimateTargetPoint &target) const
    {
      // Calculate squared distance across all 7 dimensions
      // Matches Minecraft's Climate.ParameterPoint.fitness()
      int64_t d0 = temperature.distance(target.temperature);
      int64_t d1 = humidity.distance(target.humidity);
      int64_t d2 = continentalness.distance(target.continentalness);
      int64_t d3 = erosion.distance(target.erosion);
      int64_t d4 = depth.distance(target.depth);
      int64_t d5 = weirdness.distance(target.weirdness);

      // Sum of squared distances + offset²
      return d0 * d0 + d1 * d1 + d2 * d2 + d3 * d3 + d4 * d4 + d5 * d5 + offset * offset;
    }

    uint32_t BiomeSearchTree::findBiome(const ClimateTargetPoint &target) const
    {
      int64_t fitness;
      return findBiomeWithFitness(target, &fitness);
    }

    uint32_t BiomeSearchTree::findBiomeWithFitness(const ClimateTargetPoint &target, int64_t *outFitness) const
    {
      if (entries.empty())
      {
        if (outFitness)
          *outFitness = INT64_MAX;
        return 0; // No biome found
      }

      uint32_t bestBiome = entries[0].biomeId;
      int64_t bestFitness = entries[0].parameters.fitness(target);

      // Brute-force search through all entries
      for (size_t i = 1; i < entries.size(); ++i)
      {
        int64_t fitness = entries[i].parameters.fitness(target);
        if (fitness < bestFitness)
        {
          bestFitness = fitness;
          bestBiome = entries[i].biomeId;
        }
      }

      if (outFitness)
        *outFitness = bestFitness;
      return bestBiome;
    }

    void DensityIR::parseBiomeSearchTree(const uint8_t *data, size_t size, uint32_t offset, uint32_t count)
    {
      // Validate buffer bounds
      size_t required = offset + count * sizeof(BiomeEntry);
      if (required > size)
      {
        throw std::runtime_error("DensityIR: Buffer too small for BiomeSearchTree data");
      }

      biomeSearchTree.entries.resize(count);
      std::memcpy(biomeSearchTree.entries.data(), data + offset, count * sizeof(BiomeEntry));
    }

  } // namespace generator
} // namespace crust