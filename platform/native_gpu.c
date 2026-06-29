/*
 * native_gpu.c — PS1 primitive renderer PERMANENTLY REMOVED.
 * All rendering goes through the native GL pipeline.
 * Only state stubs remain for save/restore compatibility.
 */

#include <macros.h>
#include "platform/native_gpu.h"

#include <platform.h>
#include <string.h>

#define NATIVE_GPU_STATE_MAGIC   0x47525443
#define NATIVE_GPU_STATE_VERSION 1

DISPENV activeDispEnv;
DRAWENV activeDrawEnv;
int g_GPUDisabledState = 0;

typedef struct
{
	DRAWENV drawenv;
	DISPENV dispenv;
} NativeGpuStateSnapshot;

int NativeGpu_HasPendingSplits(void) { return 0; }
void ClearSplits(void) {}

int NativeGpu_GetStateSize(void)
{
	return (int)sizeof(NativeGpuStateSnapshot);
}

int NativeGpu_CaptureState(void *dst, int dstSize)
{
	if (dstSize < (int)sizeof(NativeGpuStateSnapshot)) return 0;
	NativeGpuStateSnapshot *snap = (NativeGpuStateSnapshot *)dst;
	snap->drawenv = activeDrawEnv;
	snap->dispenv = activeDispEnv;
	return 1;
}

int NativeGpu_RestoreState(const void *src, int srcSize)
{
	if (srcSize < (int)sizeof(NativeGpuStateSnapshot)) return 0;
	const NativeGpuStateSnapshot *snap = (const NativeGpuStateSnapshot *)src;
	activeDrawEnv = snap->drawenv;
	activeDispEnv = snap->dispenv;
	return 1;
}
