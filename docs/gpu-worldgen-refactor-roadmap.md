# GPU Worldgen Refactor Roadmap

## 环境信息

- OS: Windows 11
- GPU: AMD RX series
- VS: 2026 (v18.6), MSVC 14.51
- VS Path: D:\Program Files\Microsoft Visual Studio\18\Community
- CMake: 4.2 (bundled with VS)
- Vulkan SDK: D:\VulkanSDK\1.4.335.0
- Python: C:\ProgramData\miniconda3\python.exe
- RenderDoc: C:\Program Files\RenderDoc\
- Project root: G:\mc\crust
- Build dir: G:\mc\crust\native\build

## 背景

当前 `native/src/gpu` 已经验证了世界生成模型的正确性，但代码维护成本很高：

- 大量 GLSL 代码以 C++ 字符串拼接形式存在，分布在 executor、`*_glsl.h` 和 IR compiler 中。
- `SectionGpuExecutor.cpp` 过大，同时负责 shader 生成、pipeline 创建、SSBO 分配、descriptor、任务上传、三重缓冲、命令录制和读回。
- 旧的单点 GPU executor、测试 executor 仍然编译进主库或测试目标，会持续牵引接口设计。
- 世界高度、生成 Y 范围、海平面、SSBO 容量、batch size、shader 变体等参数正在向数据驱动迁移，但仍有不少硬编码散落在 C++ 和 GLSL 生成逻辑里。

本次重构的目标不是改变生成算法，而是把已验证行为固定下来，并把维护路径收敛到一条清晰、可验证、可配置的三重缓冲世界生成管线。

## 当前主链路

主维护链路应该是：

```text
WorldGenerator
  -> IRCacheAnalyzer
  -> VerticalExistenceGpuExecutor
  -> GpuRegionCache2DPool
  -> SectionGpuExecutor
      -> Phase 1 Interp
      -> Phase 1.5 Biome
      -> Phase 2 Density
      -> Phase 2.5 Aquifer Grid
      -> Phase 3 Block Generation
      -> Staging Readback
```

关键文件：

- `native/include/gpu/WorldGenerator.h`
- `native/src/gpu/WorldGenerator.cpp`
- `native/include/gpu/SectionGpuExecutor.h`
- `native/src/gpu/SectionGpuExecutor.cpp`
- `native/src/gpu/VerticalExistenceGpuExecutor.cpp`
- `native/src/gpu/BiomeGpuExecutor.cpp`
- `native/src/gpu/AquiferGridGpuExecutor.cpp`
- `native/src/gpu/FlatTaskBuilder.cpp`
- `native/src/gpu/ir_compiler.cpp`
- `native/src/gpu/ir_compiler_visitors.cpp`

`WorldGenerator::executeSectionsPipelined()` 是未来主入口。它负责按 chunk column 分组、预分配 region slot、构造 VE 参数、提交三重缓冲 batch，并通过 `SectionGpuExecutor::submitBatchAsync()` / `waitAndReadback()` 交错执行 GPU 计算和 CPU 回读。

## 需要退出主路径的旧链路

以下代码可以保留为 legacy 或迁移期间的调试工具，但不应继续作为主库默认维护路径：

- `IRGpuExecutor`
- `PerlinSimplexGpuExecutor`
- `ComputeEngine`
- `BiomeBVHGpuExecutor`
- 依赖上述 executor 的旧 gtest
- `WorldGenerator::executeSections()` 同步路径
- `SectionGpuExecutor::executeBatch()` 旧同步接口

建议先通过 CMake option 或 `gpu/legacy` 目录隔离，而不是立即删除。等三重缓冲验证系统稳定后，再删除或彻底移出主构建。

## 目标结构

重构后的主链路应该收敛为：

```text
WorldGenerator
  -> WorldgenPipelineSpec
  -> WorldgenBufferLayout
  -> ShaderBuilder / ShaderCache
  -> SectionPipelineResources
  -> SectionFrameRing
  -> SectionTaskUploader
  -> SectionCommandRecorder
  -> SectionReadback
  -> WorldgenValidator
```

每个模块的边界必须清楚：

- `WorldGenerator`：对外门面，接收配置、IR、block ids、biome tree 和 section requests。
- `WorldgenPipelineSpec`：内部唯一配置事实来源。
- `WorldgenBufferLayout`：根据 spec 计算所有 SSBO/UBO 大小、stride、binding 和 descriptor layout。
- `ShaderBuilder`：从 GLSL 模板和 spec 生成 shader 代码。
- `ShaderCache`：根据 shader variant key 缓存 GLSL/SPIR-V。
- `SectionPipelineResources`：创建静态 pipeline、shader module、descriptor layout 和静态 buffer。
- `SectionFrameRing`：管理三重缓冲 frame、per-frame SSBO、staging、fence/timeline semaphore。
- `SectionTaskUploader`：上传 `FlatTaskBuildResult` 到当前 frame。
- `SectionCommandRecorder`：只负责编排并录制 VE、Biome、Phase 1、Phase 2、Aquifer、Phase 3、copy。
- `SectionReadback`：只负责 staging map、blocks/biomes 拷贝、palette 转换。
- `WorldgenValidator`：执行 golden 生成、断言、差异定位。

## PipelineSpec

新增 `WorldgenPipelineSpec`，作为内部唯一配置对象。

它应该包含：

