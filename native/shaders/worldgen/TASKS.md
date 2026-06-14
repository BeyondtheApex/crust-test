# Worldgen Shader Migration — 任务文档

> 基于 `native/shaders/worldgen/MIGRATION.md` 生成，将迁移工作拆解为可逐步执行的任务。

---

## 当前状态概览

| 模块 | 状态 | 说明 |
|------|------|------|
| 阶段 0 目录结构 | 🟢 已完成 | 14 个 common/ 子目录已创建 |
| Phase 3 Block Generation | 🟢 已完成 | 10 个 .glsl 创建，1156 行 C++ 删除，临时桥接已拆除 |
| IR Compiler GLSL Libraries | 🟢 已完成 | 6 个 .glsl 创建，7 个 C++ 函数删除，8 个调用方更新 |
| Shared Common Helpers | 🟢 已完成 | 14 个 .glsl 创建，6 个 header 清理，3476 行删除 |
| Biome Shader | 🟢 已完成 | 已使用 `ShaderBuilder` + 嵌入模板路径 |
| Aquifer Grid Shader | 🟢 已完成 | 已使用 `ShaderBuilder` + 嵌入模板路径 |
| Vertical Existence Shader | 🟢 已完成 | 已使用 `ShaderBuilder` + 嵌入模板路径；动态 IR 作为虚拟源注册 |
| Phase 1 Interp Shader | 🟢 已完成 | 已使用嵌入模板 + `ShaderBuilder::build()` 管理预处理/编译/hash |
| Phase 2 Density Shader | 🟢 已完成 | 已使用嵌入模板 + `ShaderBuilder::build()` 管理预处理/编译/hash |
| Executor Cleanup | 🟢 已完成 | Phase1/2/3、Biome、Aquifer、VE 统一走 `ShaderBuilder`；executor 只保留 Vulkan module/pipeline 创建 |
| IR Node Generator | 🟢 已完成 | 默认 IR 节点全部通过 `BuiltinIRNodeGenerators` 注册；`visitNode()` fallback switch 已删除 |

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
| `ir_compiler.cpp` | 已删除 `resolveShaderIncludes()` + `resolveWorldgenShaderIncludes()`；主线统一走 `ShaderBuilder` |
| `ir_compiler.h` | 已删除旧 include-resolve 兼容声明 |
| `block_generator_glsl.h` | `getNoiseLibraryGLSL()` → `#include` 指令 |
| `aquifer_grid_glsl.h` | 5 处 C++ 调用 → `#include` 指令 |
| `AquiferGridGpuExecutor.cpp` | 已走 `ShaderBuilder`，不再需要独立 include-resolve 调用 |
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

### 审查发现（已复核）

| # | 发现 | 严重度 | 处理计划 |
|---|------|--------|---------|
| F1 | `emitBindingsPhase2()` 旧实现残留 | ✅ 已处理 | 已删除死代码，静态内容归 `common/phase2/*` |
| F2 | `emitBindingsPhase1Interp()` 旧实现残留 | ✅ 已处理 | 已删除死代码，静态内容归 `common/phase1/*` |
| F3 | 新 `.glsl` 需 CMake 重跑后 `embed_worldgen_shaders.py` 才能嵌入 | ⚠️ 中 | 构建系统依赖，非代码问题 |
| F4 | `ShaderPreprocessor` include 解析可能改变 GLSL 文本格式，需 SPIR-V byte-exact 验证 | ⚠️ 中 | 需在 CMake 重跑后进行归档验证 |

### 审查结论

✅ **通过**。所有旧 GLSL 库函数和 Phase 1/2 静态 binding/main 生成死代码已删除零残留。F3/F4 为构建/验证依赖。

---

## 阶段 2：共享通用辅助库迁移

### 任务 2.1 — Math 工具

| 步骤 | 内容 |
|------|------|
| 2.1.1 | 从 `glsl_math_utils.h` 提取 GLSL 字符串 → `common/math/floor_div.glsl`、`common/math/ivec4.glsl` |
| 2.1.2 | 所有调用方改用 include |
| 2.1.3 | 删除 `glsl_math_utils.h` ✅ |

