/**
 * ContainerStorage - 可变页式容器存储系统
 * 
 * 设计目标:
 * 1. 分层页池 - 5/9/27/54 槽各一个池，链表连接大容器
 * 2. 紧凑槽位 - 16 字节对齐，缓存友好
 * 3. 嵌套支持 - 递归容器（潜影盒嵌套）
 * 4. 防环检测 - depth 限制 + 父引用
 * 5. BlobStore - 二进制大对象存储，基于内容去重
 * 
 * 内存布局:
 * - SlotData: 16 字节，4 个/缓存行
 * - PageHeader: 16 字节
 * - ContainerPage<N>: 16 + N×16 字节
 * 
 * 页类型:
 * - Page<5>:  漏斗 (96 字节)
 * - Page<9>:  发射器/投掷器 (160 字节)  
 * - Page<27>: 单箱子/潜影盒 (448 字节)
 * - Page<54>: 大箱子 (880 字节)
 */

#ifndef CRUST_CONTAINER_STORAGE_H
#define CRUST_CONTAINER_STORAGE_H

#include <cstdint>
#include <cstring>
#include <vector>
#include <stack>
#include <mutex>
#include <atomic>
#include <array>
#include <memory>
#include <unordered_map>
#include <type_traits>
#include "Allocator.h"

namespace crust {

// ============================================================================
// 前向声明和常量
// ============================================================================

/** 无效引用常量 */
constexpr uint32_t CONTAINER_NULL_REF = 0xFFFFFFFF;

/** 最大嵌套深度 (防止环形引用和恶意嵌套) */
constexpr uint8_t MAX_CONTAINER_NESTING_DEPTH = 16;

/** 页 ID 编码: 高 2 位 = 页类型，低 30 位 = 池内索引 */
constexpr uint32_t PAGE_TYPE_BITS = 2;
constexpr uint32_t PAGE_TYPE_SHIFT = 30;
constexpr uint32_t PAGE_INDEX_MASK = (1u << PAGE_TYPE_SHIFT) - 1;

/** 页类型枚举 */
enum class PageType : uint8_t {
    PAGE_5  = 0,  // 漏斗
    PAGE_9  = 1,  // 发射器/投掷器
    PAGE_27 = 2,  // 单箱子/潜影盒
    PAGE_54 = 3   // 大箱子
};

/** 页大小查找表 */
constexpr uint8_t PAGE_SLOT_COUNTS[] = { 5, 9, 27, 54 };

// ============================================================================
// SlotData - 单个槽位 (16 字节对齐)
// ============================================================================

/**
 * 槽位标志位
 */
namespace SlotFlags {
    constexpr uint8_t EMPTY           = 0x00;  // 空槽
    constexpr uint8_t HAS_DATA        = 0x01;  // 有额外数据 (extra_ref → BlobStore，包含附魔/NBT等)
    constexpr uint8_t HAS_CHILD       = 0x02;  // 嵌套容器 (extra_ref → ContainerPage)
    constexpr uint8_t AUX_VALID       = 0x04;  // aux_value 有效 (符合物品默认 Strategy)
    constexpr uint8_t AUX_TYPE_MASK   = 0x70;  // aux_type 类型 (3位, 位置 4-6)
    constexpr uint8_t AUX_TYPE_SHIFT  = 4;     // aux_type 位移量
    // aux_type 值 (存储在 bits 4-6):
    constexpr uint8_t AUX_TYPE_NONE        = 0;  // 无
    constexpr uint8_t AUX_TYPE_DAMAGE      = 1;  // 耐久度
    constexpr uint8_t AUX_TYPE_POTION_ID   = 2;  // 药水类型
    constexpr uint8_t AUX_TYPE_DYED_COLOR  = 3;  // 染色
    constexpr uint8_t AUX_TYPE_MAP_ID      = 4;  // 地图编号
    constexpr uint8_t AUX_TYPE_REPAIR_COST = 5;  // 修复成本
    constexpr uint8_t AUX_TYPE_BASE_COLOR  = 6;  // 基础颜色
}

/**
 * 单个槽位数据 (16 字节)
 * 
 * 布局:
 * [0-1]  item_id    : 物品类型 ID (0 = 空)
 * [2]    count      : 堆叠数量 (0-255)
 * [3]    flags      : 标志位
 * [4-7]  aux_value  : 耐久/药水ID/其他元数据
 * [8-11] extra_ref  : BlobStore 引用 / 子容器引用
 * [12-15] reserved  : 保留 (可存 Mod 自定义数据)
 */
struct alignas(16) SlotData {
    uint16_t item_id;       // 物品类型 (0 = 空)
    uint8_t  count;         // 堆叠数量
    uint8_t  flags;         // 标志位
    
