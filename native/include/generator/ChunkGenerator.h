/**
 * ChunkGenerator - 区块生成器接口和实现
 * 
 * 设计目标：
 * 1. 可扩展架构 - 支持多种生成器类型
 * 2. 高性能 - 支持批量生成和并行化
 * 3. 未来 GPU 加速 - 预留 Compute Shader 接口
 * 4. 与 Java 层协作 - 生物群系/装饰可委托 Java 处理
 */

#ifndef CRUST_CHUNK_GENERATOR_H
#define CRUST_CHUNK_GENERATOR_H

#include "crust_core.h"
#include <memory>
#include <string>
#include <vector>
#include <functional>
#include <mutex>
#include <unordered_map>

namespace crust {

// 前向声明
class World;
class Section;
class ChunkColumn;

/**
 * 层配置 - 用于超平坦等分层生成
 */
struct LayerConfig {
    uint16_t blockId;    // 方块 ID
    int height;          // 层高度（方块数）
    
    LayerConfig(uint16_t block, int h) : blockId(block), height(h) {}
};

/**
 * 超平坦生成设置
 */
struct FlatGeneratorSettings {
    std::vector<LayerConfig> layers;  // 从底到顶的层
    int baseY;                        // 起始 Y 坐标
    uint16_t defaultBiome;            // 默认生物群系 ID
    
    FlatGeneratorSettings() : baseY(-64), defaultBiome(0) {}
    
    /**
     * 添加层
     */
    FlatGeneratorSettings& addLayer(uint16_t blockId, int height) {
        layers.emplace_back(blockId, height);
        return *this;
    }
    
    /**
     * 计算总高度
     */
    int getTotalHeight() const {
        int total = 0;
        for (const auto& layer : layers) {
            total += layer.height;
        }
        return total;
    }
    
    /**
     * 获取指定 Y 坐标的方块
     * @param localY 相对于 baseY 的本地 Y 坐标
     * @return 方块 ID，如果超出范围返回 0（空气）
     */
    uint16_t getBlockAt(int localY) const {
        if (localY < 0) return 0;
        
        int currentY = 0;
        for (const auto& layer : layers) {
            if (localY < currentY + layer.height) {
                return layer.blockId;
            }
            currentY += layer.height;
        }
        return 0; // 超出顶层，返回空气
    }
};

/**
 * 生成器类型
 */
enum class GeneratorType {
    FLAT,           // 超平坦
    NOISE,          // 噪声地形（未来实现）
    GPU_NOISE,      // GPU 加速噪声（未来实现）
    CUSTOM          // 自定义
};

/**
 * 生成上下文 - 传递给生成器的信息
 */
struct GenerationContext {
    World* world;           // 世界实例
    int chunkX;             // 区块 X 坐标
    int chunkZ;             // 区块 Z 坐标
    int sectionY;           // Section Y 坐标
    int64_t seed;           // 世界种子
    
    GenerationContext(World* w, int cx, int cz, int sy, int64_t s)
        : world(w), chunkX(cx), chunkZ(cz), sectionY(sy), seed(s) {}
};

/**
 * 生成结果
 */
struct GenerationResult {
    bool success;           // 是否成功
    int blocksGenerated;    // 生成的方块数量
    std::string error;      // 错误信息（如果失败）
    
    GenerationResult() : success(true), blocksGenerated(0) {}
    
    static GenerationResult Success(int blocks) {
        GenerationResult r;
        r.success = true;
        r.blocksGenerated = blocks;
        return r;
    }
    
    static GenerationResult Failure(const std::string& err) {
        GenerationResult r;
        r.success = false;
        r.error = err;
        return r;
    }
};

/**
 * 区块生成器接口
 */
class ChunkGenerator {
public:
    virtual ~ChunkGenerator() = default;
    
    /**
     * 获取生成器类型
     */
    virtual GeneratorType getType() const = 0;
    
    /**
     * 获取生成器名称
     */
    virtual std::string getName() const = 0;
    
    /**
     * 生成单个 Section
     * @param ctx 生成上下文
     * @param section 目标 Section（已创建）
     * @return 生成结果
     */
    virtual GenerationResult generateSection(const GenerationContext& ctx, Section* section) = 0;
    
