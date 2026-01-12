/**
 * @file gpu_data_packer.cpp
 * @brief GPU 数据打包器实现
 * 
 * 将 DensityIR 中的数据转换为 GPU 可用格式
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/gpu_data_layout.h"
#include "generator/density_ir.h"
#include <cstring>
#include <cmath>

namespace crust {
namespace gpu {

using namespace generator;

// ============================================================================
// 坐标参数打包
// ============================================================================

GpuCoordParams GpuDataPacker::packCoordParams(int sectionX, int sectionY, int sectionZ) {
    GpuCoordParams params = {};
    
    // Section 世界坐标 (整数)
    params.sectionWorldPosX = sectionX;
    params.sectionWorldPosY = sectionY;
    params.sectionWorldPosZ = sectionZ;
    
    // 模拟双精度 - 对于整数坐标，absInt = coord, absFrac = 0
    // 真实使用时，CPU 可能会传入带小数的世界坐标
    params.absIntX = sectionX;
    params.absIntY = sectionY;
    params.absIntZ = sectionZ;
    
    params.absFracX = 0.0f;
    params.absFracY = 0.0f;
    params.absFracZ = 0.0f;
    
    return params;
}

// ============================================================================
// 噪声数据打包 - NormalNoise 支持 (完整多八度采样)
// ============================================================================

std::vector<uint8_t> GpuDataPacker::packNoiseData(const DensityIR& ir) {
    std::vector<uint8_t> result;
    
    if (ir.noiseData.empty()) {
        // 空数据 - 只返回最小的头部
        result.resize(sizeof(GpuNoiseDataHeader), 0);
        return result;
    }
    
    // 统计数量
    uint32_t normalNoiseCount = static_cast<uint32_t>(ir.noiseData.size());
    uint32_t totalOctaveCount = 0;
    
    for (const auto& normalNoise : ir.noiseData) {
        totalOctaveCount += static_cast<uint32_t>(normalNoise.first.octaves.size());
        totalOctaveCount += static_cast<uint32_t>(normalNoise.second.octaves.size());
    }
    
    // === SoA 布局计算 ===
    // Header (32 bytes)
    // └─ GpuNormalNoiseDef[normalNoiseCount]   (80 bytes each)
    // └─ GpuPerlinOctaveMeta[octaveCount]      (16 bytes each)
    // └─ GpuOctavePermTable[octaveCount]       (1024 bytes each)
    
    size_t headerSize = sizeof(GpuNoiseDataHeader);
    size_t defArraySize = normalNoiseCount * sizeof(GpuNormalNoiseDef);
    size_t metaArraySize = totalOctaveCount * sizeof(GpuPerlinOctaveMeta);
    size_t permArraySize = totalOctaveCount * sizeof(GpuOctavePermTable);
    
    size_t defArrayOffset = headerSize;
    size_t metaArrayOffset = defArrayOffset + defArraySize;
    // 确保 16 字节对齐
    metaArrayOffset = (metaArrayOffset + 15) & ~15;
    size_t permArrayOffset = metaArrayOffset + metaArraySize;
    permArrayOffset = (permArrayOffset + 15) & ~15;
    
    size_t totalSize = permArrayOffset + permArraySize;
    result.resize(totalSize, 0);
    
    // 写入头部
    GpuNoiseDataHeader* header = reinterpret_cast<GpuNoiseDataHeader*>(result.data());
    header->normalNoiseCount = normalNoiseCount;
    header->octaveCount = totalOctaveCount;
    header->defArrayOffset = static_cast<uint32_t>(defArrayOffset);
    header->metaArrayOffset = static_cast<uint32_t>(metaArrayOffset);
    header->permArrayOffset = static_cast<uint32_t>(permArrayOffset);
    
    // 获取数组指针
    GpuNormalNoiseDef* defs = reinterpret_cast<GpuNormalNoiseDef*>(
        result.data() + defArrayOffset);
    GpuPerlinOctaveMeta* metas = reinterpret_cast<GpuPerlinOctaveMeta*>(
        result.data() + metaArrayOffset);
    GpuOctavePermTable* perms = reinterpret_cast<GpuOctavePermTable*>(
        result.data() + permArrayOffset);
    
    uint32_t currentOctaveOffset = 0;
    
    for (uint32_t i = 0; i < normalNoiseCount; i++) {
        const auto& normalNoise = ir.noiseData[i];
        GpuNormalNoiseDef& def = defs[i];
        
        // === First PerlinNoise ===
        def.first.octaveOffset = currentOctaveOffset;
        def.first.octaveCount = static_cast<uint32_t>(normalNoise.first.octaves.size());
        def.first.firstOctave = normalNoise.first.firstOctave;
        def.first.lowestFreqInputFactor = static_cast<float>(normalNoise.first.lowestFreqInputFactor);
        def.first.lowestFreqValueFactor = static_cast<float>(normalNoise.first.lowestFreqValueFactor);
        
        // 写入 first 的所有八度 (SoA)
        for (size_t j = 0; j < normalNoise.first.octaves.size(); j++) {
            const auto& octave = normalNoise.first.octaves[j];
            uint32_t idx = currentOctaveOffset++;
            
            // Meta (SoA)
            metas[idx].xo = static_cast<float>(octave.xo);
            metas[idx].yo = static_cast<float>(octave.yo);
            metas[idx].zo = static_cast<float>(octave.zo);
            metas[idx].amplitude = (j < normalNoise.first.amplitudes.size()) 
                ? static_cast<float>(normalNoise.first.amplitudes[j]) : 0.0f;
            
            // Perm (SoA) - 只需要 256 项，shader 用 & 0xFF
            for (int k = 0; k < 256; k++) {
                perms[idx].perm[k] = static_cast<int32_t>(octave.permutation[k]);
            }
        }
        
        // === Second PerlinNoise ===
        def.second.octaveOffset = currentOctaveOffset;
        def.second.octaveCount = static_cast<uint32_t>(normalNoise.second.octaves.size());
        def.second.firstOctave = normalNoise.second.firstOctave;
        def.second.lowestFreqInputFactor = static_cast<float>(normalNoise.second.lowestFreqInputFactor);
        def.second.lowestFreqValueFactor = static_cast<float>(normalNoise.second.lowestFreqValueFactor);
        
        // 写入 second 的所有八度 (SoA)
        for (size_t j = 0; j < normalNoise.second.octaves.size(); j++) {
            const auto& octave = normalNoise.second.octaves[j];
            uint32_t idx = currentOctaveOffset++;
            
            metas[idx].xo = static_cast<float>(octave.xo);
            metas[idx].yo = static_cast<float>(octave.yo);
            metas[idx].zo = static_cast<float>(octave.zo);
            metas[idx].amplitude = (j < normalNoise.second.amplitudes.size())
                ? static_cast<float>(normalNoise.second.amplitudes[j]) : 0.0f;
            
            for (int k = 0; k < 256; k++) {
                perms[idx].perm[k] = static_cast<int32_t>(octave.permutation[k]);
            }
        }
        
        // 归一化因子
        def.valueFactor = static_cast<float>(normalNoise.valueFactor);
    }
    
    return result;
}

// ============================================================================
// 样条数据打包
// ============================================================================

std::vector<uint8_t> GpuDataPacker::packSplineData(const DensityIR& ir) {
    std::vector<uint8_t> result;
    
    if (ir.splines.empty()) {
        return result;
    }
    
    uint32_t splineCount = static_cast<uint32_t>(ir.splines.size());
    uint32_t pointCount = static_cast<uint32_t>(ir.splinePoints.size());
    
    // 计算大小
    size_t headerSize = sizeof(GpuSplineDataHeader);
    size_t entriesSize = splineCount * sizeof(GpuSplineEntry);
    size_t pointsSize = pointCount * sizeof(GpuSplinePoint);
    
    result.resize(headerSize + entriesSize + pointsSize);
    
    // 写入头部
    GpuSplineDataHeader* header = reinterpret_cast<GpuSplineDataHeader*>(result.data());
    header->splineCount = splineCount;
    header->pointCount = pointCount;
    
    // 写入样条条目
    GpuSplineEntry* entries = reinterpret_cast<GpuSplineEntry*>(
        result.data() + headerSize);
    
    for (uint32_t i = 0; i < splineCount; i++) {
        entries[i].pointOffset = ir.splines[i].pointOffset;
        entries[i].pointCount = ir.splines[i].pointCount;
    }
    
    // 写入样条点
    // 注意：IR 中的 SplinePoint.valueIndex 是节点索引，不是值
    // GPU 端需要在 shader 中处理这个
    GpuSplinePoint* points = reinterpret_cast<GpuSplinePoint*>(
        result.data() + headerSize + entriesSize);
    
    for (uint32_t i = 0; i < pointCount; i++) {
        points[i].location = ir.splinePoints[i].location;
        points[i].derivative = ir.splinePoints[i].derivative;
        // value 需要在运行时计算，这里存 0
        points[i].value = 0.0f;
    }
    
    return result;
}

// ============================================================================
// BlendedNoise 数据打包
// ============================================================================

std::vector<uint8_t> GpuDataPacker::packBlendedNoiseData(const DensityIR& ir) {
    std::vector<uint8_t> result;
    
    if (ir.blendedNoiseData.empty()) {
        return result;
    }
    
    // 对于每个 BlendedNoise 实例，我们需要打包:
    // - 头部参数
    // - minLimitNoise (16 octaves)
    // - maxLimitNoise (16 octaves)
    // - mainNoise (8 octaves)
    // 注意: 只打包有效的 BlendedNoise 数据，跳过空条目
    
    for (const auto& bn : ir.blendedNoiseData) {
        // 跳过空的 BlendedNoise 数据
        if (bn.minLimitNoise.octaves.empty() && 
            bn.maxLimitNoise.octaves.empty() && 
            bn.mainNoise.octaves.empty()) {
            continue;
        }
        
        // 计算八度数量
        uint32_t minOctaves = static_cast<uint32_t>(bn.minLimitNoise.octaves.size());
        uint32_t maxOctaves = static_cast<uint32_t>(bn.maxLimitNoise.octaves.size());
        uint32_t mainOctaves = static_cast<uint32_t>(bn.mainNoise.octaves.size());
        
        size_t headerSize = sizeof(GpuBlendedNoiseHeader);
        size_t octaveSize = sizeof(GpuBlendedNoiseOctave);
        size_t totalOctaves = minOctaves + maxOctaves + mainOctaves;
        size_t blockSize = headerSize + totalOctaves * octaveSize;
        
        size_t offset = result.size();
        result.resize(offset + blockSize);
        
        // 写入头部
        GpuBlendedNoiseHeader* header = reinterpret_cast<GpuBlendedNoiseHeader*>(
            result.data() + offset);
        
        header->xzMultiplier = static_cast<float>(bn.xzMultiplier);
        header->yMultiplier = static_cast<float>(bn.yMultiplier);
        header->xzFactor = static_cast<float>(bn.xzFactor);
        header->yFactor = static_cast<float>(bn.yFactor);
        header->smearScaleMultiplier = static_cast<float>(bn.smearScaleMultiplier);
        header->maxValue = static_cast<float>(bn.maxValue);
        header->minLimitOctaveCount = minOctaves;
        header->maxLimitOctaveCount = maxOctaves;
        header->mainOctaveCount = mainOctaves;
        
        // 写入八度数据
        GpuBlendedNoiseOctave* octaves = reinterpret_cast<GpuBlendedNoiseOctave*>(
            result.data() + offset + headerSize);
        
        uint32_t idx = 0;
        
        // minLimitNoise octaves
        for (size_t i = 0; i < minOctaves; i++) {
            const auto& src = bn.minLimitNoise.octaves[i];
            GpuBlendedNoiseOctave& dst = octaves[idx++];
            
            for (int j = 0; j < 256; j++) {
                dst.permutation[j] = static_cast<int32_t>(src.permutation[j]);
                dst.permutation[j + 256] = dst.permutation[j];
            }
            
            dst.xo = static_cast<float>(src.xo);
            dst.yo = static_cast<float>(src.yo);
            dst.zo = static_cast<float>(src.zo);
            dst.amplitude = (i < bn.minLimitNoise.amplitudes.size()) ?
                static_cast<float>(bn.minLimitNoise.amplitudes[i]) : 0.0f;
        }
        
        // maxLimitNoise octaves
        for (size_t i = 0; i < maxOctaves; i++) {
            const auto& src = bn.maxLimitNoise.octaves[i];
            GpuBlendedNoiseOctave& dst = octaves[idx++];
            
            for (int j = 0; j < 256; j++) {
                dst.permutation[j] = static_cast<int32_t>(src.permutation[j]);
                dst.permutation[j + 256] = dst.permutation[j];
            }
            
            dst.xo = static_cast<float>(src.xo);
            dst.yo = static_cast<float>(src.yo);
            dst.zo = static_cast<float>(src.zo);
            dst.amplitude = (i < bn.maxLimitNoise.amplitudes.size()) ?
                static_cast<float>(bn.maxLimitNoise.amplitudes[i]) : 0.0f;
        }
        
        // mainNoise octaves
        for (size_t i = 0; i < mainOctaves; i++) {
            const auto& src = bn.mainNoise.octaves[i];
            GpuBlendedNoiseOctave& dst = octaves[idx++];
            
            for (int j = 0; j < 256; j++) {
                dst.permutation[j] = static_cast<int32_t>(src.permutation[j]);
                dst.permutation[j + 256] = dst.permutation[j];
            }
            
            dst.xo = static_cast<float>(src.xo);
            dst.yo = static_cast<float>(src.yo);
            dst.zo = static_cast<float>(src.zo);
            dst.amplitude = (i < bn.mainNoise.amplitudes.size()) ?
                static_cast<float>(bn.mainNoise.amplitudes[i]) : 0.0f;
        }
    }
    
    return result;
}

// ============================================================================
// EndIslandNoise 数据打包 (末地岛屿噪声)
// ============================================================================

std::vector<uint8_t> GpuDataPacker::packEndIslandNoiseData(const DensityIR& ir) {
    std::vector<uint8_t> result;
    
    if (ir.endIslandData.empty()) {
        return result;
    }
    
    uint32_t instanceCount = static_cast<uint32_t>(ir.endIslandData.size());
    
    // 布局: DataHeader (16 bytes) + GpuEndIslandInstance[] (每个 1048 bytes)
    // GpuEndIslandInstance: int32_t perm[256] + float xo,yo,zo + padding
    constexpr size_t PERM_SIZE = 256 * sizeof(int32_t);  // 1024 bytes
    constexpr size_t INSTANCE_SIZE = 1040;  // 对齐到 16 字节 (1024 + 12 + 4pad)
    
    size_t dataHeaderSize = 16;  // 简单头部: instanceCount + padding
    size_t totalSize = dataHeaderSize + instanceCount * INSTANCE_SIZE;
    
    result.resize(totalSize, 0);
    
    // 写入头部
    uint32_t* header = reinterpret_cast<uint32_t*>(result.data());
    header[0] = instanceCount;
    header[1] = static_cast<uint32_t>(dataHeaderSize);  // 数据起始偏移
    header[2] = 0;  // reserved
    header[3] = 0;  // reserved
    
    // 写入每个实例
    for (uint32_t i = 0; i < instanceCount; i++) {
        const auto& island = ir.endIslandData[i];
        uint8_t* instancePtr = result.data() + dataHeaderSize + i * INSTANCE_SIZE;
        
        // 写入 permutation (只使用前 256 项)
        int32_t* perm = reinterpret_cast<int32_t*>(instancePtr);
        for (int j = 0; j < 256; j++) {
            perm[j] = island.islandNoise.permutation[j];
        }
        
        // 写入 xo, yo, zo (转为 float)
        float* offsets = reinterpret_cast<float*>(instancePtr + PERM_SIZE);
        offsets[0] = static_cast<float>(island.islandNoise.xo);
        offsets[1] = static_cast<float>(island.islandNoise.yo);
        offsets[2] = static_cast<float>(island.islandNoise.zo);
        offsets[3] = 0.0f;  // padding
    }
    
    return result;
}

// ============================================================================
// PerlinSimplexNoise 数据打包 (装饰阶段噪声)
// ============================================================================

std::vector<uint8_t> GpuDataPacker::packPerlinSimplexNoiseData(const DensityIR& ir) {
    std::vector<uint8_t> result;
    
    if (ir.perlinSimplexData.empty()) {
        return result;
    }
    
    // 统计总八度数 (只计算有效的八度)
    uint32_t instanceCount = static_cast<uint32_t>(ir.perlinSimplexData.size());
    uint32_t totalOctaveCount = 0;
    
    for (const auto& ps : ir.perlinSimplexData) {
        for (int i = 0; i < ps.octaveCount && i < PerlinSimplexNoiseData::MAX_OCTAVES; i++) {
            if (ps.octaveValid[i]) {
                totalOctaveCount++;
            }
        }
    }
    
    // 计算布局
    size_t headerSize = sizeof(GpuPerlinSimplexDataHeader);
    size_t instanceHeadersSize = instanceCount * sizeof(GpuPerlinSimplexHeader);
    size_t octaveArraySize = totalOctaveCount * sizeof(GpuSimplexOctave);
    
    size_t headerArrayOffset = headerSize;
    size_t octaveArrayOffset = headerArrayOffset + instanceHeadersSize;
    octaveArrayOffset = (octaveArrayOffset + 15) & ~15; // 16 字节对齐
    
    size_t totalSize = octaveArrayOffset + octaveArraySize;
    result.resize(totalSize, 0);
    
    // 写入数据头部
    auto* dataHeader = reinterpret_cast<GpuPerlinSimplexDataHeader*>(result.data());
    dataHeader->instanceCount = instanceCount;
    dataHeader->totalOctaveCount = totalOctaveCount;
    dataHeader->headerArrayOffset = static_cast<uint32_t>(headerArrayOffset);
    dataHeader->octaveArrayOffset = static_cast<uint32_t>(octaveArrayOffset);
    
    // 获取指针
    auto* instanceHeaders = reinterpret_cast<GpuPerlinSimplexHeader*>(
        result.data() + headerArrayOffset);
    auto* octaves = reinterpret_cast<GpuSimplexOctave*>(
        result.data() + octaveArrayOffset);
    
    uint32_t currentOctaveOffset = 0;
    
    for (uint32_t i = 0; i < instanceCount; i++) {
        const auto& ps = ir.perlinSimplexData[i];
        auto& header = instanceHeaders[i];
        
        header.highestFreqInputFactor = static_cast<float>(ps.highestFreqInputFactor);
        header.highestFreqValueFactor = static_cast<float>(ps.highestFreqValueFactor);
        header.octaveCount = static_cast<uint32_t>(ps.octaveCount);
        header.octaveArrayOffset = currentOctaveOffset;
        
        // 构建有效八度掩码
        uint32_t validMask = 0;
        for (int j = 0; j < ps.octaveCount && j < PerlinSimplexNoiseData::MAX_OCTAVES; j++) {
            if (ps.octaveValid[j]) {
                validMask |= (1u << j);
            }
        }
        header.octaveValidMask = validMask;
        
        // 写入有效八度数据
        for (int j = 0; j < ps.octaveCount && j < PerlinSimplexNoiseData::MAX_OCTAVES; j++) {
            if (!ps.octaveValid[j]) continue;
            
            const auto& srcOctave = ps.octaves[j];
            auto& dstOctave = octaves[currentOctaveOffset++];
            
            // 复制 permutation (只需要 256 项)
            for (int k = 0; k < 256; k++) {
                dstOctave.permutation[k] = static_cast<int32_t>(srcOctave.permutation[k]);
            }
            
            dstOctave.xo = static_cast<float>(srcOctave.xo);
            dstOctave.yo = static_cast<float>(srcOctave.yo);
        }
    }
    
    return result;
}

// ============================================================================
// Beardifier 数据打包 (per-chunk 动态数据)
// ============================================================================

std::vector<uint8_t> packBeardifierData(
    const GpuBeardifierPiece* pieces, uint32_t pieceCount,
    const GpuJigsawJunction* junctions, uint32_t junctionCount,
    int32_t chunkMinBlockX, int32_t chunkMinBlockZ)
{
    // 计算布局偏移
    const uint32_t headerSize = sizeof(GpuBeardifierHeader);  // 32 bytes
    const uint32_t pieceArrayOffset = headerSize;
    const uint32_t pieceArraySize = pieceCount * sizeof(GpuBeardifierPiece);
    const uint32_t junctionArrayOffset = pieceArrayOffset + pieceArraySize;
    const uint32_t junctionArraySize = junctionCount * sizeof(GpuJigsawJunction);
    const uint32_t totalSize = junctionArrayOffset + junctionArraySize;
    
    // 分配缓冲区
    std::vector<uint8_t> result(totalSize);
    
    // 写入头部
    GpuBeardifierHeader* header = reinterpret_cast<GpuBeardifierHeader*>(result.data());
    header->pieceCount = pieceCount;
    header->junctionCount = junctionCount;
    header->pieceArrayOffset = pieceArrayOffset;
    header->junctionArrayOffset = junctionArrayOffset;
    header->chunkMinBlockX = chunkMinBlockX;
    header->chunkMinBlockZ = chunkMinBlockZ;
    
    // 写入结构件数据
    if (pieceCount > 0 && pieces != nullptr) {
        memcpy(result.data() + pieceArrayOffset, pieces, pieceArraySize);
    }
    
    // 写入 Jigsaw 连接点数据
    if (junctionCount > 0 && junctions != nullptr) {
        memcpy(result.data() + junctionArrayOffset, junctions, junctionArraySize);
    }
    
    return result;
}

std::vector<uint8_t> createEmptyBeardifierData() {
    // 创建一个空的 Beardifier 数据 (无结构)
    return packBeardifierData(nullptr, 0, nullptr, 0, 0, 0);
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