    uint32_t aux_value;     // 耐久/药水ID/元数据
    
    uint32_t extra_ref;     // 附魔/NBT/子容器引用
    uint32_t reserved;      // 保留
    
    SlotData() 
        : item_id(0), count(0), flags(0)
        , aux_value(0), extra_ref(CONTAINER_NULL_REF), reserved(0) {}
    
    /** 检查槽位是否为空 */
    bool isEmpty() const { return item_id == 0 || count == 0; }
    
    /** 清空槽位 */
    void clear() {
        item_id = 0;
        count = 0;
        flags = 0;
        aux_value = 0;
        extra_ref = CONTAINER_NULL_REF;
        reserved = 0;
    }
    
    /** 设置物品 */
    void setItem(uint16_t id, uint8_t cnt) {
        item_id = id;
        count = cnt;
    }
    
    /** 检查是否有额外数据 (附魔/NBT等) */
    bool hasData() const { return (flags & SlotFlags::HAS_DATA) != 0; }
    
    /** 检查是否为嵌套容器 */
    bool hasChildContainer() const { return (flags & SlotFlags::HAS_CHILD) != 0; }
    
    /** 获取耐久值 (需要 AUX_VALID 标志且 AUX_TYPE=DAMAGE) */
    uint32_t getDurability() const { return aux_value; }
    
    /** 设置耐久值 */
    void setDurability(uint32_t durability) {
        aux_value = durability;
        // 设置 AUX_VALID 并设置 AUX_TYPE 为 DAMAGE
        flags = (flags & ~SlotFlags::AUX_TYPE_MASK) | SlotFlags::AUX_VALID | 
                (SlotFlags::AUX_TYPE_DAMAGE << SlotFlags::AUX_TYPE_SHIFT);
    }
    
    /** 获取 aux_type */
    uint8_t getAuxType() const {
        return (flags & SlotFlags::AUX_TYPE_MASK) >> SlotFlags::AUX_TYPE_SHIFT;
    }
    
    /** 设置 aux_value 和类型 */
    void setAuxValue(uint32_t value, uint8_t auxType) {
        aux_value = value;
        flags = (flags & ~SlotFlags::AUX_TYPE_MASK) | SlotFlags::AUX_VALID |
                ((auxType & 0x07) << SlotFlags::AUX_TYPE_SHIFT);
    }
    
    /** 检查 aux_value 是否有效 */
    bool hasAuxValue() const { return (flags & SlotFlags::AUX_VALID) != 0; }
};

static_assert(sizeof(SlotData) == 16, "SlotData must be 16 bytes");
static_assert(alignof(SlotData) == 16, "SlotData must be 16-byte aligned");

// ============================================================================
// PageHeader - 页头 (16 字节)
// ============================================================================

/**
 * 容器页头
 * 
 * 布局:
 * [0]    slot_count   : 本页槽位数
 * [1]    page_type    : 页类型 (PageType)
 * [2-3]  flags        : 页级标志
 * [4-7]  next_page    : 链表: 下一页 ID (多页容器)
 * [8-11] parent_slot  : 父槽位编码 (用于回溯)
 * [12-15] owner_id    : 所属实体/BlockEntity ID
 */
struct PageHeader {
    uint8_t  slot_count;    // 本页槽位数 (5/9/27/54)
    uint8_t  page_type;     // PageType 枚举值
    uint16_t flags;         // 页级标志
    uint32_t next_page;     // 下一页 (链表)
    uint32_t parent_slot;   // 父槽位 (高 30 位 = 页 ID，低 2 位未用)
    uint32_t owner_id;      // 所属实体 ID
    
