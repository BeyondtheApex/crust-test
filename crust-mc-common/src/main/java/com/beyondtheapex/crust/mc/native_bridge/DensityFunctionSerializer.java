package com.beyondtheapex.crust.mc.native_bridge;

import net.minecraft.world.level.levelgen.DensityFunction;
import net.minecraft.world.level.levelgen.DensityFunctions;
import net.minecraft.world.level.levelgen.NoiseRouter;
import net.minecraft.world.level.levelgen.synth.BlendedNoise;
import net.minecraft.world.level.levelgen.synth.ImprovedNoise;
import net.minecraft.world.level.levelgen.synth.NormalNoise;
import net.minecraft.world.level.levelgen.synth.PerlinNoise;
import net.minecraft.world.level.levelgen.synth.PerlinSimplexNoise;
import net.minecraft.world.level.levelgen.synth.SimplexNoise;
import net.minecraft.world.level.biome.Climate;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.lang.reflect.Field;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;

/**
 * Serializes Minecraft's DensityFunction tree to binary IR format
 * for native GPU processing.
 * 
 * Binary format:
 * - Header (40 bytes)
 * - Nodes array (32 bytes each)
 * - Noise params array
 * - Spline data array
 * - Spline points array
 */
public class DensityFunctionSerializer {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(DensityFunctionSerializer.class);
    
    // Node type constants (must match C++ IRNodeType enum)
    private static final byte NODE_CONSTANT = 0;
    private static final byte NODE_Y_CLAMPED_GRADIENT = 1;
    private static final byte NODE_NOISE = 2;
    private static final byte NODE_BLEND_ALPHA = 3;
    private static final byte NODE_BLEND_OFFSET = 4;
    private static final byte NODE_END_ISLAND = 5;
    
    private static final byte NODE_ABS = 10;
    private static final byte NODE_SQUARE = 11;
    private static final byte NODE_CUBE = 12;
    private static final byte NODE_HALF_NEGATIVE = 13;
    private static final byte NODE_QUARTER_NEGATIVE = 14;
    private static final byte NODE_SQUEEZE = 15;
    private static final byte NODE_CLAMP = 16;
    
    private static final byte NODE_ADD = 20;
    private static final byte NODE_MUL = 21;
    private static final byte NODE_MIN = 22;
    private static final byte NODE_MAX = 23;
    
    private static final byte NODE_RANGE_CHOICE = 30;
    private static final byte NODE_SPLINE = 31;
    private static final byte NODE_SHIFTED_NOISE = 32;
    private static final byte NODE_SHIFT = 33;
    private static final byte NODE_SHIFT_A = 34;
    private static final byte NODE_SHIFT_B = 35;
    private static final byte NODE_WEIRD_SCALED = 36;
    private static final byte NODE_BLEND_DENSITY = 37;
    private static final byte NODE_BLENDED_NOISE = 38; // BlendedNoise (3D terrain noise)
    
    private static final byte NODE_INTERPOLATED = 40;
    private static final byte NODE_FLAT_CACHE = 41;
    private static final byte NODE_CACHE_2D = 42;
    private static final byte NODE_CACHE_ONCE = 43;
    private static final byte NODE_CACHE_ALL_IN_CELL = 44;
    
    private static final byte NODE_BEARDIFIER = 50;
    private static final byte NODE_REFERENCE = 51;
    
    // === Surface Height (MC 1.21.11+) ===
    private static final byte NODE_FIND_TOP_SURFACE = 60;
    
    // NoiseTypeHint constants for Cache2D/FlatCache nodes
    // These allow the shader to read from pre-computed SSBO instead of Phase 1 computation
    // Standard Overworld noises (0-6, 7 个 2D 噪声)
    private static final byte NOISE_HINT_TEMPERATURE = 0;
    private static final byte NOISE_HINT_HUMIDITY = 1;      // vegetation
    private static final byte NOISE_HINT_CONTINENTALNESS = 2;
    private static final byte NOISE_HINT_EROSION = 3;
    private static final byte NOISE_HINT_RIDGES = 4;
    private static final byte NOISE_HINT_SHIFT_X = 5;
    private static final byte NOISE_HINT_SHIFT_Z = 6;
    // Large Biomes noises (7-10, firstOctave = -2)
    private static final byte NOISE_HINT_TEMPERATURE_LARGE = 7;
    private static final byte NOISE_HINT_HUMIDITY_LARGE = 8;
    private static final byte NOISE_HINT_CONTINENTALNESS_LARGE = 9;
    private static final byte NOISE_HINT_EROSION_LARGE = 10;
    // Unknown
    private static final byte NOISE_HINT_UNKNOWN = (byte)255;
    
    private static final int MAGIC = 0x52494443; // 'CDIR'
    private static final int VERSION = 6;  // v6: includes BiomeSearchTree support
    private static final int NO_CHILD = 0xFFFFFFFF;
    
    // Serialization state
    private final List<IRNode> nodes = new ArrayList<>();
    private final List<NoiseParams> noises = new ArrayList<>();
    private final List<SplineEntry> splines = new ArrayList<>();
    private final Map<DensityFunction, Integer> functionToIndex = new HashMap<>();
    private final Map<Double, Integer> constantCache = new HashMap<>();  // Cache for constant values
    
    // NoiseRouter semantic mapping - uses identity comparison, not equals()
    // This maps DensityFunction instances from NoiseRouter fields to their known noise types.
    // Built by analyzeNoiseRouter() before serialization.
    private final IdentityHashMap<DensityFunction, Byte> noiseRouterSemantics = new IdentityHashMap<>();
    
    // Full noise data for accurate CPU/GPU evaluation
    private final List<NormalNoiseFullData> noiseFullData = new ArrayList<>();
    
    // Full BlendedNoise data for 3D terrain noise
    private final List<BlendedNoiseFullData> blendedNoiseFullData = new ArrayList<>();
    
    // Full EndIsland data for End dimension island generation
    private final List<EndIslandFullData> endIslandFullData = new ArrayList<>();
    
    // Full PerlinSimplexNoise data for decoration (vegetation/temperature)
    private final List<PerlinSimplexNoiseFullData> perlinSimplexFullData = new ArrayList<>();
    
    // Biome search tree entries for MultiNoiseBiomeSource
    private final List<BiomeEntryData> biomeEntries = new ArrayList<>();
    
    // Keep references to actual NormalNoise objects for Java IR evaluation
    private final List<NormalNoise> noiseObjects = new ArrayList<>();
    
    // Reflection fields (cached for performance)
    private static Field normalNoiseFirstField;
    private static Field normalNoiseSecondField;
    private static Field normalNoiseValueFactorField;
    private static Field normalNoiseMaxValueField;
    private static Field perlinNoiseNoiseLevelsField;
    private static Field perlinNoiseFirstOctaveField;
    private static Field perlinNoiseAmplitudesField;
    private static Field perlinNoiseLowestFreqInputFactorField;
    private static Field perlinNoiseLowestFreqValueFactorField;
    private static Field improvedNoisePField;
    private static Field improvedNoiseXoField;
    private static Field improvedNoiseYoField;
    private static Field improvedNoiseZoField;
    // BlendedNoise fields
    private static Field blendedNoiseMinLimitField;
    private static Field blendedNoiseMaxLimitField;
    private static Field blendedNoiseMainField;
    private static Field blendedNoiseXzScaleField;
    private static Field blendedNoiseYScaleField;
    private static Field blendedNoiseXzFactorField;
    private static Field blendedNoiseYFactorField;
    private static Field blendedNoiseSmearField;
    private static Field blendedNoiseXzMultiplierField;
    private static Field blendedNoiseYMultiplierField;
    private static Field blendedNoiseMaxValueField;
    // SimplexNoise fields (for EndIslandDensityFunction and PerlinSimplexNoise)
    private static Field simplexNoisePField;
    private static Field simplexNoiseXoField;
    private static Field simplexNoiseYoField;
    private static Field simplexNoiseZoField;
    // EndIslandDensityFunction fields
    private static Field endIslandNoiseField;
    // PerlinSimplexNoise fields (for vegetation/temperature noise)
    private static Field perlinSimplexNoiseLevelsField;
    private static Field perlinSimplexHighestFreqInputFactorField;
    private static Field perlinSimplexHighestFreqValueFactorField;
    
