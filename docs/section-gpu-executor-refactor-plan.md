# SectionGpuExecutor Refactor Plan

## Goal

Split `SectionGpuExecutor` into explicit resource, frame, recorder, uploader, and
readback boundaries while preserving the current byte-exact GPU worldgen output.

This work is also the cleanup pass for leftovers from the previous
`WorldgenPipelineSpec`, `WorldgenBufferLayout`, and shader-template migration.
The split must not introduce a new configuration source. World height, batch
limits, descriptor bindings, buffer sizes, strides, and output layout continue to
come from `WorldgenPipelineSpec` and `WorldgenBufferLayout`.

## Current State

- Shader migration for Phase 1/2/3, Biome, Aquifer Grid, and Vertical Existence
  is complete for the main worldgen path.
- ABI constants are now named through `SectionColumnABI`, `SectionBatchABI`,
  `WorldgenRules`, and `WorldgenBufferLayout` static assertions.
- `SectionGpuExecutor.cpp` still owns too many responsibilities:
  - public facade and lifecycle;
  - descriptor set layouts, pipeline layouts, shader modules, pipelines;
  - default single-frame mutable resources;
  - triple-buffered `FrameContext` resources;
  - task upload and indirect dispatch buffer writes;
  - command recording for VE, Phase 1, Biome, Phase 2, Aquifer Grid, Phase 3,
    staging copies, barriers, events, transfer queue, and timeline semaphore;
  - block/biome/debug readback.
- Triple buffering currently switches `m_res` to a per-frame copy while command
  recording. It also temporarily swaps Biome/Aquifer executor internals. These
  implicit state changes are the main cleanup target.

## Rules

- Do not update golden files for pure refactors.
- Keep each step buildable and reviewable.
- Prefer helper extraction before moving large behavior.
- Remove duplicated descriptor/buffer/map-write code when it is directly in the
  path of the split.
- Do not expand transitional config structs with new independent facts.
- If the legacy synchronous API remains, make it reuse the new one-frame path
  instead of maintaining a second command path.

## Target Modules

### SectionDescriptorWriter

Small helper for stable `VkDescriptorBufferInfo` and `VkWriteDescriptorSet`
storage. This replaces repeated local lambdas and avoids dangling
`pBufferInfo` pointers when vectors reallocate.

### SectionFrameRing

Owns `FrameContext`, per-frame `MutableGpuResources`, frame acquisition,
completion waits, submitted state, timeline/transfer flags, and region slot
pin/unpin.

### SectionPipelineResources

Owns static Vulkan resources: shader modules, compute pipelines, pipeline
layouts, descriptor set layouts, descriptor pool, and shared Set 1 noise
descriptor.

### SectionTaskUploader

Owns CPU-to-GPU writes for Phase 1/2/3 tasks, prefix sums, indirect dispatch
commands, phase global UBOs, VE params, and Beardifier data.

### SectionCommandRecorder

Owns command recording for the phase graph:

```text
VE -> RegionPool
RegionPool -> Phase1 -> Phase2
RegionPool -> Biome
RegionPool -> AquiferGrid
Phase2 + AquiferGrid + RegionPool skipSamplingAboveY -> Phase3
Phase3/Biome -> staging copy
```

### SectionReadback

Owns staging map/invalidate/unmap, block output copy into `SectionData`, biome
palette conversion, and debug readbacks.

## Review Findings To Address

- Descriptor update code repeats the same local writer pattern many times.
- Several writer lambdas store pointers to `std::vector` elements and then push
  more elements, which can invalidate `VkWriteDescriptorSet::pBufferInfo`.
- `recordTransferCommands()` failure currently logs that copy is already in the
  compute command buffer, but transfer mode skips compute-buffer copies.
- `createFrameContexts()` can return early after partial allocation; cleanup
  needs to be explicit.