    PageHeader()
        : slot_count(0), page_type(0), flags(0)
        , next_page(CONTAINER_NULL_REF)
        , parent_slot(CONTAINER_NULL_REF)
        , owner_id(CONTAINER_NULL_REF) {}
    
    /** 设置基本信息 */
    void init(uint8_t slots, PageType type, uint32_t owner) {
        slot_count = slots;
        page_type = static_cast<uint8_t>(type);
        flags = 0;
        next_page = CONTAINER_NULL_REF;
        parent_slot = CONTAINER_NULL_REF;
        owner_id = owner;
    }
};

static_assert(sizeof(PageHeader) == 16, "PageHeader must be 16 bytes");

// ============================================================================
// ContainerPage<N> - 模板化容器页
// ============================================================================

/**
 * 容器页模板
 * 
 * 完整页大小:
 * - ContainerPage<5>:  16 + 5×16  = 96 字节
 * - ContainerPage<9>:  16 + 9×16  = 160 字节
 * - ContainerPage<27>: 16 + 27×16 = 448 字节
 * - ContainerPage<54>: 16 + 54×16 = 880 字节
 */
template <size_t N>
struct ContainerPage {
    PageHeader header;
    SlotData slots[N];
    
    ContainerPage() {
        header.slot_count = static_cast<uint8_t>(N);
    }
    
    /** 清空所有槽位 */
    void clearSlots() {
        for (size_t i = 0; i < N; ++i) {
            slots[i].clear();
        }
    }
    
    /** 获取槽位数量 */
    constexpr size_t getSlotCount() const { return N; }
};

// 类型别名
using ContainerPage5  = ContainerPage<5>;   // 漏斗
using ContainerPage9  = ContainerPage<9>;   // 发射器
using ContainerPage27 = ContainerPage<27>;  // 单箱子
using ContainerPage54 = ContainerPage<54>;  // 大箱子

// 编译时验证大小
static_assert(sizeof(ContainerPage5)  == 96,  "ContainerPage5 size mismatch");
static_assert(sizeof(ContainerPage9)  == 160, "ContainerPage9 size mismatch");
static_assert(sizeof(ContainerPage27) == 448, "ContainerPage27 size mismatch");
static_assert(sizeof(ContainerPage54) == 880, "ContainerPage54 size mismatch");

// ============================================================================
// ContainerPagePool - 分层容器页池（分片 + 分块设计）
// ============================================================================

/**
 * 分层容器页池管理器 (Per-World)
 * 
 * 特性:
 * - 按槽位数分层存储 (5/9/27/54)
 * - 分片设计 (16 分片) 减少锁竞争
 * - 分块数组保证指针稳定性
 * - 高效的 O(1) 分配/释放
 * - ID 编码: [31:30]=页类型, [29:26]=分片, [25:0]=块内索引
 * - Per-World 隔离，通过 WorldContext 管理
 */

/** 分片和分块常量 */
constexpr size_t PAGE_POOL_SHARD_COUNT = 16;
constexpr size_t PAGE_POOL_SHARD_BITS = 4;
constexpr size_t PAGE_POOL_SHARD_MASK = PAGE_POOL_SHARD_COUNT - 1;
constexpr size_t PAGE_BLOCK_SIZE = 256;  // 每块存储的页数

class ContainerPagePool {
public:
    // 公共构造/析构 - 由 WorldContext 管理生命周期
    ContainerPagePool();
    ~ContainerPagePool();
    
    ContainerPagePool(const ContainerPagePool&) = delete;
    ContainerPagePool& operator=(const ContainerPagePool&) = delete;
    
    // ========================================================================
    // 内部类型 (public 以便模板函数访问)
    // ========================================================================
    
    template <size_t N>
    struct PageBlock {
        ContainerPage<N> pages[PAGE_BLOCK_SIZE];
    };
    
    template <size_t N>
    struct ShardedPagePool {
        // 使用指针数组，扩容时只增加新的 Block 指针，旧 Block 地址不变
        std::vector<std::unique_ptr<PageBlock<N>>> blocks;
        std::vector<uint32_t> free_list;
        size_t total_allocated = 0;  // 已分配的总页数
        mutable SpinLock lock;
    };
    
