package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.generated.CrustNative;
import com.beyondtheapex.crust.mixin.server.MultiNoiseBiomeSourceAccessor;
import net.minecraft.core.Holder;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.ResourceKey;
import net.minecraft.resources.Identifier;
import net.minecraft.server.MinecraftServer;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.StructureManager;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.BiomeSource;
import net.minecraft.world.level.biome.Climate;
import net.minecraft.world.level.biome.MultiNoiseBiomeSource;
import net.minecraft.world.level.chunk.ChunkGenerator;
import net.minecraft.world.level.levelgen.Beardifier;
import net.minecraft.world.level.levelgen.DensityFunction;
import net.minecraft.world.level.levelgen.DensityFunctions;
import net.minecraft.world.level.levelgen.NoiseBasedChunkGenerator;
import net.minecraft.world.level.levelgen.NoiseGeneratorSettings;
import net.minecraft.world.level.levelgen.NoiseRouter;
import net.minecraft.world.level.levelgen.RandomState;
import net.minecraft.world.level.levelgen.synth.BlendedNoise;
import net.minecraft.world.level.levelgen.synth.NormalNoise;
import net.minecraft.world.level.levelgen.synth.PerlinSimplexNoise;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Random;

/**
 * Validates that IR interpretation matches vanilla DensityFunction results.
 * 
 * Usage:
 * 1. Get NoiseRouter from NoiseBasedChunkGenerator
 * 2. Serialize each DensityFunction to IR
 * 3. Compare evaluation results at multiple coordinates
 */
public class DensityIRValidator {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(DensityIRValidator.class);
    
    private final DensityFunctionSerializer serializer = new DensityFunctionSerializer();
    private final Map<Integer, NormalNoise> noiseCache = new HashMap<>();
    private long seed;
    
    // Test configuration (from CppIRValidator)
    private static final int SAMPLES_PER_FUNCTION = 1000;
    private static final double ERROR_THRESHOLD = 1e-10;  // Allow tiny floating point differences
    private static final int COMPREHENSIVE_TEST_SLOT = 15;  // Dedicated slot for comprehensive testing
    
    /**
     * Single test result for comprehensive validation
     */
    public static class TestResult {
        public final String name;
        public final int totalSamples;
        public final int passedSamples;
        public final double maxError;
        public final double avgError;
        public final boolean passed;
        
        public TestResult(String name, int total, int passed, double maxErr, double avgErr) {
            this.name = name;
            this.totalSamples = total;
            this.passedSamples = passed;
            this.maxError = maxErr;
            this.avgError = avgErr;
            this.passed = (maxErr <= ERROR_THRESHOLD);
        }
    }
    
    /**
     * 单个气候函数的验证结果
     */
    public static class ClimateFunctionResult {
        public final String name;
        public final double maxError;
        public final boolean passed;
        
        public ClimateFunctionResult(String name, double maxError, boolean passed) {
            this.name = name;
            this.maxError = maxError;
            this.passed = passed;
        }
    }
    
    /**
     * Biome 气候参数采样验证结果
     */
    public static class BiomeClimateValidationResult {
        public final int totalPoints;
        public final Map<String, ClimateFunctionResult> functionResults;
        public final int biomeMatches;
        public final double biomeMatchRate;
        public final boolean allPassed;
        
        public BiomeClimateValidationResult(
                int totalPoints,
                Map<String, ClimateFunctionResult> functionResults,
                int biomeMatches,
                boolean allPassed) {
            this.totalPoints = totalPoints;
            this.functionResults = functionResults;
            this.biomeMatches = biomeMatches;
            this.biomeMatchRate = totalPoints > 0 ? (biomeMatches * 100.0 / totalPoints) : 0;
            this.allPassed = allPassed;
        }
    }
    
    /**
     * Test statistics helper for comprehensive validation
     */
    private static class TestStats {
        int total = 0;
        int passed = 0;
        double maxError = 0.0;
        double sumError = 0.0;
        double avgError = 0.0;
    }
    
    private final List<TestResult> comprehensiveResults = new ArrayList<>();
    
    /**
     * Validate a single DensityFunction
     * @return true if all tests pass
     */
    public boolean validateFunction(String name, DensityFunction func, int numSamples) {
        LOGGER.info("Validating DensityFunction: {}", name);
        
        // Serialize to IR
        byte[] irData = serializer.serialize(func);
        
        // Parse IR
        DensityIRInterpreter interp = DensityIRInterpreter.fromBinary(irData);
        LOGGER.info("  Serialized: {} nodes, {} noises", interp.getNodeCount(), interp.getNoiseCount());
        
        // Setup noise sampler (stub for now - we'll need proper noise later)
        interp.setNoiseSampler((noiseIdx, pos) -> {
            // Return a deterministic value for testing
            return Math.sin(pos[0] * 0.1) * Math.cos(pos[1] * 0.1) * Math.sin(pos[2] * 0.1);
        });
        
        // Test at random coordinates
        Random rand = new Random(42);
        int passed = 0;
        int failed = 0;
        double maxError = 0;
        
        for (int i = 0; i < numSamples; i++) {
            int x = rand.nextInt(256) - 128;
            int y = rand.nextInt(384) - 64;
            int z = rand.nextInt(256) - 128;
            
            // Evaluate vanilla
            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(x, y, z);
            double vanilla = func.compute(ctx);
            
            // Evaluate IR
            double ir = interp.evaluate(x, y, z);
            
            // Compare
            double error = Math.abs(vanilla - ir);
            maxError = Math.max(maxError, error);
            
            if (error < 1e-9) {
                passed++;
            } else {
                failed++;
                if (failed <= 5) {
                    LOGGER.warn("  Mismatch at ({},{},{}): vanilla={}, ir={}, error={}", 
                        x, y, z, vanilla, ir, error);
                }
            }
        }
        
        LOGGER.info("  Results: {}/{} passed, max error = {}", passed, numSamples, maxError);
        return failed == 0;
    }
    
    /**
     * Validate simple constant function
     */
    public boolean validateConstant() {
        DensityFunction constFunc = new DensityFunction.SimpleFunction() {
            @Override
            public double compute(FunctionContext ctx) {
                return 42.5;
            }
            @Override
            public double minValue() { return 42.5; }
            @Override
            public double maxValue() { return 42.5; }
            @Override
            public net.minecraft.util.KeyDispatchDataCodec<? extends DensityFunction> codec() {
                return null;
            }
        };
        
        // Since we can't easily serialize custom functions, let's test the serializer manually
        LOGGER.info("Testing constant serialization...");
        
        // Create a constant via DensityFunctions
        DensityFunction func = net.minecraft.world.level.levelgen.DensityFunctions.constant(42.5);
        
        byte[] irData = serializer.serialize(func);
        DensityIRInterpreter interp = DensityIRInterpreter.fromBinary(irData);
        
        double result = interp.evaluate(0, 0, 0);
        boolean pass = Math.abs(result - 42.5) < 1e-9;
        LOGGER.info("  Constant test: expected=42.5, got={}, pass={}", result, pass);
        return pass;
    }
    
    /**
     * Validate YClampedGradient function
     */
    public boolean validateYGradient() {
        LOGGER.info("Testing YClampedGradient...");
        
        DensityFunction func = net.minecraft.world.level.levelgen.DensityFunctions.yClampedGradient(
            -64, 320, -1.0, 1.0
        );
        
        byte[] irData = serializer.serialize(func);
        DensityIRInterpreter interp = DensityIRInterpreter.fromBinary(irData);
        
        boolean allPass = true;
        int[] testYs = {-64, 0, 64, 128, 256, 320};
        
        for (int y : testYs) {
            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(0, y, 0);
            double vanilla = func.compute(ctx);
            double ir = interp.evaluate(0, y, 0);
            double error = Math.abs(vanilla - ir);
            boolean pass = error < 1e-9;
            allPass &= pass;
            LOGGER.info("  y={}: vanilla={}, ir={}, pass={}", y, vanilla, ir, pass);
        }
        
        return allPass;
    }
    
    /**
     * Validate arithmetic operations
     */
    public boolean validateArithmetic() {
        LOGGER.info("Testing arithmetic operations...");
        
        var DFs = net.minecraft.world.level.levelgen.DensityFunctions.class;
        
        // Test: add(constant(10), constant(5)) = 15
        DensityFunction addFunc = net.minecraft.world.level.levelgen.DensityFunctions.add(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(10),
            net.minecraft.world.level.levelgen.DensityFunctions.constant(5)
        );
        
        byte[] addIr = serializer.serialize(addFunc);
        DensityIRInterpreter addInterp = DensityIRInterpreter.fromBinary(addIr);
        double addResult = addInterp.evaluate(0, 0, 0);
        boolean addPass = Math.abs(addResult - 15.0) < 1e-9;
        LOGGER.info("  add(10, 5) = {}, pass={}", addResult, addPass);
        
        // Test: mul(constant(3), constant(4)) = 12
        DensityFunction mulFunc = net.minecraft.world.level.levelgen.DensityFunctions.mul(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(3),
            net.minecraft.world.level.levelgen.DensityFunctions.constant(4)
        );
        
        byte[] mulIr = serializer.serialize(mulFunc);
        DensityIRInterpreter mulInterp = DensityIRInterpreter.fromBinary(mulIr);
        double mulResult = mulInterp.evaluate(0, 0, 0);
        boolean mulPass = Math.abs(mulResult - 12.0) < 1e-9;
        LOGGER.info("  mul(3, 4) = {}, pass={}", mulResult, mulPass);
        
        // Test: min(constant(7), constant(3)) = 3
        DensityFunction minFunc = net.minecraft.world.level.levelgen.DensityFunctions.min(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(7),
            net.minecraft.world.level.levelgen.DensityFunctions.constant(3)
        );
        
        byte[] minIr = serializer.serialize(minFunc);
        DensityIRInterpreter minInterp = DensityIRInterpreter.fromBinary(minIr);
        double minResult = minInterp.evaluate(0, 0, 0);
        boolean minPass = Math.abs(minResult - 3.0) < 1e-9;
        LOGGER.info("  min(7, 3) = {}, pass={}", minResult, minPass);
        
        // Test: max(constant(7), constant(3)) = 7
        DensityFunction maxFunc = net.minecraft.world.level.levelgen.DensityFunctions.max(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(7),
            net.minecraft.world.level.levelgen.DensityFunctions.constant(3)
        );
        
        byte[] maxIr = serializer.serialize(maxFunc);
        DensityIRInterpreter maxInterp = DensityIRInterpreter.fromBinary(maxIr);
        double maxResult = maxInterp.evaluate(0, 0, 0);
        boolean maxPass = Math.abs(maxResult - 7.0) < 1e-9;
        LOGGER.info("  max(7, 3) = {}, pass={}", maxResult, maxPass);
        
        return addPass && mulPass && minPass && maxPass;
    }
    
