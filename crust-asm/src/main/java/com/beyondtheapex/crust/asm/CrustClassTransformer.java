package com.beyondtheapex.crust.asm;

import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.MethodNode;

/**
 * 所有 Crust ASM 变换的基类。
 * <p>
 * 子类必须：
 * 1. 标注 {@link TransformTarget} 声明目标类/方法
 * 2. 实现 {@link #transform(ClassNode)} 执行实际变换
 * <p>
 * 框架会在变换前自动验证目标方法是否存在。
 */
public abstract class CrustClassTransformer {

    /**
     * 检查方法是否匹配指定的名称和描述符。
     * 用于替代 switch (method.name) 以避免重载方法的误匹配。
     */
    protected static boolean matches(MethodNode method, String name, String descriptor) {
        return name.equals(method.name) && descriptor.equals(method.desc);
    }

    private final TransformTarget target;
    private boolean validated = false;
    private boolean validationPassed = false;

    protected CrustClassTransformer() {
        this.target = getClass().getAnnotation(TransformTarget.class);
        if (this.target == null) {
            throw new IllegalStateException(
                getClass().getName() + " 必须标注 @TransformTarget");
        }
    }

    /** 获取此变换的目标声明 */
    public TransformTarget getTarget() {
        return target;
    }

    /** 获取目标类的内部名 */
    public String getTargetClassName() {
        return target.targetClass();
    }

    /**
     * 对目标 ClassNode 执行 ASM 变换。
     * 只有在验证通过后才会被调用。
     */
    public abstract void transform(ClassNode classNode);

    /**
     * 验证目标类是否满足此变换的要求。
     * 由 {@link TransformValidation} 调用，结果被缓存。
     */
    public ValidationResult validate(ClassNode classNode) {
        return TransformValidation.validate(this.target, classNode);
    }

    /** 标记验证完成 */
    public void setValidationResult(boolean passed) {
        this.validated = true;
        this.validationPassed = passed;
    }

    public boolean isValidated() { return validated; }
    public boolean isValidationPassed() { return validationPassed; }

    @Override
    public String toString() {
        String desc = target.description().isEmpty()
            ? getClass().getSimpleName()
            : target.description();
        return desc + " → " + target.targetClass();
    }
}
