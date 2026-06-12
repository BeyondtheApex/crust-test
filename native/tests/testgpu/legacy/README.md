# Legacy GPU GTests

These tests predate the current validation flow and are no longer part of the
default GPU test target.

Current validation should use:

- `native/tests/gpu_validation`
- native-live producer comparisons against golden artifacts
- GUI/validation tooling
- `native/tests/testgpu/test_world_generator.cpp` for the remaining gtest entry

Do not add files from this directory back to `gpu_tests` unless the test has
been refreshed to match the current worldgen pipeline and validation contract.
