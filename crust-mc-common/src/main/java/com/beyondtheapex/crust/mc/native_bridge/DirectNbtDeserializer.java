package com.beyondtheapex.crust.mc.native_bridge;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

import net.minecraft.nbt.*;

/**
 * DirectNbtDeserializer - 零拷贝 NBT 反序列化器
 * 
 * 直接从 C++ 提供的 MemorySegment 读取 NBT 数据，
 * 避免中间 byte[] 的分配。
 */
public class DirectNbtDeserializer {
    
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
    private long limit;
    
    /**
     * 创建反序列化器
     * @param segment 源内存段（由 C++ 提供）
     */
    public DirectNbtDeserializer(MemorySegment segment) {
        this.segment = segment;
        this.offset = 0;
        this.limit = segment.byteSize();
    }
    
    /**
     * 创建反序列化器（指定范围）
     * @param segment 源内存段
     * @param size 有效数据大小
     */
    public DirectNbtDeserializer(MemorySegment segment, int size) {
        this.segment = segment;
        this.offset = 0;
        this.limit = size;
    }
    
    /**
     * 重置到指定偏移量
     */
    public void reset(long newOffset) {
        this.offset = newOffset;
    }
    
    /**
     * 获取当前读取位置
     */
    public long getOffset() {
        return offset;
    }
    
    /**
     * 反序列化根 CompoundTag
     * @return 反序列化的 CompoundTag
     */
    public CompoundTag deserialize() {
        byte type = readByte();
        if (type != TAG_COMPOUND) {
            throw new IllegalStateException("Expected TAG_COMPOUND at root, got: " + type);
        }
        
        // 读取并跳过名称
        readString();
        
        return readCompound();
    }
    
    /**
     * 反序列化为 CompoundTag（假设已经跳过了类型和名称）
     */
    public CompoundTag deserializeContent() {
        return readCompound();
    }
    
    // ========================================================================
    // 基本类型读取
    // ========================================================================
    
    private byte readByte() {
        checkRemaining(1);
        byte value = segment.get(BYTE_BE, offset);
        offset += 1;
        return value;
    }
    
    private short readShort() {
        checkRemaining(2);
        short value = segment.get(SHORT_BE, offset);
        offset += 2;
        return value;
    }
    
    private int readInt() {
        checkRemaining(4);
        int value = segment.get(INT_BE, offset);
        offset += 4;
        return value;
    }
    
    private long readLong() {
        checkRemaining(8);
        long value = segment.get(LONG_BE, offset);
        offset += 8;
        return value;
    }
    
    private float readFloat() {
        checkRemaining(4);
        float value = segment.get(FLOAT_BE, offset);
        offset += 4;
        return value;
    }
    
    private double readDouble() {
        checkRemaining(8);
        double value = segment.get(DOUBLE_BE, offset);
        offset += 8;
        return value;
    }
    
    private byte[] readBytes(int length) {
        checkRemaining(length);
        byte[] bytes = new byte[length];
        MemorySegment.copy(segment, BYTE_BE, offset, bytes, 0, length);
        offset += length;
        return bytes;
    }
    
    private String readString() {
        int length = readShort() & 0xFFFF;
        byte[] bytes = readBytes(length);
        return new String(bytes, StandardCharsets.UTF_8);
    }
    
    private void checkRemaining(long needed) {
        if (offset + needed > limit) {
            throw new IllegalStateException(
                "Buffer underflow: need " + needed + " bytes at offset " + offset + 
                ", but limit is " + limit);
        }
    }
    
    // ========================================================================
    // NBT Tag 读取
    // ========================================================================
    
    private CompoundTag readCompound() {
        CompoundTag compound = new CompoundTag();
        
        while (true) {
            byte type = readByte();
            if (type == TAG_END) {
                break;
            }
            
            String name = readString();
            Tag tag = readTagPayload(type);
            compound.put(name, tag);
        }
        
        return compound;
    }
    
    private Tag readTagPayload(byte type) {
        return switch (type) {
            case TAG_BYTE -> ByteTag.valueOf(readByte());
            case TAG_SHORT -> ShortTag.valueOf(readShort());
            case TAG_INT -> IntTag.valueOf(readInt());
            case TAG_LONG -> LongTag.valueOf(readLong());
            case TAG_FLOAT -> FloatTag.valueOf(readFloat());
            case TAG_DOUBLE -> DoubleTag.valueOf(readDouble());
            case TAG_BYTE_ARRAY -> readByteArray();
            case TAG_STRING -> StringTag.valueOf(readString());
            case TAG_LIST -> readList();
            case TAG_COMPOUND -> readCompound();
            case TAG_INT_ARRAY -> readIntArray();
            case TAG_LONG_ARRAY -> readLongArray();
            default -> throw new IllegalArgumentException("Unknown tag type: " + type);
        };
    }
    
    private ByteArrayTag readByteArray() {
        int length = readInt();
        return new ByteArrayTag(readBytes(length));
    }
    
    private IntArrayTag readIntArray() {
        int length = readInt();
        int[] data = new int[length];
        for (int i = 0; i < length; i++) {
            data[i] = readInt();
        }
        return new IntArrayTag(data);
    }
    
    private LongArrayTag readLongArray() {
        int length = readInt();
        long[] data = new long[length];
        for (int i = 0; i < length; i++) {
            data[i] = readLong();
        }
        return new LongArrayTag(data);
    }
    
    private ListTag readList() {
        byte elementType = readByte();
        int length = readInt();
        
        ListTag list = new ListTag();
        for (int i = 0; i < length; i++) {
            list.add(readTagPayload(elementType));
        }
        return list;
    }
    
    // ========================================================================
    // 静态工具方法
    // ========================================================================
    
    /**
     * 从 MemorySegment 反序列化 CompoundTag
     */
    public static CompoundTag fromMemorySegment(MemorySegment segment) {
        return new DirectNbtDeserializer(segment).deserialize();
    }
    
    /**
     * 从 MemorySegment 反序列化 CompoundTag（指定大小）
     */
    public static CompoundTag fromMemorySegment(MemorySegment segment, int size) {
        return new DirectNbtDeserializer(segment, size).deserialize();
    }
}
