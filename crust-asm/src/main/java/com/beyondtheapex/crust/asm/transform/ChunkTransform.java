package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.*;

/**
 * LevelChunk ASM 变换 — 区块生命周期管理
 *
 * <p>替代原 LevelChunkMixin。管理 Java Chunk 与 C++ ChunkColumn 的绑定，
 * 拦截 BlockEntity 操作，在 setLoaded(false) 时触发保存和卸载。</p>
 *
 * <h2>变换内容</h2>
 * <ol>
 *   <li>添加字段：ba_crust$core, worldId, chunkX, chunkZ, bound</li>
 *   <li>实现接口 {@code ICrustChunk} + {@code ChunkCoreHolder}</li>
 *   <li>生成 ICrustChunk 的 6 个方法 + ChunkCoreHolder.ba_crust$getChunkCore()</li>
 *   <li>在构造函数末尾初始化 core 字段</li>
 *   <li>注入 setBlockEntity / removeBlockEntity / setLoaded 钩子</li>
 * </ol>
 */
@TransformTarget(
    targetClass = "net/minecraft/world/level/chunk/LevelChunk",
    requiredMethods = {
        "setBlockEntity;(Lnet/minecraft/world/level/block/entity/BlockEntity;)V",
        "setLoaded;(Z)V",
    },
    optionalMethods = {
        "removeBlockEntity;(Lnet/minecraft/core/BlockPos;)V",
    },
    description = "LevelChunk 生命周期 + BlockEntity 拦截"
)
public class ChunkTransform extends CrustClassTransformer {

    private static final String TARGET = "net/minecraft/world/level/chunk/LevelChunk";
    private static final String HOOK = "com/beyondtheapex/crust/mc/hook/ChunkHook";
    private static final String CORE_TYPE = "com/beyondtheapex/crust/mc/core/LevelChunkCore";
    private static final String CORE_DESC = "L" + CORE_TYPE + ";";
    private static final String CORE_FIELD = "ba_crust$core";
    private static final String ICRUST_CHUNK = "com/beyondtheapex/crust/mc/api/ICrustChunk";
    private static final String CORE_HOLDER = "com/beyondtheapex/crust/mc/hook/ChunkHook$ChunkCoreHolder";

    // 绑定状态字段
    private static final String WORLD_ID_FIELD = "ba_crust$worldId";
    private static final String CHUNK_X_FIELD = "ba_crust$chunkX";
    private static final String CHUNK_Z_FIELD = "ba_crust$chunkZ";
    private static final String BOUND_FIELD = "ba_crust$bound";

    // LevelChunk 有一个 level 字段（从 ChunkAccess 继承不到，LevelChunk 自己的）
    private static final String LEVEL_FIELD = "level";
    private static final String LEVEL_DESC = "Lnet/minecraft/world/level/Level;";

    @Override
    public void transform(ClassNode classNode) {
        addFields(classNode);
        addInterfaces(classNode);
        initCoreInConstructors(classNode);
        generateCoreGetter(classNode);
        generateICrustChunkMethods(classNode);
        injectHooks(classNode);
    }

    // ========================================================================
    // 1. 添加字段
    // ========================================================================

    private void addFields(ClassNode classNode) {
        classNode.fields.add(new FieldNode(Opcodes.ACC_PRIVATE, CORE_FIELD, CORE_DESC, null, null));
        classNode.fields.add(new FieldNode(Opcodes.ACC_PRIVATE, WORLD_ID_FIELD, "I", null, -1));
        classNode.fields.add(new FieldNode(Opcodes.ACC_PRIVATE, CHUNK_X_FIELD, "I", null, null));
        classNode.fields.add(new FieldNode(Opcodes.ACC_PRIVATE, CHUNK_Z_FIELD, "I", null, null));
        classNode.fields.add(new FieldNode(Opcodes.ACC_PRIVATE, BOUND_FIELD, "Z", null, null));
    }

    // ========================================================================
    // 2. 添加接口
    // ========================================================================

    private void addInterfaces(ClassNode classNode) {
        if (!classNode.interfaces.contains(ICRUST_CHUNK)) {
            classNode.interfaces.add(ICRUST_CHUNK);
        }
        if (!classNode.interfaces.contains(CORE_HOLDER)) {
            classNode.interfaces.add(CORE_HOLDER);
        }
    }

