package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * ChunkMap ASM 变换 — IO 拦截 + 区块生命周期管理
 *
 * <h2>变换内容</h2>
 * <ol>
 *   <li>覆写 readChunk → 委托到 ChunkMapHook.readChunk（返回空 Optional）</li>
 *   <li>覆写 save → 委托到 ChunkMapHook.save（返回 true，跳过写入）</li>
 *   <li>在 scheduleUnload HEAD 注入非 LevelChunk 的 C++ Column 清理</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/server/level/ChunkMap",
    requiredMethods = {
        "readChunk;(Lnet/minecraft/world/level/ChunkPos;)Ljava/util/concurrent/CompletableFuture;",
    },
    optionalMethods = {
        "save;(Lnet/minecraft/world/level/chunk/ChunkAccess;)Z",
        "scheduleUnload;(JLnet/minecraft/server/level/ChunkHolder;)V",
        "applyStep;(Lnet/minecraft/server/level/GenerationChunkHolder;Lnet/minecraft/world/level/chunk/status/ChunkStep;Lnet/minecraft/util/StaticCache2D;)Ljava/util/concurrent/CompletableFuture;",
    },
    description = "ChunkMap IO 拦截 + 区块生命周期 + 生成调度替换"
)
public class ChunkMapTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/server/level/ChunkMap";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/ChunkMapHook";

    // 目标方法描述符
    private static final String DESC_READ_CHUNK = "(Lnet/minecraft/world/level/ChunkPos;)Ljava/util/concurrent/CompletableFuture;";
    private static final String DESC_SAVE = "(Lnet/minecraft/world/level/chunk/ChunkAccess;)Z";
    private static final String DESC_SCHEDULE_UNLOAD = "(JLnet/minecraft/server/level/ChunkHolder;)V";
    private static final String DESC_APPLY_STEP =
            "(Lnet/minecraft/server/level/GenerationChunkHolder;"
            + "Lnet/minecraft/world/level/chunk/status/ChunkStep;"
            + "Lnet/minecraft/util/StaticCache2D;)"
            + "Ljava/util/concurrent/CompletableFuture;";

    // ChunkMap 字段
    private static final String LEVEL_FIELD = "level";
    private static final String LEVEL_DESC = "Lnet/minecraft/server/level/ServerLevel;";

    @Override
    public void transform(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "readChunk", DESC_READ_CHUNK)) {
                overwriteReadChunk(method);
            } else if (matches(method, "save", DESC_SAVE)) {
                overwriteSave(method);
            } else if (matches(method, "scheduleUnload", DESC_SCHEDULE_UNLOAD)) {
                injectScheduleUnloadHook(method);
            } else if (matches(method, "applyStep", DESC_APPLY_STEP)) {
                injectApplyStepHook(method);
            }
        }
    }

    /**
     * 覆写 readChunk(ChunkPos) → ChunkMapHook.readChunk(this, pos)
     *
     * 原签名: private CompletableFuture<Optional<CompoundTag>> readChunk(ChunkPos pos)
     * 替换为: return ChunkMapHook.readChunk(this, pos);
     */
    private void overwriteReadChunk(MethodNode method) {
        method.instructions.clear();
        method.tryCatchBlocks.clear();
        method.localVariables = null;

        InsnList insns = new InsnList();
        insns.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1)); // pos (ChunkPos)
        insns.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "readChunk",
                "(Ljava/lang/Object;Lnet/minecraft/world/level/ChunkPos;)"
                        + "Ljava/util/concurrent/CompletableFuture;",
                false));
        insns.add(new InsnNode(Opcodes.ARETURN));
        method.instructions.add(insns);
        method.maxStack = 2;
        method.maxLocals = 2;
    }

    /**
     * 覆写 save(ChunkAccess) → ChunkMapHook.save(this, chunk)
     *
     * 原签名: private boolean save(ChunkAccess chunk)
     * 替换为: return ChunkMapHook.save(this, chunk);
     */
    private void overwriteSave(MethodNode method) {
        method.instructions.clear();
        method.tryCatchBlocks.clear();
        method.localVariables = null;

        InsnList insns = new InsnList();
        insns.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        insns.add(new VarInsnNode(Opcodes.ALOAD, 1)); // chunk
        insns.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "save",
                "(Ljava/lang/Object;Lnet/minecraft/world/level/chunk/ChunkAccess;)Z",
                false));
        insns.add(new InsnNode(Opcodes.IRETURN));
        method.instructions.add(insns);
        method.maxStack = 2;
        method.maxLocals = 2;
    }

    // ========================================================================
    // scheduleUnload HEAD: 非 LevelChunk 的 C++ Column 清理
    // ========================================================================

    /**
     * 在 scheduleUnload(long chunkPos, ChunkHolder chunkHolder) 方法头部注入:
     *
     * <pre>
     * ChunkAccess chunk = chunkHolder.getLatestChunk();
     * if (chunk != null && !(chunk instanceof LevelChunk)) {
     *     ChunkMapHook.onNonLevelChunkDrop(chunk, this.level);
     * }
     * </pre>
     *
     * 参数槽位: this=0, chunkPos(long)=1-2, chunkHolder=3
     */
    private void injectScheduleUnloadHook(MethodNode method) {
        InsnList patch = new InsnList();

        // ChunkAccess chunk = chunkHolder.getLatestChunk();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 3)); // chunkHolder
        patch.add(new MethodInsnNode(Opcodes.INVOKEVIRTUAL,
                "net/minecraft/server/level/GenerationChunkHolder",
                "getLatestChunk",
                "()Lnet/minecraft/world/level/chunk/ChunkAccess;",
                false));

        // if (chunk == null) skip
        LabelNode skipLabel = new LabelNode();
        patch.add(new InsnNode(Opcodes.DUP));
        patch.add(new JumpInsnNode(Opcodes.IFNULL, skipLabel));

        // if (chunk instanceof LevelChunk) skip
        patch.add(new InsnNode(Opcodes.DUP));
        patch.add(new TypeInsnNode(Opcodes.INSTANCEOF,
                "net/minecraft/world/level/chunk/LevelChunk"));
        patch.add(new JumpInsnNode(Opcodes.IFNE, skipLabel));

        // ChunkMapHook.onNonLevelChunkDrop(chunk, this.level)
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this (ChunkMap)
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, LEVEL_FIELD, LEVEL_DESC));
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "onNonLevelChunkDrop",
                "(Lnet/minecraft/world/level/chunk/ChunkAccess;"
                        + LEVEL_DESC + ")V",
                false));

        LabelNode endLabel = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.GOTO, endLabel));

        // skipLabel: POP the DUP'd chunk reference
        patch.add(skipLabel);
        patch.add(new InsnNode(Opcodes.POP));

        patch.add(endLabel);

        method.instructions.insert(patch);
    }

    // ========================================================================
    // applyStep HEAD: 委托到 ChunkMapHook.applyStep
    // ========================================================================

    /**
     * 在 applyStep(GenerationChunkHolder, ChunkStep, StaticCache2D) 头部注入:
     *
     * <pre>
     * CompletableFuture result = ChunkMapHook.applyStep(this.level, holder, step, cache);
     * if (result != null) return result;
     * </pre>
     *
     * 参数槽位: this=0, holder=1, step=2, cache=3
     */
    private void injectApplyStepHook(MethodNode method) {
        InsnList patch = new InsnList();

        // 加载 this.level (ServerLevel)
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, LEVEL_FIELD, LEVEL_DESC));

        // 加载 holder, step, cache
        patch.add(new VarInsnNode(Opcodes.ALOAD, 1));
        patch.add(new VarInsnNode(Opcodes.ALOAD, 2));
        patch.add(new VarInsnNode(Opcodes.ALOAD, 3));

        // 调用 ChunkMapHook.applyStep(ServerLevel, GenChunkHolder, ChunkStep, StaticCache2D)
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "applyStep",
                "(" + LEVEL_DESC
                        + "Lnet/minecraft/server/level/GenerationChunkHolder;"
                        + "Lnet/minecraft/world/level/chunk/status/ChunkStep;"
                        + "Lnet/minecraft/util/StaticCache2D;"
                        + ")Ljava/util/concurrent/CompletableFuture;",
                false));

        // if (result != null) return result;
        LabelNode skipLabel = new LabelNode();
        patch.add(new InsnNode(Opcodes.DUP));
        patch.add(new JumpInsnNode(Opcodes.IFNULL, skipLabel));
        patch.add(new InsnNode(Opcodes.ARETURN));

        // null 分支: POP null 并继续原版逻辑
        patch.add(skipLabel);
        patch.add(new InsnNode(Opcodes.POP));

        method.instructions.insert(patch);
    }
}