    /**
     * Validate Mapped operations (unary transforms)
     */
    public boolean validateMapped() {
        LOGGER.info("Testing Mapped operations...");
        boolean allPass = true;
        var DFs = net.minecraft.world.level.levelgen.DensityFunctions.class;
        
        // abs(-5) = 5
        DensityFunction absFunc = net.minecraft.world.level.levelgen.DensityFunctions.map(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(-5),
            net.minecraft.world.level.levelgen.DensityFunctions.Mapped.Type.ABS
        );
        byte[] absIr = serializer.serialize(absFunc);
        DensityIRInterpreter absInterp = DensityIRInterpreter.fromBinary(absIr);
        double absResult = absInterp.evaluate(0, 0, 0);
        boolean absPass = Math.abs(absResult - 5.0) < 1e-9;
        allPass &= absPass;
        LOGGER.info("  abs(-5) = {}, pass={}", absResult, absPass);
        
        // square(3) = 9
        DensityFunction squareFunc = net.minecraft.world.level.levelgen.DensityFunctions.map(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(3),
            net.minecraft.world.level.levelgen.DensityFunctions.Mapped.Type.SQUARE
        );
        byte[] squareIr = serializer.serialize(squareFunc);
        DensityIRInterpreter squareInterp = DensityIRInterpreter.fromBinary(squareIr);
        double squareResult = squareInterp.evaluate(0, 0, 0);
        boolean squarePass = Math.abs(squareResult - 9.0) < 1e-9;
        allPass &= squarePass;
        LOGGER.info("  square(3) = {}, pass={}", squareResult, squarePass);
        
        // cube(2) = 8
        DensityFunction cubeFunc = net.minecraft.world.level.levelgen.DensityFunctions.map(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(2),
            net.minecraft.world.level.levelgen.DensityFunctions.Mapped.Type.CUBE
        );
        byte[] cubeIr = serializer.serialize(cubeFunc);
        DensityIRInterpreter cubeInterp = DensityIRInterpreter.fromBinary(cubeIr);
        double cubeResult = cubeInterp.evaluate(0, 0, 0);
        boolean cubePass = Math.abs(cubeResult - 8.0) < 1e-9;
        allPass &= cubePass;
        LOGGER.info("  cube(2) = {}, pass={}", cubeResult, cubePass);
        
        // half_negative(-4) = -2
        DensityFunction halfNegFunc = net.minecraft.world.level.levelgen.DensityFunctions.map(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(-4),
            net.minecraft.world.level.levelgen.DensityFunctions.Mapped.Type.HALF_NEGATIVE
        );
        byte[] halfNegIr = serializer.serialize(halfNegFunc);
        DensityIRInterpreter halfNegInterp = DensityIRInterpreter.fromBinary(halfNegIr);
        double halfNegResult = halfNegInterp.evaluate(0, 0, 0);
        boolean halfNegPass = Math.abs(halfNegResult - (-2.0)) < 1e-9;
        allPass &= halfNegPass;
        LOGGER.info("  half_negative(-4) = {}, pass={}", halfNegResult, halfNegPass);
        
        // half_negative(4) = 4 (positive unchanged)
        DensityFunction halfNegPosFunc = net.minecraft.world.level.levelgen.DensityFunctions.map(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(4),
            net.minecraft.world.level.levelgen.DensityFunctions.Mapped.Type.HALF_NEGATIVE
        );
        byte[] halfNegPosIr = serializer.serialize(halfNegPosFunc);
        DensityIRInterpreter halfNegPosInterp = DensityIRInterpreter.fromBinary(halfNegPosIr);
        double halfNegPosResult = halfNegPosInterp.evaluate(0, 0, 0);
        boolean halfNegPosPass = Math.abs(halfNegPosResult - 4.0) < 1e-9;
        allPass &= halfNegPosPass;
        LOGGER.info("  half_negative(4) = {}, pass={}", halfNegPosResult, halfNegPosPass);
        
        // quarter_negative(-8) = -2
        DensityFunction quarterNegFunc = net.minecraft.world.level.levelgen.DensityFunctions.map(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(-8),
            net.minecraft.world.level.levelgen.DensityFunctions.Mapped.Type.QUARTER_NEGATIVE
        );
        byte[] quarterNegIr = serializer.serialize(quarterNegFunc);
        DensityIRInterpreter quarterNegInterp = DensityIRInterpreter.fromBinary(quarterNegIr);
        double quarterNegResult = quarterNegInterp.evaluate(0, 0, 0);
        boolean quarterNegPass = Math.abs(quarterNegResult - (-2.0)) < 1e-9;
        allPass &= quarterNegPass;
        LOGGER.info("  quarter_negative(-8) = {}, pass={}", quarterNegResult, quarterNegPass);
        
        // squeeze(0.5) = v/2 - v^3/24 = 0.25 - 0.125/24 = 0.244791...
        DensityFunction squeezeFunc = net.minecraft.world.level.levelgen.DensityFunctions.map(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(0.5),
            net.minecraft.world.level.levelgen.DensityFunctions.Mapped.Type.SQUEEZE
        );
        byte[] squeezeIr = serializer.serialize(squeezeFunc);
        DensityIRInterpreter squeezeInterp = DensityIRInterpreter.fromBinary(squeezeIr);
        double squeezeResult = squeezeInterp.evaluate(0, 0, 0);
        double expectedSqueeze = 0.5 / 2.0 - 0.5 * 0.5 * 0.5 / 24.0;
        boolean squeezePass = Math.abs(squeezeResult - expectedSqueeze) < 1e-9;
        allPass &= squeezePass;
        LOGGER.info("  squeeze(0.5) = {}, expected={}, pass={}", squeezeResult, expectedSqueeze, squeezePass);
        
        return allPass;
    }
    
    /**
     * Validate Clamp operation
     */
    public boolean validateClamp() {
        LOGGER.info("Testing Clamp operation...");
        boolean allPass = true;
        
        DensityFunction clampFunc = new net.minecraft.world.level.levelgen.DensityFunctions.Clamp(
            net.minecraft.world.level.levelgen.DensityFunctions.yClampedGradient(-64, 320, -10.0, 10.0),
            -1.0, 1.0
        );
        
        byte[] clampIr = serializer.serialize(clampFunc);
        DensityIRInterpreter clampInterp = DensityIRInterpreter.fromBinary(clampIr);
        
        // Test clamping at various Y values
        int[] testYs = {-64, 64, 128, 256, 320};
        double[] expectedClamped = {-1.0, -1.0, 0.0, 1.0, 1.0}; // All should be clamped to [-1,1]
        
        for (int i = 0; i < testYs.length; i++) {
            int y = testYs[i];
            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(0, y, 0);
            double vanilla = clampFunc.compute(ctx);
            double ir = clampInterp.evaluate(0, y, 0);
            double error = Math.abs(vanilla - ir);
            boolean pass = error < 1e-9;
            allPass &= pass;
            LOGGER.info("  y={}: vanilla={}, ir={}, pass={}", y, vanilla, ir, pass);
        }
        
        return allPass;
    }
    
    /**
     * Validate RangeChoice operation
     */
    public boolean validateRangeChoice() {
        LOGGER.info("Testing RangeChoice operation...");
        boolean allPass = true;
        
        // Create: if y in [-0.5, 0.5], return 100, else return -100
        DensityFunction rangeFunc = net.minecraft.world.level.levelgen.DensityFunctions.rangeChoice(
            net.minecraft.world.level.levelgen.DensityFunctions.yClampedGradient(-64, 320, -1.0, 1.0), // input
            -0.5, 0.5, // range
            net.minecraft.world.level.levelgen.DensityFunctions.constant(100), // in range
            net.minecraft.world.level.levelgen.DensityFunctions.constant(-100) // out of range
        );
        
        byte[] rangeIr = serializer.serialize(rangeFunc);
        DensityIRInterpreter rangeInterp = DensityIRInterpreter.fromBinary(rangeIr);
        
        // y=128 gives gradient=0, in range [-0.5,0.5] -> 100
        DensityFunction.SinglePointContext ctx1 = new DensityFunction.SinglePointContext(0, 128, 0);
        double vanilla1 = rangeFunc.compute(ctx1);
        double ir1 = rangeInterp.evaluate(0, 128, 0);
        boolean pass1 = Math.abs(vanilla1 - ir1) < 1e-9;
        allPass &= pass1;
        LOGGER.info("  y=128 (in range): vanilla={}, ir={}, pass={}", vanilla1, ir1, pass1);
        
        // y=-64 gives gradient=-1, out of range -> -100
        DensityFunction.SinglePointContext ctx2 = new DensityFunction.SinglePointContext(0, -64, 0);
        double vanilla2 = rangeFunc.compute(ctx2);
        double ir2 = rangeInterp.evaluate(0, -64, 0);
        boolean pass2 = Math.abs(vanilla2 - ir2) < 1e-9;
        allPass &= pass2;
        LOGGER.info("  y=-64 (out range): vanilla={}, ir={}, pass={}", vanilla2, ir2, pass2);
        
        // y=320 gives gradient=1, out of range -> -100
        DensityFunction.SinglePointContext ctx3 = new DensityFunction.SinglePointContext(0, 320, 0);
        double vanilla3 = rangeFunc.compute(ctx3);
        double ir3 = rangeInterp.evaluate(0, 320, 0);
        boolean pass3 = Math.abs(vanilla3 - ir3) < 1e-9;
        allPass &= pass3;
        LOGGER.info("  y=320 (out range): vanilla={}, ir={}, pass={}", vanilla3, ir3, pass3);
        
        return allPass;
    }
    
    /**
     * Validate Cache/Marker nodes (should just pass through)
     */
    public boolean validateCacheNodes() {
        LOGGER.info("Testing Cache/Marker nodes...");
        boolean allPass = true;
        
        // Interpolated cache
        DensityFunction interpFunc = net.minecraft.world.level.levelgen.DensityFunctions.interpolated(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(123.0)
        );
        byte[] interpIr = serializer.serialize(interpFunc);
        DensityIRInterpreter interpInterp = DensityIRInterpreter.fromBinary(interpIr);
        double interpResult = interpInterp.evaluate(0, 0, 0);
        boolean interpPass = Math.abs(interpResult - 123.0) < 1e-9;
        allPass &= interpPass;
        LOGGER.info("  interpolated(123) = {}, pass={}", interpResult, interpPass);
        
        // FlatCache
        DensityFunction flatFunc = net.minecraft.world.level.levelgen.DensityFunctions.flatCache(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(456.0)
        );
        byte[] flatIr = serializer.serialize(flatFunc);
        DensityIRInterpreter flatInterp = DensityIRInterpreter.fromBinary(flatIr);
        double flatResult = flatInterp.evaluate(0, 0, 0);
        boolean flatPass = Math.abs(flatResult - 456.0) < 1e-9;
        allPass &= flatPass;
        LOGGER.info("  flatCache(456) = {}, pass={}", flatResult, flatPass);
        
        // Cache2D
        DensityFunction cache2dFunc = net.minecraft.world.level.levelgen.DensityFunctions.cache2d(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(789.0)
        );
        byte[] cache2dIr = serializer.serialize(cache2dFunc);
        DensityIRInterpreter cache2dInterp = DensityIRInterpreter.fromBinary(cache2dIr);
        double cache2dResult = cache2dInterp.evaluate(0, 0, 0);
        boolean cache2dPass = Math.abs(cache2dResult - 789.0) < 1e-9;
        allPass &= cache2dPass;
        LOGGER.info("  cache2d(789) = {}, pass={}", cache2dResult, cache2dPass);
        
        // CacheOnce
        DensityFunction cacheOnceFunc = net.minecraft.world.level.levelgen.DensityFunctions.cacheOnce(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(321.0)
        );
        byte[] cacheOnceIr = serializer.serialize(cacheOnceFunc);
        DensityIRInterpreter cacheOnceInterp = DensityIRInterpreter.fromBinary(cacheOnceIr);
        double cacheOnceResult = cacheOnceInterp.evaluate(0, 0, 0);
        boolean cacheOncePass = Math.abs(cacheOnceResult - 321.0) < 1e-9;
        allPass &= cacheOncePass;
        LOGGER.info("  cacheOnce(321) = {}, pass={}", cacheOnceResult, cacheOncePass);
        
        // CacheAllInCell
        DensityFunction cacheAllFunc = net.minecraft.world.level.levelgen.DensityFunctions.cacheAllInCell(
            net.minecraft.world.level.levelgen.DensityFunctions.constant(654.0)
        );
        byte[] cacheAllIr = serializer.serialize(cacheAllFunc);
        DensityIRInterpreter cacheAllInterp = DensityIRInterpreter.fromBinary(cacheAllIr);
        double cacheAllResult = cacheAllInterp.evaluate(0, 0, 0);
        boolean cacheAllPass = Math.abs(cacheAllResult - 654.0) < 1e-9;
        allPass &= cacheAllPass;
        LOGGER.info("  cacheAllInCell(654) = {}, pass={}", cacheAllResult, cacheAllPass);
        
        return allPass;
    }
    