    // ========================================================================
    // 3. 构造函数末尾初始化 core = new LevelChunkCore()
    // ========================================================================

    private void initCoreInConstructors(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (!"<init>".equals(method.name)) continue;
            InsnList init = new InsnList();
            // this.ba_crust$core = new LevelChunkCore();
            init.add(new VarInsnNode(Opcodes.ALOAD, 0));
            init.add(new TypeInsnNode(Opcodes.NEW, CORE_TYPE));
            init.add(new InsnNode(Opcodes.DUP));
            init.add(new MethodInsnNode(Opcodes.INVOKESPECIAL, CORE_TYPE, "<init>", "()V", false));
            init.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, CORE_FIELD, CORE_DESC));
            // this.ba_crust$worldId = -1;
            init.add(new VarInsnNode(Opcodes.ALOAD, 0));
            init.add(new InsnNode(Opcodes.ICONST_M1));
            init.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, WORLD_ID_FIELD, "I"));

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
    // 4. 生成 ChunkCoreHolder.ba_crust$getChunkCore()
    // ========================================================================

    private void generateCoreGetter(ClassNode classNode) {
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, "ba_crust$getChunkCore",
                "()" + CORE_DESC, null, null);
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, CORE_FIELD, CORE_DESC));
        m.instructions.add(new InsnNode(Opcodes.ARETURN));
        m.maxStack = 1;
        m.maxLocals = 1;
        classNode.methods.add(m);
    }

    // ========================================================================
    // 5. 生成 ICrustChunk 的 6 个方法
    // ========================================================================

    private void generateICrustChunkMethods(ClassNode classNode) {
        // int ba_crust$getWorldId() → return this.ba_crust$worldId;
        genFieldGetter(classNode, "ba_crust$getWorldId", "()I",
                WORLD_ID_FIELD, "I", Opcodes.IRETURN);

        // int ba_crust$getChunkX() → return this.ba_crust$chunkX;
        genFieldGetter(classNode, "ba_crust$getChunkX", "()I",
                CHUNK_X_FIELD, "I", Opcodes.IRETURN);

        // int ba_crust$getChunkZ() → return this.ba_crust$chunkZ;
        genFieldGetter(classNode, "ba_crust$getChunkZ", "()I",
                CHUNK_Z_FIELD, "I", Opcodes.IRETURN);

        // boolean ba_crust$isBound() → return this.ba_crust$bound;
        genFieldGetter(classNode, "ba_crust$isBound", "()Z",
                BOUND_FIELD, "Z", Opcodes.IRETURN);

        // void ba_crust$bind(int worldId, int chunkX, int chunkZ)
        generateBindMethod(classNode);

        // void ba_crust$release()
        generateReleaseMethod(classNode);
    }

    /** 生成简单字段 getter */
    private void genFieldGetter(ClassNode cn, String name, String desc,
                                String fieldName, String fieldDesc, int returnOp) {
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, name, desc, null, null);
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, fieldName, fieldDesc));
        m.instructions.add(new InsnNode(returnOp));
        m.maxStack = 1;
        m.maxLocals = 1;
        cn.methods.add(m);
    }

    /**
     * void ba_crust$bind(int worldId, int chunkX, int chunkZ) {
     *     this.ba_crust$worldId = worldId;
     *     this.ba_crust$chunkX = chunkX;
     *     this.ba_crust$chunkZ = chunkZ;
     *     this.ba_crust$bound = true;
     * }
     */
    private void generateBindMethod(ClassNode classNode) {
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, "ba_crust$bind", "(III)V", null, null);
        // this.ba_crust$worldId = worldId
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new VarInsnNode(Opcodes.ILOAD, 1));
        m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, WORLD_ID_FIELD, "I"));
        // this.ba_crust$chunkX = chunkX
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new VarInsnNode(Opcodes.ILOAD, 2));
        m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, CHUNK_X_FIELD, "I"));
        // this.ba_crust$chunkZ = chunkZ
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new VarInsnNode(Opcodes.ILOAD, 3));
        m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, CHUNK_Z_FIELD, "I"));
        // this.ba_crust$bound = true
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new InsnNode(Opcodes.ICONST_1));
        m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, BOUND_FIELD, "Z"));
        m.instructions.add(new InsnNode(Opcodes.RETURN));
        m.maxStack = 2;
        m.maxLocals = 4; // this + 3 int args
        classNode.methods.add(m);
    }

    /**
     * void ba_crust$release() {
     *     this.ba_crust$worldId = -1;
     *     this.ba_crust$bound = false;
     * }
     */
    private void generateReleaseMethod(ClassNode classNode) {
        MethodNode m = new MethodNode(Opcodes.ACC_PUBLIC, "ba_crust$release", "()V", null, null);
        // this.ba_crust$worldId = -1
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new InsnNode(Opcodes.ICONST_M1));
        m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, WORLD_ID_FIELD, "I"));
        // this.ba_crust$bound = false
        m.instructions.add(new VarInsnNode(Opcodes.ALOAD, 0));
        m.instructions.add(new InsnNode(Opcodes.ICONST_0));
        m.instructions.add(new FieldInsnNode(Opcodes.PUTFIELD, TARGET, BOUND_FIELD, "Z"));
        m.instructions.add(new InsnNode(Opcodes.RETURN));
        m.maxStack = 2;
        m.maxLocals = 1;
        classNode.methods.add(m);
    }

    // 目标方法描述符
    private static final String DESC_SET_BLOCK_ENTITY = "(Lnet/minecraft/world/level/block/entity/BlockEntity;)V";
    private static final String DESC_REMOVE_BLOCK_ENTITY = "(Lnet/minecraft/core/BlockPos;)V";
    private static final String DESC_SET_LOADED = "(Z)V";

    // ========================================================================
    // 6. 注入方法钩子
    // ========================================================================

    private void injectHooks(ClassNode classNode) {
        for (MethodNode method : classNode.methods) {
            if (matches(method, "setBlockEntity", DESC_SET_BLOCK_ENTITY)) {
                injectSetBlockEntityHook(method);
            } else if (matches(method, "removeBlockEntity", DESC_REMOVE_BLOCK_ENTITY)) {
                injectRemoveBlockEntityHook(method);
            } else if (matches(method, "setLoaded", DESC_SET_LOADED)) {
                injectSetLoadedHook(method);
            }
        }
    }

    /**
     * setBlockEntity(BlockEntity) 头部注入:
     * ChunkHook.onSetBlockEntity((LevelChunk)this, blockEntity);
     */
    private void injectSetBlockEntityHook(MethodNode method) {
        InsnList hook = new InsnList();
        hook.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this (LevelChunk)
        hook.add(new VarInsnNode(Opcodes.ALOAD, 1)); // blockEntity
        hook.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "onSetBlockEntity",
                "(Lnet/minecraft/world/level/chunk/LevelChunk;"
                        + "Lnet/minecraft/world/level/block/entity/BlockEntity;)V",
                false));
        method.instructions.insert(hook);
    }

    /**
     * removeBlockEntity(BlockPos) 头部注入:
     * ChunkHook.onRemoveBlockEntity((LevelChunk)this, pos);
     */
    private void injectRemoveBlockEntityHook(MethodNode method) {
        InsnList hook = new InsnList();
        hook.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        hook.add(new VarInsnNode(Opcodes.ALOAD, 1)); // pos
        hook.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "onRemoveBlockEntity",
                "(Lnet/minecraft/world/level/chunk/LevelChunk;"
                        + "Lnet/minecraft/core/BlockPos;)V",
                false));
        method.instructions.insert(hook);
    }

    /**
     * setLoaded(boolean) 头部注入:
     * ChunkHook.onSetLoaded((LevelChunk)this, loaded, this.level);
     *
     * 需要获取 LevelChunk 的 level 字段传入。
     */
    private void injectSetLoadedHook(MethodNode method) {
        InsnList hook = new InsnList();
        hook.add(new VarInsnNode(Opcodes.ALOAD, 0)); // this
        hook.add(new VarInsnNode(Opcodes.ILOAD, 1)); // loaded (boolean)
        // this.level
        hook.add(new VarInsnNode(Opcodes.ALOAD, 0));
        hook.add(new FieldInsnNode(Opcodes.GETFIELD, TARGET, LEVEL_FIELD, LEVEL_DESC));
        hook.add(new MethodInsnNode(Opcodes.INVOKESTATIC, HOOK,
                "onSetLoaded",
                "(Lnet/minecraft/world/level/chunk/LevelChunk;"
                        + "Z"
                        + "Lnet/minecraft/world/level/Level;)V",
                false));
        method.instructions.insert(hook);
    }
}
