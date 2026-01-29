/**
 * @file density_ir.h
 * @brief Intermediate Representation (IR) for DensityFunction system
 *
 * This IR mirrors Minecraft's DensityFunction types and enables:
 * 1. Serialization from Java to native code
 * 2. CPU evaluation for validation and fallback
 * 3. Data source for GPU shader compilation (see gpu/ module)
 *
 * The IR uses a flat array representation with indices for efficient
 * serialization and GPU-friendly memory layout.
 *
 * GPU shader compilation has been moved to the gpu/ module:
 * - See native/src/gpu/ir_compiler.h for GLSL/SPIR-V generation
 */

#pragma once

#include <cstdint>
#include <vector>
#include <span>
#include <memory>
#include <string>
#include <functional>
#include <unordered_map>

namespace crust
{
  namespace generator
  {

    /**
     * @brief Node type enumeration matching DensityFunctions types
     */
    enum class IRNodeType : uint8_t
    {
      // === Leaf Nodes (No children) ===
      Constant = 0,         // Constant value
      YClampedGradient = 1, // Linear interpolation based on Y
      Noise = 2,            // Noise sampling with xzScale/yScale
      BlendAlpha = 3,       // Returns 1.0 (blend weight)
      BlendOffset = 4,      // Returns 0.0 (blend offset)
      EndIsland = 5,        // End island density

      // === Unary Operators (1 child) ===
      Abs = 10,             // abs(input)
      Square = 11,          // input * input
      Cube = 12,            // input * input * input
      HalfNegative = 13,    // input > 0 ? input : input * 0.5
      QuarterNegative = 14, // input > 0 ? input : input * 0.25
      Squeeze = 15,         // clamp then polynomial
      Clamp = 16,           // clamp(input, min, max)

      // === Binary Operators (2 children) ===
      Add = 20, // a + b
      Mul = 21, // a * b
      Min = 22, // min(a, b)
      Max = 23, // max(a, b)

      // === Complex Nodes ===
      RangeChoice = 30,  // input in [min,max) ? whenInRange : whenOutOfRange
      Spline = 31,       // Cubic spline interpolation
      ShiftedNoise = 32, // Noise with coordinate shifts
      Shift = 33,        // Offset value from noise
      ShiftA = 34,       // Shift using Z,X axes
      ShiftB = 35,       // Shift using Z,X axes (different offset)
      WeirdScaled = 36,  // Special scaling for spaghetti caves
      BlendDensity = 37, // Blend with neighboring chunks
      BlendedNoise = 38, // 3D terrain noise (three PerlinNoise components)

      // === Markers (for caching, GPU can ignore) ===
      Interpolated = 40,
      FlatCache = 41,
      Cache2D = 42,
      CacheOnce = 43,
      CacheAllInCell = 44,

      // === Special ===
      Beardifier = 50, // Structure density modification
      Reference = 51,  // Reference to another function by ID

      // === Surface Height (MC 1.21.11+) ===
      FindTopSurface = 60, // Search for top surface Y where density > 0
    };

    /**
     * @brief Noise parameters for Noise/ShiftedNoise nodes (48 bytes)
     */
    struct NoiseParams
    {
      int64_t seedOffset;   // Seed offset for this noise (8 bytes)
      double xzScale;       // Horizontal scale (8 bytes)
      double yScale;        // Vertical scale (8 bytes)
      uint8_t octaves;      // Number of octaves (1 byte)
      uint8_t _pad1[3];     // Padding (3 bytes)
      uint32_t _pad2;       // Padding (4 bytes)
      double amplitudeLow;  // Amplitude for low frequencies (8 bytes)
      double amplitudeHigh; // Amplitude for high frequencies (8 bytes)
    };

    static_assert(sizeof(NoiseParams) == 48, "NoiseParams must be 48 bytes");

    /**
     * @brief Single ImprovedNoise octave data (280 bytes)
     *
     * Contains the complete random state of one Perlin noise octave.
     */
    struct ImprovedNoiseOctave
    {
      uint8_t permutation[256]; // Permutation table
      double xo, yo, zo;        // Origin offset

      // Compute Perlin noise at (x, y, z) - basic version
      double sample(double x, double y, double z) const;

      // Compute Perlin noise with yScale/yMax adjustment (for BlendedNoise)
      // This matches Minecraft's ImprovedNoise.noise(x, y, z, yScale, yMax)
      double sampleWithYScale(double x, double y, double z, double yScale, double yMax) const;
    };

