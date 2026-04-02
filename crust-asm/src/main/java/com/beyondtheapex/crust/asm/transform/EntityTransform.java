package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.tree.ClassNode;

/**
 * Entity（实体）相关的 ASM 变换。
 * 替代原 EntityMixin：拦截实体的序列化/反序列化，
 * 使用 Crust native 存储。
 */
@TransformTarget(
    targetClass = "net/minecraft/world/entity/Entity",
    requiredMethods = {
        "saveWithoutId;(Lnet/minecraft/nbt/CompoundTag;)Lnet/minecraft/nbt/CompoundTag;"
    },
    optionalMethods = {
        "load;(Lnet/minecraft/nbt/CompoundTag;)V"
    },
    description = "Entity 序列化拦截"
)
public class EntityTransform extends CrustClassTransformer {

    @Override
    public void transform(ClassNode classNode) {
        // TODO: 从现有 EntityMixin 迁移
        //  1. 拦截 save/load 流程
        //  2. 调用目标: com/beyondtheapex/crust/mc/hook/EntityHook
    }
}