    static {
        try {
            // NormalNoise fields
            normalNoiseFirstField = NormalNoise.class.getDeclaredField("first");
            normalNoiseFirstField.setAccessible(true);
            normalNoiseSecondField = NormalNoise.class.getDeclaredField("second");
            normalNoiseSecondField.setAccessible(true);
            normalNoiseValueFactorField = NormalNoise.class.getDeclaredField("valueFactor");
            normalNoiseValueFactorField.setAccessible(true);
            normalNoiseMaxValueField = NormalNoise.class.getDeclaredField("maxValue");
            normalNoiseMaxValueField.setAccessible(true);
            
            // PerlinNoise fields
            perlinNoiseNoiseLevelsField = PerlinNoise.class.getDeclaredField("noiseLevels");
            perlinNoiseNoiseLevelsField.setAccessible(true);
            perlinNoiseFirstOctaveField = PerlinNoise.class.getDeclaredField("firstOctave");
            perlinNoiseFirstOctaveField.setAccessible(true);
            perlinNoiseAmplitudesField = PerlinNoise.class.getDeclaredField("amplitudes");
            perlinNoiseAmplitudesField.setAccessible(true);
            perlinNoiseLowestFreqInputFactorField = PerlinNoise.class.getDeclaredField("lowestFreqInputFactor");
            perlinNoiseLowestFreqInputFactorField.setAccessible(true);
            perlinNoiseLowestFreqValueFactorField = PerlinNoise.class.getDeclaredField("lowestFreqValueFactor");
            perlinNoiseLowestFreqValueFactorField.setAccessible(true);
            
            // ImprovedNoise fields
            improvedNoisePField = ImprovedNoise.class.getDeclaredField("p");
            improvedNoisePField.setAccessible(true);
            improvedNoiseXoField = ImprovedNoise.class.getDeclaredField("xo");
            improvedNoiseXoField.setAccessible(true);
            improvedNoiseYoField = ImprovedNoise.class.getDeclaredField("yo");
            improvedNoiseYoField.setAccessible(true);
            improvedNoiseZoField = ImprovedNoise.class.getDeclaredField("zo");
            improvedNoiseZoField.setAccessible(true);
            
            // BlendedNoise fields
            blendedNoiseMinLimitField = BlendedNoise.class.getDeclaredField("minLimitNoise");
            blendedNoiseMinLimitField.setAccessible(true);
            blendedNoiseMaxLimitField = BlendedNoise.class.getDeclaredField("maxLimitNoise");
            blendedNoiseMaxLimitField.setAccessible(true);
            blendedNoiseMainField = BlendedNoise.class.getDeclaredField("mainNoise");
            blendedNoiseMainField.setAccessible(true);
            blendedNoiseXzScaleField = BlendedNoise.class.getDeclaredField("xzScale");
            blendedNoiseXzScaleField.setAccessible(true);
            blendedNoiseYScaleField = BlendedNoise.class.getDeclaredField("yScale");
            blendedNoiseYScaleField.setAccessible(true);
            blendedNoiseXzFactorField = BlendedNoise.class.getDeclaredField("xzFactor");
            blendedNoiseXzFactorField.setAccessible(true);
            blendedNoiseYFactorField = BlendedNoise.class.getDeclaredField("yFactor");
            blendedNoiseYFactorField.setAccessible(true);
            blendedNoiseSmearField = BlendedNoise.class.getDeclaredField("smearScaleMultiplier");
            blendedNoiseSmearField.setAccessible(true);
            blendedNoiseXzMultiplierField = BlendedNoise.class.getDeclaredField("xzMultiplier");
            blendedNoiseXzMultiplierField.setAccessible(true);
            blendedNoiseYMultiplierField = BlendedNoise.class.getDeclaredField("yMultiplier");
            blendedNoiseYMultiplierField.setAccessible(true);
            blendedNoiseMaxValueField = BlendedNoise.class.getDeclaredField("maxValue");
            blendedNoiseMaxValueField.setAccessible(true);
            
            // SimplexNoise fields
            simplexNoisePField = SimplexNoise.class.getDeclaredField("p");
            simplexNoisePField.setAccessible(true);
            simplexNoiseXoField = SimplexNoise.class.getDeclaredField("xo");
            simplexNoiseXoField.setAccessible(true);
            simplexNoiseYoField = SimplexNoise.class.getDeclaredField("yo");
            simplexNoiseYoField.setAccessible(true);
            simplexNoiseZoField = SimplexNoise.class.getDeclaredField("zo");
            simplexNoiseZoField.setAccessible(true);
            
            // EndIslandDensityFunction fields
            endIslandNoiseField = DensityFunctions.EndIslandDensityFunction.class.getDeclaredField("islandNoise");
            endIslandNoiseField.setAccessible(true);
            
            // PerlinSimplexNoise fields
            perlinSimplexNoiseLevelsField = PerlinSimplexNoise.class.getDeclaredField("noiseLevels");
            perlinSimplexNoiseLevelsField.setAccessible(true);
            perlinSimplexHighestFreqInputFactorField = PerlinSimplexNoise.class.getDeclaredField("highestFreqInputFactor");
            perlinSimplexHighestFreqInputFactorField.setAccessible(true);
            perlinSimplexHighestFreqValueFactorField = PerlinSimplexNoise.class.getDeclaredField("highestFreqValueFactor");
            perlinSimplexHighestFreqValueFactorField.setAccessible(true);
        } catch (Exception e) {
            throw new RuntimeException("Failed to initialize reflection fields", e);
        }
    }
    
    // ============================================================================
    // NoiseRouter Semantic Analysis
    // ============================================================================
    
    /**
     * Analyze NoiseRouter structure to build semantic mappings for noise types.
     * 
     * This method should be called before serializing any DensityFunction that
     * may reference NoiseRouter fields (e.g., finalDensity, temperature, etc.).
     * 
     * The analysis walks the NoiseRouter's 7 relevant 2D noise fields and marks
     * any Cache2D/FlatCache nodes with their semantic type. This allows the GPU
     * compiler to read pre-computed values from the Cache2D SSBO instead of
     * recomputing them.
     * 
     * @param router The NoiseRouter to analyze
     */
    public void analyzeNoiseRouter(NoiseRouter router) {
        noiseRouterSemantics.clear();
        
        // Mark the 7 known 2D noise types from NoiseRouter
        // These correspond to Cache2DGrid::NoiseIndex in C++
        markNoiseRouterField(router.temperature(), NOISE_HINT_TEMPERATURE);
        markNoiseRouterField(router.vegetation(), NOISE_HINT_HUMIDITY);
        markNoiseRouterField(router.continents(), NOISE_HINT_CONTINENTALNESS);
        markNoiseRouterField(router.erosion(), NOISE_HINT_EROSION);
        markNoiseRouterField(router.ridges(), NOISE_HINT_RIDGES);
        
        // For shift_x/z, we need to find them within the shifted noise functions
        // They are typically wrapped as: flatCache(cache2d(shiftA/B(...)))
        findAndMarkShiftFunctions(router);
        
        // Offset is typically part of depth, but may have its own cache
        // depth = yClampedGradient + offset, where offset uses splines
        markOffsetFromDepth(router.depth());
        
        LOGGER.debug("[DensitySerializer] Analyzed NoiseRouter: {} semantic mappings", 
                     noiseRouterSemantics.size());
    }
    
    /**
     * Mark a NoiseRouter field's innermost cached function with a noise type hint.
     * 
     * Walks through HolderHolder and Marker wrappers to find the actual cached content.
     */
    private void markNoiseRouterField(DensityFunction func, byte noiseHint) {
        DensityFunction unwrapped = unwrapToCache(func);
        if (unwrapped != null) {
            noiseRouterSemantics.put(unwrapped, noiseHint);
        }
    }
    
    /**
     * Unwrap a DensityFunction to find the innermost Cache2D or FlatCache marker.
     * Returns the wrapped content of that marker, or null if no cache marker found.
     */
    private DensityFunction unwrapToCache(DensityFunction func) {
        if (func == null) return null;
        
        // Unwrap HolderHolder
        if (func instanceof DensityFunctions.HolderHolder hh) {
            return unwrapToCache(hh.function().value());
        }
        
        // Found a cache marker - return its wrapped content
        if (func instanceof DensityFunctions.Marker m) {
            var type = m.type();
            if (type == DensityFunctions.Marker.Type.Cache2D || 
                type == DensityFunctions.Marker.Type.FlatCache) {
                // Return the wrapped function - this is what we want to mark
                return m.wrapped();
            }
            // Other marker types (Interpolated, etc.) - continue unwrapping
            return unwrapToCache(m.wrapped());
        }
        
        // No cache marker found at this level
        return null;
    }
    
    /**
     * Extract SHIFT_X function from NoiseRouter.
     * 
     * SHIFT_X is typically nested inside temperature as:
     *   temperature = flatCache(ShiftedNoise(shiftX, zero(), shiftZ, ...))
     * where shiftX = flatCache(cache2d(shiftA(SHIFT_NOISE)))
     * 
     * @param router The NoiseRouter
     * @return The SHIFT_X DensityFunction, or null if not found
     */
    public DensityFunction extractShiftX(NoiseRouter router) {
        return extractShiftFromShiftedNoise(router.temperature(), true);
    }
    
    /**
     * Extract SHIFT_Z function from NoiseRouter.
     * 
     * @param router The NoiseRouter
     * @return The SHIFT_Z DensityFunction, or null if not found
     */
    public DensityFunction extractShiftZ(NoiseRouter router) {
        return extractShiftFromShiftedNoise(router.temperature(), false);
    }
    
    /**
     * Extract shift function from a ShiftedNoise structure.
     */
    private DensityFunction extractShiftFromShiftedNoise(DensityFunction func, boolean extractX) {
        if (func == null) return null;
        
        // Unwrap HolderHolder
        if (func instanceof DensityFunctions.HolderHolder hh) {
            return extractShiftFromShiftedNoise(hh.function().value(), extractX);
        }
        
        // Unwrap cache markers
        if (func instanceof DensityFunctions.Marker m) {
            return extractShiftFromShiftedNoise(m.wrapped(), extractX);
        }
        
        // Found ShiftedNoise
        if (func instanceof DensityFunctions.ShiftedNoise sn) {
            return extractX ? sn.shiftX() : sn.shiftZ();
        }
        
        return null;
    }
    
    /**
     * Find and mark shift_x/z functions from NoiseRouter's temperature/vegetation.
     * 
     * Shift functions are typically structured as:
     *   temperature = shiftedNoise2d(shiftX, shiftZ, scale, noiseParams)
     * where shiftX/Z are flatCache(cache2d(shiftA/B(...)))
     */
    private void findAndMarkShiftFunctions(NoiseRouter router) {
        // Try to find shift functions from temperature (they're shared)
        findShiftInShiftedNoise(router.temperature());
    }
    