    // ========================================================================
    // ID 编码/解码 (public 以便模板函数访问)
    // ========================================================================
    
    // ID 布局: [31:30] 页类型(2位) | [29:26] 分片(4位) | [25:0] 池内索引(26位)
    static constexpr uint32_t INDEX_BITS = 26;
    static constexpr uint32_t INDEX_MASK = (1u << INDEX_BITS) - 1;
    
    static uint32_t makePageId(PageType type, uint32_t shard, uint32_t index) {
        return (static_cast<uint32_t>(type) << 30) | 
               (shard << INDEX_BITS) | 
               (index & INDEX_MASK);
    }
    
    static void decodePageId(uint32_t pageId, PageType& type, uint32_t& shard, uint32_t& index) {
        type = static_cast<PageType>(pageId >> 30);
        shard = (pageId >> INDEX_BITS) & PAGE_POOL_SHARD_MASK;
        index = pageId & INDEX_MASK;
    }
    
    // ========================================================================
    // 页分配
    // ========================================================================
    
    /**
     * 分配指定槽位数的页
     * 自动选择最小的合适页类型
     * 
     * @param slotCount 需要的槽位数
     * @param ownerId 所属实体 ID
     * @return 页 ID (失败返回 CONTAINER_NULL_REF)
     */
    uint32_t allocPage(uint8_t slotCount, uint32_t ownerId = CONTAINER_NULL_REF);
    
    /**
     * 分配指定类型的页
     */
    uint32_t allocPageByType(PageType type, uint32_t ownerId = CONTAINER_NULL_REF);
    
    /**
     * 释放页
     */
    void freePage(uint32_t pageId);
    
    // ========================================================================
    // 页访问 (无锁，指针稳定)
    // ========================================================================
    
    /**
     * 获取页头 (通用访问)
     * 注意: 返回的指针在页生命周期内稳定
     */
    PageHeader* getPageHeader(uint32_t pageId);
    const PageHeader* getPageHeader(uint32_t pageId) const;
    
    /**
     * 获取槽位数据 (通用访问)
     * 
     * @param pageId 页 ID
     * @param slotIndex 槽位索引
     * @return 槽位指针 (失败返回 nullptr)
     */
    SlotData* getSlot(uint32_t pageId, uint8_t slotIndex);
    const SlotData* getSlot(uint32_t pageId, uint8_t slotIndex) const;
    
    /**
     * 获取所有槽位数组 (用于批量操作)
     */
    SlotData* getSlots(uint32_t pageId, uint8_t* outCount);
    
    /**
     * 获取类型化页 (用于已知类型的高效访问)
     */
    template <size_t N>
    ContainerPage<N>* getTypedPage(uint32_t pageId);
    
    // ========================================================================
    // 链表操作
    // ========================================================================
    
    /**
     * 链接两个页 (用于大容器)
     */
    void linkPages(uint32_t firstPageId, uint32_t secondPageId);
    
    /**
     * 断开页链接
     */
    void unlinkPage(uint32_t pageId);
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    /** 获取各类型页的使用数量 */
    size_t getUsedCount(PageType type) const;
    
    /** 获取总页数 */
    size_t getTotalPageCount() const;
    
    /** 获取内存使用量 */
    size_t getMemoryUsage() const;
    
    /** 清空所有页 (调试/测试) */
    void clear();

private:
    // 每种页类型 16 个分片
    std::array<ShardedPagePool<5>,  PAGE_POOL_SHARD_COUNT> pool5_shards_;
    std::array<ShardedPagePool<9>,  PAGE_POOL_SHARD_COUNT> pool9_shards_;
    std::array<ShardedPagePool<27>, PAGE_POOL_SHARD_COUNT> pool27_shards_;
    std::array<ShardedPagePool<54>, PAGE_POOL_SHARD_COUNT> pool54_shards_;
    
    // 用于轮询分配的原子计数器
    std::atomic<uint32_t> alloc_counter_{0};
    
    static PageType selectPageType(uint8_t slotCount);
    
