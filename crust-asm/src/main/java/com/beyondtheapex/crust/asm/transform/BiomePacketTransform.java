package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * ClientboundChunksBiomesPacket$ChunkBiomeData ASM 变换
 *
 * <p>拦截 biome 包的序列化方法，使用 native C++ 编码器替代
 * Java PalettedContainer 编码。</p>
 *
 * <h2>变换内容</h2>
 * <ol>
 *   <li>calculateChunkSize HEAD → BoxedInt hook (native size 或回退原版)</li>
 *   <li>extractChunkData HEAD → BooleanCancel hook (native 编码或回退原版)</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/network/protocol/game/ClientboundChunksBiomesPacket$ChunkBiomeData",
    requiredMethods = {
        "extractChunkData;(Lnet/minecraft/network/FriendlyByteBuf;Lnet/minecraft/world/level/chunk/LevelChunk;)V",
    },
    optionalMethods = {
        "calculateChunkSize;(Lnet/minecraft/world/level/chunk/LevelChunk;)I",
    },
    description = "Biome packet native encoding"
)
public class BiomePacketTransform extends CrustClassTransformer {

    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/BiomePacketHook";
    private static final String LEVEL_CHUNK = "net/minecraft/world/level/chunk/LevelChunk";
    private static final String FRIENDLY_BUF = "net/minecraft/network/FriendlyByteBuf";

    private static final String DESC_CALC_SIZE = "(L" + LEVEL_CHUNK + ";)I";
    private static final String DESC_EXTRACT = "(L" + FRIENDLY_BUF + ";L" + LEVEL_CHUNK + ";)V";

    @Override
    public void transform(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "calculateChunkSize", DESC_CALC_SIZE)) {
                injectCalculateChunkSizeHook(method);
            } else if (matches(method, "extractChunkData", DESC_EXTRACT)) {
                injectExtractChunkDataHook(method);
            }
        }
    }

    /**
     * calculateChunkSize 是 static 方法: (LevelChunk) → int
     * 注入 BoxedInt hook: Integer result = Hook.calculateChunkSize(chunk);
     *                     if (result != null) return result.intValue();
     *
     * static 方法: slot 0 = chunk (第一个参数)
     */
    private void injectCalculateChunkSizeHook(MethodNode method) {
        InsnList patch = new InsnList();
        // ALOAD 0 = chunk (static method, no 'this')
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
            "calculateChunkSize",
            "(L" + LEVEL_CHUNK + ";)Ljava/lang/Integer;", false));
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
     * extractChunkData 是 static 方法: (FriendlyByteBuf, LevelChunk) → void
     * 注入 BooleanCancel hook: if (Hook.extractChunkData(buf, chunk)) return;
     *
     * static 方法: slot 0 = buffer, slot 1 = chunk
     */
    private void injectExtractChunkDataHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0)); // buffer
        patch.add(new VarInsnNode(Opcodes.ALOAD, 1)); // chunk
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
            "extractChunkData",
            "(L" + FRIENDLY_BUF + ";L" + LEVEL_CHUNK + ";)Z", false));
        LabelNode continueVanilla = new LabelNode();
        patch.add(new JumpInsnNode(Opcodes.IFEQ, continueVanilla));
        patch.add(new InsnNode(Opcodes.RETURN));
        patch.add(continueVanilla);
        method.instructions.insert(patch);
    }
}
