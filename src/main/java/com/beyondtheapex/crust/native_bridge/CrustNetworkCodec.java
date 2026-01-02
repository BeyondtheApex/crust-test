package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * Crust Native Bridge - 网络编解码 API
 * 
 * 提供直接从 C++ Section 数据编码到 Minecraft 网络协议格式的功能。
 * 
 * 主要用途：
 * 1. 区块同步时直接编码 Section 数据（无需复制到 Java）
 * 2. 获取光照数据指针用于网络发送
 * 
 * 编码格式（与 Minecraft 一致）：
 * - nonEmptyBlockCount: short (2字节)
 * - blockStates: PalettedContainer (调色板压缩)
 * - biomes: PalettedContainer (调色板压缩)
 */
@SuppressWarnings("preview")
public class CrustNetworkCodec {
    
    // 推荐的编码缓冲区大小
    public static final int RECOMMENDED_BUFFER_SIZE = 16384;  // 16KB
    
    // 光照数据大小 (nibble array: 4096 blocks * 4 bits / 8 = 2048 bytes)
    public static final int LIGHT_DATA_SIZE = 2048;
    
    // ========================================================================
    // Section 直接编解码
    // ========================================================================
    
    /**
     * 直接从 C++ Section 编码到网络格式
     * 
     * 编码流程：
     * 1. 获取 Section 的 SectionData（如果需要会自动 inflate）
     * 2. 编码 nonEmptyBlockCount (short)
     * 3. 编码 blockStates PalettedContainer
     * 4. 编码 biomes PalettedContainer
     * 
     * @param outputBuffer 输出缓冲区（建议 16KB）
     * @param sectionHandle Section 句柄
     * @return 写入的字节数，失败返回 -1
     */
    public static int encodeSectionDirect(MemorySegment outputBuffer, int sectionHandle) {
        if (NativeLoader.isNotInitialized()) return -100;
        try {
            return CrustNative.crust_encodeSectionDirect(
                outputBuffer,
                (int) outputBuffer.byteSize(),
                sectionHandle
            );
        } catch (Throwable t) {
            com.beyondtheapex.crust.Crust.LOGGER.error("[Crust] encodeSectionDirect exception: {}", t.getMessage(), t);
            return -200;
        }
    }
    
    /**
     * 直接从 C++ Section 编码到 ByteBuffer
     * 
     * @param buffer Java ByteBuffer（直接缓冲区效率更高）
     * @param sectionHandle Section 句柄
     * @return 写入的字节数，失败返回 -1
     */
    public static int encodeSectionDirect(ByteBuffer buffer, int sectionHandle) {
        if (!buffer.isDirect()) {
            throw new IllegalArgumentException("Buffer must be direct");
        }
        MemorySegment segment = MemorySegment.ofBuffer(buffer);
        int bytesWritten = encodeSectionDirect(segment, sectionHandle);
        if (bytesWritten > 0) {
            buffer.position(buffer.position() + bytesWritten);
        }
        return bytesWritten;
    }
    
