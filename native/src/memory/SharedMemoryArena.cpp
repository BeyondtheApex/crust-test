/**
 * SharedMemoryArena - 分段共享内存 Arena 管理器实现
 */

#include "memory/SharedMemoryArena.h"
#include "sync/SharedDirtyTracker.h"
#include "world/SharedRegionTable.h"
#include <cstring>
#include <stdexcept>
#include <algorithm>

#ifdef _WIN32
#include <windows.h>
#endif

namespace crust {
namespace memory {

// ============================================================================
// 构造与析构
// ============================================================================

SharedMemoryArena::SharedMemoryArena() = default;

SharedMemoryArena::~SharedMemoryArena() {
    close();
}

// ============================================================================
// 单例实现
// ============================================================================

SharedMemoryArena& SharedMemoryArena::getInstance() {
    static SharedMemoryArena instance;
    return instance;
}

// ============================================================================
// 辅助方法
// ============================================================================

std::string SharedMemoryArena::makeSegmentName(size_t index) const {
    if (index == 0) {
        return baseName_;
    }
    return baseName_ + "_" + std::to_string(index);
}

// ============================================================================
// 创建共享内存 (主进程)
// ============================================================================

bool SharedMemoryArena::create(const char* name, size_t segmentSize) {
    std::lock_guard<std::mutex> lock(growMutex_);
    
    if (isInitialized()) {
        return false;  // 已初始化
    }
    
    if (segmentSize < MASTER_HEADER_SIZE * 2) {
        return false;  // 太小
    }
    
    baseName_ = name;
    defaultSegmentSize_ = segmentSize;
    readOnly_ = false;
    isOwner_ = true;
    
    // 创建 Master 段 (段0)
    if (!createSegment(0, segmentSize)) {
        close();
        return false;
    }
    
    // 初始化 Master Header
    initializeMasterHeader();
    
    return true;
}

bool SharedMemoryArena::createSegment(size_t index, size_t size) {
    std::string segmentName = makeSegmentName(index);
    
#ifdef _WIN32
    // 转换为宽字符
    int len = MultiByteToWideChar(CP_UTF8, 0, segmentName.c_str(), -1, nullptr, 0);
    std::wstring wname(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, segmentName.c_str(), -1, &wname[0], len);
    
    // 创建文件映射
    LARGE_INTEGER fileSize;
    fileSize.QuadPart = static_cast<LONGLONG>(size);
    
    HANDLE hMapping = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        fileSize.HighPart,
        fileSize.LowPart,
        wname.c_str()
    );
    
    if (!hMapping) {
        return false;
    }
    
    // 映射视图
    void* base = MapViewOfFile(hMapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!base) {
        CloseHandle(hMapping);
        return false;
    }
    
    // 添加到段列表
    Segment seg;
    seg.baseAddress = base;
    seg.size = size;
    seg.name = segmentName;
    seg.hFileMapping = hMapping;
    
    if (index >= segments_.size()) {
        segments_.resize(index + 1);
    }
    segments_[index] = std::move(seg);
    
    // 初始化段头部
    initializeSegmentHeader(index);
    
    return true;
#else
    // Unix/Linux: 使用 POSIX 共享内存
    int fd = shm_open(segmentName.c_str(), O_CREAT | O_RDWR, 0666);
    if (fd < 0) {
        return false;
    }
    
    if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
        ::close(fd);
        shm_unlink(segmentName.c_str());
        return false;
    }
    
    void* base = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        ::close(fd);
        shm_unlink(segmentName.c_str());
        return false;
    }
    
    Segment seg;
    seg.baseAddress = base;
    seg.size = size;
    seg.name = segmentName;
    seg.shmFd = fd;
    
    if (index >= segments_.size()) {
        segments_.resize(index + 1);
    }
    segments_[index] = std::move(seg);
    
    initializeSegmentHeader(index);
    
    return true;
#endif
}

// ============================================================================
// 初始化 Header
// ============================================================================

