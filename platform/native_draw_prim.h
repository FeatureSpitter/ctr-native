#ifndef NATIVE_DRAW_PRIM_H
#define NATIVE_DRAW_PRIM_H

void NativeDrawPrim_Init(void);
void NativeDrawPrim_Shutdown(void);
void NativeDrawPrim_BeginFrame(void);
int  NativeDrawPrim_Active(void);
void NativeDrawPrim_OnAddPrim(void *p);
void NativeDrawPrim_DeferToFinal(void);
void NativeDrawPrim_FlushEarly(void);
void NativeDrawPrim_Flush(int viewX, int viewY, int viewW, int viewH);

#endif
