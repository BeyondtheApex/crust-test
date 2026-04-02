package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * ChunkAccess ASM 变换 — Section 绑定 + 全局脏标志
 *
 * <p>替代原 ChunkAccessMixin。在 ChunkAccess 构造函数末尾绑定所有 Section，
 * 拦截 markUnsaved/isUnsaved 管理全局脏标志。</p>
 *
 * <h2>变换内容</h2>
 * <ol>
 *   <li>构造函数 RETURN 前调用 {@code ChunkHook.onChunkAccessInit(...)}</li>
 *   <li>markUnsaved HEAD 调用 {@code ChunkHook.onMarkUnsaved()}</li>
 *   <li>isUnsaved HEAD 调用 {@code ChunkHook.isUnsavedOverride(...)}</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/world/level/chunk/ChunkAccess",
    requiredMethods = {
        "markUnsaved;()V",
        "isUnsaved;()Z",
    },
    description = "ChunkAccess Section 绑定 + 脏标志"
)
public class ChunkAccessTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/world/level/chunk/ChunkAccess";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/ChunkHook";

    // ChunkAccess 字段（shadow）
    private static final String CHUNK_POS_FIELD = "chunkPos";
    private static final String CHUNK_POS_DESC = "Lnet/minecraft/world/level/ChunkPos;";
    private static final String SECTIONS_FIELD = "sections";
    private static final String SECTIONS_DESC = "[Lnet/minecraft/world/level/chunk/LevelChunkSection;";
    private static final String HEIGHT_ACCESSOR_FIELD = "levelHeightAccessor";
    private static final String HEIGHT_ACCESSOR_DESC = "Lnet/minecraft/world/level/LevelHeightAccessor;";
    private static final String UNSAVED_FIELD = "unsaved";

    // 目标方法描述符
    private static final String DESC_MARK_UNSAVED = "()V";
    private static final String DESC_IS_UNSAVED = "()Z";

    @Override
    public void transform(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if ("<init>".equals(method.name)) {
                injectConstructorHook(method);
            } else if (matches(method, "markUnsaved", DESC_MARK_UNSAVED)) {
                injectMarkUnsavedHook(method);
            } else if (matches(method, "isUnsaved", DESC_IS_UNSAVED)) {
                injectIsUnsavedHook(method);
            }
        }
    }

    // ========================================================================
    // 构造函数末尾：ChunkHook.onChunkAccessInit(this, chunkPos, sections, heightAccessor)
    // ========================================================================

    private void injectConstructorHook(MethodNode method) {
        // 构造函数签名 (1.21.1):
        //   ChunkAccess(ChunkPos, UpgradeData, LevelHeightAccessor, PalettedContainerFactory, long, LevelChunkSection[], BlendingData)
        //   Slots: this=0, ChunkPos=1, UpgradeData=2, LevelHeightAccessor=3, PalettedContainerFactory=4, long=5+6, Section[]=7, BlendingData=8

        AbstractInsnNode lastReturn = null;
        for (AbstractInsnNode insn = method.instructions.getLast(); insn != null; insn = insn.getPrevious()) {
            if (insn.getOpcode() == Opcodes.RETURN) {
                lastReturn = insn;
                break;
            }
        }
        if (lastReturn == null) return;

        InsnList patch = new InsnList();
        // ChunkHook.onChunkAccessInit(this, chunkPos, sections, heightAccessor)
        // 使用字段而非参数，因为字段已在构造函数体中赋值
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));  // this
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CHUNK_POS_FIELD, CHUNK_POS_DESC));
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, SECTIONS_FIELD, SECTIONS_DESC));
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, HEIGHT_ACCESSOR_FIELD, HEIGHT_ACCESSOR_DESC));

        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "onChunkAccessInit",
            "(Lnet/minecraft/world/level/chunk/ChunkAccess;"
            + CHUNK_POS_DESC
            + SECTIONS_DESC
            + HEIGHT_ACCESSOR_DESC
            + ")V", false));

        method.instructions.insertBefore(lastReturn, patch);
    }

    // ========================================================================
    // markUnsaved HEAD: ChunkHook.onMarkUnsaved()
    // ========================================================================

    private void injectMarkUnsavedHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "onMarkUnsaved", "()V", false));
        method.instructions.insert(patch);
    }

    // ========================================================================
    // isUnsaved HEAD: Boolean override = ChunkHook.isUnsavedOverride(this, this.unsaved, chunkPos, heightAccessor)
    //   if (override != null) return override.booleanValue();
    // ========================================================================

    private void injectIsUnsavedHook(MethodNode method) {
        InsnList patch = new InsnList();
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, UNSAVED_FIELD, "Z"));
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CHUNK_POS_FIELD, CHUNK_POS_DESC));
        patch.add(new VarInsnNode(Opcodes.ALOAD, 0));
        patch.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, HEIGHT_ACCESSOR_FIELD, HEIGHT_ACCESSOR_DESC));
        patch.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK, "isUnsavedOverride",
            "(Lnet/minecraft/world/level/chunk/ChunkAccess;Z"
            + CHUNK_POS_DESC + HEIGHT_ACCESSOR_DESC
            + ")Ljava/lang/Boolean;", false));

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
}