- Triple-buffer command recording mutates `m_res` and child executor internals.
- Comments around legacy binding compatibility and Phase 1 cache ownership need
  to match the current layout.
- Repeated map/memcpy/unmap blocks should become checked upload helpers.

## Execution Plan

1. Baseline context commit
   - Preserve the verified ABI constant layering and this refactor plan.
   - No behavior change.

2. Descriptor writer cleanup
   - Add a helper with stable descriptor info storage.
   - Replace descriptor writes in default and per-frame descriptor setup.
   - Fix stale/incorrect comments encountered in the same code.

3. Frame resource creation cleanup
   - Add small buffer creation helpers and rollback-on-failure behavior.
   - Keep types in the existing header until behavior is stable.

4. Extract `SectionFrameRing`
   - Move `MutableGpuResources`, `FrameContext`, frame creation/destruction, and
     wait/acquire/release bookkeeping behind a narrow API.
   - Keep `SectionGpuExecutor` as the facade.

5. Extract `SectionTaskUploader`
   - Move task/prefix/indirect/global-config/VE/Beardifier uploads out of command
     recording.

6. Extract `SectionCommandRecorder`
   - Record commands using explicit frame/resource views.
   - Remove `m_res` swapping and child executor member swapping.

7. Extract `SectionReadback`
   - Move block, biome, and debug readback.
   - Make synchronous `executeBatch()` reuse the same path or formally legacy it.

8. Extract `SectionPipelineResources`
   - Move static pipeline/descriptor/shader resources once recorder and frame
     views are stable.
   - Connect shader build hashes to validation manifest if practical in this
     pass; otherwise leave a documented follow-up.

## Validation Checklist

Run after each behavior-affecting step:

```text
cmake --build native/build --config RelWithDebInfo --target crust_native gpu_validation
ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation --output-on-failure
native/build/tests/gpu_validation/RelWithDebInfo/gpu_validation.exe --case benchmark_20260404_smoke --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll
```

If local path names differ, use the existing generated target paths in
`native/build`.

## Progress Log

### 2026-06-14

- Created this plan.
- Current working tree contains verified staged ABI constant layering changes.
- Baseline context committed as `555d458`.
- Step 2 in progress: added `DescriptorWriteBuilder` inside
  `SectionGpuExecutor.cpp` and converted per-frame descriptor setup for Phase 1,
  Phase 2, Phase 3, Beardifier, Biome, and Aquifer.
- Fixed the local writer pattern that could leave `VkWriteDescriptorSet` entries
  pointing at invalidated `std::vector<VkDescriptorBufferInfo>` storage.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Remaining descriptor writer cleanup: default single-frame descriptor setup and
  Phase 3 resource setup still use older local write construction. These will be
  folded into `SectionPipelineResources` cleanup unless they block the next
  split.