    static_assert(sizeof(ImprovedNoiseOctave) == 280, "ImprovedNoiseOctave must be 280 bytes");

    /**
     * @brief Complete PerlinNoise data (multi-octave)
     */
    struct PerlinNoiseData
    {
      int32_t firstOctave;                      // Starting octave (negative = higher frequency)
      int32_t octaveCount;                      // Number of octaves
      double lowestFreqInputFactor;             // pow(2, -firstOctave)
      double lowestFreqValueFactor;             // Computed normalization
      std::vector<double> amplitudes;           // Amplitude for each octave
      std::vector<ImprovedNoiseOctave> octaves; // Actual noise data

      // Evaluate this PerlinNoise
      double getValue(double x, double y, double z) const;
    };

    /**
     * @brief Complete NormalNoise data
     *
     * Contains two PerlinNoise instances (first and second) with all random state.
     */
    struct NormalNoiseData
    {
      double xzScale; // Coordinate scale (from node)
      double yScale;
      double valueFactor; // Output normalization factor
      double maxValue;
      PerlinNoiseData first;
      PerlinNoiseData second;

      // Evaluate this NormalNoise
      double getValue(double x, double y, double z) const;
    };

    /**
     * @brief Complete BlendedNoise data for 3D terrain generation
     *
     * Contains three PerlinNoise instances (minLimitNoise, maxLimitNoise, mainNoise)
     * plus scale parameters for the complex interpolation.
     */
    struct BlendedNoiseData
    {
      double xzScale;                // XZ coordinate scale
      double yScale;                 // Y coordinate scale
      double xzFactor;               // XZ factor for main noise
      double yFactor;                // Y factor for main noise
      double smearScaleMultiplier;   // Smear scale multiplier
      double xzMultiplier;           // 684.412 * xzScale
      double yMultiplier;            // 684.412 * yScale
      double maxValue;               // Max output value
      PerlinNoiseData minLimitNoise; // 16 octaves
      PerlinNoiseData maxLimitNoise; // 16 octaves
      PerlinNoiseData mainNoise;     // 8 octaves

      // Evaluate this BlendedNoise
      double compute(int blockX, int blockY, int blockZ) const;
    };

    /**
     * @brief SimplexNoise data for End Island generation
     *
     * Contains the permutation table and origin offsets needed for 2D simplex noise.
     * This is used by EndIslandDensityFunction.
     */
    struct SimplexNoiseData
    {
      int32_t permutation[512]; // Permutation table (only first 256 values used)
      double xo, yo, zo;        // Origin offset

      // 2D simplex noise - used for End island generation and PerlinSimplexNoise
      double getValue(double x, double y) const;

      // 3D simplex noise - used for some decoration features
      double getValue(double x, double y, double z) const;

      // Helper for gradient contribution
      double getCornerNoise3D(int gradientIndex, double x, double y, double z, double offset) const;

    private:
      int p(int index) const { return permutation[index & 0xFF]; }
    };

    /**
     * @brief Complete data for End Island density function
     *
     * Contains SimplexNoise instance initialized from seed.
     * The algorithm checks for islands in a 25x25 grid around the sample point.
     */
    struct EndIslandData
    {
      SimplexNoiseData islandNoise;

      // Evaluate end island height at given grid coordinates
      // This is the core algorithm that samples islands
      float getHeightValue(int x, int z) const;

      // Full evaluation matching DensityFunction compute()
      double compute(int blockX, int blockZ) const;
    };

    /**
     * @brief Complete PerlinSimplexNoise data for multi-octave simplex noise
     *
     * Used for vegetation placement (BIOME_INFO_NOISE) and temperature (FROZEN_TEMPERATURE_NOISE)
     * during the decoration phase. Contains multiple SimplexNoise octaves.
     *
     * This matches Minecraft's PerlinSimplexNoise class which generates multiple octaves
     * of simplex noise (fractal Brownian motion).
     */
    struct PerlinSimplexNoiseData
    {
      static constexpr int MAX_OCTAVES = 16;

      double highestFreqInputFactor;         // pow(2, lastOctave) - frequency scaling
      double highestFreqValueFactor;         // 1 / (pow(2, octaveCount) - 1) - value normalization
      int32_t octaveCount;                   // Number of octaves
      bool octaveValid[MAX_OCTAVES];         // Which octaves have valid noise data
      SimplexNoiseData octaves[MAX_OCTAVES]; // Octave noise data