- 世界参数：`minY`、`maxY`、`height`、`seaLevel`、`lavaLevel`。
- 噪声参数：`noiseSizeHorizontal`、`noiseSizeVertical`、density cell width/height。
- seed 参数：world seed、aquifer positional random seed、ore vein positional random seed。
- 功能开关：Aquifer、OreVein、Biome、BlockGeneration 当前为验证管线必开项；Beardifier、transfer queue、timeline semaphore、shader cache 仍是运行时选项。
- 批处理参数：frame count、max columns per batch、max sections per batch、region pool capacity。
- shader 变体参数：cache2d 数量、interpolated node 数量、cacheAllInCell 数量、density output channel 数量。
- buffer layout 参数：每个 buffer 的元素数量、stride、总字节数、set/binding。
- 验证参数：是否记录中间输出、是否 dump shader、是否要求 bit-exact。

仓库主路径现在直接构造 `WorldgenPipelineSpec` / `WorldgenInitDesc`，`WorldGeneratorConfig` 兼容层已经删除。后续 shader、buffer、descriptor、dispatch 不应再读取零散配置。

## 规则常量和可调参数

必须区分两类数字。

规则常量：

- chunk 宽度 16。
- section 高度 16。
- section 方块数 4096。
- biome quart 采样 4x4x4。
- aquifer spacing/range，如果目标是兼容 Minecraft 原版，则视为规则常量。

可调参数：

- 世界最小/最大 Y。
- 世界高度。
- 海平面。
- 岩浆层。
- batch size。
- region pool capacity。
- SSBO 容量。
- frame count。
- shader variant。
- workgroup size，如果后续需要按 GPU 调优。

规则常量建议进入 `WorldgenRules`。可调参数进入 `WorldgenPipelineSpec`。代码中不应继续出现无来源的 `24`、`64`、`256`、`12416` 等裸数字。确实固定的常量也必须有命名和说明。

## Shader 重构

GLSL 应从 C++ 大字符串迁出。

建议目录：

```text
native/shaders/worldgen/
  common/*.glsl
  phase1_interp.comp.glsl.in
  phase2_density.comp.glsl.in
  phase3_block.comp.glsl.in
  biome.comp.glsl.in
  aquifer_grid.comp.glsl.in
  vertical_existence.comp.glsl.in
```

C++ 侧只负责：

- 选择模板。
- 注入 spec 常量。
- 拼接 common include。
- 生成 shader variant key。
- 计算 GLSL hash。
- 编译 SPIR-V。
- 计算 SPIR-V hash。
- 创建 shader module。

迁移顺序建议：

1. Phase 3 block generation。
2. Biome shader。
3. Aquifer grid shader。
4. Vertical existence shader。
5. IR compiler 生成的 Phase 1 / Phase 2 shader。

Phase 3 最适合先迁，因为它现在已经通过 `generateBlockGenShader()` 独立生成，边界相对明确。

## SectionGpuExecutor 拆分

`SectionGpuExecutor` 最终只保留门面职责。内部拆分为：

- `SectionPipelineResources`
- `SectionFrameRing`
- `SectionTaskUploader`
- `SectionCommandRecorder`
- `SectionReadback`

拆分分两个阶段：

### 第一阶段：物理拆分 ✅ 已完成

将方法按职责移入独立编译单元，但方法仍为 `SectionGpuExecutor::method()` 成员函数。

| 文件 | 行数 | 职责 |
|------|------|------|
| `SectionGpuExecutor.cpp` | 524 | 门面：生命周期、IR setter |
| `SectionPipelineResources.cpp` | 2192 | 静态 Vulkan 资源创建 |
| `SectionFrameRing.cpp` | 786 | 帧生命周期、per-frame descriptor / upload helpers |
| `SectionGpuExecutor.cpp` | 756 | 门面：生命周期、IR setter、submitBatchAsync |
| `SectionCommandRecorder.cpp` | 1098 | 命令录制 |
| `SectionReadback.cpp` | 523 | CPU 读回 |
| `SectionSynchronousBatch.cpp` | 430 | 旧同步路径（已隔离） |

### 第二阶段：逻辑拆分 🟡 进行中

将每个编译单元提升为独立类，通过显式资源视图传递依赖。

| 步骤 | 状态 | 内容 |
|------|------|------|
| 1. SectionFrameRing → 独立类 | ✅ 已完成 | 数据所有权已提取，方法仍在 SectionGpuExecutor |
| 2. SectionTaskUploader → 新建 | ✅ 已完成 | 静态 helper 类，消除重复 map/memcpy/unmap |
| 3. SectionCommandRecorder → 独立类 | ✅ 已完成 | 方法移入独立类，已通过 `SectionCommandRecorderView` 收窄依赖 |
| 4. SectionReadback → 独立类 | ✅ 已完成 | 方法移入独立类，保留 delegate 兼容 |
| 5. SectionPipelineResources → 独立类 | ✅ 已完成 | 静态资源创建方法移入独立类 |
| 6. 消除 friend class | ✅ 已完成 | Aquifer/Biome 全部 friend 已移除，替换为 public getter/setter |
| 7. 消除 MutableGpuResources 桥接 | ✅ 已完成 | recordFrameCommands 显式接收 frame resources，不再 swap m_res；Biome/Aquifer per-frame 执行也改为显式资源参数 |

当前遗留（2026-06-14 复查更新）：

1. **Internal accessors 仍是过渡层** — `SectionCommandRecorder` 已从 `SectionGpuExecutor&` 收敛到 `SectionCommandRecorderView`，只保存命令录制实际需要的 frame ring、子 executor、config/layout、pipeline/descriptor 句柄。`SectionReadback`、`SectionPipelineResources` 仍通过 `m_exec.xxx()` internal accessors 访问 executor 状态；后续应继续收敛为 `ReadbackView` / `PipelineResourceView`，并删除不再需要的 broad accessors。

2. **MutableGpuResources 类型仍存在** — 它现在作为默认路径和 per-frame frame resources 的数据结构使用，不再靠 `m_res` 指针 swap 进入三重缓冲 recorder。后续可以重命名/拆分为 `SectionDefaultResources` 与 `SectionFrameResources`，减少“mutable bridge”的历史语义。

