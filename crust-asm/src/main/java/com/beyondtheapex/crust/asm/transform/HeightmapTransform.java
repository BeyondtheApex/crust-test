package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * Heightmap ASM 变换 — 将高度图的更新和查询全部委托给 native。
 *
 * <h2>变换内容</h2>
 * <ol>
 *   <li>添加 {@code ba_crust$nativeType} (int) 字段</li>
 *   <li>实现 {@code ICrustHeightmap} 接口 (getChunk, getNativeType)</li>
 *   <li>在构造函数中从 Types 参数计算并存储 nativeType</li>
 *   <li>拦截 {@code update()} → 委托 HeightmapHook (no-op)</li>
 *   <li>拦截 {@code getFirstAvailable(int, int)} → 从 native 读取</li>
 *   <li>拦截 static {@code primeHeightmaps()} → 调用 native recalculate</li>
 * </ol>
 *
 * <h2>Types ordinal → native 类型索引</h2>
 * <pre>
 *   0 WORLD_SURFACE_WG         → 0
 *   1 WORLD_SURFACE            → 0
 *   2 OCEAN_FLOOR_WG           → 2
 *   3 OCEAN_FLOOR              → 2
 *   4 MOTION_BLOCKING          → 1
 *   5 MOTION_BLOCKING_NO_LEAVES → 3
 * </pre>
 */
