package com.beyondtheapex.crust.bridge.native_bridge;

import java.lang.foreign.AddressLayout;
import java.lang.foreign.Arena;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.Map;

/**
 * FFM (Foreign Function & Memory) API 兼容层
 * 
 * 用于处理 Java 21 (preview) 和 Java 22+ (finalized) 之间的 API 差异。
 * 
 * 主要差异:
 * - Java 21: getUtf8String(long) / setUtf8String(long, String)
 * - Java 22+: getString(long) / setString(long, String)
 * - Java 21: 无 canonicalLayouts() 方法
 * - Java 22+: Linker.canonicalLayouts() 方法
 * - Java 21: 无 SymbolLookup.findOrThrow() 方法
 * - Java 22+: SymbolLookup.findOrThrow() 方法
 * 
 * 此类在运行时检测 Java 版本并使用正确的方法。
 */
@SuppressWarnings("preview")
public class FFMCompat {
    
    private static final int JAVA_VERSION;
    private static final boolean IS_JAVA_22_OR_LATER;
    
    // 方法句柄缓存
    private static MethodHandle getStringHandle;
    private static MethodHandle setStringHandle;
    
    // ========================================================================
    // C 类型常量 (兼容 Java 21 和 Java 22)
    // ========================================================================
    
    /**
     * C bool 类型
     */
    public static final ValueLayout.OfBoolean C_BOOL;
    
    /**
     * C char 类型
     */
    public static final ValueLayout.OfByte C_CHAR;
    
    /**
     * C short 类型
     */
    public static final ValueLayout.OfShort C_SHORT;
    
    /**
     * C int 类型
     */
    public static final ValueLayout.OfInt C_INT;
    
    /**
     * C long long 类型 (64 位)
     */
    public static final ValueLayout.OfLong C_LONG_LONG;
    
    /**
     * C float 类型
     */
    public static final ValueLayout.OfFloat C_FLOAT;
    
    /**
     * C double 类型
     */
    public static final ValueLayout.OfDouble C_DOUBLE;
    
    /**
     * C long 类型 (Windows 上为 32 位)
     */
    public static final ValueLayout.OfInt C_LONG;
    
    /**
     * C long double 类型 (在大多数平台上与 double 相同)
     */
    public static final ValueLayout.OfDouble C_LONG_DOUBLE;
    
    /**
     * C void* 指针类型
     */
    public static final AddressLayout C_POINTER;
    
    static {
        // 获取 Java 版本
        String version = System.getProperty("java.version");
        JAVA_VERSION = parseJavaVersion(version);
        IS_JAVA_22_OR_LATER = JAVA_VERSION >= 22;
        
        // 初始化方法句柄
        initMethodHandles();
        
        // 初始化 C 类型常量
        if (IS_JAVA_22_OR_LATER) {
            // Java 22+: 使用 canonicalLayouts() (通过反射调用以避免编译时错误)
            try {
                java.lang.reflect.Method canonicalLayoutsMethod = 
                    Linker.class.getMethod("canonicalLayouts");
                @SuppressWarnings("unchecked")
                Map<String, MemoryLayout> layouts = 
                    (Map<String, MemoryLayout>) canonicalLayoutsMethod.invoke(Linker.nativeLinker());
                    
                C_BOOL = (ValueLayout.OfBoolean) layouts.get("bool");
                C_CHAR = (ValueLayout.OfByte) layouts.get("char");
                C_SHORT = (ValueLayout.OfShort) layouts.get("short");
                C_INT = (ValueLayout.OfInt) layouts.get("int");
                C_LONG_LONG = (ValueLayout.OfLong) layouts.get("long long");
                C_FLOAT = (ValueLayout.OfFloat) layouts.get("float");
                C_DOUBLE = (ValueLayout.OfDouble) layouts.get("double");
                C_LONG = (ValueLayout.OfInt) layouts.get("long");
                C_LONG_DOUBLE = (ValueLayout.OfDouble) layouts.get("double");
                C_POINTER = ((AddressLayout) layouts.get("void*"))
                        .withTargetLayout(MemoryLayout.sequenceLayout(Long.MAX_VALUE, ValueLayout.JAVA_BYTE));
            } catch (Exception e) {
                throw new RuntimeException("Failed to initialize C type layouts from canonicalLayouts()", e);
            }
        } else {
            // Java 21: 使用 ValueLayout 常量
            C_BOOL = ValueLayout.JAVA_BOOLEAN;
            C_CHAR = ValueLayout.JAVA_BYTE;
            C_SHORT = ValueLayout.JAVA_SHORT;
            C_INT = ValueLayout.JAVA_INT;
            C_LONG_LONG = ValueLayout.JAVA_LONG;
            C_FLOAT = ValueLayout.JAVA_FLOAT;
            C_DOUBLE = ValueLayout.JAVA_DOUBLE;
            C_LONG = ValueLayout.JAVA_INT;  // Windows 上 C long 是 32 位
            C_LONG_DOUBLE = ValueLayout.JAVA_DOUBLE;
            C_POINTER = ValueLayout.ADDRESS
                    .withTargetLayout(MemoryLayout.sequenceLayout(Long.MAX_VALUE, ValueLayout.JAVA_BYTE));
        }
    }
    
