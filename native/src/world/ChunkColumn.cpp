/**
 * ChunkColumn - 区块柱管理器实现
 */

#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "BlockStateRegistry.h"
#include "memory/ChunkColumnPool.h"
#include "memory/Allocator.h"
#include "memory/GlobalStats.h"
#include <new>
#include <cstdlib>

#ifdef _MSC_VER
#include <intrin.h>
#else
// GCC/Clang intrinsics
#include <x86intrin.h>
#endif

namespace crust
{

    // ============================================================================
    // 对齐内存分配
    // ============================================================================

    void *ChunkColumn::operator new(size_t size)
    {
        // 使用 ChunkColumnPool 分配（64B 对齐，TLS Cache 优化）
        return ChunkColumnPool::getInstance().allocate();
    }

    void ChunkColumn::operator delete(void *ptr) noexcept
    {
        if (ptr)
        {
            ChunkColumnPool::getInstance().deallocate(ptr);
        }
    }

// 旧的 _aligned_free 代码已被移除
#if 0 // 保留旧代码作为参考
void ChunkColumn_operator_delete_old(void* ptr) {
    if (ptr) {
#ifdef _MSC_VER
        _aligned_free(ptr);
#else
        free(ptr);
#endif
    }
}
#endif // 结束 #if 0 块

    // ============================================================================
    // 构造与析构
    // ============================================================================

    ChunkColumn::ChunkColumn(int chunkX, int chunkZ)
        : chunkX_(chunkX), chunkZ_(chunkZ), sectionCount_(0), cachedTopY_(MIN_SECTION_Y - 1), cachedBottomY_(MAX_SECTION_Y + 1), flags_(FLAG_TOP_DIRTY | FLAG_BOTTOM_DIRTY), phaseAComputed_(false)
    {
        // 初始化 Bitmask 为全 0 (必须清零，用于 hasSection/isSectionNonEmpty 判断)
        std::memset(existsMask_, 0, sizeof(existsMask_));
        std::memset(nonEmptyMask_, 0, sizeof(nonEmptyMask_));

        // 初始化分页数组为全 nullptr (必须清零，用于 getSection 判断)
        std::memset(pages_, 0, sizeof(pages_));
        
        // 初始化 Phase A 生成元数据
        std::memset(surfaceSectionY_, 0, sizeof(surfaceSectionY_));
        std::memset(needsGenerationMask_, 0, sizeof(needsGenerationMask_));
        std::memset(completedMask_, 0, sizeof(completedMask_));
        
        // 初始化 Section 状态缓存数组 (全部为 EMPTY = 0)
        std::memset(sectionStatus_, 0, sizeof(sectionStatus_));

        // 高度图不需要初始化 - 无论是生成世界还是从存档加载，都会完全覆盖
        // heightmapData_ 保持未初始化状态
    }

    ChunkColumn::~ChunkColumn()
    {
        // 删除所有 Section 句柄（Section 的生命周期跟随 ChunkColumn）
        auto& stats = GlobalStats::getInstance();
        auto& pool = SectionPool::getInstance();
        
        for (int i = 0; i < DIRECTORY_SIZE; ++i)
        {
            if (pages_[i])
            {
                // 遍历页内所有 Section 句柄并删除
                for (int j = 0; j < PAGE_SIZE; ++j)
                {
                    uint32_t handle = pages_[i][j];
                    if (handle != SectionPool::INVALID_HANDLE)
                    {
                        Section* section = pool.handleToSection(handle);
                        if (section)
                        {
                            // 记录统计信息
                            SectionState state = section->getState();
                            stats.onSectionDestroyed(state);
                            stats.onSectionReleased();
                            
                            delete section;  // 调用析构函数并归还到池
                        }
                        pages_[i][j] = SectionPool::INVALID_HANDLE;
                    }
                }
                memory::deallocate(pages_[i]);
                pages_[i] = nullptr;
            }
        }

        // 高度图使用固定内存布局，无需手动释放
    }

    // ============================================================================
    // Section 访问
    // ============================================================================

