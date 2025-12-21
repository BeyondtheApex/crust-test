#pragma once
/**
 * CompressorHelper.h - 压缩/解压缩工具类
 * 
 * 支持的算法:
 * - LZ4: 极速压缩/解压，适合实时加载
 * - ZSTD: 高压缩比，适合存储归档
 * 
 * 使用方式:
 *   std::vector<uint8_t> compressed = CompressorHelper::compress(data, config);
 *   bool success = CompressorHelper::decompress(src, srcSize, dst, dstSize, type);
 */

#include "CrustRegionCompressed.h"
#include <vector>
#include <cstdint>
#include <cstring>
#include <stdexcept>

// LZ4 - 直接内联实现 (避免外部依赖)
// 我们使用 LZ4 的单头文件实现
#ifdef CRUST_USE_LZ4
#include "lz4.h"
#ifdef CRUST_USE_LZ4_HC
#include "lz4hc.h"
#endif
#endif

// Zstd (可选)
#ifdef CRUST_USE_ZSTD
#include "zstd.h"
#endif

namespace crust {
namespace io {

/**
 * 压缩/解压缩工具类
 */
class CompressorHelper {
public:
    /**
     * 获取压缩后的最大可能大小
     */
    static size_t getCompressBound(size_t srcSize, CompressionType type) {
        switch (type) {
            case CompressionType::NONE:
                return srcSize;
                
#ifdef CRUST_USE_LZ4
            case CompressionType::LZ4:
                return LZ4_compressBound(static_cast<int>(srcSize));
#endif

#ifdef CRUST_USE_ZSTD
            case CompressionType::ZSTD:
                return ZSTD_compressBound(srcSize);
#endif
                
            default:
                return srcSize;
        }
    }
    
    /**
     * 压缩数据
     * @param src 源数据
     * @param config 压缩配置
     * @return 压缩后的数据，如果失败返回空 vector
     */
    static std::vector<uint8_t> compress(const std::vector<uint8_t>& src, 
                                          const CompressionConfig& config) {
        if (src.empty()) return {};
        
        switch (config.type) {
            case CompressionType::NONE:
                return src;  // 直接复制
                
#ifdef CRUST_USE_LZ4
            case CompressionType::LZ4:
                return compressLZ4(src, config);
#endif

#ifdef CRUST_USE_ZSTD
            case CompressionType::ZSTD:
                return compressZstd(src, config);
#endif
                
            default:
                // 不支持的压缩类型，返回原始数据
                return src;
        }
    }
    
    /**
     * 压缩数据到预分配的缓冲区
     * @return 压缩后的大小，失败返回 0
     */
    static size_t compressToBuffer(const uint8_t* src, size_t srcSize,
                                    uint8_t* dst, size_t dstCapacity,
                                    const CompressionConfig& config) {
        if (!src || srcSize == 0 || !dst || dstCapacity == 0) return 0;
        
        switch (config.type) {
            case CompressionType::NONE:
                if (dstCapacity < srcSize) return 0;
                std::memcpy(dst, src, srcSize);
                return srcSize;
                
#ifdef CRUST_USE_LZ4
            case CompressionType::LZ4: {
                int level = getLZ4Level(config);
                int result;
                
#ifdef CRUST_USE_LZ4_HC
                if (config.level >= CompressionLevel::BETTER) {
                    result = LZ4_compress_HC(
                        reinterpret_cast<const char*>(src),
                        reinterpret_cast<char*>(dst),
                        static_cast<int>(srcSize),
                        static_cast<int>(dstCapacity),
                        level
                    );
                } else
#endif
                {
                    result = LZ4_compress_default(
                        reinterpret_cast<const char*>(src),
                        reinterpret_cast<char*>(dst),
                        static_cast<int>(srcSize),
                        static_cast<int>(dstCapacity)
                    );
                }
                
                return result > 0 ? static_cast<size_t>(result) : 0;
            }
#endif

#ifdef CRUST_USE_ZSTD
            case CompressionType::ZSTD: {
                int level = getZstdLevel(config);
                size_t result = ZSTD_compress(dst, dstCapacity, src, srcSize, level);
                return ZSTD_isError(result) ? 0 : result;
            }
#endif
                
            default:
                return 0;
        }
    }
    