    /**
     * 解析 Java 版本号
     */
    private static int parseJavaVersion(String version) {
        try {
            // 处理类似 "21", "21.0.1", "22-ea" 等格式
            String[] parts = version.split("[.\\-+]");
            return Integer.parseInt(parts[0]);
        } catch (Exception e) {
            // 默认假设是 Java 21
            return 21;
        }
    }
    
    /**
     * 初始化方法句柄
     */
    private static void initMethodHandles() {
        try {
            MethodHandles.Lookup lookup = MethodHandles.publicLookup();
            
            if (IS_JAVA_22_OR_LATER) {
                // Java 22+: getString(long) 和 setString(long, String)
                getStringHandle = lookup.findVirtual(
                    MemorySegment.class, 
                    "getString", 
                    MethodType.methodType(String.class, long.class)
                );
                setStringHandle = lookup.findVirtual(
                    MemorySegment.class, 
                    "setString", 
                    MethodType.methodType(void.class, long.class, String.class)
                );
            } else {
                // Java 21: getUtf8String(long) 和 setUtf8String(long, String)
                getStringHandle = lookup.findVirtual(
                    MemorySegment.class, 
                    "getUtf8String", 
                    MethodType.methodType(String.class, long.class)
                );
                setStringHandle = lookup.findVirtual(
                    MemorySegment.class, 
                    "setUtf8String", 
                    MethodType.methodType(void.class, long.class, String.class)
                );
            }
        } catch (NoSuchMethodException | IllegalAccessException e) {
            throw new RuntimeException("Failed to initialize FFM compatibility layer", e);
        }
    }
    
    /**
     * 从 MemorySegment 读取 UTF-8 字符串
     * 
     * @param segment 内存段
     * @param offset 偏移量
     * @return 读取的字符串
     */
    public static String getString(MemorySegment segment, long offset) {
        try {
            return (String) getStringHandle.invokeExact(segment, offset);
        } catch (Throwable e) {
            throw new RuntimeException("Failed to get string from segment", e);
        }
    }
    
    /**
     * 向 MemorySegment 写入 UTF-8 字符串
     * 
     * @param segment 内存段
     * @param offset 偏移量
     * @param value 要写入的字符串
     */
    public static void setString(MemorySegment segment, long offset, String value) {
        try {
            setStringHandle.invokeExact(segment, offset, value);
        } catch (Throwable e) {
            throw new RuntimeException("Failed to set string to segment", e);
        }
    }
    
    /**
     * 获取检测到的 Java 版本
     */
    public static int getJavaVersion() {
        return JAVA_VERSION;
    }
    
    /**
     * 是否为 Java 22 或更高版本
     */
    public static boolean isJava22OrLater() {
        return IS_JAVA_22_OR_LATER;
    }
    