    /**
     * Validate complex nested functions
     */
    public boolean validateNested() {
        LOGGER.info("Testing nested functions...");
        boolean allPass = true;
        
        // Complex: clamp(add(mul(y_gradient, 2), 0.5), -1, 1)
        DensityFunction yGrad = net.minecraft.world.level.levelgen.DensityFunctions.yClampedGradient(-64, 320, -1.0, 1.0);
        DensityFunction mulBy2 = net.minecraft.world.level.levelgen.DensityFunctions.mul(
            yGrad,
            net.minecraft.world.level.levelgen.DensityFunctions.constant(2.0)
        );
        DensityFunction addHalf = net.minecraft.world.level.levelgen.DensityFunctions.add(
            mulBy2,
            net.minecraft.world.level.levelgen.DensityFunctions.constant(0.5)
        );
        DensityFunction clamped = new net.minecraft.world.level.levelgen.DensityFunctions.Clamp(addHalf, -1.0, 1.0);
        
        byte[] nestedIr = serializer.serialize(clamped);
        DensityIRInterpreter nestedInterp = DensityIRInterpreter.fromBinary(nestedIr);
        
        int[] testYs = {-64, 0, 64, 128, 192, 256, 320};
        
        for (int y : testYs) {
            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(0, y, 0);
            double vanilla = clamped.compute(ctx);
            double ir = nestedInterp.evaluate(0, y, 0);
            double error = Math.abs(vanilla - ir);
            boolean pass = error < 1e-9;
            allPass &= pass;
            LOGGER.info("  nested y={}: vanilla={}, ir={}, pass={}", y, vanilla, ir, pass);
        }
        
        return allPass;
    }
    
    /**
     * Validate lerp expansion (used in slide function)
     * lerp(delta, min, max) = delta * (max - min) + min
     */
    public boolean validateLerp() {
        LOGGER.info("Testing lerp expansion (slide pattern)...");
        boolean allPass = true;
        
        // Test: lerp(yClampedGradient, 0.5, constant(2.0))
        // lerp(delta, min, max) = delta * (max - min) + min = delta * (2.0 - 0.5) + 0.5 = delta * 1.5 + 0.5
        DensityFunction delta = net.minecraft.world.level.levelgen.DensityFunctions.yClampedGradient(-64, 320, 0.0, 1.0);
        DensityFunction lerpFunc = net.minecraft.world.level.levelgen.DensityFunctions.lerp(
            delta,
            0.5,
            net.minecraft.world.level.levelgen.DensityFunctions.constant(2.0)
        );
        
        byte[] lerpIr = serializer.serialize(lerpFunc);
        DensityIRInterpreter lerpInterp = DensityIRInterpreter.fromBinary(lerpIr);
        
        LOGGER.info("  lerpFunc type: {}", lerpFunc.getClass().getSimpleName());
        
        int[] testYs = {-64, 0, 64, 128, 192, 256, 320};
        for (int y : testYs) {
            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(0, y, 0);
            double vanilla = lerpFunc.compute(ctx);
            double ir = lerpInterp.evaluate(0, y, 0);
            double error = Math.abs(vanilla - ir);
            boolean pass = error < 1e-9;
            allPass &= pass;
            LOGGER.info("  lerp y={}: vanilla={}, ir={}, pass={}", y, vanilla, ir, pass);
        }
        
        // Test a simplified slide pattern: two nested lerps
        LOGGER.info("  Testing simplified slide (two nested lerps)...");
        DensityFunction input = net.minecraft.world.level.levelgen.DensityFunctions.constant(0.5);
        // First lerp (top part)
        DensityFunction topGrad = net.minecraft.world.level.levelgen.DensityFunctions.yClampedGradient(240, 256, 1.0, 0.0);
        DensityFunction lerp1 = net.minecraft.world.level.levelgen.DensityFunctions.lerp(topGrad, -0.078125, input);
        // Second lerp (bottom part)
        DensityFunction bottomGrad = net.minecraft.world.level.levelgen.DensityFunctions.yClampedGradient(-64, -40, 0.0, 1.0);
        DensityFunction lerp2 = net.minecraft.world.level.levelgen.DensityFunctions.lerp(bottomGrad, 0.1171875, lerp1);
        
        byte[] slideIr = serializer.serialize(lerp2);
        DensityIRInterpreter slideInterp = DensityIRInterpreter.fromBinary(slideIr);
        
        LOGGER.info("  lerp2 (slide) type: {}", lerp2.getClass().getSimpleName());
        
        // Test at critical y values for slide
        int[] slideTestYs = {-64, -56, -48, -40, -32, 0, 128, 240, 256, 320};
        for (int y : slideTestYs) {
            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(0, y, 0);
            double vanilla = lerp2.compute(ctx);
            double ir = slideInterp.evaluate(0, y, 0);
            double error = Math.abs(vanilla - ir);
            boolean pass = error < 1e-9;
            allPass &= pass;
            LOGGER.info("  slide y={}: vanilla={}, ir={}, err={}, pass={}", y, vanilla, ir, String.format("%.2e", error), pass);
        }
        
        return allPass;
    }
    
    /**
     * Validate Noise nodes using real NormalNoise
     * Requires a MinecraftServer instance
     */
    public boolean validateNoiseWithServer(MinecraftServer server) {
        LOGGER.info("Testing Noise with real NormalNoise...");
        boolean allPass = true;
        
        final int IR_SLOT = 0;  // Slot for C++ IR evaluation
        
        try {
            // Get the overworld dimension
            var level = server.getLevel(Level.OVERWORLD);
            if (level == null) {
                LOGGER.warn("  Cannot get overworld, skipping noise test");
                return true;
            }
            
            // Get chunk generator
            ChunkGenerator generator = level.getChunkSource().getGenerator();
            if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
                LOGGER.warn("  Not a NoiseBasedChunkGenerator, skipping noise test");
                return true;
            }
            
            // Get noise settings and router
            var settings = noiseGen.generatorSettings().value();
            NoiseRouter router = settings.noiseRouter();
            
            // Test a simple noise function from the router (temperature uses noise)
            DensityFunction temperatureFunc = router.temperature();
            LOGGER.info("  Testing temperature DensityFunction: {}", temperatureFunc.getClass().getSimpleName());
            
            // Serialize to IR
            byte[] irData = serializer.serialize(temperatureFunc);
            DensityIRInterpreter interp = DensityIRInterpreter.fromBinary(irData);
            LOGGER.info("  Serialized: {} nodes, {} noises", interp.getNodeCount(), interp.getNoiseCount());
            
            // Test noise with real evaluation using C++
            // First, load to C++ with full noise data
            try (Arena arena = Arena.ofConfined()) {
                MemorySegment dataSeg = arena.allocate(irData.length);
                dataSeg.copyFrom(MemorySegment.ofArray(irData));
                
                int loadResult = CrustNative.crust_ir_load(IR_SLOT, dataSeg, irData.length);
                if (loadResult == 0) {
                    LOGGER.warn("  Failed to load IR with noise data to C++");
                    return false;
                }
                
                // Test at multiple points
                int[] testXs = {0, 100, -200, 12345};
                int[] testZs = {0, -50, 300, 7890};
                double maxError = 0;
                int failCount = 0;
                
                for (int tx : testXs) {
                    for (int tz : testZs) {
                        int y = 64;  // mid-height
                        DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(tx, y, tz);
                        double vanilla = temperatureFunc.compute(ctx);
                        double cppIr = CrustNative.crust_ir_evaluate(IR_SLOT, tx, y, tz);
                        double error = Math.abs(vanilla - cppIr);
                        maxError = Math.max(maxError, error);
                        
                        if (error > 1e-6) {
                            failCount++;
                            if (failCount <= 5) {  // Only log first few failures
                                LOGGER.warn("  Noise mismatch at ({},{},{}): vanilla={}, cppIR={}, error={}", 
                                           tx, y, tz, vanilla, cppIr, error);
                            }
                        }
                    }
                }
                
                CrustNative.crust_ir_unload(IR_SLOT);
                
                if (failCount == 0) {
                    LOGGER.info("  Noise test PASSED! Max error: {}", maxError);
                    allPass = true;
                } else {
                    LOGGER.warn("  Noise test: {} failures out of {} tests, max error: {}", 
                               failCount, testXs.length * testZs.length, maxError);
                    allPass = false;
                }
            }
            
        } catch (Exception e) {
            LOGGER.error("  Noise test failed: {}", e.getMessage(), e);
            return false;
        }
        