void SharedMemoryArena::initializeMasterHeader() {
    if (segments_.empty()) return;
    
    MasterHeader* header = getMasterHeader();
    if (!header) return;
    
    // 清零整个 header 区域
    std::memset(header, 0, MASTER_HEADER_SIZE);
    
    // 设置基本字段
    header->base.magic = SHARED_ARENA_MAGIC;
    header->base.version = SHARED_ARENA_VERSION;
    header->base.segmentIndex = 0;
    header->base.segmentSize = segments_[0].size;
    
    // 段管理
    header->segmentCount.store(1, std::memory_order_release);
    header->maxSegments = MAX_SEGMENTS;
    
    // 记录段0信息
    std::strncpy(header->segments[0].name, segments_[0].name.c_str(), 63);
    header->segments[0].name[63] = '\0';
    header->segments[0].size = segments_[0].size;
    header->segments[0].status = 1;  // 活跃
    
    // 计算 DirtyTracker 位置 (紧跟在 header 后面)
    size_t dirtyTrackerSize = sync::SharedDirtyTracker::getRequiredSize();
    size_t dirtyTrackerOffset = MASTER_HEADER_SIZE;
    dirtyTrackerOffset = (dirtyTrackerOffset + 63) & ~63ULL;
    
    header->dirtyTrackerOffset = dirtyTrackerOffset;
    header->dirtyTrackerSize = dirtyTrackerSize;
    
    // 计算 RegionTable 位置 (紧跟在 DirtyTracker 后面)
    size_t regionTableOffset = dirtyTrackerOffset + dirtyTrackerSize;
    regionTableOffset = (regionTableOffset + 63) & ~63ULL;
    size_t regionTableSize = world::SharedRegionTable::getRequiredSize();
    
    header->regionTableOffset = regionTableOffset;
    header->regionTableSize = regionTableSize;
    
    // 初始化 bump allocator (跳过 header、DirtyTracker 和 RegionTable)
    size_t allocStart = regionTableOffset + regionTableSize;
    allocStart = (allocStart + 63) & ~63ULL;
    header->base.allocatedOffset.store(allocStart, std::memory_order_release);
    header->arenaCount.store(0, std::memory_order_release);
    
    // 初始化 DirtyTracker
    void* dirtyTrackerAddr = static_cast<uint8_t*>(segments_[0].baseAddress) + dirtyTrackerOffset;
    sync::SharedDirtyTracker tracker;
    tracker.initialize(dirtyTrackerAddr);
    
    // 初始化 RegionTable
    void* regionTableAddr = static_cast<uint8_t*>(segments_[0].baseAddress) + regionTableOffset;
    world::SharedRegionTable regionTable;
    regionTable.initialize(regionTableAddr);
}

void SharedMemoryArena::initializeSegmentHeader(size_t index) {
    if (index >= segments_.size()) return;
    if (index == 0) return;  // Master 段使用 initializeMasterHeader
    
    Segment& seg = segments_[index];
    SegmentHeader* header = static_cast<SegmentHeader*>(seg.baseAddress);
    
    // 清零头部区域
    std::memset(header, 0, SEGMENT_HEADER_SIZE);
    
    header->magic = SHARED_ARENA_MAGIC;
    header->version = SHARED_ARENA_VERSION;
    header->segmentIndex = static_cast<uint32_t>(index);
    header->segmentSize = seg.size;
    
    // 初始化 bump allocator
    size_t allocStart = SEGMENT_HEADER_SIZE;
    allocStart = (allocStart + 63) & ~63ULL;
    header->allocatedOffset.store(allocStart, std::memory_order_release);
}

// ============================================================================
// 打开共享内存 (调试进程)
// ============================================================================

bool SharedMemoryArena::open(const char* name, bool readOnly) {
    std::lock_guard<std::mutex> lock(growMutex_);
    
    if (isInitialized()) {
        return false;
    }
    
    baseName_ = name;
    readOnly_ = readOnly;
    isOwner_ = false;
    
    // 先打开 Master 段
    if (!openSegment(name, 0, readOnly)) {
        close();
        return false;
    }
    
    // 读取 MasterHeader 获取所有段信息，打开其他段
    checkAndOpenNewSegments();
    
    return true;
}

