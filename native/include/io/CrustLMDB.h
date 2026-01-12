#pragma once
/**
 * CrustLMDB.h - LMDB 数据库封装
 * 
 * 提供高性能的 Key-Value 存储，支持：
 * - mmap 读取 (零拷贝)
 * - 事务 (ACID)
 * - MDB_RESERVE (流式写入，零拷贝压缩)
 */

#include <cstdint>
#include <string>
#include <vector>
#include <memory>
#include <functional>

// LMDB 头文件
struct MDB_env;
struct MDB_txn;
typedef unsigned int MDB_dbi;

namespace crust {
namespace io {

/**
 * Chunk Key: 8 bytes 的二进制 key (用于整 Chunk 数据 - 向后兼容)
 * 格式: [chunkX:4][chunkZ:4]
 */
struct ChunkKey {
    int32_t x;
    int32_t z;
    
    ChunkKey() : x(0), z(0) {}
    ChunkKey(int32_t cx, int32_t cz) : x(cx), z(cz) {}
    
    // 转换为 LMDB key 字节
    static constexpr size_t SIZE = 8;
    void toBytes(uint8_t* out) const {
        memcpy(out, &x, 4);
        memcpy(out + 4, &z, 4);
    }
    static ChunkKey fromBytes(const uint8_t* data) {
        ChunkKey key;
        memcpy(&key.x, data, 4);
        memcpy(&key.z, data + 4, 4);
        return key;
    }
};

/**
 * Section Key: 13 bytes 的二进制 key (Section 级别存储)
 * 格式: [type:1][sectionX:4][sectionY:4][sectionZ:4]
 * type = 'S' (0x53) 表示 Section 数据
 */
struct SectionKey {
    static constexpr uint8_t KEY_TYPE = 'S';  // 0x53
    int32_t x;  // section X (= chunk X)
    int32_t y;  // section Y
    int32_t z;  // section Z (= chunk Z)
    
    SectionKey() : x(0), y(0), z(0) {}
    SectionKey(int32_t sx, int32_t sy, int32_t sz) : x(sx), y(sy), z(sz) {}
    
    static constexpr size_t SIZE = 13;
    void toBytes(uint8_t* out) const {
        out[0] = KEY_TYPE;
        memcpy(out + 1, &x, 4);
        memcpy(out + 5, &y, 4);
        memcpy(out + 9, &z, 4);
    }
    static SectionKey fromBytes(const uint8_t* data) {
        SectionKey key;
        memcpy(&key.x, data + 1, 4);
        memcpy(&key.y, data + 5, 4);
        memcpy(&key.z, data + 9, 4);
        return key;
    }
    static bool isValidType(const uint8_t* data) {
        return data[0] == KEY_TYPE;
    }
};

/**
 * Chunk Meta Key: 9 bytes 的二进制 key (Chunk 元数据)
 * 格式: [type:1][chunkX:4][chunkZ:4]
 * type = 'M' (0x4D) 表示 Chunk 元数据 (高度图、TickData、结构等)
 */
struct ChunkMetaKey {
    static constexpr uint8_t KEY_TYPE = 'M';  // 0x4D
    int32_t x;
    int32_t z;
    
    ChunkMetaKey() : x(0), z(0) {}
    ChunkMetaKey(int32_t cx, int32_t cz) : x(cx), z(cz) {}
    
    static constexpr size_t SIZE = 9;
    void toBytes(uint8_t* out) const {
        out[0] = KEY_TYPE;
        memcpy(out + 1, &x, 4);
        memcpy(out + 5, &z, 4);
    }
    static ChunkMetaKey fromBytes(const uint8_t* data) {
        ChunkMetaKey key;
        memcpy(&key.x, data + 1, 4);
        memcpy(&key.z, data + 5, 4);
        return key;
    }
    static bool isValidType(const uint8_t* data) {
        return data[0] == KEY_TYPE;
    }
};

/**
 * Section Header Key: 13 bytes 的二进制 key (Section 头部数据)
 * 格式: [type:1][sectionX:4][sectionY:4][sectionZ:4]
 * type = 'H' (0x48) 表示 Section Header (LOD、flags、biome 等快速数据)
 * 
 * Section Header 存储无压缩、mmap 直接访问的数据:
 * - LODHeader (12 bytes)
 * - state, flags, biome_palette_size (4 bytes)
 * - dominant_biome_id (2 bytes)
 * - reserved2 (32 bytes) - 未来 LOD 扩展
 * 总计: 50 bytes
 */
struct SectionHeaderKey {
    static constexpr uint8_t KEY_TYPE = 'H';  // 0x48
    int32_t x;
    int32_t y;
    int32_t z;
    
    SectionHeaderKey() : x(0), y(0), z(0) {}
    SectionHeaderKey(int32_t sx, int32_t sy, int32_t sz) : x(sx), y(sy), z(sz) {}
    