    Section *ChunkColumn::getSection(int sectionY) const
    {
        uint32_t idx = toIndex(sectionY);
        if (!isValidIndex(idx))
        {
            return nullptr;
        }

        // 计算页索引和页内偏移
        uint32_t pageIdx = idx >> PAGE_SHIFT;
        uint32_t offset = idx & PAGE_MASK;

        // 检查页是否存在
        uint32_t* page = pages_[pageIdx];
        if (!page)
        {
            return nullptr;
        }

        // 获取句柄并转换为指针
        uint32_t handle = page[offset];
        if (handle == SectionPool::INVALID_HANDLE)
        {
            return nullptr;
        }
        
        return SectionPool::getInstance().handleToSection(handle);
    }

    void ChunkColumn::setSection(int sectionY, Section *section)
    {
        uint32_t idx = toIndex(sectionY);
        if (!isValidIndex(idx))
        {
            return;
        }

        uint32_t pageIdx = idx >> PAGE_SHIFT;
        uint32_t offset = idx & PAGE_MASK;

        // 如果页不存在，按需分配
        if (!pages_[pageIdx])
        {
            pages_[pageIdx] = static_cast<uint32_t*>(memory::allocate(PAGE_SIZE * sizeof(uint32_t)));
            // 初始化为无效句柄
            for (int i = 0; i < PAGE_SIZE; ++i)
            {
                pages_[pageIdx][i] = SectionPool::INVALID_HANDLE;
            }
        }

        // 获取旧的句柄
        uint32_t oldHandle = pages_[pageIdx][offset];
        Section* oldSection = (oldHandle != SectionPool::INVALID_HANDLE) 
            ? SectionPool::getInstance().handleToSection(oldHandle) 
            : nullptr;

        // 计算新句柄
        uint32_t newHandle = (section != nullptr)
            ? SectionPool::getInstance().ptrToHandle(section)
            : SectionPool::INVALID_HANDLE;
        
        // 设置新的句柄
        pages_[pageIdx][offset] = newHandle;

        // 更新统计
        if (oldSection == nullptr && section != nullptr)
        {
            // 新增 Section
            sectionCount_++;
            setBit(existsMask_, idx);

            // 更新 nonEmptyMask_ (如果 Section 非空)
            if (!section->isEmpty())
            {
                setBit(nonEmptyMask_, idx);
            }
            
            // 同步 sectionStatus_ 缓存
            sectionStatus_[idx] = static_cast<uint8_t>(section->getGenerationStatus());
        }
        else if (oldSection != nullptr && section == nullptr)
        {
            // 移除 Section
            sectionCount_--;
            clearBit(existsMask_, idx);
            clearBit(nonEmptyMask_, idx);

            // 标记缓存为脏
            flags_ |= (FLAG_TOP_DIRTY | FLAG_BOTTOM_DIRTY);
            
            // 清空 sectionStatus_ 缓存
            sectionStatus_[idx] = static_cast<uint8_t>(GenerationStatus::EMPTY);
        }
        else if (oldSection != nullptr && section != nullptr)
        {
            // 替换 Section - 更新 nonEmptyMask_
            if (!section->isEmpty())
            {
                setBit(nonEmptyMask_, idx);
            }
            else
            {
                clearBit(nonEmptyMask_, idx);
            }
            
            // 同步 sectionStatus_ 缓存
            sectionStatus_[idx] = static_cast<uint8_t>(section->getGenerationStatus());
        }
    }