bool SharedMemoryArena::openSegment(const char* name, size_t index, bool readOnly) {
#ifdef _WIN32
    int len = MultiByteToWideChar(CP_UTF8, 0, name, -1, nullptr, 0);
    std::wstring wname(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, name, -1, &wname[0], len);
    
    DWORD access = readOnly ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS;
    
    HANDLE hMapping = OpenFileMappingW(access, FALSE, wname.c_str());
    if (!hMapping) {
        return false;
    }
    
    // 先映射 header 获取大小
    size_t headerSize = (index == 0) ? MASTER_HEADER_SIZE : SEGMENT_HEADER_SIZE;
    void* headerView = MapViewOfFile(hMapping, access, 0, 0, headerSize);
    if (!headerView) {
        CloseHandle(hMapping);
        return false;
    }
    
    // 验证 magic
    SegmentHeader* header = static_cast<SegmentHeader*>(headerView);
    if (header->magic != SHARED_ARENA_MAGIC) {
        UnmapViewOfFile(headerView);
        CloseHandle(hMapping);
        return false;
    }
    
    size_t fullSize = static_cast<size_t>(header->segmentSize);
    UnmapViewOfFile(headerView);
    
    // 重新映射完整大小
    void* base = MapViewOfFile(hMapping, access, 0, 0, fullSize);
    if (!base) {
        CloseHandle(hMapping);
        return false;
    }
    
    Segment seg;
    seg.baseAddress = base;
    seg.size = fullSize;
    seg.name = name;
    seg.hFileMapping = hMapping;
    
    if (index >= segments_.size()) {
        segments_.resize(index + 1);
    }
    segments_[index] = std::move(seg);
    
    return true;
#else
    // Unix/Linux
    int flags = readOnly ? O_RDONLY : O_RDWR;
    int fd = shm_open(name, flags, 0666);
    if (fd < 0) {
        return false;
    }
    
    size_t headerSize = (index == 0) ? MASTER_HEADER_SIZE : SEGMENT_HEADER_SIZE;
    int prot = readOnly ? PROT_READ : (PROT_READ | PROT_WRITE);
    
    void* headerView = mmap(nullptr, headerSize, prot, MAP_SHARED, fd, 0);
    if (headerView == MAP_FAILED) {
        ::close(fd);
        return false;
    }
    
    SegmentHeader* header = static_cast<SegmentHeader*>(headerView);
    if (header->magic != SHARED_ARENA_MAGIC) {
        munmap(headerView, headerSize);
        ::close(fd);
        return false;
    }
    
    size_t fullSize = static_cast<size_t>(header->segmentSize);
    munmap(headerView, headerSize);
    
    void* base = mmap(nullptr, fullSize, prot, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        ::close(fd);
        return false;
    }
    
    Segment seg;
    seg.baseAddress = base;
    seg.size = fullSize;
    seg.name = name;
    seg.shmFd = fd;
    
    if (index >= segments_.size()) {
        segments_.resize(index + 1);
    }
    segments_[index] = std::move(seg);
    
    return true;
#endif
}

// ============================================================================
// 检查并打开新段 (GUI 端懒加载)
// ============================================================================

size_t SharedMemoryArena::checkAndOpenNewSegments() {
    if (segments_.empty()) return 0;
    
    MasterHeader* master = getMasterHeader();
    if (!master) return 0;
    
    uint32_t remoteCount = master->segmentCount.load(std::memory_order_acquire);
    size_t localCount = segments_.size();
    size_t opened = 0;
    
    for (size_t i = localCount; i < remoteCount && i < MAX_SEGMENTS; ++i) {
        const char* segName = master->segments[i].name;
        if (segName[0] != '\0' && master->segments[i].status == 1) {
            if (openSegment(segName, i, readOnly_)) {
                ++opened;
            }
        }
    }
    
    return opened;
}

// ============================================================================
// 关闭共享内存
// ============================================================================

void SharedMemoryArena::close() {
    std::lock_guard<std::mutex> lock(growMutex_);
    
    for (auto& seg : segments_) {
        closeSegment(seg);
    }
    segments_.clear();
    baseName_.clear();
    readOnly_ = false;
    isOwner_ = false;
}

