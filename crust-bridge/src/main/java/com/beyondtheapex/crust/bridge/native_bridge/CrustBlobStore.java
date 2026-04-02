package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - BlobStore API
 * 
 * 提供二进制大对象存储功能
 * 支持内容去重 (content-based deduplication)
 * 用于存储附魔、药水效果、NBT 等数据
 */
@SuppressWarnings("preview")
public class CrustBlobStore {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustBlobStore.class);

    
    /** 无效 Blob ID */
    public static final int INVALID_BLOB_ID = 0xFFFFFFFF;
    
    /**
     * 存储数据到 BlobStore (内容去重)
     * 
     * 如果相同内容已存在，返回已有的 ID
     * 
     * @param worldId 世界 ID
     * @param data 二进制数据
     * @return Blob ID，失败返回 INVALID_BLOB_ID
     */
    public static int intern(int worldId, byte[] data) {
        if (NativeLoader.isNotInitialized() || data == null || data.length == 0) {
            return INVALID_BLOB_ID;
        }
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment segment = arena.allocate(data.length);
            segment.copyFrom(MemorySegment.ofArray(data));
            return CrustNative.crust_internBlob(worldId, segment, data.length);
        } catch (Throwable e) {
            LOGGER.error("[Crust] internBlob failed: {}", e.getMessage());
            return INVALID_BLOB_ID;
        }
    }
    
    /**
     * 存储 MemorySegment 数据到 BlobStore
     * 
     * @param worldId 世界 ID
     * @param data MemorySegment 数据
     * @param size 数据大小
     * @return Blob ID，失败返回 INVALID_BLOB_ID
     */
    public static int intern(int worldId, MemorySegment data, int size) {
        if (NativeLoader.isNotInitialized() || data == null || size <= 0) {
            return INVALID_BLOB_ID;
        }
        try {
            return CrustNative.crust_internBlob(worldId, data, size);
        } catch (Throwable e) {
            LOGGER.error("[Crust] internBlob failed: {}", e.getMessage());
            return INVALID_BLOB_ID;
        }
    }
    
    /**
     * 从 BlobStore 获取数据
     * 
     * @param worldId 世界 ID
     * @param blobId Blob ID
     * @return MemorySegment 数据，不存在返回 null
     */
    public static MemorySegment get(int worldId, int blobId) {
        if (NativeLoader.isNotInitialized() || blobId == INVALID_BLOB_ID) {
            return null;
        }
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outSize = arena.allocate(ValueLayout.JAVA_INT);
            MemorySegment ptr = CrustNative.crust_getBlob(worldId, blobId, outSize);
            if (ptr.address() == 0) return null;
            int size = outSize.get(ValueLayout.JAVA_INT, 0);
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            LOGGER.error("[Crust] getBlob failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 从 BlobStore 获取数据为 byte[]
     * 
     * @param worldId 世界 ID
     * @param blobId Blob ID
     * @return 数据副本，不存在返回 null
     */
    public static byte[] getBytes(int worldId, int blobId) {
        MemorySegment segment = get(worldId, blobId);
        if (segment == null) return null;
        return segment.toArray(ValueLayout.JAVA_BYTE);
    }
    
    /**
     * 增加 Blob 引用计数
     * @param worldId 世界 ID
     */
    public static void addRef(int worldId, int blobId) {
        if (NativeLoader.isNotInitialized() || blobId == INVALID_BLOB_ID) return;
        try {
            CrustNative.crust_addBlobRef(worldId, blobId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] addBlobRef failed: {}", e.getMessage());
        }
    }
    
    /**
     * 减少 Blob 引用计数
     * 当计数归零时，数据可能被回收
     * @param worldId 世界 ID
     */
    public static void release(int worldId, int blobId) {
        if (NativeLoader.isNotInitialized() || blobId == INVALID_BLOB_ID) return;
        try {
            CrustNative.crust_releaseBlobRef(worldId, blobId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] releaseBlobRef failed: {}", e.getMessage());
        }
    }
}