    /**
     * Find shift functions within a ShiftedNoise structure.
     * 
     * ShiftedNoise is created by shiftedNoise2d() as:
     *   ShiftedNoise(shiftX, zero(), shiftZ, xzScale, 0.0, noise)
     */
    private void findShiftInShiftedNoise(DensityFunction func) {
        if (func == null) return;
        
        // Unwrap HolderHolder
        if (func instanceof DensityFunctions.HolderHolder hh) {
            findShiftInShiftedNoise(hh.function().value());
            return;
        }
        
        // Unwrap cache markers
        if (func instanceof DensityFunctions.Marker m) {
            findShiftInShiftedNoise(m.wrapped());
            return;
        }
        
        // Look for ShiftedNoise (note: shiftedNoise2d creates ShiftedNoise, not ShiftedNoise2d)
        if (func instanceof DensityFunctions.ShiftedNoise sn) {
            // The shiftX and shiftZ are the first and third arguments
            DensityFunction shiftX = sn.shiftX();
            DensityFunction shiftZ = sn.shiftZ();
            
            // Mark them
            DensityFunction unwrappedX = unwrapToCache(shiftX);
            DensityFunction unwrappedZ = unwrapToCache(shiftZ);
            
            if (unwrappedX != null) {
                noiseRouterSemantics.put(unwrappedX, NOISE_HINT_SHIFT_X);
            }
            if (unwrappedZ != null) {
                noiseRouterSemantics.put(unwrappedZ, NOISE_HINT_SHIFT_Z);
            }
        }
    }
    
    /**
     * Mark offset from the depth function.
     * 
     * Depth is typically: yClampedGradient + offset
     * Offset uses splines based on continents/erosion/ridges.
     */
    private void markOffsetFromDepth(DensityFunction depth) {
        // This is more complex - offset may be deeply nested
        // For now, we rely on the path-based fallback for offset
        // TODO: Implement proper offset detection if needed
    }
    
    /**
     * Serialize a DensityFunction tree to binary format.
     * 
     * NOTE: For best results when serializing NoiseRouter-related functions
     * (like finalDensity), call analyzeNoiseRouter() first or use
     * serialize(root, router) overload.
     */
    public byte[] serialize(DensityFunction root) {
        nodes.clear();
        noises.clear();
        noiseFullData.clear();
        blendedNoiseFullData.clear();  // Clear BlendedNoise full data
        endIslandFullData.clear();      // Clear EndIsland full data
        perlinSimplexFullData.clear();  // Clear PerlinSimplexNoise full data
        biomeEntries.clear();           // Clear BiomeSearchTree data
        noiseObjects.clear();
        blendedNoiseObjects.clear();  // Clear blended noises too
        splines.clear();
        functionToIndex.clear();
        constantCache.clear();  // Clear constant cache too
        // NOTE: Do NOT clear noiseRouterSemantics here - it may have been
        // set by analyzeNoiseRouter() before this call
        
        int rootIndex = serializeNode(root);
        
        return buildBinary(rootIndex, root.minValue(), root.maxValue());
    }
    
    /**
     * Serialize a DensityFunction tree to binary format with NoiseRouter context.
     * 
     * This overload first analyzes the NoiseRouter to build semantic mappings,
     * ensuring Cache2D/FlatCache nodes are correctly identified regardless of
     * their path names.
     * 
     * @param root The root DensityFunction to serialize
     * @param router The NoiseRouter context for semantic analysis
     * @return Binary IR data
     */
    public byte[] serialize(DensityFunction root, NoiseRouter router) {
        analyzeNoiseRouter(router);
        return serialize(root);
    }
    
    /**
     * Serialize a DensityFunction tree to binary format, preserving pre-added
     * PerlinSimplexNoise data (for testing purposes).
     */
    public byte[] serializePreservingPerlinSimplex(DensityFunction root) {
        // Save pre-added PerlinSimplexNoise data
        List<PerlinSimplexNoiseFullData> savedPerlinSimplex = new ArrayList<>(perlinSimplexFullData);
        
        nodes.clear();
        noises.clear();
        noiseFullData.clear();
        blendedNoiseFullData.clear();
        endIslandFullData.clear();
        // Don't clear perlinSimplexFullData here - restore it instead
        biomeEntries.clear();
        noiseObjects.clear();
        blendedNoiseObjects.clear();
        splines.clear();
        functionToIndex.clear();
        constantCache.clear();
        
        // Restore pre-added PerlinSimplexNoise data
        perlinSimplexFullData.clear();
        perlinSimplexFullData.addAll(savedPerlinSimplex);
        
        int rootIndex = serializeNode(root);
        
        return buildBinary(rootIndex, root.minValue(), root.maxValue());
    }
    
    /**
     * Get the NormalNoise objects collected during last serialization.
     * Index matches the noise index in the IR.
     */
    public List<NormalNoise> getNoiseObjects() {
        return new ArrayList<>(noiseObjects);
    }
    
    /**
     * Serialize the entire NoiseRouter.
     * 
     * This method first analyzes the NoiseRouter structure to build semantic
     * mappings, then serializes each field. The semantic analysis ensures that
     * Cache2D/FlatCache nodes are correctly identified regardless of their
     * path names (important for data pack compatibility).
     */
    public Map<String, byte[]> serializeNoiseRouter(NoiseRouter router) {
        // Build semantic mappings FIRST, before any serialization
        analyzeNoiseRouter(router);
        
        Map<String, byte[]> result = new HashMap<>();
        
        result.put("barrier", serialize(router.barrierNoise()));
        result.put("fluid_floodedness", serialize(router.fluidLevelFloodednessNoise()));
        result.put("fluid_spread", serialize(router.fluidLevelSpreadNoise()));
        result.put("lava", serialize(router.lavaNoise()));
        result.put("temperature", serialize(router.temperature()));
        result.put("vegetation", serialize(router.vegetation()));
        result.put("continents", serialize(router.continents()));
        result.put("erosion", serialize(router.erosion()));
        result.put("depth", serialize(router.depth()));
        result.put("ridges", serialize(router.ridges()));
        // MC 1.21.11: initialDensityWithoutJaggedness -> preliminarySurfaceLevel
        result.put("preliminary_surface_level", serialize(router.preliminarySurfaceLevel()));
        result.put("final_density", serialize(router.finalDensity()));
        result.put("vein_toggle", serialize(router.veinToggle()));
        result.put("vein_ridged", serialize(router.veinRidged()));
        result.put("vein_gap", serialize(router.veinGap()));
        
        return result;
    }
    
    /**
     * Add biome entries from a Climate.ParameterList for BiomeSearchTree serialization.
     * Call this before serialize() to include biome data in the output.
     * 
     * @param parameterList The biome parameter list (from MultiNoiseBiomeSource.parameters())
     * @param biomeRegistry Function to convert biome object to registry ID
     */
    public <T> void addBiomeSearchTree(Climate.ParameterList<T> parameterList, java.util.function.ToIntFunction<T> biomeRegistry) {
        biomeEntries.clear();
        
        for (com.mojang.datafixers.util.Pair<Climate.ParameterPoint, T> pair : parameterList.values()) {
            Climate.ParameterPoint params = pair.getFirst();
            T biome = pair.getSecond();
            
            BiomeEntryData entry = new BiomeEntryData();
            
            // Extract 6 ClimateParameter ranges
            entry.temperatureMin = params.temperature().min();
            entry.temperatureMax = params.temperature().max();
            entry.humidityMin = params.humidity().min();
            entry.humidityMax = params.humidity().max();
            entry.continentalnessMin = params.continentalness().min();
            entry.continentalnessMax = params.continentalness().max();
            entry.erosionMin = params.erosion().min();
            entry.erosionMax = params.erosion().max();
            entry.depthMin = params.depth().min();
            entry.depthMax = params.depth().max();
            entry.weirdnessMin = params.weirdness().min();
            entry.weirdnessMax = params.weirdness().max();
            
            // Offset
            entry.offset = params.offset();
            
            // Biome ID
            entry.biomeId = biomeRegistry.applyAsInt(biome);
            
            biomeEntries.add(entry);
        }
        
        LOGGER.info("Added {} biome entries to BiomeSearchTree", biomeEntries.size());
    }
    
    /**
     * Get the number of biome entries currently loaded
     */
    public int getBiomeEntryCount() {
        return biomeEntries.size();
    }
    
    /**
     * Add a constant value to the IR, reusing existing constant nodes when possible.
     * This is important for MulOrAdd which creates new Constant objects on each argument1() call.
     */
    private int addConstant(double value) {
        Integer existing = constantCache.get(value);
        if (existing != null) {
            return existing;
        }
        
        int index = nodes.size();
        IRNode node = new IRNode();
        node.type = NODE_CONSTANT;
        node.constantValue = value;
        nodes.add(node);
        constantCache.put(value, index);
        return index;
    }
    
