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

namespace crust {
namespace generator {

namespace {
    constexpr uint32_t MAGIC = 0x52494443; // 'CDIR'
    constexpr uint32_t VERSION = 1;
}

// =============================================================================
// Binary Serialization
// =============================================================================

std::unique_ptr<DensityIR> DensityIR::fromBinary(const uint8_t* data, size_t size) {
    if (size < 48) {  // Minimum header size (v1)
        throw std::runtime_error("DensityIR: Buffer too small for header");
    }
    
    const auto* header = reinterpret_cast<const DensityIRHeader*>(data);
    
    if (header->magic != MAGIC) {
        throw std::runtime_error("DensityIR: Invalid magic number");
    }
    if (header->version != 1 && header->version != 2 && header->version != 3 && header->version != 4) {
        throw std::runtime_error("DensityIR: Unsupported version");
    }
    
    bool isV2Plus = (header->version >= 2);
    bool isV3 = (header->version >= 3);
    bool isV4 = (header->version >= 4);
    size_t headerSize = isV4 ? 80 : (isV2Plus ? 64 : 48);
    
    if (size < headerSize) {
        throw std::runtime_error("DensityIR: Buffer too small for header");
    }
    
    auto ir = std::make_unique<DensityIR>();
    ir->rootIndex = header->rootIndex;
    ir->minValue = header->minValue;
    ir->maxValue = header->maxValue;
    
    size_t offset = headerSize;
    
    // Read nodes
    size_t nodesSize = header->nodeCount * sizeof(IRNode);
    if (offset + nodesSize > size) {
        throw std::runtime_error("DensityIR: Buffer too small for nodes");
    }
    ir->nodes.resize(header->nodeCount);
    std::memcpy(ir->nodes.data(), data + offset, nodesSize);
    offset += nodesSize;
    
    // Read noise params
    size_t noisesSize = header->noiseCount * sizeof(NoiseParams);
    if (offset + noisesSize > size) {
        throw std::runtime_error("DensityIR: Buffer too small for noises");
    }
    ir->noises.resize(header->noiseCount);
    std::memcpy(ir->noises.data(), data + offset, noisesSize);
    offset += noisesSize;
    
    // Read splines
    size_t splinesSize = header->splineCount * sizeof(SplineEntry);
    if (offset + splinesSize > size) {
        throw std::runtime_error("DensityIR: Buffer too small for splines");
    }
    ir->splines.resize(header->splineCount);
    std::memcpy(ir->splines.data(), data + offset, splinesSize);
    offset += splinesSize;
    
    // Read spline points
    size_t pointsSize = header->splinePointCount * sizeof(SplinePoint);
    if (offset + pointsSize > size) {
        throw std::runtime_error("DensityIR: Buffer too small for spline points");
    }
    ir->splinePoints.resize(header->splinePointCount);
    std::memcpy(ir->splinePoints.data(), data + offset, pointsSize);
    offset += pointsSize;
    
    // Read full noise data (v2+)
    if (isV2Plus && header->noiseDataOffset > 0 && header->noiseDataSize > 0) {
        ir->parseNoiseData(data, size, header->noiseDataOffset, header->noiseCount);
    }
    
    // Read BlendedNoise data (v3)
    if (isV3 && header->blendedNoiseCount > 0 && header->blendedNoiseOffset > 0) {
        ir->parseBlendedNoiseData(data, size, header->blendedNoiseOffset, header->blendedNoiseCount);
    }
    
    // Read EndIsland data (v4)
    if (isV4 && header->endIslandCount > 0 && header->endIslandOffset > 0) {
        ir->parseEndIslandData(data, size, header->endIslandOffset, header->endIslandCount);
    }
    
    return ir;
}

std::vector<uint8_t> DensityIR::toBinary() const {
    size_t totalSize = sizeof(DensityIRHeader)
        + nodes.size() * sizeof(IRNode)
        + noises.size() * sizeof(NoiseParams)
        + splines.size() * sizeof(SplineEntry)
        + splinePoints.size() * sizeof(SplinePoint);
    
    std::vector<uint8_t> buffer(totalSize);
    
    auto* header = reinterpret_cast<DensityIRHeader*>(buffer.data());
    header->magic = MAGIC;
    header->version = VERSION;
    header->nodeCount = static_cast<uint32_t>(nodes.size());
    header->noiseCount = static_cast<uint32_t>(noises.size());
    header->splineCount = static_cast<uint32_t>(splines.size());
    header->splinePointCount = static_cast<uint32_t>(splinePoints.size());
    header->rootIndex = rootIndex;
    header->noiseDataOffset = 0;  // v1 format: no noise data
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

namespace {
    // Linear interpolation helper
    inline double lerp(double t, double a, double b) {
        return a + t * (b - a);
    }
    
    // Spaghetti rarity mapping for TYPE1 (3D caves)
    // Based on NoiseRouterData.QuantizedSpaghettiRarity.getSpaghettiRarity3D
    inline double getSpaghettiRarity3D(double value) {
        if (value < -0.5) return 0.75;
        if (value < 0.0) return 1.0;
        if (value < 0.5) return 1.5;
        return 2.0;
    }
    
    // Spaghetti rarity mapping for TYPE2 (2D caves)
    // Based on NoiseRouterData.QuantizedSpaghettiRarity.getSphaghettiRarity2D
    inline double getSpaghettiRarity2D(double value) {
        if (value < -0.75) return 0.5;
        if (value < -0.5) return 0.75;
        if (value < 0.5) return 1.0;
        if (value < 0.75) return 2.0;
        return 3.0;
    }
}

double DensityIR::evaluate(int x, int y, int z,
                          std::function<double(uint32_t, double, double, double)> noiseSampler) const {
    if (nodes.empty()) {
        return 0.0;
    }
    return evaluateNode(rootIndex, x, y, z, noiseSampler);
}

double DensityIR::evaluate(int x, int y, int z) const {
    // Use internal noise data
    auto internalSampler = [this](uint32_t noiseIdx, double nx, double ny, double nz) -> double {
        return this->sampleNoise(noiseIdx, nx, ny, nz);
    };
    std::function<double(uint32_t, double, double, double)> sampler = internalSampler;
    return evaluateNode(rootIndex, x, y, z, sampler);
}

double DensityIR::evaluateNode(uint32_t nodeIdx, int x, int y, int z,
                              std::function<double(uint32_t, double, double, double)>& noiseSampler) const {
    if (nodeIdx >= nodes.size()) {
        return 0.0;
    }
    
    const auto& node = nodes[nodeIdx];
    
    switch (node.type) {
        // === Leaf Nodes ===
        case IRNodeType::Constant:
            return node.data.constant.value;
            
        case IRNodeType::YClampedGradient: {
            double t = std::clamp(
                static_cast<double>(y),
                static_cast<double>(node.data.yGradient.fromY),
                static_cast<double>(node.data.yGradient.toY)
            );
            double range = static_cast<double>(node.data.yGradient.toY - node.data.yGradient.fromY);
            if (range == 0.0) return node.data.yGradient.fromValue;
            double ratio = (t - node.data.yGradient.fromY) / range;
            return node.data.yGradient.fromValue + ratio * (node.data.yGradient.toValue - node.data.yGradient.fromValue);
        }
        
        case IRNodeType::Noise: {
            double sx = static_cast<double>(x) * node.data.noise.xzScale;
            double sy = static_cast<double>(y) * node.data.noise.yScale;
            double sz = static_cast<double>(z) * node.data.noise.xzScale;
            return noiseSampler(node.data.noise.noiseIndex, sx, sy, sz);
        }
        
        case IRNodeType::BlendAlpha:
            return 1.0;
            
        case IRNodeType::BlendOffset:
            return 0.0;
            
        case IRNodeType::EndIsland: {
            // Use the EndIsland data to compute the density
            uint32_t endIslandIdx = node.data.endIsland.endIslandIndex;
            if (endIslandIdx < endIslandData.size()) {
                return endIslandData[endIslandIdx].compute(x, z);
            }
            return 0.0;  // Fallback if no data
        }
            
        // === Unary Operators ===
        case IRNodeType::Abs: {
            double input = evaluateNode(node.child1, x, y, z, noiseSampler);
            return std::abs(input);
        }
        
        case IRNodeType::Square: {
            double input = evaluateNode(node.child1, x, y, z, noiseSampler);
            return input * input;
        }
        
        case IRNodeType::Cube: {
            double input = evaluateNode(node.child1, x, y, z, noiseSampler);
            return input * input * input;
        }
        
        case IRNodeType::HalfNegative: {
            double input = evaluateNode(node.child1, x, y, z, noiseSampler);
            return input > 0.0 ? input : input * 0.5;
        }
        
        case IRNodeType::QuarterNegative: {
            double input = evaluateNode(node.child1, x, y, z, noiseSampler);
            return input > 0.0 ? input : input * 0.25;
        }
        
        case IRNodeType::Squeeze: {
            double input = evaluateNode(node.child1, x, y, z, noiseSampler);
            double d = std::clamp(input, -1.0, 1.0);
            return d / 2.0 - d * d * d / 24.0;
        }
        
        case IRNodeType::Clamp: {
            double input = evaluateNode(node.child1, x, y, z, noiseSampler);
            return std::clamp(input, node.data.clamp.minValue, node.data.clamp.maxValue);
        }
        
        // === Binary Operators ===
        case IRNodeType::Add: {
            double a = evaluateNode(node.child1, x, y, z, noiseSampler);
            double b = evaluateNode(node.child2, x, y, z, noiseSampler);
            return a + b;
        }
        
        case IRNodeType::Mul: {
            double a = evaluateNode(node.child1, x, y, z, noiseSampler);
            if (a == 0.0) return 0.0;
            double b = evaluateNode(node.child2, x, y, z, noiseSampler);
            return a * b;
        }
        
        case IRNodeType::Min: {
            double a = evaluateNode(node.child1, x, y, z, noiseSampler);
            double b = evaluateNode(node.child2, x, y, z, noiseSampler);
            return std::min(a, b);
        }
        
        case IRNodeType::Max: {
            double a = evaluateNode(node.child1, x, y, z, noiseSampler);
            double b = evaluateNode(node.child2, x, y, z, noiseSampler);
            return std::max(a, b);
        }
        
        // === Complex Nodes ===
        case IRNodeType::RangeChoice: {
            double input = evaluateNode(node.child1, x, y, z, noiseSampler);
            if (input >= node.data.rangeChoice.minInclusive && 
                input < node.data.rangeChoice.maxExclusive) {
                return evaluateNode(node.child2, x, y, z, noiseSampler); // whenInRange
            } else {
                return evaluateNode(node.child3, x, y, z, noiseSampler); // whenOutOfRange
            }
        }
        
        case IRNodeType::Spline: {
            return evaluateSpline(node, x, y, z, noiseSampler);
        }
        
        case IRNodeType::WeirdScaled: {
            return evaluateWeirdScaled(node, x, y, z, noiseSampler);
        }
        
        case IRNodeType::ShiftedNoise: {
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
        case IRNodeType::ShiftB: {
            // These return noise values that are used as offsets
            // Vanilla ShiftNoise.compute(x, y, z) = offsetNoise().getValue(x*0.25, y*0.25, z*0.25) * 4.0
            // ShiftA: compute(blockX, 0.0, blockZ) -> getValue(blockX*0.25, 0.0, blockZ*0.25) * 4.0
            // ShiftB: compute(blockZ, blockX, 0.0) -> getValue(blockZ*0.25, blockX*0.25, 0.0) * 4.0
            // Shift:  compute(blockX, blockY, blockZ) -> getValue(blockX*0.25, blockY*0.25, blockZ*0.25) * 4.0
            constexpr double scale = 0.25;
            double sx, sy, sz;
            if (node.type == IRNodeType::Shift) {
                sx = static_cast<double>(x) * scale;
                sy = static_cast<double>(y) * scale;
                sz = static_cast<double>(z) * scale;
            } else if (node.type == IRNodeType::ShiftA) {
                // ShiftA: compute(blockX, 0.0, blockZ)
                sx = static_cast<double>(x) * scale;
                sy = 0.0;
                sz = static_cast<double>(z) * scale;
            } else {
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
        
        case IRNodeType::BlendedNoise: {
            // BlendedNoise uses internal data for evaluation
            uint32_t noiseIdx = node.data.noise.noiseIndex;
            if (noiseIdx < blendedNoiseData.size()) {
                return blendedNoiseData[noiseIdx].compute(x, y, z);
            }
            return 0.0;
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

double DensityIR::evaluateSpline(const IRNode& node, int x, int y, int z,
                                 std::function<double(uint32_t, double, double, double)>& noiseSampler) const {
    uint32_t splineIdx = node.data.spline.splineIndex;
    if (splineIdx >= splines.size()) {
        return 0.0;
    }
    
    // Get coordinate value from child1
    double coord = evaluateNode(node.child1, x, y, z, noiseSampler);
    
    const SplineEntry& spline = splines[splineIdx];
    uint32_t pointCount = spline.pointCount;
    
    if (pointCount == 0) return 0.0;
    
    uint32_t baseOffset = spline.pointOffset;
    
    // Find interval using binary search (or linear for small counts)
    int interval = -1;
    for (uint32_t i = 0; i < pointCount - 1; i++) {
        const SplinePoint& p = splinePoints[baseOffset + i];
        const SplinePoint& pNext = splinePoints[baseOffset + i + 1];
        if (coord >= p.location && coord < pNext.location) {
            interval = static_cast<int>(i);
            break;
        }
    }
    
    // Linear extrapolation for out-of-range values
    if (interval < 0) {
        if (coord < splinePoints[baseOffset].location) {
            // Left extrapolation
            const SplinePoint& p0 = splinePoints[baseOffset];
            double v0 = evaluateNode(p0.valueIndex, x, y, z, noiseSampler);
            return v0 + p0.derivative * (coord - p0.location);
        } else {
            // Right extrapolation
            const SplinePoint& pLast = splinePoints[baseOffset + pointCount - 1];
            double vLast = evaluateNode(pLast.valueIndex, x, y, z, noiseSampler);
            return vLast + pLast.derivative * (coord - pLast.location);
        }
    }
    
    // Hermite cubic interpolation
    const SplinePoint& p0 = splinePoints[baseOffset + interval];
    const SplinePoint& p1 = splinePoints[baseOffset + interval + 1];
    
    float loc0 = p0.location;
    float loc1 = p1.location;
    float intervalSize = loc1 - loc0;
    
    if (intervalSize == 0.0f) {
        return evaluateNode(p0.valueIndex, x, y, z, noiseSampler);
    }
    
    double v0 = evaluateNode(p0.valueIndex, x, y, z, noiseSampler);
    double v1 = evaluateNode(p1.valueIndex, x, y, z, noiseSampler);
    
    float d0 = p0.derivative;
    float d1 = p1.derivative;
    
    double t = (coord - loc0) / intervalSize;
    
    // Hermite basis functions
    // h8 = d0 * h - (v1 - v0)  where h = intervalSize
    // h9 = -d1 * h + (v1 - v0)
    double h8 = d0 * intervalSize - (v1 - v0);
    double h9 = -d1 * intervalSize + (v1 - v0);
    
    // Cubic Hermite: lerp(t, v0, v1) + t * (1-t) * lerp(t, h8, h9)
    return lerp(t, v0, v1) + t * (1.0 - t) * lerp(t, h8, h9);
}

double DensityIR::evaluateWeirdScaled(const IRNode& node, int x, int y, int z,
                                      std::function<double(uint32_t, double, double, double)>& noiseSampler) const {
    // Evaluate input to get rarity value
    double input = evaluateNode(node.child1, x, y, z, noiseSampler);
    
    // Get scale based on mapper type
    double scale;
    if (node.data.weirdScaled.mapperType == 0) {
        // TYPE1 - spaghetti rarity 3D
        scale = getSpaghettiRarity3D(input);
    } else {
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

std::string DensityIR::compileToGLSL() const {
    std::ostringstream ss;
    
    // Shader header
    ss << R"(#version 450
#extension GL_ARB_gpu_shader_fp64 : enable

// Input: block coordinates
layout(local_size_x = 8, local_size_y = 8, local_size_z = 8) in;

// Origin offset for double-precision
layout(std140, binding = 0) uniform Uniforms {
    dvec3 chunkOrigin;    // Chunk origin in world coords (double)
    ivec3 sectionOffset;  // Section offset within chunk
    uint seed;            // World seed
};

// Output buffer
layout(std430, binding = 1) buffer OutputBuffer {
    float densityValues[];
};

// Noise sampling function (placeholder - implement perlin/simplex)
double sampleNoise(uint noiseIdx, dvec3 pos) {
    // TODO: Implement proper noise
    return fract(sin(dot(vec3(pos), vec3(12.9898, 78.233, 45.164))) * 43758.5453);
}

// Main density evaluation function
double evaluateDensity(dvec3 worldPos) {
)";
    
    // Generate node evaluation code
    ss << generateNodeCode(rootIndex, "    ");
    
    ss << R"(}

void main() {
    ivec3 localPos = ivec3(gl_LocalInvocationID);
    ivec3 blockPos = sectionOffset * 16 + localPos;
    
    // Compute double-precision world position
    dvec3 worldPos = chunkOrigin + dvec3(blockPos);
    
    // Evaluate density
    double density = evaluateDensity(worldPos);
    
    // Store result
    uint index = localPos.x + localPos.y * 16 + localPos.z * 256;
    densityValues[index] = float(density);
}
)";
    
    return ss.str();
}

std::string DensityIR::generateNodeCode(uint32_t nodeIdx, const std::string& indent) const {
    if (nodeIdx >= nodes.size()) {
        return indent + "return 0.0;\n";
    }
    
    const auto& node = nodes[nodeIdx];
    std::ostringstream ss;
    
    switch (node.type) {
        case IRNodeType::Constant:
            ss << indent << "return " << node.data.constant.value << "LF;\n";
            break;
            
        case IRNodeType::YClampedGradient:
            ss << indent << "{\n";
            ss << indent << "    double y = worldPos.y;\n";
            ss << indent << "    double t = clamp(y, " 
               << node.data.yGradient.fromY << ".0LF, " 
               << node.data.yGradient.toY << ".0LF);\n";
            ss << indent << "    double range = " 
               << (node.data.yGradient.toY - node.data.yGradient.fromY) << ".0LF;\n";
            ss << indent << "    double ratio = (t - " << node.data.yGradient.fromY << ".0LF) / range;\n";
            ss << indent << "    return " << node.data.yGradient.fromValue << "LF + ratio * "
               << (node.data.yGradient.toValue - node.data.yGradient.fromValue) << "LF;\n";
            ss << indent << "}\n";
            break;
            
        case IRNodeType::Noise:
            ss << indent << "return sampleNoise(" << node.data.noise.noiseIndex << "u, worldPos * dvec3("
               << node.data.noise.xzScale << "LF, "
               << node.data.noise.yScale << "LF, "
               << node.data.noise.xzScale << "LF));\n";
            break;
            
        case IRNodeType::BlendAlpha:
            ss << indent << "return 1.0LF;\n";
            break;
            
        case IRNodeType::BlendOffset:
            ss << indent << "return 0.0LF;\n";
            break;
            
        // Unary operators will use inline functions
        case IRNodeType::Abs:
        case IRNodeType::Square:
        case IRNodeType::Cube:
        case IRNodeType::HalfNegative:
        case IRNodeType::QuarterNegative:
        case IRNodeType::Squeeze:
        case IRNodeType::Clamp:
            ss << indent << "// Unary op node " << static_cast<int>(node.type) << "\n";
            ss << indent << "return evaluateNode" << nodeIdx << "(worldPos);\n";
            break;
            
        default:
            ss << indent << "return 0.0LF; // TODO: node type " << static_cast<int>(node.type) << "\n";
            break;
    }
    
    return ss.str();
}

std::string DensityIR::compileToHLSL() const {
    // TODO: Implement HLSL compilation
    return "// HLSL not yet implemented\n";
}

// =============================================================================
// Function Registry
// =============================================================================

void DensityFunctionRegistry::registerFunction(const std::string& name, std::unique_ptr<DensityIR> ir) {
    uint32_t id = getOrCreateId(name);
    if (id >= functions_.size()) {
        functions_.resize(id + 1);
    }
    functions_[id] = std::move(ir);
}

const DensityIR* DensityFunctionRegistry::getFunction(const std::string& name) const {
    auto it = nameToId_.find(name);
    if (it == nameToId_.end()) return nullptr;
    return getFunction(it->second);
}

const DensityIR* DensityFunctionRegistry::getFunction(uint32_t id) const {
    if (id >= functions_.size()) return nullptr;
    return functions_[id].get();
}

uint32_t DensityFunctionRegistry::getOrCreateId(const std::string& name) {
    auto it = nameToId_.find(name);
    if (it != nameToId_.end()) {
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
template<typename T>
static T readValue(const uint8_t* data, size_t& offset) {
    T value;
    std::memcpy(&value, data + offset, sizeof(T));
    offset += sizeof(T);
    return value;
}

void DensityIR::parseNoiseData(const uint8_t* data, size_t size, uint32_t noiseOffset, uint32_t noiseCount) {
    noiseData.resize(noiseCount);
    size_t offset = noiseOffset;
    
    for (uint32_t i = 0; i < noiseCount; i++) {
        if (offset + 32 > size) break;  // Minimum size for NormalNoiseData header
        
        NormalNoiseData& nnd = noiseData[i];
        nnd.xzScale = readValue<double>(data, offset);
        nnd.yScale = readValue<double>(data, offset);
        nnd.valueFactor = readValue<double>(data, offset);
        nnd.maxValue = readValue<double>(data, offset);
        
        // Read first PerlinNoise
        auto readPerlin = [&](PerlinNoiseData& pnd) {
            if (offset + 24 > size) return;
            
            pnd.firstOctave = readValue<int32_t>(data, offset);
            pnd.octaveCount = readValue<int32_t>(data, offset);
            pnd.lowestFreqInputFactor = readValue<double>(data, offset);
            pnd.lowestFreqValueFactor = readValue<double>(data, offset);
            
            // Read amplitudes
            pnd.amplitudes.resize(pnd.octaveCount);
            for (int32_t j = 0; j < pnd.octaveCount; j++) {
                if (offset + 8 > size) break;
                pnd.amplitudes[j] = readValue<double>(data, offset);
            }
            
            // Read validity flags
            std::vector<uint8_t> validFlags(pnd.octaveCount);
            for (int32_t j = 0; j < pnd.octaveCount; j++) {
                if (offset + 1 > size) break;
                validFlags[j] = readValue<uint8_t>(data, offset);
            }
            
            // Align to 8 bytes
            int padBytes = (8 - (pnd.octaveCount % 8)) % 8;
            offset += padBytes;
            
            // Read octave data
            pnd.octaves.resize(pnd.octaveCount);
            for (int32_t j = 0; j < pnd.octaveCount; j++) {
                if (validFlags[j] && offset + 280 <= size) {
                    ImprovedNoiseOctave& oct = pnd.octaves[j];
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

void DensityIR::parseBlendedNoiseData(const uint8_t* data, size_t size, uint32_t blendedOffset, uint32_t count) {
    size_t offset = blendedOffset;
    
    // Helper to read PerlinNoise data
    auto readPerlin = [&](PerlinNoiseData& pnd) {
        if (offset + 24 > size) return;
        
        pnd.firstOctave = readValue<int32_t>(data, offset);
        pnd.octaveCount = readValue<int32_t>(data, offset);
        pnd.lowestFreqInputFactor = readValue<double>(data, offset);
        pnd.lowestFreqValueFactor = readValue<double>(data, offset);
        
        // Read amplitudes
        pnd.amplitudes.resize(pnd.octaveCount);
        for (int32_t j = 0; j < pnd.octaveCount; j++) {
            if (offset + 8 > size) break;
            pnd.amplitudes[j] = readValue<double>(data, offset);
        }
        
        // Read validity flags
        std::vector<uint8_t> validFlags(pnd.octaveCount);
        for (int32_t j = 0; j < pnd.octaveCount; j++) {
            if (offset + 1 > size) break;
            validFlags[j] = readValue<uint8_t>(data, offset);
        }
        
        // Align to 8 bytes
        int padBytes = (8 - (pnd.octaveCount % 8)) % 8;
        offset += padBytes;
        
        // Read octave data
        pnd.octaves.resize(pnd.octaveCount);
        for (int32_t j = 0; j < pnd.octaveCount; j++) {
            if (validFlags[j] && offset + 280 <= size) {
                ImprovedNoiseOctave& oct = pnd.octaves[j];
                std::memcpy(oct.permutation, data + offset, 256);
                offset += 256;
                oct.xo = readValue<double>(data, offset);
                oct.yo = readValue<double>(data, offset);
                oct.zo = readValue<double>(data, offset);
            }
        }
    };
    
    for (uint32_t i = 0; i < count; i++) {
        if (offset + 4 > size) break;
        
        // Read noise index for this BlendedNoise
        uint32_t noiseIdx = readValue<uint32_t>(data, offset);
        
        // Ensure blendedNoiseData is large enough
        if (noiseIdx >= blendedNoiseData.size()) {
            blendedNoiseData.resize(noiseIdx + 1);
        }
        
        BlendedNoiseData& bnd = blendedNoiseData[noiseIdx];
        
        // Read scale parameters (64 bytes = 8 doubles)
        if (offset + 64 > size) break;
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
static double grad(int hash, double x, double y, double z) {
    int h = hash & 15;
    double u = h < 8 ? x : y;
    double v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
    return ((h & 1) == 0 ? u : -u) + ((h & 2) == 0 ? v : -v);
}

// Smooth interpolation
static double smoothstep(double t) {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

// Linear interpolation for Perlin noise
static double perlinLerp(double t, double a, double b) {
    return a + t * (b - a);
}

double ImprovedNoiseOctave::sample(double x, double y, double z) const {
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
    int A  = permutation[X] + Y;
    int AA = permutation[A & 255] + Z;
    int AB = permutation[(A + 1) & 255] + Z;
    int B  = permutation[(X + 1) & 255] + Y;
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

double ImprovedNoiseOctave::sampleWithYScale(double x, double y, double z, double yScale, double yMax) const {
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
    if (yScale != 0.0) {
        double d7 = (yMax >= 0.0 && yMax < deltaY) ? yMax : deltaY;
        d6 = std::floor(d7 / yScale + 1.0E-7) * yScale;
    }
    
    // weirdDeltaY is used for gradient computation, but deltaY is used for smoothstep
    double weirdDeltaY = deltaY - d6;
    
    // Smoothstep uses original deltaY, NOT weirdDeltaY
    double u = smoothstep(deltaX);
    double v = smoothstep(deltaY);  // Original deltaY for interpolation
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

double PerlinNoiseData::getValue(double x, double y, double z) const {
    if (octaveCount == 0) return 0.0;
    
    double value = 0.0;
    double inputF = lowestFreqInputFactor;
    double valueF = lowestFreqValueFactor;
    
    for (int32_t i = 0; i < octaveCount; i++) {
        if (i < static_cast<int32_t>(amplitudes.size()) && amplitudes[i] != 0.0 &&
            i < static_cast<int32_t>(octaves.size())) {
            double noise = octaves[i].sample(x * inputF, y * inputF, z * inputF);
            value += amplitudes[i] * valueF * noise;
        }
        inputF *= 2.0;
        valueF /= 2.0;
    }
    
    return value;
}

// INPUT_FACTOR from NormalNoise.java
static constexpr double NORMAL_NOISE_INPUT_FACTOR = 1.0181268882175227;

double NormalNoiseData::getValue(double x, double y, double z) const {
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

double DensityIR::sampleNoise(uint32_t noiseIdx, double x, double y, double z) const {
    if (noiseIdx >= noiseData.size()) {
        return 0.0;
    }
    return noiseData[noiseIdx].getValue(x, y, z);
}

// =============================================================================
// BlendedNoise Evaluation
// =============================================================================

namespace {
    // PerlinNoise.wrap() - prevents precision issues at large coordinates
    inline double perlinWrap(double value) {
        constexpr double ROUND_OFF = 3.3554432E7;
        return value - std::floor(value / ROUND_OFF + 0.5) * ROUND_OFF;
    }
}

double BlendedNoiseData::compute(int blockX, int blockY, int blockZ) const {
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
    
    for (int i = 0; i < 8; i++) {
        // Reverse index to match Java's getOctaveNoise() behavior
        // getOctaveNoise(i) returns noiseLevels[length - 1 - i]
        int octIdx = mainOctaveCount - 1 - i;
        if (octIdx >= 0 && octIdx < mainOctaveCount && 
            octIdx < static_cast<int>(mainNoise.octaves.size()) &&
            octIdx < static_cast<int>(mainNoise.amplitudes.size()) &&
            mainNoise.amplitudes[octIdx] != 0.0) {  // Check amplitude to verify octave validity
            // Use sampleWithYScale which correctly separates weirdDeltaY for gradient
            // and original deltaY for smoothstep interpolation
            double noiseVal = mainNoise.octaves[octIdx].sampleWithYScale(
                perlinWrap(d3 * d11),
                perlinWrap(d4 * d11),
                perlinWrap(d5 * d11),
                d7 * d11,      // yScale
                d4 * d11       // yMax
            );
            d10 += noiseVal / d11;
        }
        d11 /= 2.0;
    }
    
    // Interpolation factor from main noise
    double d16 = (d10 / 10.0 + 1.0) / 2.0;
    bool flag1 = d16 >= 1.0;  // Skip minLimit if interpolation is 1.0
    bool flag2 = d16 <= 0.0;  // Skip maxLimit if interpolation is 0.0
    
    // Sample limit noises (16 octaves each)
    double d8 = 0.0;  // minLimit
    double d9 = 0.0;  // maxLimit
    d11 = 1.0;
    int minLimitOctaveCount = static_cast<int>(minLimitNoise.octaveCount);
    int maxLimitOctaveCount = static_cast<int>(maxLimitNoise.octaveCount);
    
    for (int j = 0; j < 16; j++) {
        double d12 = perlinWrap(d0 * d11);
        double d13 = perlinWrap(d1 * d11);
        double d14 = perlinWrap(d2 * d11);
        double d15 = d6 * d11;
        
        // Sample minLimitNoise if needed
        if (!flag1) {
            // Reverse index to match Java's getOctaveNoise() behavior
            int octIdx = minLimitOctaveCount - 1 - j;
            if (octIdx >= 0 && octIdx < minLimitOctaveCount && 
                octIdx < static_cast<int>(minLimitNoise.octaves.size()) &&
                octIdx < static_cast<int>(minLimitNoise.amplitudes.size()) &&
                minLimitNoise.amplitudes[octIdx] != 0.0) {  // Check amplitude to verify octave validity
                // Use sampleWithYScale for correct yScale handling
                double noiseVal = minLimitNoise.octaves[octIdx].sampleWithYScale(
                    d12, d13, d14,
                    d15,        // yScale
                    d1 * d11    // yMax
                );
                d8 += noiseVal / d11;
            }
        }
        
        // Sample maxLimitNoise if needed
        if (!flag2) {
            // Reverse index to match Java's getOctaveNoise() behavior
            int octIdx = maxLimitOctaveCount - 1 - j;
            if (octIdx >= 0 && octIdx < maxLimitOctaveCount && 
                octIdx < static_cast<int>(maxLimitNoise.octaves.size()) &&
                octIdx < static_cast<int>(maxLimitNoise.amplitudes.size()) &&
                maxLimitNoise.amplitudes[octIdx] != 0.0) {  // Check amplitude to verify octave validity
                // Use sampleWithYScale for correct yScale handling
                double noiseVal = maxLimitNoise.octaves[octIdx].sampleWithYScale(
                    d12, d13, d14,
                    d15,        // yScale
                    d1 * d11    // yMax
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

namespace {
    // Gradient vectors for simplex noise (same as Minecraft)
    constexpr int SIMPLEX_GRADIENT[16][3] = {
        {1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0},
        {1, 0, 1}, {-1, 0, 1}, {1, 0, -1}, {-1, 0, -1},
        {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1},
        {1, 1, 0}, {0, -1, 1}, {-1, 1, 0}, {0, -1, -1}
    };
    
    constexpr double SQRT_3 = 1.7320508075688772;
    constexpr double F2 = 0.5 * (SQRT_3 - 1.0);  // ~0.366
    constexpr double G2 = (3.0 - SQRT_3) / 6.0;  // ~0.211
    
    inline double simplexDot(const int* gradient, double x, double y, double z) {
        return gradient[0] * x + gradient[1] * y + gradient[2] * z;
    }
}

double SimplexNoiseData::getCornerNoise3D(int gradientIndex, double x, double y, double z, double offset) const {
    double d1 = offset - x * x - y * y - z * z;
    if (d1 < 0.0) {
        return 0.0;
    }
    d1 *= d1;
    return d1 * d1 * simplexDot(SIMPLEX_GRADIENT[gradientIndex], x, y, z);
}

double SimplexNoiseData::getValue(double x, double y) const {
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
    if (x0 > y0) {
        i1 = 1;
        j1 = 0;
    } else {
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

// =============================================================================
// EndIsland Implementation
// =============================================================================

float EndIslandData::getHeightValue(int x, int z) const {
    int i = x / 2;
    int j = z / 2;
    int k = x % 2;
    int l = z % 2;
    
    // Base value: distance from center
    float f = 100.0f - std::sqrt(static_cast<float>(x * x + z * z)) * 8.0f;
    f = std::clamp(f, -100.0f, 80.0f);
    
    // Check surrounding 25x25 grid for islands
    for (int i1 = -12; i1 <= 12; i1++) {
        for (int j1 = -12; j1 <= 12; j1++) {
            int64_t k1 = static_cast<int64_t>(i + i1);
            int64_t l1 = static_cast<int64_t>(j + j1);
            
            // Skip if too close to center or noise above threshold
            if (k1 * k1 + l1 * l1 > 4096L && 
                islandNoise.getValue(static_cast<double>(k1), static_cast<double>(l1)) < -0.9) {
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

double EndIslandData::compute(int blockX, int blockZ) const {
    // Match Minecraft's EndIslandDensityFunction.compute()
    // It divides block coordinates by 8 before calling getHeightValue
    return (static_cast<double>(getHeightValue(blockX / 8, blockZ / 8)) - 8.0) / 128.0;
}

// =============================================================================
// EndIsland Data Parsing
// =============================================================================

void DensityIR::parseEndIslandData(const uint8_t* data, size_t size, uint32_t offset, uint32_t count) {
    // Each EndIslandData contains:
    // - 512 int32_t permutation values (2048 bytes)
    // - 3 double values: xo, yo, zo (24 bytes)
    // Total: 2072 bytes per entry
    constexpr size_t ENTRY_SIZE = 512 * sizeof(int32_t) + 3 * sizeof(double);
    
    if (offset + count * ENTRY_SIZE > size) {
        throw std::runtime_error("DensityIR: Buffer too small for EndIsland data");
    }
    
    endIslandData.resize(count);
    const uint8_t* ptr = data + offset;
    
    for (uint32_t i = 0; i < count; i++) {
        auto& entry = endIslandData[i];
        
        // Read permutation table (512 int32_t values)
        const int32_t* permPtr = reinterpret_cast<const int32_t*>(ptr);
        for (int j = 0; j < 512; j++) {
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

} // namespace generator
} // namespace crust