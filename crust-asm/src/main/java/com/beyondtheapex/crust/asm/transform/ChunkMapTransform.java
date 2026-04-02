package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * ChunkMap ASM 变换 — 跳过 .mca 读写，强制重新生成
 *
 * <p>当前阶段的临时方案：所有区块强制重新生成，不读取也不写入 .mca 文件。</p>
 *
 * <h2>变换内容</h2>
 * <ol>
 *   <li>覆写 readChunk → 委托到 ChunkMapHook.readChunk（返回空 Optional）</li>
 *   <li>覆写 save → 委托到 ChunkMapHook.save（返回 true，跳过写入）</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/server/level/ChunkMap",
    requiredMethods = {
        "readChunk;(Lnet/minecraft/world/level/ChunkPos;)Ljava/util/concurrent/CompletableFuture;",
    },
    optionalMethods = {
        "save;(Lnet/minecraft/world/level/chunk/ChunkAccess;)Z",
    },
    description = "ChunkMap IO 拦截 — 跳过 .mca，强制重生成"
)
public class ChunkMapTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/server/level/ChunkMap";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/ChunkMapHook";

    // 目标方法描述符
    private static final String DESC_READ_CHUNK = "(Lnet/minecraft/world/level/ChunkPos;)Ljava/util/concurrent/CompletableFuture;";
    private static final String DESC_SAVE = "(Lnet/minecraft/world/level/chunk/ChunkAccess;)Z";

    @Override
    public void transform(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "readChunk", DESC_READ_CHUNK)) {
                overwriteReadChunk(method);
            } else if (matches(method, "save", DESC_SAVE)) {
                overwriteSave(method);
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
}
