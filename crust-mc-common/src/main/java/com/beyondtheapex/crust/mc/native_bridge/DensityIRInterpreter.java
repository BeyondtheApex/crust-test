package com.beyondtheapex.crust.mc.native_bridge;

import net.minecraft.world.level.levelgen.DensityFunction;
import net.minecraft.world.level.levelgen.synth.NormalNoise;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;
import java.util.function.BiFunction;

/**
 * Java-side IR interpreter for validation.
 * 
 * This class reads the binary IR format and evaluates it in Java,
 * allowing direct comparison with vanilla DensityFunction results.
 */
public class DensityIRInterpreter {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(DensityIRInterpreter.class);
    
    // Node types (must match C++ and Serializer)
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
    
    private static final int MAGIC = 0x52494443;
    private static final int NO_CHILD = 0xFFFFFFFF;
    
    // Parsed data
    private final List<IRNode> nodes = new ArrayList<>();
    private final List<NoiseParams> noises = new ArrayList<>();
    private final List<SplineEntry> splines = new ArrayList<>();
    private final List<SplinePoint> splinePoints = new ArrayList<>();
    private int rootIndex;
    private double minValue;
    private double maxValue;
    
    // Debug flags
    private boolean rangeChoiceDebug = false;
    
    // Noise sampler callback
    private BiFunction<Integer, double[], Double> noiseSampler;
    
    // BlendedNoise sampler callback (for NODE_BLENDED_NOISE)
    private BiFunction<Integer, double[], Double> blendedNoiseSampler;
    
    /**
     * Enable RangeChoice debug logging
     */
    public void setRangeChoiceDebug(boolean enabled) {
        this.rangeChoiceDebug = enabled;
    }
    
    /**
     * Set BlendedNoise sampler for NODE_BLENDED_NOISE evaluation
     */
    public void setBlendedNoiseSampler(BiFunction<Integer, double[], Double> sampler) {
        this.blendedNoiseSampler = sampler;
    }
    
    /**
     * Parse IR from binary data
     */
    public static DensityIRInterpreter fromBinary(byte[] data) {
        DensityIRInterpreter interp = new DensityIRInterpreter();
        interp.parse(data);
        return interp;
    }
    
    private void parse(byte[] data) {
        ByteBuffer buf = ByteBuffer.wrap(data);
        buf.order(ByteOrder.LITTLE_ENDIAN);
        
        // Read header
        int magic = buf.getInt();
        if (magic != MAGIC) {
            throw new IllegalArgumentException("Invalid IR magic: " + Integer.toHexString(magic));
        }
        int version = buf.getInt();
        if (version < 1 || version > 6) {
            throw new IllegalArgumentException("Unsupported IR version: " + version);
        }
        
        int nodeCount = buf.getInt();
        int noiseCount = buf.getInt();
        int splineCount = buf.getInt();
        int splinePointCount = buf.getInt();
        rootIndex = buf.getInt();
        int noiseDataOffset = buf.getInt(); // v1: reserved=0, v2+: offset to noise data
        minValue = buf.getDouble();
        maxValue = buf.getDouble();
        
        // v2+ extended header
        int noiseDataSize = 0;
        if (version >= 2) {
            noiseDataSize = buf.getInt();
            int blendedNoiseCount = buf.getInt(); // v3: count, v2: reserved2
            if (version >= 3) {
                int blendedNoiseOffset = buf.getInt();
                int blendedNoiseSize = buf.getInt();
            } else {
                buf.getLong(); // reserved3
            }
            
            // v4+ EndIsland data
            if (version >= 4) {
                int endIslandCount = buf.getInt();
                int endIslandOffset = buf.getInt();
                int endIslandSize = buf.getInt();
                // No reserved field in v4
            }
            
            // v5+ PerlinSimplexNoise data
            if (version >= 5) {
                int perlinSimplexCount = buf.getInt();
                int perlinSimplexOffset = buf.getInt();
                int perlinSimplexSize = buf.getInt();
                // No reserved field in v5
            }
            
            // v6+ BiomeSearchTree data
            if (version >= 6) {
                int biomeEntryCount = buf.getInt();
                int biomeEntryOffset = buf.getInt();
                int biomeEntrySize = buf.getInt();
                int reserved6_1 = buf.getInt();
                int reserved6_2 = buf.getInt();
                int reserved6_3 = buf.getInt(); // C++ struct padding for 8-byte alignment
            }
        }
        
        // Read nodes (48 bytes each)
        for (int i = 0; i < nodeCount; i++) {
            nodes.add(IRNode.readFrom(buf));
        }
        
        // Read noise params (48 bytes each)
        for (int i = 0; i < noiseCount; i++) {
            noises.add(NoiseParams.readFrom(buf));
        }
        
        // Read spline entries (8 bytes each)
        for (int i = 0; i < splineCount; i++) {
            splines.add(SplineEntry.readFrom(buf));
        }
        
        // Read spline points (16 bytes each)
        for (int i = 0; i < splinePointCount; i++) {
            splinePoints.add(SplinePoint.readFrom(buf));
        }
        
        // v2+: Skip full noise data (interpreter uses callback instead)
        // The full noise data is for C++ evaluation
    }
    
