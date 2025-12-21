## AI Agent 工作规则

### 文件创建/修改规则

**关键原则**：避免一次性处理超长文件。

1. **输出前估算行数**
2. **单次操作不超过 200 行**
3. **如果需要 >200 行，必须分段完成**：
   - 第一次：创建/写入前 ~180-200 行
   - 后续：使用 `replace_string_in_file` 在结尾追加
   - 重复直到完成

**示例**：如果需要创建 600 行代码：
```
步骤1: create_file → 写入前 ~180 行
步骤2: replace_string_in_file → 在末尾追加 ~180 行  
步骤3: replace_string_in_file → 在末尾追加 ~180 行
步骤4: replace_string_in_file → 追加剩余 ~60 行
```

### 反馈机制

**每次完成工作后**，必须使用 `mcp_mcp-feedback-_interactive_feedback` 工具：

```python
mcp_mcp-feedback-_interactive_feedback(
    project_directory="f:\\code\\mc\\crust",
    summary="已完成的工作摘要",
    timeout=600
)
```

这确保用户能够及时提供反馈，避免方向性错误。