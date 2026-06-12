# Live GPU producers for validation

This document records how real GPU generation is reached today, and how the
validation system should grow from archived-output checks into live GPU checks.

## Current Java path

The Java game path uses the generated FFM bindings in `crust-bridge` to call the
native C API. The closest existing integration test is:

- `crust-bridge/src/test/java/com/beyondtheapex/crust/bridge/test/GpuSchedulerIntegrationTest.java`

That test currently verifies scheduler completion and cleanup, but it does not
compare generated block or biome output bytes.

The observed call chain is:

1. Load the native library with `NativeLoader.initialize(...)`.
2. Check GPU availability with `CrustGpu.isAvailable()`.
3. Create the world with `CrustWorld.createWorld(worldId, ...)`.
4. Configure world state through C API calls:
   - `crust_setWorldSeed`
   - `crust_setAquiferSeeds`
   - `crust_setOreVeinSeeds`
   - `crust_setBlockIds`
   - `crust_setBiomeSearchTree`
5. Load IRs with `CrustWorld.initIR(...)`, which calls `crust_initIR(...)`.
6. Start the scheduler with `crust_schedulerStart(...)`.
7. Create a GPU generation service with `crust_gpuGenServiceCreate(...)`.
8. Bind the request and completion rings:
   - `crust_gpuGenRingAddress`
   - `crust_gpuGenRingSize`
   - `crust_gpuCompletionRingAddress`
   - `crust_gpuCompletionRingSize`
9. Submit chunk-section work by writing `GpuGenRequest` records into the GPU
   request ring.
10. Drain `GpuCompletionEvent` records from the completion ring.
11. Read generated column section data from native memory.

The production Java helpers around this are:

- `crust-mc-common/src/main/java/com/beyondtheapex/crust/mc/scheduler/GpuRingWriter.java`
- `crust-mc-common/src/main/java/com/beyondtheapex/crust/mc/scheduler/GpuCompletionRingReader.java`

Those classes are the right reference for validating that Java writes and reads
the native ABI correctly.

## Native benchmark runner path

There is a separate native runner API:

- `native/include/api/gpu_runner_api.h`
- `native/src/api/api_gpu_runner.cpp`

That path exposes `crust_runner_create`, `crust_runner_set_mode`,
`crust_runner_start`, and status/progress functions. It loads benchmark-style
input directories and writes `gpu_block_results` / `gpu_biome_results`.

This runner is useful as a live native GPU producer, but it does not validate
the Java FFM scheduler path. It calls the native world generator more directly.

## Producer model

Validation cases should eventually support multiple producers:

- `archive`: current mode. Hash stored output files copied into
  `native/tests/gpu_validation/data/<caseId>/`.
- `native-live`: run native GPU generation from the archived IR and hash the
  newly generated output.
- `java-live`: run the Java FFM scheduler path from the archived IR and hash the
  newly generated output.

The assertion code should stay producer-neutral: each producer produces a
normalized validation artifact, and the pass/fail decision compares only the
stable assertion fields documented in `PASS_CRITERIA.md`.

## Recommended live native implementation

The cleanest native implementation is not to make tests depend on the large
benchmark square radius format forever. Instead, add a small reusable native
validation executor that:

1. Reads the same validation case JSON used by the archived checker.
2. Loads `data/<caseId>/ir`.
3. Applies the world config from the case.
4. Runs exactly the requested `chunkColumns` and section masks.
5. Writes normalized block and biome files under `out/live-native/<caseId>/`.
6. Produces the same `blocksBytesHash` and `biomeOutputHash` fields as archive
   mode.

The existing `crust_runner_*` API can be used as an interim implementation, but
it is radius-centered and benchmark-shaped. That is less precise for validation
cases that contain sparse chunks, large coordinates, custom dimensions, or
future extreme scenarios.

## Recommended Java implementation

Add a Java validation test in `crust-bridge` that loads the same case and data
directory as the native validation runner.

Suggested test shape:

1. Load `native/tests/gpu_validation/cases/<caseId>.json`.
2. Load IRs from `native/tests/gpu_validation/data/<caseId>/ir`.
3. Configure seeds, block ids, and biome search tree from the case/data files
   instead of hardcoding benchmark values.
4. Initialize the world and IRs through `CrustWorld` and the generated
   `CrustNative` bindings.
5. Start the scheduler and create the GPU generation service.
6. Submit the case's `chunkColumns` through the same ring ABI as production
   Java.
7. Wait for completions through the completion ring reader.
8. Read generated native column section memory through public C API accessors
   where possible.
9. Pack the result into the same normalized output shape used by the archive
   and native-live producers.
10. Hash and compare against the case's golden artifact.

This validates two things at once:

- The GPU generator still produces the expected data for the archived case.
- The Java FFM API, ring layout, completion handling, and section-memory reading
  are still compatible with native code.

## Output normalization

All producers should converge on the same logical artifact fields:

- `caseInputHash`
- `pipelineSpecHash`
- `blocksBytesHash`
- `biomeOutputHash`
- `bufferLayoutHash`
- `descriptorLayoutHash`
- `shaderVariantKey`
- `glslHash`
- `spirvHash`

For Java-live and native-live, generated bytes should be written only under
`native/tests/gpu_validation/out/`. Golden data under `data/` and `golden/`
should be updated only by explicit archival or golden-update commands.

## Pass policy

Archived validation should remain the default test because it works without a
GPU and is stable in ordinary build environments.

Live GPU validation should be opt-in or labeled separately because it requires:

- Vulkan-capable hardware.
- A compatible Vulkan SDK/runtime.
- A built native library.
- Java FFM access to the native library.

Suggested split:

- CTest default: archived validation only.
- CTest label `gpu-live`: native live producer.
- Gradle/JUnit property such as `-PcrustGpuValidation=true`: Java live producer.

## Impact on extreme cases

The producer model keeps future cases from being boxed into the current
benchmark dump shape.

Large coordinates, alternate dimensions, custom worldgen config, and giant
biomes should all be represented as ordinary validation cases with their own
`irDir`, world config, chunk list, section mask, and compatibility key. The
assertion layer should not assume overworld-only data or center/radius-only
coverage.