    /**
     * Set the noise sampler callback
     * @param sampler (noiseIndex, [x, y, z]) -> noise value
     */
    public void setNoiseSampler(BiFunction<Integer, double[], Double> sampler) {
        this.noiseSampler = sampler;
    }
    
    /**
     * Dump tree structure for debugging
     */
    public void dumpTree(int nodeIdx, int depth) {
        if (depth > 10) return; // Limit depth to avoid too much output
        if (nodeIdx < 0 || nodeIdx >= nodes.size()) return;
        IRNode node = nodes.get(nodeIdx);
        String indent = "  ".repeat(depth);
        String typeName = getTypeName(node.type);
        
        StringBuilder sb = new StringBuilder();
        sb.append(indent).append("[").append(nodeIdx).append("] ").append(typeName);
        
        switch (node.type) {
            case NODE_CONSTANT -> sb.append(" = ").append(node.constantValue);
            case NODE_Y_CLAMPED_GRADIENT -> sb.append(" (").append(node.fromY).append("->").append(node.toY).append(")");
            case NODE_BLEND_ALPHA -> sb.append(" (always 1.0)");
            case NODE_BLEND_OFFSET -> sb.append(" (always 0.0)");
            case NODE_BLENDED_NOISE -> sb.append(" noiseIndex=").append(node.noiseIndex);
            case NODE_NOISE -> sb.append(" noiseIndex=").append(node.noiseIndex);
            case NODE_ADD, NODE_MUL, NODE_MIN, NODE_MAX -> sb.append(" (child1=").append(node.child1).append(", child2=").append(node.child2).append(")");
        }
        
        LOGGER.info(sb.toString());
        
        // Print children based on type
        if (node.child1 != NO_CHILD && node.child1 < nodes.size()) {
            dumpTree(node.child1, depth + 1);
        }
        if (node.child2 != NO_CHILD && node.child2 < nodes.size()) {
            dumpTree(node.child2, depth + 1);
        }
        if (node.child3 != NO_CHILD && node.child3 < nodes.size()) {
            dumpTree(node.child3, depth + 1);
        }
    }
    
