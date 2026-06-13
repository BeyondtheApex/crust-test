// ============================================================================
// floorDiv / floorMod - 向下取整除法和取模
// 精確匹配 Java Math.floorDiv / Math.floorMod 行為
// ============================================================================

int floorDivInt(int a, int b) {
    // 使用位運算實現，避免條件分支
    // 原理：當 a 和 b 異號且有餘數時，需要額外減 1
    int q = a / b;
    int r = a - q * b;
    return q - int((r != 0) && ((r ^ b) < 0));
}

int floorModInt(int a, int b) {
    // 結果始終非負（當 b > 0 時）
    return ((a % b) + b) % b;
}
