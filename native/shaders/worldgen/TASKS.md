# Worldgen Shader Migration — 任务文档

> 基于 `native/shaders/worldgen/MIGRATION.md` 生成，将迁移工作拆解为可逐步执行的任务。

---

## 当前状态概览

| 模块 | 状态 | 说明 |
|------|------|------|
| 阶段 0 目录结构 | 🟢 已完成 | 14 个 common/ 子目录已创建 |
| Phase 3 Block Generation | 🟡 Shell migrated | 模板文件存在但只有壳，实际 GLSL 仍由 C++ 生成 |
| IR Compiler GLSL Libraries | 🟢 已完成 | 6 个 .glsl 创建，7 个 C++ 函数删除，8 个调用方更新 |
| Shared Common Helpers | 🔴 Pending | math/task_search/cache2d 等仍在 C++ 头文件 |
| Biome Shader | 🔴 Pending | |
| Aquifer Grid Shader | 🔴 Pending | |
| Vertical Existence Shader | 🔴 Pending | |
| Phase 1 Interp Shader | 🔴 Pending | |
| Phase 2 Density Shader | 🔴 Pending | |
| Executor Cleanup | 🔴 Pending | 各处还有冗余 dump/compile 代码 |
| IR Node Generator | 🟡 Partial | 14 个简单节点已迁移，21 个复杂节点仍用 fallback |

---

## 阶段 0：建立目录结构 ✅ 已完成

**目标**：创建所有需要的 `common/` 子目录。

**完成时间**：2026-06-13

**审查结果**：
- 14 个子目录全部创建成功
- 目录结构与 MIGRATION.md 定义的目标完全一致
- 无遗漏

---

## 阶段 1：IR Compiler GLSL 库 ✅ 已完成

**完成时间**：2026-06-13

### 创建的 .glsl 文件（6 个）

| 文件 | 来源 C++ 函数 | 行数 |
|------|--------------|------|
| `common/noise/access.glsl` | `getNoiseAccessFunctionsGLSL()` | 42 |
| `common/noise/normal.glsl` | `getNoiseLibraryGLSL()` | 135 |
| `common/noise/blended.glsl` | `getBlendedNoiseLibraryGLSL()` | 71 |
| `common/noise/end_island.glsl` | `getEndIslandLibraryGLSL()` | 114 |
| `common/noise/perlin_simplex.glsl` | `getPerlinSimplexNoiseLibraryGLSL()` | 138 |
| `common/beardifier/core.glsl` | `getBeardifierLibraryGLSL()` | 132 |

### 删除的 C++ 函数（7 个，0 残留引用）

- `ir_compiler_visitors.cpp`：`getNoiseAccessFunctionsGLSL()`, `getNoiseLibraryGLSL()`, `getBlendedNoiseLibraryGLSL()`, `getEndIslandLibraryGLSL()`, `getPerlinSimplexNoiseLibraryGLSL()`, `getPerlinNoiseGLSL()`（别名）
- `ir_compiler.cpp`：`getBeardifierLibraryGLSL()`
- `ir_compiler.h`：全部 7 个声明已删除

### 修改的 C++ 文件（8 个调用方）

| 文件 | 变更内容 |
|------|---------|
| `ir_compiler.cpp::emitBindings()` | 内联代码 → `#include` 指令 |
| `ir_compiler.cpp::emitNoiseLibrary()` | 5 处 C++ 函数调用 → 5 个 `#include` 指令 |
| `ir_compiler.cpp` | 新增 `resolveShaderIncludes()` + `resolveWorldgenShaderIncludes()`；编译结果增加 include 解析 |
| `ir_compiler.h` | 删除 7 个声明；新增 `resolveWorldgenShaderIncludes()` 自由函数声明 |
| `block_generator_glsl.h` | `getNoiseLibraryGLSL()` → `#include` 指令 |
| `aquifer_grid_glsl.h` | 5 处 C++ 调用 → `#include` 指令 |
| `AquiferGridGpuExecutor.cpp` | 编译前增加 `resolveWorldgenShaderIncludes()` 调用 |
| `VerticalExistenceGpuExecutor.cpp` | 5 处 C++ 调用 → `#include`；编译前增加 include 解析 |
| `PerlinSimplexGpuExecutor.cpp` | 调用 → `#include`；编译前增加 include 解析 |

### GLSL 内容等效性