    private int serializeNode(DensityFunction func) {
        // Unwrap HolderHolder first, before any other processing
        // This ensures we don't create empty placeholder nodes
        if (func instanceof DensityFunctions.HolderHolder hh) {
            DensityFunction inner = hh.function().value();
            // Check if this HolderHolder was already seen
            Integer existing = functionToIndex.get(func);
            if (existing != null) {
                return existing;
            }
            // Also check if the inner function was already serialized
            Integer innerExisting = functionToIndex.get(inner);
            if (innerExisting != null) {
                functionToIndex.put(func, innerExisting);
                return innerExisting;
            }
            int innerIdx = serializeNode(inner);
            functionToIndex.put(func, innerIdx);  // Map HolderHolder to the inner function's index
            return innerIdx;
        }
        
        // Check if already serialized
        Integer existing = functionToIndex.get(func);
        if (existing != null) {
            return existing;
        }
        
        int index = nodes.size();
        IRNode node = new IRNode();
        nodes.add(node); // Reserve slot
        functionToIndex.put(func, index);
        
        // Dispatch based on type
        if (func instanceof DensityFunctions.Constant c) {
            node.type = NODE_CONSTANT;
            node.constantValue = c.value();
        }
        else if (func instanceof DensityFunctions.YClampedGradient g) {
            node.type = NODE_Y_CLAMPED_GRADIENT;
            node.fromY = g.fromY();
            node.toY = g.toY();
            node.fromValue = g.fromValue();
            node.toValue = g.toValue();
        }
        else if (func instanceof DensityFunctions.Noise n) {
            node.type = NODE_NOISE;
            node.noiseIndex = addNoise(n.noise(), n.xzScale(), n.yScale());
            node.noiseXzScale = n.xzScale();
            node.noiseYScale = n.yScale();
        }
        else if (func instanceof DensityFunctions.BlendAlpha) {
            node.type = NODE_BLEND_ALPHA;
        }
        else if (func instanceof DensityFunctions.BlendOffset) {
            node.type = NODE_BLEND_OFFSET;
        }
        else if (func instanceof DensityFunctions.EndIslandDensityFunction endIsland) {
            node.type = NODE_END_ISLAND;
            node.noiseIndex = addEndIsland(endIsland);  // Store index to EndIsland data
        }
        // Mapped types (unary transforms)
        else if (func instanceof DensityFunctions.Mapped m) {
            node.child1 = serializeNode(m.input());
            switch (m.type()) {
                case ABS -> node.type = NODE_ABS;
                case SQUARE -> node.type = NODE_SQUARE;
                case CUBE -> node.type = NODE_CUBE;
                case HALF_NEGATIVE -> node.type = NODE_HALF_NEGATIVE;
                case QUARTER_NEGATIVE -> node.type = NODE_QUARTER_NEGATIVE;
                case SQUEEZE -> node.type = NODE_SQUEEZE;
            }
        }
        else if (func instanceof DensityFunctions.Clamp c) {
            node.type = NODE_CLAMP;
            node.child1 = serializeNode(c.input());
            node.clampMin = c.minValue();
            node.clampMax = c.maxValue();
        }
        // Two-argument functions
        else if (func instanceof DensityFunctions.TwoArgumentSimpleFunction taf) {
            DensityFunction arg1 = taf.argument1();
            DensityFunction arg2 = taf.argument2();
            
            // MulOrAdd optimization: argument1() returns a new Constant each time
            // Use cached constant to avoid creating duplicate nodes
            if (arg1 instanceof DensityFunctions.Constant c) {
                node.child1 = addConstant(c.value());
            } else {
                node.child1 = serializeNode(arg1);
            }
            if (arg2 instanceof DensityFunctions.Constant c) {
                node.child2 = addConstant(c.value());
            } else {
                node.child2 = serializeNode(arg2);
            }
            switch (taf.type()) {
                case ADD -> node.type = NODE_ADD;
                case MUL -> node.type = NODE_MUL;
                case MIN -> node.type = NODE_MIN;
                case MAX -> node.type = NODE_MAX;
            }
        }
        else if (func instanceof DensityFunctions.RangeChoice rc) {
            node.type = NODE_RANGE_CHOICE;
            node.child1 = serializeNode(rc.input());
            node.child2 = serializeNode(rc.whenInRange());
            node.child3 = serializeNode(rc.whenOutOfRange());
            node.rangeMin = rc.minInclusive();
            node.rangeMax = rc.maxExclusive();
        }
        else if (func instanceof DensityFunctions.ShiftedNoise sn) {
            node.type = NODE_SHIFTED_NOISE;
            node.child1 = serializeNode(sn.shiftX());
            node.child2 = serializeNode(sn.shiftY());
            node.child3 = serializeNode(sn.shiftZ());
            node.noiseIndex = addNoise(sn.noise(), sn.xzScale(), sn.yScale());
            node.noiseXzScale = sn.xzScale();
            node.noiseYScale = sn.yScale();
        }
        else if (func instanceof DensityFunctions.Shift s) {
            node.type = NODE_SHIFT;
            node.noiseIndex = addNoise(s.offsetNoise(), 0.25, 0.25);
        }
        else if (func instanceof DensityFunctions.ShiftA s) {
            node.type = NODE_SHIFT_A;
            node.noiseIndex = addNoise(s.offsetNoise(), 0.25, 0.25);
        }
        else if (func instanceof DensityFunctions.ShiftB s) {
            node.type = NODE_SHIFT_B;
            node.noiseIndex = addNoise(s.offsetNoise(), 0.25, 0.25);
        }
        else if (func instanceof DensityFunctions.BlendDensity bd) {
            node.type = NODE_BLEND_DENSITY;
            node.child1 = serializeNode(bd.input());
        }
        // Cache markers - just wrap the input
        else if (func instanceof DensityFunctions.MarkerOrMarked m) {
            switch (m.type()) {
                case Interpolated -> node.type = NODE_INTERPOLATED;
                case FlatCache -> {
                    node.type = NODE_FLAT_CACHE;
                    node.noiseTypeHint = identifyNoiseTypeHint(m.wrapped());
                }
                case Cache2D -> {
                    node.type = NODE_CACHE_2D;
                    node.noiseTypeHint = identifyNoiseTypeHint(m.wrapped());
                }
                case CacheOnce -> node.type = NODE_CACHE_ONCE;
                case CacheAllInCell -> node.type = NODE_CACHE_ALL_IN_CELL;
            }
            node.child1 = serializeNode(m.wrapped());
        }
        // HolderHolder is handled at the beginning of serializeNode()
        else if (func instanceof DensityFunctions.BeardifierOrMarker) {
            node.type = NODE_BEARDIFIER;
        }
        else if (func instanceof DensityFunctions.Spline splineDf) {
            node.type = NODE_SPLINE;
            // Serialize the spline - we store it as a special structure
            serializeSpline(node, splineDf.spline());
        }
        else if (func instanceof DensityFunctions.WeirdScaledSampler ws) {
            node.type = NODE_WEIRD_SCALED;
            node.child1 = serializeNode(ws.input());
            node.noiseIndex = addNoise(ws.noise(), 1.0, 1.0);
            node.weirdMapperType = (byte)(ws.rarityValueMapper() == 
                DensityFunctions.WeirdScaledSampler.RarityValueMapper.TYPE1 ? 0 : 1);
        }
        else if (func instanceof BlendedNoise bn) {
            // BlendedNoise - complex 3D terrain noise with three PerlinNoise components
            node.type = NODE_BLENDED_NOISE;
            node.noiseIndex = addBlendedNoise(bn);
        }
        else if (func instanceof DensityFunctions.FindTopSurface fts) {
            // FindTopSurface (MC 1.21.11+): search for first Y where density > 0
            // density = function to evaluate
            // upperBound = function that computes starting Y
            // lowerBound = minimum Y (int)
            // cellHeight = step size (int)
            node.type = NODE_FIND_TOP_SURFACE;
            node.child1 = serializeNode(fts.density());
            node.child2 = serializeNode(fts.upperBound());
            node.findTopSurfaceLowerBound = fts.lowerBound();
            node.findTopSurfaceCellHeight = fts.cellHeight();
        }
        else {
            // Unknown type - treat as constant 0
            node.type = NODE_CONSTANT;
            node.constantValue = 0.0;
            System.err.println("DensityFunctionSerializer: Unknown type " + func.getClass().getName());
        }
        
        return index;
    }
    
    /**
     * Add a BlendedNoise to the noise list for Java IR evaluation
     */
    private int addBlendedNoise(BlendedNoise bn) {
        // Store the BlendedNoise as a special entry
        // We'll use a dedicated list or store it in the existing noise infrastructure
        NoiseParams params = new NoiseParams();
        params.xzScale = 1.0;
        params.yScale = 1.0;
        
        int idx = noises.size();
        noises.add(params);
        noiseFullData.add(new NormalNoiseFullData()); // Placeholder for NormalNoise slot
        
        // Store BlendedNoise reference wrapped in a way we can use it
        // We'll use null and handle BlendedNoise separately
        noiseObjects.add(null); // BlendedNoise is not NormalNoise
        
        // Store BlendedNoise in a separate list (ensure indices align)
        while (blendedNoiseObjects.size() < idx) {
            blendedNoiseObjects.add(null);
        }
        blendedNoiseObjects.add(bn);
        
        // Extract and store full BlendedNoise data for C++ evaluation
        BlendedNoiseFullData fullData = new BlendedNoiseFullData();
        try {
            fullData.xzScale = blendedNoiseXzScaleField.getDouble(bn);
            fullData.yScale = blendedNoiseYScaleField.getDouble(bn);
            fullData.xzFactor = blendedNoiseXzFactorField.getDouble(bn);
            fullData.yFactor = blendedNoiseYFactorField.getDouble(bn);
            fullData.smearScaleMultiplier = blendedNoiseSmearField.getDouble(bn);
            fullData.xzMultiplier = blendedNoiseXzMultiplierField.getDouble(bn);
            fullData.yMultiplier = blendedNoiseYMultiplierField.getDouble(bn);
            fullData.maxValue = blendedNoiseMaxValueField.getDouble(bn);
            
            PerlinNoise minLimit = (PerlinNoise) blendedNoiseMinLimitField.get(bn);
            PerlinNoise maxLimit = (PerlinNoise) blendedNoiseMaxLimitField.get(bn);
            PerlinNoise main = (PerlinNoise) blendedNoiseMainField.get(bn);
            
            fullData.minLimitNoise = extractPerlinNoiseData(minLimit);
            fullData.maxLimitNoise = extractPerlinNoiseData(maxLimit);
            fullData.mainNoise = extractPerlinNoiseData(main);
        } catch (Exception e) {
            LOGGER.error("Failed to extract BlendedNoise data: {}", e.getMessage());
        }
        
        // Align blendedNoiseFullData with noises indices
        while (blendedNoiseFullData.size() < idx) {
            blendedNoiseFullData.add(null);
        }
        blendedNoiseFullData.add(fullData);
        
        return idx;
    }
    