- Step 3 in progress: `createFrameContexts()` now rolls back partial per-frame
  resources on allocation/setup failure before returning the error.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 4 in progress: fixed submit failure cleanup before extracting
  `SectionFrameRing`.
  - Transfer command recording failure now aborts the frame submit instead of
    pretending the copy exists in the compute command buffer.
  - Recording/submit failures unpin region slots immediately.
  - Fence reset is delayed until fallback queue submit, and failed fallback
    submits restore a signaled fence so later cleanup cannot block forever.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 5 in progress: started `SectionFrameRing` extraction.
  - Added `native/include/gpu/SectionFrameRing.h`.
  - Moved `MutableGpuResources`, `FrameContext`, and
    `MAX_FRAMES_IN_FLIGHT` type ownership out of `SectionGpuExecutor.h`.
  - No behavior moved yet; this is the type-boundary split before moving frame
    create/destroy/acquire/wait logic.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 6 in progress: moved the first small frame behavior into
  `SectionFrameRing`.
  - Added `native/src/gpu/SectionFrameRing.cpp`.
  - Added `SectionFrameRing.cpp` to `GPU_SOURCES`.
  - Added `unpinFrameRegionSlots(FrameContext&, GpuRegionCache2DPool*)`.
  - Replaced direct region-slot unpin code in submit abort, frame reuse, and
    frame destruction paths.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 7 in progress: moved submit-state helpers into `SectionFrameRing`.
  - Added `resetFrameSubmitState`, `abortFrameSubmit`, and
    `restoreSignaledFrameFence`.
  - Replaced local submit cleanup lambdas and direct submitted/transfer flag
    resets in submit, readback, wait-all, and destroy paths.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 8 complete: moved frame lifecycle implementations out of
  `SectionGpuExecutor.cpp`.
  - Moved `createFrameContexts()`, `createFrameDescriptorSets()`, and
    `destroyFrameContexts()` into `SectionFrameRing.cpp`.
  - Moved `DescriptorWriteBuilder` with frame descriptor setup.
  - `SectionGpuExecutor.cpp` dropped from 5776 lines to 5096 lines in this
    step; frame-specific code now lives in `SectionFrameRing.cpp`.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 9 complete: moved frame readback implementations out of
  `SectionGpuExecutor.cpp`.
  - Added `native/src/gpu/SectionReadback.cpp`.
  - Moved `waitAndReadback()`, block staging map/unmap,
    `readbackBiomeResultsForFrame()`, and `waitAllFrames()`.
  - `SectionGpuExecutor.cpp` dropped from 5096 lines to 4860 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 10 complete: moved command recording implementations out of
  `SectionGpuExecutor.cpp`.
  - Added `native/src/gpu/SectionCommandRecorder.cpp`.
  - Moved `recordFrameCommands()` and `recordTransferCommands()`.
  - `SectionGpuExecutor.cpp` dropped from 4860 lines to 4361 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 11 complete: moved remaining direct/debug readback implementations into
  `SectionReadback.cpp`.
  - Moved `readbackBiomeResults()`, `readbackBiomeResultsRaw()`,
    density debug readback, interp-cache debug readback, and Aquifer Grid debug
    readback.
  - `SectionGpuExecutor.cpp` dropped from 4361 lines to 4074 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 12 complete: moved Phase 3 block-generation resource setup out of
  `SectionGpuExecutor.cpp`.
  - Added `native/src/gpu/SectionPipelineResources.cpp`.
  - Moved `enableBlockGeneration()` and `createPhase3Resources()` into the new
    pipeline/resource implementation file.
  - Added the shader-builder, worldgen-shader-source, and IR compiler includes
    needed by the moved implementation.
  - `SectionGpuExecutor.cpp` dropped from 4074 lines to 3292 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 13 complete: moved two-phase pipeline/resource setup into
  `SectionPipelineResources.cpp`.
  - Moved `createTwoPhaseResources()` next to the Phase 3 resource setup.
  - Kept this step behavior-preserving; no descriptor or shader logic was
    changed.
  - `SectionGpuExecutor.cpp` dropped from 3292 lines to 2319 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 14 complete: moved legacy two-phase dispatch execution into
  `SectionCommandRecorder.cpp`.
  - Moved `executeTwoPhaseDispatch()` next to the other command recording and
    dispatch-recording implementation.
  - Added the explicit `<chrono>` include required by the moved timing code.
  - Kept this step behavior-preserving; no dispatch ordering or barriers were
    changed.
  - `SectionGpuExecutor.cpp` dropped from 2319 lines to 1728 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 15 complete: moved base descriptor/layout/buffer/noise-upload setup into
  `SectionPipelineResources.cpp`.
  - Moved `createDescriptorSetLayouts()`, `createPipelineLayouts()`,
    `createBuffers()`, and `uploadNoiseData()`.
  - Moved `updateSet1DescriptorsImpl()` with the noise descriptor upload code.
  - Corrected a mechanical move mistake during the step by keeping the
    destructor/lifecycle implementation in `SectionGpuExecutor.cpp`.
  - `SectionGpuExecutor.cpp` dropped from 1728 lines to 1297 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 16 complete: moved frame-submit entry points into `SectionFrameRing.cpp`.
  - Moved `submitBatchAsync()` with the frame ring helpers it already uses.
  - Moved `uploadBeardifierData()` because it writes per-frame Beardifier SSBOs.
  - Added explicit `<cstring>` and `<unordered_set>` includes for the moved code.
  - Cleaned stale empty section headers left in `SectionGpuExecutor.cpp`.
  - `SectionGpuExecutor.cpp` dropped from 1297 lines to 1019 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 17 complete: moved the legacy synchronous batch path into its own file.
  - Added `native/src/gpu/SectionSynchronousBatch.cpp`.
  - Moved `executeBatch()` and `waitIdle()` out of `SectionGpuExecutor.cpp`.
  - Added the new source file to `native/CMakeLists.txt`.
  - `SectionGpuExecutor.cpp` dropped from 1019 lines to 602 lines in this
    step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.
