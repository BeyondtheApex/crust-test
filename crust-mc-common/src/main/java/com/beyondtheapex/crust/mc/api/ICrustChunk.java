package com.beyondtheapex.crust.mc.api;

/**
 * Crust Chunk 绑定接口
 * 
 * 用于在运行时访问 LevelChunkMixin 注入的方法
 * 
 * 设计原则：
 * - 简化生命周期：Java Chunk 和 C++ ChunkColumn 1:1 绑定
 * - Chunk 卸载时释放整个 ChunkColumn 及其所有 Section
 * - 不需要单独管理每个 Section 的生命周期
 */
public interface ICrustChunk {
    
    /**
     * 获取绑定的 World ID
     * @return World ID，未绑定返回 -1
     */
    int ba_crust$getWorldId();
    
    /**
     * 获取 Chunk X 坐标
     */
    int ba_crust$getChunkX();
    
    /**
     * 获取 Chunk Z 坐标
     */
    int ba_crust$getChunkZ();
    
    /**
     * 检查是否已绑定到 C++ ChunkColumn
     */
    boolean ba_crust$isBound();
    
    /**
     * 绑定此 Chunk 到 C++ ChunkColumn
     * 当 Chunk 加载并准备好时调用
     * 
     * @param worldId World ID
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     */
    void ba_crust$bind(int worldId, int chunkX, int chunkZ);
    
    /**
     * 释放 Chunk 及其所有 Section
     * 调用 crust_unloadChunk() 释放 C++ 端的 ChunkColumn 及所有 Section
     */
    void ba_crust$release();
}