    // 获取页指针的模板方法
    template <size_t N>
    ContainerPage<N>* getPagePtr(std::array<ShardedPagePool<N>, PAGE_POOL_SHARD_COUNT>& pools,
                                  uint32_t shard, uint32_t index);
};

// ============================================================================
// BlobStore - 二进制大对象存储 (Content-Based Deduplication, Per-World)
// ============================================================================

/**
 * 二进制大对象存储池 (Per-World)
 * 
 * 用于存储物品的额外数据（附魔、自定义NBT、组件等）
 * 
 * 特性:
 * - 内容去重 (Content-Based Deduplication): 相同二进制内容返回相同 ID
 * - 引用计数: 相同数据共享存储，100把相同附魔剑只占一份内存
 * - 不可变 (Immutable): 一旦创建不修改
 * - 线程安全
 * - Per-World 隔离，通过 WorldContext 管理
 */
class BlobStore {
public:
    // 公共构造/析构 - 由 WorldContext 管理生命周期
    BlobStore();
    ~BlobStore();
    
    BlobStore(const BlobStore&) = delete;
    BlobStore& operator=(const BlobStore&) = delete;
    
    /**
     * 添加或获取数据 (自动去重)
     * 
     * @param data 二进制数据
     * @param size 数据大小
     * @return 池内 ID (用于 SlotData.extra_ref)
     */
    uint32_t intern(const void* data, uint32_t size);
    
    /**
     * 获取数据
     * 
     * @param id 池内 ID
     * @param outSize [out] 输出数据大小
     * @return 数据指针 (不存在返回 nullptr)
     */
    const void* get(uint32_t id, uint32_t* outSize) const;
    
    /**
     * 增加引用计数
     */
    void addRef(uint32_t id);
    
    /**
     * 减少引用计数
     * 引用归零时不立即删除，留待 GC
     */
    void release(uint32_t id);
    
    /** 获取唯一条目数 */
    size_t size() const;
    
    /** 获取总引用数 */
    size_t totalRefs() const;
    
    /** 清空池 (调试/测试) */
    void clear();

private:
    /** 计算数据的哈希值 (FNV-1a 64-bit) */
    static uint64_t computeHash(const void* data, uint32_t size);
    
    struct Entry {
        std::vector<uint8_t> data;
        std::atomic<uint32_t> ref_count{0};
        
        Entry() = default;
        Entry(const void* d, uint32_t sz, uint32_t rc) 
            : data(static_cast<const uint8_t*>(d), 
                   static_cast<const uint8_t*>(d) + sz)
            , ref_count(rc) {}
        
        // 移动构造 (std::atomic 不可拷贝)
        Entry(Entry&& other) noexcept 
            : data(std::move(other.data))
            , ref_count(other.ref_count.load(std::memory_order_relaxed)) {}
        
        Entry& operator=(Entry&& other) noexcept {
            data = std::move(other.data);
            ref_count.store(other.ref_count.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
            return *this;
        }
        
        // 禁止拷贝
        Entry(const Entry&) = delete;
        Entry& operator=(const Entry&) = delete;
    };
    
