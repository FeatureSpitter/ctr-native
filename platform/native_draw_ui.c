#ifdef CTR_NATIVE

/*
 * Native UI/HUD Rendering (Phase 4)
 *
 * CTR's UI (HUD, menus, text, minimap) is rendered as 2D screen-space primitives
 * through the PS1 OT. These are orthographic overlays that always render last
 * (on top of all 3D content).
 *
 * Current approach: UI continues through the PS1 OT pipeline unchanged.
 * The existing OT-based renderer already handles:
 *   - Font rendering (FONT_GT4 quads)
 *   - HUD elements (speed, lap, wumpa count)
 *   - Menus and text
 *   - Minimap
 *   - Fade effects
 *
 * When the native level renderer is active, these primitives are drawn AFTER
 * the 3D pass with depth test disabled (orthographic overlay), which matches
 * the PS1's rendering order.
 *
 * Future enhancement: extract UI draw commands into a separate orthographic
 * batch with dedicated UI atlas for resolution-independent scaling.
 */

void NativeDrawUI_Init(void)
{
}

void NativeDrawUI_Shutdown(void)
{
}

#endif /* CTR_NATIVE */