    private String getTypeName(byte type) {
        return switch (type) {
            case NODE_CONSTANT -> "CONSTANT";
            case NODE_Y_CLAMPED_GRADIENT -> "Y_CLAMPED_GRADIENT";
            case NODE_NOISE -> "NOISE";
            case NODE_BLEND_ALPHA -> "BLEND_ALPHA";
            case NODE_BLEND_OFFSET -> "BLEND_OFFSET";
            case NODE_END_ISLAND -> "END_ISLAND";
            case NODE_ABS -> "ABS";
            case NODE_SQUARE -> "SQUARE";
            case NODE_CUBE -> "CUBE";
            case NODE_HALF_NEGATIVE -> "HALF_NEGATIVE";
            case NODE_QUARTER_NEGATIVE -> "QUARTER_NEGATIVE";
            case NODE_SQUEEZE -> "SQUEEZE";
            case NODE_CLAMP -> "CLAMP";
            case NODE_ADD -> "ADD";
            case NODE_MUL -> "MUL";
            case NODE_MIN -> "MIN";
            case NODE_MAX -> "MAX";
            case NODE_RANGE_CHOICE -> "RANGE_CHOICE";
            case NODE_SPLINE -> "SPLINE";
            case NODE_SHIFTED_NOISE -> "SHIFTED_NOISE";
            case NODE_SHIFT -> "SHIFT";
            case NODE_SHIFT_A -> "SHIFT_A";
            case NODE_SHIFT_B -> "SHIFT_B";
            case NODE_WEIRD_SCALED -> "WEIRD_SCALED";
            case NODE_BLEND_DENSITY -> "BLEND_DENSITY";
            case NODE_BLENDED_NOISE -> "BLENDED_NOISE";
            case NODE_INTERPOLATED -> "INTERPOLATED";
            case NODE_FLAT_CACHE -> "FLAT_CACHE";
            case NODE_CACHE_2D -> "CACHE_2D";
            case NODE_CACHE_ONCE -> "CACHE_ONCE";
            case NODE_CACHE_ALL_IN_CELL -> "CACHE_ALL_IN_CELL";
            case NODE_BEARDIFIER -> "BEARDIFIER";
            default -> "UNKNOWN(" + type + ")";
        };
    }

    /**
     * Evaluate the IR at a position
     */
    public double evaluate(int x, int y, int z) {
        if (nodes.isEmpty()) {
            return 0.0;
        }
        if (rootIndex < 0 || rootIndex >= nodes.size()) {
            return 0.0;
        }
        if (rootTraceDebug) LOGGER.info("ROOT: Starting at rootIndex={}, nodeType={}", rootIndex, nodes.get(rootIndex).type);
        double result = evaluateNode(rootIndex, x, y, z);
        if (rootTraceDebug) LOGGER.info("ROOT: Final result = {}", result);
        return result;
    }
    
    /**
     * Evaluate a specific node at a position (for debugging)
     */
    public double evaluateNodeAt(int nodeIdx, int x, int y, int z) {
        if (nodeIdx < 0 || nodeIdx >= nodes.size()) {
            return 0.0;
        }
        return evaluateNode(nodeIdx, x, y, z);
    }
    
    /**
     * Get debug info for a specific node
     */
    public String getNodeDebugInfo(int nodeIdx) {
        if (nodeIdx < 0 || nodeIdx >= nodes.size()) {
            return "Invalid node index";
        }
        IRNode node = nodes.get(nodeIdx);
        StringBuilder sb = new StringBuilder();
        sb.append("type=").append(getTypeName(node.type));
        sb.append(", child1=").append(node.child1);
        sb.append(", child2=").append(node.child2);
        sb.append(", child3=").append(node.child3);
        if (node.type == NODE_Y_CLAMPED_GRADIENT) {
            sb.append(", fromY=").append(node.fromY);
            sb.append(", toY=").append(node.toY);
            sb.append(", fromValue=").append(node.fromValue);
            sb.append(", toValue=").append(node.toValue);
        } else if (node.type == NODE_CONSTANT) {
            sb.append(", constantValue=").append(node.constantValue);
        }
        return sb.toString();
    }
    