    /**
     * 直接从 C++ Section 编码到 Netty ByteBuf
     * 
     * @param buf Netty ByteBuf
     * @param sectionHandle Section 句柄
     * @return 写入的字节数，失败返回 -1
     */
    public static int encodeSectionToNetty(io.netty.buffer.ByteBuf buf, int sectionHandle) {
        if (NativeLoader.isNotInitialized()) return -100;
        
        // 确定编码大小
        int encodedSize = calculateSectionEncodedSize(sectionHandle);
        if (encodedSize <= 0) {
            return -1;
        }
        
        // 确保容量
        buf.ensureWritable(encodedSize);
        
        int writerIndex = buf.writerIndex();
        
        // 尝试使用 direct buffer 如果可用
        if (buf.hasMemoryAddress()) {
            // 直接写入 native memory
            long address = buf.memoryAddress() + writerIndex;
            MemorySegment segment = MemorySegment.ofAddress(address).reinterpret(encodedSize);
            int bytesWritten = encodeSectionDirect(segment, sectionHandle);
            if (bytesWritten > 0) {
                buf.writerIndex(writerIndex + bytesWritten);
                return bytesWritten;
            }
            return bytesWritten;
        }
        
        // 回退：使用 nio buffer
        if (buf.nioBufferCount() > 0) {
            ByteBuffer nioBuffer = buf.internalNioBuffer(writerIndex, encodedSize);
            if (nioBuffer.isDirect()) {
                MemorySegment segment = MemorySegment.ofBuffer(nioBuffer);
                int bytesWritten = encodeSectionDirect(segment, sectionHandle);
                if (bytesWritten > 0) {
                    buf.writerIndex(writerIndex + bytesWritten);
                    return bytesWritten;
                }
                return bytesWritten;
            }
        }
        
        // 最后回退：分配临时 direct buffer
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment tempBuffer = arena.allocate(encodedSize);
            int bytesWritten = encodeSectionDirect(tempBuffer, sectionHandle);
            if (bytesWritten > 0) {
                // 复制到 ByteBuf
                for (int i = 0; i < bytesWritten; i++) {
                    buf.writeByte(tempBuffer.get(java.lang.foreign.ValueLayout.JAVA_BYTE, i));
                }
                return bytesWritten;
            }
            return bytesWritten;
        }
    }
    
    /**
     * 从网络格式解码到 C++ Section
     * 
     * @param inputBuffer 输入缓冲区
     * @param sectionHandle Section 句柄
     * @return 读取的字节数，失败返回 -1
     */
    public static int decodeSectionDirect(MemorySegment inputBuffer, int sectionHandle) {
        if (NativeLoader.isNotInitialized()) return -1;
        try {
            return CrustNative.crust_decodeSectionDirect(
                inputBuffer,
                (int) inputBuffer.byteSize(),
                sectionHandle
            );
        } catch (Throwable t) {
            t.printStackTrace();
            return -1;
        }
    }
    
    /**
     * 计算 Section 编码后的大小
     * 
     * @param sectionHandle Section 句柄
     * @return 编码后的字节数
     */
    public static int calculateSectionEncodedSize(int sectionHandle) {
        if (NativeLoader.isNotInitialized()) return -1;
        try {
            return CrustNative.crust_calculateSectionEncodedSizeDirect(sectionHandle);
        } catch (Throwable t) {
            t.printStackTrace();
            return -1;
        }
    }
    
    // ========================================================================
    // 基于指针的 Section 编解码 API（新版）
    // ========================================================================
    
    /**
     * 计算 Section 编码后的大小（基于指针）
     * 
     * @param sectionPtr Section 指针
     * @return 编码后的字节数，失败返回 -1
     */
    public static int calculateSectionEncodedSizeByPtr(MemorySegment sectionPtr) {
        if (NativeLoader.isNotInitialized()) return -1;
        if (sectionPtr == null || sectionPtr.equals(MemorySegment.NULL)) return -1;
        try {
            return CrustNative.crust_calculateEncodedSizeByPtr(sectionPtr);
        } catch (Throwable t) {
            t.printStackTrace();
            return -1;
        }
    }
    
    /**
     * 直接从 C++ Section 编码到 MemorySegment（基于指针）
     * 
     * @param outputBuffer 输出缓冲区
     * @param sectionPtr Section 指针
     * @return 写入的字节数，失败返回 -1
     */
    public static int encodeSectionByPtr(MemorySegment outputBuffer, MemorySegment sectionPtr) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (sectionPtr == null || sectionPtr.equals(MemorySegment.NULL)) return -1;
        try {
            return CrustNative.crust_encodeSectionByPtr(
                sectionPtr,
                outputBuffer,
                (int) outputBuffer.byteSize()
            );
        } catch (Throwable t) {
            com.beyondtheapex.crust.Crust.LOGGER.error("[Crust] encodeSectionByPtr exception: {}", t.getMessage(), t);
            return -200;
        }
    }
    
    /**
     * 直接从 C++ Section 编码到 Netty ByteBuf（基于指针）
     * 
     * @param buf Netty ByteBuf
     * @param sectionPtr Section 指针
     * @return 写入的字节数，失败返回 -1
     */
    public static int encodeSectionToNettyByPtr(io.netty.buffer.ByteBuf buf, MemorySegment sectionPtr) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (sectionPtr == null || sectionPtr.equals(MemorySegment.NULL)) return -1;
        
        // 确定编码大小
        int encodedSize = calculateSectionEncodedSizeByPtr(sectionPtr);
        if (encodedSize <= 0) {
            return -1;
        }
        
        // 确保容量
        buf.ensureWritable(encodedSize);
        
        int writerIndex = buf.writerIndex();
        
        // 尝试使用 direct buffer 如果可用
        if (buf.hasMemoryAddress()) {
            // 直接写入 native memory
            long address = buf.memoryAddress() + writerIndex;
            MemorySegment segment = MemorySegment.ofAddress(address).reinterpret(encodedSize);
            int bytesWritten = encodeSectionByPtr(segment, sectionPtr);
            if (bytesWritten > 0) {
                buf.writerIndex(writerIndex + bytesWritten);
                return bytesWritten;
            }
            return bytesWritten;
        }
        
        // 回退：使用 nio buffer
        if (buf.nioBufferCount() > 0) {
            ByteBuffer nioBuffer = buf.internalNioBuffer(writerIndex, encodedSize);
            if (nioBuffer.isDirect()) {
                MemorySegment segment = MemorySegment.ofBuffer(nioBuffer);
                int bytesWritten = encodeSectionByPtr(segment, sectionPtr);
                if (bytesWritten > 0) {
                    buf.writerIndex(writerIndex + bytesWritten);
                    return bytesWritten;
                }
                return bytesWritten;
            }
        }
        
        // 最后回退：分配临时 direct buffer
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment tempBuffer = arena.allocate(encodedSize);
            int bytesWritten = encodeSectionByPtr(tempBuffer, sectionPtr);
            if (bytesWritten > 0) {
                // 复制到 ByteBuf
                for (int i = 0; i < bytesWritten; i++) {
                    buf.writeByte(tempBuffer.get(java.lang.foreign.ValueLayout.JAVA_BYTE, i));
                }
                return bytesWritten;
            }
            return bytesWritten;
        }
    }
    
    // ========================================================================
    // 光照数据直接访问
    // ========================================================================
    
    /**
     * 获取 Section 的 block light 数据指针
     * 
     * 数据已经是 2048 字节 nibble array 格式，可直接用于网络发送。
     * 
     * 注意：返回的是 C++ 内存中的指针，生命周期与 Section 相同。
     * 不要在 Section 被释放后访问此内存。
     * 
     * @param sectionHandle Section 句柄
     * @return 指向 2048 字节光照数据的 MemorySegment，失败返回 null
     */
    public static MemorySegment getBlockLightDataDirect(int sectionHandle) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getBlockLightDataDirect(sectionHandle);
            if (ptr.equals(MemorySegment.NULL)) return null;
            return ptr.reinterpret(LIGHT_DATA_SIZE);
        } catch (Throwable t) {
            t.printStackTrace();
            return null;
        }
    }
    
    /**
     * 获取 Section 的 sky light 数据指针
     * 
     * @param sectionHandle Section 句柄
     * @return 指向 2048 字节光照数据的 MemorySegment，失败返回 null
     */
    public static MemorySegment getSkyLightDataDirect(int sectionHandle) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getSkyLightDataDirect(sectionHandle);
            if (ptr.equals(MemorySegment.NULL)) return null;
            return ptr.reinterpret(LIGHT_DATA_SIZE);
        } catch (Throwable t) {
            t.printStackTrace();
            return null;
        }
    }
    
    /**
     * 写入 block light 数据
     * 
     * @param sectionHandle Section 句柄
     * @param lightData 2048 字节光照数据
     */
    public static void setBlockLightDataDirect(int sectionHandle, MemorySegment lightData) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_setBlockLightDataDirect(sectionHandle, lightData);
        } catch (Throwable t) {
            t.printStackTrace();
        }
    }
    
    /**
     * 写入 sky light 数据
     * 
     * @param sectionHandle Section 句柄
     * @param lightData 2048 字节光照数据
     */
    public static void setSkyLightDataDirect(int sectionHandle, MemorySegment lightData) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_setSkyLightDataDirect(sectionHandle, lightData);
        } catch (Throwable t) {
            t.printStackTrace();
        }
    }
    
    // ========================================================================
    // VarInt 工具
    // ========================================================================
    
    /**
     * 计算 VarInt 编码后的字节数
     */
    public static int getVarIntSize(int value) {
        if (NativeLoader.isNotInitialized()) return -1;
        return CrustNative.crust_getVarIntSize(value);
    }
    
    /**
     * 写入 VarInt
     * 
     * @param buffer 输出缓冲区
     * @param value 值
     * @return 写入的字节数
     */
    public static int writeVarInt(MemorySegment buffer, int value) {
        if (NativeLoader.isNotInitialized()) return -1;
        return CrustNative.crust_writeVarInt(buffer, (int) buffer.byteSize(), value);
    }
    
    /**
     * 读取 VarInt
     * 
     * @param buffer 输入缓冲区
     * @param outValue 输出值数组（单元素）
     * @return 读取的字节数
     */
    public static int readVarInt(MemorySegment buffer, int[] outValue) {
        if (NativeLoader.isNotInitialized()) return -1;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment valuePtr = arena.allocate(ValueLayout.JAVA_INT);
            int bytesRead = CrustNative.crust_readVarInt(buffer, (int) buffer.byteSize(), valuePtr);
            if (bytesRead > 0) {
                outValue[0] = valuePtr.get(ValueLayout.JAVA_INT, 0);
            }
            return bytesRead;
        }
    }
}