    // Separate list for BlendedNoise objects
    private List<BlendedNoise> blendedNoiseObjects = new ArrayList<>();
    
    public List<BlendedNoise> getBlendedNoiseObjects() {
        return new ArrayList<>(blendedNoiseObjects);  // Return a copy to avoid modification
    }
    
    /**
     * Add EndIslandDensityFunction data and return its index
     */
    private int addEndIsland(DensityFunctions.EndIslandDensityFunction endIsland) {
        int idx = endIslandFullData.size();
        
        EndIslandFullData fullData = new EndIslandFullData();
        
        try {
            SimplexNoise islandNoise = (SimplexNoise) endIslandNoiseField.get(endIsland);
            
            // Extract permutation table
            int[] p = (int[]) simplexNoisePField.get(islandNoise);
            System.arraycopy(p, 0, fullData.permutation, 0, Math.min(p.length, 512));
            
            // Extract origin offsets
            fullData.xo = simplexNoiseXoField.getDouble(islandNoise);
            fullData.yo = simplexNoiseYoField.getDouble(islandNoise);
            fullData.zo = simplexNoiseZoField.getDouble(islandNoise);
            
        } catch (Exception e) {
            LOGGER.error("Failed to extract EndIsland data: {}", e.getMessage());
        }
        
        endIslandFullData.add(fullData);
        return idx;
    }
    
    /**
     * Add PerlinSimplexNoise data and return its index
     * Used for decoration phase noise (vegetation, temperature)
     */
    public int addPerlinSimplexNoise(PerlinSimplexNoise noise) {
        int idx = perlinSimplexFullData.size();
        
        PerlinSimplexNoiseFullData fullData = new PerlinSimplexNoiseFullData();
        
        try {
            // Extract frequency factors
            fullData.highestFreqInputFactor = perlinSimplexHighestFreqInputFactorField.getDouble(noise);
            fullData.highestFreqValueFactor = perlinSimplexHighestFreqValueFactorField.getDouble(noise);
            
            // Extract noise levels (array of SimplexNoise, may contain nulls)
            SimplexNoise[] noiseLevels = (SimplexNoise[]) perlinSimplexNoiseLevelsField.get(noise);
            fullData.octaveCount = noiseLevels.length;
            
            for (int i = 0; i < noiseLevels.length && i < PerlinSimplexNoiseFullData.MAX_OCTAVES; i++) {
                SimplexNoise level = noiseLevels[i];
                if (level != null) {
                    fullData.octaveValid[i] = true;
                    
                    // Extract permutation table
                    int[] p = (int[]) simplexNoisePField.get(level);
                    System.arraycopy(p, 0, fullData.permutations[i], 0, Math.min(p.length, 512));
                    
                    // Extract origin offsets
                    fullData.xo[i] = simplexNoiseXoField.getDouble(level);
                    fullData.yo[i] = simplexNoiseYoField.getDouble(level);
                    fullData.zo[i] = simplexNoiseZoField.getDouble(level);
                } else {
                    fullData.octaveValid[i] = false;
                }
            }
            
        } catch (Exception e) {
            LOGGER.error("Failed to extract PerlinSimplexNoise data: {}", e.getMessage());
        }
        
        perlinSimplexFullData.add(fullData);
        return idx;
    }

    private int addNoise(DensityFunction.NoiseHolder noise, double xzScale, double yScale) {
        NoiseParams params = new NoiseParams();
        params.xzScale = xzScale;
        params.yScale = yScale;
        
        NormalNoiseFullData fullData = new NormalNoiseFullData();
        fullData.xzScale = xzScale;
        fullData.yScale = yScale;
        
        // Extract noise parameters if available
        if (noise.noise() != null) {
            NormalNoise normalNoise = noise.noise();
            var noiseParams = normalNoise.parameters();
            // octaves count = amplitudes size
            params.octaves = noiseParams.amplitudes().size();
            if (!noiseParams.amplitudes().isEmpty()) {
                params.amplitudeLow = noiseParams.amplitudes().getDouble(0);
                params.amplitudeHigh = noiseParams.amplitudes().getDouble(
                    Math.min(1, noiseParams.amplitudes().size() - 1));
            }
            
            // Extract full noise data using reflection
            try {
                fullData.valueFactor = normalNoiseValueFactorField.getDouble(normalNoise);
                fullData.maxValue = normalNoiseMaxValueField.getDouble(normalNoise);
                
                PerlinNoise first = (PerlinNoise) normalNoiseFirstField.get(normalNoise);
                PerlinNoise second = (PerlinNoise) normalNoiseSecondField.get(normalNoise);
                
                fullData.first = extractPerlinNoiseData(first);
                fullData.second = extractPerlinNoiseData(second);
            } catch (Exception e) {
                System.err.println("DensityFunctionSerializer: Failed to extract noise data: " + e.getMessage());
            }
        }
        
        int idx = noises.size();
        noises.add(params);
        noiseFullData.add(fullData);
        noiseObjects.add(noise.noise());  // Keep reference for Java IR evaluation
        return idx;
    }
    
    /**
     * Extract complete PerlinNoise data using reflection
     */
    private PerlinNoiseFullData extractPerlinNoiseData(PerlinNoise perlin) throws Exception {
        PerlinNoiseFullData data = new PerlinNoiseFullData();
        
        data.firstOctave = perlinNoiseFirstOctaveField.getInt(perlin);
        data.lowestFreqInputFactor = perlinNoiseLowestFreqInputFactorField.getDouble(perlin);
        data.lowestFreqValueFactor = perlinNoiseLowestFreqValueFactorField.getDouble(perlin);
        
        // Handle both double[] and DoubleArrayList (different Minecraft versions)
        Object amplitudesObj = perlinNoiseAmplitudesField.get(perlin);
        if (amplitudesObj instanceof double[] arr) {
            data.amplitudes = new double[arr.length];
            System.arraycopy(arr, 0, data.amplitudes, 0, arr.length);
        } else if (amplitudesObj instanceof it.unimi.dsi.fastutil.doubles.DoubleList doubleList) {
            data.amplitudes = doubleList.toDoubleArray();
        } else {
            throw new IllegalStateException("Unknown amplitudes type: " + amplitudesObj.getClass());
        }
        
        ImprovedNoise[] noiseLevels = (ImprovedNoise[]) perlinNoiseNoiseLevelsField.get(perlin);
        data.octaves = new ImprovedNoiseFullData[noiseLevels.length];
        
        for (int i = 0; i < noiseLevels.length; i++) {
            if (noiseLevels[i] != null) {
                data.octaves[i] = extractImprovedNoiseData(noiseLevels[i]);
            }
        }
        
        return data;
    }
    
    /**
     * Extract complete ImprovedNoise data using reflection
     */
    private ImprovedNoiseFullData extractImprovedNoiseData(ImprovedNoise improved) throws Exception {
        ImprovedNoiseFullData data = new ImprovedNoiseFullData();
        
        byte[] p = (byte[]) improvedNoisePField.get(improved);
        data.permutation = new byte[256];
        System.arraycopy(p, 0, data.permutation, 0, 256);
        
        data.xo = improvedNoiseXoField.getDouble(improved);
        data.yo = improvedNoiseYoField.getDouble(improved);
        data.zo = improvedNoiseZoField.getDouble(improved);
        
        return data;
    }
    
    /**
     * Serialize a CubicSpline into the node structure.
     * 
     * For Spline, we use:
     * - child1: coordinate DensityFunction index
     * - splineIndex: index into splines list
     */
    private void serializeSpline(IRNode node, net.minecraft.util.CubicSpline<DensityFunctions.Spline.Point, DensityFunctions.Spline.Coordinate> spline) {
        if (spline instanceof net.minecraft.util.CubicSpline.Constant<?, ?> constant) {
            // Constant spline - just return the constant value
            node.type = NODE_CONSTANT;
            node.constantValue = constant.value();
        } else if (spline instanceof net.minecraft.util.CubicSpline.Multipoint<?, ?> mp) {
            @SuppressWarnings("unchecked")
            var multipoint = (net.minecraft.util.CubicSpline.Multipoint<DensityFunctions.Spline.Point, DensityFunctions.Spline.Coordinate>) mp;
            
            // Get coordinate function
            DensityFunctions.Spline.Coordinate coord = multipoint.coordinate();
            node.child1 = serializeNode(coord.function().value());
            
            // Create spline entry
            SplineEntry entry = new SplineEntry();
            entry.pointCount = multipoint.locations().length;
            
            // Store locations and derivatives
            entry.locations = new float[entry.pointCount];
            entry.derivatives = new float[entry.pointCount];
            entry.valueIndices = new int[entry.pointCount];
            
            System.arraycopy(multipoint.locations(), 0, entry.locations, 0, entry.pointCount);
            System.arraycopy(multipoint.derivatives(), 0, entry.derivatives, 0, entry.pointCount);
            
            // Serialize each value (can be nested splines or constants)
            for (int i = 0; i < entry.pointCount; i++) {
                var value = multipoint.values().get(i);
                // Create a temporary node for this value
                int valueIdx = serializeSplineValue(value);
                entry.valueIndices[i] = valueIdx;
            }
            
            node.splineIndex = splines.size();
            splines.add(entry);
        }
    }
    