    private double evaluateNode(int nodeIdx, int x, int y, int z) {
        if (nodeIdx < 0 || nodeIdx >= nodes.size()) {
            return 0.0;
        }
        
        IRNode node = nodes.get(nodeIdx);
        
        switch (node.type) {
            case NODE_CONSTANT:
                return node.constantValue;
                
            case NODE_Y_CLAMPED_GRADIENT: {
                double t = Math.min(Math.max(y, node.fromY), node.toY);
                double range = node.toY - node.fromY;
                if (range == 0.0) return node.fromValue;
                double ratio = (t - node.fromY) / range;
                return node.fromValue + ratio * (node.toValue - node.fromValue);
            }
            
            case NODE_NOISE: {
                if (noiseSampler == null) return 0.0;
                double sx = x * node.noiseXzScale;
                double sy = y * node.noiseYScale;
                double sz = z * node.noiseXzScale;
                return noiseSampler.apply(node.noiseIndex, new double[]{sx, sy, sz});
            }
            
            case NODE_BLEND_ALPHA:
                return 1.0;
                
            case NODE_BLEND_OFFSET:
                return 0.0;
                
            case NODE_END_ISLAND:
                return 0.0; // Simplified
            
            // Unary operators
            case NODE_ABS:
                return Math.abs(evaluateNode(node.child1, x, y, z));
                
            case NODE_SQUARE: {
                double v = evaluateNode(node.child1, x, y, z);
                return v * v;
            }
            
            case NODE_CUBE: {
                double v = evaluateNode(node.child1, x, y, z);
                return v * v * v;
            }
            
            case NODE_HALF_NEGATIVE: {
                double v = evaluateNode(node.child1, x, y, z);
                return v > 0.0 ? v : v * 0.5;
            }
            
            case NODE_QUARTER_NEGATIVE: {
                double v = evaluateNode(node.child1, x, y, z);
                return v > 0.0 ? v : v * 0.25;
            }
            
            case NODE_SQUEEZE: {
                double v = evaluateNode(node.child1, x, y, z);
                double d = Math.min(Math.max(v, -1.0), 1.0);
                return d / 2.0 - d * d * d / 24.0;
            }
            
            case NODE_CLAMP: {
                double v = evaluateNode(node.child1, x, y, z);
                return Math.min(Math.max(v, node.clampMin), node.clampMax);
            }
            
            // Binary operators
            case NODE_ADD: {
                double a = evaluateNode(node.child1, x, y, z);
                double b = evaluateNode(node.child2, x, y, z);
                return a + b;
            }
            
            case NODE_MUL: {
                double a = evaluateNode(node.child1, x, y, z);
                if (a == 0.0) return 0.0;
                double b = evaluateNode(node.child2, x, y, z);
                return a * b;
            }
            
            case NODE_MIN: {
                double a = evaluateNode(node.child1, x, y, z);
                double b = evaluateNode(node.child2, x, y, z);
                return Math.min(a, b);
            }
            
            case NODE_MAX: {
                double a = evaluateNode(node.child1, x, y, z);
                double b = evaluateNode(node.child2, x, y, z);
                return Math.max(a, b);
            }
            
            // Complex nodes
            case NODE_RANGE_CHOICE: {
                double input = evaluateNode(node.child1, x, y, z);
                boolean inRange = input >= node.rangeMin && input < node.rangeMax;
                if (rangeChoiceDebug) {
                    LOGGER.info("    RANGE_CHOICE: input={}, range=[{},{}), inRange={}", 
                               String.format("%.6f", input), node.rangeMin, node.rangeMax, inRange);
                }
                if (inRange) {
                    return evaluateNode(node.child2, x, y, z); // whenInRange
                } else {
                    return evaluateNode(node.child3, x, y, z); // whenOutOfRange
                }
            }
            
            case NODE_SHIFTED_NOISE: {
                if (noiseSampler == null) return 0.0;
                double shiftX = evaluateNode(node.child1, x, y, z);
                double shiftY = evaluateNode(node.child2, x, y, z);
                double shiftZ = evaluateNode(node.child3, x, y, z);
                double sx = x * node.noiseXzScale + shiftX;
                double sy = y * node.noiseYScale + shiftY;
                double sz = z * node.noiseXzScale + shiftZ;
                return noiseSampler.apply(node.noiseIndex, new double[]{sx, sy, sz});
            }
            
            case NODE_SHIFT:
            case NODE_SHIFT_A:
            case NODE_SHIFT_B: {
                if (noiseSampler == null) return 0.0;
                // These compute offset values
                // Vanilla ShiftNoise.compute(x, y, z) = offsetNoise().getValue(x*0.25, y*0.25, z*0.25) * 4.0
                // ShiftA: compute(blockX, 0.0, blockZ) -> getValue(blockX*0.25, 0.0, blockZ*0.25) * 4.0
                // ShiftB: compute(blockZ, blockX, 0.0) -> getValue(blockZ*0.25, blockX*0.25, 0.0) * 4.0
                // Shift:  compute(blockX, blockY, blockZ) -> getValue(blockX*0.25, blockY*0.25, blockZ*0.25) * 4.0
                double nx, ny, nz;
                if (node.type == NODE_SHIFT) {
                    nx = x * 0.25;
                    ny = y * 0.25;
                    nz = z * 0.25;
                } else if (node.type == NODE_SHIFT_A) {
                    // ShiftA: compute(blockX, 0.0, blockZ)
                    nx = x * 0.25;
                    ny = 0.0;
                    nz = z * 0.25;
                } else {
                    // ShiftB: compute(blockZ, blockX, 0.0)
                    nx = z * 0.25;
                    ny = x * 0.25;
                    nz = 0.0;
                }
                return noiseSampler.apply(node.noiseIndex, new double[]{nx, ny, nz}) * 4.0;
            }
            
            case NODE_BLEND_DENSITY:
                return evaluateNode(node.child1, x, y, z); // Simplified - no blending
            
            // Cache markers - pass through
            case NODE_INTERPOLATED:
            case NODE_CACHE_ONCE:
            case NODE_CACHE_ALL_IN_CELL:
                return evaluateNode(node.child1, x, y, z);
            
            case NODE_FLAT_CACHE:
                return evaluateNode(node.child1, x, y, z);
            
            case NODE_CACHE_2D:
                return evaluateNode(node.child1, x, y, z);
            
            case NODE_BEARDIFIER:
                return 0.0; // Simplified - no structure density
            
            case NODE_SPLINE:
                return evaluateSpline(node, x, y, z);
            
            case NODE_WEIRD_SCALED:
                return evaluateWeirdScaled(node, x, y, z);
            
            case NODE_BLENDED_NOISE:
                // BlendedNoise - use callback to actual BlendedNoise.compute()
                if (blendedNoiseSampler == null) return 0.0;
                return blendedNoiseSampler.apply(node.noiseIndex, new double[]{x, y, z});
                
            default:
                LOGGER.warn("Unhandled node type {}", node.type);
                return 0.0;
        }
    }
    
