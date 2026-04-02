package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - V4 区域管理器 API
 * 
 * 使用 LMDB 后端，支持单 chunk 随机读写
 */
@SuppressWarnings("preview")
public class CrustRegionManager implements AutoCloseable {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustRegionManager.class);

    
    /** 区域大小 (32x32 chunks) */
    public static final int REGION_SIZE = 32;
    
    private final int managerId;
    private boolean closed = false;
    
    /**
     * 创建区域管理器
     * 
     * @param basePath 区域文件存储目录
     * @param minSectionY 最小 Section Y (如 -4)
     * @param maxSectionY 最大 Section Y (如 19)
     */
    public CrustRegionManager(String basePath, int minSectionY, int maxSectionY) {
        if (NativeLoader.isNotInitialized()) {
            throw new IllegalStateException("Crust native library not initialized");
        }
        
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment pathSeg = FFMCompat.allocateString(arena, basePath);
            this.managerId = CrustNative.crust_createRegionManager(
                pathSeg, 
                (byte) minSectionY, 
                (byte) maxSectionY
            );
            
            if (this.managerId < 0) {
                throw new RuntimeException("Failed to create RegionManager: " + managerId);
            }
            
            LOGGER.debug("[Crust] Created RegionManager #{} at {}", managerId, basePath);
        }
    }
    
    /**
     * 获取 Manager ID (内部使用)
     */
    public int getManagerId() {
        return managerId;
    }
    
    /**
     * 绑定 World 到此 RegionManager
     * 
     * 绑定后，World 在 inflate Section 时会自动从 LMDB 加载数据。
     * 
     * @param worldId World ID
     * @return 成功返回 true
     */
    public boolean bindWorld(int worldId) {
        checkClosed();
        try {
            boolean result = CrustNative.crust_bindWorldToRegionManager(worldId, managerId);
            if (result) {
                LOGGER.info("[Crust] World {} bound to RegionManager #{}", worldId, managerId);
            }
            return result;
        } catch (Throwable e) {
            LOGGER.error("[Crust] bindWorld failed: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // 单 Chunk 操作
    // ========================================================================
    
    /**
     * 保存单个 chunk
     * 
     * @param worldId World ID
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     * @return 成功返回 true
     */
    public boolean saveChunk(int worldId, int chunkX, int chunkZ) {
        checkClosed();
        try {
            return CrustNative.crust_saveChunk(managerId, worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] saveChunk failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 加载单个 chunk
     * 
     * @param worldId World ID
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     * @return 成功返回 true
     */
    public boolean loadChunk(int worldId, int chunkX, int chunkZ) {
        checkClosed();
        try {
            return CrustNative.crust_loadChunk(managerId, worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] loadChunk failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 删除单个 chunk
     * 
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     * @return 成功返回 true
     */
    public boolean deleteChunk(int chunkX, int chunkZ) {
        checkClosed();
        try {
            return CrustNative.crust_deleteChunk(managerId, chunkX, chunkZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] deleteChunk failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 检查 chunk 是否存在
     * 
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     * @return 存在返回 true
     */
    public boolean chunkExists(int chunkX, int chunkZ) {
        checkClosed();
        try {
            return CrustNative.crust_chunkExistsInFile(managerId, chunkX, chunkZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] chunkExists failed: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // 批量操作
    // ========================================================================
    
    /**
     * 保存单个区域
     * 
     * @param worldId World ID
     * @param regionX Region X
     * @param regionZ Region Z
     * @return 保存的 chunk 数量，失败返回 -1
     */
    public int saveRegion(int worldId, int regionX, int regionZ) {
        checkClosed();
        try {
            return CrustNative.crust_saveRegion(managerId, worldId, regionX, regionZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] saveRegion failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 加载单个区域
     * 
     * @param worldId World ID
     * @param regionX Region X
     * @param regionZ Region Z
     * @return 加载的 chunk 数量，失败返回 -1
     */
    public int loadRegion(int worldId, int regionX, int regionZ) {
        checkClosed();
        try {
            return CrustNative.crust_loadRegionEx(managerId, worldId, regionX, regionZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] loadRegion failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 保存范围内的所有 chunks
     * 
     * @param worldId World ID
     * @param minChunkX 最小 Chunk X
     * @param minChunkZ 最小 Chunk Z
     * @param maxChunkX 最大 Chunk X
     * @param maxChunkZ 最大 Chunk Z
     * @return 保存的 chunk 数量，失败返回 -1
     */
    public int saveChunksInRange(int worldId, int minChunkX, int minChunkZ, int maxChunkX, int maxChunkZ) {
        checkClosed();
        try {
            return CrustNative.crust_saveChunksInRange(managerId, worldId, 
                minChunkX, minChunkZ, maxChunkX, maxChunkZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] saveChunksInRange failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 保存所有脏 Section（基于 C++ 的 GlobalDirtyTracker）
     * 
     * <p>这是推荐的保存方式。C++ 端自动追踪所有脏 Section，
     * 调用此方法会获取并保存所有脏数据。</p>
     * 
     * @param worldId World ID
     * @return 保存的 Section 数量，失败返回 -1
     */
    public int saveDirtySections(int worldId) {
        checkClosed();
        try {
            return CrustNative.crust_saveDirtySections(managerId, worldId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] saveDirtySections failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 检查是否有脏 Section 需要保存
     * 
     * @param worldId World ID (目前未使用，保留用于多世界支持)
     * @return true 如果有脏数据需要保存
     */
    public static boolean hasDirtySections(int worldId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_hasDirtySections(worldId) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
    
    /**
     * 加载范围内的所有 chunks
     * 
     * @param worldId World ID
     * @param minChunkX 最小 Chunk X
     * @param minChunkZ 最小 Chunk Z
     * @param maxChunkX 最大 Chunk X
     * @param maxChunkZ 最大 Chunk Z
     * @return 加载的 chunk 数量，失败返回 -1
     */
    public int loadChunksInRange(int worldId, int minChunkX, int minChunkZ, int maxChunkX, int maxChunkZ) {
        checkClosed();
        try {
            return CrustNative.crust_loadChunksInRange(managerId, worldId,
                minChunkX, minChunkZ, maxChunkX, maxChunkZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] loadChunksInRange failed: {}", e.getMessage());
            return -1;
        }
    }
    
    // ========================================================================
    // 缓存管理
    // ========================================================================
    
    /**
     * 刷新所有缓存到磁盘
     */
    public void flush() {
        checkClosed();
        try {
            CrustNative.crust_flushRegionManager(managerId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] flush failed: {}", e.getMessage());
        }
    }
    
    /**
     * 关闭指定区域的数据库连接
     * 
     * @param regionX Region X
     * @param regionZ Region Z
     */
    public void closeRegion(int regionX, int regionZ) {
        checkClosed();
        try {
            CrustNative.crust_closeRegion(managerId, regionX, regionZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] closeRegion failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 生命周期
    // ========================================================================
    
    private void checkClosed() {
        if (closed) {
            throw new IllegalStateException("RegionManager already closed");
        }
    }
    
    @Override
    public void close() {
        if (!closed) {
            closed = true;
            try {
                CrustNative.crust_destroyRegionManager(managerId);
                LOGGER.debug("[Crust] Destroyed RegionManager #{}", managerId);
            } catch (Throwable e) {
                LOGGER.error("[Crust] destroyRegionManager failed: {}", e.getMessage());
            }
        }
    }
    
    // ========================================================================
    // 工具方法
    // ========================================================================
    
    /**
     * 将 chunk 坐标转换为 region 坐标
     */
    public static int chunkToRegion(int chunk) {
        return chunk >> 5; // / 32
    }
    
    /**
     * 将 block 坐标转换为 chunk 坐标
     */
    public static int blockToChunk(int block) {
        return block >> 4; // / 16
    }
    
    /**
     * 将 block 坐标转换为 region 坐标
     */
    public static int blockToRegion(int block) {
        return block >> 9; // / 512
    }
}