    /**
     * Serialize a CubicSpline value (can be constant or nested multipoint)
     */
    private int serializeSplineValue(net.minecraft.util.CubicSpline<DensityFunctions.Spline.Point, DensityFunctions.Spline.Coordinate> spline) {
        int index = nodes.size();
        IRNode node = new IRNode();
        nodes.add(node);
        
        if (spline instanceof net.minecraft.util.CubicSpline.Constant<?, ?> constant) {
            node.type = NODE_CONSTANT;
            node.constantValue = constant.value();
        } else {
            node.type = NODE_SPLINE;
            @SuppressWarnings("unchecked")
            var mp = (net.minecraft.util.CubicSpline.Multipoint<DensityFunctions.Spline.Point, DensityFunctions.Spline.Coordinate>) spline;
            serializeSpline(node, mp);
        }
        
        return index;
    }
    
    private byte[] buildBinary(int rootIndex, double minValue, double maxValue) {
        // Calculate sizes (must match C++ struct sizes)
        int headerSize = 112;  // Extended header v6: includes BiomeSearchTree support (112 bytes with padding)
        int nodeSize = 48;    // Padded to 48 bytes for alignment
        int noiseParamSize = 48; // seedOffset(8) + xzScale(8) + yScale(8) + octaves+pad(4) + pad(4) + ampLow(8) + ampHigh(8)
        int splineEntrySize = 8; // 4 bytes pointCount + 4 bytes pointOffset
        
        // Calculate total spline points
        int totalSplinePoints = 0;
        for (SplineEntry e : splines) {
            totalSplinePoints += e.pointCount;
        }
        int splinePointSize = 16; // location(4) + derivative(4) + valueIndex(4) + pad(4)
        
        // Calculate full noise data size
        int noiseDataSize = 0;
        for (NormalNoiseFullData noise : noiseFullData) {
            noiseDataSize += noise.getSerializedSize();
        }
        
        // Calculate BlendedNoise data size
        int blendedNoiseDataSize = 0;
        int blendedNoiseCount = 0;
        for (BlendedNoiseFullData bn : blendedNoiseFullData) {
            if (bn != null) {
                blendedNoiseCount++;
                // Each entry has: 4 bytes (noise index) + data size
                blendedNoiseDataSize += 4 + bn.getSerializedSize();
            }
        }
        
        // Calculate EndIsland data size
        int endIslandDataSize = 0;
        int endIslandCount = endIslandFullData.size();
        for (EndIslandFullData ei : endIslandFullData) {
            endIslandDataSize += ei.getSerializedSize();  // 2072 bytes per entry
        }
        
        // Calculate PerlinSimplexNoise data size (v5)
        int perlinSimplexDataSize = 0;
        int perlinSimplexCount = perlinSimplexFullData.size();
        for (PerlinSimplexNoiseFullData ps : perlinSimplexFullData) {
            perlinSimplexDataSize += ps.getSerializedSize();
        }
        
        // Calculate BiomeSearchTree data size (v6)
        int biomeEntryDataSize = biomeEntries.size() * BiomeEntryData.getSerializedSize();
        int biomeEntryCount = biomeEntries.size();
        
        int noiseDataOffset = headerSize 
            + nodes.size() * nodeSize
            + noises.size() * noiseParamSize
            + splines.size() * splineEntrySize
            + totalSplinePoints * splinePointSize;
        
        int blendedNoiseDataOffset = noiseDataOffset + noiseDataSize;
        int endIslandDataOffset = blendedNoiseDataOffset + blendedNoiseDataSize;
        int perlinSimplexDataOffset = endIslandDataOffset + endIslandDataSize;
        int biomeEntryDataOffset = perlinSimplexDataOffset + perlinSimplexDataSize;
        
        int totalSize = biomeEntryDataOffset + biomeEntryDataSize;
        
        ByteBuffer buffer = ByteBuffer.allocate(totalSize);
        buffer.order(ByteOrder.LITTLE_ENDIAN);
        
        // Write extended header (112 bytes) - Version 6 includes BiomeSearchTree data
        buffer.putInt(MAGIC);
        buffer.putInt(VERSION);  // Version 6: includes BiomeSearchTree
        buffer.putInt(nodes.size());
        buffer.putInt(noises.size());
        buffer.putInt(splines.size());
        buffer.putInt(totalSplinePoints);
        buffer.putInt(rootIndex);
        buffer.putInt(noiseDataOffset);  // Offset to full noise data
        buffer.putDouble(minValue);
        buffer.putDouble(maxValue);
        buffer.putInt(noiseDataSize);    // Size of noise data section
        buffer.putInt(blendedNoiseCount); // Number of BlendedNoise entries
        buffer.putInt(blendedNoiseDataOffset); // Offset to BlendedNoise data
        buffer.putInt(blendedNoiseDataSize);   // Size of BlendedNoise data section
        buffer.putInt(endIslandCount);         // v4: Number of EndIsland entries
        buffer.putInt(endIslandDataOffset);    // v4: Offset to EndIsland data
        buffer.putInt(endIslandDataSize);      // v4: Size of EndIsland data section
        buffer.putInt(perlinSimplexCount);     // v5: Number of PerlinSimplexNoise entries
        buffer.putInt(perlinSimplexDataOffset); // v5: Offset to PerlinSimplexNoise data
        buffer.putInt(perlinSimplexDataSize);   // v5: Size of PerlinSimplexNoise data section
        buffer.putInt(biomeEntryCount);         // v6: Number of BiomeEntry entries
        buffer.putInt(biomeEntryDataOffset);    // v6: Offset to BiomeEntry data
        buffer.putInt(biomeEntryDataSize);      // v6: Size of BiomeEntry data section
        buffer.putInt(0);                       // v6: Reserved padding 1
        buffer.putInt(0);                       // v6: Reserved padding 2
        buffer.putInt(0);                       // v6: Reserved padding 3 (for C++ struct 8-byte alignment, total 112 bytes)
        
        // Write nodes
        for (IRNode node : nodes) {
            node.writeTo(buffer);
        }
        
        // Write noise params (simplified, for GPU fast path)
        for (NoiseParams noise : noises) {
            noise.writeTo(buffer);
        }
        
        // Write spline entries
        int pointOffset = 0;
        for (SplineEntry spline : splines) {
            buffer.putInt(spline.pointCount);
            buffer.putInt(pointOffset);
            pointOffset += spline.pointCount;
        }
        
        // Write spline points
        for (SplineEntry spline : splines) {
            for (int i = 0; i < spline.pointCount; i++) {
                buffer.putFloat(spline.locations[i]);
                buffer.putFloat(spline.derivatives[i]);
                buffer.putInt(spline.valueIndices[i]);
                buffer.putInt(0); // padding
            }
        }
        
        // Write full noise data
        for (NormalNoiseFullData noise : noiseFullData) {
            noise.writeTo(buffer);
        }
        
        // Write BlendedNoise data
        // First write index mapping (which noise indices have BlendedNoise data)
        for (int i = 0; i < blendedNoiseFullData.size(); i++) {
            BlendedNoiseFullData bn = blendedNoiseFullData.get(i);
            if (bn != null) {
                buffer.putInt(i);  // noise index
                bn.writeTo(buffer);
            }
        }
        
        // Write EndIsland data
        for (EndIslandFullData ei : endIslandFullData) {
            ei.writeTo(buffer);
        }
        
        // Write PerlinSimplexNoise data (v5)
        for (PerlinSimplexNoiseFullData ps : perlinSimplexFullData) {
            ps.writeTo(buffer);
        }
        
        // Write BiomeSearchTree data (v6)
        for (BiomeEntryData entry : biomeEntries) {
            entry.writeTo(buffer);
        }
        
        return buffer.array();
    }
    
    /**
     * Internal IR node representation
     */
    private static class IRNode {
        byte type;
        byte noiseTypeHint = (byte)255; // 0-7 = known noise, 255 = unknown
        int child1 = NO_CHILD;
        int child2 = NO_CHILD;
        int child3 = NO_CHILD;
        int child4 = NO_CHILD;
        
        // Type-specific data
        double constantValue;
        int fromY, toY;
        double fromValue, toValue;
        double clampMin, clampMax;
        double rangeMin, rangeMax;
        int noiseIndex;
        double noiseXzScale, noiseYScale;
        byte weirdMapperType;
        int splineIndex = -1;
        
        // FindTopSurface (MC 1.21.11+)
        int findTopSurfaceLowerBound;
        int findTopSurfaceCellHeight;
        