    private static boolean splineDebug = false;
    private static int splineDebugDepth = 0;
    private static boolean rootTraceDebug = false;
    
    public static void enableSplineDebug(boolean enable) {
        splineDebug = enable;
        splineDebugDepth = 0;
    }
    
    public static void enableRootTraceDebug(boolean enable) {
        rootTraceDebug = enable;
    }
    
    /**
     * Evaluate a spline node using Hermite cubic interpolation
     */
    private double evaluateSpline(IRNode node, int x, int y, int z) {
        if (node.splineIndex < 0 || node.splineIndex >= splines.size()) {
            LOGGER.warn("Invalid spline index {}", node.splineIndex);
            return 0.0;
        }
        
        splineDebugDepth++;
        String indent = splineDebug ? "  ".repeat(splineDebugDepth) : "";
        
        // Get coordinate value
        if (node.child1 == NO_CHILD) {
            if (splineDebug) LOGGER.warn("{}Spline {} has NO child1 (coordinate)!", indent, node.splineIndex);
            splineDebugDepth--;
            return 0.0;
        }
        double coord = evaluateNode(node.child1, x, y, z);
        
        if (splineDebug) LOGGER.info("{}Spline idx={} coord={} (child1={})", indent, node.splineIndex, coord, node.child1);
        
        SplineEntry spline = splines.get(node.splineIndex);
        int pointCount = spline.pointCount;
        
        if (pointCount == 0) {
            splineDebugDepth--;
            return 0.0;
        }
        
        // Get spline points for this spline
        int baseOffset = spline.pointOffset;
        
        // Find interval using binary search
        int interval = -1;
        for (int i = 0; i < pointCount - 1; i++) {
            SplinePoint p = splinePoints.get(baseOffset + i);
            SplinePoint pNext = splinePoints.get(baseOffset + i + 1);
            if (coord >= p.location && coord < pNext.location) {
                interval = i;
                break;
            }
        }
        
        // Linear extrapolation for out-of-range values
        if (interval < 0) {
            if (coord < splinePoints.get(baseOffset).location) {
                // Left extrapolation
                SplinePoint p0 = splinePoints.get(baseOffset);
                double v0 = evaluateNode(p0.valueIndex, x, y, z);
                double result = v0 + p0.derivative * (coord - p0.location);
                if (splineDebug) LOGGER.info("{}  -> left extrap: v0={} result={}", indent, v0, result);
                splineDebugDepth--;
                return result;
            } else {
                // Right extrapolation
                SplinePoint pLast = splinePoints.get(baseOffset + pointCount - 1);
                double vLast = evaluateNode(pLast.valueIndex, x, y, z);
                double result = vLast + pLast.derivative * (coord - pLast.location);
                if (splineDebug) LOGGER.info("{}  -> right extrap: vLast={} result={}", indent, vLast, result);
                splineDebugDepth--;
                return result;
            }
        }
        
        // Hermite cubic interpolation
        SplinePoint p0 = splinePoints.get(baseOffset + interval);
        SplinePoint p1 = splinePoints.get(baseOffset + interval + 1);
        
        float loc0 = p0.location;
        float loc1 = p1.location;
        float intervalSize = loc1 - loc0;
        
        // Validate value indices
        if (p0.valueIndex < 0 || p0.valueIndex >= nodes.size()) {
            LOGGER.warn("Invalid valueIndex {} for spline point (nodes.size={})", p0.valueIndex, nodes.size());
            return 0.0;
        }
        if (p1.valueIndex < 0 || p1.valueIndex >= nodes.size()) {
            LOGGER.warn("Invalid valueIndex {} for spline point (nodes.size={})", p1.valueIndex, nodes.size());
            return 0.0;
        }
        
        double v0 = evaluateNode(p0.valueIndex, x, y, z);
        double v1 = evaluateNode(p1.valueIndex, x, y, z);
        
        float d0 = p0.derivative;
        float d1 = p1.derivative;
        
        double t = (coord - loc0) / intervalSize;
        
        // Hermite basis functions
        double h8 = d0 * intervalSize - (v1 - v0);
        double h9 = -d1 * intervalSize + (v1 - v0);
        
        double result = lerp(t, v0, v1) + t * (1 - t) * lerp(t, h8, h9);
        if (splineDebug) LOGGER.info("{}  -> interp: v0={} v1={} t={} result={}", indent, v0, v1, t, result);
        splineDebugDepth--;
        return result;
    }
    
