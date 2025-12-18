#include "section/Section.h"
#include "memory/GlobalPools.h"
#include "memory/Allocator.h"
#include "memory/GlobalStats.h"
#include "BlockStateRegistry.h"
#include <new>
#include <algorithm>
#include <cstring>
#include <unordered_map>  // for computeLODFromBlocks

namespace crust {

// ============================================================================
// 内存管理辅助 (Aligned Allocation)
// ============================================================================

SectionData* Section::allocateSectionData() {
    // 分配 64 字节对齐的内存块
    // 注意: 这里假设 memory::allocate_aligned 支持对齐分配
    // 如果没有，可以使用 std::aligned_alloc 或 _mm_malloc
    void* ptr = memory::allocate_aligned(sizeof(SectionData), alignof(SectionData));
    if (!ptr) {
        throw std::bad_alloc();
    }
    
    // 构造对象 (POD 实际上不需要构造，但为了安全调用 initEmpty)
    SectionData* data = new(ptr) SectionData();
    data->initEmpty();
    return data;
}

void Section::freeSectionData(SectionData* ptr) {
    if (ptr) {
        // 调用析构 (对于 POD 可省略，但保持 C++ 语义)
        ptr->~SectionData();
        memory::deallocate_aligned(ptr);
    }
}

// ============================================================================
// 自定义内存分配 (Section 本身)
// ============================================================================

void* Section::operator new(size_t size) {
    return memory::allocate_object(size);
}

void Section::operator delete(void* ptr) noexcept {
    memory::deallocate_object(ptr);
}

// ============================================================================
// 构造与析构
// ============================================================================

Section::Section()
    : lod_()
    , state_(SectionState::EMPTY)
    , flags_(0)
    , biome_palette_size_(1)
    , data_(nullptr)
    , version_(0)
    , dominant_biome_id_(0)
    , reserved_(0)
{
}

Section::Section(uint16_t uniformBlockId)
    : lod_()
    , state_(SectionState::UNIFORM)
    , flags_(0)
    , biome_palette_size_(1)
    , data_(nullptr)
    , version_(0)
    , dominant_biome_id_(0)
    , reserved_(0)
{
    // 获取共享数据指针 (const uint16_t*)
    const uint16_t* sharedPtr = GlobalPools::getInstance().getUniformBlock(uniformBlockId);
    
    // 【关键】指针伪装：将 uint16_t* 强转存入 SectionData* 槽位
    // 在访问时必须先检查 state_ == INFLATED 才能解引用
    data_ = reinterpret_cast<SectionData*>(const_cast<uint16_t*>(sharedPtr));
    
    // 初始化 LOD
    auto& registry = BlockStateRegistry::instance();
    bool isSolid = !registry.isEmpty(uniformBlockId);
    bool isTicking = registry.isRandomlyTicking(uniformBlockId);
    bool isFluid = registry.hasFluid(uniformBlockId);
    
    lod_ = LODHeader::createUniform(uniformBlockId, isSolid, isTicking, isFluid);
}

Section::Section(const LODHeader& lod)
    : lod_(lod)
    , state_(SectionState::LOD_ONLY)
    , flags_(0)
    , biome_palette_size_(1)
    , data_(nullptr)
    , version_(0)
    , dominant_biome_id_(0)
    , reserved_(0)
{
}

Section::~Section() {
    // 只有 INFLATED 状态才拥有 data_ 的所有权
    if (state_ == SectionState::INFLATED && data_ != nullptr) {
        freeSectionData(data_);
        GlobalStats::getInstance().onSectionDataReleased();
    }
    // UNIFORM 状态下的 data_ 是共享指针，无需释放
}

// 移动构造
Section::Section(Section&& other) noexcept
    : lod_(other.lod_)
    , state_(other.state_)
    , flags_(other.flags_)
    , biome_palette_size_(other.biome_palette_size_)
    , data_(other.data_)
    , dominant_biome_id_(other.dominant_biome_id_)
{
    // 原子变量不能拷贝/移动，重置为 0
    version_.store(0);
    
    // 窃取所有权后，置空源对象
    other.data_ = nullptr;
    other.state_ = SectionState::EMPTY;
}

// 移动赋值
Section& Section::operator=(Section&& other) noexcept {
    if (this != &other) {
        // 1. 释放旧资源
        if (state_ == SectionState::INFLATED && data_) {
            freeSectionData(data_);
        }
        
        // 2. 移动数据
        lod_ = other.lod_;
        state_ = other.state_;
        flags_ = other.flags_;
        biome_palette_size_ = other.biome_palette_size_;
        data_ = other.data_;
        dominant_biome_id_ = other.dominant_biome_id_;
        
        // 版本号重置 (视为新对象)
        version_.store(0);
        
        // 3. 置空源对象
        other.data_ = nullptr;
        other.state_ = SectionState::EMPTY;
    }
    return *this;
}

// ============================================================================
// 状态转换 (CoW 核心)
// ============================================================================

void Section::inflate() {
    if (state_ == SectionState::INFLATED) return;

    // 乐观锁：开始写入状态变更
    beginWrite();

    // 1. 分配完整的 SectionData
    SectionData* newData = nullptr;
    try {
        newData = allocateSectionData();
    } catch (...) {
        endWrite();  // 异常时也要释放锁
        throw;
    }
    
    // 2. 填充数据
    switch (state_) {
        case SectionState::EMPTY:
            // initEmpty 已在 allocate 中调用，无需操作
            break;
            
        case SectionState::UNIFORM:
            // 使用 LOD 中的主导方块填充
            newData->fill(lod_.dominant_block_id);
            break;
            
        case SectionState::LOD_ONLY:
            // 上采样 (这里暂用 fill 简化，理想情况应使用噪声或上层数据)
            newData->fill(lod_.dominant_block_id);
            break;
            
        default:
            break; // Should not happen
    }

    // 3. 同步 Header 信息到 SectionData
    // 这一步很重要，保证 FFM 读取 SectionData 头部时数据正确
    newData->header.lod = lod_;
    newData->header.state = static_cast<uint8_t>(SectionState::INFLATED);
    newData->header.flags = flags_;
    newData->header.biome_palette_size = biome_palette_size_;
    newData->header.dominant_biome_id = dominant_biome_id_;
    // 版本号同步
    newData->header.version.store(version_.load());

    // 4. 切换指针所有权
    SectionState oldState = state_;
    data_ = newData;
    state_ = SectionState::INFLATED;
    
    // 5. 更新统计
    GlobalStats::getInstance().onSectionInflated();
    GlobalStats::getInstance().onStateChange(oldState, SectionState::INFLATED);
    GlobalStats::getInstance().onSectionDataAllocated();

    endWrite();
}

void Section::deflate() {
    if (state_ != SectionState::INFLATED || !data_) return;

    // 乐观锁：开始写入
    beginWrite();

    // 检查数据均匀性
    // 注意: 这里访问的是 data_->blocks，因为已经确定是 INFLATED
    uint16_t firstBlock = data_->blocks[0];
    bool isUniform = true;
    
    // 简单的 SIMD 优化 check (编译器通常会自动向量化)
    for (int i = 1; i < SECTION_VOLUME; ++i) {
        if (data_->blocks[i] != firstBlock) {
            isUniform = false;
            break;
        }
    }

    if (isUniform) {
        // 释放重型数据
        freeSectionData(data_);
        GlobalStats::getInstance().onSectionDataReleased();
        
        if (firstBlock == 0) {
            // 归零为空
            GlobalStats::getInstance().onStateChange(SectionState::INFLATED, SectionState::EMPTY);
            state_ = SectionState::EMPTY;
            data_ = nullptr;
            lod_ = LODHeader(); // Reset LOD to empty
        } else {
            // 归约为 UNIFORM (指针指向全局池)
            GlobalStats::getInstance().onStateChange(SectionState::INFLATED, SectionState::UNIFORM);
            state_ = SectionState::UNIFORM;
            const uint16_t* poolPtr = GlobalPools::getInstance().getUniformBlock(firstBlock);
            data_ = reinterpret_cast<SectionData*>(const_cast<uint16_t*>(poolPtr));
            
            // 重建 Uniform LOD
            auto& reg = BlockStateRegistry::instance();
            lod_ = LODHeader::createUniform(firstBlock, 
                !reg.isEmpty(firstBlock), 
                reg.isRandomlyTicking(firstBlock), 
                reg.hasFluid(firstBlock));
        }
        GlobalStats::getInstance().onSectionDeflated();
    } else {
        // 如果数据不均匀但被强制 deflate (通常是卸载或内存压力)
        // 降级为 LOD_ONLY
        computeLODFromBlocks(); // 确保 LOD 是最新的
        
        freeSectionData(data_);
        GlobalStats::getInstance().onSectionDataReleased();
        data_ = nullptr;
        GlobalStats::getInstance().onStateChange(SectionState::INFLATED, SectionState::LOD_ONLY);
        state_ = SectionState::LOD_ONLY;
        
        GlobalStats::getInstance().onSectionDeflated();
    }

    endWrite();
}

// ============================================================================
// 方块访问
// ============================================================================

uint16_t Section::getBlock(int x, int y, int z) const {
    // 读操作不需要全锁，但可以使用版本号做无锁检测 (这里为了简单省略)
    
    switch (state_) {
        case SectionState::INFLATED:
            // 只有 INFLATED 状态下，data_ 才是真正的 SectionData*
            return data_->getBlock(x, y, z);
            
        case SectionState::UNIFORM:
        case SectionState::LOD_ONLY:
            return lod_.dominant_block_id;
            
        case SectionState::EMPTY:
        default:
            return 0;
    }
}

void Section::setBlock(int x, int y, int z, uint16_t blockId) {
    // 1. 检查是否需要变更 (如果当前已经是 Uniform 且 ID 相同，跳过)
    if (state_ == SectionState::UNIFORM && lod_.dominant_block_id == blockId) {
        return;
    }
    if (state_ == SectionState::EMPTY && blockId == 0) {
        return;
    }

    // 2. 必须膨胀才能写入
    if (needsInflation()) {
        GlobalStats::getInstance().onCowTriggered(); // CoW 触发
        inflate(); // inflate 内部会调用 beginWrite/endWrite
    }

    // 3. 开始写入
    beginWrite();

    // 安全检查
    if (state_ == SectionState::INFLATED && data_) {
        uint16_t oldId = data_->getBlock(x, y, z);
        
        if (oldId != blockId) {
            data_->setBlock(x, y, z, blockId);
            updateCounters(oldId, blockId);
            
            // 标记 Section 和 SectionData 都为脏
            markDirty();
            data_->header.markDirty();
        }
    }

    endWrite();
}

void Section::fill(uint16_t blockId) {
    beginWrite();

    if (state_ == SectionState::INFLATED) {
        // 如果已经是膨胀状态，判断是否应该 deflate
        freeSectionData(data_);
    }

    if (blockId == 0) {
        state_ = SectionState::EMPTY;
        data_ = nullptr;
        lod_ = LODHeader();
    } else {
        state_ = SectionState::UNIFORM;
        // 指向共享池
        data_ = reinterpret_cast<SectionData*>(
            const_cast<uint16_t*>(GlobalPools::getInstance().getUniformBlock(blockId))
        );
        
        auto& reg = BlockStateRegistry::instance();
        lod_ = LODHeader::createUniform(blockId, 
            !reg.isEmpty(blockId), 
            reg.isRandomlyTicking(blockId), 
            reg.hasFluid(blockId));
    }
    
    markDirty();
    endWrite();
}

// ============================================================================
// LOD 与 计数器
// ============================================================================

void Section::recomputeLOD() {
    if (state_ != SectionState::INFLATED || !data_) return;

    beginWrite();
    computeLODFromBlocks();
    // 同步到 SectionData Header
    data_->header.lod = lod_;
    endWrite();
}

void Section::computeLODFromBlocks() {
    if (state_ != SectionState::INFLATED || !data_) return;

    auto& registry = BlockStateRegistry::instance();
    std::unordered_map<uint16_t, int> counts;
    int nonEmpty = 0;
    int ticking = 0;
    int fluid = 0;

    // 遍历 blocks 数组
    const uint16_t* blocks = data_->blocks;
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        uint16_t id = blocks[i];
        counts[id]++;
        
        if (id != 0) { // 假设 0 是空气
            nonEmpty++;
            BlockFlags props = registry.getProperties(id);
            if (registry.isRandomlyTicking(props)) ticking++;
            if (registry.hasFluid(props)) fluid++;
        }
    }

