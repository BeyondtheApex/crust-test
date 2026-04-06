package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * ServerChunkCache ASM 变换 — 非主线程 getChunk 短路
 *
 * <h2>问题</h2>
 * 当 FlowSched 后台线程调用 level.getChunk() 时，vanilla 的 ServerChunkCache.getChunk()
 * 会通过 supplyAsync 派发到主线程再 join 阻塞。主线程在 managedBlock 中处理这些任务时，
 * 会递归处理其他 getChunk 请求，导致 StackOverflowError。
 *
 * <h2>修复</h2>
 * 在 getChunk() 头部注入短路逻辑（参考 C2ME 的 shortcutGetChunk）：
 * 非主线程调用时，若 ChunkHolder 中已有该状态的 ChunkAccess，直接返回，
 * 避免 supplyAsync→managedBlock 递归。
 */
@TransformTarget(
    targetClass = "net/minecraft/server/level/ServerChunkCache",
    requiredMethods = {
        "getChunk;(IILnet/minecraft/world/level/chunk/status/ChunkStatus;Z)Lnet/minecraft/world/level/chunk/ChunkAccess;",
    },
    description = "ServerChunkCache getChunk 非主线程短路（防 StackOverflow）"
)
public class ServerChunkCacheTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/server/level/ServerChunkCache";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/ServerChunkCacheHook";

    private static final String DESC_GET_CHUNK =
            "(IILnet/minecraft/world/level/chunk/status/ChunkStatus;Z)"
            + "Lnet/minecraft/world/level/chunk/ChunkAccess;";

    @Override
    public void transform(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "getChunk", DESC_GET_CHUNK)) {
                injectGetChunkShortcircuit(method);
            }
        }
    }

    /**
     * 在 getChunk(int x, int z, ChunkStatus status, boolean required) 头部注入：
     *
     * <pre>
     * if (Thread.currentThread() != this.mainThread) {
     *     // 非主线程：完全替换，永不走原版 supplyAsync+join 路径
     *     return ServerChunkCacheHook.shortcircuitGetChunk(this, this.mainThread, x, z, status);
     * }
     * // 主线程：走原版路径
     * </pre>
     *
     * 参数槽位: this=0, x=1, z=2, status=3, required=4
     */
    private void injectGetChunkShortcircuit(MethodNode method) {
        InsnList patch = new InsnList();

        // === 线程检查：Thread.currentThread() != this.mainThread ===

        // Thread.currentThread()
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC,
                "java/lang/Thread", "currentThread",
                "()Ljava/lang/Thread;", false));

        // this.mainThread
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET,
                "mainThread", "Ljava/lang/Thread;"));

        // if (currentThread == mainThread) goto vanillaPath
        LabelNode vanillaPath = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IF_ACMPEQ, vanillaPath));

        // === 非主线程：调用 hook 并直接返回（即使 null） ===

        // 加载 this (ServerChunkCache)
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));

        // 加载 this.mainThread
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET,
                "mainThread", "Ljava/lang/Thread;"));

        // 加载 x, z, status
        patch.add(new VarInsnNode(Opcodes.ILOAD, 1));
        patch.add(new VarInsnNode(Opcodes.ILOAD, 2));
        patch.add(new VarInsnNode(Opcodes.ALOAD, 3));

        // 调用 ServerChunkCacheHook.shortcircuitGetChunk(Object, Thread, int, int, ChunkStatus)
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "shortcircuitGetChunk",
                "(Ljava/lang/Object;Ljava/lang/Thread;II"
                        + "Lnet/minecraft/world/level/chunk/status/ChunkStatus;)"
                        + "Lnet/minecraft/world/level/chunk/ChunkAccess;",
                false));

        // 直接返回结果（即使 null — 非主线程不走原版 supplyAsync 路径）
        patch.add(new InsnNode(Opcodes.ARETURN));

        // === vanillaPath: 主线程，走原版逻辑 ===
        patch.add(vanillaPath);

        method.instructions.insert(patch);
    }
}
