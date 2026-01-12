/**
 * @file api_density_ir.cpp
 * @brief DensityIR API 实现
 * 
 * 提供 DensityFunction IR 的加载、噪声设置和评估功能。
 */

#include "crust_api.h"
#include "generator/density_ir.h"
#include "Logger.h"
#include <array>
#include <vector>
#include <memory>
#include <cstring>
#include <cmath>

using namespace crust;
using namespace crust::generator;

// ============================================================================
// 全局状态
// ============================================================================

namespace {
    constexpr int MAX_IR_SLOTS = 32;  // 增加槽位数以支持 biome 验证 (slot 20-25)
    constexpr int MAX_NOISES = 256;
    
    // IR 槽位
    std::array<std::unique_ptr<DensityIR>, MAX_IR_SLOTS> irSlots;
    
    // 噪声置换表和参数
    struct NoiseState {
        bool initialized = false;
        uint8_t permutation[512];  // 256 + 256 for wrap-around
        int firstOctave = 0;
        std::vector<double> amplitudes;
        double lacunarity = 0.0;
        double persistence = 0.0;
    };
    std::array<NoiseState, MAX_NOISES> noiseStates;
}

// ============================================================================
// Improved Perlin Noise 实现
// ============================================================================

namespace {
    // Perlin 梯度表（与 Minecraft ImprovedNoise 一致）
    inline double grad(int hash, double x, double y, double z) {
        int h = hash & 15;
        double u = h < 8 ? x : y;
        double v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
        return ((h & 1) == 0 ? u : -u) + ((h & 2) == 0 ? v : -v);
    }
    
    inline double fade(double t) {
        return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    }
    
    inline double lerp_noise(double t, double a, double b) {
        return a + t * (b - a);
    }
    
    // 采样单个 ImprovedNoise 八度
    double sampleImprovedNoise(const uint8_t* perm, double x, double y, double z) {
        // 计算整数坐标
        int X = static_cast<int>(std::floor(x)) & 255;
        int Y = static_cast<int>(std::floor(y)) & 255;
        int Z = static_cast<int>(std::floor(z)) & 255;
        
        // 计算小数部分
        x -= std::floor(x);
        y -= std::floor(y);
        z -= std::floor(z);
        
        // 计算淡入曲线
        double u = fade(x);
        double v = fade(y);
        double w = fade(z);
        
        // 哈希坐标
        int A  = perm[X] + Y;
        int AA = perm[A] + Z;
        int AB = perm[A + 1] + Z;
        int B  = perm[X + 1] + Y;
        int BA = perm[B] + Z;
        int BB = perm[B + 1] + Z;
        
        // 三线性插值
        return lerp_noise(w, 
            lerp_noise(v, 
                lerp_noise(u, grad(perm[AA], x, y, z),
                              grad(perm[BA], x - 1, y, z)),
                lerp_noise(u, grad(perm[AB], x, y - 1, z),
                              grad(perm[BB], x - 1, y - 1, z))),
            lerp_noise(v, 
                lerp_noise(u, grad(perm[AA + 1], x, y, z - 1),
                              grad(perm[BA + 1], x - 1, y, z - 1)),
                lerp_noise(u, grad(perm[AB + 1], x, y - 1, z - 1),
                              grad(perm[BB + 1], x - 1, y - 1, z - 1))));
    }
    
    // NormalNoise 采样（多八度叠加）
    double sampleNormalNoise(int noiseIndex, double x, double y, double z) {
        if (noiseIndex < 0 || noiseIndex >= MAX_NOISES) return 0.0;
        
        const NoiseState& state = noiseStates[noiseIndex];
        if (!state.initialized) return 0.0;
        
        double result = 0.0;
        double amplitude = 1.0;
        double frequency = 1.0;
        
        // Minecraft 使用 firstOctave 来调整起始频率
        // frequency = 2^firstOctave
        frequency = std::pow(2.0, static_cast<double>(state.firstOctave));
        
        for (size_t i = 0; i < state.amplitudes.size(); i++) {
            if (state.amplitudes[i] != 0.0) {
                double noise = sampleImprovedNoise(
                    state.permutation,
                    x * frequency,
                    y * frequency,
                    z * frequency
                );
                result += state.amplitudes[i] * amplitude * noise;
            }
            amplitude *= 0.5;  // persistence = 0.5 for NormalNoise
            frequency *= 2.0;  // lacunarity = 2.0 for NormalNoise
        }
        
        return result;
    }
    
    // 噪声采样器函数（供 DensityIR::evaluate 使用）
    std::function<double(uint32_t, double, double, double)> createNoiseSampler() {
        return [](uint32_t noiseIdx, double x, double y, double z) -> double {
            return sampleNormalNoise(static_cast<int>(noiseIdx), x, y, z);
        };
    }
}

// ============================================================================
// API 实现
// ============================================================================