    static constexpr size_t SIZE = 13;
    void toBytes(uint8_t* out) const {
        out[0] = KEY_TYPE;
        memcpy(out + 1, &x, 4);
        memcpy(out + 5, &y, 4);
        memcpy(out + 9, &z, 4);
    }
    static SectionHeaderKey fromBytes(const uint8_t* data) {
        SectionHeaderKey key;
        memcpy(&key.x, data + 1, 4);
        memcpy(&key.y, data + 5, 4);
        memcpy(&key.z, data + 9, 4);
        return key;
    }
    static bool isValidType(const uint8_t* data) {
        return data[0] == KEY_TYPE;
    }
};

/**
 * 数据库配置
 */
struct LMDBOptions {
    size_t mapSize = 1ULL << 30;      // 默认 1GB 最大大小
    unsigned int maxDbs = 4;           // 最多 4 个命名数据库
    bool readOnly = false;             // 只读模式
    bool noSync = false;               // 禁用同步 (更快但不安全)
    bool noMetaSync = false;           // 禁用元数据同步
    bool writeMap = true;              // 使用可写 mmap (仅 Linux)
    bool mapAsync = false;             // 异步 mmap 刷新
    
    LMDBOptions() = default;
    
    // 预设配置
    static LMDBOptions fast() {
        LMDBOptions opts;
        opts.noSync = true;
        opts.noMetaSync = true;
        return opts;
    }
    
    static LMDBOptions safe() {
        LMDBOptions opts;
        opts.noSync = false;
        opts.noMetaSync = false;
        return opts;
    }
};

/**
 * 事务类型
 */
enum class TxnType {
    ReadOnly,
    ReadWrite
};

/**
 * LMDB 数据库封装
 */
class CrustDatabase {
public:
    CrustDatabase();
    ~CrustDatabase();
    
    // 禁止复制
    CrustDatabase(const CrustDatabase&) = delete;
    CrustDatabase& operator=(const CrustDatabase&) = delete;
    
    // 移动语义
    CrustDatabase(CrustDatabase&& other) noexcept;
    CrustDatabase& operator=(CrustDatabase&& other) noexcept;
    
    /**
     * 打开数据库
     * @param path 数据库目录路径
     * @param options 配置选项
     * @return 成功返回 true
     */
    bool open(const std::string& path, const LMDBOptions& options = LMDBOptions());
    
    /**
     * 关闭数据库
     */
    void close();
    
    /**
     * 检查是否已打开
     */
    bool isOpen() const { return env_ != nullptr; }
    
    // ========================================================================
    // 简单 API (自动事务)
    // ========================================================================
    
    /**
     * 存储 Chunk 数据 (自动事务)
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @param data 数据
     * @return 成功返回 true
     */
    bool put(int32_t cx, int32_t cz, const std::vector<uint8_t>& data);
    
    /**
     * 存储 Chunk 数据 - 从缓冲区 (自动事务)
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @param data 数据指针
     * @param size 数据大小
     * @return 成功返回 true
     */
    bool put(int32_t cx, int32_t cz, const uint8_t* data, size_t size);
    
    /**
     * 获取 Chunk 数据 (自动事务)
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @return 数据，失败返回空 vector
     */
    std::vector<uint8_t> get(int32_t cx, int32_t cz);
    
    /**
     * 获取 Chunk 数据指针 (零拷贝，自动只读事务)
     * 
     * 注意: 返回的指针在下次写操作前有效
     * 这是读取的推荐方式，避免内存拷贝
     * 
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @param outData 输出数据指针
     * @param outSize 输出数据大小
     * @return 成功返回 true
     */
    bool getPtr(int32_t cx, int32_t cz, const uint8_t** outData, size_t* outSize);
    
    /**
     * 删除 Chunk 数据 (自动事务)
     */
    bool del(int32_t cx, int32_t cz);
    
    /**
     * 检查 Chunk 是否存在
     */
    bool exists(int32_t cx, int32_t cz);
    
    // ========================================================================
    // Section 级别 API (V4+ Section 随机读写)
    // ========================================================================
    
    /**
     * 存储单个 Section 数据 (自动事务)
     * @param sx Section X 坐标 (= Chunk X)
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标 (= Chunk Z)
     * @param data 数据指针
     * @param size 数据大小
     * @return 成功返回 true
     */
    bool putSection(int32_t sx, int32_t sy, int32_t sz, const uint8_t* data, size_t size);
    
    /**
     * 获取单个 Section 数据指针 (零拷贝)
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @param outData 输出数据指针
     * @param outSize 输出数据大小
     * @return 成功返回 true
     */
    bool getSectionPtr(int32_t sx, int32_t sy, int32_t sz, 
                       const uint8_t** outData, size_t* outSize);
    
    /**
     * 删除单个 Section 数据
     */
    bool delSection(int32_t sx, int32_t sy, int32_t sz);
    
    /**
     * 检查 Section 是否存在
     */
    bool sectionExists(int32_t sx, int32_t sy, int32_t sz);
    
    /**
     * 存储 Chunk 元数据 (高度图、TickData 等)
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @param data 数据指针
     * @param size 数据大小
     * @return 成功返回 true
     */
    bool putChunkMeta(int32_t cx, int32_t cz, const uint8_t* data, size_t size);
    
