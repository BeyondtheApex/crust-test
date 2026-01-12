/**
 * GlobalStats 实现
 */

#include "memory/GlobalStats.h"
#include "world/World.h"

namespace crust {

GlobalStats& GlobalStats::getInstance() {
    static GlobalStats instance;
    return instance;
}

GlobalStats::GlobalStats()
    : currentSections_(0)
    , cumulativeAllocated_(0)
    , cumulativeReleased_(0)
    , currentSectionData_(0)
    , sectionDataCumulative_(0)
    , sectionDataReleased_(0)
    , totalInflates_(0)
    , totalDeflates_(0)
    , totalCowTriggers_(0)
    , stateEmpty_(0)
    , stateUniform_(0)
    , stateLodOnly_(0)
    , stateInflated_(0)
{
}

// ============================================================================
// Section 统计
// ============================================================================

void GlobalStats::onSectionAllocated() {
    currentSections_.fetch_add(1, std::memory_order_relaxed);
    cumulativeAllocated_.fetch_add(1, std::memory_order_relaxed);
}

void GlobalStats::onSectionReleased() {
    currentSections_.fetch_sub(1, std::memory_order_relaxed);
    cumulativeReleased_.fetch_add(1, std::memory_order_relaxed);
}

int64_t GlobalStats::getTotalSectionsAllocated() const {
    return currentSections_.load(std::memory_order_relaxed);
}

int64_t GlobalStats::getCumulativeSectionsAllocated() const {
    return cumulativeAllocated_.load(std::memory_order_relaxed);
}

int64_t GlobalStats::getCumulativeSectionsReleased() const {
    return cumulativeReleased_.load(std::memory_order_relaxed);
}

// ============================================================================
// SectionData 统计
// ============================================================================

void GlobalStats::onSectionDataAllocated() {
    currentSectionData_.fetch_add(1, std::memory_order_relaxed);
    sectionDataCumulative_.fetch_add(1, std::memory_order_relaxed);
}

void GlobalStats::onSectionDataReleased() {
    currentSectionData_.fetch_sub(1, std::memory_order_relaxed);
    sectionDataReleased_.fetch_add(1, std::memory_order_relaxed);
}

int64_t GlobalStats::getCurrentSectionDataCount() const {
    return currentSectionData_.load(std::memory_order_relaxed);
}

// ============================================================================
// inflate/deflate 统计
// ============================================================================

void GlobalStats::onSectionInflated() {
    totalInflates_.fetch_add(1, std::memory_order_relaxed);
}

void GlobalStats::onSectionDeflated() {
    totalDeflates_.fetch_add(1, std::memory_order_relaxed);
}

void GlobalStats::onCowTriggered() {
    totalCowTriggers_.fetch_add(1, std::memory_order_relaxed);
}

int64_t GlobalStats::getTotalInflates() const {
    return totalInflates_.load(std::memory_order_relaxed);
}

int64_t GlobalStats::getTotalDeflates() const {
    return totalDeflates_.load(std::memory_order_relaxed);
}

int64_t GlobalStats::getTotalCowTriggers() const {
    return totalCowTriggers_.load(std::memory_order_relaxed);
}

// ============================================================================
// 状态统计
// ============================================================================

void GlobalStats::onStateChange(SectionState oldState, SectionState newState) {
    if (oldState == newState) return;
    
    // 减少旧状态计数
    switch (oldState) {
        case SectionState::EMPTY:
            stateEmpty_.fetch_sub(1, std::memory_order_relaxed);
            break;
        case SectionState::UNIFORM:
            stateUniform_.fetch_sub(1, std::memory_order_relaxed);
            break;
        case SectionState::LOD_ONLY:
            stateLodOnly_.fetch_sub(1, std::memory_order_relaxed);
            break;
        case SectionState::INFLATED:
            stateInflated_.fetch_sub(1, std::memory_order_relaxed);
            break;
    }
    
    // 增加新状态计数
    switch (newState) {
        case SectionState::EMPTY:
            stateEmpty_.fetch_add(1, std::memory_order_relaxed);
            break;
        case SectionState::UNIFORM:
            stateUniform_.fetch_add(1, std::memory_order_relaxed);
            break;
        case SectionState::LOD_ONLY:
            stateLodOnly_.fetch_add(1, std::memory_order_relaxed);
            break;
        case SectionState::INFLATED:
            stateInflated_.fetch_add(1, std::memory_order_relaxed);
            break;
    }
}

void GlobalStats::onSectionCreated(SectionState initialState) {
    switch (initialState) {
        case SectionState::EMPTY:
            stateEmpty_.fetch_add(1, std::memory_order_relaxed);
            break;
        case SectionState::UNIFORM:
            stateUniform_.fetch_add(1, std::memory_order_relaxed);
            break;
        case SectionState::LOD_ONLY:
            stateLodOnly_.fetch_add(1, std::memory_order_relaxed);
            break;
        case SectionState::INFLATED:
            stateInflated_.fetch_add(1, std::memory_order_relaxed);
            break;
    }
}

void GlobalStats::onSectionDestroyed(SectionState finalState) {
    switch (finalState) {
        case SectionState::EMPTY:
            stateEmpty_.fetch_sub(1, std::memory_order_relaxed);
            break;
        case SectionState::UNIFORM:
            stateUniform_.fetch_sub(1, std::memory_order_relaxed);
            break;
        case SectionState::LOD_ONLY:
            stateLodOnly_.fetch_sub(1, std::memory_order_relaxed);
            break;
        case SectionState::INFLATED:
            stateInflated_.fetch_sub(1, std::memory_order_relaxed);
            break;
    }
}

int64_t GlobalStats::getSectionsByState(SectionState state) const {
    switch (state) {
        case SectionState::EMPTY:
            return stateEmpty_.load(std::memory_order_relaxed);
        case SectionState::UNIFORM:
            return stateUniform_.load(std::memory_order_relaxed);
        case SectionState::LOD_ONLY:
            return stateLodOnly_.load(std::memory_order_relaxed);
        case SectionState::INFLATED:
            return stateInflated_.load(std::memory_order_relaxed);
        default:
            return 0;
    }
}

// ============================================================================
// 快照
// ============================================================================

CrustStats GlobalStats::getSnapshot() const {
    CrustStats stats = {};
    
    // Section 计数
    stats.sectionsTotal = currentSections_.load(std::memory_order_relaxed);
    stats.sectionsEmpty = stateEmpty_.load(std::memory_order_relaxed);
    stats.sectionsUniform = stateUniform_.load(std::memory_order_relaxed);
    stats.sectionsLodOnly = stateLodOnly_.load(std::memory_order_relaxed);
    stats.sectionsInflated = stateInflated_.load(std::memory_order_relaxed);
    
    // SectionData 计数
    stats.sectionDataAllocated = currentSectionData_.load(std::memory_order_relaxed);
    stats.sectionDataCumulative = sectionDataCumulative_.load(std::memory_order_relaxed);
    stats.sectionDataReleased = sectionDataReleased_.load(std::memory_order_relaxed);
    
    // 操作统计
    stats.totalInflates = totalInflates_.load(std::memory_order_relaxed);
    stats.totalDeflates = totalDeflates_.load(std::memory_order_relaxed);
    stats.cowTriggers = totalCowTriggers_.load(std::memory_order_relaxed);
    
    // 内存统计
    constexpr int64_t SECTION_HANDLE_SIZE = 32;
    constexpr int64_t SECTION_DATA_SIZE = 12480;
    stats.memoryHandles = stats.sectionsTotal * SECTION_HANDLE_SIZE;
    stats.memorySectionData = stats.sectionDataAllocated * SECTION_DATA_SIZE;
    stats.memoryTotal = stats.memoryHandles + stats.memorySectionData;
    
    // World 统计
    stats.worldCount = static_cast<int32_t>(WorldManager::getInstance().getWorldCount());
    
    return stats;
}

// ============================================================================
// 重置
// ============================================================================

void GlobalStats::reset() {
    currentSections_.store(0, std::memory_order_relaxed);
    cumulativeAllocated_.store(0, std::memory_order_relaxed);
    cumulativeReleased_.store(0, std::memory_order_relaxed);
    currentSectionData_.store(0, std::memory_order_relaxed);
    sectionDataCumulative_.store(0, std::memory_order_relaxed);
    sectionDataReleased_.store(0, std::memory_order_relaxed);
    totalInflates_.store(0, std::memory_order_relaxed);
    totalDeflates_.store(0, std::memory_order_relaxed);
    totalCowTriggers_.store(0, std::memory_order_relaxed);
    stateEmpty_.store(0, std::memory_order_relaxed);
    stateUniform_.store(0, std::memory_order_relaxed);
    stateLodOnly_.store(0, std::memory_order_relaxed);
    stateInflated_.store(0, std::memory_order_relaxed);
}

} // namespace crust
