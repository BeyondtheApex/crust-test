/**
 * GlobalPools 实现
 */

#include "memory/GlobalPools.h"
#include "memory/Allocator.h"
#include <cstring>
#include <new>

namespace crust {

void GlobalPools::initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (initialized_) {
        return; // 已初始化
    }
    
    // 分配空气 Section (8KB, 全 0)
    empty_air_ = static_cast<uint16_t*>(memory::allocate(SECTION_VOLUME * sizeof(uint16_t)));
    if (!empty_air_) {
        throw std::bad_alloc();
    }
    std::memset(empty_air_, 0, SECTION_VOLUME * sizeof(uint16_t));
    
    // 分配石头 Section (8KB, 全 1)
    solid_stone_ = static_cast<uint16_t*>(memory::allocate(SECTION_VOLUME * sizeof(uint16_t)));
    if (!solid_stone_) {
        throw std::bad_alloc();
    }
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        solid_stone_[i] = 1; // 假设石头 ID = 1
    }
    
    initialized_ = true;
}

void GlobalPools::cleanup() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (!initialized_) {
        return;
    }
    
    // 释放固定池
    if (empty_air_) {
        memory::deallocate(empty_air_);
        empty_air_ = nullptr;
    }
    
    if (solid_stone_) {
        memory::deallocate(solid_stone_);
        solid_stone_ = nullptr;
    }
    
    // 释放 uniform 缓存
    for (auto& pair : uniform_cache_) {
        memory::deallocate(pair.second);
    }
    uniform_cache_.clear();
    
    initialized_ = false;
}

const uint16_t* GlobalPools::getUniformBlock(uint16_t blockId) {
    // 特殊情况: 空气和石头直接返回
    if (blockId == 0) {
        return empty_air_;
    }
    if (blockId == 1) {
        return solid_stone_;
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 查找缓存
    auto it = uniform_cache_.find(blockId);
    if (it != uniform_cache_.end()) {
        return it->second;
    }
    
    // 首次访问,创建新的
    uint16_t* data = allocateUniform(blockId);
    uniform_cache_[blockId] = data;
    return data;
}

uint16_t* GlobalPools::allocateUniform(uint16_t blockId) {
    uint16_t* data = static_cast<uint16_t*>(memory::allocate(SECTION_VOLUME * sizeof(uint16_t)));
    if (!data) {
        throw std::bad_alloc();
    }
    
    // 填充
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        data[i] = blockId;
    }
    
    return data;
}

void GlobalPools::pruneUnusedCache() {
    // TODO: 实现引用计数,清理未使用的缓存
    // 目前简化版本不实现自动清理
}

} // namespace crust