        void writeTo(ByteBuffer buf) {
            int startPos = buf.position();
            
            buf.put(type);
            buf.put(noiseTypeHint); // For Cache2D/FlatCache: which standard noise
            buf.put((byte)0); // padding
            buf.put((byte)0);
            
            buf.putInt(child1);
            buf.putInt(child2);
            buf.putInt(child3);
            buf.putInt(child4);
            
            // 4 bytes padding for union alignment (C++ union has 8-byte aligned doubles)
            buf.putInt(0);
            
            // Write type-specific data (24 bytes)
            switch (type) {
                case NODE_CONSTANT:
                    buf.putDouble(constantValue);
                    buf.putLong(0); // padding
                    buf.putLong(0);
                    break;
                    
                case NODE_Y_CLAMPED_GRADIENT:
                    buf.putInt(fromY);
                    buf.putInt(toY);
                    buf.putDouble(fromValue);
                    buf.putDouble(toValue);
                    break;
                    
                case NODE_CLAMP:
                    buf.putDouble(clampMin);
                    buf.putDouble(clampMax);
                    buf.putLong(0);
                    break;
                    
                case NODE_RANGE_CHOICE:
                    buf.putDouble(rangeMin);
                    buf.putDouble(rangeMax);
                    buf.putLong(0);
                    break;
                    
                case NODE_NOISE:
                case NODE_SHIFTED_NOISE:
                    buf.putInt(noiseIndex);
                    buf.putInt(0); // padding
                    buf.putDouble(noiseXzScale);
                    buf.putDouble(noiseYScale);
                    break;
                    
                case NODE_BLENDED_NOISE:
                    buf.putInt(noiseIndex);
                    buf.putInt(0); // padding
                    buf.putLong(0);
                    buf.putLong(0);
                    break;
                    
                case NODE_WEIRD_SCALED:
                    buf.put(weirdMapperType);
                    buf.put((byte)0);
                    buf.put((byte)0);
                    buf.put((byte)0);
                    buf.putInt(noiseIndex);
                    buf.putLong(0);
                    buf.putLong(0);
                    break;
                    
                case NODE_SPLINE:
                    buf.putInt(splineIndex);
                    buf.putInt(0); // padding
                    buf.putLong(0);
                    buf.putLong(0);
                    break;
                    
                case NODE_END_ISLAND:
                    // Write endIslandIndex (stored in noiseIndex field)
                    buf.putInt(noiseIndex);
                    buf.putInt(0); // padding
                    buf.putLong(0);
                    buf.putLong(0);
                    break;
                    
                case NODE_FIND_TOP_SURFACE:
                    // FindTopSurface: lowerBound (int32), cellHeight (int32), padding
                    // child1 = density, child2 = upperBound (already written above)
                    buf.putInt(findTopSurfaceLowerBound);
                    buf.putInt(findTopSurfaceCellHeight);
                    buf.putLong(0);
                    buf.putLong(0);
                    break;
                    
                default:
                    // Zero padding for other types
                    buf.putLong(0);
                    buf.putLong(0);
                    buf.putLong(0);
                    break;
            }
            
            // Ensure we wrote exactly 48 bytes
            int written = buf.position() - startPos;
            while (written < 48) {
                buf.put((byte)0);
                written++;
            }
        }
    }
    
    /**
     * Noise parameter storage
     */
    private static class NoiseParams {
        long seedOffset;
        double xzScale = 1.0;
        double yScale = 1.0;
        int octaves = 1;
        double amplitudeLow = 1.0;
        double amplitudeHigh = 1.0;
        
        void writeTo(ByteBuffer buf) {
            buf.putLong(seedOffset);
            buf.putDouble(xzScale);
            buf.putDouble(yScale);
            buf.put((byte)octaves);
            buf.put((byte)0);
            buf.put((byte)0);
            buf.put((byte)0);
            buf.putInt(0); // padding
            buf.putDouble(amplitudeLow);
            buf.putDouble(amplitudeHigh);
        }
    }
    
    /**
     * Spline entry storage
     */
    private static class SplineEntry {
        int pointCount;
        float[] locations;
        float[] derivatives;
        int[] valueIndices;
    }
    
    // ==================== Full Noise Data Structures ====================
    
    /**
     * Complete ImprovedNoise data (280 bytes when serialized)
     */
    private static class ImprovedNoiseFullData {
        byte[] permutation = new byte[256];  // Permutation table
        double xo, yo, zo;                   // Origin offset
        
        void writeTo(ByteBuffer buf) {
            buf.put(permutation);  // 256 bytes
            buf.putDouble(xo);     // 8 bytes
            buf.putDouble(yo);     // 8 bytes
            buf.putDouble(zo);     // 8 bytes
        }
        
        static final int SIZE = 256 + 8 + 8 + 8;  // 280 bytes
    }
    
    /**
     * Complete PerlinNoise data (variable size)
     */
    private static class PerlinNoiseFullData {
        int firstOctave;
        double lowestFreqInputFactor;
        double lowestFreqValueFactor;
        double[] amplitudes;                 // One per octave
        ImprovedNoiseFullData[] octaves;     // One per octave (some may be null)
        
        void writeTo(ByteBuffer buf) {
            int octaveCount = octaves != null ? octaves.length : 0;
            buf.putInt(firstOctave);
            buf.putInt(octaveCount);
            buf.putDouble(lowestFreqInputFactor);
            buf.putDouble(lowestFreqValueFactor);
            
            // Write amplitudes
            for (int i = 0; i < octaveCount; i++) {
                buf.putDouble(amplitudes != null && i < amplitudes.length ? amplitudes[i] : 0.0);
            }
            
            // Write octave validity flags (1 byte each, packed)
            for (int i = 0; i < octaveCount; i++) {
                buf.put((byte)(octaves[i] != null ? 1 : 0));
            }
            // Pad to 8-byte alignment
            int padBytes = (8 - (octaveCount % 8)) % 8;
            for (int i = 0; i < padBytes; i++) {
                buf.put((byte)0);
            }
            
            // Write octave data
            for (int i = 0; i < octaveCount; i++) {
                if (octaves[i] != null) {
                    octaves[i].writeTo(buf);
                }
            }
        }
        
        int getSerializedSize() {
            int octaveCount = octaves != null ? octaves.length : 0;
            int size = 4 + 4 + 8 + 8;  // firstOctave + octaveCount + factors
            size += octaveCount * 8;    // amplitudes
            size += octaveCount;        // validity flags
            size += (8 - (octaveCount % 8)) % 8;  // padding
            
            // Octave data
            for (int i = 0; i < octaveCount; i++) {
                if (octaves != null && octaves[i] != null) {
                    size += ImprovedNoiseFullData.SIZE;
                }
            }
            return size;
        }
    }
    
    /**
     * Complete NormalNoise data (variable size)
     */
    private static class NormalNoiseFullData {
        double xzScale = 1.0;
        double yScale = 1.0;
        double valueFactor = 1.0;
        double maxValue = 1.0;
        PerlinNoiseFullData first;
        PerlinNoiseFullData second;
        
        void writeTo(ByteBuffer buf) {
            buf.putDouble(xzScale);
            buf.putDouble(yScale);
            buf.putDouble(valueFactor);
            buf.putDouble(maxValue);
            
            if (first != null) {
                first.writeTo(buf);
            } else {
                // Write empty PerlinNoise
                buf.putInt(0);  // firstOctave
                buf.putInt(0);  // octaveCount
                buf.putDouble(1.0);
                buf.putDouble(1.0);
            }
            
            if (second != null) {
                second.writeTo(buf);
            } else {
                buf.putInt(0);
                buf.putInt(0);
                buf.putDouble(1.0);
                buf.putDouble(1.0);
            }
        }
        
        int getSerializedSize() {
            int size = 8 + 8 + 8 + 8;  // xzScale + yScale + valueFactor + maxValue
            size += first != null ? first.getSerializedSize() : 24;
            size += second != null ? second.getSerializedSize() : 24;
            return size;
        }
    }
    
    /**
     * Complete BlendedNoise data for 3D terrain noise generation
     * Contains three PerlinNoise instances (minLimit, maxLimit, main)
     * plus scale parameters for interpolation.
     */
    private static class BlendedNoiseFullData {
        double xzScale = 1.0;
        double yScale = 1.0;
        double xzFactor = 80.0;
        double yFactor = 160.0;
        double smearScaleMultiplier = 8.0;
        double xzMultiplier = 684.412;  // 684.412 * xzScale
        double yMultiplier = 684.412;   // 684.412 * yScale
        double maxValue = 1.0;
        PerlinNoiseFullData minLimitNoise;  // 16 octaves
        PerlinNoiseFullData maxLimitNoise;  // 16 octaves
        PerlinNoiseFullData mainNoise;      // 8 octaves
        
        void writeTo(ByteBuffer buf) {
            // Write scale parameters (64 bytes)
            buf.putDouble(xzScale);
            buf.putDouble(yScale);
            buf.putDouble(xzFactor);
            buf.putDouble(yFactor);
            buf.putDouble(smearScaleMultiplier);
            buf.putDouble(xzMultiplier);
            buf.putDouble(yMultiplier);
            buf.putDouble(maxValue);
            
            // Write the three PerlinNoise instances
            if (minLimitNoise != null) {
                minLimitNoise.writeTo(buf);
            } else {
                writeEmptyPerlin(buf);
            }
            
            if (maxLimitNoise != null) {
                maxLimitNoise.writeTo(buf);
            } else {
                writeEmptyPerlin(buf);
            }
            
            if (mainNoise != null) {
                mainNoise.writeTo(buf);
            } else {
                writeEmptyPerlin(buf);
            }
        }
        
        private void writeEmptyPerlin(ByteBuffer buf) {
            buf.putInt(0);  // firstOctave
            buf.putInt(0);  // octaveCount
            buf.putDouble(1.0);  // lowestFreqInputFactor
            buf.putDouble(1.0);  // lowestFreqValueFactor
        }
        
        int getSerializedSize() {
            int size = 8 * 8;  // 8 double parameters = 64 bytes
            size += minLimitNoise != null ? minLimitNoise.getSerializedSize() : 24;
            size += maxLimitNoise != null ? maxLimitNoise.getSerializedSize() : 24;
            size += mainNoise != null ? mainNoise.getSerializedSize() : 24;
            return size;
        }
    }
    
    /**
     * Contains complete SimplexNoise data for End island generation.
     * Stores the permutation table and origin offsets.
     */
    private static class EndIslandFullData {
        int[] permutation = new int[512];   // Permutation table (512 ints, only first 256 used)
        double xo, yo, zo;                  // Origin offsets
        