    /**
     * 获取 Chunk 元数据指针 (零拷贝)
     */
    bool getChunkMetaPtr(int32_t cx, int32_t cz, const uint8_t** outData, size_t* outSize);
    
    /**
     * 删除 Chunk 元数据
     */
    bool delChunkMeta(int32_t cx, int32_t cz);
    
    /**
     * 检查 Chunk 元数据是否存在
     */
    bool chunkMetaExists(int32_t cx, int32_t cz);
    
    // ========================================================================
    // Section Header API (无压缩，mmap 直接访问)
    // ========================================================================
    
    /**
     * 存储 Section Header (无压缩)
     * @param sx Section X 坐标
     * @param sy Section Y 坐标  
     * @param sz Section Z 坐标
     * @param data 数据指针 (50 bytes: LOD + state + flags + biome + reserved)
     * @param size 数据大小
     * @return 成功返回 true
     */
    bool putSectionHeader(int32_t sx, int32_t sy, int32_t sz, const uint8_t* data, size_t size);
    
    /**
     * 获取 Section Header 指针 (零拷贝)
     */
    bool getSectionHeaderPtr(int32_t sx, int32_t sy, int32_t sz, 
                              const uint8_t** outData, size_t* outSize);
    
    /**
     * 删除 Section Header
     */
    bool delSectionHeader(int32_t sx, int32_t sy, int32_t sz);
    
    /**
     * 检查 Section Header 是否存在
     */
    bool sectionHeaderExists(int32_t sx, int32_t sy, int32_t sz);
    
    // ========================================================================
    // 批量 Section 操作 (事务内)
    // ========================================================================
    
    /**
     * 在事务中存储 Section (需先调用 beginTxn)
     */
    bool putSectionInTxn(int32_t sx, int32_t sy, int32_t sz, const uint8_t* data, size_t size);
    
    /**
     * 在事务中获取 Section 指针 (需先调用 beginTxn)
     */
    const uint8_t* getSectionInTxn(int32_t sx, int32_t sy, int32_t sz, size_t* outSize);

    // ========================================================================
    // 流式写入 API (MDB_RESERVE)
    // ========================================================================
    
    /**
     * 预留空间并返回可写指针 (用于流式压缩)
     * 
     * 使用方式:
     * 1. 调用 reserve() 获取指针
     * 2. 直接将压缩数据写入该指针
     * 3. 调用 commitReserve() 提交
     * 
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标  
     * @param size 需要的空间大小
     * @return 可写内存指针，失败返回 nullptr
     */
    uint8_t* reserve(int32_t cx, int32_t cz, size_t size);
    
    /**
     * 提交预留的写入
     */
    bool commitReserve();
    
    /**
     * 取消预留的写入
     */
    void abortReserve();
    
    // ========================================================================
    // 批量操作 API
    // ========================================================================
    
    /**
     * 开始事务
     */
    bool beginTxn(TxnType type = TxnType::ReadWrite);
    
    /**
     * 提交事务
     */
    bool commitTxn();
    
    /**
     * 回滚事务
     */
    void abortTxn();
    
    /**
     * 在事务中存储 (需要先调用 beginTxn)
     */
    bool putInTxn(int32_t cx, int32_t cz, const std::vector<uint8_t>& data);
    
    /**
     * 在事务中预留空间 (需要先调用 beginTxn)
     */
    uint8_t* reserveInTxn(int32_t cx, int32_t cz, size_t size);
    
    /**
     * 在事务中获取 (需要先调用 beginTxn)
     * 注意: 返回的指针在事务结束后失效
     */
    const uint8_t* getInTxn(int32_t cx, int32_t cz, size_t* outSize);
    
    /**
     * 遍历所有 Chunk (旧版 API，遍历 ChunkKey)
     * @param callback 回调函数: (cx, cz, data, size) -> bool (返回 false 停止)
     */
    void forEach(std::function<bool(int32_t cx, int32_t cz, 
                                     const uint8_t* data, size_t size)> callback);
    
    /**
     * 遍历所有 ChunkMeta (V4+ API)
     * @param callback 回调函数: (cx, cz) -> bool (返回 false 停止)
     */
    void forEachChunkMeta(std::function<bool(int32_t cx, int32_t cz)> callback);
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    struct Stats {
        size_t pageSize;       // 页大小
        size_t entries;        // 条目数量
        size_t branchPages;    // B+ tree 分支页数
        size_t leafPages;      // B+ tree 叶子页数
        size_t overflowPages;  // 溢出页数
    };
    Stats getStats();
    
    /**
     * 同步到磁盘
     */
    bool sync(bool force = false);
    
private:
    MDB_env* env_ = nullptr;
    MDB_dbi dbi_ = 0;
    
    // 当前事务 (用于批量操作)
    MDB_txn* currentTxn_ = nullptr;
    bool txnIsReadOnly_ = false;
    
    // 预留写入的临时事务
    MDB_txn* reserveTxn_ = nullptr;
    
    // 辅助方法
    int openDbi(MDB_txn* txn);
};

} // namespace io
} // namespace crust