      /**
       * @brief Evaluate the multi-octave simplex noise at (x, y)
       * @param x X coordinate
       * @param y Y coordinate (treated as Z in 2D sense for surface features)
       * @param useNoiseOffsets If true, use xo/yo offsets from each octave
       * @return Noise value (typically in range [-1, 1])
       */
      double getValue(double x, double y, bool useNoiseOffsets = true) const;
    };

    // =============================================================================
    // Biome Search Tree Structures (for MultiNoise biome selection)
    // =============================================================================

    /**
     * @brief Climate parameter range (min/max pair, 16 bytes)
     *
     * Matches Minecraft's Climate.Parameter with quantized long values.
     * Values are scaled by 10000 (quantization factor).
     */
    struct ClimateParameter
    {
      int64_t min; // Minimum value (quantized)
      int64_t max; // Maximum value (quantized)

      /**
       * @brief Calculate distance from a point to this range
       * @param point Quantized point value
       * @return Distance (0 if point is within range)
       */
      int64_t distance(int64_t point) const
      {
        int64_t aboveMax = point - max;
        int64_t belowMin = min - point;
        return aboveMax > 0 ? aboveMax : (belowMin > 0 ? belowMin : 0);
      }
    };

    static_assert(sizeof(ClimateParameter) == 16, "ClimateParameter must be 16 bytes");

    /**
     * @brief Target point for biome sampling (48 bytes)
     *
     * Contains the 6 climate parameters sampled from NoiseRouter.
     * All values are quantized (multiplied by 10000).
     */
    struct ClimateTargetPoint
    {
      int64_t temperature;
      int64_t humidity;
      int64_t continentalness;
      int64_t erosion;
      int64_t depth;
      int64_t weirdness;

      /**
       * @brief Create from unquantized float values
       */
      static ClimateTargetPoint fromFloats(float temp, float humid, float cont,
                                           float eros, float depth, float weird)
      {
        constexpr float QUANT = 10000.0f;
        return {
            static_cast<int64_t>(temp * QUANT),
            static_cast<int64_t>(humid * QUANT),
            static_cast<int64_t>(cont * QUANT),
            static_cast<int64_t>(eros * QUANT),
            static_cast<int64_t>(depth * QUANT),
            static_cast<int64_t>(weird * QUANT)};
      }
    };

    static_assert(sizeof(ClimateTargetPoint) == 48, "ClimateTargetPoint must be 48 bytes");

    /**
     * @brief Biome parameter point defining a biome's climate requirements (128 bytes)
     *
     * Contains 6 climate parameter ranges plus an offset value.
     * The offset is added to fitness calculation to prefer certain biomes.
     */
    struct BiomeParameterPoint
    {
      ClimateParameter temperature;     // offset 0
      ClimateParameter humidity;        // offset 16
      ClimateParameter continentalness; // offset 32
      ClimateParameter erosion;         // offset 48
      ClimateParameter depth;           // offset 64
      ClimateParameter weirdness;       // offset 80
      int64_t offset;                   // offset 96 (bias value, quantized)

      /**
       * @brief Calculate fitness (squared distance) from a target point
       * @param target Target climate values
       * @return Squared distance (lower is better match)
       */
      int64_t fitness(const ClimateTargetPoint &target) const;
    };

    // 6 * 16 + 8 = 104 bytes
    static_assert(sizeof(BiomeParameterPoint) == 104, "BiomeParameterPoint must be 104 bytes");

    /**
     * @brief Entry in the biome list (112 bytes)
     *
     * Associates a BiomeParameterPoint with a biome ID.
     */
    struct BiomeEntry
    {
      BiomeParameterPoint parameters; // Climate requirements (104 bytes)
      uint32_t biomeId;               // Biome ID (registry index or hash)
      uint32_t _pad;                  // Padding to 8-byte align
    };

    // 104 + 4 + 4 = 112 bytes
    static_assert(sizeof(BiomeEntry) == 112, "BiomeEntry must be 112 bytes");

    /**
     * @brief Biome search tree for efficient MultiNoise lookup
     *
     * Uses a flat list with brute-force search for simplicity.
     * For large biome counts, can be upgraded to R-tree.
     */
    struct BiomeSearchTree
    {
      std::vector<BiomeEntry> entries;