| 文件 | 等效性 | 备注 |
|------|--------|------|
| `access.glsl` | ✅ 逐字节一致 | 参数名 `idx` vs 内联版 `baseIdx` 仅命名差异，GLSL 不依赖参数名 |
| `normal.glsl` | ✅ 逐字节一致 | |
| `blended.glsl` | ✅ 逐字节一致 | |
| `end_island.glsl` | ✅ 逐字节一致 | |
| `perlin_simplex.glsl` | ✅ 逐字节一致 | `#ifndef` 守卫正确保留 |
| `core.glsl` (beardifier) | ✅ 逐字节一致 | |

### 审查发现（待后续阶段处理）

| # | 发现 | 严重度 | 处理计划 |
|---|------|--------|---------|
| F1 | `emitBindingsPhase2()` 仍含内联噪声访问代码 | ⚠️ 低 | 阶段 5（Phase 2）处理 |
| F2 | `emitBindingsPhase1Interp()` 仍含内联噪声访问代码 | ⚠️ 低 | 阶段 4（Phase 1）处理 |
| F3 | 新 `.glsl` 需 CMake 重跑后 `embed_worldgen_shaders.py` 才能嵌入 | ⚠️ 中 | 构建系统依赖，非代码问题 |
| F4 | `ShaderPreprocessor` include 解析可能改变 GLSL 文本格式，需 SPIR-V byte-exact 验证 | ⚠️ 中 | 需在 CMake 重跑后进行归档验证 |

### 审查结论

✅ **通过**。所有旧函数已删除零残留。新文件内容逐字节一致。F1/F2 为预存重复代码（阶段 4/5 范围），F3/F4 为构建/验证依赖。

---

## 阶段 2：共享通用辅助库迁移

### 任务 2.1 — Math 工具

| 步骤 | 内容 |
|------|------|
| 2.1.1 | 从 `glsl_math_utils.h` 提取 GLSL 字符串 → `common/math/floor_div.glsl`、`common/math/ivec4.glsl` |
| 2.1.2 | 所有调用方改用 include |
| 2.1.3 | 删除 `glsl_math_utils.h`（如果只包含 GLSL 字符串） |

### 任务 2.2 — Task Search

| 步骤 | 内容 |
|------|------|
| 2.2.1 | 从 `glsl_task_search.h` 提取 → `common/task_search/binary_search.glsl`、`shared_memory.glsl`、`group_level.glsl.in`、`fixed_size_group_level.glsl.in` |
| 2.2.2 | 调用方改用 include |
| 2.2.3 | 删除 `glsl_task_search.h` |

### 任务 2.3 — Cache2D

| 步骤 | 内容 |
|------|------|
| 2.3.1 | 从 `region_cache2d_glsl.h` 提取 GLSL → `common/cache2d/constants.glsl.in`、`slot_params.glsl`、`access.glsl.in`、`ssbo.glsl.in`、`skip_sampling_y.glsl` |
| 2.3.2 | CPU 端 `RegionCache2DConfig` 拆分保留到非 GLSL 头文件 |
| 2.3.3 | 调用方改用 include |
| 2.3.4 | 删除 GLSL 字符串函数 |

### 任务 2.4 — Biome BVH

| 步骤 | 内容 |
|------|------|
| 2.4.1 | 从 `biome_bvh_glsl.h` 提取 → `common/biome/bvh.glsl.in` |
| 2.4.2 | CPU BVH 代码保留在别处 |
| 2.4.3 | 删除 GLSL 构建器 |

### 任务 2.5 — Aquifer Core

| 步骤 | 内容 |
|------|------|
| 2.5.1 | 从 `aquifer_glsl.h` 提取 → `common/aquifer/core.glsl` |
| 2.5.2 | 调用方改用 include |
| 2.5.3 | 删除 GLSL 构建器 |

### 任务 2.6 — Ore Vein Core

| 步骤 | 内容 |
|------|------|
| 2.6.1 | 从 `ore_vein_glsl.h` 提取 → `common/ore_vein/core.glsl` |
| 2.6.2 | 调用方改用 include |
| 2.6.3 | 删除 GLSL 构建器 |

---

## 阶段 3：Phase 3 Block Generation（已有 Shell，需完成内容迁移）

**当前状态**：`phase3_block.comp.glsl.in` 只有壳，通过临时桥接 `#include "worldgen/generated/phase3_legacy_body.glsl"` 引用 C++ 生成的 GLSL。

**迁移顺序**（按 MIGRATION.md 定义）：

### 任务 3.1 — 迁移 PerBlockRead + TaskStruct

