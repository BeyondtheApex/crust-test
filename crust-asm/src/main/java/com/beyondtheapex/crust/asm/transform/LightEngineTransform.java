package com.beyondtheapex.crust.asm.transform;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.TransformTarget;
import org.objectweb.asm.tree.ClassNode;

/**
 * 光照引擎 ASM 变换。
 * 替代原 LevelLightEngineMixin / ThreadedLevelLightEngineMixin：
 * 将光照计算转发到 Crust native 光照引擎。
 */
@TransformTarget(
    targetClass = "net/minecraft/world/level/lighting/LevelLightEngine",
    requiredMethods = {
        "checkBlock;(Lnet/minecraft/core/BlockPos;)V"
    },
    optionalMethods = {
        "runLightUpdates;()I"
    },
    description = "光照引擎 native 替换"
)
public class LightEngineTransform extends CrustClassTransformer {

    @Override
    public void transform(ClassNode classNode) {
        // TODO: 从现有 LevelLightEngineMixin 迁移
        //  1. 替换 checkBlock 方法体（@Overwrite 等效）
        //  2. 插入 native 光照引擎调用
        //  3. 调用目标: com/beyondtheapex/crust/mc/hook/LightHook
    }
}
