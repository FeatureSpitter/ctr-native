#ifdef CTR_NATIVE

/*
 * Native Primitive Renderer
 *
 * Intercepts AddPrim to capture all 2D primitives (particles, UI, sprites,
 * sky gradients, menu elements) and renders them natively in OpenGL with
 * screen-space coordinates and a real depth buffer.
 *
 * The game's subsystems compute screen positions, colors, and UVs, then call
 * AddPrim to queue them. We read the primitive structs directly — same approach
 * as the instance hook — and emit GL triangles. No PS1 GPU emulation runs.
 */

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

extern int g_windowWidth;
extern int g_windowHeight;
extern u16 vram[];

/* ---------- Shared vertex format ---------- */

struct NativePrimVertex
{
	float pos[3];   /* screen X, screen Y, depth (OT index) */
	float uv[2];    /* texel UV (0..1 in VRAM space) or (-1,-1) untextured */
	float color[4]; /* RGBA 0..1 */
	float texinfo[4]; /* [tpageBaseX, tpageBaseY, clutBaseX, clutBaseY]
	                     bpp encoded: tpageBaseX += 2048 for 8bpp, += 4096 for 16bpp
	                     all -1 = untextured */
};

#define PRIM_MAX_VERTS (128 * 1024)
#define SEMI_MAX_VERTS (64 * 1024)

static struct NativePrimVertex *s_primVerts = NULL;
static int s_primVertCount = 0;

static struct NativePrimVertex *s_semiVerts = NULL;
static int s_semiVertCount = 0;
static int s_semiABR = 1; /* current ABR mode for semi-trans batch */

/* Deferred UI prims: collected before FlushEarly, drawn after instances */
static struct NativePrimVertex *s_deferredVerts = NULL;
static int s_deferredVertCount = 0;
static struct NativePrimVertex *s_deferredSemiVerts = NULL;
static int s_deferredSemiVertCount = 0;

static int s_primActive = 0;
static int s_primGLReady = 0;
static int s_curSemiTrans = 0; /* 0=opaque, 1=semi-trans (ABE set) */
static int s_curABR = 0;       /* ABR mode 0-3 for current prim */

static unsigned int s_primVAO = 0;
static unsigned int s_primVBO = 0;
static unsigned int s_primShader = 0;
static int s_primViewportLoc = -1;
static int s_primTexLoc = -1;
static int s_primRawTexLoc = -1;

/* VRAM textures:
   s_vramTexture — RGBA decoded (for 16-bit direct and CLUT color lookup)
   s_vramRawTexture — R16UI integer texture (for reading 4/8-bit palette indices) */
static unsigned int s_vramTexture = 0;
static unsigned int s_vramRawTexture = 0;
static u8 *s_vramRGBA = NULL;

static const char *s_primVertSrc =
	"#version 140\n"
	"uniform vec4 u_viewport;\n"
	"in vec3 a_position;\n"
	"in vec2 a_uv;\n"
	"in vec4 a_color;\n"
	"in vec4 a_texinfo;\n"
	"out vec2 v_uv;\n"
	"out vec4 v_color;\n"
	"flat out vec4 v_texinfo;\n"
	"void main() {\n"
	"    float ndcX = ((a_position.x - u_viewport.x) / u_viewport.z) * 2.0 - 1.0;\n"
	"    float ndcY = 1.0 - ((a_position.y - u_viewport.y) / u_viewport.w) * 2.0;\n"
	"    float ndcZ = clamp(a_position.z / 65535.0, 0.0, 1.0) * 2.0 - 1.0;\n"
	"    gl_Position = vec4(ndcX, ndcY, ndcZ, 1.0);\n"
	"    v_uv = a_uv;\n"
	"    v_color = a_color;\n"
	"    v_texinfo = a_texinfo;\n"
	"}\n";