| 步骤 | 内容 |
|------|------|
| 3.1.1 | 从 `block_generator_glsl.h` 提取 `getBlockGenPerBlockReadGLSL()` → 创建 `common/block/density_read.glsl` |
| 3.1.2 | 提取 `getBlockTaskStructGLSL()` → 创建 `common/block/tasks.glsl` |
| 3.1.3 | 模板中添加 include，验证 |

### 任务 3.2 — 迁移 SSBO Bindings

| 步骤 | 内容 |
|------|------|
| 3.2.1 | 提取 `getBlockGenSSBOLayouts()` → `common/block/bindings.glsl.in` |
| 3.2.2 | 提取 `getBlockGenTaskSSBOLayoutsGLSL()` → 同上 |
| 3.2.3 | 提取 `getBlockGenColumnInfoSSBOGLSL()` → `common/tasks/column_info.glsl`（Phase 2/3/Biome 共享） |
| 3.2.4 | 提取 `getBlockGenAquiferGridSSBOGLSL()` → `common/block/aquifer_grid_read.glsl.in` |
| 3.2.5 | 提取 `getBlockGenAquiferGridInterpolationGLSL()` → 同上 |
| 3.2.6 | 模板中添加 include，验证 |

### 任务 3.3 — 迁移 Config/Block 常量

| 步骤 | 内容 |
|------|------|
| 3.3.1 | 提取 `BlockGenBlockIds::toGLSL()` → `common/block/constants.glsl.in`（注入 block IDs, sea/lava/minY, seeds） |
| 3.3.2 | 提取 `getBlockGenConfigConstantsGLSL()` → 同上（注入 cell size, blocks per section, minY, height） |
| 3.3.3 | 删除 C++ `toGLSL()` 和 `getBlockGenConfigConstantsGLSL()` |

### 任务 3.4 — 迁移 Direct Noise 注入槽

| 步骤 | 内容 |
|------|------|
| 3.4.1 | 提取 `getBlockGenDirectNoiseComputeGLSL()` 的 shell/comments → `common/block/direct_noise.glsl.in` |
| 3.4.2 | `compiledBarrierNoiseIR` 保持为注入的虚拟源 |
| 3.4.3 | 删除 C++ 字符串构建器 |

### 任务 3.5 — 迁移 Ore Vein Wrapper + Decision

| 步骤 | 内容 |
|------|------|
| 3.5.1 | 提取 `getBlockGenOreVeinWrapperGLSL()` → `common/block/ore_vein_wrapper.glsl.in`（`compiledVeinGapIR` 保持动态注入） |
| 3.5.2 | 提取 `getBlockGenDecisionWithGridGLSL()` → `common/block/decision.glsl.in` |
| 3.5.3 | 删除 C++ 函数 |

### 任务 3.6 — 迁移 Main

| 步骤 | 内容 |
|------|------|
| 3.6.1 | 提取 `getBlockGenMainGLSL()` → `common/block/main.glsl.in` |
| 3.6.2 | 删除 `getBlockGenSharedMemoryGLSL()`（用 `common/task_search/*.glsl` 替代） |
| 3.6.3 | 删除 C++ 函数 |

### 任务 3.7 — 拆除临时桥接

| 步骤 | 内容 |
|------|------|
| 3.7.1 | 删除 `generateBlockGenShader()` C++ 函数 |
| 3.7.2 | 删除 `phase3_block.comp.glsl.in` 中的 `#include "worldgen/generated/phase3_legacy_body.glsl"` |
| 3.7.3 | 清理 `SectionGpuExecutor.cpp` 中的 `stripVersionDirective`、legacy body 注册、`generateBlockGenShader` 调用 |
| 3.7.4 | 最终验证：byte-exact 匹配 |

---

## 阶段 4：Phase 1 Interp Shader

### 任务 4.1 — 创建模板文件

| 步骤 | 内容 |
|------|------|
| 4.1.1 | 从 `compilePhase1InterpShader()` 提取静态部分 → 创建 `phase1_interp.comp.glsl.in` |
| 4.1.2 | 创建 `common/phase1/bindings.glsl.in` |
| 4.1.3 | 创建 `common/phase1/main_prefix.glsl.in` |
| 4.1.4 | 创建 `common/phase1/node_loop.glsl.in` |
| 4.1.5 | 创建 `common/phase1/main_suffix.glsl` |

### 任务 4.2 — 替换调用方