### 任务 2.2 — Task Search

| 步骤 | 内容 |
|------|------|
| 2.2.1 | 从 `glsl_task_search.h` 提取 → `common/task_search/binary_search.glsl`、`shared_memory.glsl`、`group_level.glsl.in`、`fixed_size_group_level.glsl.in` |
| 2.2.2 | 调用方改用 include |
| 2.2.3 | 删除 `glsl_task_search.h` ✅ |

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
| 2.4.2 | Legacy standalone 测试 shader 保留在 `include/gpu/legacy/biome_bvh_test_glsl.h` |
| 2.4.3 | 删除 `biome_bvh_glsl.h` ✅ |

### 任务 2.5 — Aquifer Core

| 步骤 | 内容 |
|------|------|
| 2.5.1 | 从 `aquifer_glsl.h` 提取 → `common/aquifer/core.glsl` |
| 2.5.2 | 调用方改用 include |
| 2.5.3 | 删除 `aquifer_glsl.h` ✅ |

### 任务 2.6 — Ore Vein Core

| 步骤 | 内容 |
|------|------|
| 2.6.1 | 从 `ore_vein_glsl.h` 提取 → `common/ore_vein/core.glsl` |
| 2.6.2 | 调用方改用 include |
| 2.6.3 | 删除 `ore_vein_glsl.h` ✅ |

---

## 阶段 3：Phase 3 Block Generation ✅ 已完成

**当前状态**：`phase3_block.comp.glsl.in` 已直接 include `common/block/*` 组件；`SectionGpuExecutor` 只注册 BarrierNoise / VeinGap 动态 IR 虚拟源，不再注册 legacy body。

**迁移规范**：

- 固定任务查找片段 `common/task_search/fixed_size_group_level.glsl.in` 只能在 `main()` 内 include，因为它声明局部变量 `taskIdx` / `taskStartOffset`。
- `POINTS_PER_TASK` / `POINTS_PER_TASK_SHIFT` 当前由 C++ 传完整 GLSL literal，模板使用 `${NAME}`，不再追加 `u`。
- 新增模板变量优先使用裸数字，并在模板侧明确追加 `u`；如果沿用完整 GLSL literal，必须在清单或模板注释里写明。
- 完成迁移后不得再保留 `worldgen/generated/phase3_legacy_body.glsl` 或第二套 Phase 3 C++ 字符串源码。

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
| 5.2.1 | 静态 bindings 已由 `common/phase2/bindings.glsl.in` 接管，旧 `emitBindingsPhase2()` 已删除 |
| 5.2.2 | 静态 main shell 已由 `common/phase2/main.glsl.in` 接管，旧 `emitMainFunctionPhase2()` 已删除 |
| 5.2.3 | 已使用嵌入模板预处理；完整 `ShaderBuilder::build()` 编译/hash 接管属于后续阶段 12 |
| 5.2.4 | 保留动态注入：final density IR、vein IR、Beardifier variant、cache lookup |

### 任务 5.3 — 验证

| 步骤 | 内容 |
|------|------|
| 5.3.1 | Normal + Beardifier 变体验证通过 |
| 5.3.2 | 删除旧的 `emitBindingsPhase2()` / `emitMainFunctionPhase2()` ✅ |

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
| 7.1.1 | 已创建 `biome.comp.glsl.in` ✅ |
| 7.1.2 | 已提取 `generateBiomeShaderHeader()` → `common/biome/header.glsl.in` ✅ |
| 7.1.3 | 已提取 `generateBiomeShaderStructs()` → `common/biome/structs.glsl` ✅ |
| 7.1.4 | 已提取 `generateBiomeShaderBindings()` → `common/biome/bindings.glsl.in` ✅ |
| 7.1.5 | 已提取 climate/depth/BVH 辅助 → `common/biome/read_cache2d.glsl` ✅ |
| 7.1.6 | 已提取 main → `common/biome/main.glsl.in` ✅ |

### 任务 7.2 — 替换调用方