3. **SectionFrameRing 仍有部分 facade 方法实现** — `submitBatchAsync()` 已移回 `SectionGpuExecutor.cpp`，但 `createFrameContexts()` / `destroyFrameContexts()` 仍是 `SectionGpuExecutor::method()` 且位于 `SectionFrameRing.cpp`。后续如果继续拆所有权，应将它们变成真正的 `SectionFrameRing` 成员并通过参数传入所需资源。

4. **旧同步路径** — `SectionSynchronousBatch.cpp`（430 行）仍编译在主库中，且 `WorldGenerator::executeSections()` 同步入口仍会调用 `SectionGpuExecutor::executeBatch()`。它不是三重缓冲主入口，但也不只是测试 A/B 代码。后续应让同步入口复用 one-frame async path，或正式标记为 legacy/debug only。

5. **Legacy executor** — `PerlinSimplexGpuExecutor::generateShaderCode()` 在 `legacy/` 下仍拼接 GLSL 字符串，未走 ShaderBuilder。legacy/ 默认不编译但代码仍在仓库中。

6. **验证覆盖缺口** — `native-live` 当前主要覆盖本机支持 timeline semaphore 的路径。transfer queue fallback、禁用 timeline semaphore、上传失败、shutdown/reinitialize 等错误路径需要补 dedicated validation 或可控运行时开关。

本次复查已修复：

- `recordFrameCommands()` 不再吞掉 `executeTwoPhaseDispatch()` / Biome / Phase 3 上传错误；失败会向上返回。
- `recordFrameCommands()` 不再执行 `m_res = &frame.res` 指针切换；Phase 1/2/3 显式使用当前 `MutableGpuResources&`。
- Biome/Aquifer 子 executor 不再通过 `setPerFrameBuffers()` 临时替换内部 SSBO；三重缓冲路径改用显式 per-frame resource 参数。
- `SectionCommandRecorder`、`SectionReadback`、`SectionPipelineResources` 的 friend 声明已移除；`SectionCommandRecorder` 已改为 `SectionCommandRecorderView`，`SectionReadback` / `SectionPipelineResources` 仍使用 internal accessors 作为过渡。
- `submitBatchAsync()` 已从 `SectionFrameRing.cpp` 移回 `SectionGpuExecutor.cpp` 门面实现。
- `SectionTaskUploader` 改为返回 `GpuResult`，并检查 buffer 有效性、上传大小和 map 失败；Phase 1/2/3、VE、Beardifier 上传路径开始检查结果。
- transfer queue 路径目前依赖 timeline semaphore；没有 timeline semaphore 时会禁用 transfer queue，让 readback copy 留在 compute command buffer。
- `waitAllFrames()` 现在按 timeline/fence 两种路径等待，不再在 timeline 提交模式下等待未使用的 fence。
- `SectionGpuExecutor::shutdown()` 会调用 `destroyFrameContexts()`，正常关闭时释放 per-frame fence/event/command pool/staging/per-frame SSBO。

拆分重点：

- 不再通过替换子 executor 内部 SSBO 来实现 per-frame 资源。
- Biome、Aquifer、VE recorder 应接受当前 frame 的资源视图。
- `recordFrameCommands()` 最终只负责阶段编排，不负责创建资源、计算 layout、上传所有数据和读回。
- buffer 大小和 descriptor layout 均来自 `WorldgenBufferLayout`。

详细执行计划见 [section-gpu-executor-refactor-plan.md](section-gpu-executor-refactor-plan.md)。

## FlatTaskBuilder 边界

`FlatTaskBuilder` 只负责 CPU 请求到 GPU task 的转换。

它应该做：

- section requests 分组。
- region dependency 写入 `ColumnInfo`。
- Phase 1 / 1.5 / 2 / 2.5 / 3 task 构建。
- prefix sum 构建。
- indirect dispatch 参数构建。

它不应该做：

- 创建 Vulkan buffer。
- 生成 shader。
- 读写 GPU。
- 私自使用世界高度或 section 数硬编码。

## 验证断言系统

### 目标

建立一套持续验证系统，保证：

- 对同一组 IR 和输入数据。
- 在不同版本的生成器中。
- 使用相同的选项和相同的 pipeline spec。
- 可以持续产生完全相同的结果。

后续新功能必须通过显式 option 新增。默认 option 组合必须保持旧版本兼容；新 option 只影响声明启用它的 case。

### 核心概念

验证系统由四类对象组成：

- `WorldgenCase`：一次生成所需的完整输入。
- `WorldgenOptions`：显式功能选项和 pipeline 选项。
- `WorldgenArtifact`：一次运行产生的全部可比较输出和元数据。
- `WorldgenAssertion`：比较两个 artifact 是否兼容的规则。

### WorldgenCase

`WorldgenCase` 必须完整描述生成输入，不能依赖进程内隐式状态。

建议内容：

- case id 和版本。
- 所有 IR 的序列化二进制或稳定文本表示。
- `WorldgenPipelineSpec`。
- block id 表。
- biome search tree。
- aquifer / ore vein seed。
- section request 列表。
- region pool 初始状态，或声明为空池。
- Beardifier 输入，如果 case 使用结构生成。
- 预期启用的 option 列表。

Case 文件可以放在：

```text
native/tests/gpu_validation/cases/
```

### WorldgenOptions

所有影响输出的功能都必须是显式 option。

示例：

```text
enableAquifer
enableOreVein
enableBiomeOutput
enableBlockGeneration
enableBeardifier
enableTransferQueue
enableTimelineSemaphore
enableShaderCache
phase3Variant
workgroupSize
maxColumnsPerBatch
regionPoolCapacity
```