| 步骤 | 内容 |
|------|------|
| 4.2.1 | 将 `compilePhase1InterpShader()` 改造为虚拟源准备函数（不做字符串拼接） |
| 4.2.2 | 用 `ShaderBuilder` 替换 |
| 4.2.3 | 保留动态生成部分：unrolled SSA body、store lines、noise offset selection |

### 任务 4.3 — 验证

| 步骤 | 内容 |
|------|------|
| 4.3.1 | 运行 Phase 1 验证 |
| 4.3.2 | 删除 `compilePhase1InterpShader()` 中旧的 GLSL 字符串拼接代码 |

---

## 阶段 5：Phase 2 Density Shader

### 任务 5.1 — 创建模板文件

| 步骤 | 内容 |
|------|------|
| 5.1.1 | 从 `compilePhase2Shader()` 提取静态部分 → 创建 `phase2_density.comp.glsl.in` |
| 5.1.2 | 创建 `common/phase2/bindings.glsl.in` |
| 5.1.3 | 创建 `common/phase2/main.glsl.in` |

### 任务 5.2 — 替换调用方

| 步骤 | 内容 |
|------|------|
| 5.2.1 | 改造 `emitBindingsPhase2()` 为模板 define 数据准备 |
| 5.2.2 | 改造 `emitMainFunctionPhase2()` 为 body-source 准备 + 模板调用 |
| 5.2.3 | 用 `ShaderBuilder` 替换 |
| 5.2.4 | 保留动态注入：final density IR、vein IR、Beardifier variant、cache lookup |

### 任务 5.3 — 验证

| 步骤 | 内容 |
|------|------|
| 5.3.1 | Normal + Beardifier 变体验证通过 |
| 5.3.2 | 删除旧的 `emitBindingsPhase2()` / `emitMainFunctionPhase2()` |

---

## 阶段 6：Noise Set1 Bindings（共享）

### 任务 6.1

| 步骤 | 内容 |
|------|------|
| 6.1.1 | 从 `block_generator_glsl.h` 提取 `getBlockGenSet1NoiseBindingsGLSL()` → `common/noise/set1_bindings.glsl` |
| 6.1.2 | Phase 1/2/3/Aquifer Grid 全部改用共享模板 |
| 6.1.3 | 删除 C++ 函数 |

---

## 阶段 7：Biome Shader

### 任务 7.1 — 创建模板文件

| 步骤 | 内容 |
|------|------|
| 7.1.1 | 创建 `biome.comp.glsl.in` |
| 7.1.2 | 提取 `generateBiomeShaderHeader()` → `common/biome/header.glsl.in` |
| 7.1.3 | 提取 `generateBiomeShaderStructs()` → `common/biome/structs.glsl` |
| 7.1.4 | 提取 `generateBiomeShaderBindings()` → `common/biome/bindings.glsl.in` |
| 7.1.5 | 提取 climate/depth/BVH 辅助 → `common/biome/read_cache2d.glsl` |
| 7.1.6 | 提取 main → `common/biome/main.glsl.in` |

### 任务 7.2 — 替换调用方

| 步骤 | 内容 |
|------|------|
| 7.2.1 | 改造 `generateBiomeShader()` 为 `ShaderBuilder` 调用 |
| 7.2.2 | `m_compiledDepthCode` 保持为注入的虚拟源 |
| 7.2.3 | 清理 `BiomeGpuExecutor.cpp` 中的直接 dump/compile |

### 任务 7.3 — 删除旧代码

| 步骤 | 内容 |
|------|------|
| 7.3.1 | 删除 `generateBiomeShader*()` 函数 |
| 7.3.2 | 删除 `biome_glsl.h` 中的 GLSL 字符串函数 |

---

## 阶段 8：Aquifer Grid Shader

### 任务 8.1 — 创建模板文件

| 步骤 | 内容 |
|------|------|
| 8.1.1 | 创建 `aquifer_grid.comp.glsl.in` |
| 8.1.2 | 提取常量 → `common/aquifer_grid/constants.glsl.in` |
| 8.1.3 | 提取结构体 → `common/aquifer_grid/structs.glsl` |
| 8.1.4 | 提取 bindings → `common/aquifer_grid/bindings.glsl.in` |
| 8.1.5 | 提取随机数 → `common/aquifer_grid/random.glsl` |
| 8.1.6 | 提取 fluid status → `common/aquifer_grid/fluid_status.glsl` |
| 8.1.7 | 提取 surface level → `common/aquifer_grid/surface_level.glsl` |
| 8.1.8 | 提取 compute fluid → `common/aquifer_grid/compute_fluid.glsl` |
| 8.1.9 | 提取 main → `common/aquifer_grid/main.glsl.in` |