    /**
     * Evaluate WeirdScaledSampler
     */
    private double evaluateWeirdScaled(IRNode node, int x, int y, int z) {
        double input = evaluateNode(node.child1, x, y, z);
        
        // Get rarity scale based on mapper type
        double scale;
        if (node.weirdMapperType == 0) {
            // TYPE1 - spaghetti rarity 3D
            scale = getSpaghettiRarity3D(input);
        } else {
            // TYPE2 - spaghetti rarity 2D
            scale = getSpaghettiRarity2D(input);
        }
        
        if (noiseSampler == null) return 0.0;
        
        // Sample noise at scaled coordinates
        double noise = noiseSampler.apply(node.noiseIndex, new double[]{
            x / scale, y / scale, z / scale
        });
        
        return scale * Math.abs(noise);
    }
    
    /**
     * Spaghetti rarity mapping for TYPE1 (3D caves)
     * Based on NoiseRouterData.QuantizedSpaghettiRarity.getSpaghettiRarity3D
     */
    private static double getSpaghettiRarity3D(double value) {
        if (value < -0.5) return 0.75;
        if (value < 0.0) return 1.0;
        if (value < 0.5) return 1.5;
        return 2.0;
    }
    
    /**
     * Spaghetti rarity mapping for TYPE2 (2D caves)
     * Based on NoiseRouterData.QuantizedSpaghettiRarity.getSphaghettiRarity2D
     */
    private static double getSpaghettiRarity2D(double value) {
        if (value < -0.75) return 0.5;
        if (value < -0.5) return 0.75;
        if (value < 0.5) return 1.0;
        if (value < 0.75) return 2.0;
        return 3.0;
    }
    
    private static double lerp(double t, double a, double b) {
        return a + t * (b - a);
    }
    
    public double getMinValue() { return minValue; }
    public double getMaxValue() { return maxValue; }
    public int getNodeCount() { return nodes.size(); }
    public int getNoiseCount() { return noises.size(); }
    public int getSplineCount() { return splines.size(); }
    public int getRootIndex() { return rootIndex; }
    
    /**
     * Internal IR node representation
     */
    private static class IRNode {
        byte type;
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
        
