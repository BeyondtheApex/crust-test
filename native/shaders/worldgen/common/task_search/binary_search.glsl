// ============================================================================
// 統一二分查找函數 (所有 Phase 共用)
// ============================================================================
// 找到任務索引 i 使得 prefixSum[i] <= globalId < prefixSum[i+1]
//
// 複雜度: O(log N), 其中 N = taskCount
//
// 前提條件:
//   - prefixSum[0] = 0
//   - prefixSum[taskCount] = totalItems
//   - prefixSum 單調遞增
// ============================================================================

uint binarySearchTask(uint globalId) {
    uint left = 0u;
    uint right = uPrefixSum.taskCount;

    while (left < right) {
        uint mid = (left + right) >> 1u;
        if (uPrefixSum.prefixSum[mid + 1u] <= globalId) {
            left = mid + 1u;
        } else {
            right = mid;
        }
    }
    return left;
}