    /**
     * 获取兼容层状态信息
     */
    public static String getStatus() {
        return String.format(
            "FFMCompat: Java %d, using %s API",
            JAVA_VERSION,
            IS_JAVA_22_OR_LATER ? "Java 22+ (getString/setString)" : "Java 21 (getUtf8String/setUtf8String)"
        );
    }
    
    // ========================================================================
    // 数组分配和访问的兼容方法
    // ========================================================================
    
    /**
     * 分配 short 数组
     * 在 Java 21 和 22 中 API 相同，但作为统一入口点
     */
    public static MemorySegment allocateShortArray(Arena arena, int count) {
        return arena.allocate(MemoryLayout.sequenceLayout(count, ValueLayout.JAVA_SHORT));
    }
    
    /**
     * 分配 int 数组
     */
    public static MemorySegment allocateIntArray(Arena arena, int count) {
        return arena.allocate(MemoryLayout.sequenceLayout(count, ValueLayout.JAVA_INT));
    }
    
    /**
     * 分配 long 数组
     */
    public static MemorySegment allocateLongArray(Arena arena, int count) {
        return arena.allocate(MemoryLayout.sequenceLayout(count, ValueLayout.JAVA_LONG));
    }
    
    /**
     * 设置 short 数组元素
     */
    public static void setShortAt(MemorySegment segment, long index, short value) {
        segment.setAtIndex(ValueLayout.JAVA_SHORT, index, value);
    }
    
    /**
     * 获取 short 数组元素
     */
    public static short getShortAt(MemorySegment segment, long index) {
        return segment.getAtIndex(ValueLayout.JAVA_SHORT, index);
    }
    
    /**
     * 设置 int 数组元素
     */
    public static void setIntAt(MemorySegment segment, long index, int value) {
        segment.setAtIndex(ValueLayout.JAVA_INT, index, value);
    }
    
    /**
     * 获取 int 数组元素
     */
    public static int getIntAt(MemorySegment segment, long index) {
        return segment.getAtIndex(ValueLayout.JAVA_INT, index);
    }
    
    /**
     * 设置 long 数组元素
     */
    public static void setLongAt(MemorySegment segment, long index, long value) {
        segment.setAtIndex(ValueLayout.JAVA_LONG, index, value);
    }
    
    /**
     * 获取 long 数组元素
     */
    public static long getLongAt(MemorySegment segment, long index) {
        return segment.getAtIndex(ValueLayout.JAVA_LONG, index);
    }
    
    /**
     * 重新解释内存段大小
     * Java 21 和 22 API 相同，但作为统一入口点
     */
    public static MemorySegment reinterpret(MemorySegment segment, long newSize) {
        return segment.reinterpret(newSize);
    }
    
    /**
     * 分配 UTF-8 字符串
     * 兼容 Java 21 和 22 的 API 差异
     * 
     * @param arena Arena 实例
     * @param str 要分配的字符串
     * @return 包含 null 终止符的 UTF-8 字符串内存段
     */
    public static MemorySegment allocateString(Arena arena, String str) {
        if (str == null) {
            str = "";
        }
        byte[] bytes = str.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        // 分配 bytes.length + 1 以包含 null 终止符
        MemorySegment segment = arena.allocate(bytes.length + 1);
        segment.copyFrom(MemorySegment.ofArray(bytes));
        segment.set(ValueLayout.JAVA_BYTE, bytes.length, (byte) 0);
        return segment;
    }
    
    // ========================================================================
    // SymbolLookup 兼容方法
    // ========================================================================
    
    /**
     * 查找符号并抛出异常（如果未找到）
     * 兼容 Java 21 和 22 的 API 差异：
     * - Java 22+: SymbolLookup.findOrThrow(String)
     * - Java 21: SymbolLookup.find(String).orElseThrow()
     * 
     * @param lookup SymbolLookup 实例
     * @param name 符号名称
     * @return 符号的内存段
     * @throws NoSuchElementException 如果符号未找到
     */
    public static MemorySegment findOrThrow(SymbolLookup lookup, String name) {
        return lookup.find(name).orElseThrow(() -> 
            new java.util.NoSuchElementException("Symbol not found: " + name));
    }
}