    /**
     * 批量生成区块的所有 Section
     * @param ctx 基础上下文（sectionY 将被覆盖）
     * @param minSectionY 最小 Section Y
     * @param maxSectionY 最大 Section Y
     * @return 生成结果
     * 
     * 注意：此方法会在生成完成后自动调用 finalizeHeightmaps()
     */
    virtual GenerationResult generateChunk(const GenerationContext& ctx, 
                                           int minSectionY, int maxSectionY);
    
    /**
     * 完成高度图计算 - 生成完成后调用
     * 
     * 子类可覆盖此方法以提供优化的高度图计算：
     * - 默认实现：调用 ChunkColumn::recalculateHeightmap() 扫描所有方块
     * - FlatChunkGenerator：直接设置固定高度值（无需扫描）
     * - NoiseGenerator：可以在生成时跟踪最高点
     * 
     * @param ctx 生成上下文
     */
    virtual void finalizeHeightmaps(const GenerationContext& ctx);
    
    /**
     * 是否支持并行生成
     */
    virtual bool supportsParallel() const { return false; }
    
    /**
     * 获取生成器支持的 Y 范围
     */
    virtual void getYRange(int& minY, int& maxY) const {
        minY = -64;
        maxY = 320;
    }
};

/**
 * 超平坦生成器
 */
class FlatChunkGenerator : public ChunkGenerator {
public:
    explicit FlatChunkGenerator(const FlatGeneratorSettings& settings);
    
    GeneratorType getType() const override { return GeneratorType::FLAT; }
    std::string getName() const override { return "flat"; }
    
    GenerationResult generateSection(const GenerationContext& ctx, Section* section) override;
    
    /**
     * 超平坦世界高度图优化：直接设置固定值，无需扫描
     */
    void finalizeHeightmaps(const GenerationContext& ctx) override;
    
    bool supportsParallel() const override { return true; }  // 超平坦可以并行
    
    void getYRange(int& minY, int& maxY) const override;
    
    /**
     * 获取设置
     */
    const FlatGeneratorSettings& getSettings() const { return settings_; }
    
    /**
     * 更新设置
     */
    void setSettings(const FlatGeneratorSettings& settings) { settings_ = settings; }
    
private:
    FlatGeneratorSettings settings_;
};

/**
 * 生成器工厂
 */
class GeneratorFactory {
public:
    /**
     * 创建默认超平坦生成器（原版配置）
     * @param bedrockId 基岩方块 ID
     * @param stoneId 石头方块 ID
     * @param dirtId 泥土方块 ID
     * @param grassId 草方块 ID
     */
    static std::unique_ptr<FlatChunkGenerator> createDefaultFlat(
        uint16_t bedrockId, uint16_t stoneId, uint16_t dirtId, uint16_t grassId);
    
    /**
     * 创建经典超平坦（基岩+2泥土+草）
     */
    static std::unique_ptr<FlatChunkGenerator> createClassicFlat(
        uint16_t bedrockId, uint16_t dirtId, uint16_t grassId);
    
    /**
     * 从层配置创建
     */
    static std::unique_ptr<FlatChunkGenerator> createFromLayers(
        const std::vector<LayerConfig>& layers, int baseY = -64);
};

/**
 * 生成器管理器 - 管理世界的生成器
 */
class GeneratorManager {
public:
    GeneratorManager();
    ~GeneratorManager();
    
    /**
     * 设置世界的生成器
     */
    void setGenerator(int worldId, std::unique_ptr<ChunkGenerator> generator);
    
    /**
     * 获取世界的生成器
     */
    ChunkGenerator* getGenerator(int worldId);
    
    /**
     * 移除世界的生成器
     */
    void removeGenerator(int worldId);
    
    /**
     * 生成 Section
     */
    GenerationResult generateSection(int worldId, int chunkX, int chunkZ, 
                                     int sectionY, int64_t seed);
    
    /**
     * 生成整个区块
     */
    GenerationResult generateChunk(int worldId, int chunkX, int chunkZ, 
                                   int64_t seed, int minSectionY = -4, int maxSectionY = 19);
    
private:
    std::unordered_map<int, std::unique_ptr<ChunkGenerator>> generators_;
    std::mutex mutex_;
};

} // namespace crust

#endif // CRUST_CHUNK_GENERATOR_H
