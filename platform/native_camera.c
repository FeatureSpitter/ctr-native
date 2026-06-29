#ifdef CTR_NATIVE

/*
 * Native Camera Matrix
 * Extracts the PSX GTE view matrix from PushBuffer and builds a float4x4 MVP
 * compatible with OpenGL.
 *
 * PSX GTE convention:
 *   matrix_ViewProj.m[3][3] is s16, 12-bit fixed point (4096 = 1.0)
 *   matrix_ViewProj.t[3] is s32, world units
 *   Perspective: screen_x = (x * h / z) + ofx
 *   Y goes down in screen space
 */

static void NativeCamera_MatMul4x4(float *out, const float *a, const float *b)
{
	for (int col = 0; col < 4; col++)
	{
		for (int row = 0; row < 4; row++)
		{
			out[col * 4 + row] =
				a[0 * 4 + row] * b[col * 4 + 0] +
				a[1 * 4 + row] * b[col * 4 + 1] +
				a[2 * 4 + row] * b[col * 4 + 2] +
				a[3 * 4 + row] * b[col * 4 + 3];
		}
	}
}

void NativeCamera_ExtractView(struct NativeCameraState *cam, const MATRIX *viewProj)
{
	/*
	 * PSX matrix_ViewProj is row-major 3x3 rotation (s16/4096) + translation (s32).
	 * Convert to column-major 4x4 float for GL.
	 * Note: PSX Y axis points down; we negate Y row for GL (Y up).
	 */
	float *m = cam->viewMatrix;
	memset(m, 0, 16 * sizeof(float));

	float scale = 1.0f / 4096.0f;

	/* Column 0 */
	m[0]  = (float)viewProj->m[0][0] * scale;
	m[1]  = (float)viewProj->m[1][0] * scale;
	m[2]  = (float)viewProj->m[2][0] * scale;

	/* Column 1 */
	m[4]  = (float)viewProj->m[0][1] * scale;
	m[5]  = (float)viewProj->m[1][1] * scale;
	m[6]  = (float)viewProj->m[2][1] * scale;

	/* Column 2 */
	m[8]  = (float)viewProj->m[0][2] * scale;
	m[9]  = (float)viewProj->m[1][2] * scale;
	m[10] = (float)viewProj->m[2][2] * scale;

	/* Column 3 (translation) */
	m[12] = (float)viewProj->t[0];
	m[13] = (float)viewProj->t[1];
	m[14] = (float)viewProj->t[2];
	m[15] = 1.0f;
}

void NativeCamera_BuildProjection(struct NativeCameraState *cam, int screenW, int screenH,
                                  int distanceToScreen)
{
	/*
	 * PSX perspective: sx = x * h / z, sy = y * h / z
	 * For GL clip space (w_clip = z_view):
	 *   x_ndc = x * 2h / (W * z)  →  P[0][0] = 2h/W, P[3][2] = 1 (w=z)
	 *
	 * Since we negated Y in the view matrix, projection Y is positive.
	 */
	float h = (float)distanceToScreen;
	float W = (float)screenW;
	float H = (float)screenH;
	float znear = 8.0f;
	float zfar = 80000.0f;

	float *p = cam->projMatrix;
	memset(p, 0, 16 * sizeof(float));

	p[0]  = 2.0f * h / W;          /* column 0, row 0 */
	p[5]  = -2.0f * h / H;        /* column 1, row 1: negate Y (PSX Y-down → GL Y-up) */
	p[10] = (zfar + znear) / (zfar - znear);   /* column 2, row 2 */
	p[11] = 1.0f;                  /* column 2, row 3: w_clip = +z_view (PSX: +Z = forward) */
	p[14] = -(2.0f * zfar * znear) / (zfar - znear); /* column 3, row 2 */
}

void NativeCamera_BuildMVP(struct NativeCameraState *cam)
{
	NativeCamera_MatMul4x4(cam->mvpMatrix, cam->projMatrix, cam->viewMatrix);
}

void NativeCamera_Update(struct NativeCameraState *cam, struct PushBuffer *pb)
{
	NativeCamera_ExtractView(cam, &pb->matrix_ViewProj);
	NativeCamera_BuildProjection(cam, pb->rect.w, pb->rect.h, pb->distanceToScreen_PREV);
	NativeCamera_BuildMVP(cam);
}

#endif /* CTR_NATIVE */