void SharedMemoryArena::closeSegment(Segment& segment) {
#ifdef _WIN32
    if (segment.baseAddress) {
        UnmapViewOfFile(segment.baseAddress);
        segment.baseAddress = nullptr;
    }
    if (segment.hFileMapping) {
        CloseHandle(segment.hFileMapping);
        segment.hFileMapping = nullptr;
    }
#else
    if (segment.baseAddress && segment.baseAddress != MAP_FAILED) {
        munmap(segment.baseAddress, segment.size);
        segment.baseAddress = nullptr;
    }
    if (segment.shmFd >= 0) {
        ::close(segment.shmFd);
        segment.shmFd = -1;
    }
#endif
    segment.size = 0;
    segment.name.clear();
}

// ============================================================================
// 扩容 (创建新段)
// ============================================================================

bool SharedMemoryArena::grow() {
    std::lock_guard<std::mutex> lock(growMutex_);
    return growInternal();
}

bool SharedMemoryArena::growInternal() {
    // 内部版本，调用者需要持有 growMutex_
    if (!isOwner_ || readOnly_) {
        return false;
    }
    
    MasterHeader* master = getMasterHeader();
    if (!master) return false;
    
    uint32_t currentCount = master->segmentCount.load(std::memory_order_acquire);
    if (currentCount >= MAX_SEGMENTS) {
        return false;  // 已达到最大段数
    }
    
    size_t newIndex = currentCount;
    
    // 创建新段
    if (!createSegment(newIndex, defaultSegmentSize_)) {
        return false;
    }
    
    // 更新 MasterHeader 中的段信息
    std::strncpy(master->segments[newIndex].name, segments_[newIndex].name.c_str(), 63);
    master->segments[newIndex].name[63] = '\0';
    master->segments[newIndex].size = segments_[newIndex].size;
    master->segments[newIndex].status = 1;
    
    // 原子递增段计数
    master->segmentCount.fetch_add(1, std::memory_order_release);
    
    return true;
}

// ============================================================================
// 分配 Arena
// ============================================================================

void* SharedMemoryArena::allocateArena(size_t size, size_t alignment, 
                                        SharedPoolId poolId, uint32_t slotSize) {
    std::lock_guard<std::mutex> lock(growMutex_);
    
    if (!isInitialized() || readOnly_) {
        return nullptr;
    }
    
    // 确保 alignment 至少是 SHARED_ARENA_ALIGNMENT
    if (alignment < SHARED_ARENA_ALIGNMENT) {
        alignment = SHARED_ARENA_ALIGNMENT;
    }
    
    // 尝试从现有段分配
    for (size_t i = 0; i < segments_.size(); ++i) {
        void* ptr = allocateFromSegment(i, size, alignment, poolId, slotSize);
        if (ptr) {
            return ptr;
        }
    }
    
    // 所有段都满了，尝试扩容 (使用内部版本，因为已持锁)
    if (!growInternal()) {
        return nullptr;  // 扩容失败
    }
    
    // 从新段分配
    return allocateFromSegment(segments_.size() - 1, size, alignment, poolId, slotSize);
}

void* SharedMemoryArena::allocateFromSegment(size_t segmentIndex, size_t size, size_t alignment,
                                              SharedPoolId poolId, uint32_t slotSize) {
    if (segmentIndex >= segments_.size()) return nullptr;
    
    Segment& seg = segments_[segmentIndex];
    SegmentHeader* header = static_cast<SegmentHeader*>(seg.baseAddress);
    
    // 原子分配
    uint64_t oldOffset, newOffset, alignedOffset;
    do {
        oldOffset = header->allocatedOffset.load(std::memory_order_acquire);
        alignedOffset = (oldOffset + alignment - 1) & ~(alignment - 1);
        newOffset = alignedOffset + size;
        
        if (newOffset > seg.size) {
            return nullptr;  // 本段空间不足
        }
        
    } while (!header->allocatedOffset.compare_exchange_weak(
        oldOffset, newOffset,
        std::memory_order_release,
        std::memory_order_relaxed));
    
    // 记录到全局 arena 表 (只在 Master 段)
    MasterHeader* master = getMasterHeader();
    if (master) {
        uint32_t arenaIndex = master->arenaCount.fetch_add(1, std::memory_order_acq_rel);
        if (arenaIndex < MAX_POOL_ARENAS) {
            PoolArenaInfo& info = master->arenas[arenaIndex];
            info.segmentIndex = static_cast<uint16_t>(segmentIndex);
            info.reserved = 0;
            info.offset = static_cast<uint32_t>(alignedOffset);
            info.size = static_cast<uint32_t>(size);
            info.slotSize = slotSize;
            info.poolId = static_cast<uint32_t>(poolId);
            info.padding = 0;
        }
    }
    
    // 返回指针
    return static_cast<uint8_t*>(seg.baseAddress) + alignedOffset;
}
// ============================================================================
// 地址转换
// ============================================================================