- Step 18 complete: cleaned the remaining `SectionGpuExecutor.cpp` shell.
  - Removed dead coordinate-splitting helpers that were no longer referenced
    after the task-building logic moved elsewhere.
  - Removed stale debug macro and unused includes from the slimmed executor file.
  - `SectionGpuExecutor.cpp` dropped from 602 lines to 524 lines in this step.
- Validation for this step:
  - `crust_native` built with VS bundled CMake.
  - `gpu_validation` built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C RelWithDebInfo -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/RelWithDebInfo/crust_native.dll`:
    4225/4225 chunks, pass.

### 2026-06-14 (Phase 2 Step 1 Complete — SectionFrameRing class extraction)

Extracted `SectionFrameRing` as an independent class that owns all frame state:

- Added `SectionFrameRing` class to `SectionFrameRing.h` with:
  - `FrameContext m_frames[MAX_FRAMES_IN_FLIGHT]` and all frame state members
  - Public accessors: `frame(i)`, `frameCount()`, `currentFrame()`,
    `framesInFlight()`, etc.
  - Public setters: `setFrameCount()`, `setCurrentFrame()`,
    `setFramesInFlight()`, etc.
  - Private methods: `unpinFrameRegionSlots()`, `resetFrameSubmitState()`,
    `abortFrameSubmit()`, `restoreSignaledFrameFence()` (converted from free
    functions)
- Removed 8 frame-related private members from `SectionGpuExecutor`,
  replaced with single `SectionFrameRing m_frameRing`
- Added `friend class SectionFrameRing` to `AquiferGridGpuExecutor` and
  `BiomeGpuExecutor` for per-frame SSBO size access
- Updated all frame state references in `SectionFrameRing.cpp`,
  `SectionCommandRecorder.cpp`, and `SectionReadback.cpp` to use
  `m_frameRing.xxx()` accessors
- Methods remain as `SectionGpuExecutor::method()` — only data ownership moved

Validation:
- `crust_native` built
- ctest: 3/3 pass
- native-live: 4225/4225 chunks, pass

Remaining issues:
- `submitBatchAsync` still accesses SectionGpuExecutor members directly
  (`m_deviceLost`, `m_veExecutor`, `m_regionCache2dPool`, `m_res`, etc.)
- `MutableGpuResources` bridge still in use
- Per-frame resource cleanup (`destroyFrameContexts`) not called from
  `shutdown()`; per-frame resources freed only during rollback or explicit
  external calls

### 2026-06-14 (Phase 2 Step 2 Complete — SectionTaskUploader helper)

Created `SectionTaskUploader` class with static upload helpers that consolidate
repeated map/memcpy/unmap patterns:

New files:
- `native/include/gpu/SectionTaskUploader.h` — static methods:
  `uploadBytes`, `uploadVector<T>`, `uploadPrefixSum`,
  `uploadIndirectDispatch`, `uploadVEParams`
- `native/src/gpu/SectionTaskUploader.cpp` — implementations

Replaced call sites:
- `SectionFrameRing.cpp`: VE params upload, Beardifier data upload
- `SectionCommandRecorder.cpp`: Phase 1/2/3 task/prefix/indirect uploads
  (9 upload blocks reduced to single-line calls)

Kept unchanged:
- Phase 1/2 GlobalConfig UBO uploads (tightly coupled to shader struct layout)
- All control flow and variable declarations

Validation:
- `crust_native` built
- ctest: 3/3 pass
- native-live: 4225/4225 chunks, pass

Remaining issues:
- Same as Step 1 — methods still on SectionGpuExecutor, friend declarations,
  MutableGpuResources bridge

### 2026-06-14 (Phase 2 Step 3 Complete — SectionCommandRecorder class)

Extracted command recording methods into independent `SectionCommandRecorder` class:

- Created `native/include/gpu/SectionCommandRecorder.h` with constructor taking
  `SectionGpuExecutor&` reference
- Moved `recordFrameCommands`, `recordTransferCommands`, `executeTwoPhaseDispatch`
  from `SectionGpuExecutor` to `SectionCommandRecorder`
- Added `friend class SectionCommandRecorder` to `SectionGpuExecutor`,
  `BiomeGpuExecutor`, and `AquiferGridGpuExecutor`
- Updated call sites in `SectionFrameRing.cpp` and `SectionSynchronousBatch.cpp`
  to use `m_commandRecorder.xxx()`

Validation:
- `crust_native` built
- ctest: 3/3 pass
- native-live: 4225/4225 chunks, pass

Remaining issues:
- Still uses `m_exec.m_xxx` pattern (friend-based access) — not true
  dependency injection
- `m_res` swapping still occurs in `recordFrameCommands`
- Aquifer/Biome SSBO swapping still uses friend access

### 2026-06-14 (Phase 2 Step 4 Complete — SectionReadback class)

Extracted readback methods into independent `SectionReadback` class:

- Created `native/include/gpu/SectionReadback.h`
- Moved `waitAndReadback`, `readbackBiomeResults`, `readbackBiomeResultsForFrame`,
  `readbackBiomeResultsRaw`, `mapBlockStagingBuffer`, `unmapBlockStagingBuffer`,
  `waitAllFrames`, and debug readbacks to `SectionReadback`
- Added `friend class SectionReadback` to `SectionGpuExecutor`
- Retained delegate methods in `SectionGpuExecutor.h` for backward compatibility
  (external callers unchanged)

Validation:
- ctest: 3/3 pass
- native-live: 4225/4225 chunks, pass

### 2026-06-14 (Phase 2 Step 5 Complete — SectionPipelineResources class)

Extracted static Vulkan resource creation into `SectionPipelineResources`:

- Created `native/include/gpu/SectionPipelineResources.h`
- Moved `createDescriptorSetLayouts`, `createPipelineLayouts`, `createBuffers`,
  `uploadNoiseData`, `createTwoPhaseResources`, `createPhase3Resources`,
  `enableBlockGeneration`
- Added `friend class SectionPipelineResources` to `SectionGpuExecutor`
- Fixed `DensityIR` forward declaration namespace (crust::generator, not
  crust::gpu::generator)

Validation:
- ctest: 3/3 pass
- native-live: 4225/4225 chunks, pass

### 2026-06-14 (Phase 2 Step 6 Complete — Eliminate friend on Aquifer/Biome)

Replaced all friend-based private member access with public getters/setters:

- **AquiferGridGpuExecutor**: added `getTaskSSBO()`, `getPrefixSumSSBO()`,
  `getIndirectSSBO()`, `getDescriptorSetLayout()`, `getDescriptorSet()`,
  `getOutputSSBO()`, and `setPerFrameBuffers()`
- **BiomeGpuExecutor**: added `getTaskSSBO()`, `getPrefixSumSSBO()`,
  `getGlobalConfigUBO()`, `getIndirectBuffer()`, `getSetLayout()`,
  `getBiomeBVHSSBO()`, `getColumnInfoSSBO()`, `getDescriptorSet()`,
  `getBiomeOutputSSBO()`, and `setPerFrameBuffers()`
- Removed ALL 6 friend declarations: `friend class SectionFrameRing`,
  `friend class SectionCommandRecorder`, `friend class SectionGpuExecutor`
  from both executors
- Updated `SectionFrameRing.cpp`: `m_taskSSBO.size` → `getTaskSSBO().size`
  with local variable workaround for `VkDescriptorSetLayout` by-value return
- Updated `SectionCommandRecorder.cpp`: SSBO swap blocks now use
  `get*()` + `setPerFrameBuffers()` instead of individual member assignment

Validation:
- ctest: 3/3 pass
- native-live: 4225/4225 chunks, pass

---

## Follow-up Review Fixes (2026-06-14)

The post-Step 6 review fixed several correctness and lifecycle issues found in
the split:

- `recordFrameCommands()` now propagates failures from two-phase dispatch,
  Biome upload/execute, and Phase 3 upload instead of submitting a partially
  recorded command buffer.
- `SectionTaskUploader` now returns `GpuResult`, validates upload size and
  buffer handles, and all Phase 1/2/3 plus VE/Beardifier upload call sites
  check the result.
- Transfer queue mode is gated on timeline semaphore support because the
  current transfer copy path uses timeline semaphores for compute/transfer
  synchronization. Devices without timeline support keep readback copies in
  the compute command buffer.
- `waitAllFrames()` now waits on timeline semaphores when timeline mode is
  active, matching `waitAndReadback()`.
- `SectionGpuExecutor::shutdown()` now calls `destroyFrameContexts()` so normal
  shutdown releases per-frame command pools, fences/events, staging buffers,
  and per-frame SSBOs.
- Removed confirmed dead state from `SectionGpuExecutor` and updated public API
  comments that still referenced legacy `ComputeEngine` initialization.
- Eliminated the `m_res = &frame.res` swap from `recordFrameCommands()` by
  passing the active `MutableGpuResources&` explicitly through the command
  recorder and two-phase dispatch path.
- Eliminated Biome/Aquifer per-frame internal buffer swapping. Triple-buffered
  command recording now passes per-frame buffers and descriptor sets directly to
  explicit Biome/Aquifer execution helpers.
- Removed the remaining friend declarations from `SectionGpuExecutor` for
  `SectionCommandRecorder`, `SectionReadback`, and
  `SectionPipelineResources`. These modules now use internal accessors as a
  transitional access layer.
- Moved `submitBatchAsync()` out of `SectionFrameRing.cpp` and back to the
  `SectionGpuExecutor.cpp` facade/orchestration implementation.
- Narrowed `SectionCommandRecorder` from a full `SectionGpuExecutor&` to
  `SectionCommandRecorderView`. The recorder now receives only the frame ring,
  child executors, config/layout, and pipeline/descriptor handles needed for
  command recording.
- Validation for the recorder view step:
  - `crust_native` Release built with VS bundled CMake.
  - `gpu_validation` Release built via
    `native/build/tests/gpu_validation/gpu_validation.vcxproj`.
  - `ctest --test-dir native/build -C Release -R gpu_validation`:
    3/3 pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260404_smoke.json --producer native-live --native-lib run/native/crust_native.dll`:
    4225/4225 chunks, pass.
  - `gpu_validation --case native/tests/gpu_validation/cases/benchmark_20260408_smoke.json --producer native-live --native-lib run/native/crust_native.dll`:
    16641/16641 chunks, pass.
  - Debug `crust_native` compile completed, but Debug link still fails against
    the Release Vulkan SDK `shaderc_combined.lib` (`/MDd` vs `/MD` runtime
    mismatch), which is an existing local toolchain configuration issue.