规则：

- 新功能必须新增 option。
- option 必须进入 `WorldgenPipelineSpec`。
- option 必须进入 artifact metadata。
- 默认值必须保持兼容旧行为，除非明确提升 baseline version。
- 影响输出的 option 必须参与 compatibility key。
- 不影响输出的性能 option 必须参与 runtime key，但不参与 output compatibility key。

### WorldgenArtifact

一次运行应输出 artifact，用于后续对比。

建议内容：

- case id。
- generator version。
- pipeline spec hash。
- compatibility key。
- runtime key。
- shader variant key。
- GLSL hash。
- SPIR-V hash。
- buffer layout hash。
- descriptor layout hash。
- blocks bytes hash。
- biome palette/indices hash。
- 可选：density hash。
- 可选：aquifer grid hash。
- 可选：region cache hash。
- 可选：完整 blocks/biomes 二进制。
- 可选：首个差异位置索引。

Artifact 可以放在：

```text
native/tests/gpu_validation/golden/
native/tests/gpu_validation/out/
```

### 断言层级

验证断言分为四层。

第一层：配置断言。

- 同一个 case 必须生成相同的 `WorldgenPipelineSpec`。
- spec hash 不一致时，先报告配置差异，不进入输出比较。
- 如果是新 option 导致 spec hash 变化，必须确认 compatibility key 是否仍相同。

第二层：layout 断言。

- buffer layout hash 必须一致。
- descriptor layout hash 必须一致。
- CPU struct size / align 必须与 GLSL layout 描述一致。
- SSBO size 必须满足 task 上限。

第三层：shader 断言。

- 同一 compatibility key 下，GLSL hash 应稳定。
- 同一 compiler 环境下，SPIR-V hash 应稳定。
- 如果只发生注释或格式变化，可以允许 GLSL text 不一致，但 normalized shader hash 必须一致。

第四层：输出断言。

- blocks 必须 byte-exact。
- biome palette 和 indices 必须 byte-exact。
- density / aquifer / region cache 作为调试层输出，默认要求 bit-exact。
- 如果未来允许浮点容差，必须只作用于 debug 中间值，不能放宽最终 blocks/biomes。

### 兼容性规则

兼容性由 `compatibility key` 决定。

同一个 compatibility key 表示结果必须完全相同。

compatibility key 应包含：

- case input hash。
- IR hash。
- 世界规则 hash。
- 输出相关 option。
- shader variant key。
- buffer layout hash。

runtime key 应包含：

- GPU adapter 信息。
- driver 信息。
- shader compiler 版本。
- transfer queue 开关。
- timeline semaphore 开关。
- debug readback 开关。
- shader cache 开关。

runtime key 不应改变输出。如果 runtime key 改变但 compatibility key 相同，最终输出仍必须 byte-exact。

### Golden 更新规则

Golden 文件不能随意更新。

允许更新 golden 的情况：

- 明确修复了旧 bug。
- 明确提升了 compatibility version。
- 明确新增 option，并为新 option 建立新 baseline。
- Minecraft 规则版本升级，且 case 标记了新的 rules version。

不允许更新 golden 的情况：

- 单纯重构。
- shader 字符串迁移。
- buffer layout 迁移但 compatibility key 未变化。
- executor 拆分。
- 性能优化。
- descriptor 或 command recorder 重排。

### 新功能接入规则

后续新增功能必须走以下流程：

1. 新增 option。
2. option 进入 `WorldgenPipelineSpec`。
3. option 进入 artifact metadata。
4. 标记 option 是否影响输出。
5. 如果不影响输出，同一 case 的 blocks/biomes 必须与旧 golden 相同。
6. 如果影响输出，新增一组 case 或新增 option variant golden。
7. 文档记录 option 默认值和兼容性含义。

### 差异定位

验证失败时应输出高信号差异，而不是只给 hash mismatch。

至少输出：

- case id。
- compatibility key。
- generator version。
- 第一个不同的 section。
- 第一个不同的 block index。
- world x/y/z。
- expected block id。
- actual block id。
- biome palette/indices 首个不同位置。
- 如果启用 debug，输出对应 density/aquifer/region cache 差异。
- 相关 shader hash、buffer layout hash。

### 建议命令

建议后续提供两个命令：

```text
gpu_validation --case native/tests/gpu_validation/cases/overworld_smoke.json --write-golden
gpu_validation --case native/tests/gpu_validation/cases/overworld_smoke.json --compare-golden
```

批量模式：

```text
gpu_validation --case-dir native/tests/gpu_validation/cases --compare-golden
```

### 已完成进展（2026-06-13）

已建立第一版验证系统，目录位于：

```text
native/tests/gpu_validation/
```

当前包含：

- `cases/`：验证 case。
- `data/`：从本地 benchmark dump 复制出来的独立归档输入和选定输出。
- `golden/`：审核过的 artifact baseline。
- `out/`：临时运行输出，不作为版本控制基线。
- `archive_benchmark_case.py`：从 `run/crust_dumps/benchmark/...` 复制所需数据到 `data/<case_id>/`，不会修改原始 dump。
- `gpu_validation`：C++ 验证 runner。
- `PASS_CRITERIA.md`：pass/fail 判定机制说明。
- `LIVE_GPU_PRODUCERS.md`：live GPU producer 设计说明。

当前验证 runner 支持两个 producer：

- `archive`：默认 producer，不加载 native GPU 库，只读取 `data/<case_id>/` 中的归档数据并和 golden 对比。适合无 GPU CI。
- `native-live`：开发者本地快速验证 producer。它把归档 IR 复制到 `out/live-native/<case_id>/`，动态加载 `run/native/crust_native.dll`，通过 `crust_runner_*` 运行真实 native GPU 生成，再 hash 临时生成的 `gpu_block_results/` 和 `gpu_biome_results/`，并和同一份 golden 对比。

