package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * LevelLightEngine ASM 变换 — 将光照计算全部转发到 Crust native 光照引擎。
 *
 * <h2>变换内容</h2>
 * <ol>
 *   <li>添加 CrustLightEngineBridge 接口</li>
 *   <li>添加 crust$worldId (int) + crust$chunkSource (Object) 字段</li>
 *   <li>在构造函数末尾捕获 LightChunkGetter 参数</li>
 *   <li>生成 crust$setWorldId / crust$getWorldId 桥接方法</li>
 *   <li>在 10+ 个光照方法头部注入 Hook 调用</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/world/level/lighting/LevelLightEngine",
    requiredMethods = {
        "checkBlock;(Lnet/minecraft/core/BlockPos;)V"
    },
    optionalMethods = {
        "runLightUpdates;()I",
        "hasLightWork;()Z",
        "updateSectionStatus;(Lnet/minecraft/core/SectionPos;Z)V",
        "setLightEnabled;(Lnet/minecraft/world/level/ChunkPos;Z)V",
        "propagateLightSources;(Lnet/minecraft/world/level/ChunkPos;)V",
        "getLayerListener;(Lnet/minecraft/world/level/LightLayer;)Lnet/minecraft/world/level/lighting/LayerLightEventListener;",
        "getRawBrightness;(Lnet/minecraft/core/BlockPos;I)I",
        "queueSectionData;(Lnet/minecraft/world/level/LightLayer;Lnet/minecraft/core/SectionPos;Lnet/minecraft/world/level/chunk/DataLayer;)V",
        "retainData;(Lnet/minecraft/world/level/ChunkPos;Z)V"
    },
    description = "光照引擎 native 替换"
)
public class LightEngineTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/world/level/lighting/LevelLightEngine";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/LightHook";
    private static final String BRIDGE_IFACE = "com/beyondtheapex/crust/bridge/native_bridge/CrustLightEngineBridge";

    // 字段
    private static final String FIELD_WORLD_ID = "crust$worldId";
    private static final String FIELD_CHUNK_SOURCE = "crust$chunkSource";

    // 方法描述符常量
    private static final String BLOCK_POS = "Lnet/minecraft/core/BlockPos;";
    private static final String SECTION_POS = "Lnet/minecraft/core/SectionPos;";
    private static final String CHUNK_POS = "Lnet/minecraft/world/level/ChunkPos;";
    private static final String LIGHT_LAYER = "Lnet/minecraft/world/level/LightLayer;";
    private static final String DATA_LAYER = "Lnet/minecraft/world/level/chunk/DataLayer;";
    private static final String LAYER_LISTENER = "Lnet/minecraft/world/level/lighting/LayerLightEventListener;";
    private static final String LIGHT_CHUNK_GETTER = "Lnet/minecraft/world/level/chunk/LightChunkGetter;";

    @Override
    public void transform(ClassNode classNode) {
        addFields(classNode);
        addInterface(classNode);
        captureChunkSourceInConstructors(classNode);
        generateBridgeMethods(classNode);
        injectHooks(classNode);
    }

    // ========================================================================
    // 1. 添加字段
    // ========================================================================

    private void addFields(ClassNode classNode) {
        classNode.fields.add(new FieldNode(
            Opcodes.ACC_PRIVATE, FIELD_WORLD_ID, "I", null, -1
        ));
        classNode.fields.add(new FieldNode(
            Opcodes.ACC_PRIVATE, FIELD_CHUNK_SOURCE, "Ljava/lang/Object;", null, null
        ));
    }

    // ========================================================================
    // 2. 添加 CrustLightEngineBridge 接口
    // ========================================================================

    private void addInterface(ClassNode classNode) {
        if (!classNode.interfaces.contains(BRIDGE_IFACE)) {
            classNode.interfaces.add(BRIDGE_IFACE);
        }
    }

    // ========================================================================
    // 3. 在构造函数末尾捕获 LightChunkGetter
    // ========================================================================

    private void captureChunkSourceInConstructors(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (!"<init>".equals(method.name)) continue;
            // LevelLightEngine(LightChunkGetter, boolean, boolean) - 参数1是LightChunkGetter
            if (!method.desc.contains("LightChunkGetter")) continue;

            InsnList init = new InsnList();
            // this.crust$worldId = -1
            init.add(new VarInsnNode(Opcodes.ALOAD, 0));
            init.add(new InsnNode(Opcodes.ICONST_M1));
            init.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, FIELD_WORLD_ID, "I"));
            // this.crust$chunkSource = lightChunkGetter (param 1)
            init.add(new VarInsnNode(Opcodes.ALOAD, 0));
            init.add(new VarInsnNode(Opcodes.ALOAD, 1));
            init.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, FIELD_CHUNK_SOURCE, "Ljava/lang/Object;"));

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
    // 4. 生成 CrustLightEngineBridge 桥接方法
    // ========================================================================

    private void generateBridgeMethods(ClassNode classNode) {
        // crust$setWorldId(int worldId): 存储字段 + 调用 LightHook.onSetWorldId(this, worldId, this.crust$chunkSource)
        {
            MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, "crust$setWorldId", "(I)V", null, null);
            // this.crust$worldId = worldId
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
            m.instructions.add(new VarInsnNode(Opcodes.ILOAD, 1));
            m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, FIELD_WORLD_ID, "I"));
            // LightHook.onSetWorldId(this, worldId, this.crust$chunkSource)
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
            m.instructions.add(new VarInsnNode(Opcodes.ILOAD, 1));
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
            m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, FIELD_CHUNK_SOURCE, "Ljava/lang/Object;"));
            m.instructions.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "onSetWorldId", "(Ljava/lang/Object;ILjava/lang/Object;)V", false));
            m.instructions.add(new InsnNode(Opcodes.RETURN));
            m.maxStack = 3;
            m.maxLocals = 2;
            classNode.methods.add(m);
        }

        // crust$getWorldId(): return this.crust$worldId
        {
            MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, "crust$getWorldId", "()I", null, null);
            m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
            m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, FIELD_WORLD_ID, "I"));
            m.instructions.add(new InsnNode(Opcodes.IRETURN));
            m.maxStack = 1;
            m.maxLocals = 1;
            classNode.methods.add(m);
        }
    }

    // ========================================================================
    // 5. 在光照方法头部注入 Hook 调用
    // ========================================================================

    private static final String DESC_CHECK_BLOCK = "(" + BLOCK_POS + ")V";
    private static final String DESC_RUN_UPDATES = "()I";
    private static final String DESC_HAS_WORK = "()Z";
    private static final String DESC_UPDATE_SECTION = "(" + SECTION_POS + "Z)V";
    private static final String DESC_SET_ENABLED = "(" + CHUNK_POS + "Z)V";
    private static final String DESC_PROPAGATE = "(" + CHUNK_POS + ")V";
    private static final String DESC_GET_LISTENER = "(" + LIGHT_LAYER + ")" + LAYER_LISTENER;
    private static final String DESC_GET_BRIGHTNESS = "(" + BLOCK_POS + "I)I";
    private static final String DESC_QUEUE_DATA = "(" + LIGHT_LAYER + SECTION_POS + DATA_LAYER + ")V";
    private static final String DESC_RETAIN = "(" + CHUNK_POS + "Z)V";

    private void injectHooks(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "checkBlock", DESC_CHECK_BLOCK)) {
                injectVoidCancelHook(method, "checkBlock",
                    "(Ljava/lang/Object;" + BLOCK_POS + ")Z",
                    new int[]{Opcodes.ALOAD, 1});

            } else if (matches(method, "runLightUpdates", DESC_RUN_UPDATES)) {
                injectBoxedIntHook(method, "runLightUpdates",
                    "(Ljava/lang/Object;)Ljava/lang/Integer;");

            } else if (matches(method, "hasLightWork", DESC_HAS_WORK)) {
                injectBoxedBoolHook(method, "hasLightWork",
                    "(Ljava/lang/Object;)Ljava/lang/Boolean;");

            } else if (matches(method, "updateSectionStatus", DESC_UPDATE_SECTION)) {
                injectVoidCancelHook(method, "updateSectionStatus",
                    "(Ljava/lang/Object;" + SECTION_POS + "Z)Z",
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ILOAD, 2});

            } else if (matches(method, "setLightEnabled", DESC_SET_ENABLED)) {
                injectVoidCancelHook(method, "setLightEnabled",
                    "(Ljava/lang/Object;" + CHUNK_POS + "Z)Z",
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ILOAD, 2});

            } else if (matches(method, "propagateLightSources", DESC_PROPAGATE)) {
                injectVoidCancelHook(method, "propagateLightSources",
                    "(Ljava/lang/Object;" + CHUNK_POS + ")Z",
                    new int[]{Opcodes.ALOAD, 1});

            } else if (matches(method, "getLayerListener", DESC_GET_LISTENER)) {
                injectObjectReturnHook(method, "getLayerListener",
                    "(Ljava/lang/Object;" + LIGHT_LAYER + ")" + LAYER_LISTENER,
                    new int[]{Opcodes.ALOAD, 1}, Opcodes.ARETURN);

            } else if (matches(method, "getRawBrightness", DESC_GET_BRIGHTNESS)) {
                injectBoxedIntHookWithArgs(method, "getRawBrightness",
                    "(Ljava/lang/Object;" + BLOCK_POS + "I)Ljava/lang/Integer;",
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ILOAD, 2});

            } else if (matches(method, "queueSectionData", DESC_QUEUE_DATA)) {
                injectVoidCancelHook(method, "queueSectionData",
                    "(Ljava/lang/Object;" + LIGHT_LAYER + SECTION_POS + DATA_LAYER + ")Z",
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ALOAD, 2, Opcodes.ALOAD, 3});

            } else if (matches(method, "retainData", DESC_RETAIN)) {
                injectVoidCancelHook(method, "retainData",
                    "(Ljava/lang/Object;" + CHUNK_POS + "Z)Z",
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ILOAD, 2});
            }
        }
    }

    // ====================================================================
    // Hook injection patterns
    // ====================================================================

    /**
     * void 方法 HEAD hook: Hook 返回 boolean, true 则 RETURN (cancel)。
     * <pre>
     *   if (LightHook.xxx(this, args...)) return;
     * </pre>
     */
    private void injectVoidCancelHook(MethodNode method, String hookName, String hookDesc,
                                      int[] loadOps) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        for (int i = 0; i < loadOps.length; i += 2) {
            patch.add(new VarInsnNode(loadOps[i], loadOps[i + 1]));
        }
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, hookName, hookDesc, false));
        LabelNode continueVanilla = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IFEQ, continueVanilla));
        patch.add(new InsnNode(Opcodes.RETURN));
        patch.add(continueVanilla);
        method.instructions.insert(patch);
    }

    /**
     * 返回 Integer 的 hook (无额外参数): 非 null 则 unbox + IRETURN。
     */
    private void injectBoxedIntHook(MethodNode method, String hookName, String hookDesc) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, hookName, hookDesc, false));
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
     * 返回 Integer 的 hook (有额外参数): 非 null 则 unbox + IRETURN。
     */
    private void injectBoxedIntHookWithArgs(MethodNode method, String hookName, String hookDesc,
                                            int[] loadOps) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        for (int i = 0; i < loadOps.length; i += 2) {
            patch.add(new VarInsnNode(loadOps[i], loadOps[i + 1]));
        }
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, hookName, hookDesc, false));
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
     * 返回 Boolean 的 hook: 非 null 则 unbox + IRETURN。
     */
    private void injectBoxedBoolHook(MethodNode method, String hookName, String hookDesc) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, hookName, hookDesc, false));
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
     * 返回对象的 hook: 非 null 则直接 ARETURN。
     */
    private void injectObjectReturnHook(MethodNode method, String hookName, String hookDesc,
                                        int[] loadOps, int returnOp) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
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
}
