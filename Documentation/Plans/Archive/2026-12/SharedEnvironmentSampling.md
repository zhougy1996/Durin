# Shared Environment Sampling Plan

Summary: Separate renderer BRDF integration from sky publication and share reflection sampling across surfaces and water.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P0 of the [reflection roadmap](../../../Roadmaps/ReflectionEnvironment.md) passed
on Win64-Debug-DurinEditor with Vulkan on an RTX 3090. The reference was
`f85b68a8f`. The final Windows sources passed `RendererSceneContractTests`,
`RendererSceneVulkanTests`, `SkyBoxVulkanIntegrationTests`,
`MaterialRenderingVulkanTests` and `WaterSurfaceRenderingVulkanTests`.
The Metal reassociation fixture was migrated by inspection after the Windows
batch. It is excluded from this preset and still needs a macOS run.
The [runtime contract](../../../Runtime/Rendering/Features/SkyLighting.md) owns the result.

## Goal

Keep the existing GGX and SH response and asynchronous sky lifetime. Follow
UE 5.8 system texture ownership for the split-sum lookup. Preserve GPU
integration on Durin and request it independently of sky capture. Use the
published cube's mip count and one shader sampling contract across consumers.

## Implementation Stages

### Stage 0: Share environment resources and verify sky parity

- [x] Record Vulkan sky output and update timing before changing the renderer.
- [x] Separate integration from capture and remove generation-owned lookup state.
- [x] Share reflection and diffuse sampling with water and derive mip mapping from the cube.
- [x] Verify no-sky lookup, refresh, retirement, forward, deferred and water
  using the [native test workflow](../../../Agents/Testing.md). Compare the same
  sky fixtures and record timing limitations before closing the roadmap gate.

## Vulkan baseline

After a warm-up, run `SkyBoxVulkanIntegrationTests` five times per revision
with `DURIN_TEST_KEEP_WORK=1`. Compare the reported sky capture update
timestamp across runs. Each sample includes six-face capture, ordinary mips,
SH and GGX for a refreshed sky. It excludes first-use LUT integration,
steady frame shading, test readbacks and CPU build time.

| Revision | GPU samples in ms | Median | Nearest-rank p95 |
| --- | --- | ---: | ---: |
| Reference | 1.62243, 1.62438, 1.62269, 1.62438, 1.62586 | 1.62438 | 1.62586 |
| P0 | 1.62019, 2.03386, 1.65446, 1.65462, 1.65267 | 1.65446 | 2.03386 |

The reference warm-up took 13.5966 ms. The P0 integration batch warmed the
revised shaders. The 0.03008 ms median increase is diagnostic only. The GPU
was shared, clocks varied and p95 is the maximum of five observations.
There is no performance threshold or speedup claim.

All ten SkyParity directories matched byte for byte across 165 named
`.rgba16f`, `.rgba8` and `.f32` outputs per run. These include all 96
specified and captured prefilter face levels, 48 radiance face levels,
both SH and BRDF readbacks and procedural sky views. The first 16 hex
digits of SHA-256 over concatenated sorted filename and lowercase SHA-256
hex pairs were `74a159accc33cfa1`. This is a local comparison fingerprint.
Forward, deferred, clear coat and water use their GPU fixture assertions.
The new no-sky test checks near-normal smooth BRDF scale and cross-scene
texture reuse. Bistro was outside this controlled comparison.
