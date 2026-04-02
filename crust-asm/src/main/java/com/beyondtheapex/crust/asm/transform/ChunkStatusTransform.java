package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * ChunkStatusTasks ASM 变换 — FEATURES 入口 bulkMode 切换
 *
 * <p>在 generateFeatures() HEAD 注入 ChunkStatusHook.onBeforeFeatures(chunk)，
 * 在 primeHeightmaps 之前完成：
 * <ol>
 *   <li>C++ rescanColumnCounters — 重算 bulkMode 期间跳过的计数器</li>
 *   <li>关闭 bulkMode — 切换回 native downcall 路径</li>
 *   <li>同步计数器到 Java 字段</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/world/level/chunk/status/ChunkStatusTasks",
    requiredMethods = {
        "generateFeatures;(Lnet/minecraft/world/level/chunk/status/WorldGenContext;Lnet/minecraft/world/level/chunk/status/ChunkStep;Lnet/minecraft/util/StaticCache2D;Lnet/minecraft/world/level/chunk/ChunkAccess;)Ljava/util/concurrent/CompletableFuture;"
    },
    description = "FEATURES 入口 bulkMode→normal 切换"
)
public class ChunkStatusTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/world/level/chunk/status/ChunkStatusTasks";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/ChunkStatusHook";
    private static final String CHUNK_ACCESS = "net/minecraft/world/level/chunk/ChunkAccess";

    private static final String DESC_GENERATE_FEATURES =
        "(Lnet/minecraft/world/level/chunk/status/WorldGenContext;"
        + "Lnet/minecraft/world/level/chunk/status/ChunkStep;"
        + "Lnet/minecraft/util/StaticCache2D;"
        + "Lnet/minecraft/world/level/chunk/ChunkAccess;"
        + ")Ljava/util/concurrent/CompletableFuture;";

    @Override
    public void transform(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "generateFeatures", DESC_GENERATE_FEATURES)) {
                injectOnBeforeFeatures(method);
            }
        }
    }

    /**
     * 在 generateFeatures HEAD 注入:
     *   ChunkStatusHook.onBeforeFeatures(chunk);  // chunk = slot 3
     */
    private void injectOnBeforeFeatures(MethodNode method) {
        InsnList patch = new InsnList();
        // 加载 chunk 参数 (static 方法, slot 3)
        patch.add(new VarInsnNode(Opcodes.ALOAD, 3));
        patch.add(new MethodInsnNode(
            Opcodes.INVOKESTATIC, HOOK, "onBeforeFeatures",
            "(L" + CHUNK_ACCESS + ";)V", false));
        method.instructions.insert(patch);
    }
}
