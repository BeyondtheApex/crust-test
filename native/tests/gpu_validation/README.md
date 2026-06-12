# GPU Worldgen Validation

This directory is the automation entry point for worldgen refactor safety.

For the exact pass/fail mechanism, see `PASS_CRITERIA.md`.

The runner is intentionally small and assertion-oriented:

- `cases/` contains explicit `WorldgenCase` inputs.
- `golden/` contains reviewed baseline artifacts.
- `out/` contains current run artifacts and is not a source of truth.
- `gpu_validation --case <case> --write-golden` writes a reviewed baseline.
- `gpu_validation --case <case> --compare-golden` produces a current artifact and compares it against the baseline.
- `gpu_validation --case <case> --producer native-live --compare-golden` copies the
  archived IR into `out/live-native/<case_id>/`, runs the native GPU generator,
  hashes the generated output, and compares it against the same baseline.
- `benchmarkDir` is optional and points at an existing dump with `gpu_block_results/`
  and `gpu_biome_results/`. It is used to hash a small selected GPU output subset.
- `chunkColumns` expands to every section in those chunk columns and also becomes
  the default output chunk sample.
- `data/<case_id>/` stores archived validation inputs copied from local benchmark
  dumps. Cases should point here, not at `run/crust_dumps/...`.

The compare step checks stable assertion layers instead of raw JSON text:

- case identity
- config hashes: input hash, pipeline spec hash, compatibility key
- layout hashes
- shader hashes
- final output hashes

`runtimeKey` is recorded for diagnostics only. A changed compiler, adapter, driver, transfer queue setting, or cache setting must not by itself fail output compatibility.

Fields marked `pending:*` are placeholders for the next roadmap steps. They make the artifact schema stable now, while keeping the implementation free to connect `WorldgenPipelineSpec`, `WorldgenBufferLayout`, shader hashes, and GPU block/biome readback later.

## Producers

`archive` is the default producer. It never loads the native GPU library and is
appropriate for no-GPU CI. It validates the committed case data and golden
artifacts.

`native-live` is the developer fast-check producer. It dynamically loads
`run/native/crust_native.dll` on Windows, prepares a temporary benchmark-shaped
directory under `out/live-native/<case_id>/`, runs native GPU generation in
Pass1 mode, then compares the generated block/biome hashes with golden.

Example:

```powershell
native\build\bin\gpu_validation.exe `
  --case native\tests\gpu_validation\cases\benchmark_20260404_smoke.json `
  --producer native-live `
  --compare-golden
```

Use `--native-lib <path>` if the native library is not in `run/native/`.

## Archiving From Benchmark Dumps

Use `archive_benchmark_case.py` to copy a small immutable subset out of a local
benchmark dump:

```powershell
python native/tests/gpu_validation/archive_benchmark_case.py `
  --source run/crust_dumps/benchmark/parallel_benchmark_20260404_161233 `
  --case-id benchmark_20260404_smoke `
  --chunk=-9,-22 --chunk=-41,-54 --chunk=23,10 --chunk=-16,-16 --chunk=0,0 `
  --overwrite
```

The script copies IR inputs, selected GPU block/biome result chunks, and a
manifest into `data/<case_id>/`, then writes `cases/<case_id>.json` to reference
that archived data. It never mutates the source dump.