    /**
     * 解压缩数据
     * @param src 压缩数据指针
     * @param srcSize 压缩数据大小
     * @param dst 目标缓冲区
     * @param dstSize 预期的解压后大小
     * @param type 压缩类型
     * @return true 如果成功
     */
    static bool decompress(const uint8_t* src, size_t srcSize,
                           uint8_t* dst, size_t dstSize,
                           CompressionType type) {
        if (!src || srcSize == 0 || !dst || dstSize == 0) return false;
        
        switch (type) {
            case CompressionType::NONE:
                if (srcSize != dstSize) return false;
                std::memcpy(dst, src, srcSize);
                return true;
                
#ifdef CRUST_USE_LZ4
            case CompressionType::LZ4: {
                int result = LZ4_decompress_safe(
                    reinterpret_cast<const char*>(src),
                    reinterpret_cast<char*>(dst),
                    static_cast<int>(srcSize),
                    static_cast<int>(dstSize)
                );
                return result >= 0;
            }
#endif

#ifdef CRUST_USE_ZSTD
            case CompressionType::ZSTD: {
                size_t result = ZSTD_decompress(dst, dstSize, src, srcSize);
                return !ZSTD_isError(result) && result == dstSize;
            }
#endif
                
            default:
                return false;
        }
    }
    
    /**
     * 解压缩到 vector
     */
    static std::vector<uint8_t> decompressToVector(const uint8_t* src, size_t srcSize,
                                                    size_t uncompressedSize,
                                                    CompressionType type) {
        std::vector<uint8_t> result(uncompressedSize);
        if (decompress(src, srcSize, result.data(), uncompressedSize, type)) {
            return result;
        }
        return {};
    }
    
    /**
     * 检查压缩类型是否受支持
     */
    static bool isSupported(CompressionType type) {
        switch (type) {
            case CompressionType::NONE:
                return true;
#ifdef CRUST_USE_LZ4
            case CompressionType::LZ4:
                return true;
#endif
#ifdef CRUST_USE_ZSTD
            case CompressionType::ZSTD:
                return true;
#endif
            default:
                return false;
        }
    }
    
private:
#ifdef CRUST_USE_LZ4
    static int getLZ4Level(const CompressionConfig& config) {
        if (config.rawLevel >= 0) return config.rawLevel;
        
        switch (config.level) {
            case CompressionLevel::FASTEST:
            case CompressionLevel::DEFAULT:
                return 1;  // LZ4 默认
#ifdef CRUST_USE_LZ4_HC
            case CompressionLevel::BETTER:
                return LZ4HC_CLEVEL_DEFAULT;
            case CompressionLevel::BEST:
                return LZ4HC_CLEVEL_MAX;
#else
            case CompressionLevel::BETTER:
            case CompressionLevel::BEST:
                return 1;
#endif
            default:
                return 1;
        }
    }
    
    static std::vector<uint8_t> compressLZ4(const std::vector<uint8_t>& src,
                                             const CompressionConfig& config) {
        int maxDstSize = LZ4_compressBound(static_cast<int>(src.size()));
        std::vector<uint8_t> dst(maxDstSize);
        
        int compressedSize;
        
#ifdef CRUST_USE_LZ4_HC
        if (config.level >= CompressionLevel::BETTER) {
            int level = getLZ4Level(config);
            compressedSize = LZ4_compress_HC(
                reinterpret_cast<const char*>(src.data()),
                reinterpret_cast<char*>(dst.data()),
                static_cast<int>(src.size()),
                maxDstSize,
                level
            );
        } else
#endif
        {
            compressedSize = LZ4_compress_default(
                reinterpret_cast<const char*>(src.data()),
                reinterpret_cast<char*>(dst.data()),
                static_cast<int>(src.size()),
                maxDstSize
            );
        }
        
        if (compressedSize > 0) {
            dst.resize(compressedSize);
            return dst;
        }
        return {};
    }
#endif

#ifdef CRUST_USE_ZSTD
    static int getZstdLevel(const CompressionConfig& config) {
        if (config.rawLevel >= 0) return config.rawLevel;
        
        switch (config.level) {
            case CompressionLevel::FASTEST:
                return 1;
            case CompressionLevel::DEFAULT:
                return 3;
            case CompressionLevel::BETTER:
                return 10;
            case CompressionLevel::BEST:
                return 19;
            default:
                return 3;
        }
    }
    
    static std::vector<uint8_t> compressZstd(const std::vector<uint8_t>& src,
                                              const CompressionConfig& config) {
        size_t maxDstSize = ZSTD_compressBound(src.size());
        std::vector<uint8_t> dst(maxDstSize);
        
        int level = getZstdLevel(config);
        size_t compressedSize = ZSTD_compress(
            dst.data(), maxDstSize,
            src.data(), src.size(),
            level
        );
        
        if (!ZSTD_isError(compressedSize)) {
            dst.resize(compressedSize);
            return dst;
        }
        return {};
    }
#endif
};

} // namespace io
} // namespace crust