ShmHandle SharedMemoryArena::toHandle(const void* ptr) const {
    if (!ptr) return ShmHandle::null();
    
    const uint8_t* p = static_cast<const uint8_t*>(ptr);
    
    // 遍历所有段查找指针所属的段
    for (size_t i = 0; i < segments_.size(); ++i) {
        const Segment& seg = segments_[i];
        const uint8_t* base = static_cast<const uint8_t*>(seg.baseAddress);
        
        if (p >= base && p < base + seg.size) {
            ShmHandle handle;
            handle.segmentIndex = static_cast<uint16_t>(i);
            handle.reserved = 0;
            handle.offset = static_cast<uint32_t>(p - base);
            return handle;
        }
    }
    
    return ShmHandle::null();
}

void* SharedMemoryArena::toPtr(ShmHandle handle) const {
    if (handle.isNull()) return nullptr;
    if (handle.segmentIndex >= segments_.size()) return nullptr;
    
    const Segment& seg = segments_[handle.segmentIndex];
    if (handle.offset >= seg.size) return nullptr;
    
    return static_cast<uint8_t*>(seg.baseAddress) + handle.offset;
}

// 旧版兼容 (只对段0有效)
uint64_t SharedMemoryArena::ptrToOffset(const void* ptr) const {
    ShmHandle handle = toHandle(ptr);
    if (handle.isNull() || handle.segmentIndex != 0) return 0;
    return handle.offset;
}

void* SharedMemoryArena::offsetToPtr(uint64_t offset) const {
    ShmHandle handle;
    handle.segmentIndex = 0;
    handle.reserved = 0;
    handle.offset = static_cast<uint32_t>(offset);
    return toPtr(handle);
}

// ============================================================================
// 统计信息
// ============================================================================

size_t SharedMemoryArena::getTotalSize() const {
    size_t total = 0;
    for (const auto& seg : segments_) {
        total += seg.size;
    }
    return total;
}

size_t SharedMemoryArena::getAllocatedSize() const {
    if (!isInitialized()) return 0;
    
    size_t total = 0;
    for (const auto& seg : segments_) {
        SegmentHeader* header = static_cast<SegmentHeader*>(seg.baseAddress);
        if (header) {
            total += header->allocatedOffset.load(std::memory_order_acquire);
        }
    }
    return total;
}

size_t SharedMemoryArena::getRemainingSize() const {
    if (!isInitialized()) return 0;
    return getTotalSize() - getAllocatedSize();
}

void* SharedMemoryArena::getDirtyTrackerAddress() const {
    if (!isInitialized()) return nullptr;
    
    MasterHeader* header = getMasterHeader();
    if (!header || header->dirtyTrackerOffset == 0) return nullptr;
    
    return static_cast<uint8_t*>(segments_[0].baseAddress) + header->dirtyTrackerOffset;
}

void* SharedMemoryArena::getRegionTableAddress() const {
    if (!isInitialized()) return nullptr;
    
    MasterHeader* header = getMasterHeader();
    if (!header || header->regionTableOffset == 0) return nullptr;
    
    return static_cast<uint8_t*>(segments_[0].baseAddress) + header->regionTableOffset;
}

} // namespace memory
} // namespace crust