      /**
       * @brief Find the best matching biome for a target point
       * @param target Climate target point
       * @return Biome ID of best match, or 0 if no entries
       */
      uint32_t findBiome(const ClimateTargetPoint &target) const;

      /**
       * @brief Find biome with detailed fitness info
       * @param target Climate target point
       * @param outFitness Output: fitness value of best match
       * @return Biome ID of best match
       */
      uint32_t findBiomeWithFitness(const ClimateTargetPoint &target, int64_t *outFitness) const;
    };

    /**
     * @brief Spline point for cubic spline interpolation (16 bytes)
     *
     * For nested splines, valueIndex points to another node.
     * For constant values, valueIndex points to a Constant node.
     */
    struct SplinePoint
    {
      float location;      // X value (input coordinate value)
      float derivative;    // Slope at this point (for Hermite interpolation)
      uint32_t valueIndex; // Index of node that provides the value
      uint32_t _pad;       // Padding to 16 bytes
    };

    static_assert(sizeof(SplinePoint) == 16, "SplinePoint must be 16 bytes");

    /**
     * @brief Spline entry metadata (8 bytes)
     */
    struct SplineEntry
    {
      uint32_t pointCount;  // Number of spline points
      uint32_t pointOffset; // Offset in spline points array
    };

    static_assert(sizeof(SplineEntry) == 8, "SplineEntry must be 8 bytes");

    /**
     * @brief NoiseTypeHint for Cache2D/FlatCache nodes
     *
     * When a Cache2D/FlatCache node references a known 2D noise function,
     * this hint allows the shader to read from pre-computed SSBO instead
     * of computing in Phase 1.
     *
     * 注意: OFFSET 已移除，因为 router.depth() 实际上是 3D 函数
     * (depth = yClampedGradient + offset, 其中 offset 包含 yClampedGradient)
     */
    enum class NoiseTypeHint : uint8_t
    {
      TEMPERATURE = 0,     ///< temperature noise
      HUMIDITY = 1,        ///< vegetation/humidity noise
      CONTINENTALNESS = 2, ///< overworld/continents
      EROSION = 3,         ///< overworld/erosion
      RIDGES = 4,          ///< overworld/ridges
      SHIFT_X = 5,         ///< shift_x
      SHIFT_Z = 6,         ///< shift_z
      UNKNOWN = 255        ///< use shared memory fallback
    };

    /**
     * @brief Compact IR node representation (48 bytes)
     *
     * This fixed-size layout enables efficient GPU buffer upload.
     */
    struct alignas(16) IRNode
    {
      IRNodeType type;
      uint8_t noiseTypeHint; ///< For Cache2D/FlatCache: which standard noise (0-7), or 255 for unknown
      uint8_t _pad[2];

      // Child indices (0xFFFFFFFF = no child)
      uint32_t child1; // First child or input
      uint32_t child2; // Second child (for binary ops)
      uint32_t child3; // Third child (for RangeChoice)
      uint32_t child4; // Fourth child (for RangeChoice whenOutOfRange)

      // Type-specific data (24 bytes)
      union
      {
        // Constant
        struct
        {
          double value;
          uint64_t _pad1;
          uint64_t _pad2;
        } constant;

        // YClampedGradient
        struct
        {
          int32_t fromY;
          int32_t toY;
          double fromValue;
          double toValue;
        } yGradient;

        // Clamp
        struct
        {
          double minValue;
          double maxValue;
          uint64_t _pad;
        } clamp;

        // RangeChoice thresholds
        struct
        {
          double minInclusive;
          double maxExclusive;
          uint64_t _pad;
        } rangeChoice;

        // Noise reference
        struct
        {
          uint32_t noiseIndex; // Index into noise params array
          uint32_t _pad;
          double xzScale;
          double yScale;
        } noise;

        // Spline reference
        struct
        {
          uint32_t splineIndex; // Index into spline data array
          uint8_t _pad[20];
        } spline;

        // WeirdScaled type
        struct
        {
          uint8_t mapperType; // 0 = TYPE1, 1 = TYPE2
          uint8_t _pad1[3];
          uint32_t noiseIndex;
          uint64_t _pad2;
          uint64_t _pad3;
        } weirdScaled;

