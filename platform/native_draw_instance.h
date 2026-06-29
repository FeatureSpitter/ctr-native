#ifndef NATIVE_DRAW_INSTANCE_H
#define NATIVE_DRAW_INSTANCE_H

struct PushBuffer;
struct Instance;
struct ModelHeader;
struct ModelFrame;
struct TextureLayout;

void NativeDrawInstance_Init(void);
void NativeDrawInstance_Shutdown(void);
void NativeDrawInstance_OnLevelLoad(void);
void NativeDrawInstance_OnLevelUnload(void);
void NativeDrawInstance_Render(struct PushBuffer *pb);

/* Hook-based pipeline: BeginFrame arms the hook, the game's RenderBucket emit
   funnel calls EmitModelTri per triangle, Flush draws the batch. */
void NativeDrawInstance_BeginFrame(void);
int NativeDrawInstance_Active(void);
void NativeDrawInstance_Flush(struct PushBuffer *pb);
void NativeDrawInstance_EmitScreenTri(
	int col0, int col1, int col2,
	struct TextureLayout *tex, int semiTrans);

#endif
