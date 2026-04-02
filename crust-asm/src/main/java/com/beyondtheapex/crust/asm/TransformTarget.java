package com.beyondtheapex.crust.asm;

import java.lang.annotation.*;

/**
 * 声明一个 ASM 变换的目标类和方法。
 * 用于自动检测注入点可用性。
 */
@Retention(RetentionPolicy.RUNTIME)
@Target(ElementType.TYPE)
public @interface TransformTarget {

    /** 目标类的内部名（如 "net/minecraft/world/level/chunk/LevelChunkSection"） */
    String targetClass();

    /**
     * 必须存在的方法描述符列表。
     * 格式: "methodName;methodDescriptor"
     * 例: "getBlockState;(III)Lnet/minecraft/world/level/block/state/BlockState;"
     * 如果任一缺失，变换将被跳过并发出警告。
     */
    String[] requiredMethods() default {};

    /**
     * 可选的方法描述符列表（格式同上）。
     * 缺失时变换仍可应用，但会记录 info。
     */
    String[] optionalMethods() default {};

    /** 变换的人类可读描述 */
    String description() default "";
}
