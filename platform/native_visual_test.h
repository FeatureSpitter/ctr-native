#ifndef NATIVE_VISUAL_TEST_H
#define NATIVE_VISUAL_TEST_H

#ifdef CTR_VISUAL_TEST

void NativeVisualTest_Init(int argc, char *argv[]);
void NativeVisualTest_OnFrameEnd(void);
int NativeVisualTest_IsActive(void);
int NativeVisualTest_ShouldHideWindow(void);
int NativeVisualTest_ShouldMuteAudio(void);

#else

#define NativeVisualTest_Init(argc, argv) ((void)0)
#define NativeVisualTest_OnFrameEnd() ((void)0)
#define NativeVisualTest_IsActive() 0
#define NativeVisualTest_ShouldHideWindow() 0
#define NativeVisualTest_ShouldMuteAudio() 0

#endif

#endif