`native-live` 不依赖 `run/crust_dumps/benchmark/...` 原始目录，不会修改 `data/` 或 `golden/`。它只改写 `out/live-native/<case_id>/` 和当前 artifact 输出。

已归档两组来自 Minecraft 1.21.11 的 benchmark smoke case：

- `benchmark_20260404_smoke`
- `benchmark_20260408_smoke`

已验证：

- `ctest -R gpu_validation` 默认 archive 模式：3/3 pass。
- `benchmark_20260404_smoke --producer native-live`：4225/4225 chunks，pass。
- `benchmark_20260408_smoke --producer native-live`：16641/16641 chunks，pass。
- `benchmark_20260404_smoke --producer native-live` 连续运行 10 次：10/10 pass，没有发现偶发 hash 差异或运行失败。

### 已完成进展（2026-06-13，legacy 隔离）

已将 standalone legacy GPU executor 移入独立目录：

```text
native/src/gpu/legacy/
native/include/gpu/legacy/
```

当前默认构建不再编译：

- `ComputeEngine`
- `IRGpuExecutor`
- `PerlinSimplexGpuExecutor`
- `BiomeBVHGpuExecutor`
- `VERequestQueue`

同时将 legacy-only 的 standalone BVH 测试 shader 移入 `native/include/gpu/legacy/biome_bvh_test_glsl.h`，主路径只保留 Biome GPU shader 使用的 `native/shaders/worldgen/common/biome/bvh.glsl.in` 片段。

如需临时构建旧调试链路，必须显式开启：

```text
-DCRUST_BUILD_GPU_LEGACY_EXECUTORS=ON
```

默认 `gpu_tests` 只保留 `test_world_generator.cpp`。其他过时 GPU gtest 已移入 `native/tests/testgpu/legacy/`，不再编译进默认测试目标。验证主轴迁移到 `gpu_validation`、native-live producer 和 GUI/验证程序。

`GpuModule` 和 `SyncBridge` 现在只初始化当前主链路所需的 `VulkanCore`、`ResourceSystem` 和 `PipelineSystem`，不再拉起 legacy `ComputeEngine`。

本次隔离后已验证：

- `crust_native`、`gpu_validation`、只包含 `test_world_generator.cpp` 的默认 `gpu_tests` 构建成功。
- 生成的 `crust_core.vcxproj` 中没有 legacy executor 源文件。
- 生成的默认 `gpu_tests.vcxproj` 中只有 `test_world_generator.cpp`。
- `ctest -R gpu_validation` 默认 archive 模式：3/3 pass。
- `benchmark_20260404_smoke --producer native-live`：4225/4225 chunks，pass。
- `benchmark_20260408_smoke --producer native-live`：16641/16641 chunks，pass。

注意：过时 GPU gtest 文件只保留在 `native/tests/testgpu/legacy/` 中作为历史参考，不参与默认构建或 pass/fail 判定。本次重构验证以 `gpu_validation` archive 和 native-live golden 对比为准。

当前 pass 判定仍是 artifact 字段断言，不是 raw JSON 全文比较。比较层级包括：

- case identity。
- config hash / pipeline spec surrogate / compatibility key。
- layout hash 占位字段。
- shader hash 占位字段。
- final blocks/biomes output hash。

`runtimeKey` 只作诊断，不参与失败判定。

当前限制：

- `native-live` 第一版使用 `crust_runner_*` benchmark runner API，已经能满足“构建后直接运行真实 GPU 生成并验证输出”的开发者快速检查需求。
- 它还不是 Java FFM scheduler ring 路径，也不是 C API scheduler ring 的完全等效驱动。
- 后续如果需要更贴近 Java 调用方式，应新增或替换内部 producer 为 native C API scheduler-ring driver，但保持现有 `WorldgenArtifact` 和断言机制不变。
- 目前 case 仍主要覆盖 overworld smoke 区域。大坐标、其他维度、巨型生物群系、结构 Beardifier 等极端 case 需要后续补充。

### 已完成进展（2026-06-13，PipelineSpec 主入口）

已建立第一版 canonical 初始化数据源：

```text
native/include/gpu/WorldgenPipelineSpec.h
```

新增对象：

- `WorldgenRules`：命名规则常量和当前后端 ABI 限制，例如 chunk 宽度、section 高度、每 section 方块数、biome quart 采样数、默认 frame count。
- `WorldgenOptions`：输出/运行时功能开关的第一版集合。
- `WorldgenPipelineSpec`：GPU worldgen 内部配置事实来源，包含世界高度、海平面、岩浆层、噪声尺寸、seed、功能开关、batch、frame、region pool 和 shader/layout 派生计数。
- `WorldgenInitDesc`：新的 `WorldGenerator` 初始化载荷，一次性提交 `spec`、block ids、IR 指针表和 biome search tree。

当前主调用路径已改为：

```text
WorldContext / api_gpu_runner / 默认 gpu_tests
  -> WorldgenInitDesc
  -> WorldGenerator::initialize(desc)
  -> m_spec
  -> VE config / RegionPool / SectionGpuExecutorConfig / block ids
```

`WorldGenerator` 内部执行阶段不再读取旧的 `m_config`。外层同步和三重缓冲路径中，section 索引、batch size、frame count 和 block readback size 已改为从 `m_spec` / `WorldgenRules` / `WorldgenBufferLayout` 派生。

本次验证：