### 2026-06-14 (Internal accessor convergence — SectionReadbackView + SectionPipelineResourceView)

Converged the two remaining split modules from `SectionGpuExecutor&` + internal
accessors to narrow resource view structs:

- **SectionReadbackView**: Contains `SectionFrameRing*`, `bool*` deviceLost,
  `WorldgenBufferLayout*`, `MutableGpuResources*`, phase/biome/aquifer
  initialization flags and unique_ptr slots, plus debug-only fields.
  `SectionReadback` constructor now takes `SectionReadbackView`.
- **SectionPipelineResourceView**: Contains all Vulkan descriptor/pipeline/
  shader-module handle pointers, `MutableGpuResources*` for default resource
  creation, noise SSBO pointers, `WorldgenBufferLayout*`,
  `SectionGpuExecutorConfig*`, C-array pointers for aquifer/oreVein/climate IRs
  and noise offsets, cache analyzer slot, region pool slots, interp cache info,
  flags, and block generation config.
  `SectionPipelineResources` constructor now takes `SectionPipelineResourceView`.
- Added `readbackView()` and `pipelineResourceView()` factory methods on
  `SectionGpuExecutor` that populate the views from member pointers.
- Updated member initialization of `m_readback` and `m_pipelineResources` to use
  the view factories (consistent with `m_commandRecorder{commandRecorderView()}`).
