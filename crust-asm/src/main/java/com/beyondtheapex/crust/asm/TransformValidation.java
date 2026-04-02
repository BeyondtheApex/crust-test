package com.beyondtheapex.crust.asm;

import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.MethodNode;

import java.util.ArrayList;
import java.util.List;

/**
 * 验证目标类是否满足变换要求。
 * 检查 {@link TransformTarget} 中声明的必须/可选方法是否存在。
 */
public final class TransformValidation {

    private TransformValidation() {}

    /**
     * 验证给定 ClassNode 是否满足 TransformTarget 的要求。
     *
     * @param target    变换目标声明
     * @param classNode 被检查的类
     * @return 验证结果
     */
    public static ValidationResult validate(TransformTarget target, ClassNode classNode) {
        String name = target.description().isEmpty()
            ? target.targetClass() : target.description();
        String targetClass = target.targetClass();

        List<String> missingRequired = new ArrayList<>();
        List<String> missingOptional = new ArrayList<>();
        List<String> messages = new ArrayList<>();

        // 检查必须方法
        for (String spec : target.requiredMethods()) {
            MethodSpec ms = MethodSpec.parse(spec);
            if (ms == null) {
                messages.add("无效的方法描述符: " + spec);
                missingRequired.add(spec);
                continue;
            }
            if (!hasMethod(classNode, ms)) {
                missingRequired.add(spec);
                messages.add("缺少必须方法: " + ms);
            }
        }

        // 检查可选方法
        for (String spec : target.optionalMethods()) {
            MethodSpec ms = MethodSpec.parse(spec);
            if (ms == null) {
                messages.add("无效的可选方法描述符: " + spec);
                continue;
            }
            if (!hasMethod(classNode, ms)) {
                missingOptional.add(spec);
                messages.add("缺少可选方法: " + ms);
            }
        }

        if (!missingRequired.isEmpty()) {
            return ValidationResult.failure(name, targetClass,
                missingRequired, missingOptional, messages);
        }
        if (!missingOptional.isEmpty()) {
            return ValidationResult.partial(name, targetClass,
                missingOptional, messages);
        }
        return ValidationResult.success(name, targetClass);
    }

    private static boolean hasMethod(ClassNode classNode, MethodSpec spec) {
        for (MethodNode mn : classNode.methods) {
            if (mn.name.equals(spec.name()) && mn.desc.equals(spec.descriptor())) {
                return true;
            }
        }
        return false;
    }

    /**
     * 解析 "methodName;methodDescriptor" 格式。
     */
    record MethodSpec(String name, String descriptor) {
        static MethodSpec parse(String spec) {
            int idx = spec.indexOf(';');
            if (idx <= 0 || idx >= spec.length() - 1) return null;
            return new MethodSpec(spec.substring(0, idx), spec.substring(idx + 1));
        }

        @Override
        public String toString() {
            return name + descriptor;
        }
    }
}