    void ChunkColumn::setSectionByHandle(int sectionY, Section* section, uint32_t handle)
    {
        // 边界检查
        if (sectionY < MIN_SECTION_Y || sectionY > MAX_SECTION_Y)
        {
            return;
        }

        const int idx = sectionY + Y_OFFSET;
        const int pageIdx = idx >> PAGE_SHIFT;
        const int offset = idx & PAGE_MASK;

        // 分配页面（如需要）
        if (!pages_[pageIdx])
        {
            if (section == nullptr && handle == SectionPool::INVALID_HANDLE)
            {
                return; // 无需操作
            }
            // 使用项目的内存分配器保持一致性
            pages_[pageIdx] = static_cast<uint32_t*>(memory::allocate(PAGE_SIZE * sizeof(uint32_t)));
            for (int i = 0; i < PAGE_SIZE; ++i)
            {
                pages_[pageIdx][i] = SectionPool::INVALID_HANDLE;
            }
        }

        // 获取旧的句柄
        uint32_t oldHandle = pages_[pageIdx][offset];
        Section* oldSection = (oldHandle != SectionPool::INVALID_HANDLE) 
            ? SectionPool::getInstance().handleToSection(oldHandle) 
            : nullptr;

        // 直接设置新的句柄（避免 ptrToHandle 转换！）
        pages_[pageIdx][offset] = handle;

        // 更新统计
        if (oldSection == nullptr && section != nullptr)
        {
            sectionCount_++;
            setBit(existsMask_, idx);
            if (!section->isEmpty())
            {
                setBit(nonEmptyMask_, idx);
            }
            // 同步 sectionStatus_ 缓存
            sectionStatus_[idx] = static_cast<uint8_t>(section->getGenerationStatus());
        }
        else if (oldSection != nullptr && section == nullptr)
        {
            sectionCount_--;
            clearBit(existsMask_, idx);
            clearBit(nonEmptyMask_, idx);
            flags_ |= (FLAG_TOP_DIRTY | FLAG_BOTTOM_DIRTY);
            // 清空 sectionStatus_ 缓存
            sectionStatus_[idx] = static_cast<uint8_t>(GenerationStatus::EMPTY);
        }
        else if (oldSection != nullptr && section != nullptr)
        {
            if (!section->isEmpty())
            {
                setBit(nonEmptyMask_, idx);
            }
            else
            {
                clearBit(nonEmptyMask_, idx);
            }
            // 同步 sectionStatus_ 缓存
            sectionStatus_[idx] = static_cast<uint8_t>(section->getGenerationStatus());
        }
    }

    void ChunkColumn::removeSection(int sectionY)
    {
        setSection(sectionY, nullptr);
    }

    bool ChunkColumn::hasSection(int sectionY) const
    {
        uint32_t idx = toIndex(sectionY);
        if (!isValidIndex(idx))
        {
            return false;
        }
        return testBit(existsMask_, idx);
    }

    // ============================================================================
    // 非空状态管理
    // ============================================================================

    void ChunkColumn::updateNonEmptyStatus(int sectionY, bool isNonEmpty)
    {
        uint32_t idx = toIndex(sectionY);
        if (!isValidIndex(idx))
        {
            return;
        }

        bool wasNonEmpty = testBit(nonEmptyMask_, idx);

        if (isNonEmpty && !wasNonEmpty)
        {
            // 变为非空
            setBit(nonEmptyMask_, idx);

            // 更新顶部缓存
            if ((flags_ & FLAG_TOP_DIRTY) == 0)
            {
                if (sectionY > cachedTopY_)
                {
                    cachedTopY_ = sectionY;
                }
            }

            // 更新底部缓存
            if ((flags_ & FLAG_BOTTOM_DIRTY) == 0)
            {
                if (sectionY < cachedBottomY_)
                {
                    cachedBottomY_ = sectionY;
                }
            }
        }
        else if (!isNonEmpty && wasNonEmpty)
        {
            // 变为空
            clearBit(nonEmptyMask_, idx);

            // 如果清空的是最高/最低点，标记缓存为脏
            if (sectionY == cachedTopY_)
            {
                flags_ |= FLAG_TOP_DIRTY;
            }
            if (sectionY == cachedBottomY_)
            {
                flags_ |= FLAG_BOTTOM_DIRTY;
            }
        }
    }

    bool ChunkColumn::isSectionNonEmpty(int sectionY) const
    {
        uint32_t idx = toIndex(sectionY);
        if (!isValidIndex(idx))
        {
            return false;
        }
        return testBit(nonEmptyMask_, idx);
    }

