package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.bridge.native_bridge.CrustHeightmap;
import com.beyondtheapex.crust.bridge.native_bridge.CrustSection;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.levelgen.Heightmap;

/**
 * HeightmapCore - 高度图操作的核心业务逻辑
 * 
 * 从 HeightmapMixin 抽取，提供高度图读写的纯业务逻辑。
 */
public class HeightmapCore {
    
    private Heightmap.Types type;
    private ChunkAccess chunk;
    
    public void init(ChunkAccess chunk, Heightmap.Types type) {
        this.chunk = chunk;
        this.type = type;
    }
    
    /**
     * 将 Heightmap.Types 转换为 C++ 类型常量
     */
    public int toCppType() {
        if (type == null) {
            return CrustHeightmap.HEIGHTMAP_WORLD_SURFACE;
        }
        return switch (type) {
            case WORLD_SURFACE, WORLD_SURFACE_WG -> CrustHeightmap.HEIGHTMAP_WORLD_SURFACE;
            case MOTION_BLOCKING -> CrustHeightmap.HEIGHTMAP_MOTION_BLOCKING;
            case OCEAN_FLOOR, OCEAN_FLOOR_WG -> CrustHeightmap.HEIGHTMAP_OCEAN_FLOOR;
            case MOTION_BLOCKING_NO_LEAVES -> CrustHeightmap.HEIGHTMAP_MOTION_BLOCKING_NO_LEAVES;
        };
    }
    
    /**
     * 获取世界 ID
     */
    public int getWorldId() {
        if (chunk instanceof LevelChunk levelChunk) {
            return CrustWorldManager.getWorldId(levelChunk.getLevel());
        } else if (chunk instanceof ProtoChunk) {
            return CrustWorldManager.getCurrentThreadWorldId();
        }
        return -1;
    }
    
    /**
     * 检查是否应该使用 C++ 核心
     */
    public boolean shouldUseCpp() {
        if (!NativeLoader.isInitialized()) return false;
        return getWorldId() >= 0;
    }
    
    /**
     * 检查 C++ 核心是否有该区块的数据
     */
    public boolean hasColumnData(int worldId, int chunkX, int chunkZ) {
        return CrustSection.hasColumn(worldId, chunkX, chunkZ);
    }
    
    /**
     * 获取高度
     * @return 高度值，null 表示走原版
     */
    public Integer getFirstAvailable(int x, int z) {
        if (!shouldUseCpp()) return null;
        
        int worldId = getWorldId();
        int chunkX = chunk.getPos().x;
        int chunkZ = chunk.getPos().z;
        
        if (!hasColumnData(worldId, chunkX, chunkZ)) return null;
        
        int worldX = (chunkX << 4) | (x & 15);
        int worldZ = (chunkZ << 4) | (z & 15);
        
        int height = CrustHeightmap.getHeight(worldId, worldX, worldZ, toCppType());
        
        int minBuildHeight = chunk.getMinY();  // MC 1.21.11: getMinBuildHeight() -> getMinY()
        if (height < minBuildHeight) {
            height = minBuildHeight;
        }
        
        return height;
    }
    
    /**
     * 更新高度图
     * @return 是否变化的 Boolean，null 表示走原版
     */
    public Boolean update(int x, int y, int z, BlockState state) {
        if (!shouldUseCpp()) return null;
        
        int worldId = getWorldId();
        int chunkX = chunk.getPos().x;
        int chunkZ = chunk.getPos().z;
        
        if (!hasColumnData(worldId, chunkX, chunkZ)) return null;
        
        int worldX = (chunkX << 4) | (x & 15);
        int worldZ = (chunkZ << 4) | (z & 15);
        
        int heightBefore = CrustHeightmap.getHeight(worldId, worldX, worldZ, toCppType());
        int heightAfter = CrustHeightmap.getHeight(worldId, worldX, worldZ, toCppType());
        
        return heightBefore != heightAfter;
    }
    
    /**
     * 设置高度（屏蔽原版写入）
     * @return true 如果处理了（取消原版），false 走原版
     */
    public boolean setHeight(int x, int z, int value) {
        if (!shouldUseCpp()) return false;
        
        int worldId = getWorldId();
        int chunkX = chunk.getPos().x;
        int chunkZ = chunk.getPos().z;
        
        return hasColumnData(worldId, chunkX, chunkZ);
    }
}