static const char *s_primFragSrc =
	"#version 140\n"
	"uniform sampler2D u_vram;\n"
	"uniform usampler2D u_vramRaw;\n"
	"in vec2 v_uv;\n"
	"in vec4 v_color;\n"
	"flat in vec4 v_texinfo;\n"
	"out vec4 fragColor;\n"
	"void main() {\n"
	"    if (v_uv.x < 0.0) {\n"
	"        fragColor = v_color;\n"
	"        return;\n"
	"    }\n"
	"    float tpBaseX = v_texinfo.x;\n"
	"    if (tpBaseX < 0.0) {\n"
	"        vec4 tex = texture(u_vram, v_uv);\n"
	"        if (tex.a < 0.01) discard;\n"
	"        fragColor = tex * v_color;\n"
	"        return;\n"
	"    }\n"
	"    int bpp = 4;\n"
	"    if (tpBaseX >= 4096.0) { bpp = 16; tpBaseX -= 4096.0; }\n"
	"    else if (tpBaseX >= 2048.0) { bpp = 8; tpBaseX -= 2048.0; }\n"
	"    if (bpp == 16) {\n"
	"        vec4 tex = texture(u_vram, v_uv);\n"
	"        if (tex.a < 0.01) discard;\n"
	"        fragColor = tex * v_color;\n"
	"        return;\n"
	"    }\n"
	"    float texU = v_uv.x;\n"
	"    float texV = v_uv.y;\n"
	"    float tpBaseY = v_texinfo.y;\n"
	"    float clutX = v_texinfo.z;\n"
	"    float clutY = v_texinfo.w;\n"
	"    int pixelX, pixelY, clutIdx;\n"
	"    if (bpp == 4) {\n"
	"        pixelX = int(tpBaseX) + int(texU) / 4;\n"
	"        pixelY = int(tpBaseY) + int(texV);\n"
	"        uint raw = texelFetch(u_vramRaw, ivec2(pixelX, pixelY), 0).r;\n"
	"        int nibble = int(texU) & 3;\n"
	"        clutIdx = int((raw >> uint(nibble * 4)) & 0xFu);\n"
	"    } else {\n"
	"        pixelX = int(tpBaseX) + int(texU) / 2;\n"
	"        pixelY = int(tpBaseY) + int(texV);\n"
	"        uint raw = texelFetch(u_vramRaw, ivec2(pixelX, pixelY), 0).r;\n"
	"        int byteIdx = int(texU) & 1;\n"
	"        clutIdx = int((raw >> uint(byteIdx * 8)) & 0xFFu);\n"
	"    }\n"
	"    vec2 clutUV = vec2((clutX + float(clutIdx) + 0.5) / 1024.0, (clutY + 0.5) / 512.0);\n"
	"    vec4 tex = texture(u_vram, clutUV);\n"
	"    if (tex.a < 0.01) discard;\n"
	"    fragColor = tex * v_color;\n"
	"}\n";

static void NativeDrawPrim_EnsureGL(void)
{
	if (s_primGLReady) return;

	s_primVerts = (struct NativePrimVertex *)malloc(PRIM_MAX_VERTS * sizeof(struct NativePrimVertex));
	if (!s_primVerts) return;
	s_semiVerts = (struct NativePrimVertex *)malloc(SEMI_MAX_VERTS * sizeof(struct NativePrimVertex));
	if (!s_semiVerts) return;
	s_deferredVerts = (struct NativePrimVertex *)malloc(PRIM_MAX_VERTS * sizeof(struct NativePrimVertex));
	if (!s_deferredVerts) return;
	s_deferredSemiVerts = (struct NativePrimVertex *)malloc(SEMI_MAX_VERTS * sizeof(struct NativePrimVertex));
	if (!s_deferredSemiVerts) return;

	extern unsigned int NativeDrawLevel_CompileShader(unsigned int type, const char *src);
	extern unsigned int NativeDrawLevel_LinkProgram(unsigned int vert, unsigned int frag);

	unsigned int vs = NativeDrawLevel_CompileShader(GL_VERTEX_SHADER, s_primVertSrc);
	unsigned int fs = NativeDrawLevel_CompileShader(GL_FRAGMENT_SHADER, s_primFragSrc);
	if (!vs || !fs) { if (vs) glDeleteShader(vs); if (fs) glDeleteShader(fs); return; }

	s_primShader = NativeDrawLevel_LinkProgram(vs, fs);
	glDeleteShader(vs);
	glDeleteShader(fs);
	if (!s_primShader) return;

	s_primViewportLoc = glGetUniformLocation(s_primShader, "u_viewport");
	s_primTexLoc = glGetUniformLocation(s_primShader, "u_vram");
	s_primRawTexLoc = glGetUniformLocation(s_primShader, "u_vramRaw");

	glGenVertexArrays(1, &s_primVAO);
	glBindVertexArray(s_primVAO);

	glGenBuffers(1, &s_primVBO);
	glBindBuffer(GL_ARRAY_BUFFER, s_primVBO);
	glBufferData(GL_ARRAY_BUFFER, PRIM_MAX_VERTS * sizeof(struct NativePrimVertex), NULL, GL_DYNAMIC_DRAW);

	int stride = sizeof(struct NativePrimVertex);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void *)0);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void *)(3 * sizeof(float)));
	glEnableVertexAttribArray(2);
	glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, (void *)(5 * sizeof(float)));
	glEnableVertexAttribArray(3);
	glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride, (void *)(9 * sizeof(float)));

	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);

	/* VRAM texture (1024x512 RGBA) */
	s_vramRGBA = (u8 *)malloc(1024 * 512 * 4);
	glGenTextures(1, &s_vramTexture);
	glBindTexture(GL_TEXTURE_2D, s_vramTexture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glBindTexture(GL_TEXTURE_2D, 0);

	/* Raw VRAM texture (1024x512 R16UI) for CLUT index reads in shader */
	glGenTextures(1, &s_vramRawTexture);
	glBindTexture(GL_TEXTURE_2D, s_vramRawTexture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R16UI, 1024, 512, 0, GL_RED_INTEGER, GL_UNSIGNED_SHORT, NULL);
	glBindTexture(GL_TEXTURE_2D, 0);

	s_primGLReady = 1;
	fprintf(stderr, "[CTR NativePrim] GL resources created (shader=%u)\n", s_primShader);
}

