# Water Shader Data Plan

Summary: Move Gerstner evaluation to plugin shader source and share zone-relative spectra through GPUScene.

Last reviewed: 2026-12-12

Status: Archived
Completed: 2026-12-12

## Current Status

Stages 1 and 2 passed on Win64 Debug. WaterZoneVulkanTests (172152 log)
checks the source dependency, three operands, both generated stages and fixed
time rendering against CPU queries. RendererSceneContractTests (172123 log)
passed 190 tests including sharing, zero fallback, recovery and range reuse.
One GPUScene buffer is now allocated per scene with a 16-byte minimum.
Only shaders consuming the record require a reflected binding.

Stage 3 passed the Win64 Debug editor all build (173546) and the remaining
native gates. MaterialShaderReloadTests (173344) verified a plugin body edit
changes the captured material identity and leaves the default material alone.
The fixture uses a temporary plugin directory. MaterialCookTests (172808)
passed 6 cases, RenderShaderContractTests (173421) passed 87 and
MaterialCompilerTests (173459) passed 138. WaterZoneVulkanTests passed again
(173543). StaticMeshRenderPreparationVulkanTests passed all 32 cases (173942)
after updating cold upload expectations, waiting for the changed PSO materials
to compile and transitioning the test depth attachment before direct submission.

## Measurements

Win64 Debug, full WaterZoneSurface, before (ed11bd9c0) and after the shared
record migration (0eb4c0b35). The temporary Vulkan probe alternated the full
material and a detail-only control. Each forced compile incremented the
compiler counter once. Times are medians of eight full runs after warmup.

| Metric | Before | After |
| --- | ---: | ---: |
| Gerstner numeric operands | 19 | 3 |
| Normalized MIR nodes | 513 | 497 |
| Generated Slang bytes | 31,468 | 24,637 |
| Vertex SPIR-V bytes | 18,976 | 13,340 |
| Water color SPIR-V bytes | 126,596 | 124,228 |
| Vertex compile ms | 157.8 | 163.0 |
| Water color compile ms | 769.2 | 813.4 |

The generated programs shrank. The separate runs show no compile time
improvement. GPU execution time and memory bandwidth were not measured.
The primitive and instance custom data arrays keep their existing strides.
Sharing removes repeated wave values from those arrays without shrinking them.

## Goal

Keep the static mesh path and CPU query contract. Share one packed record per
distinct spectrum within each zone generation, including origin phase. Use a
generic primitive record index, a dynamic wave count and a zero-record fallback.
Keep Water semantics in the plugin. Dedicated water geometry and WaterInfo
textures are outside this migration.

## Implementation Stages

### Stage 1: Load plugin shader functions

- [x] Resolve the Water shader through its plugin source root. Include source
  identity in material compilation and support dependency refresh.
- [x] Verify file-backed evaluation in the Water Zone Vulkan test.

### Stage 2: Share scene records and migrate water

Depends on Stage 1. Extend the GPUScene transaction and shader function contract
together so no intermediate Water material expects an unbound resource.

- [x] Upload, retain and retire shared records with scene data. Validate sharing,
  fallback and rebuild behavior.
- [x] Declare the resource dependency in MIR, bind only where consumed, and
  replace per-tile wave lanes. Restore the 16-input limit.
- [x] Check the actual generated stages and CPU versus Vulkan water behavior.

### Stage 3: Verify integration

Depends on Stage 2. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows.

- [x] Build all editor targets for the shared scene binding and proxy ABI.
- [x] Exercise material compilation, reload, Cook, GPUScene and water rendering.
- [x] Document ownership and record results, including the comparison with the
  prior material measurements.
