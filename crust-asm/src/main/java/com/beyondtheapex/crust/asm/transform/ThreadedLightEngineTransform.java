package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * ThreadedLevelLightEngine ASM 变换 — 禁用原版的线程化光照调度。
 *
 * <p>原版 ThreadedLevelLightEngine 将所有光照操作排队到 ConsecutiveExecutor，
 * Crust 直接在 LevelLightEngine 层拦截，所以 Threaded 层需要：</p>
 * <ol>
 *   <li>checkBlock — 直接调用 super（已被 LevelLightEngine 拦截）</li>
 *   <li>runLightUpdates — 不再抛异常，委托 super</li>
 *   <li>initializeLight — 直接返回已完成 future（Crust 调度器管理）</li>
 *   <li>lightChunk — 直接返回已完成 future</li>
 *   <li>tryScheduleUpdate — no-op</li>
 *   <li>其余方法 — 直接调用 super（跳过排队）</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/server/level/ThreadedLevelLightEngine",
    requiredMethods = {
        "checkBlock;(Lnet/minecraft/core/BlockPos;)V"
    },
    optionalMethods = {
        "runLightUpdates;()I",
        "updateSectionStatus;(Lnet/minecraft/core/SectionPos;Z)V",
        "setLightEnabled;(Lnet/minecraft/world/level/ChunkPos;Z)V",
        "propagateLightSources;(Lnet/minecraft/world/level/ChunkPos;)V",
        "queueSectionData;(Lnet/minecraft/world/level/LightLayer;Lnet/minecraft/core/SectionPos;Lnet/minecraft/world/level/chunk/DataLayer;)V",
        "retainData;(Lnet/minecraft/world/level/ChunkPos;Z)V",
        "initializeLight;(Lnet/minecraft/world/level/chunk/ChunkAccess;Z)Ljava/util/concurrent/CompletableFuture;",
        "lightChunk;(Lnet/minecraft/world/level/chunk/ChunkAccess;Z)Ljava/util/concurrent/CompletableFuture;",
        "tryScheduleUpdate;()V"
    },
    description = "线程化光照引擎 — 禁用排队，直通 super"
)
public class ThreadedLightEngineTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/server/level/ThreadedLevelLightEngine";
    private static final String SUPER = "net/minecraft/world/level/lighting/LevelLightEngine";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/LightHook";

    // 类型常量
    private static final String BLOCK_POS = "Lnet/minecraft/core/BlockPos;";
    private static final String SECTION_POS = "Lnet/minecraft/core/SectionPos;";
    private static final String CHUNK_POS = "Lnet/minecraft/world/level/ChunkPos;";
    private static final String LIGHT_LAYER = "Lnet/minecraft/world/level/LightLayer;";
    private static final String DATA_LAYER = "Lnet/minecraft/world/level/chunk/DataLayer;";
    private static final String CHUNK_ACCESS = "Lnet/minecraft/world/level/chunk/ChunkAccess;";
    private static final String CF = "Ljava/util/concurrent/CompletableFuture;";

    // 方法描述符
    private static final String DESC_CHECK_BLOCK = "(" + BLOCK_POS + ")V";
    private static final String DESC_RUN_UPDATES = "()I";
    private static final String DESC_UPDATE_SECTION = "(" + SECTION_POS + "Z)V";
    private static final String DESC_SET_ENABLED = "(" + CHUNK_POS + "Z)V";
    private static final String DESC_PROPAGATE = "(" + CHUNK_POS + ")V";
    private static final String DESC_QUEUE_DATA = "(" + LIGHT_LAYER + SECTION_POS + DATA_LAYER + ")V";
    private static final String DESC_RETAIN = "(" + CHUNK_POS + "Z)V";
    private static final String DESC_INIT_LIGHT = "(" + CHUNK_ACCESS + "Z)" + CF;
    private static final String DESC_LIGHT_CHUNK = "(" + CHUNK_ACCESS + "Z)" + CF;
    private static final String DESC_TRY_SCHEDULE = "()V";

    @Override
    public void transform(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "checkBlock", DESC_CHECK_BLOCK)) {
                overwriteWithSuperCall(method, "checkBlock", DESC_CHECK_BLOCK,
                    new int[]{Opcodes.ALOAD, 1}, Opcodes.RETURN);

            } else if (matches(method, "runLightUpdates", DESC_RUN_UPDATES)) {
                overwriteWithSuperCallReturn(method, "runLightUpdates", DESC_RUN_UPDATES, Opcodes.IRETURN);

            } else if (matches(method, "updateSectionStatus", DESC_UPDATE_SECTION)) {
                overwriteWithSuperCall(method, "updateSectionStatus", DESC_UPDATE_SECTION,
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ILOAD, 2}, Opcodes.RETURN);

            } else if (matches(method, "setLightEnabled", DESC_SET_ENABLED)) {
                overwriteWithSuperCall(method, "setLightEnabled", DESC_SET_ENABLED,
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ILOAD, 2}, Opcodes.RETURN);

            } else if (matches(method, "propagateLightSources", DESC_PROPAGATE)) {
                overwriteWithSuperCall(method, "propagateLightSources", DESC_PROPAGATE,
                    new int[]{Opcodes.ALOAD, 1}, Opcodes.RETURN);

            } else if (matches(method, "queueSectionData", DESC_QUEUE_DATA)) {
                overwriteWithSuperCall(method, "queueSectionData", DESC_QUEUE_DATA,
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ALOAD, 2, Opcodes.ALOAD, 3}, Opcodes.RETURN);

            } else if (matches(method, "retainData", DESC_RETAIN)) {
                overwriteWithSuperCall(method, "retainData", DESC_RETAIN,
                    new int[]{Opcodes.ALOAD, 1, Opcodes.ILOAD, 2}, Opcodes.RETURN);

            } else if (matches(method, "initializeLight", DESC_INIT_LIGHT)) {
                overwriteInitializeLight(method);

            } else if (matches(method, "lightChunk", DESC_LIGHT_CHUNK)) {
                overwriteLightChunk(method);

            } else if (matches(method, "tryScheduleUpdate", DESC_TRY_SCHEDULE)) {
                overwriteNoOp(method);
            }
        }
    }

    // ====================================================================
    // 覆写方法：直接调用 super（跳过原版排队逻辑）
    // ====================================================================

    /**
     * 覆写 void 方法为: super.xxx(args...); return;
     */
    private void overwriteWithSuperCall(MethodNode method, String name, String desc,
                                        int[] loadOps, int returnOp) {
        method.instructions.clear();
        method.tryCatchBlocks.clear();
        method.localVariables = null;

        InsnList insns = new InsnList();
        insns.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        for (int i = 0; i < loadOps.length; i += 2) {
            insns.add(new VarInsnNode(loadOps[i], loadOps[i + 1]));
        }
        insns.add(new MethodInsnNode(Opcodes.INVOKESPECIAL, SUPER, name, desc, false));
        insns.add(new InsnNode(returnOp));
        method.instructions.add(insns);
        method.maxStack = 1 + loadOps.length / 2;
        method.maxLocals = computeMaxLocals(desc);
    }

    /**
     * 覆写有返回值方法为: return super.xxx();
     */
    private void overwriteWithSuperCallReturn(MethodNode method, String name, String desc,
                                              int returnOp) {
        method.instructions.clear();
        method.tryCatchBlocks.clear();
        method.localVariables = null;

        InsnList insns = new InsnList();
        insns.add(new VarInsnNode(Opcodes.ALOAD, 0));
        insns.add(new MethodInsnNode(Opcodes.INVOKESPECIAL, SUPER, name, desc, false));
        insns.add(new InsnNode(returnOp));
        method.instructions.add(insns);
        method.maxStack = 2;
        method.maxLocals = 1;
    }

    /**
     * 覆写 tryScheduleUpdate 为 no-op: return;
     */
    private void overwriteNoOp(MethodNode method) {
        method.instructions.clear();
        method.tryCatchBlocks.clear();
        method.localVariables = null;

        InsnList insns = new InsnList();
        insns.add(new InsnNode(Opcodes.RETURN));
        method.instructions.add(insns);
        method.maxStack = 0;
        method.maxLocals = 1;
    }

    // ====================================================================
    // initializeLight/lightChunk — 返回 CompletableFuture
    // ====================================================================

    /**
     * 覆写 initializeLight(ChunkAccess, boolean) 为:
     * <pre>
     *   if (LightHook.initializeLight(this, chunk, lightEnabled))
     *       return CompletableFuture.completedFuture(chunk);
     *   // fall through to vanilla (shouldn't happen when bound)
     *   return original code...
     * </pre>
     * 但为简洁起见直接替换整个方法体 — 如果未绑定仍调用 super 逻辑。
     * 由于 super (LevelLightEngine) 没有 initializeLight，此处全覆写。
     */
    private void overwriteInitializeLight(MethodNode method) {
        method.instructions.clear();
        method.tryCatchBlocks.clear();
        method.localVariables = null;

        InsnList insns = new InsnList();

        // if (LightHook.initializeLight(this, chunk, lightEnabled))
        insns.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1)); // chunk
        insns.add(new VarInsnNode(Opcodes.ILOAD, 2)); // lightEnabled
        insns.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
            "initializeLight", "(Ljava/lang/Object;Ljava/lang/Object;Z)Z", false));
        LabelNode fallThrough = new LabelNode();
        insns.add(new JumpInsnNode(Opcodes.IFEQ, fallThrough));

        // return CompletableFuture.completedFuture(chunk);
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1)); // chunk
        insns.add(new MethodInsnNode(Opcodes.INVOKESTATIC,
            "java/util/concurrent/CompletableFuture", "completedFuture",
            "(Ljava/lang/Object;)Ljava/util/concurrent/CompletableFuture;", false));
        insns.add(new InsnNode(Opcodes.ARETURN));

        // fallThrough: return CompletableFuture.completedFuture(chunk) as well
        // (no vanilla super to call — this method is unique to ThreadedLevelLightEngine)
        insns.add(fallThrough);
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1));
        insns.add(new MethodInsnNode(Opcodes.INVOKESTATIC,
            "java/util/concurrent/CompletableFuture", "completedFuture",
            "(Ljava/lang/Object;)Ljava/util/concurrent/CompletableFuture;", false));
        insns.add(new InsnNode(Opcodes.ARETURN));

        method.instructions.add(insns);
        method.maxStack = 3;
        method.maxLocals = 3;
    }

    /**
     * 覆写 lightChunk(ChunkAccess, boolean) 为:
     * <pre>
     *   if (LightHook.lightChunk(this, chunk, isLighted))
     *       { chunk.setLightCorrect(true); return CompletableFuture.completedFuture(chunk); }
     *   return CompletableFuture.completedFuture(chunk);
     * </pre>
     */
    private void overwriteLightChunk(MethodNode method) {
        method.instructions.clear();
        method.tryCatchBlocks.clear();
        method.localVariables = null;

        InsnList insns = new InsnList();

        // if (LightHook.lightChunk(this, chunk, isLighted))
        insns.add(new VarInsnNode(Opcodes.ALOAD, 0));
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1));
        insns.add(new VarInsnNode(Opcodes.ILOAD, 2));
        insns.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
            "lightChunk", "(Ljava/lang/Object;Ljava/lang/Object;Z)Z", false));
        LabelNode fallThrough = new LabelNode();
        insns.add(new JumpInsnNode(Opcodes.IFEQ, fallThrough));

        // chunk.setLightCorrect(true)
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1));
        insns.add(new TypeInsnNode(Opcodes.CHECKCAST, "net/minecraft/world/level/chunk/ChunkAccess"));
        insns.add(new InsnNode(Opcodes.ICONST_1));
        insns.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL,
            "net/minecraft/world/level/chunk/ChunkAccess",
            "setLightCorrect", "(Z)V", false));

        // return CompletableFuture.completedFuture(chunk)
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1));
        insns.add(new MethodInsnNode(Opcodes.INVOKESTATIC,
            "java/util/concurrent/CompletableFuture", "completedFuture",
            "(Ljava/lang/Object;)Ljava/util/concurrent/CompletableFuture;", false));
        insns.add(new InsnNode(Opcodes.ARETURN));

        // fallThrough: same behavior
        insns.add(fallThrough);
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1));
        insns.add(new TypeInsnNode(Opcodes.CHECKCAST, "net/minecraft/world/level/chunk/ChunkAccess"));
        insns.add(new InsnNode(Opcodes.ICONST_1));
        insns.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL,
            "net/minecraft/world/level/chunk/ChunkAccess",
            "setLightCorrect", "(Z)V", false));
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1));
        insns.add(new MethodInsnNode(Opcodes.INVOKESTATIC,
            "java/util/concurrent/CompletableFuture", "completedFuture",
            "(Ljava/lang/Object;)Ljava/util/concurrent/CompletableFuture;", false));
        insns.add(new InsnNode(Opcodes.ARETURN));

        method.instructions.add(insns);
        method.maxStack = 3;
        method.maxLocals = 3;
    }

    private static int computeMaxLocals(String desc) {
        org.objectweb.asm.Type[] args = org.objectweb.asm.Type.getArgumentTypes(desc);
        int locals = 1; // this
        for (org.objectweb.asm.Type arg : args) locals += arg.getSize();
        return locals;
    }
}
