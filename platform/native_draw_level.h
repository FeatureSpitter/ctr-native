#ifndef NATIVE_DRAW_LEVEL_H
#define NATIVE_DRAW_LEVEL_H

struct mesh_info;
struct PushBuffer;

void NativeDrawLevel_Init(void);
void NativeDrawLevel_Shutdown(void);
void NativeDrawLevel_OnLevelLoad(struct mesh_info *mi);
void NativeDrawLevel_OnLevelUnload(void);
void NativeDrawLevel_Render(struct PushBuffer *pb);
int NativeDrawLevel_IsActive(void);
int NativeDrawLevel_HasGeometry(void);
void NativeDrawLevel_SetActive(int active);

#endif