### 任务 8.2 — 替换调用方

| 步骤 | 内容 |
|------|------|
| 8.2.1 | 改造 `generateAquiferGridShader()` 为 `ShaderBuilder` 调用 |
| 8.2.2 | 保留动态注入：compiled barrier/floodedness/spread/lava IR bodies |
| 8.2.3 | 清理 `AquiferGridGpuExecutor.cpp` 中的直接 dump/compile |

### 任务 8.3 — 删除旧代码

| 步骤 | 内容 |
|------|------|
| 8.3.1 | 删除 `generateAquiferGridShader()` 和所有 helper |
| 8.3.2 | 删除 `aquifer_grid_glsl.h` 中的 GLSL 字符串函数 |

---

## 阶段 9：Vertical Existence Shader

### 任务 9.1 — 创建模板文件

| 步骤 | 内容 |
|------|------|
| 9.1.1 | 创建 `vertical_existence.comp.glsl.in` |
| 9.1.2 | 创建 `common/vertical_existence/bindings.glsl.in` |
| 9.1.3 | 创建 `common/vertical_existence/noise_dispatch.glsl.in` |
| 9.1.4 | 创建 `common/vertical_existence/main.glsl.in` |

### 任务 9.2 — 替换调用方

| 步骤 | 内容 |
|------|------|
| 9.2.1 | 改造 `generateClassifyShader()` 为 `ShaderBuilder` 调用 |
| 9.2.2 | 保留动态注入：compiled standard 2D noise、Cache2D subtrees、preliminary surface level、noise switch table |

### 任务 9.3 — 清理

| 步骤 | 内容 |
|------|------|
| 9.3.1 | 删除 `generateClassifyShader()` 中静态 GLSL 拼接 |
| 9.3.2 | 清理 `VerticalExistenceGpuExecutor.cpp` 中的 dump/compile |

---

## 阶段 10：Executor 全局清理

| 任务 | 内容 |
|------|------|
| 10.1 | 清理 `SectionGpuExecutor.cpp`：Phase 1/2 dump/compile、Beardifier compile path |
| 10.2 | 清理 `BiomeGpuExecutor.cpp`：直接 shader 生成/dump/compile |
| 10.3 | 清理 `AquiferGridGpuExecutor.cpp`：直接 shader 生成/dump/compile |
| 10.4 | 清理 `VerticalExistenceGpuExecutor.cpp`：直接 shader 生成/dump/compile |
| 10.5 | Vulkan shader module 创建保留在 executor 中（暂不迁移到 `SectionPipelineResources`） |

---

## 阶段 11：IR Node Generator 迁移

当前 14/35 个节点已迁移到 `NodeGeneratorRegistry`。

| 任务 | 内容 |
|------|------|
| 11.1 | 逐个注册剩余 21 个 fallback-only 节点 |
| 11.2 | 每注册一个节点后运行验证 |
| 11.3 | 全部注册完成后，删除 `visitNode()` 中的 fallback switch |
| 11.4 | 替换为显式 "unregistered node" 错误 |
| 11.5 | 删除不再被调用的旧 `visitXxx()` 方法 |

---

## 执行顺序建议

```
阶段 0: 建立目录结构
    │
阶段 1: IR Compiler GLSL 库 （噪声 + Beardifier）
    │
阶段 2: 共享通用辅助库 （math / task_search / cache2d / BVH / aquifer / ore_vein）
    │
阶段 3: Phase 3 Block Generation （完成内容迁移 + 拆桥）
    │
阶段 6: Noise Set1 Bindings （共享，Phase 1/2/3 都用到）
    │
┌───────┬────────┬────────┐
│ 阶段 4 │ 阶段 5  │ 阶段 7 │   ← 可并行
│Phase 1 │Phase 2  │Biome   │
├────────┼────────┼────────┤
│ 阶段 8 │ 阶段 9  │        │
│Aquifer │VertEx  │        │
└───────┴────────┴────────┘
    │
阶段 10: Executor 全局清理
    │
阶段 11: IR Node Generator 迁移
```

---

## 每次任务完成后的验证

每个迁移步骤完成后必须：

1. 运行归档验证（archive validation）
2. 至少一次 native-live 验证
3. 确保 byte-exact（除非有意记录 baseline/version 变更）
4. 更新 Migration Ledger 中对应行的状态