- `crust_native`、`gpu_validation`、默认 `gpu_tests` 构建成功。
- `ctest -R gpu_validation` 默认 archive 模式：3/3 pass。
- `benchmark_20260404_smoke --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`：4225/4225 chunks，pass。
- `benchmark_20260408_smoke --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`：16641/16641 chunks，pass。

### 已完成进展（2026-06-13，清理 WorldGenerator 兼容层 + BufferLayout 基座）

已完成后续两组工作：

1. `WorldGenerator` 本体不再保留旧 setter/staging API。
2. 新增第一版 `WorldgenBufferLayout`，作为后续 layout/descriptor/SSBO 接管的基座。
3. 将 `WorldgenBufferLayout` 接入 flat task、section/biome/aquifer/block executor、shader binding 生成和 validation artifact。

新增文件：

```text
native/include/gpu/WorldgenBufferLayout.h
```

`WorldGenerator` 现在只暴露 canonical 初始化入口：

```text
WorldGenerator::initialize(WorldgenInitDesc)
```

已从 `WorldGenerator` 删除：

- `setConfig()`
- `setBlockIds()`
- `setIR()`
- `setVEIRs()`
- `setBiomeSearchTree()`
- 无参 `initialize()`
- `m_legacyConfig`
- `buildLegacyInitDesc()`
- `makeSpecFromLegacyConfig()`

`WorldgenInitDescBuilder.h` / `WorldGeneratorConfig` 兼容 DTO 已删除。`WorldContext`、`api_gpu_runner` 和默认 `gpu_tests` 现在直接构造 `WorldgenPipelineSpec`，再组成 `WorldgenInitDesc`。

`WorldgenBufferLayout` 当前包含：

- section/blocks/biome 的规则派生尺寸。
- `SectionData` 兼容输出 stride、block offset、block bytes、light bytes。
- batch 最大 column/section 数。
- density channel stride / density output bytes。
- block output / staging bytes。
- Phase 1 / Phase 2 / Phase 3 / Biome 的 task、prefix、column info、output buffer 派生大小。
- Phase 1、Phase 2、Phase 3、Biome、Aquifer 的第一版 descriptor binding 常量。
- `validate(spec)`、稳定 `hash()` 和 `descriptorHash()`。

`WorldGenerator::initialize(desc)` 现在会：

```text
validate(spec)
derive WorldgenBufferLayout::fromSpec(spec)
validate(layout)
store m_spec + m_layout
initialize child executors
```

外层 `WorldGenerator` 同步/三重缓冲读回路径已经开始使用 `m_layout` 的 section stride、block offset、block bytes、blocks per section 和 max columns per batch。

本轮继续接管的路径：

- `FlatTaskBuilderConfig` 携带 layout，section loop、biome sample count、density/block offsets 从 layout 派生。
- `SectionGpuExecutorConfig` 携带 layout，Phase 1/2/3 buffer size、density channel stride、block readback、descriptor layout/update 改用 `m_layout` 和 `WorldgenDescriptorBindings`。
- `BiomeGpuExecutorConfig` 携带 layout，Biome task/prefix/column/output buffer size 和 shader binding 改用 layout/binding 常量。
- `AquiferGridConfig` 显式携带 Aquifer binding 常量，executor descriptor layout/update 和 shader config 使用同一套 binding。
- `block_generator_glsl.h`、`ir_compiler.cpp` 的 Phase 1/2/3/Biome 主要 shader binding 生成改为读取 binding 常量；`biome_glsl.h` 已删除，Biome shader 使用模板源。
- `IRCompilerConfig` 新增 `maxSectionsPerBatch`，Phase 2 多通道 density `channelStride` 不再写死为全局最大 section 数。
- `WorldGenerator::initialize()` 会规范化 `maxSectionsPerBatch = maxColumnsPerBatch * sectionsPerColumn`，并固定验证管线的 `densityOutputChannelCount = 3`。
- `gpu_validation` artifact 现在写入真实 `bufferLayoutHash` / `descriptorLayoutHash`，golden 已更新。
- 核心 worldgen 路径的 Aquifer、OreVein、Biome 输出和 BlockGeneration 已改为必开。`WorldgenPipelineSpec::validate()` 会拒绝关闭这些功能，`WorldGenerator` 初始化缺少完整 Aquifer/OreVein IR 或 biome search tree 时直接失败。
- `SectionGpuExecutor` / `BiomeGpuExecutor` 不再从旧配置临时推导 fallback layout；没有传入 `WorldgenBufferLayout` 会返回 `ErrorInvalidParameter`。
- Phase 3 descriptor set 已移除 binding 0/4/5 的兼容占位，只保留 shader 实际读取的 binding 1/2/3/6/7/8/9。
- `SectionBatchSSBO` 的 `GpuSectionOutput` 数组大小已抽到 `SectionBatchABI` 常量，避免裸 `4096/64/16/31` 继续扩散。
- 旧 `SectionGpuExecutor.h::SectionOutputData` 结构已删除；主路径只通过 `SectionData` offset 和 `WorldgenBufferLayout` 描述读回布局。
- GPU 主路径注释中的 `WorldGeneratorConfig` 旧说法已清理为 `WorldgenPipelineSpec` / `WorldgenBufferLayout`。

本次验证：

- `crust_native`、`gpu_validation`、默认 `gpu_tests` 构建成功。
- `ctest -R gpu_validation` 默认 archive 模式：3/3 pass。
- `benchmark_20260404_smoke --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`：4225/4225 chunks，pass。
- `benchmark_20260408_smoke --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`：16641/16641 chunks，pass。
- `gpu_tests.exe` 可执行成功启动；当前两项 `WorldGeneratorTest` 因测试 IR export 目录缺失而 skip。

#### 新增遗留和限制

当前明确遗留：