| 步骤 | 内容 |
|------|------|
| 7.2.1 | 已改为 `BiomeGpuExecutor.cpp` + `ShaderBuilder` 嵌入模板路径 ✅ |
| 7.2.2 | `m_compiledDepthCode` 已保持为注入的虚拟源 ✅ |
| 7.2.3 | `BiomeGpuExecutor.cpp` 已走 `ShaderBuilder` dump/compile ✅ |

### 任务 7.3 — 删除旧代码

| 步骤 | 内容 |
|------|------|
| 7.3.1 | 已删除 `generateBiomeShader*()` 函数 ✅ |
| 7.3.2 | 已删除 `biome_glsl.h` ✅ |

---

## 阶段 8：Aquifer Grid Shader

### 任务 8.1 — 创建模板文件

| 步骤 | 内容 |
|------|------|
| 8.1.1 | 已创建 `aquifer_grid.comp.glsl.in` ✅ |
| 8.1.2 | 已提取常量 → `common/aquifer_grid/constants.glsl.in` ✅ |
| 8.1.3 | 已提取结构体 → `common/aquifer_grid/structs.glsl` ✅ |
| 8.1.4 | 已提取 bindings → `common/aquifer_grid/bindings.glsl.in` ✅ |
| 8.1.5 | 已提取随机数 → `common/aquifer_grid/random.glsl` ✅ |
| 8.1.6 | 已提取 fluid status → `common/aquifer_grid/fluid_status.glsl` ✅ |
| 8.1.7 | 已提取 surface level → `common/aquifer_grid/surface_level.glsl` ✅ |
| 8.1.8 | 已提取 compute fluid → `common/aquifer_grid/compute_fluid.glsl` ✅ |
| 8.1.9 | 已提取 main → `common/aquifer_grid/main.glsl.in` ✅ |

### 任务 8.2 — 替换调用方

| 步骤 | 内容 |
|------|------|
| 8.2.1 | 已改为 `AquiferGridGpuExecutor.cpp` + `ShaderBuilder` 嵌入模板路径 ✅ |
| 8.2.2 | 已保留动态注入：compiled barrier/floodedness/spread/lava IR bodies ✅ |
| 8.2.3 | `AquiferGridGpuExecutor.cpp` 已走 `ShaderBuilder` dump/compile ✅ |

### 任务 8.3 — 删除旧代码

| 步骤 | 内容 |
|------|------|
| 8.3.1 | 已删除 `generateAquiferGridShader()` 和所有 helper ✅ |
| 8.3.2 | 已删除 `aquifer_grid_glsl.h` ✅ |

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
| 9.2.1 | 已改为 `compileClassifyShader()` + `ShaderBuilder` 嵌入模板路径 ✅ |
| 9.2.2 | 已保留动态注入：compiled standard 2D noise、Cache2D subtrees、preliminary surface level、noise switch table ✅ |

### 任务 9.3 — 清理

| 步骤 | 内容 |
|------|------|
| 9.3.1 | 已删除 `generateClassifyShader()` 静态 GLSL 拼接 ✅ |
| 9.3.2 | `VerticalExistenceGpuExecutor.cpp` 已走 `ShaderBuilder` dump/compile ✅ |

---

## 阶段 10：Executor 全局清理

| 任务 | 内容 |
|------|------|
| 10.1 | 清理 `SectionGpuExecutor.cpp`：Phase 1/2 dump/compile、Beardifier compile path |
| 10.2 | `BiomeGpuExecutor.cpp` 已走 `ShaderBuilder`，仅保留 shader module 创建 |
| 10.3 | `AquiferGridGpuExecutor.cpp` 已走 `ShaderBuilder`，仅保留 shader module 创建 |
| 10.4 | `VerticalExistenceGpuExecutor.cpp` 已走 `ShaderBuilder`，仅保留 shader module 创建 |
| 10.5 | Vulkan shader module 创建保留在 executor 中（暂不迁移到 `SectionPipelineResources`） |

---

## 阶段 11：IR Node Generator 迁移 ✅ 已完成

当前所有默认节点已迁移到 `NodeGeneratorRegistry`。`DensityIRCompiler::visitNode()`
只负责节点结果缓存、查找注册生成器、调用生成器；未注册节点会显式报错，不再
静默生成 `0.0` fallback。

