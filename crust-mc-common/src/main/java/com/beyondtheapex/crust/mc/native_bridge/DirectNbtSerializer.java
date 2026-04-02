package com.beyondtheapex.crust.mc.native_bridge;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

import net.minecraft.nbt.*;

/**
 * DirectNbtSerializer - 零拷贝 NBT 序列化器
 * 
 * 直接将 NBT 数据写入 C++ 提供的 MemorySegment，
 * 避免中间 byte[] 的分配和 GC 压力。
 * 
 * NBT 格式遵循 Minecraft 标准：
 * - 大端序 (Big Endian)
 * - Tag 类型 (1 byte) + 名称长度 (2 bytes) + 名称 (UTF-8) + 数据
 */
public class DirectNbtSerializer {
    
    // NBT Tag 类型常量
    private static final byte TAG_END = 0;
    private static final byte TAG_BYTE = 1;
    private static final byte TAG_SHORT = 2;
    private static final byte TAG_INT = 3;
    private static final byte TAG_LONG = 4;
    private static final byte TAG_FLOAT = 5;
    private static final byte TAG_DOUBLE = 6;
    private static final byte TAG_BYTE_ARRAY = 7;
    private static final byte TAG_STRING = 8;
    private static final byte TAG_LIST = 9;
    private static final byte TAG_COMPOUND = 10;
    private static final byte TAG_INT_ARRAY = 11;
    private static final byte TAG_LONG_ARRAY = 12;
    
    // 大端序布局（无对齐要求，NBT 是紧凑字节流）
    private static final ValueLayout.OfByte BYTE_BE = ValueLayout.JAVA_BYTE;
    private static final ValueLayout.OfShort SHORT_BE = ValueLayout.JAVA_SHORT_UNALIGNED.withOrder(ByteOrder.BIG_ENDIAN);
    private static final ValueLayout.OfInt INT_BE = ValueLayout.JAVA_INT_UNALIGNED.withOrder(ByteOrder.BIG_ENDIAN);
    private static final ValueLayout.OfLong LONG_BE = ValueLayout.JAVA_LONG_UNALIGNED.withOrder(ByteOrder.BIG_ENDIAN);
    private static final ValueLayout.OfFloat FLOAT_BE = ValueLayout.JAVA_FLOAT_UNALIGNED.withOrder(ByteOrder.BIG_ENDIAN);
    private static final ValueLayout.OfDouble DOUBLE_BE = ValueLayout.JAVA_DOUBLE_UNALIGNED.withOrder(ByteOrder.BIG_ENDIAN);
    
    private MemorySegment segment;
    private long offset;
    private long capacity;
    
    /**
     * 创建序列化器
     * @param segment 目标内存段（由 C++ 分配）
     */
    public DirectNbtSerializer(MemorySegment segment) {
        this.segment = segment;
        this.offset = 0;
        this.capacity = segment.byteSize();
    }
    
    /**
     * 重置到指定偏移量
     */
    public void reset(long newOffset) {
        this.offset = newOffset;
    }
    
    /**
     * 获取当前写入位置
     */
    public long getOffset() {
        return offset;
    }
    
    /**
     * 获取已写入的字节数
     */
    public int getWrittenSize() {
        return (int) offset;
    }
    
    /**
     * 序列化 CompoundTag（根标签）
     * @param tag 要序列化的标签
     * @return 写入的字节数
     */
    public int serialize(CompoundTag tag) {
        long startOffset = offset;
        
        // 根标签：类型 + 空名称 + 内容
        writeByte(TAG_COMPOUND);
        writeShort((short) 0);  // 空名称
        writeCompoundContent(tag);
        
        return (int) (offset - startOffset);
    }
    
    /**
     * 序列化带名称的 CompoundTag
     * @param name 标签名称
     * @param tag 标签内容
     * @return 写入的字节数
     */
    public int serialize(String name, CompoundTag tag) {
        long startOffset = offset;
        
        writeByte(TAG_COMPOUND);
        writeString(name);
        writeCompoundContent(tag);
        
        return (int) (offset - startOffset);
    }
    
    // ========================================================================
    // 基本类型写入
    // ========================================================================
    
    private void writeByte(byte value) {
        checkCapacity(1);
        segment.set(BYTE_BE, offset, value);
        offset += 1;
    }
    
    private void writeShort(short value) {
        checkCapacity(2);
        segment.set(SHORT_BE, offset, value);
        offset += 2;
    }
    
    private void writeInt(int value) {
        checkCapacity(4);
        segment.set(INT_BE, offset, value);
        offset += 4;
    }
    
    private void writeLong(long value) {
        checkCapacity(8);
        segment.set(LONG_BE, offset, value);
        offset += 8;
    }
    
    private void writeFloat(float value) {
        checkCapacity(4);
        segment.set(FLOAT_BE, offset, value);
        offset += 4;
    }
    
    private void writeDouble(double value) {
        checkCapacity(8);
        segment.set(DOUBLE_BE, offset, value);
        offset += 8;
    }
    
    private void writeBytes(byte[] bytes) {
        checkCapacity(bytes.length);
        MemorySegment.copy(bytes, 0, segment, BYTE_BE, offset, bytes.length);
        offset += bytes.length;
    }
    
    private void writeString(String str) {
        byte[] bytes = str.getBytes(StandardCharsets.UTF_8);
        writeShort((short) bytes.length);
        writeBytes(bytes);
    }
    