CRUST_API int crust_ir_load(int slot, const uint8_t* data, uint32_t size) {
    if (slot < 0 || slot >= MAX_IR_SLOTS) {
        Logger::instance().logMessage(LogLevel::LOG_ERROR, "IR", "Invalid slot index");
        return 0;
    }
    
    if (!data || size == 0) {
        Logger::instance().logMessage(LogLevel::LOG_ERROR, "IR", "Invalid data");
        return 0;
    }
    
    try {
        irSlots[slot] = DensityIR::fromBinary(data, size);
        std::string msg = "Loaded IR to slot " + std::to_string(slot) + 
            " with " + std::to_string(irSlots[slot]->nodes.size()) + " nodes";
        Logger::instance().logMessage(LogLevel::LOG_INFO, "IR", msg.c_str());
        return 1;
    } catch (const std::exception& e) {
        std::string msg = "Failed to load IR: " + std::string(e.what());
        Logger::instance().logMessage(LogLevel::LOG_ERROR, "IR", msg.c_str());
        return 0;
    }
}

CRUST_API void crust_ir_unload(int slot) {
    if (slot < 0 || slot >= MAX_IR_SLOTS) return;
    irSlots[slot].reset();
}

CRUST_API int crust_ir_set_noise_permutation(int noiseIndex, const uint8_t* permutation) {
    if (noiseIndex < 0 || noiseIndex >= MAX_NOISES) {
        return 0;
    }
    if (!permutation) {
        return 0;
    }
    
    NoiseState& state = noiseStates[noiseIndex];
    
    // 复制置换表，同时创建环绕副本
    std::memcpy(state.permutation, permutation, 256);
    std::memcpy(state.permutation + 256, permutation, 256);
    
    state.initialized = true;
    return 1;
}

CRUST_API int crust_ir_set_noise_params(int noiseIndex, int64_t seedLo, int64_t seedHi,
                                        int firstOctave, int octaveCount, const double* amplitudes) {
    if (noiseIndex < 0 || noiseIndex >= MAX_NOISES) {
        return 0;
    }
    if (octaveCount <= 0 || !amplitudes) {
        return 0;
    }
    
    NoiseState& state = noiseStates[noiseIndex];
    state.firstOctave = firstOctave;
    state.amplitudes.assign(amplitudes, amplitudes + octaveCount);
    
    // TODO: 使用 seedLo/seedHi 生成置换表
    // 目前需要通过 crust_ir_set_noise_permutation 单独设置
    
    return 1;
}

CRUST_API double crust_ir_evaluate(int slot, int x, int y, int z) {
    if (slot < 0 || slot >= MAX_IR_SLOTS || !irSlots[slot]) {
        return 0.0;
    }
    
    // 优先使用 IR 内部的噪声数据（v2 格式包含完整噪声数据）
    // 只有当内部噪声数据不存在时，才使用外部 noiseStates
    if (!irSlots[slot]->noiseData.empty()) {
        // 使用内部噪声数据（通过无参 evaluate 重载）
        return irSlots[slot]->evaluate(x, y, z);
    } else {
        // 使用外部设置的噪声状态
        auto noiseSampler = createNoiseSampler();
        return irSlots[slot]->evaluate(x, y, z, noiseSampler);
    }
}

CRUST_API void crust_ir_evaluate_section(int slot, int sectionX, int sectionY, int sectionZ,
                                          double* output) {
    if (slot < 0 || slot >= MAX_IR_SLOTS || !irSlots[slot] || !output) {
        return;
    }
    
    const DensityIR* ir = irSlots[slot].get();
    auto noiseSampler = createNoiseSampler();
    
    int baseX = sectionX << 4;
    int baseY = sectionY << 4;
    int baseZ = sectionZ << 4;
    
    int idx = 0;
    for (int y = 0; y < 16; y++) {
        for (int z = 0; z < 16; z++) {
            for (int x = 0; x < 16; x++) {
                output[idx++] = ir->evaluate(baseX + x, baseY + y, baseZ + z, noiseSampler);
            }
        }
    }
}

CRUST_API int crust_ir_get_node_count(int slot) {
    if (slot < 0 || slot >= MAX_IR_SLOTS || !irSlots[slot]) {
        return 0;
    }
    return static_cast<int>(irSlots[slot]->nodes.size());
}

CRUST_API int crust_ir_get_noise_count(int slot) {
    if (slot < 0 || slot >= MAX_IR_SLOTS || !irSlots[slot]) {
        return 0;
    }
    return static_cast<int>(irSlots[slot]->noises.size());
}

CRUST_API int crust_ir_get_spline_count(int slot) {
    if (slot < 0 || slot >= MAX_IR_SLOTS || !irSlots[slot]) {
        return 0;
    }
    return static_cast<int>(irSlots[slot]->splines.size());
}

CRUST_API int crust_ir_get_perlin_simplex_count(int slot) {
    if (slot < 0 || slot >= MAX_IR_SLOTS || !irSlots[slot]) {
        return 0;
    }
    return static_cast<int>(irSlots[slot]->perlinSimplexData.size());
}

CRUST_API double crust_ir_evaluate_perlin_simplex(int slot, int noiseIndex, double x, double y, int useNoiseOffsets) {
    if (slot < 0 || slot >= MAX_IR_SLOTS || !irSlots[slot]) {
        return 0.0;
    }
    const auto& ir = *irSlots[slot];
    if (noiseIndex < 0 || noiseIndex >= static_cast<int>(ir.perlinSimplexData.size())) {
        return 0.0;
    }
    return ir.perlinSimplexData[noiseIndex].getValue(x, y, useNoiseOffsets != 0);
}
