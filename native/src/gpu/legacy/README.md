# Legacy GPU Executors

This directory holds standalone GPU executors that are no longer part of the
default worldgen maintenance path.

Default builds exclude these sources:

- `ComputeEngine.cpp`
- `IRGpuExecutor.cpp`
- `PerlinSimplexGpuExecutor.cpp`
- `BiomeBVHGpuExecutor.cpp`
- `VERequestQueue.cpp`

They can be built temporarily with:

```text
-DCRUST_BUILD_GPU_LEGACY_EXECUTORS=ON
```

Keep new worldgen refactor work on the main pipeline:

```text
WorldGenerator -> VerticalExistenceGpuExecutor -> GpuRegionCache2DPool -> SectionGpuExecutor
```

Do not add new production dependencies on this directory. If a test still needs
these executors, guard it behind `CRUST_BUILD_GPU_LEGACY_EXECUTORS`.