        static IRNode readFrom(ByteBuffer buf) {
            int startPos = buf.position();
            IRNode node = new IRNode();
            
            node.type = buf.get();
            buf.get(); buf.get(); buf.get(); // padding
            
            node.child1 = buf.getInt();
            node.child2 = buf.getInt();
            node.child3 = buf.getInt();
            node.child4 = buf.getInt();
            
            buf.getInt(); // 4 bytes align padding for union (C++ has 8-byte aligned doubles in union)
            
            // Read type-specific data based on type
            switch (node.type) {
                case NODE_CONSTANT:
                    node.constantValue = buf.getDouble();
                    buf.getLong(); buf.getLong(); // padding
                    break;
                    
                case NODE_Y_CLAMPED_GRADIENT:
                    node.fromY = buf.getInt();
                    node.toY = buf.getInt();
                    node.fromValue = buf.getDouble();
                    node.toValue = buf.getDouble();
                    break;
                    
                case NODE_CLAMP:
                    node.clampMin = buf.getDouble();
                    node.clampMax = buf.getDouble();
                    buf.getLong(); // padding
                    break;
                    
                case NODE_RANGE_CHOICE:
                    node.rangeMin = buf.getDouble();
                    node.rangeMax = buf.getDouble();
                    buf.getLong(); // padding
                    break;
                    
                case NODE_NOISE:
                case NODE_SHIFTED_NOISE:
                    node.noiseIndex = buf.getInt();
                    buf.getInt(); // padding
                    node.noiseXzScale = buf.getDouble();
                    node.noiseYScale = buf.getDouble();
                    break;
                    
                case NODE_BLENDED_NOISE:
                    node.noiseIndex = buf.getInt();
                    buf.getInt(); // padding
                    buf.getLong(); buf.getLong();
                    break;
                    
                case NODE_SHIFT:
                case NODE_SHIFT_A:
                case NODE_SHIFT_B:
                    node.noiseIndex = buf.getInt();
                    buf.getInt();
                    buf.getLong(); buf.getLong();
                    break;
                    
                case NODE_WEIRD_SCALED:
                    node.weirdMapperType = buf.get();
                    buf.get(); buf.get(); buf.get();
                    node.noiseIndex = buf.getInt();
                    buf.getLong(); buf.getLong();
                    break;
                    
                case NODE_SPLINE:
                    node.splineIndex = buf.getInt();
                    buf.getInt();
                    buf.getLong(); buf.getLong();
                    break;
                    
                default:
                    // Skip 24 bytes of data
                    buf.getLong(); buf.getLong(); buf.getLong();
                    break;
            }
            
            // Ensure we read exactly 48 bytes
            int read = buf.position() - startPos;
            while (read < 48) {
                buf.get();
                read++;
            }
            
            return node;
        }
    }
    
    /**
     * Noise parameters
     */
    private static class NoiseParams {
        long seedOffset;
        double xzScale;
        double yScale;
        int octaves;
        double amplitudeLow;
        double amplitudeHigh;
        
        static NoiseParams readFrom(ByteBuffer buf) {
            NoiseParams params = new NoiseParams();
            params.seedOffset = buf.getLong();
            params.xzScale = buf.getDouble();
            params.yScale = buf.getDouble();
            params.octaves = buf.get() & 0xFF;
            buf.get(); buf.get(); buf.get();
            buf.getInt(); // padding
            params.amplitudeLow = buf.getDouble();
            params.amplitudeHigh = buf.getDouble();
            return params;
        }
    }
    
    /**
     * Spline entry (metadata)
     */
    private static class SplineEntry {
        int pointCount;
        int pointOffset;
        
        static SplineEntry readFrom(ByteBuffer buf) {
            SplineEntry entry = new SplineEntry();
            entry.pointCount = buf.getInt();
            entry.pointOffset = buf.getInt();
            return entry;
        }
    }
    
    /**
     * Spline point data
     */
    private static class SplinePoint {
        float location;
        float derivative;
        int valueIndex;
        
        static SplinePoint readFrom(ByteBuffer buf) {
            SplinePoint point = new SplinePoint();
            point.location = buf.getFloat();
            point.derivative = buf.getFloat();
            point.valueIndex = buf.getInt();
            buf.getInt(); // padding
            return point;
        }
    }
}