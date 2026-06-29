#ifndef NATIVE_CAMERA_H
#define NATIVE_CAMERA_H

struct NativeCameraState
{
	float viewMatrix[16];
	float projMatrix[16];
	float mvpMatrix[16];
};

#endif
