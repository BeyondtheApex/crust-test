package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;
import org.objectweb.asm.tree.*;

/**
 * LevelChunkSection ASM 变换 — Phase 1 核心数据路径
 *
 * <p>替代原 LevelChunkSectionMixin，将 Section 的方块/流体/生物群系/序列化
 * 全部重定向到 Crust C++ 后端。</p>
 *
 * <h2>变换内容</h2>
 * <ol>
 *   <li>添加字段 {@code ba_crust$core : SectionCore}</li>
 *   <li>实现接口 {@code ICrustSection} + {@code SectionCoreHolder}</li>
 *   <li>生成 ICrustSection 的 10 个委托方法</li>
 *   <li>生成 SectionCoreHolder.ba_crust$getCore()</li>
 *   <li>在构造函数末尾初始化 core 字段</li>
 *   <li>在 12 个方法头部注入 hook 调用</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/world/level/chunk/LevelChunkSection",
    requiredMethods = {
        "getBlockState;(III)Lnet/minecraft/world/level/block/state/BlockState;",
        "setBlockState;(IIILnet/minecraft/world/level/block/state/BlockState;Z)Lnet/minecraft/world/level/block/state/BlockState;",
        "getFluidState;(III)Lnet/minecraft/world/level/material/FluidState;",
    },
    optionalMethods = {
        "getNoiseBiome;(III)Lnet/minecraft/core/Holder;",
        "fillBiomesFromNoise;(Lnet/minecraft/world/level/biome/BiomeResolver;Lnet/minecraft/world/level/biome/Climate$Sampler;III)V",
        "getBiomes;()Lnet/minecraft/world/level/chunk/PalettedContainerRO;",
        "readBiomes;(Lnet/minecraft/network/FriendlyByteBuf;)V",
        "getSerializedSize;()I",
        "write;(Lnet/minecraft/network/FriendlyByteBuf;)V",
        "recalcBlockCounts;()V",
        "maybeHas;(Ljava/util/function/Predicate;)Z",
        "read;(Lnet/minecraft/network/FriendlyByteBuf;)V",
    },
    description = "Section block/fluid/biome/serialization 拦截"
)
public class SectionTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/world/level/chunk/LevelChunkSection";
    private static final String CORE_FIELD = "ba_crust$core";
    private static final String CORE_TYPE = "com/beyondtheapex/crust/mc/core/SectionCore";
    private static final String CORE_DESC = "L" + CORE_TYPE + ";";
    private static final String ICRUST_SECTION = "com/beyondtheapex/crust/mc/api/ICrustSection";
    private static final String CORE_HOLDER = "com/beyondtheapex/crust/mc/hook/SectionHook$SectionCoreHolder";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/SectionHook";
    private static final String MEMORY_SEGMENT = "java/lang/foreign/MemorySegment";
    private static final String MEMORY_SEGMENT_DESC = "L" + MEMORY_SEGMENT + ";";
    private static final String IDMAP = "net/minecraft/core/IdMap";
    private static final String IDMAP_DESC = "L" + IDMAP + ";";

    @Override
    public void transform(ClassNode classNode) {
        addCoreField(classNode);
        addInterfaces(classNode);
        initCoreInConstructors(classNode);
        generateCoreGetter(classNode);
        generateICrustSectionMethods(classNode);
        injectHooks(classNode);
    }

    // ========================================================================
    // 1. 添加 SectionCore 字段
    // ========================================================================

    private void addCoreField(ClassNode classNode) {
        classNode.fields.add(new FieldNode(
            Opcodes.ACC_PRIVATE, CORE_FIELD, CORE_DESC, null, null
        ));
    }

    // ========================================================================
    // 2. 添加接口
    // ========================================================================

    private void addInterfaces(ClassNode classNode) {
        if (!classNode.interfaces.contains(ICRUST_SECTION)) {
            classNode.interfaces.add(ICRUST_SECTION);
        }
        if (!classNode.interfaces.contains(CORE_HOLDER)) {
            classNode.interfaces.add(CORE_HOLDER);
        }
    }

    // ========================================================================
    // 3. 在所有构造函数末尾初始化 core = new SectionCore()
    // ========================================================================

    private void initCoreInConstructors(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (!"<init>".equals(method.name)) continue;
            InsnList init = new InsnList();
            init.add(new VarInsnNode(Opcodes.ALOAD, 0));
            init.add(new TypeInsnNode(Opcodes.NEW, CORE_TYPE));
            init.add(new InsnNode(Opcodes.DUP));
            init.add(new MethodInsnNode(Opcodes.INVOKESPECIAL, CORE_TYPE, "<init>", "()V", false));
            init.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, CORE_FIELD, CORE_DESC));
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
    // 4. 生成 SectionCoreHolder.ba_crust$getCore()
    // ========================================================================

    private void generateCoreGetter(ClassNode classNode) {
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, "ba_crust$getCore", "()" + CORE_DESC, null, null);
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CORE_FIELD, CORE_DESC));
        m.instructions.add(new InsnNode(Opcodes.ARETURN));
        m.maxStack = 1;
        m.maxLocals = 1;
        classNode.methods.add(m);
    }

    // ========================================================================
    // 5. 生成 ICrustSection 的委托方法 (placeholder — 在下方追加)
    // ========================================================================

    private void generateICrustSectionMethods(ClassNode classNode) {
        // 1. ba_crust$bindDirectWithCoords(MemorySegment, MemorySegment, int, int, int, int)V
        genDelegateVoid(classNode, "ba_crust$bindDirectWithCoords",
            "(" + MEMORY_SEGMENT_DESC + MEMORY_SEGMENT_DESC + "IIII)V",
            "bindDirectWithCoords",
            "(" + MEMORY_SEGMENT_DESC + MEMORY_SEGMENT_DESC + "IIII)V",
            new int[]{1, 2, 3, 4, 5, 6},
            new int[]{Opcodes.ALOAD, Opcodes.ALOAD, Opcodes.ILOAD, Opcodes.ILOAD, Opcodes.ILOAD, Opcodes.ILOAD});

        // 2. ba_crust$bindDirect(MemorySegment)V
        genDelegateVoid(classNode, "ba_crust$bindDirect",
            "(" + MEMORY_SEGMENT_DESC + ")V",
            "bindDirect", "(" + MEMORY_SEGMENT_DESC + ")V",
            new int[]{1}, new int[]{Opcodes.ALOAD});

        // 3. ba_crust$setBiomeIdMap(IdMap)V
        genDelegateVoid(classNode, "ba_crust$setBiomeIdMap",
            "(" + IDMAP_DESC + ")V",
            "setBiomeIdMap", "(" + IDMAP_DESC + ")V",
            new int[]{1}, new int[]{Opcodes.ALOAD});

        // 4. ba_crust$isBound()Z
        genDelegateReturn(classNode, "ba_crust$isBound", "()Z",
            "isBound", "()Z", Opcodes.IRETURN);

        // 5. ba_crust$release()V
        genDelegateVoid(classNode, "ba_crust$release", "()V",
            "release", "()V", new int[]{}, new int[]{});

        // 6. ba_crust$syncCountersFromCore()V — calls core.syncCountersFromCore(),
        //    then writes nonEmptyBlockCount / tickingBlockCount / tickingFluidCount fields
        generateSyncCountersMethod(classNode);

        // 7. ba_crust$syncBiomesToCpp()V
        genDelegateVoid(classNode, "ba_crust$syncBiomesToCpp", "()V",
            "syncBiomesToCpp", "()V", new int[]{}, new int[]{});

        // 8. ba_crust$getDirectPointer()MemorySegment
        genDelegateReturn(classNode, "ba_crust$getDirectPointer",
            "()" + MEMORY_SEGMENT_DESC,
            "getDirectPointer", "()" + MEMORY_SEGMENT_DESC, Opcodes.ARETURN);

        // 9. ba_crust$getWorldId()I
        genDelegateReturn(classNode, "ba_crust$getWorldId", "()I",
            "getWorldId", "()I", Opcodes.IRETURN);

        // 10. ba_crust$getCoords()[I
        genDelegateReturn(classNode, "ba_crust$getCoords", "()[I",
            "getCoords", "()[I", Opcodes.ARETURN);

        // 11. ba_crust$isBulkMode()Z
        genDelegateReturn(classNode, "ba_crust$isBulkMode", "()Z",
            "isBulkMode", "()Z", Opcodes.IRETURN);

        // 12. ba_crust$setBulkMode(Z)V
        genDelegateVoid(classNode, "ba_crust$setBulkMode",
            "(Z)V",
            "setBulkMode", "(Z)V",
            new int[]{1}, new int[]{Opcodes.ILOAD});

        // 13. ba_crust$writeBiomesNative(ByteBuf)I
        generateWriteBiomesNativeDelegate(classNode);

        // 14. ba_crust$getBiomesNativeSerializedSize()I
        genDelegateReturn(classNode, "ba_crust$getBiomesNativeSerializedSize", "()I",
            "getBiomesNativeSerializedSize", "()I", Opcodes.IRETURN);
    }

    // -- 生成 void 委托方法: this.core.xxxx(args) --
    private void genDelegateVoid(ClassNode cn, String name, String desc,
                                 String coreName, String coreDesc,
                                 int[] argSlots, int[] argOpcodes) {
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, name, desc, null, null);
        // if (core == null) return;
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CORE_FIELD, CORE_DESC));
        m.instructions.add(new InsnNode(Opcodes.DUP));
        LabelNode skip = new LabelNode();
        m.instructions.add(new JumpInsnNode(Opcodes.IFNONNULL, skip));
        m.instructions.add(new InsnNode(Opcodes.POP));
        m.instructions.add(new InsnNode(Opcodes.RETURN));
        m.instructions.add(skip);
        // core on stack, call core.method(args)
        for (int i = 0; i < argSlots.length; i++) {
            m.instructions.add(new VarInsnNode(argOpcodes[i], argSlots[i]));
        }
        m.instructions.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL, CORE_TYPE, coreName, coreDesc, false));
        m.instructions.add(new InsnNode(Opcodes.RETURN));
        m.maxStack = 2 + argSlots.length;
        m.maxLocals = computeMaxLocals(desc);
        cn.methods.add(m);
    }

    // -- 生成有返回值的委托方法: return this.core.xxxx() --
    private void genDelegateReturn(ClassNode cn, String name, String desc,
                                   String coreName, String coreDesc, int returnOp) {
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, name, desc, null, null);
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CORE_FIELD, CORE_DESC));
        m.instructions.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL, CORE_TYPE, coreName, coreDesc, false));
        m.instructions.add(new InsnNode(returnOp));
        m.maxStack = 2;
        m.maxLocals = 1;
        cn.methods.add(m);
    }

    // -- 生成 writeBiomesNative 委托: return this.core.writeBiomesNative(buf) --
    private void generateWriteBiomesNativeDelegate(ClassNode classNode) {
        String BYTEBUF_DESC = "Lio/netty/buffer/ByteBuf;";
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, "ba_crust$writeBiomesNative",
            "(" + BYTEBUF_DESC + ")I", null, null);
        // if (core == null) return -1;
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CORE_FIELD, CORE_DESC));
        m.instructions.add(new InsnNode(Opcodes.DUP));
        LabelNode skip = new LabelNode();
        m.instructions.add(new JumpInsnNode(Opcodes.IFNONNULL, skip));
        m.instructions.add(new InsnNode(Opcodes.POP));
        m.instructions.add(new InsnNode(Opcodes.ICONST_M1));
        m.instructions.add(new InsnNode(Opcodes.IRETURN));
        m.instructions.add(skip);
        // core.writeBiomesNative(buf)
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 1));
        m.instructions.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL, CORE_TYPE,
            "writeBiomesNative", "(" + BYTEBUF_DESC + ")I", false));
        m.instructions.add(new InsnNode(Opcodes.IRETURN));
        m.maxStack = 3;
        m.maxLocals = 2;
        classNode.methods.add(m);
    }

    // -- syncCountersFromCore 特殊方法：调用 core 获取 short[] 并写回原版字段 --
    private void generateSyncCountersMethod(ClassNode classNode) {
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, "ba_crust$syncCountersFromCore", "()V", null, null);
        // short[] counters = core.syncCountersFromCore(); if (counters == null) return;
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CORE_FIELD, CORE_DESC));
        LabelNode skip = new LabelNode();
        m.instructions.add(new InsnNode(Opcodes.DUP));
        m.instructions.add(new JumpInsnNode(Opcodes.IFNONNULL, skip));
        m.instructions.add(new InsnNode(Opcodes.POP));
        m.instructions.add(new InsnNode(Opcodes.RETURN));
        m.instructions.add(skip);
        // core on stack, call syncCountersFromCore
        m.instructions.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL, CORE_TYPE, "syncCountersFromCore", "()[S", false));
        m.instructions.add(new InsnNode(Opcodes.DUP));
        LabelNode noResult = new LabelNode();
        m.instructions.add(new JumpInsnNode(Opcodes.IFNULL, noResult));
        // store into fields: this.nonEmptyBlockCount = counters[0]
        m.instructions.add(new VarInsnNode(Opcodes.ASTORE, 1));
        writeCounterField(m, 1, 0, "nonEmptyBlockCount");
        writeCounterField(m, 1, 1, "tickingBlockCount");
        writeCounterField(m, 1, 2, "tickingFluidCount");
        m.instructions.add(new InsnNode(Opcodes.RETURN));
        m.instructions.add(noResult);
        m.instructions.add(new InsnNode(Opcodes.POP));
        m.instructions.add(new InsnNode(Opcodes.RETURN));
        m.maxStack = 4;
        m.maxLocals = 2;
        classNode.methods.add(m);
    }

    // this.fieldName = (short) counters[index]
    private void writeCounterField(MethodNode m, int arrayLocal, int index, String fieldName) {
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, arrayLocal)); // counters
        m.instructions.add(new IntInsnNode(Opcodes.BIPUSH, index));
        m.instructions.add(new InsnNode(Opcodes.SALOAD));
        m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, fieldName, "S"));
    }

    private static int computeMaxLocals(String desc) {
        Type[] args = Type.getArgumentTypes(desc);
        int locals = 1; // this
        for (Type arg : args) locals += arg.getSize();
        return locals;
    }

    // ========================================================================
    // 6. 在方法头部注入 Hook 调用 (placeholder — 在下方追加)
    // ========================================================================

    // 目标方法描述符常量
    private static final String DESC_GET_BLOCK_STATE = "(III)Lnet/minecraft/world/level/block/state/BlockState;";
    private static final String DESC_GET_FLUID_STATE = "(III)Lnet/minecraft/world/level/material/FluidState;";
    private static final String DESC_SET_BLOCK_STATE = "(IIILnet/minecraft/world/level/block/state/BlockState;Z)Lnet/minecraft/world/level/block/state/BlockState;";
    private static final String DESC_GET_NOISE_BIOME = "(III)Lnet/minecraft/core/Holder;";
    private static final String DESC_FILL_BIOMES = "(Lnet/minecraft/world/level/biome/BiomeResolver;Lnet/minecraft/world/level/biome/Climate$Sampler;III)V";
    private static final String DESC_GET_SERIALIZED_SIZE = "()I";
    private static final String DESC_WRITE = "(Lnet/minecraft/network/FriendlyByteBuf;)V";
    private static final String DESC_RECALC = "()V";
    private static final String DESC_MAYBE_HAS = "(Ljava/util/function/Predicate;)Z";
    private static final String DESC_READ = "(Lnet/minecraft/network/FriendlyByteBuf;)V";
    private static final String DESC_GET_BIOMES = "()Lnet/minecraft/world/level/chunk/PalettedContainerRO;";
    private static final String DESC_READ_BIOMES = "(Lnet/minecraft/network/FriendlyByteBuf;)V";

    private void injectHooks(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "getBlockState", DESC_GET_BLOCK_STATE)) {
                injectObjectHook(method,
                    "getBlockState",
                    "(L" + TARGET + ";III)Lnet/minecraft/world/level/block/state/BlockState;",
                    3, new int[]{
                        Opcodes.ILOAD, 1, Opcodes.ILOAD, 2, Opcodes.ILOAD, 3
                    }, Opcodes.ARETURN);
            } else if (matches(method, "getFluidState", DESC_GET_FLUID_STATE)) {
                injectObjectHook(method,
                    "getFluidState",
                    "(L" + TARGET + ";III)Lnet/minecraft/world/level/material/FluidState;",
                    3, new int[]{
                        Opcodes.ILOAD, 1, Opcodes.ILOAD, 2, Opcodes.ILOAD, 3
                    }, Opcodes.ARETURN);
            } else if (matches(method, "setBlockState", DESC_SET_BLOCK_STATE)) {
                injectObjectHook(method,
                    "setBlockState",
                    "(L" + TARGET + ";IIILnet/minecraft/world/level/block/state/BlockState;Z)"
                        + "Lnet/minecraft/world/level/block/state/BlockState;",
                    5, new int[]{
                        Opcodes.ILOAD, 1, Opcodes.ILOAD, 2, Opcodes.ILOAD, 3,
                        Opcodes.ALOAD, 4, Opcodes.ILOAD, 5
                    }, Opcodes.ARETURN);
            } else if (matches(method, "getNoiseBiome", DESC_GET_NOISE_BIOME)) {
                injectObjectHook(method,
                    "getNoiseBiome",
                    "(L" + TARGET + ";III)Lnet/minecraft/core/Holder;",
                    3, new int[]{
                        Opcodes.ILOAD, 1, Opcodes.ILOAD, 2, Opcodes.ILOAD, 3
                    }, Opcodes.ARETURN);
            } else if (matches(method, "fillBiomesFromNoise", DESC_FILL_BIOMES)) {
                injectBooleanCancelHook(method,
                    "fillBiomesFromNoise",
                    "(L" + TARGET
                        + ";Lnet/minecraft/world/level/biome/BiomeResolver;"
                        + "Lnet/minecraft/world/level/biome/Climate$Sampler;"
                        + "III)Z",
                    5, new int[]{
                        Opcodes.ALOAD, 1, Opcodes.ALOAD, 2,
                        Opcodes.ILOAD, 3, Opcodes.ILOAD, 4, Opcodes.ILOAD, 5
                    }, Opcodes.RETURN);
            } else if (matches(method, "getSerializedSize", DESC_GET_SERIALIZED_SIZE)) {
                injectBoxedIntHook(method);
            } else if (matches(method, "write", DESC_WRITE)) {
                injectBooleanCancelHook(method,
                    "write",
                    "(L" + TARGET + ";Lnet/minecraft/network/FriendlyByteBuf;)Z",
                    1, new int[]{Opcodes.ALOAD, 1}, Opcodes.RETURN);
            } else if (matches(method, "recalcBlockCounts", DESC_RECALC)) {
                injectBooleanCancelHook(method,
                    "recalcBlockCounts",
                    "(L" + TARGET + ";)Z",
                    0, new int[]{}, Opcodes.RETURN);
            } else if (matches(method, "maybeHas", DESC_MAYBE_HAS)) {
                injectBoxedBoolHook(method);
            } else if (matches(method, "read", DESC_READ)) {
                injectOnReturnHook(method, "onReadReturn",
                    "(L" + TARGET + ";)V");
            } else if (matches(method, "getBiomes", DESC_GET_BIOMES)) {
                injectHeadVoidHook(method, "onGetBiomes",
                    "(L" + TARGET + ";)V");
            } else if (matches(method, "readBiomes", DESC_READ_BIOMES)) {
                injectOnReturnHook(method, "onReadBiomesReturn",
                    "(L" + TARGET + ";)V");
            }
        }
    }

    // ====================================================================
    // Hook injection patterns
    // ====================================================================

    /**
     * HEAD hook: 返回对象，非 null 则提前 RETURN。
     * <pre>
     *   Object result = Hook.xxx(this, args...);
     *   if (result != null) return (ReturnType) result;
     * </pre>
     */
    private void injectObjectHook(MethodNode method, String hookName, String hookDesc,
                                  int argCount, int[] loadOps, int returnOp) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        for (int i = 0; i < loadOps.length; i += 2) {
            patch.add(new VarInsnNode(loadOps[i], loadOps[i + 1]));
        }
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, hookName, hookDesc, false));
        patch.add(new InsnNode(Opcodes.DUP));
        LabelNode continueVanilla = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IFNULL, continueVanilla));
        patch.add(new InsnNode(returnOp));
        patch.add(continueVanilla);
        patch.add(new InsnNode(Opcodes.POP));
        method.instructions.insert(patch);
    }

    /**
     * HEAD hook: 返回 boolean，true 则提前 RETURN（cancel 原版 void 方法）。
     */
    private void injectBooleanCancelHook(MethodNode method, String hookName, String hookDesc,
                                         int argCount, int[] loadOps, int returnOp) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        for (int i = 0; i < loadOps.length; i += 2) {
            patch.add(new VarInsnNode(loadOps[i], loadOps[i + 1]));
        }
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, hookName, hookDesc, false));
        LabelNode continueVanilla = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IFEQ, continueVanilla));
        patch.add(new InsnNode(returnOp));
        patch.add(continueVanilla);
        method.instructions.insert(patch);
    }

    /**
     * getSerializedSize 特殊处理：返回 Integer，非 null 则 unbox 并 IRETURN。
     */
    private void injectBoxedIntHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "getSerializedSize",
            "(L" + TARGET + ";)Ljava/lang/Integer;", false));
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
     * maybeHas 特殊处理：返回 Boolean，非 null 则 unbox 并 IRETURN。
     */
    private void injectBoxedBoolHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new VarInsnNode(Opcodes.ALOAD, 1)); // predicate
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "maybeHas",
            "(L" + TARGET + ";Ljava/util/function/Predicate;)Ljava/lang/Boolean;", false));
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
     * RETURN hook: 在每个 RETURN 之前插入 Hook.onXxx(this)。
     */
    private void injectOnReturnHook(MethodNode method, String hookName, String hookDesc) {
        // 收集所有 RETURN 指令，然后逐个注入
        for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; ) {
            AbstractInsnNode next = insn.getNext();
            if (insn.getOpcode() == Opcodes.RETURN) {
                InsnList patch = new InsnList();
                patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
                patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, hookName, hookDesc, false));
                method.instructions.insertBefore(insn, patch);
            }
            insn = next;
        }
    }

    /**
     * HEAD void hook: 在方法头部插入 Hook.onXxx(this)，不影响控制流。
     */
    private void injectHeadVoidHook(MethodNode method, String hookName, String hookDesc) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, hookName, hookDesc, false));
        method.instructions.insert(patch);
    }
}