    // ============================================================================
    // Section 生成状态管理
    // ============================================================================

    GenerationStatus ChunkColumn::getSectionGenerationStatus(int sectionY) const
    {
        // 使用缓存数组，避免指针追逐
        uint32_t idx = toIndex(sectionY);
        if (!isValidIndex(idx)) {
            return GenerationStatus::EMPTY;
        }
        return static_cast<GenerationStatus>(sectionStatus_[idx]);
    }

    bool ChunkColumn::setSectionGenerationStatus(int sectionY, GenerationStatus status)
    {
        uint32_t idx = toIndex(sectionY);
        if (!isValidIndex(idx)) {
            return false;
        }
        
        // 始终更新缓存数组（权威数据源）
        sectionStatus_[idx] = static_cast<uint8_t>(status);
        
        // 如果 Section 存在，同步更新其内部状态（用于持久化）
        Section* section = getSection(sectionY);
        if (section) {
            section->setGenerationStatus(status);
        }
        
        return true;
    }

    bool ChunkColumn::hasSectionReachedStatus(int sectionY, GenerationStatus status) const
    {
        // 使用缓存数组，避免指针追逐
        // 即使 Section 不存在，缓存也是有效的（初始化为 EMPTY = 0）
        uint32_t idx = toIndex(sectionY);
        if (!isValidIndex(idx)) {
            return false;
        }
        
        uint8_t cachedStatus = sectionStatus_[idx];
        return cachedStatus >= static_cast<uint8_t>(status);
    }

    bool ChunkColumn::haveAllSectionsReachedStatus(int minSectionY, int maxSectionY, GenerationStatus status) const
    {
        for (int sy = minSectionY; sy <= maxSectionY; ++sy) {
            if (hasSection(sy)) {
                if (!hasSectionReachedStatus(sy, status)) {
                    return false;
                }
            }
        }
        return true;
    }

    GenerationStatus ChunkColumn::getMinGenerationStatus() const
    {
        // 使用缓存数组，避免指针追逐
        GenerationStatus minStatus = GenerationStatus::FULL;
        for (int i = 0; i < SECTION_COUNT; ++i) {
            // 只检查存在的 Section
            if (testBit(existsMask_, i)) {
                GenerationStatus sectionStatus = static_cast<GenerationStatus>(sectionStatus_[i]);
                if (static_cast<uint8_t>(sectionStatus) < static_cast<uint8_t>(minStatus)) {
                    minStatus = sectionStatus;
                }
            }
        }
        return minStatus;
    }

