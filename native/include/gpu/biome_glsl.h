/**
 * @file biome_glsl.h
 * @brief Phase 1.5 Biome Shader — migrated to ShaderBuilder templates.
 *
 * All GLSL generation moved to:
 *   - native/shaders/worldgen/biome.comp.glsl.in
 *   - native/shaders/worldgen/common/biome/*.glsl(.in)
 *
 * Dynamic injection (compiled depth IR) handled via
 * ShaderSourceRegistry::registerSource() in BiomeGpuExecutor::createShader().
 *
 * This header is kept for compatibility; no active code remains.
 */

#pragma once

// biome_glsl.h is now a compatibility stub.
// All GLSL generation has been migrated to ShaderBuilder templates.