/* ---------- VRAM pixel decode (16-bit PS1 → RGBA) ---------- */

static void NativeDrawPrim_DecodeVRAM16(u16 pixel, u8 *r, u8 *g, u8 *b, u8 *a)
{
	*r = (u8)(((pixel >>  0) & 0x1F) << 3);
	*g = (u8)(((pixel >>  5) & 0x1F) << 3);
	*b = (u8)(((pixel >> 10) & 0x1F) << 3);
	*a = (pixel == 0) ? 0 : 255;
}

/* Upload entire VRAM as RGBA texture for fragment shader sampling */
static void NativeDrawPrim_UploadVRAM(void)
{
	if (!s_vramRGBA || !s_vramTexture) return;

	for (int i = 0; i < 1024 * 512; i++)
	{
		NativeDrawPrim_DecodeVRAM16(vram[i],
			&s_vramRGBA[i * 4 + 0], &s_vramRGBA[i * 4 + 1],
			&s_vramRGBA[i * 4 + 2], &s_vramRGBA[i * 4 + 3]);
	}

	glBindTexture(GL_TEXTURE_2D, s_vramTexture);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024, 512, GL_RGBA, GL_UNSIGNED_BYTE, s_vramRGBA);
	glBindTexture(GL_TEXTURE_2D, 0);

	if (s_vramRawTexture)
	{
		glBindTexture(GL_TEXTURE_2D, s_vramRawTexture);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024, 512, GL_RED_INTEGER, GL_UNSIGNED_SHORT, vram);
		glBindTexture(GL_TEXTURE_2D, 0);
	}
}

/* ---------- Emit helpers ---------- */

static float s_curTexinfo[4] = { -1, -1, -1, -1 };

static void NativeDrawPrim_EmitVert(float x, float y, float z, float u, float v,
	float r, float g, float b, float a)
{
	struct NativePrimVertex *vt;
	if (s_curSemiTrans)
	{
		if (s_semiVertCount >= SEMI_MAX_VERTS) return;
		vt = &s_semiVerts[s_semiVertCount++];
	}
	else
	{
		if (s_primVertCount >= PRIM_MAX_VERTS) return;
		vt = &s_primVerts[s_primVertCount++];
	}
	vt->pos[0] = x; vt->pos[1] = y; vt->pos[2] = z;
	vt->uv[0] = u; vt->uv[1] = v;
	vt->color[0] = r; vt->color[1] = g; vt->color[2] = b; vt->color[3] = a;
	vt->texinfo[0] = s_curTexinfo[0];
	vt->texinfo[1] = s_curTexinfo[1];
	vt->texinfo[2] = s_curTexinfo[2];
	vt->texinfo[3] = s_curTexinfo[3];
}

/* Set up texinfo and UV for a textured primitive vertex.
   UV is in texel space (raw u8 coords).
   texinfo encodes tpage base + clut location for the fragment shader.
   For 16-bit direct: UV is in VRAM pixel space (0..1 normalized).
   For 4/8-bit: UV is raw texel coords; shader does CLUT lookup per-pixel. */
static void NativeDrawPrim_SetupTexturedPrim(u16 tpage, u16 clut)
{
	int tpX = (tpage & 0xF) * 64;
	int tpY = ((tpage >> 4) & 0x1) * 256;
	int bpp = (tpage >> 7) & 3;

	int clutX = (clut & 0x3F) * 16;
	int clutY = (clut >> 6) & 0x1FF;

	/* Extract ABR (semi-transparency rate) from tpage bits 5-6 */
	if (s_curSemiTrans)
		s_curABR = (tpage >> 5) & 0x3;

	float bppOffset = 0;
	if (bpp == 1) bppOffset = 2048.0f;       /* 8-bit */
	else if (bpp == 2) bppOffset = 4096.0f;   /* 16-bit */

	s_curTexinfo[0] = (float)tpX + bppOffset;
	s_curTexinfo[1] = (float)tpY;
	s_curTexinfo[2] = (float)clutX;
	s_curTexinfo[3] = (float)clutY;
}