        void writeTo(ByteBuffer buf) {
            // Write permutation table (512 * 4 = 2048 bytes)
            for (int i = 0; i < 512; i++) {
                buf.putInt(permutation[i]);
            }
            // Write origin offsets (3 * 8 = 24 bytes)
            buf.putDouble(xo);
            buf.putDouble(yo);
            buf.putDouble(zo);
        }
        
        int getSerializedSize() {
            // 512 int32 + 3 double = 2048 + 24 = 2072 bytes
            return 512 * 4 + 3 * 8;
        }
    }
    
    /**
     * Full data for PerlinSimplexNoise (multi-octave simplex noise)
     * Used in decoration phase for vegetation/temperature noise
     * Binary format matches C++ PerlinSimplexNoiseData struct
     */
    private static class PerlinSimplexNoiseFullData {
        static final int MAX_OCTAVES = 16;
        double highestFreqInputFactor;
        double highestFreqValueFactor;
        int octaveCount;
        boolean[] octaveValid = new boolean[MAX_OCTAVES];
        // Each octave: permutation[512], xo, yo, zo
        int[][] permutations = new int[MAX_OCTAVES][512];
        double[] xo = new double[MAX_OCTAVES];
        double[] yo = new double[MAX_OCTAVES];
        double[] zo = new double[MAX_OCTAVES];
        
        void writeTo(ByteBuffer buf) {
            // Header: 2 doubles + 1 int + padding = 24 bytes
            buf.putDouble(highestFreqInputFactor);
            buf.putDouble(highestFreqValueFactor);
            buf.putInt(octaveCount);
            buf.putInt(0); // padding for alignment
            
            // octaveValid flags (16 bytes as uint8)
            for (int i = 0; i < MAX_OCTAVES; i++) {
                buf.put((byte)(octaveValid[i] ? 1 : 0));
            }
            
            // Per-octave data (only for valid octaves)
            for (int i = 0; i < octaveCount; i++) {
                if (octaveValid[i]) {
                    // Permutation table (512 * 4 = 2048 bytes)
                    for (int j = 0; j < 512; j++) {
                        buf.putInt(permutations[i][j]);
                    }
                    // Origin offsets (3 * 8 = 24 bytes)
                    buf.putDouble(xo[i]);
                    buf.putDouble(yo[i]);
                    buf.putDouble(zo[i]);
                }
            }
        }
        
        int getSerializedSize() {
            // Header: 24 bytes + octaveValid: 16 bytes = 40 bytes
            int size = 24 + MAX_OCTAVES;
            // Per-octave data: 2072 bytes each
            for (int i = 0; i < octaveCount; i++) {
                if (octaveValid[i]) {
                    size += 512 * 4 + 3 * 8; // 2072 bytes
                }
            }
            return size;
        }
    }
    
    /**
     * Biome entry data for BiomeSearchTree serialization.
     * Matches C++ BiomeEntry struct (112 bytes).
     */
    private static class BiomeEntryData {
        // ClimateParameter: min (8 bytes) + max (8 bytes) = 16 bytes each
        // 6 parameters = 96 bytes
        long temperatureMin, temperatureMax;
        long humidityMin, humidityMax;
        long continentalnessMin, continentalnessMax;
        long erosionMin, erosionMax;
        long depthMin, depthMax;
        long weirdnessMin, weirdnessMax;
        long offset;        // Bias value (8 bytes)
        int biomeId;        // Biome registry ID (4 bytes)
        // Padding to 112 bytes: 4 bytes
        
        void writeTo(ByteBuffer buf) {
            // Write 6 ClimateParameter ranges (6 * 16 = 96 bytes)
            buf.putLong(temperatureMin);
            buf.putLong(temperatureMax);
            buf.putLong(humidityMin);
            buf.putLong(humidityMax);
            buf.putLong(continentalnessMin);
            buf.putLong(continentalnessMax);
            buf.putLong(erosionMin);
            buf.putLong(erosionMax);
            buf.putLong(depthMin);
            buf.putLong(depthMax);
            buf.putLong(weirdnessMin);
            buf.putLong(weirdnessMax);
            // Write offset (8 bytes)
            buf.putLong(offset);
            // Write biomeId (4 bytes) + padding (4 bytes) = 8 bytes
            buf.putInt(biomeId);
            buf.putInt(0); // padding
        }
        
        static int getSerializedSize() {
            // 6 * 16 (parameters) + 8 (offset) + 4 (biomeId) + 4 (padding) = 112 bytes
            return 112;
        }
    }
    
    /**
     * Identify the noise type hint for a Cache2D/FlatCache node by checking
     * if its wrapped function references a known standard noise.
     * 
     * Priority:
     * 1. Check noiseRouterSemantics (identity-based, from analyzeNoiseRouter)
     * 2. Fall back to path-based matching (for compatibility)
     * 
     * @param wrapped The wrapped DensityFunction inside the cache node
     * @return The noise type hint (0-7 for known types, 255 for unknown)
     */
    private byte identifyNoiseTypeHint(DensityFunction wrapped) {
        // Priority 1: Check semantic mapping (identity-based)
        // This is the most reliable method when analyzeNoiseRouter() was called
        Byte semanticHint = noiseRouterSemantics.get(wrapped);
        if (semanticHint != null) {
            return semanticHint;
        }
        
        // Priority 2: Unwrap and recurse
        // Unwrap HolderHolder to get the actual function and its key
        if (wrapped instanceof DensityFunctions.HolderHolder hh) {
            // First check if the inner value has a semantic mapping
            Byte innerHint = noiseRouterSemantics.get(hh.function().value());
            if (innerHint != null) {
                return innerHint;
            }
            
            // Fall back to path-based matching
            var keyOpt = hh.function().unwrapKey();
            if (keyOpt.isPresent()) {
                // MC 1.21.11: location() -> identifier()
                String path = keyOpt.get().identifier().getPath();
                return matchPathToNoiseHint(path);
            }
            // If no key, check the inner value
            return identifyNoiseTypeHint(hh.function().value());
        }
        
        // For Cache2D wrapping another cache or marker, recurse
        if (wrapped instanceof DensityFunctions.MarkerOrMarked m) {
            // Check semantic mapping for wrapped content
            Byte markerHint = noiseRouterSemantics.get(m.wrapped());
            if (markerHint != null) {
                return markerHint;
            }
            return identifyNoiseTypeHint(m.wrapped());
        }
        
        // Unknown structure
        return NOISE_HINT_UNKNOWN;
    }
    
    /**
     * Match a ResourceKey path to a known noise type hint.
     */
    private byte matchPathToNoiseHint(String path) {
        // Check for exact matches first
        if (path.equals("shift_x")) return NOISE_HINT_SHIFT_X;
        if (path.equals("shift_z")) return NOISE_HINT_SHIFT_Z;
        if (path.equals("temperature")) return NOISE_HINT_TEMPERATURE;
        if (path.equals("vegetation")) return NOISE_HINT_HUMIDITY;
        
        // Check for overworld/* patterns (standard)
        if (path.equals("overworld/continents")) return NOISE_HINT_CONTINENTALNESS;
        if (path.equals("overworld/erosion")) return NOISE_HINT_EROSION;
        if (path.equals("overworld/ridges")) return NOISE_HINT_RIDGES;
        // Note: overworld/offset is not used as a 2D cache noise (depth is 3D)
        
        // Check for large biomes variants (use dedicated indices 7-10)
        if (path.equals("overworld_large_biomes/continents")) return NOISE_HINT_CONTINENTALNESS_LARGE;
        if (path.equals("overworld_large_biomes/erosion")) return NOISE_HINT_EROSION_LARGE;
        // Large biomes temperature/vegetation are implied through shiftedNoise2d with LARGE noise
        
        // Check for noise_router paths (standard)
        if (path.equals("overworld/noise_router/continents")) return NOISE_HINT_CONTINENTALNESS;
        if (path.equals("overworld/noise_router/erosion")) return NOISE_HINT_EROSION;
        if (path.equals("overworld/noise_router/ridges")) return NOISE_HINT_RIDGES;
        if (path.equals("overworld/noise_router/temperature")) return NOISE_HINT_TEMPERATURE;
        if (path.equals("overworld/noise_router/vegetation")) return NOISE_HINT_HUMIDITY;
        
        // Check for large biomes in path patterns
        if (path.contains("large_biomes") || path.contains("_large")) {
            if (path.contains("/temperature") || path.endsWith("temperature")) 
                return NOISE_HINT_TEMPERATURE_LARGE;
            if (path.contains("/vegetation") || path.endsWith("vegetation")) 
                return NOISE_HINT_HUMIDITY_LARGE;
            if (path.contains("/continents") && !path.contains("effective")) 
                return NOISE_HINT_CONTINENTALNESS_LARGE;
            if (path.contains("/erosion") && !path.contains("base")) 
                return NOISE_HINT_EROSION_LARGE;
        }
        
        // Check if path contains key noise names (fallback for standard)
        if (path.contains("/temperature") || path.endsWith("temperature")) 
            return NOISE_HINT_TEMPERATURE;
        if (path.contains("/vegetation") || path.endsWith("vegetation")) 
            return NOISE_HINT_HUMIDITY;
        if (path.contains("/continents") && !path.contains("effective")) 
            return NOISE_HINT_CONTINENTALNESS;
        if (path.contains("/erosion") && !path.contains("base")) 
            return NOISE_HINT_EROSION;
        if (path.contains("/ridges")) 
            return NOISE_HINT_RIDGES;
        
        return NOISE_HINT_UNKNOWN;
    }
}