    private void checkCapacity(long needed) {
        if (offset + needed > capacity) {
            throw new IllegalStateException(
                "Buffer overflow: need " + (offset + needed) + " bytes, but capacity is " + capacity);
        }
    }
    
    // ========================================================================
    // NBT Tag 写入
    // ========================================================================
    
    private void writeCompoundContent(CompoundTag tag) {
        for (String key : tag.keySet()) {  // MC 1.21.11: getAllKeys() -> keySet()
            Tag child = tag.get(key);
            if (child != null) {
                writeNamedTag(key, child);
            }
        }
        writeByte(TAG_END);
    }
    
    private void writeNamedTag(String name, Tag tag) {
        byte type = getTagType(tag);
        writeByte(type);
        writeString(name);
        writeTagPayload(tag);
    }
    
    private void writeTagPayload(Tag tag) {
        switch (tag) {
            case ByteTag bt -> writeByte(bt.byteValue());  // MC 1.21.11: getAsByte() -> byteValue()
            case ShortTag st -> writeShort(st.shortValue());  // MC 1.21.11: getAsShort() -> shortValue()
            case IntTag it -> writeInt(it.intValue());  // MC 1.21.11: getAsInt() -> intValue()
            case LongTag lt -> writeLong(lt.longValue());  // MC 1.21.11: getAsLong() -> longValue()
            case FloatTag ft -> writeFloat(ft.floatValue());  // MC 1.21.11: getAsFloat() -> floatValue()
            case DoubleTag dt -> writeDouble(dt.doubleValue());  // MC 1.21.11: getAsDouble() -> doubleValue()
            case ByteArrayTag bat -> writeByteArray(bat);
            case StringTag strt -> writeString(strt.value());  // MC 1.21.11: record accessor
            case ListTag listt -> writeList(listt);
            case CompoundTag ct -> writeCompoundContent(ct);
            case IntArrayTag iat -> writeIntArray(iat);
            case LongArrayTag lat -> writeLongArray(lat);
            default -> throw new IllegalArgumentException("Unknown tag type: " + tag.getClass());
        }
    }
    
    private void writeByteArray(ByteArrayTag tag) {
        byte[] data = tag.getAsByteArray();
        writeInt(data.length);
        writeBytes(data);
    }
    
    private void writeIntArray(IntArrayTag tag) {
        int[] data = tag.getAsIntArray();
        writeInt(data.length);
        for (int value : data) {
            writeInt(value);
        }
    }
    
    private void writeLongArray(LongArrayTag tag) {
        long[] data = tag.getAsLongArray();
        writeInt(data.length);
        for (long value : data) {
            writeLong(value);
        }
    }
    
    private void writeList(ListTag tag) {
        byte elementType = tag.isEmpty() ? TAG_END : getTagType(tag.get(0));
        writeByte(elementType);
        writeInt(tag.size());
        for (Tag element : tag) {
            writeTagPayload(element);
        }
    }
    
    private byte getTagType(Tag tag) {
        return switch (tag) {
            case ByteTag ignored -> TAG_BYTE;
            case ShortTag ignored -> TAG_SHORT;
            case IntTag ignored -> TAG_INT;
            case LongTag ignored -> TAG_LONG;
            case FloatTag ignored -> TAG_FLOAT;
            case DoubleTag ignored -> TAG_DOUBLE;
            case ByteArrayTag ignored -> TAG_BYTE_ARRAY;
            case StringTag ignored -> TAG_STRING;
            case ListTag ignored -> TAG_LIST;
            case CompoundTag ignored -> TAG_COMPOUND;
            case IntArrayTag ignored -> TAG_INT_ARRAY;
            case LongArrayTag ignored -> TAG_LONG_ARRAY;
            default -> throw new IllegalArgumentException("Unknown tag: " + tag.getClass());
        };
    }
    
    // ========================================================================
    // 静态工具方法
    // ========================================================================
    
    /**
     * 估算 NBT 序列化后的大小（粗略估计）
     */
    public static int estimateSize(CompoundTag tag) {
        // 粗略估计：遍历计算
        return estimateTagSize(tag) + 3;  // +3 for root header
    }
    
    private static int estimateTagSize(Tag tag) {
        return switch (tag) {
            case ByteTag ignored -> 1;
            case ShortTag ignored -> 2;
            case IntTag ignored -> 4;
            case LongTag ignored -> 8;
            case FloatTag ignored -> 4;
            case DoubleTag ignored -> 8;
            case ByteArrayTag bat -> 4 + bat.size();
            case StringTag st -> 2 + st.value().getBytes(StandardCharsets.UTF_8).length;  // MC 1.21.11: record accessor
            case ListTag lt -> {
                int size = 5;  // type + length
                for (Tag t : lt) {
                    size += estimateTagSize(t);
                }
                yield size;
            }
            case CompoundTag ct -> {
                int size = 1;  // TAG_END
                for (String key : ct.keySet()) {  // MC 1.21.11: getAllKeys() -> keySet()
                    Tag child = ct.get(key);
                    if (child != null) {
                        size += 3 + key.getBytes(StandardCharsets.UTF_8).length + estimateTagSize(child);
                    }
                }
                yield size;
            }
            case IntArrayTag iat -> 4 + iat.size() * 4;
            case LongArrayTag lat -> 4 + lat.size() * 8;
            default -> 0;
        };
    }
}
