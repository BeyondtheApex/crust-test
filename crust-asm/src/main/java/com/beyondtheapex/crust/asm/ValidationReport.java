package com.beyondtheapex.crust.asm;

import java.util.List;
import java.util.Map;

/**
 * 整体验证报告，汇总所有变换的验证结果。
 */
public record ValidationReport(
    List<ValidationResult> results,
    int totalTransformers,
    int passedCount,
    int failedCount,
    int partialCount
) {
    /**
     * 从结果列表构建报告。
     */
    public static ValidationReport from(List<ValidationResult> results) {
        int passed = 0, failed = 0, partial = 0;
        for (var r : results) {
            if (!r.passed()) {
                failed++;
            } else if (!r.missingOptional().isEmpty()) {
                partial++;
            } else {
                passed++;
            }
        }
        return new ValidationReport(results, results.size(), passed, failed, partial);
    }

    /** 是否所有必须的变换都通过了验证 */
    public boolean allRequiredPassed() {
        return failedCount == 0;
    }

    /** 生成人类可读的报告 */
    public String toReportString() {
        var sb = new StringBuilder();
        sb.append("=== Crust ASM 验证报告 ===\n");
        sb.append("总计: ").append(totalTransformers)
          .append("  通过: ").append(passedCount)
          .append("  失败: ").append(failedCount)
          .append("  部分: ").append(partialCount).append('\n');

        for (var r : results) {
            String status = !r.passed() ? "FAIL" :
                !r.missingOptional().isEmpty() ? "PARTIAL" : "OK";
            sb.append("  [").append(status).append("] ")
              .append(r.transformerName())
              .append(" → ").append(r.targetClass()).append('\n');

            for (var msg : r.messages()) {
                sb.append("    ").append(msg).append('\n');
            }
        }
        return sb.toString();
    }
}
