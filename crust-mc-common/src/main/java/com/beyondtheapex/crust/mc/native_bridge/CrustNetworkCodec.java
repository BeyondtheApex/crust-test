package com.beyondtheapex.crust.mc.native_bridge;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;

import java.lang.foreign.*;
import java.lang.invoke.MethodHandle;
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
 * 
 * 注意：旧的 handle-based API 已被移除，请使用 column-based API：
 * - encodeColumnSection(columnPtr, sectionY, ...)
 * - decodeColumnSection(columnPtr, sectionY, ...)
 * - calculateColumnSectionEncodedSize(columnPtr, sectionY)
 */
@SuppressWarnings("preview")
public class CrustNetworkCodec {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(CrustNetworkCodec.class);

    
    // 推荐的编码缓冲区大小
    public static final int RECOMMENDED_BUFFER_SIZE = 16384;  // 16KB
    
    // 光照数据大小 (nibble array: 4096 blocks * 4 bits / 8 = 2048 bytes)
    public static final int LIGHT_DATA_SIZE = 2048;
    
    // ========================================================================
    // Column-based Section 编解码 (Per-World 架构)
    // ========================================================================
    
    // 手动绑定新 API（等待 jextract 重新生成）
    private static final MethodHandle crust_encodeColumnSection;
    private static final MethodHandle crust_decodeColumnSection;
    private static final MethodHandle crust_calculateColumnSectionEncodedSize;
    private static final MethodHandle crust_setCodecProfile;
    // Biome-only 编码 (用于 ClientboundChunksBiomesPacket)
    private static final MethodHandle crust_encodeColumnSectionBiomesOnly;
    private static final MethodHandle crust_calculateColumnSectionBiomesEncodedSize;
    
    static {
        Linker linker = Linker.nativeLinker();
        // 使用 loaderLookup 获取已加载库的符号（与 CrustNative 相同的方式）
        SymbolLookup lookup = SymbolLookup.loaderLookup()
            .or(Linker.nativeLinker().defaultLookup());
        
        MethodHandle encodeHandle = null;
        MethodHandle decodeHandle = null;
        MethodHandle calcSizeHandle = null;
        MethodHandle setProfileHandle = null;
        MethodHandle encodeBiomesHandle = null;
        MethodHandle calcBiomesSizeHandle = null;
        
        // 4 参数签名: (void*, int, uint8_t*, int32_t) → int32_t
        FunctionDescriptor fourArgDesc = FunctionDescriptor.of(
            ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.JAVA_INT,
            ValueLayout.ADDRESS, ValueLayout.JAVA_INT);
        // 2 参数签名: (void*, int) → int32_t
        FunctionDescriptor twoArgDesc = FunctionDescriptor.of(
            ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.JAVA_INT);
        
        try {
            var encodeAddr = lookup.find("crust_encodeColumnSection");
            if (encodeAddr.isPresent()) {
                encodeHandle = linker.downcallHandle(encodeAddr.get(), fourArgDesc);
            }
            
            var decodeAddr = lookup.find("crust_decodeColumnSection");
            if (decodeAddr.isPresent()) {
                decodeHandle = linker.downcallHandle(decodeAddr.get(), fourArgDesc);
            }
            
            var calcSizeAddr = lookup.find("crust_calculateColumnSectionEncodedSize");
            if (calcSizeAddr.isPresent()) {
                calcSizeHandle = linker.downcallHandle(calcSizeAddr.get(), twoArgDesc);
            }
            
            var setProfileAddr = lookup.find("crust_setCodecProfile");
            if (setProfileAddr.isPresent()) {
                setProfileHandle = linker.downcallHandle(
                    setProfileAddr.get(),
                    FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT));
            }
            
            // Biome-only 编码
            var encodeBiomesAddr = lookup.find("crust_encodeColumnSectionBiomesOnly");
            if (encodeBiomesAddr.isPresent()) {
                encodeBiomesHandle = linker.downcallHandle(encodeBiomesAddr.get(), fourArgDesc);
            }
            
            var calcBiomesSizeAddr = lookup.find("crust_calculateColumnSectionBiomesEncodedSize");
            if (calcBiomesSizeAddr.isPresent()) {
                calcBiomesSizeHandle = linker.downcallHandle(calcBiomesSizeAddr.get(), twoArgDesc);
            }
        } catch (Throwable t) {
            LOGGER.warn("[Crust] Failed to bind column codec APIs: {}", t.getMessage());
        }
        