| 任务 | 内容 |
|------|------|
| 11.1 | 已注册所有默认 IR 节点 ✅ |
| 11.2 | 已通过 `crust_native` 构建验证 ✅ |
| 11.3 | 已删除 `visitNode()` 中的 fallback switch ✅ |
| 11.4 | 已替换为显式 "unregistered node" 错误 ✅ |
| 11.5 | `visitXxx()` 已移出 `DensityIRCompiler`；默认语义由 `BuiltinIRNodeEmitters` 提供并由注册表绑定 ✅ |

---

## 2026-06-14 迁移收尾记录

### 已完成迁移状态

Shader 迁移主线已经进入收尾状态：

- `native/shaders/worldgen/` 已成为 Phase 1/2/3、Biome、Aquifer Grid、Vertical Existence 的 canonical GLSL 源。
- 主路径 shader 构建统一走 `ShaderBuilder`、嵌入模板和动态虚拟源注册。
- Phase 1/2/3、Biome、Aquifer Grid、Vertical Existence 的旧静态 GLSL string assembly 已从主路径移除。
- IR GLSL common library、math/task_search/cache2d/aquifer/ore_vein/biome BVH 等通用片段已迁入 `common/*`。
- 默认 IR node 语义已迁入 `NodeGeneratorRegistry` / `BuiltinIRNodeEmitters`，`visitNode()` fallback switch 已删除。
- `WorldgenPipelineSpec` / `WorldgenBufferLayout` 已成为主入口配置和 buffer/layout 派生基座。
- `SectionColumnABI` 已明确记录当前后端固定列 ABI：`sections[24]`、`uint32_t sectionMask`、`16x16x16` section。旧 `SECTIONS_PER_COLUMN` / `BLOCKS_PER_SECTION` alias 暂时保留，供历史调用点过渡。

### 当前过渡态

以下内容不是第二套事实来源，而是拆分完成前的过渡边界：

- `SectionGpuExecutorConfig`
- `VerticalExistenceExecutorConfig`
- `BiomeGpuExecutorConfig`
- `AquiferGridConfig`
- `FlatTaskBuilderConfig`
- `IRCompilerConfig`
- `BlockGenConfig`
- `RegionCache2DConfig`

这些 config 当前由 `WorldgenPipelineSpec` / `WorldgenBufferLayout` 派生后填充。后续不要把它们继续扩展成新的配置事实来源；新增世界高度、batch、binding、stride、buffer size 等字段时，应优先进入 `WorldgenPipelineSpec` 或 `WorldgenBufferLayout`。

### 下一步要同步留意

后续不建议单独“大清 config”。应在拆 `SectionGpuExecutor` 时同步收敛：

| 拆分目标 | 同步清理 |
|------|------|
| `SectionFrameRing` | 接管 `FrameContext`、per-frame buffer/fence/timeline/transfer state；frame buffer size 从 `WorldgenBufferLayout` 读取。 |
| `SectionPipelineResources` | 接管 shader module、pipeline、pipeline layout、descriptor set layout；binding 只读 `WorldgenDescriptorBindings`。 |
| `SectionCommandRecorder` | 接管 `recordFrameCommands()` / `recordTransferCommands()`；显式传入 frame resource view、spec/layout 和阶段 executor。 |
| `SectionReadback` | 接管 block/biome staging map、palette 转换和 `SectionData` 写入；只读 `WorldgenBufferLayout` 的 output stride/offset。 |
| 子 executor config 收敛 | 只保留模块局部输入，例如 compiled IR、BVH、runtime handles；移除可由 spec/layout 推导的字段。 |

### 仍需验证闭环

- `gpu_validation` 当前已经写入真实 `bufferLayoutHash` / `descriptorLayoutHash`，但 layout hash 仍是 validator mirror，不是 native runtime introspection。
- `glslHash` / `spirvHash` 仍是 `pending:worldgen-shader-builder`，后续需要把真实 shader hash 接入 artifact。
- 继续使用 archive validation 和 native-live golden 对比作为迁移 pass/fail 判定；单纯重构不应更新 golden。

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
