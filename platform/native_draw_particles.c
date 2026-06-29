#ifdef CTR_NATIVE

/*
 * Native Particle Rendering (Phase 3)
 *
 * CTR particles (rain, snow, exhaust, sparks, etc.) are emitted as screen-space
 * textured quads through the PS1 OT. They're fundamentally 2D billboard sprites
 * that don't interact with the z-buffer.
 *
 * Current approach: particles continue through the PS1 OT pipeline unchanged.
 * After the native level renders with z-buffer, particles draw on top with
 * depth-test disabled (matching PS1 behavior where particles overlay everything).
 *
 * Future enhancement: batch all particle quads into a single dynamic VBO per
 * frame with a billboard vertex shader for perspective-correct particle scaling.
 */

void NativeDrawParticles_Init(void)
{
}

void NativeDrawParticles_Shutdown(void)
{
}

#endif /* CTR_NATIVE */