    // 寻找主导方块
    uint16_t domId = 0;
    int maxC = -1;
    for (auto& p : counts) {
        if (p.second > maxC) {
            maxC = p.second;
            domId = p.first;
        }
    }

    lod_.dominant_block_id = domId;
    lod_.nonEmptyCount = nonEmpty;
    lod_.tickingCount = ticking;
    lod_.fluidCount = fluid;
    // 简单计算其他属性
    lod_.average_light = (nonEmpty == 0) ? 15 : 0;
    lod_.physics_mask = (domId != 0) ? 1 : 0; 
}

void Section::updateCounters(uint16_t oldId, uint16_t newId) {
    auto& reg = BlockStateRegistry::instance();
    
    // 获取方块属性
    BlockFlags oldProps = reg.getProperties(oldId);
    BlockFlags newProps = reg.getProperties(newId);
    
    // 更新 nonEmptyCount
    bool oldEmpty = reg.isEmpty(oldProps);
    bool newEmpty = reg.isEmpty(newProps);
    
    if (oldEmpty && !newEmpty) lod_.nonEmptyCount++;
    else if (!oldEmpty && newEmpty) lod_.nonEmptyCount--;
    
    // 更新 tickingCount
    bool oldTicking = reg.isRandomlyTicking(oldProps);
    bool newTicking = reg.isRandomlyTicking(newProps);
    
    if (!oldTicking && newTicking) lod_.tickingCount++;
    else if (oldTicking && !newTicking) lod_.tickingCount--;
    
    // 更新 fluidCount
    bool oldFluid = reg.hasFluid(oldProps);
    bool newFluid = reg.hasFluid(newProps);
    
    if (!oldFluid && newFluid) lod_.fluidCount++;
    else if (oldFluid && !newFluid) lod_.fluidCount--;

    // 同步更新 SectionData 中的副本 (供 FFM 直接读取)
    if (state_ == SectionState::INFLATED && data_) {
        data_->header.lod = lod_;  // 整体同步
    }
}

// ============================================================================
// 辅助方法
// ============================================================================

bool Section::isUniform(const uint16_t* data) const {
    if (!data) return true;
    
    uint16_t first = data[0];
    for (int i = 1; i < SECTION_VOLUME; ++i) {
        if (data[i] != first) {
            return false;
        }
    }
    return true;
}

void Section::upsampleFromLOD() {
    // 简化版本: 全部填充 dominant block
    // TODO: 实现真正的上采样算法 (噪声或从相邻 chunk 插值)
    if (data_) {
        data_->fill(lod_.dominant_block_id);
    }
}

} // namespace crust