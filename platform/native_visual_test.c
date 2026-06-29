#ifdef CTR_VISUAL_TEST

#include <sys/stat.h>

extern int g_windowWidth;
extern int g_windowHeight;

static int s_vtActive = 0;
static int s_vtFrameCounter = 0;
static int s_vtCaptureInterval = 30;
static int s_vtMaxCaptures = 20;
static int s_vtCaptureCount = 0;
static int s_vtStartFrame = 60;
static char s_vtOutputDir[256] = "frames_output";

void NativeVisualTest_Init(int argc, char *argv[])
{
	for (int i = 1; i < argc; i++)
	{
		if (strcmp(argv[i], "--visual-test") == 0)
		{
			s_vtActive = 1;
		}
		else if (strcmp(argv[i], "--capture-reference") == 0)
		{
			s_vtActive = 1;
			snprintf(s_vtOutputDir, sizeof(s_vtOutputDir), "frames_reference");
		}
		else if (strcmp(argv[i], "--capture-test") == 0)
		{
			s_vtActive = 1;
			snprintf(s_vtOutputDir, sizeof(s_vtOutputDir), "frames_test");
		}
		else if (strcmp(argv[i], "--vt-output") == 0 && i + 1 < argc)
		{
			snprintf(s_vtOutputDir, sizeof(s_vtOutputDir), "%s", argv[++i]);
		}
		else if (strcmp(argv[i], "--vt-interval") == 0 && i + 1 < argc)
		{
			s_vtCaptureInterval = atoi(argv[++i]);
			if (s_vtCaptureInterval < 1) s_vtCaptureInterval = 1;
		}
		else if (strcmp(argv[i], "--vt-max") == 0 && i + 1 < argc)
		{
			s_vtMaxCaptures = atoi(argv[++i]);
		}
		else if (strcmp(argv[i], "--vt-start") == 0 && i + 1 < argc)
		{
			s_vtStartFrame = atoi(argv[++i]);
		}
	}

	if (!s_vtActive)
		return;

#ifdef _WIN32
	_mkdir(s_vtOutputDir);
#else
	mkdir(s_vtOutputDir, 0755);
#endif

	Platform_Log("[CTR VisualTest] Active: output=%s interval=%d max=%d start=%d\n",
		s_vtOutputDir, s_vtCaptureInterval, s_vtMaxCaptures, s_vtStartFrame);
}

static void NativeVisualTest_CaptureFrame(void)
{
	int w = g_windowWidth;
	int h = g_windowHeight;
	u8 *pixels = (u8 *)malloc(w * h * 4);
	if (!pixels) return;

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

	/* Force alpha=255 — display doesn't use alpha, prevents transparent PNGs */
	for (int i = 3; i < w * h * 4; i += 4)
		pixels[i] = 0xFF;

	/* glReadPixels returns bottom-up; flip vertically for PNG */
	int rowBytes = w * 4;
	u8 *rowBuf = (u8 *)malloc(rowBytes);
	if (rowBuf)
	{
		for (int y = 0; y < h / 2; y++)
		{
			u8 *top = pixels + y * rowBytes;
			u8 *bot = pixels + (h - 1 - y) * rowBytes;
			memcpy(rowBuf, top, rowBytes);
			memcpy(top, bot, rowBytes);
			memcpy(bot, rowBuf, rowBytes);
		}
		free(rowBuf);
	}

	SDL_Surface *surface = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, pixels, rowBytes);
	if (surface)
	{
		char path[512];
		snprintf(path, sizeof(path), "%s/frame_%05d.png", s_vtOutputDir, s_vtFrameCounter);
		if (!SDL_SavePNG(surface, path))
		{
			snprintf(path, sizeof(path), "%s/frame_%05d.bmp", s_vtOutputDir, s_vtFrameCounter);
			SDL_SaveBMP(surface, path);
		}
		SDL_DestroySurface(surface);
		Platform_Log("[CTR VisualTest] Captured %s (capture %d/%d)\n", path, s_vtCaptureCount + 1, s_vtMaxCaptures);
	}

	free(pixels);
	s_vtCaptureCount++;
}

void NativeVisualTest_OnFrameEnd(void)
{
	if (!s_vtActive)
	{
		static int _vtDbg = 0;
		if (_vtDbg == 0) { fprintf(stderr, "[CTR VisualTest] NOT active\n"); _vtDbg = 1; }
		return;
	}

	s_vtFrameCounter++;

	if (s_vtFrameCounter < s_vtStartFrame)
		return;

	int framesSinceStart = s_vtFrameCounter - s_vtStartFrame;
	if (framesSinceStart % s_vtCaptureInterval == 0 && s_vtCaptureCount < s_vtMaxCaptures)
	{
		NativeVisualTest_CaptureFrame();
	}

	if (s_vtCaptureCount >= s_vtMaxCaptures)
	{
		Platform_Log("[CTR VisualTest] All %d frames captured. Exiting.\n", s_vtMaxCaptures);
		exit(0);
	}
}

int NativeVisualTest_IsActive(void)
{
	return s_vtActive;
}

int NativeVisualTest_ShouldHideWindow(void)
{
	return s_vtActive;
}

int NativeVisualTest_ShouldMuteAudio(void)
{
	return s_vtActive;
}

#endif /* CTR_VISUAL_TEST */