    std::vector<Entry> entries_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> hash_to_ids_;  // hash → 可能的 ID 列表 (处理冲突)
    mutable std::mutex mutex_;
};

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * 递归读取容器内容
 * 
 * @param pageId 起始页 ID
 * @param callback 回调函数 (depth, pageId, slotIndex, slot) → bool (返回 false 停止)
 * @param maxDepth 最大递归深度
 */
template <typename Callback>
void traverseContainer(uint32_t pageId, Callback callback, ContainerPagePool& pool, 
                       uint8_t maxDepth = MAX_CONTAINER_NESTING_DEPTH);

/**
 * 检查容器是否存在环形引用
 * 
 * @param pageId 起始页 ID
 * @param pool ContainerPagePool 引用（从 WorldContext 获取）
 * @param maxDepth 最大检测深度 (超过视为有环)
 * @return true = 存在环形引用或超过最大深度
 */
bool hasCircularReference(uint32_t pageId, ContainerPagePool& pool, uint8_t maxDepth = 32);

// ============================================================================
// ContainerSerializer - 容器序列化/反序列化辅助类
// ============================================================================

/**
 * 容器序列化工具
 * 
 * 序列化格式 (字节对齐):
 * ┌──────────────────────────────────────────────────────────────────────────┐
 * │ Header (8 bytes)                                                          │
 * │  [0-1]   version: uint16       = 1                                        │
 * │  [2-3]   page_count: uint16    = 页数量                                   │
 * │  [4-7]   blob_count: uint32    = Blob 数量                                │
 * ├──────────────────────────────────────────────────────────────────────────┤
 * │ Page Index (page_count × 8 bytes)                                         │
 * │  [0-3]   old_page_id: uint32   = 原始页 ID (用于映射)                     │
 * │  [4]     page_type: uint8      = 页类型                                   │
 * │  [5]     slot_count: uint8                                                │
 * │  [6-7]   data_offset: uint16   = 页数据相对于 Pages Data 区的偏移 (×16)   │
 * ├──────────────────────────────────────────────────────────────────────────┤
 * │ Pages Data (变长, 紧凑存储)                                                │
 * │  - 每页: PageHeader(16B) + Slots(slot_count × 16B)                        │
 * │  - 注意: next_page/parent_slot 使用原始 ID，反序列化时需重映射            │
 * ├──────────────────────────────────────────────────────────────────────────┤
 * │ Blob Index (blob_count × 8 bytes)                                         │
 * │  [0-3]   old_blob_id: uint32   = 原始 Blob ID                             │
 * │  [4-7]   data_size: uint32     = Blob 数据大小                            │
 * ├──────────────────────────────────────────────────────────────────────────┤
 * │ Blob Data (变长)                                                           │
 * │  - 连续存储各 Blob 的数据                                                  │
 * └──────────────────────────────────────────────────────────────────────────┘
 */
class ContainerSerializer {
public:
    /** 序列化版本 */
    static constexpr uint16_t SERIALIZATION_VERSION = 1;
    
    /**
     * 收集并序列化一组容器页及其引用的 Blob
     * 
     * @param pageIds 要序列化的根页 ID 列表
     * @param buffer 输出缓冲区
     * @param pool ContainerPagePool 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     * @return 序列化后的数据大小，失败返回 0
     */
    static size_t serialize(const std::vector<uint32_t>& pageIds, std::vector<uint8_t>& buffer,
                            ContainerPagePool& pool, BlobStore& blobStore);
    
    /**
     * 获取序列化所需的缓冲区大小
     * 
     * @param pool ContainerPagePool 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     */
    static size_t getSerializedSize(const std::vector<uint32_t>& pageIds,
                                     ContainerPagePool& pool, BlobStore& blobStore);
    
    /**
     * 反序列化容器数据
     * 
     * @param data 输入数据
     * @param size 数据大小
     * @param idMapping 输出: 旧页 ID → 新页 ID 的映射
     * @param pool ContainerPagePool 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     * @return true = 成功
     */
    static bool deserialize(const void* data, size_t size,
                            std::unordered_map<uint32_t, uint32_t>& idMapping,
                            ContainerPagePool& pool, BlobStore& blobStore);
    
    /**
     * 从缓冲区获取头信息（无需完全解析）
     */
    struct Header {
        uint16_t version;
        uint16_t pageCount;
        uint32_t blobCount;
    };
    static bool readHeader(const void* data, size_t size, Header& header);

private:
    struct PageIndexEntry {
        uint32_t old_page_id;
        uint8_t  page_type;
        uint8_t  slot_count;
        uint16_t data_offset;  // ×16 字节
    };
    static_assert(sizeof(PageIndexEntry) == 8, "PageIndexEntry must be 8 bytes");
    
    struct BlobIndexEntry {
        uint32_t old_blob_id;
        uint32_t data_size;
    };
    static_assert(sizeof(BlobIndexEntry) == 8, "BlobIndexEntry must be 8 bytes");
    
    // 收集容器引用的所有页和 Blob（递归）
    static void collectPagesAndBlobs(uint32_t pageId,
                                      std::vector<uint32_t>& pageIds,
                                      std::vector<uint32_t>& blobIds,
                                      ContainerPagePool& pool,
                                      uint8_t depth = 0);
};

} // namespace crust

#endif // CRUST_CONTAINER_STORAGE_H