    int ChunkColumn::countSectionsReachedStatus(GenerationStatus status) const
    {
        int count = 0;
        for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
            if (hasSectionReachedStatus(sy, status)) {
                ++count;
            }
        }
        return count;
    }

    // ============================================================================
    // 高度图查询
    // ============================================================================

    int ChunkColumn::getHighestNonEmptySectionY()
    {
        // 如果缓存有效，直接返回
        if ((flags_ & FLAG_TOP_DIRTY) == 0)
        {
            return cachedTopY_;
        }

        // 重新计算
        int highestBit = findHighestBit(nonEmptyMask_);
        if (highestBit == -1)
        {
            cachedTopY_ = MIN_SECTION_Y - 1;
        }
        else
        {
            cachedTopY_ = highestBit - Y_OFFSET;
        }

        // 清除脏标记
        flags_ &= ~FLAG_TOP_DIRTY;

        return cachedTopY_;
    }

    int ChunkColumn::getLowestNonEmptySectionY()
    {
        // 如果缓存有效，直接返回
        if ((flags_ & FLAG_BOTTOM_DIRTY) == 0)
        {
            return cachedBottomY_;
        }

        // 重新计算
        int lowestBit = findLowestBit(nonEmptyMask_);
        if (lowestBit == -1)
        {
            cachedBottomY_ = MAX_SECTION_Y + 1;
        }
        else
        {
            cachedBottomY_ = lowestBit - Y_OFFSET;
        }

        // 清除脏标记
        flags_ &= ~FLAG_BOTTOM_DIRTY;

        return cachedBottomY_;
    }

    // ============================================================================
    // 统计
    // ============================================================================

    int ChunkColumn::getNonEmptySectionCount() const
    {
        return countBits(nonEmptyMask_);
    }

    void ChunkColumn::invalidateHeightCache()
    {
        flags_ |= (FLAG_TOP_DIRTY | FLAG_BOTTOM_DIRTY);
    }

    // ============================================================================
    // 辅助方法
    // ============================================================================

    int ChunkColumn::findHighestBit(const uint64_t *mask)
    {
        // 从最高的 uint64_t 向下扫描
        for (int i = BITMASK_LONGS - 1; i >= 0; --i)
        {
            uint64_t word = mask[i];
            if (word == 0)
                continue;

            // 使用 BSR (Bit Scan Reverse) 指令找最高位
#ifdef _MSC_VER
            unsigned long bitIndex;
            _BitScanReverse64(&bitIndex, word);
            return (i * 64) + static_cast<int>(bitIndex);
#else
            // GCC/Clang: 使用 __builtin_clzll (Count Leading Zeros)
            int lz = __builtin_clzll(word);
            return (i * 64) + (63 - lz);
#endif
        }

        return -1;
    }

    int ChunkColumn::findLowestBit(const uint64_t *mask)
    {
        // 从最低的 uint64_t 向上扫描
        for (int i = 0; i < BITMASK_LONGS; ++i)
        {
            uint64_t word = mask[i];
            if (word == 0)
                continue;

            // 使用 BSF (Bit Scan Forward) 指令找最低位
#ifdef _MSC_VER
            unsigned long bitIndex;
            _BitScanForward64(&bitIndex, word);
            return (i * 64) + static_cast<int>(bitIndex);
#else
            // GCC/Clang: 使用 __builtin_ctzll (Count Trailing Zeros)
            int tz = __builtin_ctzll(word);
            return (i * 64) + tz;
#endif
        }

        return -1;
    }

    int ChunkColumn::countBits(const uint64_t *mask)
    {
        int count = 0;
        for (int i = 0; i < BITMASK_LONGS; ++i)
        {
#ifdef _MSC_VER
            count += static_cast<int>(__popcnt64(mask[i]));
#else
            count += __builtin_popcountll(mask[i]);
#endif
        }
        return count;
    }

    // ============================================================================
    // 高度图计算 (Jump-Scan Algorithm)
    // ============================================================================

    void ChunkColumn::updateHeight(int localX, int localZ, int worldY, uint16_t blockId)
    {
        int idx = (localZ << 4) | localX;

        // 为每种高度图类型更新
        for (int typeIdx = 0; typeIdx < static_cast<int>(HeightmapType::COUNT); ++typeIdx)
        {
            HeightmapType type = static_cast<HeightmapType>(typeIdx);
            int16_t *heightmap = getHeightmapArray(type);
            int16_t currentHeight = heightmap[idx];

            bool isOpaque = isOpaqueForHeightmap(blockId, type);

            // 情况1: 放置不透明方块且高度 >= 当前高度
            //       → 直接更新为 worldY + 1 (方块上方的位置)
            if (isOpaque && worldY >= currentHeight)
            {
                heightmap[idx] = static_cast<int16_t>(worldY + 1);
                continue; // 处理下一种类型
            }

            // 情况2: 破坏了最高不透明方块 (worldY == currentHeight - 1)
            //       → 需要向下扫描寻找新的最高方块
            if (worldY == currentHeight - 1)
            {
                // 跳跃扫描: 利用 nonEmptyMask_ 快速跳过空 Section
                //          时间复杂度: O(log N) 其中 N = 非空 Section 数量
                int sectionY = worldY >> 4; // 当前方块所在 Section Y

                // 从当前 Section 开始向下扫描 (不要跳过当前 Section!)
                for (int sy = sectionY; sy >= MIN_SECTION_Y; --sy)
                {
                    // SIMD 优化: O(1) 检查整个 Section 是否非空
                    if (!isSectionNonEmpty(sy))
                    {
                        continue; // 跳过空 Section
                    }

                    // Section 存在且非空，检查该列是否有不透明方块
                    Section *section = getSection(sy);
                    if (!section)
                        continue;

                    int highestLocalY = section->findHighestOpaque(localX, localZ);
                    if (highestLocalY != -1)
                    {
                        // 找到新的最高方块
                        heightmap[idx] = static_cast<int16_t>((sy << 4) + highestLocalY + 1);
                        goto next_type; // 跳到下一种类型
                    }
                }

                // 向下扫描到世界底部仍未找到不透明方块
                heightmap[idx] = static_cast<int16_t>(MIN_WORLD_Y);
            }

        next_type:;
            // 情况3: 其他情况不需要更新高度图
            //       - 破坏低于最高方块的方块
            //       - 放置透明方块
            //       - 放置不透明方块但低于当前高度
        }
    }

    void ChunkColumn::recalculateHeightmap()
    {
        // 用于加载旧存档或初始化: 重新扫描所有 Section 构建高度图
        //
        // 算法: 对每个 XZ 位置，从上到下扫描 Section (利用 nonEmptyMask_ 跳跃)
        //      找到第一个不透明方块，记录其上方 Y 坐标
        //
        // 时间复杂度: O(256 * N) 其中 N = 非空 Section 数量
        //            在稀疏世界中远优于 O(256 * 2048)

        // 为每种高度图类型重新计算
        for (int typeIdx = 0; typeIdx < static_cast<int>(HeightmapType::COUNT); ++typeIdx)
        {
            int16_t *heightmap = getHeightmapArray(static_cast<HeightmapType>(typeIdx));

            for (int localZ = 0; localZ < 16; ++localZ)
            {
                for (int localX = 0; localX < 16; ++localX)
                {
                    int idx = (localZ << 4) | localX;

                    // 从上到下扫描，找到第一个不透明方块
                    for (int sectionY = MAX_SECTION_Y; sectionY >= MIN_SECTION_Y; --sectionY)
                    {
                        // 快速跳过空 Section
                        if (!isSectionNonEmpty(sectionY))
                        {
                            continue;
                        }

                        Section *section = getSection(sectionY);
                        if (!section)
                            continue;

                        int highestLocalY = section->findHighestOpaque(localX, localZ);
                        if (highestLocalY != -1)
                        {
                            heightmap[idx] = static_cast<int16_t>((sectionY << 4) + highestLocalY + 1);
                            goto next_column; // 找到该列最高方块，跳到下一列
                        }
                    }

                    // 整列都是透明/空的
                    heightmap[idx] = static_cast<int16_t>(MIN_WORLD_Y);

                next_column:;
                }
            }
        }
    }

    // ============================================================================
    // 高度图Predicate判断
    // ============================================================================

    bool ChunkColumn::isOpaqueForHeightmap(uint16_t blockId, HeightmapType type)
    {
        // 空气总是透明
        if (blockId == 0)
            return false;

        // 获取方块属性
        auto &registry = BlockStateRegistry::instance();
        BlockFlags flags = registry.getProperties(blockId);

        bool blocksMotion = (flags & BlockFlags::BlocksMotion) != BlockFlags::None;
        bool hasFluid = (flags & BlockFlags::HasFluid) != BlockFlags::None;
        bool isLeaf = (flags & BlockFlags::IsLeaf) != BlockFlags::None;

        switch (type)
        {
        case HeightmapType::WORLD_SURFACE:
            // 任何非空气方块都算不透明 (NOT_AIR)
            return blockId != 0;

        case HeightmapType::MOTION_BLOCKING:
            // 阻挡移动的方块 (blocksMotion || !fluidState.isEmpty())
            return blocksMotion || hasFluid;

        case HeightmapType::OCEAN_FLOOR:
            // 仅实心方块 (blocksMotion)
            return blocksMotion;

        case HeightmapType::MOTION_BLOCKING_NO_LEAVES:
            // 阻挡移动且非树叶
            return (blocksMotion || hasFluid) && !isLeaf;

        default:
            return false;
        }
    }

