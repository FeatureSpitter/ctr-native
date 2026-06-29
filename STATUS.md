# CTR Native Rendering Status

## Problem: Rendering Holes in Level Geometry

Camera-dependent holes (missing quads/triangles) appear in level geometry during gameplay and intros.

## Root Cause Analysis

The PS1 rendering pipeline has two mechanisms that produce holes in the native port:

### 1. Near-Subdivision (Key 3) — `g_dbg_cull_nearsub`

**What it does:** PS1 subdivides near-camera quads into 4 sub-faces for higher texture resolution. Each sub-face gets a dedicated higher-res texture from `ptr_texture_mid[0..3]`.

**Why it breaks natively:**
- **Degenerate geometry:** After GTE projection at higher resolutions, sub-face vertices can coincide, producing zero-area polygons the rasterizer can't fill.
- **T-junction gaps:** When one block is subdivided and its neighbor isn't, the mid-vertex on the shared edge doesn't lie exactly on the neighbor's straight edge → pixel gaps.
- **Multiple internal culling mechanisms** (NCLIP, fully-near, offscreen) reject sub-faces that would be visible, and disabling them all still leaves degenerate geometry issues.

**Current fix:** Disabled. All blocks render as full quads via the low-direct path using `ptr_texture_low`.

**Trade-off:** `ptr_texture_low` is lower resolution than the per-sub-face `ptr_texture_mid` textures. Blocks near (but not extremely near) the camera appear slightly pixelated.

### 2. NCLIP Backface Culling in Low-Direct (Key 6) — `g_dbg_cull_nclip_low`

**What it does:** PS1's NCLIP instruction computes the cross-product of screen-space edges to determine polygon winding. Zero or negative = backfacing = culled.

**Why it breaks natively:** At higher resolutions and with sub-pixel vertex precision, the cross-product can be zero or negative for legitimately visible quads (especially thin/elongated ones viewed at grazing angles).

**Current fix:** Disabled. All quads in the low-direct path are drawn regardless of winding.

**Trade-off:** None visible — the ordering table handles depth ordering, so backfacing quads that shouldn't be seen are occluded naturally.

## The Proper Fix: Native OpenGL Rendering

The PS1 rendering pipeline (`DrawLevelOvr1P`) exists because:
- PS1 has no z-buffer → needs Ordering Table for depth sorting
- PS1 has limited fill rate → needs LOD/subdivision to reduce texture bandwidth
- PS1 has no perspective-correct texturing → needs subdivision to reduce affine distortion
- PS1 has limited polygon budget → needs aggressive culling (NCLIP, visibility bits, offscreen)

**None of these constraints apply on native hardware.** The proper fix:

1. **Render level geometry directly in OpenGL** with:
   - Real z-buffer depth testing (replaces Ordering Table)
   - Always use highest-resolution textures (`ptr_texture_mid` at max LOD)
   - Hardware perspective-correct texture mapping (no subdivision needed)
   - Standard GL backface culling or none (closed world, OT handles occlusion)

2. **Data available for this:**
   - `QuadBlock` has full 3D vertex positions (`LevVertex` array via `block->index[]`)
   - 9-point grid: corners (0-3) + edge midpoints (4,5,7,8) + center (6)
   - `ptr_texture_mid[4]` has per-sub-face textures with UV coordinates
   - All geometry is already projected through GTE → world-space positions known

3. **What to keep from PS1 pipeline:**
   - Visibility bit culling (BSP/PVS) — still useful for not submitting invisible geometry
   - The game logic, animations, particle effects etc. — only level terrain rendering changes

## Debug Toggle Keys (1-0)

| Key | Variable | Default | Description |
|-----|----------|---------|-------------|
| 1 | `g_dbg_cull_offscreen` | 1 (ON) | Screen-bounds rejection |
| 2 | `g_dbg_cull_visibility` | 1 (ON) | PVS visibility bit culling |
| 3 | `g_dbg_cull_nearsub` | **0 (OFF)** | Near-subdivision |
| 4 | `g_dbg_cull_fullynear` | 1 (ON) | Fully-near face rejection |
| 5 | `g_dbg_cull_nclip_gate` | 1 (ON) | NCLIP in recursive gate |
| 6 | `g_dbg_cull_nclip_low` | **0 (OFF)** | NCLIP in low-direct path |
| 7 | `g_dbg_cull_nclip_sel` | 1 (ON) | NCLIP in selector slot |
| 8 | `g_dbg_cull_nclip_4x1` | 1 (ON) | NCLIP in 4x1 ground paths |
| 9 | `g_dbg_cull_nclip_helper` | 1 (ON) | NCLIP in helper/recursive |
| 0 | `g_dbg_cull_water` | 1 (ON) | Water face culling |

## Known Issues

- **Seg fault on Time Trial race start** — separate bug, unrelated to rendering holes
- **Tree texture "jumping"** with camera movement — likely LOD-related, low priority