        // EndIsland reference
        struct
        {
          uint32_t endIslandIndex; // Index into endIslandData array
          uint8_t _pad[20];
        } endIsland;

        // Reference to named function
        struct
        {
          uint32_t functionId;
          uint8_t _pad[20];
        } reference;

        // FindTopSurface (MC 1.21.11+) - search for top surface
        // child1 = density function to evaluate
        // child2 = upperBound function for starting height
        struct
        {
          int32_t lowerBound; // Minimum Y to search (e.g., -64)
          int32_t cellHeight; // Step size (e.g., 8)
          uint64_t _pad[2];
        } findTopSurface;

        // Raw bytes for future extension
        uint8_t raw[24];
      } data;
    };

    static_assert(sizeof(IRNode) == 48, "IRNode must be exactly 48 bytes");

    /**
     * @brief Complete IR representation of a DensityFunction tree
     *
     * Contains all nodes in a flat array plus auxiliary data.
     * Can be serialized to/from binary format for FFM transfer.
     */
    class DensityIR
    {
    public:
      // === Serialized Data ===
      std::vector<IRNode> nodes;             // All nodes in tree order
      std::vector<NoiseParams> noises;       // Noise parameters (for GPU fast path)
      std::vector<SplinePoint> splinePoints; // All spline points
      std::vector<SplineEntry> splines;      // Spline metadata

      // === Full Noise Data (for accurate CPU evaluation) ===
      std::vector<NormalNoiseData> noiseData; // Complete noise instances

      // === BlendedNoise Data (for 3D terrain noise) ===
      std::vector<BlendedNoiseData> blendedNoiseData; // Complete BlendedNoise instances

      // === End Island Data (for End dimension island generation) ===
      std::vector<EndIslandData> endIslandData; // End island noise instances

      // === PerlinSimplexNoise Data (for vegetation/temperature during decoration) ===
      std::vector<PerlinSimplexNoiseData> perlinSimplexData; // Multi-octave simplex noise

      // === Biome Search Tree (for MultiNoise biome selection) ===
      BiomeSearchTree biomeSearchTree; // Biome parameter entries

      // Root node index (usually 0)
      uint32_t rootIndex = 0;

      // Precomputed bounds
      double minValue = 0.0;
      double maxValue = 0.0;

      // === Methods ===

      /**
       * @brief Load IR from binary buffer
       * @param data Binary data from Java serialization
       * @param size Size of buffer
       * @return Parsed DensityIR
       */
      static std::unique_ptr<DensityIR> fromBinary(const uint8_t *data, size_t size);

      /**
       * @brief Serialize to binary format
       * @return Binary representation
       */
      std::vector<uint8_t> toBinary() const;

      /**
       * @brief Evaluate at a single point (CPU fallback)
       * @param x Block X coordinate
       * @param y Block Y coordinate
       * @param z Block Z coordinate
       * @param noiseSampler Callback to sample noise (optional, uses internal data if null)
       * @return Density value
       */
      double evaluate(int x, int y, int z,
                      std::function<double(uint32_t noiseIdx, double x, double y, double z)> noiseSampler) const;

      /**
       * @brief Evaluate using internal noise data (no callback needed)
       */
      double evaluate(int x, int y, int z) const;

      // NOTE: GPU shader compilation has been moved to the gpu/ module.
      // See: native/src/gpu/ir_compiler.h for the new implementation.
      // The old compileToGLSL() and compileToHLSL() methods have been removed.

    private:
      double evaluateNode(uint32_t nodeIdx, int x, int y, int z,
                          std::function<double(uint32_t, double, double, double)> &noiseSampler) const;

      double evaluateSpline(const IRNode &node, int x, int y, int z,
                            std::function<double(uint32_t, double, double, double)> &noiseSampler) const;

      double evaluateWeirdScaled(const IRNode &node, int x, int y, int z,
                                 std::function<double(uint32_t, double, double, double)> &noiseSampler) const;

      /**
       * @brief Parse full noise data from binary
       */
      void parseNoiseData(const uint8_t *data, size_t size, uint32_t offset, uint32_t noiseCount);

      /**
       * @brief Parse BlendedNoise data from binary (v3)
       */
      void parseBlendedNoiseData(const uint8_t *data, size_t size, uint32_t offset, uint32_t count);

      /**
       * @brief Parse EndIsland data from binary (v4)
       */
      void parseEndIslandData(const uint8_t *data, size_t size, uint32_t offset, uint32_t count);