// ============================================================================
// Phase A 元数据管理
// ============================================================================

void ChunkColumn::setSurfaceSectionY(int localX, int localZ, int8_t sectionY) {
    if (localX >= 0 && localX < 16 && localZ >= 0 && localZ < 16) {
        surfaceSectionY_[localZ][localX] = sectionY;
    }
}

int8_t ChunkColumn::getSurfaceSectionY(int localX, int localZ) const {
    if (localX >= 0 && localX < 16 && localZ >= 0 && localZ < 16) {
        return surfaceSectionY_[localZ][localX];
    }
    return 0;
}

void ChunkColumn::setNeedsGeneration(int sectionY, bool needsGeneration) {
    uint32_t idx = toIndex(sectionY);
    if (!isValidIndex(idx)) return;
    
    if (needsGeneration) {
        setBit(needsGenerationMask_, idx);
    } else {
        clearBit(needsGenerationMask_, idx);
    }
}

bool ChunkColumn::needsGeneration(int sectionY) const {
    uint32_t idx = toIndex(sectionY);
    if (!isValidIndex(idx)) return false;
    return testBit(needsGenerationMask_, idx);
}

void ChunkColumn::markSectionCompleted(int sectionY) {
    uint32_t idx = toIndex(sectionY);
    if (!isValidIndex(idx)) return;
    setBit(completedMask_, idx);
}