        return allPass;
    }
    
    /**
     * Validate Spline nodes by creating a synthetic spline
     */
    public boolean validateSpline() {
        LOGGER.info("Testing Spline with synthetic CubicSpline...");
        boolean allPass = true;
        
        try {
            // Create a simple spline: y = x^2 approximation with 3 points
            // Points: (-1, 1), (0, 0), (1, 1) with appropriate derivatives
            
            // We need to access the Spline DensityFunction
            // Since DensityFunctions.Spline is protected, we need Access Transformer
            
            // Create a YGradient as input coordinate (maps -64..320 to -1..1)
            DensityFunction coord = net.minecraft.world.level.levelgen.DensityFunctions.yClampedGradient(-64, 320, -1.0, 1.0);
            
            // Create constant nodes for spline values
            // We'll build: at coord=-1 value=1, at coord=0 value=0, at coord=1 value=1
            // This approximates abs(coord) or coord^2
            
            // For now, test with the Spline builder
            var pointBuilder = net.minecraft.util.CubicSpline.<DensityFunctions.Spline.Point, DensityFunctions.Spline.Coordinate>builder(
                new DensityFunctions.Spline.Coordinate(net.minecraft.core.Holder.direct(coord))
            );
            
            // Add points: location, value, derivative
            pointBuilder.addPoint(-1.0f, 1.0f, 2.0f);  // At -1, value=1, slope=-2
            pointBuilder.addPoint(0.0f, 0.0f, 0.0f);   // At 0, value=0, slope=0
            pointBuilder.addPoint(1.0f, 1.0f, 2.0f);   // At 1, value=1, slope=2
            
            var spline = pointBuilder.build();
            DensityFunction splineFunc = new DensityFunctions.Spline(spline);
            
            // Serialize
            byte[] irData = serializer.serialize(splineFunc);
            DensityIRInterpreter interp = DensityIRInterpreter.fromBinary(irData);
            LOGGER.info("  Serialized spline: {} nodes, {} splines", interp.getNodeCount(), interp.getSplineCount());
            
            // Test at various Y values
            int[] testYs = {-64, 32, 128, 224, 320};  // Maps to coord: -1, -0.5, 0, 0.5, 1
            
            for (int y : testYs) {
                DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(0, y, 0);
                double vanilla = splineFunc.compute(ctx);
                double ir = interp.evaluate(0, y, 0);
                double error = Math.abs(vanilla - ir);
                boolean pass = error < 1e-6;
                allPass &= pass;
                LOGGER.info("  y={}: vanilla={}, ir={}, error={}, pass={}", y, vanilla, ir, error, pass);
            }
            
        } catch (Exception e) {
            LOGGER.error("  Spline test failed: {}", e.getMessage(), e);
            return false;
        }
        
        return allPass;
    }
    
    /**
     * Validate real-world DensityFunction from NoiseRouter
     */
    public boolean validateRealWorldFunctions(MinecraftServer server) {
        LOGGER.info("Testing real-world DensityFunctions from NoiseRouter...");
        boolean allPass = true;
        
        try {
            var level = server.getLevel(Level.OVERWORLD);
            if (level == null) {
                LOGGER.warn("  Cannot get overworld, skipping");
                return true;
            }
            
            ChunkGenerator generator = level.getChunkSource().getGenerator();
            if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
                LOGGER.warn("  Not a NoiseBasedChunkGenerator, skipping");
                return true;
            }
            
            RandomState randomState = level.getChunkSource().randomState();
            NoiseRouter router = randomState.router();
            
            // Test finalDensity function (the main terrain density function)
            DensityFunction finalDensity = router.finalDensity();
            byte[] finalIr = serializer.serialize(finalDensity);
            List<NormalNoise> noiseObjects = serializer.getNoiseObjects();
            List<BlendedNoise> blendedNoiseObjects = serializer.getBlendedNoiseObjects();
            DensityIRInterpreter finalInterp = DensityIRInterpreter.fromBinary(finalIr);
            LOGGER.info("  finalDensity: {} nodes, {} noises, {} blendedNoises, {} splines", 
                finalInterp.getNodeCount(), finalInterp.getNoiseCount(), blendedNoiseObjects.size(), finalInterp.getSplineCount());
            
            // Load to C++ and run end-to-end validation
            try (Arena arena = Arena.ofConfined()) {
                MemorySegment dataSeg = arena.allocate(finalIr.length);
                dataSeg.copyFrom(MemorySegment.ofArray(finalIr));
                
                int loadResult = CrustNative.crust_ir_load(0, dataSeg, finalIr.length);
                if (loadResult == 0) {
                    LOGGER.error("  Failed to load IR to C++");
                    return false;
                }
                
                // Setup Java IR samplers  
                finalInterp.setNoiseSampler((noiseIdx, pos) -> {
                    if (noiseIdx >= 0 && noiseIdx < noiseObjects.size() && noiseObjects.get(noiseIdx) != null) {
                        return noiseObjects.get(noiseIdx).getValue(pos[0], pos[1], pos[2]);
                    }
                    return 0.0;
                });
                finalInterp.setBlendedNoiseSampler((noiseIdx, pos) -> {
                    if (noiseIdx >= 0 && noiseIdx < blendedNoiseObjects.size() && blendedNoiseObjects.get(noiseIdx) != null) {
                        DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext((int)pos[0], (int)pos[1], (int)pos[2]);
                        return blendedNoiseObjects.get(noiseIdx).compute(ctx);
                    }
                    return 0.0;
                });
                
                // End-to-end validation at multiple Y positions
                int testCount = 0;
                int passCountJava = 0;
                int passCountCpp = 0;
                double maxErrorJava = 0;
                double maxErrorCpp = 0;
                List<String> failedPositions = new ArrayList<>();  // Track failed positions
                
                int[] testYs = {-64, -56, -48, -40, -32, -16, 0, 16, 32, 48, 64, 80, 96, 128, 192, 256, 304, 320};
                
                for (int y : testYs) {
                    for (int x : new int[]{0, 16, -16}) {
                        for (int z : new int[]{0, 16, -16}) {
                            testCount++;
                            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(x, y, z);
                            double vanilla = finalDensity.compute(ctx);
                            double javaIr = finalInterp.evaluate(x, y, z);
                            double cppIr = CrustNative.crust_ir_evaluate(0, x, y, z);
                            
                            double errJava = Math.abs(vanilla - javaIr);
                            double errCpp = Math.abs(vanilla - cppIr);
                            maxErrorJava = Math.max(maxErrorJava, errJava);
                            maxErrorCpp = Math.max(maxErrorCpp, errCpp);
                            
                            if (errJava < 1e-6) passCountJava++;
                            if (errCpp < 1e-6) {
                                passCountCpp++;
                            } else if (failedPositions.size() < 10) {
                                failedPositions.add(String.format("(%d,%d,%d): v=%.6f, cpp=%.6f, err=%.6f",
                                    x, y, z, vanilla, cppIr, errCpp));
                            }
                        }
                    }
                }
                
                CrustNative.crust_ir_unload(0);
                
                LOGGER.info("  End-to-end Java IR: {}/{} passed, max error: {}", passCountJava, testCount, maxErrorJava);
                LOGGER.info("  End-to-end C++ IR: {}/{} passed, max error: {}", passCountCpp, testCount, maxErrorCpp);
                
                // Show first few failures
                for (String fail : failedPositions) {
                    LOGGER.warn("    FAIL: {}", fail);
                }
                
                if (passCountCpp < testCount * 0.95) {
                    LOGGER.warn("  Too many mismatches in finalDensity evaluation!");
                    allPass = false;
                }
            }
            
            // === Isolated BlendedNoise Test ===
            // Test BASE_3D_NOISE_OVERWORLD (BlendedNoise) directly to see if C++ BlendedNoise is working
            // Note: blendedNoiseObjects was populated from the finalDensity serialization
            LOGGER.info("  === Isolated BlendedNoise Test ===");
            LOGGER.info("    blendedNoiseObjects.size() = {}", blendedNoiseObjects.size());
            if (!blendedNoiseObjects.isEmpty()) {
                // Get first non-null BlendedNoise
                BlendedNoise bn = null;
                for (BlendedNoise obj : blendedNoiseObjects) {
                    if (obj != null) {
                        bn = obj;
                        break;
                    }
                }
                
                if (bn != null) {
                    LOGGER.info("    Testing BlendedNoise: {}", bn);
                    
                    // Create a new serializer to serialize just the BlendedNoise
                    DensityFunctionSerializer bnSerializer = new DensityFunctionSerializer();
                    byte[] bnIr = bnSerializer.serialize(bn);
                    List<BlendedNoise> bnObjects = bnSerializer.getBlendedNoiseObjects();
                    DensityIRInterpreter bnInterp = DensityIRInterpreter.fromBinary(bnIr);
                    
                    // Setup Java IR with callback
                    bnInterp.setBlendedNoiseSampler((noiseIdx, pos) -> {
                        if (noiseIdx >= 0 && noiseIdx < bnObjects.size() && bnObjects.get(noiseIdx) != null) {
                            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext((int)pos[0], (int)pos[1], (int)pos[2]);
                            return bnObjects.get(noiseIdx).compute(ctx);
                        }
                        return 0.0;
                    });
                    
                    // Load to C++
                    try (Arena arena2 = Arena.ofConfined()) {
                        MemorySegment dataSeg2 = arena2.allocate(bnIr.length);
                        dataSeg2.copyFrom(MemorySegment.ofArray(bnIr));
                        CrustNative.crust_ir_load(0, dataSeg2, bnIr.length);
                        
                        // Test at a few positions
                        int bnPassCpp = 0;
                        int bnTestCount = 0;
                        double bnMaxError = 0;
                        for (int y : new int[]{-64, -32, 0, 32, 64, 128}) {
                            for (int x : new int[]{0, 16}) {
                                for (int z : new int[]{0, 16}) {
                                    bnTestCount++;
                                    DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(x, y, z);
                                    double vanilla = bn.compute(ctx);
                                    double javaIr = bnInterp.evaluate(x, y, z);
                                    double cppIr = CrustNative.crust_ir_evaluate(0, x, y, z);
                                    
                                    double errCpp = Math.abs(vanilla - cppIr);
                                    bnMaxError = Math.max(bnMaxError, errCpp);
                                    if (errCpp < 1e-6) bnPassCpp++;
                                    
                                    // Log first few failures
                                    if (errCpp >= 1e-6 && bnPassCpp < 3) {
                                        LOGGER.warn("    BlendedNoise ({},{},{}): vanilla={}, cppIR={}, err={}",
                                            x, y, z, vanilla, cppIr, errCpp);
                                    }
                                }
                            }
                        }
                        
                        CrustNative.crust_ir_unload(0);
                        LOGGER.info("  BlendedNoise isolated: C++ {}/{} passed, max error: {}", 
                            bnPassCpp, bnTestCount, bnMaxError);
                    }
                }
            }
            
            // === Isolated NormalNoise Test ===
            // Test individual NormalNoise instances to see if any of the 27 noises are broken
            LOGGER.info("  === Isolated NormalNoise Test ===");
            LOGGER.info("    noiseObjects.size() = {}", noiseObjects.size());
            int noiseFailCount = 0;
            for (int ni = 0; ni < noiseObjects.size() && noiseFailCount < 3; ni++) {
                NormalNoise noise = noiseObjects.get(ni);
                if (noise == null) continue;
                
                // Test at y=-56 (the failing Y value)
                double vanillaVal = noise.getValue(0, -56, 0);
                
                // To test C++ noise, we need to create a Noise node and serialize it
                // For now, just verify the noise object exists and can be called
                // The real test happens in the full IR evaluation
            }
            
            LOGGER.info("  Real-world validation complete!");
            
        } catch (Exception e) {
            LOGGER.error("  Real-world test failed: {}", e.getMessage(), e);
            return false;
        }
        
        return allPass;
    }
    
    // ========================================================================
    // C++ IR 三方交叉验证
    // ========================================================================
    
    /**
     * 三方交叉验证：Vanilla DensityFunction ↔ Java IR ↔ C++ IR
     * 只测试不依赖噪声的函数（Constant, YGradient, Arithmetic, Spline 等）
     */
    public boolean validateCppIR() {
        LOGGER.info("Testing C++ IR evaluation (three-way cross validation)...");
        boolean allPass = true;
        
        final int IR_SLOT = 0;
        
        try (Arena arena = Arena.ofConfined()) {
            // Test 1: Constant
            allPass &= testCppConstant(arena, IR_SLOT);
            
            // Test 2: YClampedGradient
            allPass &= testCppYGradient(arena, IR_SLOT);
            
            // Test 3: Arithmetic
            allPass &= testCppArithmetic(arena, IR_SLOT);
            
            // Test 4: Clamp
            allPass &= testCppClamp(arena, IR_SLOT);
            
            // Test 5: Spline (no external references)
            allPass &= testCppSpline(arena, IR_SLOT);
            
            // Test 6: EndIsland (末地岛屿密度函数)
            allPass &= testCppEndIsland(arena, IR_SLOT);
            
        } catch (Exception e) {
            LOGGER.error("  C++ IR test failed: {}", e.getMessage(), e);
            return false;
        } finally {
            // 确保卸载
            CrustNative.crust_ir_unload(IR_SLOT);
        }
        
        LOGGER.info("  C++ IR tests: {}", allPass ? "ALL PASS" : "FAILED");
        return allPass;
    }
    
    private boolean testCppConstant(Arena arena, int slot) {
        LOGGER.info("  [C++] Testing Constant...");
        
        DensityFunction func = DensityFunctions.constant(42.5);
        byte[] irData = serializer.serialize(func);
        
        // Load to C++
        MemorySegment dataSeg = arena.allocate(irData.length);
        dataSeg.copyFrom(MemorySegment.ofArray(irData));
        int loadResult = CrustNative.crust_ir_load(slot, dataSeg, irData.length);
        
        if (loadResult == 0) {
            LOGGER.error("    Failed to load IR to C++");
            return false;
        }
        
        // Java IR
        DensityIRInterpreter javaInterp = DensityIRInterpreter.fromBinary(irData);
        
        // Evaluate
        double vanilla = func.compute(new DensityFunction.SinglePointContext(0, 0, 0));
        double javaIr = javaInterp.evaluate(0, 0, 0);
        double cppIr = CrustNative.crust_ir_evaluate(slot, 0, 0, 0);
        
        boolean pass = Math.abs(vanilla - 42.5) < 1e-9 && 
                       Math.abs(javaIr - 42.5) < 1e-9 && 
                       Math.abs(cppIr - 42.5) < 1e-9;
        
        LOGGER.info("    Constant: vanilla={}, javaIR={}, cppIR={}, pass={}", 
                    vanilla, javaIr, cppIr, pass);
        return pass;
    }
    
    private boolean testCppYGradient(Arena arena, int slot) {
        LOGGER.info("  [C++] Testing YClampedGradient...");
        
        DensityFunction func = DensityFunctions.yClampedGradient(-64, 320, -1.0, 1.0);
        byte[] irData = serializer.serialize(func);
        
        // Load to C++
        MemorySegment dataSeg = arena.allocate(irData.length);
        dataSeg.copyFrom(MemorySegment.ofArray(irData));
        CrustNative.crust_ir_load(slot, dataSeg, irData.length);
        
        // Java IR
        DensityIRInterpreter javaInterp = DensityIRInterpreter.fromBinary(irData);
        
        boolean allPass = true;
        int[] testYs = {-64, 0, 128, 320};
        
        for (int y : testYs) {
            double vanilla = func.compute(new DensityFunction.SinglePointContext(0, y, 0));
            double javaIr = javaInterp.evaluate(0, y, 0);
            double cppIr = CrustNative.crust_ir_evaluate(slot, 0, y, 0);
            
            double err1 = Math.abs(vanilla - javaIr);
            double err2 = Math.abs(vanilla - cppIr);
            boolean pass = err1 < 1e-9 && err2 < 1e-9;
            allPass &= pass;
            
            LOGGER.info("    y={}: vanilla={}, javaIR={}, cppIR={}, pass={}", 
                        y, vanilla, javaIr, cppIr, pass);
        }
        
        return allPass;
    }
    
    private boolean testCppArithmetic(Arena arena, int slot) {
        LOGGER.info("  [C++] Testing Arithmetic...");
        boolean allPass = true;
        
        // Test: add(10, 5) = 15
        DensityFunction addFunc = DensityFunctions.add(
            DensityFunctions.constant(10), DensityFunctions.constant(5));
        byte[] addIr = serializer.serialize(addFunc);
        
        MemorySegment addSeg = arena.allocate(addIr.length);
        addSeg.copyFrom(MemorySegment.ofArray(addIr));
        CrustNative.crust_ir_load(slot, addSeg, addIr.length);
        
        DensityIRInterpreter addInterp = DensityIRInterpreter.fromBinary(addIr);
        double addCpp = CrustNative.crust_ir_evaluate(slot, 0, 0, 0);
        double addJava = addInterp.evaluate(0, 0, 0);
        
        boolean addPass = Math.abs(addCpp - 15.0) < 1e-9 && Math.abs(addJava - 15.0) < 1e-9;
        allPass &= addPass;
        LOGGER.info("    add(10,5): javaIR={}, cppIR={}, pass={}", addJava, addCpp, addPass);
        
        // Test: mul(3, 4) = 12
        DensityFunction mulFunc = DensityFunctions.mul(
            DensityFunctions.constant(3), DensityFunctions.constant(4));
        byte[] mulIr = serializer.serialize(mulFunc);
        
        MemorySegment mulSeg = arena.allocate(mulIr.length);
        mulSeg.copyFrom(MemorySegment.ofArray(mulIr));
        CrustNative.crust_ir_load(slot, mulSeg, mulIr.length);
        
        DensityIRInterpreter mulInterp = DensityIRInterpreter.fromBinary(mulIr);
        double mulCpp = CrustNative.crust_ir_evaluate(slot, 0, 0, 0);
        double mulJava = mulInterp.evaluate(0, 0, 0);
        
        boolean mulPass = Math.abs(mulCpp - 12.0) < 1e-9 && Math.abs(mulJava - 12.0) < 1e-9;
        allPass &= mulPass;
        LOGGER.info("    mul(3,4): javaIR={}, cppIR={}, pass={}", mulJava, mulCpp, mulPass);
        
        return allPass;
    }
    
    private boolean testCppClamp(Arena arena, int slot) {
        LOGGER.info("  [C++] Testing Clamp...");
        
        // clamp(yGradient, -0.5, 0.5)
        DensityFunction inner = DensityFunctions.yClampedGradient(-64, 320, -1.0, 1.0);
        DensityFunction func = new DensityFunctions.Clamp(inner, -0.5, 0.5);
        byte[] irData = serializer.serialize(func);
        
        MemorySegment dataSeg = arena.allocate(irData.length);
        dataSeg.copyFrom(MemorySegment.ofArray(irData));
        CrustNative.crust_ir_load(slot, dataSeg, irData.length);
        
        DensityIRInterpreter javaInterp = DensityIRInterpreter.fromBinary(irData);
        
        boolean allPass = true;
        int[] testYs = {-64, 0, 128, 256, 320};
        
        for (int y : testYs) {
            double vanilla = func.compute(new DensityFunction.SinglePointContext(0, y, 0));
            double javaIr = javaInterp.evaluate(0, y, 0);
            double cppIr = CrustNative.crust_ir_evaluate(slot, 0, y, 0);
            
            boolean pass = Math.abs(vanilla - javaIr) < 1e-9 && Math.abs(vanilla - cppIr) < 1e-9;
            allPass &= pass;
            
            if (!pass) {
                LOGGER.warn("    y={}: vanilla={}, javaIR={}, cppIR={}", y, vanilla, javaIr, cppIr);
            }
        }
        
        LOGGER.info("    Clamp test: {}", allPass ? "PASS" : "FAIL");
        return allPass;
    }
    
    private boolean testCppSpline(Arena arena, int slot) {
        LOGGER.info("  [C++] Testing Spline (simple)...");
        
        // 创建简单的样条：基于 Y 坐标
        DensityFunction yFunc = DensityFunctions.yClampedGradient(-64, 320, -1.0, 1.0);
        
        // 使用 Holder.Direct 包装函数
        net.minecraft.core.Holder<DensityFunction> holder = new net.minecraft.core.Holder.Direct<>(yFunc);
        DensityFunctions.Spline.Coordinate coord = new DensityFunctions.Spline.Coordinate(holder);
        
        // 简单的线性样条：-1 -> 0, 0 -> 0.5, 1 -> 1
        var spline = net.minecraft.util.CubicSpline.<DensityFunctions.Spline.Point, DensityFunctions.Spline.Coordinate>builder(coord)
            .addPoint(-1.0f, 0.0f)
            .addPoint(0.0f, 0.5f)
            .addPoint(1.0f, 1.0f)
            .build();
        
        DensityFunction func = new DensityFunctions.Spline(spline);
        
        byte[] irData = serializer.serialize(func);
        
        MemorySegment dataSeg = arena.allocate(irData.length);
        dataSeg.copyFrom(MemorySegment.ofArray(irData));
        CrustNative.crust_ir_load(slot, dataSeg, irData.length);
        
        DensityIRInterpreter javaInterp = DensityIRInterpreter.fromBinary(irData);
        
        boolean allPass = true;
        int[] testYs = {-64, 0, 128, 256, 320};
        
        for (int y : testYs) {
            double vanilla = func.compute(new DensityFunction.SinglePointContext(0, y, 0));
            double javaIr = javaInterp.evaluate(0, y, 0);
            double cppIr = CrustNative.crust_ir_evaluate(slot, 0, y, 0);
            
            double err1 = Math.abs(vanilla - javaIr);
            double err2 = Math.abs(vanilla - cppIr);
            boolean pass = err1 < 1e-6 && err2 < 1e-6;  // 允许更大误差因为 spline 插值
            allPass &= pass;
            
            if (!pass) {
                LOGGER.warn("    y={}: vanilla={}, javaIR={}, cppIR={}, errJava={}, errCpp={}",
                            y, vanilla, javaIr, cppIr, err1, err2);
            }
        }
        
        LOGGER.info("    Spline test: {}", allPass ? "PASS" : "FAIL");
        return allPass;
    }
    
    /**
     * Test EndIslandDensityFunction - End dimension island generation
     * 验证: Vanilla ↔ C++ IR (Java IR 的 EndIsland 是简化版，不参与验证)
     */
    private boolean testCppEndIsland(Arena arena, int slot) {
        LOGGER.info("  [C++] Testing EndIsland (末地岛屿)...");
        
        // 创建 EndIslandDensityFunction (使用固定的 seed)
        DensityFunction func = DensityFunctions.endIslands(12345L);
        
        byte[] irData = serializer.serialize(func);
        
        MemorySegment dataSeg = arena.allocate(irData.length);
        dataSeg.copyFrom(MemorySegment.ofArray(irData));
        int loadResult = CrustNative.crust_ir_load(slot, dataSeg, irData.length);
        
        if (loadResult == 0) {
            LOGGER.error("    Failed to load EndIsland IR to C++");
            return false;
        }
        
        // 只用于获取节点数量，不用于评估
        DensityIRInterpreter irInfo = DensityIRInterpreter.fromBinary(irData);
        LOGGER.info("    Serialized: {} nodes, IR size = {} bytes", irInfo.getNodeCount(), irData.length);
        
        boolean allPass = true;
        int failCount = 0;
        double maxError = 0;
        
        // 测试多个坐标点 (EndIsland 只使用 X 和 Z 坐标)
        int[][] testCoords = {
            {0, 64, 0},        // 原点附近
            {100, 64, 100},    // 正向偏移
            {-200, 64, -200},  // 负向偏移
            {1000, 64, 1000},  // 远离中心（可能有岛屿）
            {500, 64, 600},    // 其他位置
            {0, 64, 1024},     // X=0, Z远离
            {1024, 64, 0},     // Z=0, X远离
        };
        
        for (int[] coord : testCoords) {
            int x = coord[0], y = coord[1], z = coord[2];
            
            double vanilla = func.compute(new DensityFunction.SinglePointContext(x, y, z));
            // Note: Java IR EndIsland returns 0.0 (simplified), so we only check C++ vs Vanilla
            // double javaIr = javaInterp.evaluate(x, y, z);
            double cppIr = CrustNative.crust_ir_evaluate(slot, x, y, z);
            
            double errCpp = Math.abs(vanilla - cppIr);
            maxError = Math.max(maxError, errCpp);
            
            // 只验证 C++ 与 Vanilla 的一致性（Java IR 的 EndIsland 是简化版）
            boolean pass = errCpp < 1e-9;
            allPass &= pass;
            
            if (!pass) {
                failCount++;
                if (failCount <= 5) {
                    LOGGER.warn("    Mismatch at ({},{},{}): vanilla={}, cppIR={}, errCpp={}",
                                x, y, z, vanilla, cppIr, errCpp);
                }
            }
        }
        
        if (allPass) {
            LOGGER.info("    EndIsland test: PASS (max error: {})", maxError);
        } else {
            LOGGER.warn("    EndIsland test: FAIL ({} failures, max error: {})", failCount, maxError);
        }
        
        return allPass;
    }

    /**
     * 递归查找 slideResult 结构中的 sloped_cheese (RangeChoice 的 input)
     * slideResult 结构: lerp(grad2, value2, lerp(grad1, value1, rangeChoice(sloped_cheese, ...)))
     */
    private DensityFunction findSlopedCheese(DensityFunction func) {
        // 解包 HolderHolder
        while (func instanceof DensityFunctions.HolderHolder hh) {
            func = hh.function().value();
        }
        
        // 如果是 RangeChoice，返回其 input
        if (func instanceof DensityFunctions.RangeChoice rc) {
            return rc.input();
        }
        
        // 如果是 TwoArgumentSimpleFunction (ADD/MUL)，递归搜索两个参数
        if (func instanceof DensityFunctions.TwoArgumentSimpleFunction taf) {
            DensityFunction found = findSlopedCheese(taf.argument1());
            if (found != null) return found;
            return findSlopedCheese(taf.argument2());
        }
        
        // 如果是 Clamp，递归搜索 input
        if (func instanceof DensityFunctions.Clamp c) {
            return findSlopedCheese(c.input());
        }
        
        // 如果是其他包装类型，尝试获取 wrapped/input
        try {
            var method = func.getClass().getMethod("input");
            DensityFunction inner = (DensityFunction) method.invoke(func);
            return findSlopedCheese(inner);
        } catch (Exception e1) {
            try {
                var method = func.getClass().getMethod("wrapped");
                DensityFunction inner = (DensityFunction) method.invoke(func);
                return findSlopedCheese(inner);
            } catch (Exception e2) {
                // 无法进一步解包
            }
        }
        
        return null;
    }

    /**
     * 递归查找 DensityFunction 结构中的第一个 RangeChoice
     */
    private DensityFunction findRangeChoice(DensityFunction func) {
        // 解包 HolderHolder
        while (func instanceof DensityFunctions.HolderHolder hh) {
            func = hh.function().value();
        }
        
        // 如果是 RangeChoice，返回它
        if (func instanceof DensityFunctions.RangeChoice) {
            return func;
        }
        
        // 如果是 TwoArgumentSimpleFunction (ADD/MUL)，递归搜索两个参数
        if (func instanceof DensityFunctions.TwoArgumentSimpleFunction taf) {
            DensityFunction found = findRangeChoice(taf.argument1());
            if (found != null) return found;
            return findRangeChoice(taf.argument2());
        }
        
        // 如果是 Clamp，递归搜索 input
        if (func instanceof DensityFunctions.Clamp c) {
            return findRangeChoice(c.input());
        }
        
        // 如果是其他包装类型，尝试获取 wrapped/input
        try {
            var method = func.getClass().getMethod("input");
            DensityFunction inner = (DensityFunction) method.invoke(func);
            return findRangeChoice(inner);
        } catch (Exception e1) {
            try {
                var method = func.getClass().getMethod("wrapped");
                DensityFunction inner = (DensityFunction) method.invoke(func);
                return findRangeChoice(inner);
            } catch (Exception e2) {
                // 无法进一步解包
            }
        }
        
        return null;
    }

    // ========== Comprehensive NoiseRouter Validation (from CppIRValidator) ==========
    
    /**
     * Validate all NoiseRouter density functions with comprehensive coordinate sampling.
     * This is a more thorough test than validateRealWorldFunctions().
     */
    public List<TestResult> validateNoiseRouterComprehensive(MinecraftServer server) {
        comprehensiveResults.clear();
        
        // Get NoiseRouter from overworld
        var level = server.getLevel(Level.OVERWORLD);
        if (level == null) {
            LOGGER.error("Cannot get overworld level");
            return comprehensiveResults;
        }
        
        ChunkGenerator generator = level.getChunkSource().getGenerator();
        if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
            LOGGER.error("Not a NoiseBasedChunkGenerator");
            return comprehensiveResults;
        }
        
        // Get RandomState for noise resolution
        long seed = level.getSeed();
        RandomState randomState = level.getChunkSource().randomState();
        NoiseRouter router = randomState.router();
        
        LOGGER.info("========== Comprehensive NoiseRouter Validation ==========");
        LOGGER.info("Seed: {}, Samples per function: {}", seed, SAMPLES_PER_FUNCTION);
        
        // Test each NoiseRouter field
        validateFunctionComprehensive("barrierNoise", router.barrierNoise());
        validateFunctionComprehensive("fluidLevelFloodednessNoise", router.fluidLevelFloodednessNoise());
        validateFunctionComprehensive("fluidLevelSpreadNoise", router.fluidLevelSpreadNoise());
        validateFunctionComprehensive("lavaNoise", router.lavaNoise());
        validateFunctionComprehensive("temperature", router.temperature());
        validateFunctionComprehensive("vegetation", router.vegetation());
        validateFunctionComprehensive("continents", router.continents());
        validateFunctionComprehensive("erosion", router.erosion());
        validateFunctionComprehensive("depth", router.depth());
        validateFunctionComprehensive("ridges", router.ridges());
        // MC 1.21.11: initialDensityWithoutJaggedness -> preliminarySurfaceLevel
        validateFunctionComprehensive("preliminarySurfaceLevel", router.preliminarySurfaceLevel());
        validateFunctionComprehensive("finalDensity", router.finalDensity());
        validateFunctionComprehensive("veinToggle", router.veinToggle());
        validateFunctionComprehensive("veinRidged", router.veinRidged());
        validateFunctionComprehensive("veinGap", router.veinGap());
        
        // Print summary
        printComprehensiveSummary();
        
        return comprehensiveResults;
    }
    
    /**
     * Validate a single density function with comprehensive coordinate coverage
     */
    private void validateFunctionComprehensive(String name, DensityFunction func) {
        LOGGER.info("Testing: {}", name);
        
        try {
            // Serialize to IR binary
            byte[] irData = serializer.serialize(func);
            LOGGER.info("  Serialized: {} bytes", irData.length);
            
            // Test at various coordinates
            TestStats stats = testWithComprehensiveCoordinates(name, func, irData);
            
            TestResult result = new TestResult(name, stats.total, stats.passed, 
                                               stats.maxError, stats.avgError);
            comprehensiveResults.add(result);
            
            if (result.passed) {
                LOGGER.info("  ✓ PASSED: {} samples, maxErr={}", stats.total, stats.maxError);
            } else {
                LOGGER.warn("  ✗ FAILED: {}/{} passed, maxErr={}, avgErr={}", 
                           stats.passed, stats.total, stats.maxError, stats.avgError);
            }
        } catch (Exception e) {
            LOGGER.error("  ✗ ERROR: {}", e.getMessage());
            comprehensiveResults.add(new TestResult(name, 0, 0, Double.MAX_VALUE, Double.MAX_VALUE));
        }
    }
    
    /**
     * Test function with comprehensive coordinate patterns (5 patterns)
     */
    private TestStats testWithComprehensiveCoordinates(String name, DensityFunction func, byte[] irData) {
        TestStats stats = new TestStats();
        
        try (Arena arena = Arena.ofConfined()) {
            // Copy IR data to native memory
            MemorySegment irSegment = arena.allocate(irData.length);
            irSegment.copyFrom(MemorySegment.ofArray(irData));
            
            // Load IR into test slot
            int loadResult = CrustNative.crust_ir_load(COMPREHENSIVE_TEST_SLOT, irSegment, irData.length);
            if (loadResult != 1) {
                LOGGER.error("  Failed to load IR into slot {}", COMPREHENSIVE_TEST_SLOT);
                return stats;
            }
            
            Random rand = new Random(42);  // Deterministic seed for reproducibility
            
            // Pattern 1: Random samples across full range (40% of total samples)
            for (int i = 0; i < SAMPLES_PER_FUNCTION * 0.4; i++) {
                int x = rand.nextInt(16384) - 8192;  // -8192 to 8191
                int y = rand.nextInt(384) - 64;       // -64 to 319
                int z = rand.nextInt(16384) - 8192;
                testSinglePointComprehensive(func, COMPREHENSIVE_TEST_SLOT, x, y, z, stats);
            }
            
            // Pattern 2: Y-axis sweep at various XZ (important for terrain)
            int[][] xzPositions = {{0, 0}, {100, 100}, {-100, -100}, {1000, 1000}, {-5000, 3000}};
            for (int[] xz : xzPositions) {
                for (int y = -64; y <= 320; y += 4) {
                    testSinglePointComprehensive(func, COMPREHENSIVE_TEST_SLOT, xz[0], y, xz[1], stats);
                }
            }
            
            // Pattern 3: Chunk boundaries (every 16 blocks)
            for (int cx = -10; cx <= 10; cx++) {
                for (int cz = -10; cz <= 10; cz++) {
                    int x = cx * 16;
                    int z = cz * 16;
                    testSinglePointComprehensive(func, COMPREHENSIVE_TEST_SLOT, x, 64, z, stats);
                    testSinglePointComprehensive(func, COMPREHENSIVE_TEST_SLOT, x, 0, z, stats);
                }
            }
            
            // Pattern 4: Origin area dense sampling
            for (int x = -32; x <= 32; x += 2) {
                for (int z = -32; z <= 32; z += 2) {
                    testSinglePointComprehensive(func, COMPREHENSIVE_TEST_SLOT, x, 64, z, stats);
                }
            }
            
            // Pattern 5: Extreme coordinates
            int[] extremes = {-30000000, -1000000, -10000, 10000, 1000000, 30000000};
            for (int ext : extremes) {
                testSinglePointComprehensive(func, COMPREHENSIVE_TEST_SLOT, ext, 64, 0, stats);
                testSinglePointComprehensive(func, COMPREHENSIVE_TEST_SLOT, 0, 64, ext, stats);
            }
            
            // Unload from slot
            CrustNative.crust_ir_unload(COMPREHENSIVE_TEST_SLOT);
        }
        
        if (stats.total > 0) {
            stats.avgError = stats.sumError / stats.total;
        }
        
        return stats;
    }
    
    /**
     * Test a single coordinate point (comprehensive version)
     */
    private void testSinglePointComprehensive(DensityFunction func, int slot, 
                                               int x, int y, int z, TestStats stats) {
        try {
            // Evaluate with vanilla Java
            DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(x, y, z);
            double javaResult = func.compute(ctx);
            
            // Evaluate with C++ IR using slot
            double cppResult = CrustNative.crust_ir_evaluate(slot, x, y, z);
            
            // Compare
            double error = Math.abs(javaResult - cppResult);
            stats.total++;
            stats.sumError += error;
            stats.maxError = Math.max(stats.maxError, error);
            
            if (error <= ERROR_THRESHOLD) {
                stats.passed++;
            } else if (stats.total - stats.passed <= 10 || error > 1.0) {
                // Log first few failures or large errors
                LOGGER.debug("  Mismatch at ({},{},{}): java={}, cpp={}, err={}", 
                            x, y, z, javaResult, cppResult, error);
            }
        } catch (Exception e) {
            LOGGER.debug("  Error at ({},{},{}): {}", x, y, z, e.getMessage());
        }
    }
    
    /**
     * Print comprehensive test summary
     */
    private void printComprehensiveSummary() {
        LOGGER.info("========== Comprehensive Test Summary ==========");
        
        int totalFunctions = comprehensiveResults.size();
        int passedFunctions = 0;
        int totalSamples = 0;
        int passedSamples = 0;
        
        for (TestResult r : comprehensiveResults) {
            if (r.passed) passedFunctions++;
            totalSamples += r.totalSamples;
            passedSamples += r.passedSamples;
        }
        
        LOGGER.info("Functions: {}/{} passed", passedFunctions, totalFunctions);
        LOGGER.info("Samples: {}/{} passed ({:.2f}%)", passedSamples, totalSamples, 
                   100.0 * passedSamples / Math.max(1, totalSamples));
        
        // List failed functions
        for (TestResult r : comprehensiveResults) {
            if (!r.passed) {
                LOGGER.warn("  FAILED: {} (maxErr={})", r.name, r.maxError);
            }
        }
    }
    
    /**
     * Get comprehensive test results
     */
    public List<TestResult> getComprehensiveResults() {
        return comprehensiveResults;
    }
    
    /**
     * Check if all comprehensive tests passed
     */
    public boolean allComprehensivePassed() {
        return comprehensiveResults.stream().allMatch(r -> r.passed);
    }

    /**
     * Run all validation tests
     */
    public boolean runAllTests() {
        LOGGER.info("========== DensityIR Validation Tests ==========");
        
        boolean allPass = true;
        
        allPass &= validateConstant();
        allPass &= validateYGradient();
        allPass &= validateArithmetic();
        allPass &= validateMapped();
        allPass &= validateClamp();
        allPass &= validateRangeChoice();
        allPass &= validateCacheNodes();
        allPass &= validateNested();
        allPass &= validateLerp();
        allPass &= validateSpline();
        
        LOGGER.info("========== C++ IR Cross Validation ==========");
        allPass &= validateCppIR();
        
        LOGGER.info("========== Overall Result: {} ==========", allPass ? "PASS" : "FAIL");
        return allPass;
    }
    
    /**
     * Run full validation including server-dependent tests
     */
    public boolean runAllTestsWithServer(MinecraftServer server) {
        boolean allPass = runAllTests();
        
        LOGGER.info("========== Server-Dependent Tests ==========");
        allPass &= validateNoiseWithServer(server);
        allPass &= validateRealWorldFunctions(server);
        
        LOGGER.info("========== PerlinSimplexNoise Validation ==========");
        allPass &= validatePerlinSimplexNoise(server);
        
        LOGGER.info("========== Comprehensive NoiseRouter Tests ==========");
        validateNoiseRouterComprehensive(server);
        allPass &= allComprehensivePassed();
        
        LOGGER.info("========== Final Result: {} ==========", allPass ? "PASS" : "FAIL");
        return allPass;
    }
    
    // ========================================================================
    // PerlinSimplexNoise 验证 (装饰阶段噪声)
    // ========================================================================
    
    /**
     * 验证 PerlinSimplexNoise 的 C++ 实现与 Java 原版一致
     * 用于植被/温度等装饰阶段噪声
     */
    public boolean validatePerlinSimplexNoise(MinecraftServer server) {
        LOGGER.info("Testing PerlinSimplexNoise (decoration phase noise)...");
        
        try {
            // 获取 RandomState 以创建 PerlinSimplexNoise
            // MC 1.21.11: ResourceLocation -> Identifier
            var overworldKey = ResourceKey.create(Registries.DIMENSION, Identifier.withDefaultNamespace("overworld"));
            var level = server.getLevel(overworldKey);
            if (level == null) {
                LOGGER.warn("  Overworld not found, skipping PerlinSimplexNoise test");
                return true;
            }
            
            // 使用固定种子创建测试用的 PerlinSimplexNoise
            net.minecraft.util.RandomSource rng = 
                new net.minecraft.world.level.levelgen.XoroshiroRandomSource(12345L);
            
            // 测试不同八度配置的 PerlinSimplexNoise
            int[][] octaveConfigs = {
                {0},           // 单八度
                {0, 1},        // 两个连续八度
                {-2, -1, 0},   // 三个负八度
                {-4, -3, -2, -1, 0, 1}  // 六个八度 (典型的植被噪声)
            };
            
            boolean allPass = true;
            
            for (int[] octaves : octaveConfigs) {
                allPass &= testPerlinSimplexNoiseConfig(rng.fork(), octaves);
            }
            
            return allPass;
            
        } catch (Exception e) {
            LOGGER.error("  PerlinSimplexNoise test failed: {}", e.getMessage(), e);
            return false;
        }
    }
    
    /**
     * 测试特定八度配置的 PerlinSimplexNoise
     */
    private boolean testPerlinSimplexNoiseConfig(net.minecraft.util.RandomSource rng, int[] octaves) {
        String configName = "octaves=" + java.util.Arrays.toString(octaves);
        LOGGER.info("  Testing PerlinSimplexNoise with {}", configName);
        
        try {
            // 创建 Java 原版 PerlinSimplexNoise
            it.unimi.dsi.fastutil.doubles.DoubleList amplitudes = 
                it.unimi.dsi.fastutil.doubles.DoubleArrayList.wrap(new double[octaves.length]);
            for (int i = 0; i < octaves.length; i++) {
                amplitudes.set(i, 1.0);  // 所有振幅设为 1.0
            }
            
            PerlinSimplexNoise vanillaNoise = new PerlinSimplexNoise(rng, 
                it.unimi.dsi.fastutil.ints.IntArrayList.wrap(octaves));
            
            // 使用序列化器序列化到 IR
            DensityFunctionSerializer testSerializer = new DensityFunctionSerializer();
            int noiseIdx = testSerializer.addPerlinSimplexNoise(vanillaNoise);
            
            // 构建包含此噪声的 IR (使用 Constant 作为占位根节点)
            // 使用 serializePreservingPerlinSimplex 以保留预添加的噪声数据
            byte[] irData = testSerializer.serializePreservingPerlinSimplex(DensityFunctions.constant(0.0));
            
            // 加载到 C++ 槽位
            final int SLOT = 14;  // 使用专用槽位
            
            try (Arena arena = Arena.ofConfined()) {
                MemorySegment dataSeg = arena.allocate(irData.length);
                dataSeg.copyFrom(MemorySegment.ofArray(irData));
                
                int loadResult = CrustNative.crust_ir_load(SLOT, dataSeg, irData.length);
                if (loadResult == 0) {
                    LOGGER.error("    Failed to load IR");
                    return false;
                }
                
                // 验证 C++ 端正确加载了 PerlinSimplexNoise
                int cppNoiseCount = CrustNative.crust_ir_get_perlin_simplex_count(SLOT);
                if (cppNoiseCount != 1) {
                    LOGGER.error("    C++ perlinSimplexCount mismatch: expected 1, got {}", cppNoiseCount);
                    CrustNative.crust_ir_unload(SLOT);
                    return false;
                }
                
                // 测试多个坐标点
                int testCount = 0;
                int passCount = 0;
                double maxError = 0.0;
                double sumError = 0.0;
                
                // 测试范围：-1000 到 1000，覆盖各种位置
                double[] testCoords = {
                    0, 0,
                    1, 1,
                    -1, -1,
                    100, 100,
                    -100, 200,
                    0.5, 0.5,
                    -0.5, 0.25,
                    1000, -1000,
                    0.001, 0.001,
                    123.456, 789.012
                };
                
                for (int i = 0; i < testCoords.length; i += 2) {
                    double x = testCoords[i];
                    double y = testCoords[i + 1];
                    
                    // 测试两种模式: useNoiseOffsets = true/false
                    for (int useOffsets = 0; useOffsets <= 1; useOffsets++) {
                        testCount++;
                        
                        double vanillaValue = vanillaNoise.getValue(x, y, useOffsets == 1);
                        double cppValue = CrustNative.crust_ir_evaluate_perlin_simplex(
                            SLOT, noiseIdx, x, y, useOffsets);
                        
                        double error = Math.abs(vanillaValue - cppValue);
                        maxError = Math.max(maxError, error);
                        sumError += error;
                        
                        if (error < 1e-10) {
                            passCount++;
                        } else {
                            // 记录第一个失败
                            if (passCount == testCount - 1) {
                                LOGGER.warn("    First mismatch at ({}, {}) offsets={}: vanilla={}, cpp={}, err={}",
                                    x, y, useOffsets == 1, vanillaValue, cppValue, error);
                            }
                        }
                    }
                }
                
                CrustNative.crust_ir_unload(SLOT);
                
                double avgError = sumError / testCount;
                boolean passed = passCount == testCount;
                
                LOGGER.info("    {}: {}/{} passed, maxError={}, avgError={}",
                    configName, passCount, testCount, maxError, avgError);
                
                return passed;
            }
            
        } catch (Exception e) {
            LOGGER.error("    Test failed: {}", e.getMessage(), e);
            return false;
        }
    }
    
    // ============================================================================
    // Beardifier 分离测试 - 验证 GPU+CPU 混合可行性
    // ============================================================================
    
    /**
     * 测试结果记录
     */
    public static class BeardifierTestResult {
        public final ChunkPos chunkPos;
        public final int totalPoints;
        public final int pointsWithBeardifier;  // beardifier != 0 的点数
        public final int passedPoints;
        public final double maxBeardifierValue;
        public final double maxError;
        public final boolean passed;
        
        public BeardifierTestResult(ChunkPos pos, int total, int withBeard, int passed, 
                                   double maxBeard, double maxErr) {
            this.chunkPos = pos;
            this.totalPoints = total;
            this.pointsWithBeardifier = withBeard;
            this.passedPoints = passed;
            this.maxBeardifierValue = maxBeard;
            this.maxError = maxErr;
            this.passed = (passedPoints == total) && (pointsWithBeardifier > 0);
        }
    }
    
    /**
     * 验证 Beardifier 可以与纯噪声分离计算
     * 
     * 核心验证：pure + beardifier == combined
     * 
     * @param level ServerLevel 实例
     * @return 测试结果
     */
    public BeardifierTestResult validateBeardifierSeparation(ServerLevel level) {
        LOGGER.info("=== Beardifier Separation Test ===");
        LOGGER.info("  Goal: Verify GPU can compute pure noise, CPU adds Beardifier");
        
        // 获取噪声路由器
        RandomState randomState = level.getChunkSource().randomState();
        NoiseRouter router = randomState.router();
        StructureManager structureManager = level.structureManager();
        
        // 获取纯 finalDensity（BeardifierMarker 返回 0）
        DensityFunction pureFinalDensity = router.finalDensity();
        
        // 搜索有结构的 chunk
        ChunkPos testChunk = findChunkWithStructures(level, structureManager);
        LOGGER.info("  Testing chunk: {}", testChunk);
        
        // 创建该 chunk 的 Beardifier
        Beardifier beardifier = Beardifier.forStructuresInChunk(structureManager, testChunk);
        
        // 创建组合函数
        DensityFunction combined = DensityFunctions.add(pureFinalDensity, beardifier);
        
        // 测试统计
        int totalPoints = 0;
        int passedPoints = 0;
        int pointsWithBeardifier = 0;
        double maxError = 0.0;
        double maxBeardifierValue = 0.0;
        
        int minX = testChunk.getMinBlockX();
        int minZ = testChunk.getMinBlockZ();
        
        // 遍历测试点
        for (int y = -64; y < 320; y += 4) {
            for (int dx = 0; dx < 16; dx += 2) {
                for (int dz = 0; dz < 16; dz += 2) {
                    int x = minX + dx;
                    int z = minZ + dz;
                    totalPoints++;
                    
                    var ctx = new DensityFunction.SinglePointContext(x, y, z);
                    
                    // 分开计算
                    double pure = pureFinalDensity.compute(ctx);
                    double beard = beardifier.compute(ctx);
                    double separated = pure + beard;
                    
                    // 组合计算
                    double vanilla = combined.compute(ctx);
                    
                    // 统计 Beardifier 贡献
                    if (Math.abs(beard) > 1e-10) {
                        pointsWithBeardifier++;
                        maxBeardifierValue = Math.max(maxBeardifierValue, Math.abs(beard));
                    }
                    
                    // 验证
                    double error = Math.abs(separated - vanilla);
                    maxError = Math.max(maxError, error);
                    
                    if (error <= 1e-10) {
                        passedPoints++;
                    } else {
                        LOGGER.warn("  MISMATCH at ({},{},{}): pure={}, beard={}, sep={}, van={}, err={}",
                            x, y, z, pure, beard, separated, vanilla, error);
                    }
                }
            }
        }
        
        BeardifierTestResult result = new BeardifierTestResult(
            testChunk, totalPoints, pointsWithBeardifier, passedPoints, 
            maxBeardifierValue, maxError);
        
        // 输出结果
        LOGGER.info("  === Results ===");
        LOGGER.info("  Total points: {}", totalPoints);
        LOGGER.info("  Passed: {}/{}", passedPoints, totalPoints);
        LOGGER.info("  Points with Beardifier effect: {}", pointsWithBeardifier);
        LOGGER.info("  Max Beardifier value: {}", maxBeardifierValue);
        LOGGER.info("  Max error: {}", maxError);
        
        if (pointsWithBeardifier == 0) {
            LOGGER.warn("  WARNING: No Beardifier effect found! Test may be invalid.");
            LOGGER.warn("  Try a different seed or chunk with villages/structures.");
        } else if (passedPoints == totalPoints) {
            LOGGER.info("  ✓ SUCCESS: Beardifier separation works!");
            LOGGER.info("  ✓ GPU+CPU hybrid approach is feasible.");
        } else {
            LOGGER.error("  ✗ FAILED: Separation does not hold.");
        }
        
        return result;
    }
    
    /**
     * 搜索有结构影响的 chunk
     */
    private ChunkPos findChunkWithStructures(ServerLevel level, StructureManager structureManager) {
        // 搜索范围：原点附近 20x20 chunks
        for (int cx = -10; cx <= 10; cx++) {
            for (int cz = -10; cz <= 10; cz++) {
                ChunkPos pos = new ChunkPos(cx, cz);
                Beardifier b = Beardifier.forStructuresInChunk(structureManager, pos);
                
                // 快速检查：在几个代表性位置测试 Beardifier
                int minX = pos.getMinBlockX();
                int minZ = pos.getMinBlockZ();
                for (int y = 60; y <= 80; y += 4) {
                    for (int dx = 0; dx < 16; dx += 4) {
                        for (int dz = 0; dz < 16; dz += 4) {
                            var ctx = new DensityFunction.SinglePointContext(minX + dx, y, minZ + dz);
                            double val = b.compute(ctx);
                            if (Math.abs(val) > 1e-6) {
                                LOGGER.info("  Found structure effects in chunk {} at y={}", pos, y);
                                return pos;
                            }
                        }
                    }
                }
            }
        }
        
        LOGGER.warn("  No chunk with structure effects found in search area");
        LOGGER.warn("  Using chunk (0,0) anyway - test may show 0 Beardifier points");
        return new ChunkPos(0, 0);
    }
    
    // ========== Biome Climate Sampling Validation ==========
    
    /**
     * 验证群系气候参数采样
     * 对比 C++ IR 和原版 Minecraft 的气候参数 (temperature, humidity, continentalness, etc.)
     * 
     * @param server MinecraftServer 实例
     * @return 验证结果对象
     */
    public BiomeClimateValidationResult validateBiomeClimateSampling(MinecraftServer server) {
        LOGGER.info("========== Biome Climate Sampling Validation ==========");
        
        try {
            // 获取 Overworld
            ResourceKey<Level> overworldKey = Level.OVERWORLD;
            var level = server.getLevel(overworldKey);
            if (level == null) {
                LOGGER.error("Cannot get overworld level");
                return new BiomeClimateValidationResult(0, new HashMap<>(), 0, false);
            }
            
            ChunkGenerator generator = level.getChunkSource().getGenerator();
            if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
                LOGGER.error("Not a NoiseBasedChunkGenerator");
                return new BiomeClimateValidationResult(0, new HashMap<>(), 0, false);
            }
            
            // 获取 BiomeSource
            BiomeSource biomeSource = noiseGen.getBiomeSource();
            if (!(biomeSource instanceof MultiNoiseBiomeSource mnbs)) {
                LOGGER.error("Not a MultiNoiseBiomeSource");
                return new BiomeClimateValidationResult(0, new HashMap<>(), 0, false);
            }
            
            // 获取 Climate.Sampler 和 NoiseRouter
            RandomState randomState = level.getChunkSource().randomState();
            NoiseRouter router = randomState.router();
            Climate.Sampler vanillaSampler = randomState.sampler();
            
            // 序列化 NoiseRouter 的气候相关函数到 C++
            LOGGER.info("Serializing climate functions...");
            
            // 需要序列化: temperature, vegetation(humidity), continents, erosion, depth, ridges
            DensityFunction[] climateFuncs = {
                router.temperature(),
                router.vegetation(),
                router.continents(),
                router.erosion(),
                router.depth(),
                router.ridges()
            };
            String[] funcNames = {"temperature", "vegetation", "continents", "erosion", "depth", "ridges"};
            
            // 为每个函数加载到单独的 slot
            final int BASE_SLOT = 20;  // 使用 slot 20-25 进行群系测试
            
            // 跟踪每个函数的最大误差
            double[] maxErrors = new double[funcNames.length];
            
            try (Arena arena = Arena.ofConfined()) {
                for (int i = 0; i < climateFuncs.length; i++) {
                    byte[] irData = serializer.serialize(climateFuncs[i]);
                    MemorySegment dataSeg = arena.allocate(irData.length);
                    dataSeg.copyFrom(MemorySegment.ofArray(irData));
                    
                    int loadResult = CrustNative.crust_ir_load(BASE_SLOT + i, dataSeg, irData.length);
                    if (loadResult == 0) {
                        LOGGER.error("Failed to load {} IR", funcNames[i]);
                        return new BiomeClimateValidationResult(0, new HashMap<>(), 0, false);
                    }
                    LOGGER.info("  Loaded {} to slot {}", funcNames[i], BASE_SLOT + i);
                }
                
                // 获取 biome 注册表
                // MC 1.21.11: registryOrThrow -> lookupOrThrow
                Registry<Biome> biomeRegistry = level.registryAccess().lookupOrThrow(Registries.BIOME);
                
                // 获取 ParameterList 用于查找 biome
                Climate.ParameterList<Holder<Biome>> parameterList = 
                    ((MultiNoiseBiomeSourceAccessor)(Object)mnbs).invokeParameters();
                
                // 测试多个世界坐标
                int biomeMatches = 0;
                
                Random rand = new Random(42);
                int numSamples = 500;
                
                LOGGER.info("Testing {} sample points...", numSamples);
                
                for (int sample = 0; sample < numSamples; sample++) {
                    // 生成随机坐标 (四分之一坐标)
                    int qx = rand.nextInt(4096) - 2048;
                    int qy = rand.nextInt(96) - 16;  // Y: -64 to 320 块坐标，对应 -16 到 80 四分之一坐标
                    int qz = rand.nextInt(4096) - 2048;
                    
                    // 转换为块坐标用于 IR 评估
                    int bx = qx * 4;
                    int by = qy * 4;
                    int bz = qz * 4;
                    
                    // 原版采样
                    Climate.TargetPoint vanillaTarget = vanillaSampler.sample(qx, qy, qz);
                    
                    // C++ IR 采样（返回 double）
                    double[] cppDoubleValues = {
                        CrustNative.crust_ir_evaluate(BASE_SLOT + 0, bx, by, bz),
                        CrustNative.crust_ir_evaluate(BASE_SLOT + 1, bx, by, bz),
                        CrustNative.crust_ir_evaluate(BASE_SLOT + 2, bx, by, bz),
                        CrustNative.crust_ir_evaluate(BASE_SLOT + 3, bx, by, bz),
                        CrustNative.crust_ir_evaluate(BASE_SLOT + 4, bx, by, bz),
                        CrustNative.crust_ir_evaluate(BASE_SLOT + 5, bx, by, bz)
                    };
                    
                    // 将 C++ 结果转换为 float 并量化（模拟原版的精度损失）
                    // 原版流程: double → (float) → quantizeCoord → long
                    long[] cppQuantized = {
                        Climate.quantizeCoord((float)cppDoubleValues[0]),
                        Climate.quantizeCoord((float)cppDoubleValues[1]),
                        Climate.quantizeCoord((float)cppDoubleValues[2]),
                        Climate.quantizeCoord((float)cppDoubleValues[3]),
                        Climate.quantizeCoord((float)cppDoubleValues[4]),
                        Climate.quantizeCoord((float)cppDoubleValues[5])
                    };
                    
                    // 获取原版的量化值（已经是 long 类型）
                    long[] vanillaQuantized = {
                        vanillaTarget.temperature(),
                        vanillaTarget.humidity(),
                        vanillaTarget.continentalness(),
                        vanillaTarget.erosion(),
                        vanillaTarget.depth(),
                        vanillaTarget.weirdness()
                    };
                    
                    // 对比量化后的 long 值（这是实际影响 biome 选择的值）
                    for (int i = 0; i < funcNames.length; i++) {
                        // 使用量化后的 long 值差异作为误差度量
                        long diff = Math.abs(cppQuantized[i] - vanillaQuantized[i]);
                        maxErrors[i] = Math.max(maxErrors[i], diff);
                    }
                    
                    // 使用 C++ 量化后的值构建 TargetPoint
                    Climate.TargetPoint cppTarget = new Climate.TargetPoint(
                        cppQuantized[0], cppQuantized[1], cppQuantized[2],
                        cppQuantized[3], cppQuantized[4], cppQuantized[5]
                    );
                    
                    Holder<Biome> vanillaBiome = parameterList.findValue(vanillaTarget);
                    Holder<Biome> cppBiome = parameterList.findValue(cppTarget);
                    
                    if (vanillaBiome.value() == cppBiome.value()) {
                        biomeMatches++;
                    } else if (sample < 10) {
                        int vanillaId = biomeRegistry.getId(vanillaBiome.value());
                        int cppId = biomeRegistry.getId(cppBiome.value());
                        LOGGER.warn("  Biome mismatch at ({},{},{}): vanilla={}, cpp={}", 
                            qx, qy, qz, vanillaId, cppId);
                    }
                }
                
                // 清理 slots
                for (int i = 0; i < climateFuncs.length; i++) {
                    CrustNative.crust_ir_unload(BASE_SLOT + i);
                }
                
                // 构建结果
                // maxErrors 现在是量化后的 long 差值（0 = 完全匹配，1 = 差 0.0001）
                Map<String, ClimateFunctionResult> functionResults = new HashMap<>();
                boolean allFuncsPassed = true;
                for (int i = 0; i < funcNames.length; i++) {
                    // 量化值差为 0 表示完全匹配
                    boolean passed = maxErrors[i] == 0;
                    // 将 long 差值转换为等效的 float 误差用于显示
                    double displayError = maxErrors[i] / 10000.0;
                    functionResults.put(funcNames[i], new ClimateFunctionResult(funcNames[i], displayError, passed));
                    if (!passed) allFuncsPassed = false;
                }
                
                boolean allPassed = allFuncsPassed && (biomeMatches == numSamples);
                
                // 输出结果
                LOGGER.info("========== Biome Climate Validation Results ==========");
                for (int i = 0; i < funcNames.length; i++) {
                    // 显示量化差值和等效误差
                    LOGGER.info("  {}: quantized diff = {} (equiv. {})", 
                        funcNames[i], (long)maxErrors[i], maxErrors[i] / 10000.0);
                }
                LOGGER.info("  Biome matches: {}/{} ({:.2f}%)", 
                    biomeMatches, numSamples, (biomeMatches * 100.0 / numSamples));
                
                if (allPassed) {
                    LOGGER.info("  ✓ Biome Climate Validation: PASS");
                } else {
                    LOGGER.error("  ✗ Biome Climate Validation: FAIL");
                }
                
                return new BiomeClimateValidationResult(numSamples, functionResults, biomeMatches, allPassed);
            }
            
        } catch (Exception e) {
            LOGGER.error("Biome climate validation failed: {}", e.getMessage(), e);
            return new BiomeClimateValidationResult(0, new HashMap<>(), 0, false);
        }
    }
}