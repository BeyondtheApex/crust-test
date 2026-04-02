package com.beyondtheapex.crust.asm;

import java.util.List;

/**
 * 单个变换的验证结果。
 */
public record ValidationResult(
    String transformerName,
    String targetClass,
    boolean passed,
    List<String> missingRequired,
    List<String> missingOptional,
    List<String> messages
) {
    public static ValidationResult success(String name, String target) {
        return new ValidationResult(name, target, true, List.of(), List.of(), List.of());
    }

    public static ValidationResult failure(String name, String target,
                                           List<String> missingRequired,
                                           List<String> missingOptional,
                                           List<String> messages) {
        return new ValidationResult(name, target, false,
            missingRequired, missingOptional, messages);
    }

    public static ValidationResult partial(String name, String target,
                                           List<String> missingOptional,
                                           List<String> messages) {
        return new ValidationResult(name, target, true,
            List.of(), missingOptional, messages);
    }
}
