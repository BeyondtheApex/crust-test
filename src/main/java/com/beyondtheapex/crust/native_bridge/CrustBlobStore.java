package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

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
    
    /** 无效 Blob ID */
    public static final int INVALID_BLOB_ID = 0xFFFFFFFF;
    
    /**
     * 存储数据到 BlobStore (内容去重)
     * 
     * 如果相同内容已存在，返回已有的 ID
     * 
     * @param data 二进制数据
     * @return Blob ID，失败返回 INVALID_BLOB_ID
     */
    public static int intern(byte[] data) {
        if (NativeLoader.isNotInitialized() || data == null || data.length == 0) {
            return INVALID_BLOB_ID;
        }
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment segment = arena.allocate(data.length);
            segment.copyFrom(MemorySegment.ofArray(data));
            return CrustNative.crust_internBlob(segment, data.length);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] internBlob failed: {}", e.getMessage());
            return INVALID_BLOB_ID;
        }
    }
    
    /**
     * 存储 MemorySegment 数据到 BlobStore
     * 
     * @param data MemorySegment 数据
     * @param size 数据大小
     * @return Blob ID，失败返回 INVALID_BLOB_ID
     */
    public static int intern(MemorySegment data, int size) {
        if (NativeLoader.isNotInitialized() || data == null || size <= 0) {
            return INVALID_BLOB_ID;
        }
        try {
            return CrustNative.crust_internBlob(data, size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] internBlob failed: {}", e.getMessage());
            return INVALID_BLOB_ID;
        }
    }
    
    /**
     * 从 BlobStore 获取数据
     * 
     * @param blobId Blob ID
     * @return MemorySegment 数据，不存在返回 null
     */
    public static MemorySegment get(int blobId) {
        if (NativeLoader.isNotInitialized() || blobId == INVALID_BLOB_ID) {
            return null;
        }
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outSize = arena.allocate(ValueLayout.JAVA_INT);
            MemorySegment ptr = CrustNative.crust_getBlob(blobId, outSize);
            if (ptr.address() == 0) return null;
            int size = outSize.get(ValueLayout.JAVA_INT, 0);
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlob failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 从 BlobStore 获取数据为 byte[]
     * 
     * @param blobId Blob ID
     * @return 数据副本，不存在返回 null
     */
    public static byte[] getBytes(int blobId) {
        MemorySegment segment = get(blobId);
        if (segment == null) return null;
        return segment.toArray(ValueLayout.JAVA_BYTE);
    }
    
    /**
     * 增加 Blob 引用计数
     */
    public static void addRef(int blobId) {
        if (NativeLoader.isNotInitialized() || blobId == INVALID_BLOB_ID) return;
        try {
            CrustNative.crust_addBlobRef(blobId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] addBlobRef failed: {}", e.getMessage());
        }
    }
    
    /**
     * 减少 Blob 引用计数
     * 当计数归零时，数据可能被回收
     */
    public static void release(int blobId) {
        if (NativeLoader.isNotInitialized() || blobId == INVALID_BLOB_ID) return;
        try {
            CrustNative.crust_releaseBlobRef(blobId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] releaseBlobRef failed: {}", e.getMessage());
        }
    }
}