- `SectionGpuExecutorConfig`、`VerticalExistenceExecutorConfig`、`BiomeGpuExecutorConfig`、`AquiferGrid` / block generation config 仍是子 executor 的旧配置结构。当前由 `WorldgenPipelineSpec` 填充，后续应逐个被 `spec + WorldgenBufferLayout` 或资源视图替代。
- 关闭 Aquifer/OreVein/Biome/BlockGeneration 的组合当前不再作为支持面存在。如果未来确实需要 feature toggles，必须重新补验证 case、artifact 维度和 shader/layout hash，而不是恢复隐式 fallback。
- 当前后端 ABI 仍固定为 `SectionColumnABI::SECTIONS_PER_COLUMN = 24`，`ChunkColumnTaskGroup` 使用 `uint32_t sectionMask` 和 `sections[24]`。`WorldgenPipelineSpec::validate()` 已显式拒绝超过 24 section/column 的配置，避免继续暗中依赖硬编码。
- `SectionBatchSSBO` 仍保留 ABI struct 定义。这些是 CPU/GPU 结构布局声明，不应伪装成运行时可变。当前已补 `SectionColumnABI`、`SectionBatchABI`、`WorldgenRules`、`WorldgenBufferLayout` 之间的基础 static_assert；后续拆分时继续补充与 shader-side std430 layout 对齐的断言。
- `SectionBatchQueue` / `ChunkColumnTaskGroup` 仍是 24-section 后端 ABI。要支持非 384 高度，需要先改 section mask 和 column task ABI。
- VE executor、legacy executor、Set 1 noise data binding、Beardifier set 2 binding、Aquifer optional EndIsland binding 仍有独立 binding 常量。它们不是本轮 Phase 1/2/3/Biome/Aquifer grid 主链路的 descriptor set，后续迁移 VE/legacy 时再纳入 layout。
- `gpu_validation` 里的 layout hash 仍是独立实现的 mirror，而不是从 native runtime 直接导出。后续可以增加 native introspection API，让 validator 对比 runtime-reported layout hash。
- 验证 artifact 里的 `glslHash` / `spirvHash` 仍是占位，尚未接入真实 shader builder/hash 计算。

### 已完成进展（2026-06-14，Shader 迁移收尾 + ABI 常量分层）

世界生成 GLSL 迁移已经进入收尾状态：

- `native/shaders/worldgen/` 已成为 Phase 1/2/3、Biome、Aquifer Grid、Vertical Existence 的 canonical shader source tree。
- 主路径 shader 构建统一走 `ShaderBuilder`、嵌入模板和动态 IR 虚拟源注册。
- 旧的主路径 GLSL string assembly 已删除或退化为 CPU 配置结构；`block_generator_glsl.h`、`region_cache2d_glsl.h` 仍保留 CPU config，但不再拥有 GLSL 文本。
- IR node generator 注册表迁移已完成，默认 node 语义不再落在 `DensityIRCompiler::visitNode()` fallback switch 中。

本轮还整理了当前固定 ABI 常量，但没有改变任何运行时数值：

- 新增 `SectionColumnABI`，明确当前后端固定列 ABI：`sections[24]`、`uint32_t sectionMask`、`16x16x16` section。
- 旧 `SECTIONS_PER_COLUMN`、`SECTION_HEIGHT`、`BLOCKS_PER_SECTION` alias 暂时保留，避免立刻触发大范围签名和调用点 churn。
- `SectionBatchLimits::MAX_SECTIONS_PER_BATCH` 改为由 `MAX_COLUMNS_PER_BATCH * SectionColumnABI::SECTIONS_PER_COLUMN` 派生。
- `WorldgenRules` 与 `SectionColumnABI` / `SectionBatchABI` / `WorldgenBufferLayout` 之间已补基础 static_assert，防止 rules、layout 和底层 ABI 悄悄分叉。

当前数据事实来源关系应理解为：

```text
SectionColumnABI        -> 当前后端内存/bitmask ABI 限制
WorldgenPipelineSpec    -> 运行时配置事实来源
WorldgenBufferLayout    -> 由 spec 派生的 buffer/stride/binding/size
子 executor config      -> 过渡 DTO，由 spec/layout 填充，不应继续扩展为新事实来源
```

因此后续清理 config 不应单独做大手术，而应与 `SectionGpuExecutor` 拆分同步进行：

- 拆 `SectionFrameRing` 时，同步收敛 per-frame buffer/fence/timeline/transfer state 和 frame buffer size 来源。
- 拆 `SectionPipelineResources` 时，同步收敛 shader module、pipeline layout、descriptor layout 和 binding 来源。
- 拆 `SectionCommandRecorder` 时，同步显式化 VE/Phase1/Biome/Phase2/Aquifer/Phase3/copy 的 barrier 和 event 依赖。
- 拆 `SectionReadback` 时，同步收敛 staging map、block/biome copy、palette 转换和 `SectionData` offset/stride 来源。
- 子 executor config 最终只保留模块局部输入，例如 compiled IR、BVH、runtime handles；世界高度、batch、binding、stride、buffer size 继续从 spec/layout 读取。

### 已完成进展（2026-06-14，Internal accessor 收敛 — SectionReadbackView + SectionPipelineResourceView）

已将所有三个 split 模块从 `SectionGpuExecutor&` + internal accessor 模式收敛为显式资源视图：

- `SectionCommandRecorder` → `SectionCommandRecorderView`（之前已完成）
- `SectionReadback` → `SectionReadbackView`（本次新增）
- `SectionPipelineResources` → `SectionPipelineResourceView`（本次新增）