bool ChunkColumn::isSectionCompleted(int sectionY) const {
    uint32_t idx = toIndex(sectionY);
    if (!isValidIndex(idx)) return false;
    return testBit(completedMask_, idx);
}

bool ChunkColumn::isColumnFullyGenerated() const {
    // 检查所有需要生成的 Section 是否都已完成
    // 即: (needsGenerationMask_ & ~completedMask_) == 0
    for (int i = 0; i < BITMASK_LONGS; ++i) {
        if ((needsGenerationMask_[i] & ~completedMask_[i]) != 0) {
            return false;
        }
    }
    return true;
}

void ChunkColumn::setPhaseAComputed(int8_t minSurfaceY, int8_t maxSurfaceY) {
    phaseAComputed_ = true;
    // minSurfaceY 和 maxSurfaceY 可以用于优化，暂时不存储
    // 如需要可以添加成员变量
}

void ChunkColumn::resetGenerationState() {
    phaseAComputed_ = false;
    std::memset(surfaceSectionY_, 0, sizeof(surfaceSectionY_));
    std::memset(needsGenerationMask_, 0, sizeof(needsGenerationMask_));
    std::memset(completedMask_, 0, sizeof(completedMask_));
    
    // 重置所有 Section 的生成状态
    auto& pool = SectionPool::getInstance();
    for (int i = 0; i < DIRECTORY_SIZE; ++i) {
        if (pages_[i]) {
            for (int j = 0; j < PAGE_SIZE; ++j) {
                uint32_t handle = pages_[i][j];
                if (handle != SectionPool::INVALID_HANDLE) {
                    Section* section = pool.handleToSection(handle);
                    if (section) {
                        section->setGenerationStatus(GenerationStatus::EMPTY);
                    }
                }
            }
        }
    }
}

// ============================================================================
// 编译时大小验证
// ============================================================================

/**
 * ChunkColumn 内存布局验证
 * 
 * 确保 ChunkColumnLayout::SLOT_SIZE 与实际 sizeof(ChunkColumn) 匹配
 * 如果此 static_assert 失败，需要更新 ChunkColumnPool.h 中的常量
 */
static_assert(sizeof(ChunkColumn) <= ChunkColumnLayout::SLOT_SIZE,
    "ChunkColumn size exceeds allocated slot size! Update ChunkColumnLayout::SLOT_SIZE");

static_assert(alignof(ChunkColumn) <= 64,
    "ChunkColumn alignment exceeds 64 bytes!");

} // namespace crust