      /**
       * @brief Parse PerlinSimplexNoise data from binary (v5)
       */
      void parsePerlinSimplexData(const uint8_t *data, size_t size, uint32_t offset, uint32_t count);

      /**
       * @brief Parse BiomeSearchTree data from binary (v6)
       */
      void parseBiomeSearchTree(const uint8_t *data, size_t size, uint32_t offset, uint32_t count);

      /**
       * @brief Sample noise using internal noise data
       */
      double sampleNoise(uint32_t noiseIdx, double x, double y, double z) const;
    };

    /**
     * @brief Binary format header for serialization (112 bytes for v6+)
     *
     * Version 1: Basic IR without full noise data (48 bytes header)
     * Version 2: Includes complete noise data for accurate evaluation (64 bytes)
     * Version 3: Includes BlendedNoise data for 3D terrain noise (80 bytes)
     * Version 4: Includes EndIsland data for End dimension (80 bytes)
     * Version 5: Includes PerlinSimplexNoise for decoration (96 bytes)
     * Version 6: Includes BiomeSearchTree for biome selection (112 bytes)
     */
    struct DensityIRHeader
    {
      uint32_t magic;            // 'CDIR' = 0x52494443
      uint32_t version;          // Format version (1, 2, 3, 4, 5, or 6)
      uint32_t nodeCount;        // Number of IR nodes
      uint32_t noiseCount;       // Number of noise params
      uint32_t splineCount;      // Number of spline entries
      uint32_t splinePointCount; // Total spline points
      uint32_t rootIndex;        // Root node index
      uint32_t noiseDataOffset;  // v2+: Offset to full noise data (v1: reserved=0)
      double minValue;           // Precomputed minimum
      double maxValue;           // Precomputed maximum
      // v2 extensions:
      uint32_t noiseDataSize;      // Size of noise data section
      uint32_t blendedNoiseCount;  // v3: Number of BlendedNoise entries
      uint32_t blendedNoiseOffset; // v3: Offset to BlendedNoise data
      uint32_t blendedNoiseSize;   // v3: Size of BlendedNoise data section
      // v4 extensions (for End Island):
      uint32_t endIslandCount;  // v4: Number of EndIsland entries
      uint32_t endIslandOffset; // v4: Offset to EndIsland data
      uint32_t endIslandSize;   // v4: Size of EndIsland data section
      // v5 extensions (for PerlinSimplexNoise):
      uint32_t perlinSimplexCount;  // v5: Number of PerlinSimplexNoise entries
      uint32_t perlinSimplexOffset; // v5: Offset to PerlinSimplexNoise data
      uint32_t perlinSimplexSize;   // v5: Size of PerlinSimplexNoise data section
      // v6 extensions (for BiomeSearchTree):
      uint32_t biomeEntryCount;  // v6: Number of BiomeEntry entries
      uint32_t biomeEntryOffset; // v6: Offset to BiomeEntry data
      uint32_t biomeEntrySize;   // v6: Size of BiomeEntry data section
      uint32_t _reserved1;       // Padding 1
      uint32_t _reserved2;       // Padding 2
      uint32_t _reserved3;       // Padding 3 for 8-byte alignment (total 112 bytes)
    };

    // Header layout: 8*4 + 2*8 + 4*4 + 3*4 + 3*4 + 6*4 = 32 + 16 + 16 + 12 + 12 + 24 = 112 bytes
    static_assert(sizeof(DensityIRHeader) == 112, "Header should be 112 bytes for v6");

    /**
     * @brief Named function registry for reference resolution
     */
    class DensityFunctionRegistry
    {
    public:
      /**
       * @brief Register a density function by name
       */
      void registerFunction(const std::string &name, std::unique_ptr<DensityIR> ir);

      /**
       * @brief Get a registered function
       */
      const DensityIR *getFunction(const std::string &name) const;

      /**
       * @brief Get function by numeric ID
       */
      const DensityIR *getFunction(uint32_t id) const;

      /**
       * @brief Get or assign ID for a function name
       */
      uint32_t getOrCreateId(const std::string &name);

    private:
      std::unordered_map<std::string, uint32_t> nameToId_;
      std::vector<std::unique_ptr<DensityIR>> functions_;
    };

  } // namespace generator
} // namespace crust