`SectionReadbackView` 包含：frame ring 指针、deviceLost 标志、WorldgenBufferLayout、MutableGpuResources、Biome/Aquifer executor 槽位、初始化标志、以及 `CRUST_GPU_DEBUG_READBACK` 下的调试字段。

`SectionPipelineResourceView` 包含：所有 Vulkan descriptor/pipeline/shader-module 句柄指针、默认资源指针、5 个 noise SSBO 指针、config/layout 指针、4 组 IR C 数组指针（aquifer[4]/oreVein[3]/climate[6]/climateOffsets[6]）、cache analyzer 槽位、region pool 槽位、interp cache info、各类开关标志和 block generation 配置。

`SectionGpuExecutor` 新增 `readbackView()` 和 `pipelineResourceView()` 工厂方法，与已有的 `commandRecorderView()` 一致。

`m_readback` 和 `m_pipelineResources` 成员初始化已改为通过视图工厂。

`SectionReadback.cpp` 和 `SectionPipelineResources.cpp` 中所有 `m_exec.xxx()` 调用已替换为 `m_view.xxx()`，不再依赖 internal accessors。

### 最小 case 集

初始验证集不需要很大，但要覆盖关键路径。

建议：

- 空区域 smoke case：只验证基础 block generation。
- 普通 overworld case：覆盖 density、biome、aquifer。
- ore vein case：覆盖 veinToggle、veinRidged、veinGap。
- 跨 region 边界 case：覆盖 region dependency 和 cache2d slot。
- 负坐标 case：覆盖 floorDiv / floorMod。
- 最低/最高 section case：覆盖 minY / maxY。
- Beardifier case：如果结构生成仍保留。
- 多 batch case：覆盖三重缓冲 frame 轮转和 readback。

## 推荐执行顺序

1. 已完成：建立验证 case/artifact/golden 目录和最小 runner。
2. 已完成：用当前实现建立第一版 golden，并提供 archive / native-live 两种 producer。
3. 已完成：隔离 legacy executor 和旧测试链路。
4. 已完成：新增 `WorldgenPipelineSpec` / `WorldgenInitDesc`，让主调用路径通过 spec 初始化，不改输出行为。
5. 已完成：清理 `WorldGenerator` 兼容层，删除旧 setter API、`m_legacyConfig` 和无参 `initialize()`。
6. 已完成：新增 `WorldgenBufferLayout`，集中第一版 SSBO/staging/section output/descriptor binding 派生信息。
7. 已完成：用 `WorldgenBufferLayout` 接管 `FlatTaskBuilder`、`SectionGpuExecutor`、Biome/Aquifer 子路径、Phase 1/2/3/Biome shader binding 和 validation layout hash。
8. 已完成：整理 `SectionBatchSSBO` / `SectionBatchQueue` 中的 ABI 常量注释和基础 static_assert，将“结构布局常量”和“运行时 layout 派生值”明确分层。
9. 已完成：迁移 Phase 1/2/3、Biome、Aquifer Grid、VE shader 到外部模板，并让主路径通过 `ShaderBuilder` 构建。
10. 已完成：物理拆分 `SectionGpuExecutor.cpp` 从 5861 行到 524 行，按职责分为 5 个编译单元。
11. 已完成：逻辑拆分 Steps 1-6 — 所有 5 个模块（SectionFrameRing、SectionTaskUploader、SectionCommandRecorder、SectionReadback、SectionPipelineResources）已提取为独立类；AquiferGridGpuExecutor 和 BiomeGpuExecutor 上全部 friend 声明已消除（替换为 public getter/setter）。
12. 已完成：复查修复命令录制错误传播、上传失败检查、timeline/fence 等待、transfer queue fallback gating、per-frame shutdown 清理。
13. 已完成：逻辑拆分 Step 7 — 消除 `recordFrameCommands()` 中的 `m_res` 指针 swap，并移除 Biome/Aquifer per-frame buffer swap。
16. 接入 native runtime introspection 或 shader build manifest。

15. 已完成：清理旧同步路径 SectionSynchronousBatch.cpp + legacy executor 全部文件。executeSections() 改为委托 executeSectionsPipelined()。executeBatch() / waitIdle() 从 SectionGpuExecutor 移除。legacy/ 目录全部删除，CRUST_BUILD_GPU_LEGACY_EXECUTORS 选项移除。

14. 已完成：将 internal accessors 收敛为更窄的模块资源视图。`SectionCommandRecorder` 已改用 `SectionCommandRecorderView`；`SectionReadback` 已改用 `SectionReadbackView`；`SectionPipelineResources` 已改用 `SectionPipelineResourceView`。不再通过 `m_exec.xxx()` internal accessors 访问 executor 状态。
15. 接入 native runtime introspection 或 shader build manifest。

## 完成标准

重构完成时应满足：

- 主构建只依赖三重缓冲世界生成器。 ✅ 旧同步路径已删除，执行路径统一走 executeSectionsPipelined。
- 同一 `WorldgenCase + WorldgenOptions` 能跨版本 byte-exact 复现结果。
- 所有影响输出的新功能都通过 option 显式启用。
- GLSL 不再作为大块 C++ 字符串维护。
- SSBO size、descriptor layout、shader binding 来自同一份 layout 描述。 ✅
- `SectionGpuExecutor` 不再是单一超大文件。 ✅ 物理拆分完成（524 行）
- `SectionGpuExecutor` 内部模块为独立类，通过显式资源视图解耦。 ✅ `SectionCommandRecorder` 通过 `SectionCommandRecorderView`；`SectionReadback` 通过 `SectionReadbackView`；`SectionPipelineResources` 通过 `SectionPipelineResourceView` 解耦。所有模块不再持有 `SectionGpuExecutor&` 引用。
- 性能优化可以独立进行，并由 validation 保证不改变输出。 ⬜