static void NativeDrawPrim_GetTexUV(u16 tpage, u8 texU, u8 texV,
	float *outU, float *outV)
{
	int bpp = (tpage >> 7) & 3;
	if (bpp == 2)
	{
		int tpX = (tpage & 0xF) * 64;
		int tpY = ((tpage >> 4) & 0x1) * 256;
		*outU = (float)(tpX + texU) / 1024.0f;
		*outV = (float)(tpY + texV) / 512.0f;
	}
	else
	{
		*outU = (float)texU;
		*outV = (float)texV;
	}
}

static void NativeDrawPrim_ClearTexinfo(void)
{
	s_curTexinfo[0] = -1; s_curTexinfo[1] = -1;
	s_curTexinfo[2] = -1; s_curTexinfo[3] = -1;
}

/* ---------- Primitive capture from AddPrim ---------- */

static float s_primDepthCounter = 0.0f;

void NativeDrawPrim_OnAddPrim(void *p)
{
	if (!s_primActive) {
		static int _inactWarn = 0;
		if ((_inactWarn++ % 600) == 0)
			fprintf(stderr, "[CTR NativePrim] DROPPED (inactive): %d prims lost\n", _inactWarn);
		return;
	}

	u8 code = ((u8 *)p)[7];

	/* Detect semi-transparency: ABE is bit 1 of code byte */
	s_curSemiTrans = (code & 0x02) ? 1 : 0;
	/* ABR comes from the draw environment tpage for untextured prims;
	   for textured prims it's extracted from their tpage field below */
	s_curABR = 1; /* default to additive (mode 1) — most common in effects */

	/* Depth: use a counter (primitives added later draw on top) */
	float depth = s_primDepthCounter;
	s_primDepthCounter -= 1.0f;

	u8 *data = (u8 *)p;

	switch (code & 0xFC) /* mask lower 2 bits (semi-trans, texture flags) */
	{
	case 0x20: /* POLY_F3 */
	{
		POLY_F3 *pf = (POLY_F3 *)p;
		float r = pf->r0 / 255.0f, g = pf->g0 / 255.0f, b = pf->b0 / 255.0f;
		NativeDrawPrim_EmitVert(pf->x0, pf->y0, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pf->x1, pf->y1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pf->x2, pf->y2, depth, -1, -1, r, g, b, 1);
		break;
	}
	case 0x28: /* POLY_F4 */
	{
		POLY_F4 *pf = (POLY_F4 *)p;
		float r = pf->r0 / 255.0f, g = pf->g0 / 255.0f, b = pf->b0 / 255.0f;
		NativeDrawPrim_EmitVert(pf->x0, pf->y0, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pf->x1, pf->y1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pf->x2, pf->y2, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pf->x1, pf->y1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pf->x2, pf->y2, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pf->x3, pf->y3, depth, -1, -1, r, g, b, 1);
		break;
	}
	case 0x30: /* POLY_G3 */
	{
		POLY_G3 *pg = (POLY_G3 *)p;
		NativeDrawPrim_EmitVert(pg->x0, pg->y0, depth, -1, -1, pg->r0/255.0f, pg->g0/255.0f, pg->b0/255.0f, 1);
		NativeDrawPrim_EmitVert(pg->x1, pg->y1, depth, -1, -1, pg->r1/255.0f, pg->g1/255.0f, pg->b1/255.0f, 1);
		NativeDrawPrim_EmitVert(pg->x2, pg->y2, depth, -1, -1, pg->r2/255.0f, pg->g2/255.0f, pg->b2/255.0f, 1);
		break;
	}
	case 0x38: /* POLY_G4 */
	{
		POLY_G4 *pg = (POLY_G4 *)p;
		NativeDrawPrim_EmitVert(pg->x0, pg->y0, depth, -1, -1, pg->r0/255.0f, pg->g0/255.0f, pg->b0/255.0f, 1);
		NativeDrawPrim_EmitVert(pg->x1, pg->y1, depth, -1, -1, pg->r1/255.0f, pg->g1/255.0f, pg->b1/255.0f, 1);
		NativeDrawPrim_EmitVert(pg->x2, pg->y2, depth, -1, -1, pg->r2/255.0f, pg->g2/255.0f, pg->b2/255.0f, 1);
		NativeDrawPrim_EmitVert(pg->x1, pg->y1, depth, -1, -1, pg->r1/255.0f, pg->g1/255.0f, pg->b1/255.0f, 1);
		NativeDrawPrim_EmitVert(pg->x2, pg->y2, depth, -1, -1, pg->r2/255.0f, pg->g2/255.0f, pg->b2/255.0f, 1);
		NativeDrawPrim_EmitVert(pg->x3, pg->y3, depth, -1, -1, pg->r3/255.0f, pg->g3/255.0f, pg->b3/255.0f, 1);
		break;
	}
	case 0x24: /* POLY_FT3 */
	{
		POLY_FT3 *pt = (POLY_FT3 *)p;
		float r = pt->r0/255.0f, g = pt->g0/255.0f, b = pt->b0/255.0f;
		float u0, v0, u1, v1, u2, v2;
		NativeDrawPrim_SetupTexturedPrim(pt->tpage, pt->clut);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u0, pt->v0, &u0, &v0);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u1, pt->v1, &u1, &v1);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u2, pt->v2, &u2, &v2);
		NativeDrawPrim_EmitVert(pt->x0, pt->y0, depth, u0, v0, r, g, b, 1);
		NativeDrawPrim_EmitVert(pt->x1, pt->y1, depth, u1, v1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pt->x2, pt->y2, depth, u2, v2, r, g, b, 1);
		NativeDrawPrim_ClearTexinfo();
		break;
	}
	case 0x2c: /* POLY_FT4 */
	{
		POLY_FT4 *pt = (POLY_FT4 *)p;
		float r = pt->r0/255.0f, g = pt->g0/255.0f, b = pt->b0/255.0f;
		float u0, v0, u1, v1, u2, v2, u3, v3;
		NativeDrawPrim_SetupTexturedPrim(pt->tpage, pt->clut);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u0, pt->v0, &u0, &v0);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u1, pt->v1, &u1, &v1);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u2, pt->v2, &u2, &v2);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u3, pt->v3, &u3, &v3);
		NativeDrawPrim_EmitVert(pt->x0, pt->y0, depth, u0, v0, r, g, b, 1);
		NativeDrawPrim_EmitVert(pt->x1, pt->y1, depth, u1, v1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pt->x2, pt->y2, depth, u2, v2, r, g, b, 1);
		NativeDrawPrim_EmitVert(pt->x1, pt->y1, depth, u1, v1, r, g, b, 1);
		NativeDrawPrim_EmitVert(pt->x2, pt->y2, depth, u2, v2, r, g, b, 1);
		NativeDrawPrim_EmitVert(pt->x3, pt->y3, depth, u3, v3, r, g, b, 1);
		NativeDrawPrim_ClearTexinfo();
		break;
	}
	case 0x34: /* POLY_GT3 */
	{
		POLY_GT3 *pt = (POLY_GT3 *)p;
		float u0, v0, u1, v1, u2, v2;
		NativeDrawPrim_SetupTexturedPrim(pt->tpage, pt->clut);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u0, pt->v0, &u0, &v0);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u1, pt->v1, &u1, &v1);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u2, pt->v2, &u2, &v2);
		NativeDrawPrim_EmitVert(pt->x0, pt->y0, depth, u0, v0, pt->r0/255.0f, pt->g0/255.0f, pt->b0/255.0f, 1);
		NativeDrawPrim_EmitVert(pt->x1, pt->y1, depth, u1, v1, pt->r1/255.0f, pt->g1/255.0f, pt->b1/255.0f, 1);
		NativeDrawPrim_EmitVert(pt->x2, pt->y2, depth, u2, v2, pt->r2/255.0f, pt->g2/255.0f, pt->b2/255.0f, 1);
		NativeDrawPrim_ClearTexinfo();
		break;
	}
	case 0x3c: /* POLY_GT4 */
	{
		POLY_GT4 *pt = (POLY_GT4 *)p;
		float u0, v0, u1, v1, u2, v2, u3, v3;
		NativeDrawPrim_SetupTexturedPrim(pt->tpage, pt->clut);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u0, pt->v0, &u0, &v0);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u1, pt->v1, &u1, &v1);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u2, pt->v2, &u2, &v2);
		NativeDrawPrim_GetTexUV(pt->tpage, pt->u3, pt->v3, &u3, &v3);
		NativeDrawPrim_EmitVert(pt->x0, pt->y0, depth, u0, v0, pt->r0/255.0f, pt->g0/255.0f, pt->b0/255.0f, 1);
		NativeDrawPrim_EmitVert(pt->x1, pt->y1, depth, u1, v1, pt->r1/255.0f, pt->g1/255.0f, pt->b1/255.0f, 1);
		NativeDrawPrim_EmitVert(pt->x2, pt->y2, depth, u2, v2, pt->r2/255.0f, pt->g2/255.0f, pt->b2/255.0f, 1);
		NativeDrawPrim_EmitVert(pt->x1, pt->y1, depth, u1, v1, pt->r1/255.0f, pt->g1/255.0f, pt->b1/255.0f, 1);
		NativeDrawPrim_EmitVert(pt->x2, pt->y2, depth, u2, v2, pt->r2/255.0f, pt->g2/255.0f, pt->b2/255.0f, 1);
		NativeDrawPrim_EmitVert(pt->x3, pt->y3, depth, u3, v3, pt->r3/255.0f, pt->g3/255.0f, pt->b3/255.0f, 1);
		NativeDrawPrim_ClearTexinfo();
		break;
	}
	case 0x60: /* TILE */
	{
		TILE *t = (TILE *)p;
		float r = t->r0/255.0f, g = t->g0/255.0f, b = t->b0/255.0f;
		float x0 = t->x0, y0 = t->y0, x1 = x0 + t->w, y1 = y0 + t->h;
		NativeDrawPrim_EmitVert(x0, y0, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(x1, y0, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(x0, y1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(x1, y0, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(x0, y1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(x1, y1, depth, -1, -1, r, g, b, 1);
		break;
	}
	case 0x64: /* SPRT */
	{
		SPRT *s = (SPRT *)p;
		float r = s->r0/255.0f, g = s->g0/255.0f, b = s->b0/255.0f;
		float x0 = s->x0, y0 = s->y0, x1 = x0 + s->w, y1 = y0 + s->h;
		/* SPRT has no tpage; use texinfo=-1 path (direct VRAM RGBA UV) */
		NativeDrawPrim_ClearTexinfo();
		float uvx0 = (float)s->u0 / 1024.0f, uvy0 = (float)s->v0 / 512.0f;
		float uvx1 = uvx0 + (float)s->w / 1024.0f, uvy1 = uvy0 + (float)s->h / 512.0f;
		NativeDrawPrim_EmitVert(x0, y0, depth, uvx0, uvy0, r, g, b, 1);
		NativeDrawPrim_EmitVert(x1, y0, depth, uvx1, uvy0, r, g, b, 1);
		NativeDrawPrim_EmitVert(x0, y1, depth, uvx0, uvy1, r, g, b, 1);
		NativeDrawPrim_EmitVert(x1, y0, depth, uvx1, uvy0, r, g, b, 1);
		NativeDrawPrim_EmitVert(x0, y1, depth, uvx0, uvy1, r, g, b, 1);
		NativeDrawPrim_EmitVert(x1, y1, depth, uvx1, uvy1, r, g, b, 1);
		break;
	}
	case 0x68: /* TILE_1 (1x1 pixel dot — stars/particles, alpha = brightness for glow) */
	{
		TILE_1 *t = (TILE_1 *)p;
		float r = t->r0/255.0f, g = t->g0/255.0f, b = t->b0/255.0f;
		float a = r > g ? (r > b ? r : b) : (g > b ? g : b);
		float x0 = t->x0, y0 = t->y0;
		NativeDrawPrim_EmitVert(x0, y0, depth, -1, -1, r, g, b, a);
		NativeDrawPrim_EmitVert(x0+2, y0, depth, -1, -1, r, g, b, a);
		NativeDrawPrim_EmitVert(x0, y0+2, depth, -1, -1, r, g, b, a);
		NativeDrawPrim_EmitVert(x0+2, y0, depth, -1, -1, r, g, b, a);
		NativeDrawPrim_EmitVert(x0, y0+2, depth, -1, -1, r, g, b, a);
		NativeDrawPrim_EmitVert(x0+2, y0+2, depth, -1, -1, r, g, b, a);
		break;
	}
	case 0x40: /* LINE_F2 — flat line (render as thin quad) */
	{
		LINE_F2 *l = (LINE_F2 *)p;
		float r = l->r0/255.0f, g = l->g0/255.0f, b = l->b0/255.0f;
		NativeDrawPrim_EmitVert(l->x0, l->y0, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(l->x1, l->y1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(l->x0, l->y0+1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(l->x1, l->y1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(l->x0, l->y0+1, depth, -1, -1, r, g, b, 1);
		NativeDrawPrim_EmitVert(l->x1, l->y1+1, depth, -1, -1, r, g, b, 1);
		break;
	}
	case 0x50: /* LINE_G2 — gouraud line (render as thin quad) */
	{
		LINE_G2 *l = (LINE_G2 *)p;
		float r0 = l->r0/255.0f, g0 = l->g0/255.0f, b0 = l->b0/255.0f;
		float r1 = l->r1/255.0f, g1 = l->g1/255.0f, b1 = l->b1/255.0f;
		NativeDrawPrim_EmitVert(l->x0, l->y0, depth, -1, -1, r0, g0, b0, 1);
		NativeDrawPrim_EmitVert(l->x1, l->y1, depth, -1, -1, r1, g1, b1, 1);
		NativeDrawPrim_EmitVert(l->x0, l->y0+1, depth, -1, -1, r0, g0, b0, 1);
		NativeDrawPrim_EmitVert(l->x1, l->y1, depth, -1, -1, r1, g1, b1, 1);
		NativeDrawPrim_EmitVert(l->x0, l->y0+1, depth, -1, -1, r0, g0, b0, 1);
		NativeDrawPrim_EmitVert(l->x1, l->y1+1, depth, -1, -1, r1, g1, b1, 1);
		break;
	}
	default:
		break;
	}
}

/* ---------- Public API ---------- */

void NativeDrawPrim_BeginFrame(void)
{
	NativeDrawPrim_EnsureGL();
	s_primVertCount = 0;
	s_semiVertCount = 0;
	s_primDepthCounter = 65535.0f;
	s_primActive = s_primGLReady;
}

int NativeDrawPrim_Active(void)
{
	return s_primActive;
}

/* Helper: set GL blend state for PS1 semi-transparency ABR mode */
static void NativeDrawPrim_SetBlendForABR(int abr)
{
	switch (abr)
	{
	case 0: /* 0.5*Back + 0.5*Front */
		glBlendEquation(GL_FUNC_ADD);
		glBlendColor(0.5f, 0.5f, 0.5f, 0.5f);
		glBlendFunc(GL_CONSTANT_COLOR, GL_CONSTANT_COLOR);
		break;
	case 1: /* Back + Front (additive) */
		glBlendEquation(GL_FUNC_ADD);
		glBlendFunc(GL_ONE, GL_ONE);
		break;
	case 2: /* Back - Front (subtractive) */
		glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
		glBlendFunc(GL_ONE, GL_ONE);
		break;
	case 3: /* Back + 0.25*Front */
		glBlendEquation(GL_FUNC_ADD);
		glBlendColor(0.25f, 0.25f, 0.25f, 0.25f);
		glBlendFunc(GL_CONSTANT_COLOR, GL_ONE);
		break;
	}
}

/* Internal: draw semi-transparent pass using the semi VBO */
static void NativeDrawPrim_DrawSemiPass(void)
{
	if (s_semiVertCount == 0) return;

	glBindBuffer(GL_ARRAY_BUFFER, s_primVBO);
	glBufferSubData(GL_ARRAY_BUFFER, 0, s_semiVertCount * sizeof(struct NativePrimVertex), s_semiVerts);
	glBindBuffer(GL_ARRAY_BUFFER, 0);

	glDepthMask(GL_FALSE);
	NativeDrawPrim_SetBlendForABR(1); /* default additive for now — TODO: per-prim ABR */

	glBindVertexArray(s_primVAO);
	glDrawArrays(GL_TRIANGLES, 0, s_semiVertCount);
	glBindVertexArray(0);

	glDepthMask(GL_TRUE);
	glBlendEquation(GL_FUNC_ADD);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

void NativeDrawPrim_DeferToFinal(void)
{
	if (s_primVertCount > 0)
	{
		memcpy(s_deferredVerts, s_primVerts, s_primVertCount * sizeof(struct NativePrimVertex));
		s_deferredVertCount = s_primVertCount;
		s_primVertCount = 0;
	}
	if (s_semiVertCount > 0)
	{
		memcpy(s_deferredSemiVerts, s_semiVerts, s_semiVertCount * sizeof(struct NativePrimVertex));
		s_deferredSemiVertCount = s_semiVertCount;
		s_semiVertCount = 0;
	}
}

void NativeDrawPrim_FlushEarly(void)
{
	if (!s_primActive || (s_primVertCount == 0 && s_semiVertCount == 0)) return;

	NativeDrawPrim_UploadVRAM();

	GLboolean depthWas = glIsEnabled(GL_DEPTH_TEST);
	GLboolean blendWas = glIsEnabled(GL_BLEND);
	GLint prevProg;
	glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);

	glDisable(GL_DEPTH_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_CULL_FACE);

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	extern SDL_Rect NativeRenderer_GetPresentViewport(void);
	SDL_Rect pv = NativeRenderer_GetPresentViewport();
	glViewport(pv.x, pv.y, pv.w, pv.h);

	glUseProgram(s_primShader);
	float viewport[4] = { 0.0f, 0.0f, 512.0f, 216.0f };
	glUniform4fv(s_primViewportLoc, 1, viewport);
	glUniform1i(s_primTexLoc, 0);
	glUniform1i(s_primRawTexLoc, 1);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, s_vramTexture);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, s_vramRawTexture);
	glActiveTexture(GL_TEXTURE0);

	/* Pass 1: opaque prims */
	if (s_primVertCount > 0)
	{
		glBindBuffer(GL_ARRAY_BUFFER, s_primVBO);
		glBufferSubData(GL_ARRAY_BUFFER, 0, s_primVertCount * sizeof(struct NativePrimVertex), s_primVerts);
		glBindBuffer(GL_ARRAY_BUFFER, 0);

		glBindVertexArray(s_primVAO);
		glDrawArrays(GL_TRIANGLES, 0, s_primVertCount);
		glBindVertexArray(0);
	}

	/* Pass 2: semi-transparent prims (additive) */
	NativeDrawPrim_DrawSemiPass();

	glUseProgram(prevProg);
	if (depthWas) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
	if (!blendWas) glDisable(GL_BLEND);

	s_primVertCount = 0;
	s_semiVertCount = 0;
	s_primDepthCounter = 65535.0f;
}

void NativeDrawPrim_Flush(int viewX, int viewY, int viewW, int viewH)
{
	int totalOpaque = s_primVertCount + s_deferredVertCount;
	int totalSemi = s_semiVertCount + s_deferredSemiVertCount;

	if (!s_primActive || (totalOpaque == 0 && totalSemi == 0)) {
		s_primActive = 0;
		s_deferredVertCount = 0;
		s_deferredSemiVertCount = 0;
		return;
	}

	NativeDrawPrim_UploadVRAM();

	GLboolean depthWas = glIsEnabled(GL_DEPTH_TEST);
	GLboolean blendWas = glIsEnabled(GL_BLEND);
	GLint prevProg;
	glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);

	glDisable(GL_DEPTH_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_CULL_FACE);

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	extern SDL_Rect NativeRenderer_GetPresentViewport(void);
	SDL_Rect pv = NativeRenderer_GetPresentViewport();
	glViewport(pv.x, pv.y, pv.w, pv.h);

	glUseProgram(s_primShader);
	float viewport[4] = { (float)viewX, (float)viewY, (float)viewW, (float)viewH };
	glUniform4fv(s_primViewportLoc, 1, viewport);
	glUniform1i(s_primTexLoc, 0);
	glUniform1i(s_primRawTexLoc, 1);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, s_vramTexture);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, s_vramRawTexture);
	glActiveTexture(GL_TEXTURE0);

	/* Pass 1: opaque prims from current frame */
	if (s_primVertCount > 0)
	{
		glBindBuffer(GL_ARRAY_BUFFER, s_primVBO);
		glBufferSubData(GL_ARRAY_BUFFER, 0, s_primVertCount * sizeof(struct NativePrimVertex), s_primVerts);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glBindVertexArray(s_primVAO);
		glDrawArrays(GL_TRIANGLES, 0, s_primVertCount);
		glBindVertexArray(0);
	}

	/* Pass 2: semi-transparent from current frame */
	NativeDrawPrim_DrawSemiPass();

	/* Pass 3: deferred UI prims (menu/HUD) — drawn ON TOP of everything */
	if (s_deferredVertCount > 0)
	{
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glBindBuffer(GL_ARRAY_BUFFER, s_primVBO);
		glBufferSubData(GL_ARRAY_BUFFER, 0, s_deferredVertCount * sizeof(struct NativePrimVertex), s_deferredVerts);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glBindVertexArray(s_primVAO);
		glDrawArrays(GL_TRIANGLES, 0, s_deferredVertCount);
		glBindVertexArray(0);
	}
	if (s_deferredSemiVertCount > 0)
	{
		glBlendFunc(GL_ONE, GL_ONE);
		glBindBuffer(GL_ARRAY_BUFFER, s_primVBO);
		glBufferSubData(GL_ARRAY_BUFFER, 0, s_deferredSemiVertCount * sizeof(struct NativePrimVertex), s_deferredSemiVerts);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glBindVertexArray(s_primVAO);
		glDrawArrays(GL_TRIANGLES, 0, s_deferredSemiVertCount);
		glBindVertexArray(0);
	}

	glUseProgram(prevProg);
	if (depthWas) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
	if (!blendWas) glDisable(GL_BLEND);

	s_primActive = 0;
	s_deferredVertCount = 0;
	s_deferredSemiVertCount = 0;
}

unsigned int NativeDrawPrim_GetVramTexture(void) { return s_vramTexture; }
unsigned int NativeDrawPrim_GetVramRawTexture(void) { return s_vramRawTexture; }
void NativeDrawPrim_UploadVRAMForInstances(void) { NativeDrawPrim_EnsureGL(); NativeDrawPrim_UploadVRAM(); }

void NativeDrawPrim_Init(void) { }

void NativeDrawPrim_Shutdown(void)
{
	if (s_primShader) { glDeleteProgram(s_primShader); s_primShader = 0; }
	if (s_primVAO) { glDeleteVertexArrays(1, &s_primVAO); s_primVAO = 0; }
	if (s_primVBO) { glDeleteBuffers(1, &s_primVBO); s_primVBO = 0; }
	if (s_vramTexture) { glDeleteTextures(1, &s_vramTexture); s_vramTexture = 0; }
	if (s_vramRawTexture) { glDeleteTextures(1, &s_vramRawTexture); s_vramRawTexture = 0; }
	free(s_primVerts); s_primVerts = NULL;
	free(s_semiVerts); s_semiVerts = NULL;
	free(s_deferredVerts); s_deferredVerts = NULL;
	free(s_deferredSemiVerts); s_deferredSemiVerts = NULL;
	free(s_vramRGBA); s_vramRGBA = NULL;
	s_primGLReady = 0;
}

#endif /* CTR_NATIVE */
