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
    
    // 计算各部分偏移和大小
    size_t headerSize = sizeof(GpuNoiseDataHeader);
    size_t defArraySize = normalNoiseCount * sizeof(GpuNormalNoiseDef);
    size_t octaveArraySize = totalOctaveCount * sizeof(GpuNoiseInstance);
    
    // 对齐到 16 字节
    size_t defArrayOffset = headerSize;
    size_t octaveArrayOffset = defArrayOffset + defArraySize;
    // 确保 octave 数组 16 字节对齐
    octaveArrayOffset = (octaveArrayOffset + 15) & ~15;
    
    size_t totalSize = octaveArrayOffset + octaveArraySize;
    result.resize(totalSize, 0);
    
    // 写入头部
    GpuNoiseDataHeader* header = reinterpret_cast<GpuNoiseDataHeader*>(result.data());
    header->normalNoiseCount = normalNoiseCount;
    header->octaveCount = totalOctaveCount;
    header->defArrayOffset = static_cast<uint32_t>(defArrayOffset);
    header->octaveArrayOffset = static_cast<uint32_t>(octaveArrayOffset);
    
    // 写入 NormalNoise 定义数组
    GpuNormalNoiseDef* defs = reinterpret_cast<GpuNormalNoiseDef*>(
        result.data() + defArrayOffset);
    
    // 写入八度数据数组
    GpuNoiseInstance* octaves = reinterpret_cast<GpuNoiseInstance*>(
        result.data() + octaveArrayOffset);
    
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
        
        // 写入 first 的所有八度
        for (size_t j = 0; j < normalNoise.first.octaves.size(); j++) {
            const auto& octave = normalNoise.first.octaves[j];
            GpuNoiseInstance& inst = octaves[currentOctaveOffset++];
            
            // 复制 permutation 表 (uint8 -> int32)
            for (int k = 0; k < 256; k++) {
                inst.permutation[k] = static_cast<int32_t>(octave.permutation[k]);
                inst.permutation[k + 256] = inst.permutation[k];  // wrap
            }
            
            // 偏移 (double -> float)
            inst.xo = static_cast<float>(octave.xo);
            inst.yo = static_cast<float>(octave.yo);
            inst.zo = static_cast<float>(octave.zo);
            
            // 振幅 (从 amplitudes 数组)
            if (j < normalNoise.first.amplitudes.size()) {
                inst.amplitude = static_cast<float>(normalNoise.first.amplitudes[j]);
            } else {
                inst.amplitude = 0.0f;
            }
        }
        
        // === Second PerlinNoise ===
        def.second.octaveOffset = currentOctaveOffset;
        def.second.octaveCount = static_cast<uint32_t>(normalNoise.second.octaves.size());
        def.second.firstOctave = normalNoise.second.firstOctave;
        def.second.lowestFreqInputFactor = static_cast<float>(normalNoise.second.lowestFreqInputFactor);
        def.second.lowestFreqValueFactor = static_cast<float>(normalNoise.second.lowestFreqValueFactor);
        
        // 写入 second 的所有八度
        for (size_t j = 0; j < normalNoise.second.octaves.size(); j++) {
            const auto& octave = normalNoise.second.octaves[j];
            GpuNoiseInstance& inst = octaves[currentOctaveOffset++];
            
            for (int k = 0; k < 256; k++) {
                inst.permutation[k] = static_cast<int32_t>(octave.permutation[k]);
                inst.permutation[k + 256] = inst.permutation[k];
            }
            
            inst.xo = static_cast<float>(octave.xo);
            inst.yo = static_cast<float>(octave.yo);
            inst.zo = static_cast<float>(octave.zo);
            
            if (j < normalNoise.second.amplitudes.size()) {
                inst.amplitude = static_cast<float>(normalNoise.second.amplitudes[j]);
            } else {
                inst.amplitude = 0.0f;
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

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
