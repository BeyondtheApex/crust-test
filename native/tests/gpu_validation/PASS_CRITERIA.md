# GPU Worldgen Validation Pass Criteria

This document explains what `gpu_validation` means by "pass".

The current system is a deterministic artifact comparator with two producers.
The default `archive` producer reads explicit case inputs and archived GPU
output chunks. The `native-live` producer runs the native GPU generator into a
temporary output directory before hashing output chunks. Both producers write a
current artifact into `out/` and compare selected assertion fields against a
reviewed golden artifact in `golden/`.

## Files And Roles

- `cases/<case_id>.json`: explicit validation input description.
- `data/<case_id>/`: archived input/output data copied from local benchmark
  dumps. This directory is intended to be committed.
- `golden/<case_id>.artifact.json`: reviewed baseline artifact. This is the
  source of truth for comparison.
- `out/<case_id>.artifact.json`: current run artifact. This is temporary output
  and is not a source of truth.
- `out/live-native/<case_id>/`: temporary native GPU generation directory used
  by `--producer native-live`.
- `archive_benchmark_case.py`: copies selected data from `run/crust_dumps/...`
  into `data/<case_id>/` and writes the matching case file.

Cases should reference `data/<case_id>/`, not `run/crust_dumps/...`, because
`run/` is local dump/cache data and is not version controlled.

## Pass Mechanism

For each case, `gpu_validation --compare-golden` performs these steps in
`archive` mode:

1. Load the case JSON.
2. Resolve `irDir` and optional `benchmarkDir`.
3. Expand `chunkColumns` into full section requests:
   - `height / 16` sections per chunk column.
   - `minY / 16` as the first section Y.
4. Hash all case input files from `irDir`:
   - all `.bin` files.
   - all `.json` files.
5. Hash the pipeline spec surrogate:
   - world config.
   - output-affecting options.
   - phase variant/workgroup/batch/pool values currently represented in the case.
   - expanded section requests.
6. Hash selected archived GPU output chunks if `benchmarkDir` is present:
   - `gpu_block_results/chunk_x_z.bin`
   - `gpu_biome_results/chunk_x_z.bin`
7. Write the current artifact to `out/<case_id>.artifact.json`.
8. Compare selected assertion fields against `golden/<case_id>.artifact.json`.

The test passes only if all compared assertion fields match.

With `--producer native-live`, the command first:

1. Copies the case IR files into `out/live-native/<case_id>/ir`.
2. Writes a temporary `metadata.json` for the native benchmark runner.
3. Dynamically loads the native library from `run/native/` unless `--native-lib`
   is supplied.
4. Runs `crust_runner_*` in Pass1 mode.
5. Uses the newly generated `gpu_block_results/` and `gpu_biome_results/` files
   as the output source for `blocksBytesHash` and `biomeOutputHash`.

The comparison mechanism after that is identical to `archive` mode.

## Assertion Layers

The comparison is field-based, not raw JSON text comparison.

The runner checks these layers:

- `case`
  - `artifactVersion`
  - `caseId`
  - `caseVersion`
- `config`
  - `caseInputHash`
  - `pipelineSpecHash`
  - `compatibilityKey`
- `layout`
  - `bufferLayoutHash`
  - `descriptorLayoutHash`
- `shader`
  - `shaderVariantKey`
  - `glslHash`
  - `spirvHash`
- `output`
  - `blocksBytesHash`
  - `biomeOutputHash`

If any field differs, the command exits non-zero and prints:

- the failing layer.
- the field name.
- expected value from golden.
- actual value from the current artifact.
- the first raw artifact line difference as extra context.

## What Currently Counts As Output Stability

For benchmark-backed archive cases, `blocksBytesHash` and `biomeOutputHash` are
hashes of selected archived GPU result chunk files. This means an archive pass
proves:

- the archived GPU baseline files are present.
- the selected block result bytes match the reviewed golden artifact.
- the selected biome result bytes match the reviewed golden artifact.

It does not prove that the GPU generator was run during that archive command.

For `native-live`, those same fields are hashes of output files generated during
the command. This means a native-live pass proves:

- the current native GPU generator can load the archived IR.
- the current native GPU generator can produce the selected chunks.
- the generated block and biome output bytes match the reviewed golden hashes.

The first native-live implementation uses the existing native benchmark runner
API (`crust_runner_*`). That path is native-only and fast to run locally. It is
not the Java FFM scheduler-ring path; a later producer can replace the internal
runner with a C API scheduler-ring driver while keeping the artifact comparison
unchanged.

## Runtime Key

`runtimeKey` is diagnostic-only.

It may include compiler/runtime details such as compiler family/version and,
later, GPU adapter, driver, transfer queue, timeline semaphore, shader cache, or
debug readback settings.

A different `runtimeKey` does not fail the comparison by itself. Runtime changes
must not change final block/biome output under the same compatibility key.

## Pending Fields

Some fields intentionally have `pending:*` values:

- `glslHash`
- `spirvHash`
- `bufferLayoutHash`
- `descriptorLayoutHash`

These placeholders keep the artifact schema stable before the matching systems
exist as clean modules. When `WorldgenPipelineSpec`, `WorldgenBufferLayout`,
shader template generation, and shader cache are introduced, these fields should
be replaced with real hashes without changing the high-level pass mechanism.

## Compatibility Key

`compatibilityKey` means: same declared output behavior must produce byte-exact
final output.

The current key is derived from:

- case id/version.
- case input hash.
- pipeline spec hash.

Future revisions should include all output-affecting options, rules version,
shader variant key, and buffer layout hash once those concepts are first-class.

Performance/runtime-only options should not enter output compatibility unless
they are proven to affect output.

## When To Update Golden

Updating golden is allowed when:

- fixing a known bug intentionally changes output.
- increasing the compatibility/case/rules version.
- adding a new option variant with its own baseline.
- adding a new case or expanding a case's selected chunk sample.

Updating golden is not allowed for:

- pure refactors.
- file moves.
- shader text migration with no intended behavior change.
- executor splitting.
- descriptor/command reorderings.
- performance optimization.

For refactors, the correct result is that `--compare-golden` still passes.

## How To Run

Build:

```powershell
& 'D:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' `
  --build native\build --target gpu_validation --config Debug -- /m
```

Run all GPU validation cases through CTest:

```powershell
& 'D:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe' `
  --test-dir native\build -C Debug -R gpu_validation --output-on-failure
```

Compare one case:

```powershell
native\build\bin\gpu_validation.exe `
  --case native\tests\gpu_validation\cases\benchmark_20260404_smoke.json `
  --compare-golden
```

Run one case by generating fresh native GPU output:

```powershell
native\build\bin\gpu_validation.exe `
  --case native\tests\gpu_validation\cases\benchmark_20260404_smoke.json `
  --producer native-live `
  --compare-golden
```

Write or refresh golden after review:

```powershell
native\build\bin\gpu_validation.exe `
  --case native\tests\gpu_validation\cases\benchmark_20260404_smoke.json `
  --write-golden
```

Archive a case from a local benchmark dump:

```powershell
C:\ProgramData\miniconda3\python.exe native\tests\gpu_validation\archive_benchmark_case.py `
  --source run\crust_dumps\benchmark\parallel_benchmark_20260404_161233 `
  --case-id benchmark_20260404_smoke `
  --chunk=-9,-22 --chunk=-41,-54 --chunk=23,10 --chunk=-16,-16 --chunk=0,0 `
  --overwrite
```

## Current Limitations

- Default CTest uses archived output data so it can remain useful in no-GPU
  environments.
- `native-live` currently uses the native benchmark runner API, not the Java FFM
  scheduler-ring path.
- Java output is intentionally not compared here.
- Floating-point tolerance is intentionally not part of final block/biome
  comparison.
- Existing cases are overworld-focused.
- Extreme coordinates, other dimensions, large biomes, and structure/Beardifier
  cases should be added as separate case/data/golden sets.

These limitations are deliberate for the first validation-system step. The goal
is to establish stable automation and golden ownership before deeper refactors.