        crust_encodeColumnSection = encodeHandle;
        crust_decodeColumnSection = decodeHandle;
        crust_calculateColumnSectionEncodedSize = calcSizeHandle;
        crust_setCodecProfile = setProfileHandle;
        crust_encodeColumnSectionBiomesOnly = encodeBiomesHandle;
        crust_calculateColumnSectionBiomesEncodedSize = calcBiomesSizeHandle;
    }
    
    // ========================================================================
    // Codec Profile 自动探测
    // ========================================================================
    
    /**
     * 探测当前 MC 版本的 PalettedContainer 网络格式并配置 C++ 编解码器。
     * 
     * 检测方式：尝试在 FriendlyByteBuf 上查找 writeFixedSizeLongArray(ByteBuf, long[]) 
     * 静态方法。该方法在 1.21.11+ 中引入，替代了旧的 writeLongArray。
     * 如果存在，说明格式不包含 VarInt 长度前缀。
     * 
     * 应在 native 库加载后、任何编码操作前调用一次。
     */
    public static void detectAndConfigureCodecProfile() {
        if (NativeLoader.isNotInitialized() || crust_setCodecProfile == null) {
            LOGGER.warn("[Crust] Cannot configure codec profile: native not ready");
            return;
        }
        
        boolean writeDataArrayLength = true; // 1.21.1 默认
        
        try {
            // 检测 FriendlyByteBuf 是否有 static writeFixedSizeLongArray(ByteBuf, long[])
            Class<?> byteBufClass = Class.forName("net.minecraft.network.FriendlyByteBuf");
            Class<?> nettybufClass = io.netty.buffer.ByteBuf.class;
            try {
                byteBufClass.getMethod("writeFixedSizeLongArray", nettybufClass, long[].class);
                // 找到了 static 版本 → 1.21.11+ 格式，不写长度前缀
                writeDataArrayLength = false;
                LOGGER.info("[Crust] Detected 1.21.11+ codec format (no data array length prefix)");
            } catch (NoSuchMethodException e) {
                // 没找到 → 1.21.1 格式，写长度前缀
                LOGGER.info("[Crust] Detected 1.21.1 codec format (with data array length prefix)");
            }
        } catch (ClassNotFoundException e) {
            LOGGER.warn("[Crust] Cannot detect codec format: FriendlyByteBuf not found, using default");
        }
        
        try {
            crust_setCodecProfile.invokeExact(writeDataArrayLength ? 1 : 0);
        } catch (Throwable t) {
            LOGGER.error("[Crust] Failed to set codec profile: {}", t.getMessage(), t);
        }
    }
    
    /**
     * 通过 Column 指针编码 Section 到网络格式
     * 
     * @param columnPtr ChunkColumn 指针（通过 crust_getChunkColumnAddress 获取）
     * @param sectionY Section Y 坐标 [-128, 127]
     * @param outputBuffer 输出缓冲区
     * @return 写入的字节数，失败返回 -1
     */
    public static int encodeColumnSection(MemorySegment columnPtr, int sectionY, MemorySegment outputBuffer) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (columnPtr == null || columnPtr.equals(MemorySegment.NULL)) return -1;
        if (crust_encodeColumnSection == null) return -101;
        
        try {
            return (int) crust_encodeColumnSection.invokeExact(
                columnPtr,
                sectionY,
                outputBuffer,
                (int) outputBuffer.byteSize()
            );
        } catch (Throwable t) {
            LOGGER.error("[Crust] encodeColumnSection exception: {}", t.getMessage(), t);
            return -200;
        }
    }
    
    /**
     * 通过 Column 指针编码 Section 到 Netty ByteBuf
     * 
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @param buf Netty ByteBuf
     * @return 写入的字节数，失败返回 -1
     */
    public static int encodeColumnSectionToNetty(MemorySegment columnPtr, int sectionY, io.netty.buffer.ByteBuf buf) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (columnPtr == null || columnPtr.equals(MemorySegment.NULL)) return -1;
        
        // 确定编码大小
        int encodedSize = calculateColumnSectionEncodedSize(columnPtr, sectionY);
        if (encodedSize <= 0) {
            return -1;
        }
        
        // 确保容量
        buf.ensureWritable(encodedSize);
        
        int writerIndex = buf.writerIndex();
        
        // 尝试使用 direct buffer 如果可用
        if (buf.hasMemoryAddress()) {
            long address = buf.memoryAddress() + writerIndex;
            MemorySegment segment = MemorySegment.ofAddress(address).reinterpret(encodedSize);
            int bytesWritten = encodeColumnSection(columnPtr, sectionY, segment);
            if (bytesWritten > 0) {
                buf.writerIndex(writerIndex + bytesWritten);
            }
            return bytesWritten;
        }
        
        // 回退：使用 nio buffer
        if (buf.nioBufferCount() > 0) {
            ByteBuffer nioBuffer = buf.internalNioBuffer(writerIndex, encodedSize);
            if (nioBuffer.isDirect()) {
                MemorySegment segment = MemorySegment.ofBuffer(nioBuffer);
                int bytesWritten = encodeColumnSection(columnPtr, sectionY, segment);
                if (bytesWritten > 0) {
                    buf.writerIndex(writerIndex + bytesWritten);
                }
                return bytesWritten;
            }
        }
        
        // 最后回退：分配临时 direct buffer
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment tempBuffer = arena.allocate(encodedSize);
            int bytesWritten = encodeColumnSection(columnPtr, sectionY, tempBuffer);
            if (bytesWritten > 0) {
                for (int i = 0; i < bytesWritten; i++) {
                    buf.writeByte(tempBuffer.get(ValueLayout.JAVA_BYTE, i));
                }
            }
            return bytesWritten;
        }
    }
    
    /**
     * 通过 Column 指针从网络格式解码到 Section
     * 
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @param inputBuffer 输入缓冲区
     * @return 读取的字节数，失败返回 -1
     */
    public static int decodeColumnSection(MemorySegment columnPtr, int sectionY, MemorySegment inputBuffer) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (columnPtr == null || columnPtr.equals(MemorySegment.NULL)) return -1;
        if (crust_decodeColumnSection == null) return -101;
        
        try {
            return (int) crust_decodeColumnSection.invokeExact(
                columnPtr,
                sectionY,
                inputBuffer,
                (int) inputBuffer.byteSize()
            );
        } catch (Throwable t) {
            LOGGER.error("[Crust] decodeColumnSection exception: {}", t.getMessage(), t);
            return -200;
        }
    }
    
    /**
     * 通过 Column 指针计算 Section 编码后的大小
     * 
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return 编码后的字节数，失败返回 -1
     */
    public static int calculateColumnSectionEncodedSize(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (columnPtr == null || columnPtr.equals(MemorySegment.NULL)) return -1;
        if (crust_calculateColumnSectionEncodedSize == null) return -101;
        
        try {
            return (int) crust_calculateColumnSectionEncodedSize.invokeExact(columnPtr, sectionY);
        } catch (Throwable t) {
            LOGGER.error("[Crust] calculateColumnSectionEncodedSize exception: {}", t.getMessage(), t);
            return -200;
        }
    }
    
    // ========================================================================
    // Biome-only 编码 (用于 ClientboundChunksBiomesPacket)
    // ========================================================================
    
    /**
     * 只编码 Section 的 biome 数据 (不含 blocks/nonEmptyBlockCount)
     */
    public static int encodeColumnSectionBiomesOnly(MemorySegment columnPtr, int sectionY, MemorySegment outputBuffer) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (columnPtr == null || columnPtr.equals(MemorySegment.NULL)) return -1;
        if (crust_encodeColumnSectionBiomesOnly == null) return -101;
        
        try {
            return (int) crust_encodeColumnSectionBiomesOnly.invokeExact(
                columnPtr, sectionY, outputBuffer, (int) outputBuffer.byteSize());
        } catch (Throwable t) {
            LOGGER.error("[Crust] encodeColumnSectionBiomesOnly exception: {}", t.getMessage(), t);
            return -200;
        }
    }
    
    /**
     * 计算 Section biome 编码后的大小
     */
    public static int calculateColumnSectionBiomesEncodedSize(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (columnPtr == null || columnPtr.equals(MemorySegment.NULL)) return -1;
        if (crust_calculateColumnSectionBiomesEncodedSize == null) return -101;
        
        try {
            return (int) crust_calculateColumnSectionBiomesEncodedSize.invokeExact(columnPtr, sectionY);
        } catch (Throwable t) {
            LOGGER.error("[Crust] calculateColumnSectionBiomesEncodedSize exception: {}", t.getMessage(), t);
            return -200;
        }
    }
    
    /**
     * 编码 Section biome 数据到 Netty ByteBuf
     * 
     * @return 写入的字节数，失败返回 -1
     */
    public static int encodeColumnSectionBiomesToNetty(MemorySegment columnPtr, int sectionY, io.netty.buffer.ByteBuf buf) {
        if (NativeLoader.isNotInitialized()) return -100;
        if (columnPtr == null || columnPtr.equals(MemorySegment.NULL)) return -1;
        
        int encodedSize = calculateColumnSectionBiomesEncodedSize(columnPtr, sectionY);
        if (encodedSize <= 0) return -1;
        
        buf.ensureWritable(encodedSize);
        int writerIndex = buf.writerIndex();
        
        if (buf.hasMemoryAddress()) {
            long address = buf.memoryAddress() + writerIndex;
            MemorySegment segment = MemorySegment.ofAddress(address).reinterpret(encodedSize);
            int bytesWritten = encodeColumnSectionBiomesOnly(columnPtr, sectionY, segment);
            if (bytesWritten > 0) buf.writerIndex(writerIndex + bytesWritten);
            return bytesWritten;
        }
        
        if (buf.nioBufferCount() > 0) {
            java.nio.ByteBuffer nioBuffer = buf.internalNioBuffer(writerIndex, encodedSize);
            if (nioBuffer.isDirect()) {
                MemorySegment segment = MemorySegment.ofBuffer(nioBuffer);
                int bytesWritten = encodeColumnSectionBiomesOnly(columnPtr, sectionY, segment);
                if (bytesWritten > 0) buf.writerIndex(writerIndex + bytesWritten);
                return bytesWritten;
            }
        }
        
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment tempBuffer = arena.allocate(encodedSize);
            int bytesWritten = encodeColumnSectionBiomesOnly(columnPtr, sectionY, tempBuffer);
            if (bytesWritten > 0) {
                for (int i = 0; i < bytesWritten; i++) {
                    buf.writeByte(tempBuffer.get(ValueLayout.JAVA_BYTE, i));
                }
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