- `SectionReadback.cpp` and `SectionPipelineResources.cpp` no longer use any
  `m_exec.xxx()` internal accessor — all state access goes through
  `m_view.xxx()` with deref-through-pointer accessors.

## Consolidated Remaining Issues (after review fixes)

### 1. Internal accessors are still a broad transitional layer ✅ RESOLVED
`SectionCommandRecorder` uses `SectionCommandRecorderView`.
`SectionReadback` now uses `SectionReadbackView` (converged 2026-06-14).
`SectionPipelineResources` now uses `SectionPipelineResourceView` (converged 2026-06-14).
No split module still depends on `SectionGpuExecutor&` or the broad internal
accessor layer. The internal accessors remain on `SectionGpuExecutor` for
backward-compatible delegate methods until all callers migrate to direct
module usage, but the split modules themselves no longer use them.

### 2. MutableGpuResources name still carries bridge history
`recordFrameCommands()` no longer swaps `m_res`, and Biome/Aquifer no longer
swap per-frame buffers internally. `MutableGpuResources` still exists as the
shared shape for default resources and per-frame resources. It can now be
renamed or split into clearer default/frame resource structs.

### 3. Frame lifecycle methods are now real SectionFrameRing members ✅ RESOLVED
`createFrameContexts()`, `createFrameDescriptorSets()`, and `destroyFrameContexts()`
are now `SectionFrameRing::method(const SectionFrameContextDeps&)` instead of
`SectionGpuExecutor::method()`. They accept explicit dependencies via
`SectionFrameContextDeps` struct. `SectionGpuExecutor` keeps inline wrappers that
call through `frameContextDeps()` factory, consistent with the view pattern.

### 4. Old synchronous path ✅ REMOVED
`SectionSynchronousBatch.cpp` deleted. `executeSections()` now delegates to
`executeSectionsPipelined()`. `executeBatch()` and `waitIdle()` removed from
`SectionGpuExecutor`. All callers use triple-buffered async path.

`legacy/` is excluded from default build but code remains in repository.

### 6. Validation gaps
The current native-live validation primarily exercises the local GPU's normal
timeline-semaphore path. Add explicit coverage or runtime toggles for:
- timeline semaphore disabled;
- transfer queue disabled/enabled combinations;
- upload failure / buffer-capacity failure paths;
- shutdown followed by reinitialize;
- synchronous `executeBatch()` until it is removed or delegated.