@TransformTarget(
    targetClass = "net/minecraft/world/level/levelgen/Heightmap",
    requiredMethods = {
        "update;(IIILnet/minecraft/world/level/block/state/BlockState;)Z",
        "getFirstAvailable;(II)I"
    },
    optionalMethods = {
        "primeHeightmaps;(Lnet/minecraft/world/level/chunk/ChunkAccess;Ljava/util/Set;)V",
        "getRawData;()[J"
    },
    description = "高度图 native 替换"
)
public class HeightmapTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/world/level/levelgen/Heightmap";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/HeightmapHook";
    private static final String IFACE = "com/beyondtheapex/crust/mc/api/ICrustHeightmap";

    // 字段
    private static final String FIELD_NATIVE_TYPE = "ba_crust$nativeType";
    private static final String FIELD_HM_SEGMENT = "ba_crust$heightmapSegment";
    private static final String MEMORY_SEGMENT_DESC = "Ljava/lang/foreign/MemorySegment;";

    // 原始字段
    private static final String CHUNK_FIELD = "chunk";
    private static final String CHUNK_DESC = "Lnet/minecraft/world/level/chunk/ChunkAccess;";

    // Types 内部名
    private static final String TYPES_CLASS = "net/minecraft/world/level/levelgen/Heightmap$Types";
    private static final String TYPES_DESC = "L" + TYPES_CLASS + ";";

    // BlockState
    private static final String BLOCK_STATE = "Lnet/minecraft/world/level/block/state/BlockState;";

    // 方法描述符
    private static final String DESC_UPDATE = "(III" + BLOCK_STATE + ")Z";
    private static final String DESC_GET_FIRST = "(II)I";
    private static final String DESC_PRIME = "(Lnet/minecraft/world/level/chunk/ChunkAccess;Ljava/util/Set;)V";
    private static final String DESC_GET_RAW_DATA = "()[J";

    @Override
    public void transform(ClassNode classNode) {
        addField(classNode);
        addInterface(classNode);
        generateBridgeMethods(classNode);
        injectConstructorInit(classNode);
        injectHooks(classNode);
    }

    // ========================================================================
    // 1. 添加字段
    // ========================================================================

    private void addField(ClassNode classNode) {
        classNode.fields.add(new FieldNode(
            Opcodes.ACC_PRIVATE, FIELD_NATIVE_TYPE, "I", null, -1
        ));
        classNode.fields.add(new FieldNode(
            Opcodes.ACC_PRIVATE, FIELD_HM_SEGMENT, MEMORY_SEGMENT_DESC, null, null
        ));
    }

    // ========================================================================
    // 2. 实现 ICrustHeightmap 接口
    // ========================================================================

    private void addInterface(ClassNode classNode) {
        if (!classNode.interfaces.contains(IFACE)) {
            classNode.interfaces.add(IFACE);
        }
    }

    // ========================================================================
    // 3. 生成 ICrustHeightmap 桥接方法
    // ========================================================================

    private void generateBridgeMethods(ClassNode classNode) {
        // ba_crust$getChunk() → return this.chunk;
        {
            MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC,
                "ba_crust$getChunk", "()" + CHUNK_DESC, null, null);
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
            m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CHUNK_FIELD, CHUNK_DESC));
            m.instructions.add(new InsnNode(Opcodes.ARETURN));
            m.maxStack = 1;
            m.maxLocals = 1;
            classNode.methods.add(m);
        }

        // ba_crust$getNativeType() → return this.ba_crust$nativeType;
        {
            MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC,
                "ba_crust$getNativeType", "()I", null, null);
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
            m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, FIELD_NATIVE_TYPE, "I"));
            m.instructions.add(new InsnNode(Opcodes.IRETURN));
            m.maxStack = 1;
            m.maxLocals = 1;
            classNode.methods.add(m);
        }

        // ba_crust$getHeightmapSegment() → return this.ba_crust$heightmapSegment;
        {
            MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC,
                "ba_crust$getHeightmapSegment", "()" + MEMORY_SEGMENT_DESC, null, null);
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
            m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, FIELD_HM_SEGMENT, MEMORY_SEGMENT_DESC));
            m.instructions.add(new InsnNode(Opcodes.ARETURN));
            m.maxStack = 1;
            m.maxLocals = 1;
            classNode.methods.add(m);
        }

        // ba_crust$setHeightmapSegment(MemorySegment) → this.ba_crust$heightmapSegment = arg;
        {
            MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC,
                "ba_crust$setHeightmapSegment", "(" + MEMORY_SEGMENT_DESC + ")V", null, null);
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 1));
            m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, FIELD_HM_SEGMENT, MEMORY_SEGMENT_DESC));
            m.instructions.add(new InsnNode(Opcodes.RETURN));
            m.maxStack = 2;
            m.maxLocals = 2;
            classNode.methods.add(m);
        }
    }

    // ========================================================================
    // 4. 在构造函数中初始化 nativeType
    // ========================================================================

    /**
     * Heightmap(ChunkAccess, Types) 构造函数：
     * 在最后一个 RETURN 前插入:
     *   this.ba_crust$nativeType = mapTypeOrdinal(type.ordinal())
     *
     * 映射通过 lookup table 实现 (inline switch):
     *   ordinal 0,1 → 0; 2,3 → 2; 4 → 1; 5 → 3; else → -1
     */
    private void injectConstructorInit(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (!"<init>".equals(method.name)) continue;
            if (!method.desc.contains(TYPES_CLASS)) continue;

            InsnList init = new InsnList();

            // this.ba_crust$nativeType = TYPE_MAP[type.ordinal()]
            // 用 TABLESWITCH 实现映射
            init.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this

            // type.ordinal()  — type 是构造函数参数 2
            init.add(new VarInsnNode(Opcodes.ALOAD, 2));
            init.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL,
                TYPES_CLASS, "ordinal", "()I", false));

            // switch(ordinal) { 0→0, 1→0, 2→2, 3→2, 4→1, 5→3, default→-1 }
            LabelNode l0 = new LabelNode();
            LabelNode l1 = new LabelNode();
            LabelNode l2 = new LabelNode();
            LabelNode l3 = new LabelNode();
            LabelNode l4 = new LabelNode();
            LabelNode l5 = new LabelNode();
            LabelNode lDefault = new LabelNode();
            LabelNode lEnd = new LabelNode();

            init.add(new TableSwitchInsnNode(0, 5, lDefault,
                l0, l1, l2, l3, l4, l5));

            // case 0 (WORLD_SURFACE_WG): push 0
            init.add(l0);
            init.add(new InsnNode(Opcodes.ICONST_0));
            init.add(new JumpInsnNode(Opcodes.GOTO, lEnd));

            // case 1 (WORLD_SURFACE): push 0
            init.add(l1);
            init.add(new InsnNode(Opcodes.ICONST_0));
            init.add(new JumpInsnNode(Opcodes.GOTO, lEnd));

            // case 2 (OCEAN_FLOOR_WG): push 2
            init.add(l2);
            init.add(new InsnNode(Opcodes.ICONST_2));
            init.add(new JumpInsnNode(Opcodes.GOTO, lEnd));

            // case 3 (OCEAN_FLOOR): push 2
            init.add(l3);
            init.add(new InsnNode(Opcodes.ICONST_2));
            init.add(new JumpInsnNode(Opcodes.GOTO, lEnd));

            // case 4 (MOTION_BLOCKING): push 1
            init.add(l4);
            init.add(new InsnNode(Opcodes.ICONST_1));
            init.add(new JumpInsnNode(Opcodes.GOTO, lEnd));

            // case 5 (MOTION_BLOCKING_NO_LEAVES): push 3
            init.add(l5);
            init.add(new InsnNode(Opcodes.ICONST_3));
            init.add(new JumpInsnNode(Opcodes.GOTO, lEnd));

            // default: push -1
            init.add(lDefault);
            init.add(new InsnNode(Opcodes.ICONST_M1));

            init.add(lEnd);
            init.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, FIELD_NATIVE_TYPE, "I"));

            // 在最后一个 RETURN 前插入
            AbstractInsnNode lastReturn = null;
            for (AbstractInsnNode insn = method.instructions.getLast(); insn != null; insn = insn.getPrevious()) {
                if (insn.getOpcode() == Opcodes.RETURN) { lastReturn = insn; break; }
            }
            if (lastReturn != null) {
                method.instructions.insertBefore(lastReturn, init);
            }
        }
    }

    // ========================================================================
    // 5. 在方法头部注入 Hook 调用
    // ========================================================================

    private void injectHooks(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "update", DESC_UPDATE)) {
                injectUpdateHook(method);
            } else if (matches(method, "getFirstAvailable", DESC_GET_FIRST)) {
                injectGetFirstAvailableHook(method);
            } else if (matches(method, "primeHeightmaps", DESC_PRIME)) {
                injectPrimeHeightmapsHook(method);
            } else if (matches(method, "getRawData", DESC_GET_RAW_DATA)) {
                injectGetRawDataHook(method);
            }
        }
    }

    /**
     * update(int x, int y, int z, BlockState) → boolean
     *
     * <pre>
     *   Boolean result = HeightmapHook.update(this, x, y, z, state);
     *   if (result != null) return result.booleanValue();
     * </pre>
     */
    private void injectUpdateHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));  // this
        patch.add(new VarInsnNode(Opcodes.ILOAD, 1));   // x
        patch.add(new VarInsnNode(Opcodes.ILOAD, 2));   // y
        patch.add(new VarInsnNode(Opcodes.ILOAD, 3));   // z
        patch.add(new VarInsnNode(Opcodes.ALOAD, 4));   // state
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "update",
            "(Ljava/lang/Object;IIILjava/lang/Object;)Ljava/lang/Boolean;", false));
        patch.add(new InsnNode(Opcodes.DUP));
        LabelNode continueVanilla = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IFNULL, continueVanilla));
        patch.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL,
            "java/lang/Boolean", "booleanValue", "()Z", false));
        patch.add(new InsnNode(Opcodes.IRETURN));
        patch.add(continueVanilla);
        patch.add(new InsnNode(Opcodes.POP));
        method.instructions.insert(patch);
    }

    /**
     * getFirstAvailable(int x, int z) → int
     *
     * <pre>
     *   Integer result = HeightmapHook.getFirstAvailable(this, x, z);
     *   if (result != null) return result.intValue();
     * </pre>
     */
    private void injectGetFirstAvailableHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));  // this
        patch.add(new VarInsnNode(Opcodes.ILOAD, 1));   // x
        patch.add(new VarInsnNode(Opcodes.ILOAD, 2));   // z
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "getFirstAvailable",
            "(Ljava/lang/Object;II)Ljava/lang/Integer;", false));
        patch.add(new InsnNode(Opcodes.DUP));
        LabelNode continueVanilla = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IFNULL, continueVanilla));
        patch.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL,
            "java/lang/Integer", "intValue", "()I", false));
        patch.add(new InsnNode(Opcodes.IRETURN));
        patch.add(continueVanilla);
        patch.add(new InsnNode(Opcodes.POP));
        method.instructions.insert(patch);
    }

    /**
     * static primeHeightmaps(ChunkAccess, Set&lt;Types&gt;) → void
     *
     * <pre>
     *   if (HeightmapHook.primeHeightmaps(chunk, types)) return;
     * </pre>
     */
    private void injectPrimeHeightmapsHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));  // chunk (static 方法，参数从0开始)
        patch.add(new VarInsnNode(Opcodes.ALOAD, 1));  // types
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "primeHeightmaps",
            "(Ljava/lang/Object;Ljava/lang/Object;)Z", false));
        LabelNode continueVanilla = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IFEQ, continueVanilla));
        patch.add(new InsnNode(Opcodes.RETURN));
        patch.add(continueVanilla);
        method.instructions.insert(patch);
    }

    /**
     * getRawData() → long[]
     *
     * <pre>
     *   long[] result = HeightmapHook.getRawData(this);
     *   if (result != null) return result;
     * </pre>
     */
    private void injectGetRawDataHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));  // this
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "getRawData",
            "(Ljava/lang/Object;)[J", false));
        patch.add(new InsnNode(Opcodes.DUP));
        LabelNode continueVanilla = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IFNULL, continueVanilla));
        patch.add(new InsnNode(Opcodes.ARETURN));
        patch.add(continueVanilla);
        patch.add(new InsnNode(Opcodes.POP));
        method.instructions.insert(patch);
    }
}
