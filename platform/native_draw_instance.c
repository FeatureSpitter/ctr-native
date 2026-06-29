#ifdef CTR_NATIVE

/*
 * Native Instance Renderer (Phase 2)
 *
 * Renders all 3D model instances (karts, crates, characters, items) directly
 * in OpenGL by parsing the model command list, decompressing animation frames,
 * and building a dynamic VBO each frame.
 *
 * Data flow:
 *   Instance.model → ModelHeader (LOD) → command list + frame vertices
 *   → triangle list → apply instance matrix → world-space VBO → camera MVP → clip
 */

#include <string.h>
#include <stdlib.h>

/* ---------- Model atlas (decoded from VRAM, separate from level atlas) ---------- */

static struct NativeAtlas s_modelAtlas;
static int s_modelAtlasBuilt = 0;

/* ---------- Dynamic vertex buffer for all instances in one frame ---------- */

#define INST_MAX_VERTS (64 * 1024)

struct NativeInstVertex
{
	float pos[3];
	float uv[2];
	float color[4];
	float texinfo[4]; /* tpageBaseX(+bpp), tpageBaseY, clutBaseX, clutBaseY; all -1 = no VRAM fallback */
};

static unsigned int s_instVAO = 0;
static unsigned int s_instVBO = 0;
static struct NativeInstVertex *s_instVerts = NULL;
static int s_instVertCount = 0;

#define INST_SEMI_MAX_VERTS (16 * 1024)
static struct NativeInstVertex *s_instSemiVerts = NULL;
static int s_instSemiVertCount = 0;

/* ---------- Shader (same format as level) ---------- */

static unsigned int s_instShaderProgram = 0;
static int s_instShaderMvpLoc = -1;
static int s_instShaderTexLoc = -1;
static int s_instShaderVramLoc = -1;
static int s_instShaderVramRawLoc = -1;

/* Screen-space shader: vertices are PS1 screen coords from GTE projection.
   u_screenSize = (pb->rect.w, pb->rect.h) — the PS1 viewport dimensions.
   a_position.xy = screen XY, a_position.z = depth (0..65535, smaller=closer). */
static const char *s_instVertSrc =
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

static const char *s_instFragSrc =
	"#version 140\n"
	"uniform sampler2D u_atlas;\n"
	"uniform sampler2D u_vram;\n"
	"uniform usampler2D u_vramRaw;\n"
	"in vec2 v_uv;\n"
	"in vec4 v_color;\n"
	"flat in vec4 v_texinfo;\n"
	"out vec4 fragColor;\n"
	"void main() {\n"
	"    vec4 col = clamp(v_color, 0.0, 1.0);\n"
	"    if (v_uv.x < 0.0) {\n"
	"        fragColor = col;\n"
	"        return;\n"
	"    }\n"
	"    float tpBaseX = v_texinfo.x;\n"
	"    if (tpBaseX >= 0.0) {\n"
	"        int bpp = 0;\n"
	"        float realTpX = tpBaseX;\n"
	"        if (tpBaseX >= 4096.0) { bpp = 2; realTpX -= 4096.0; }\n"
	"        else if (tpBaseX >= 2048.0) { bpp = 1; realTpX -= 2048.0; }\n"
	"        float tpBaseY = v_texinfo.y;\n"
	"        float pixX = v_uv.x * 1024.0;\n"
	"        float pixY = v_uv.y * 512.0;\n"
	"        if (bpp == 0) {\n"
	"            int rawX = int(realTpX) + int(pixX) / 4;\n"
	"            int rawY = int(tpBaseY) + int(pixY);\n"
	"            uint raw = texelFetch(u_vramRaw, ivec2(rawX, rawY), 0).r;\n"
	"            int nibble = int(pixX) & 3;\n"
	"            uint idx = (raw >> (nibble * 4)) & 0xFu;\n"
	"            int clutX = int(v_texinfo.z) + int(idx);\n"
	"            int clutY = int(v_texinfo.w);\n"
	"            vec4 tex = texelFetch(u_vram, ivec2(clutX, clutY), 0);\n"
	"            if (tex.a < 0.01) discard;\n"
	"            fragColor = tex * col;\n"
	"        } else if (bpp == 1) {\n"
	"            int rawX = int(realTpX) + int(pixX) / 2;\n"
	"            int rawY = int(tpBaseY) + int(pixY);\n"
	"            uint raw = texelFetch(u_vramRaw, ivec2(rawX, rawY), 0).r;\n"
	"            int hf = int(pixX) & 1;\n"
	"            uint idx = (raw >> (hf * 8)) & 0xFFu;\n"
	"            int clutX = int(v_texinfo.z) + int(idx);\n"
	"            int clutY = int(v_texinfo.w);\n"
	"            vec4 tex = texelFetch(u_vram, ivec2(clutX, clutY), 0);\n"
	"            if (tex.a < 0.01) discard;\n"
	"            fragColor = tex * col;\n"
	"        } else {\n"
	"            vec4 tex = texelFetch(u_vram, ivec2(int(realTpX) + int(pixX), int(tpBaseY) + int(pixY)), 0);\n"
	"            if (tex.a < 0.01) discard;\n"
	"            fragColor = tex * col;\n"
	"        }\n"
	"        return;\n"
	"    }\n"
	"    vec4 tex = texture(u_atlas, v_uv);\n"
	"    if (tex.a < 0.01) discard;\n"
	"    fragColor = tex * col;\n"
	"}\n";

/* ---------- Atlas key for model textures (same struct as level atlas uses) ---------- */

struct ModelAtlasTexKey
{
	u16 tpage;
	u16 clut;
	u8 u0, v0, u1, v1, u2, v2, u3, v3;
};

static struct ModelAtlasTexKey s_modelAtlasKeys[NATIVE_ATLAS_MAX_ENTRIES];
static int s_modelAtlasKeyCount = 0;

static int NativeDrawInstance_AtlasKeyEqual(const struct ModelAtlasTexKey *a, const struct ModelAtlasTexKey *b)
{
	return memcmp(a, b, sizeof(struct ModelAtlasTexKey)) == 0;
}

static int NativeDrawInstance_FindAtlasEntry(const struct TextureLayout *tex)
{
	if (!tex) return -1;

	struct ModelAtlasTexKey key;
	key.tpage = tex->tpage;
	key.clut = tex->clut;
	key.u0 = tex->u0; key.v0 = tex->v0;
	key.u1 = tex->u1; key.v1 = tex->v1;
	key.u2 = tex->u2; key.v2 = tex->v2;
	key.u3 = tex->u3; key.v3 = tex->v3;

	for (int i = 0; i < s_modelAtlasKeyCount; i++)
	{
		if (NativeDrawInstance_AtlasKeyEqual(&s_modelAtlasKeys[i], &key))
			return i;
	}
	return -1;
}

/* ---------- Build model atlas from all models known to the game ---------- */

static void NativeDrawInstance_BuildModelAtlas(void)
{
	struct GameTracker *gGT = sdata->gGT;
	if (!gGT) return;

	memset(&s_modelAtlas, 0, sizeof(s_modelAtlas));
	s_modelAtlasKeyCount = 0;

	s_modelAtlas.width = NATIVE_ATLAS_MAX_SIZE;
	s_modelAtlas.height = NATIVE_ATLAS_MAX_SIZE;

	struct AtlasPacker packer;
	memset(&packer, 0, sizeof(packer));
	packer.atlasW = s_modelAtlas.width;
	packer.atlasH = s_modelAtlas.height;
	packer.pixels = (u8 *)calloc(s_modelAtlas.width * s_modelAtlas.height * 4, 1);
	if (!packer.pixels) return;

	u8 *tmpPixels = (u8 *)malloc(256 * 256 * 4);
	if (!tmpPixels) { free(packer.pixels); return; }

	int numEntries = 0;

	/* Walk all models in the game's model pointer table */
	struct Model **modelPtrs = gGT->modelPtr;
	int numModels = 0xe3;

	for (int mi = 0; mi < numModels; mi++)
	{
		struct Model *model = modelPtrs[mi];
		if (!model) continue;
		if (!model->headers || model->numHeaders <= 0) continue;

		for (int hi = 0; hi < model->numHeaders; hi++)
		{
			struct ModelHeader *mh = &model->headers[hi];
			if (!mh->ptrTexLayout) continue;

			/* Scan command list to find max texture index */
			u32 *cmdList = (u32 *)mh->ptrCommandList;
			if (!cmdList) continue;

			int maxTexIdx = 0;
			u32 *cmd = cmdList + 1;
			int cmdSafety = 0;
			while (*cmd != 0xFFFFFFFF && cmdSafety < 10000)
			{
				u32 command = *cmd++;
				if ((command >> 16) == 0) { cmdSafety++; continue; }
				int texIdx = command & 0x1FF;
				if (texIdx > maxTexIdx) maxTexIdx = texIdx;
				cmdSafety++;
			}

			for (int ti = 0; ti < maxTexIdx; ti++)
			{
				struct TextureLayout *tex = mh->ptrTexLayout[ti];
				if (!tex) continue;

				struct ModelAtlasTexKey key;
				key.tpage = tex->tpage;
				key.clut = tex->clut;
				key.u0 = tex->u0; key.v0 = tex->v0;
				key.u1 = tex->u1; key.v1 = tex->v1;
				key.u2 = tex->u2; key.v2 = tex->v2;
				key.u3 = tex->u3; key.v3 = tex->v3;

				/* Deduplicate */
				int found = 0;
				for (int e = 0; e < numEntries; e++)
				{
					if (NativeDrawInstance_AtlasKeyEqual(&s_modelAtlasKeys[e], &key))
					{
						found = 1;
						break;
					}
				}
				if (found) continue;
				if (numEntries >= NATIVE_ATLAS_MAX_ENTRIES) continue;

				int texW, texH;
				NativeAtlas_GetTextureDimensions(tex, &texW, &texH);
				if (texW <= 0 || texH <= 0 || texW > 256 || texH > 256) continue;

				int placeX, placeY;
				if (!NativeAtlas_PackerPlace(&packer, texW, texH, &placeX, &placeY))
					continue;

				NativeAtlas_DecodeTexture(tex, tmpPixels, texW, texH);
				NativeAtlas_BlitPixels(&packer, placeX, placeY, tmpPixels, texW, texH);

				/* Compute atlas UVs */
				float invW = 1.0f / (float)s_modelAtlas.width;
				float invH = 1.0f / (float)s_modelAtlas.height;

				int minU = tex->u0, minV = tex->v0;
				if (tex->u1 < minU) minU = tex->u1;
				if (tex->u2 < minU) minU = tex->u2;
				if (tex->u3 < minU) minU = tex->u3;
				if (tex->v1 < minV) minV = tex->v1;
				if (tex->v2 < minV) minV = tex->v2;
				if (tex->v3 < minV) minV = tex->v3;

				struct AtlasEntry *entry = &s_modelAtlas.entries[numEntries];
				entry->u0 = ((float)placeX + (float)(tex->u0 - minU)) * invW;
				entry->v0 = ((float)placeY + (float)(tex->v0 - minV)) * invH;
				entry->u1 = ((float)placeX + (float)(tex->u1 - minU)) * invW;
				entry->v1 = ((float)placeY + (float)(tex->v1 - minV)) * invH;
				entry->u2 = ((float)placeX + (float)(tex->u2 - minU)) * invW;
				entry->v2 = ((float)placeY + (float)(tex->v2 - minV)) * invH;
				entry->u3 = ((float)placeX + (float)(tex->u3 - minU)) * invW;
				entry->v3 = ((float)placeY + (float)(tex->v3 - minV)) * invH;
				entry->valid = 1;

				s_modelAtlasKeys[numEntries] = key;
				numEntries++;
			}
		}
	}

	s_modelAtlas.numEntries = numEntries;
	s_modelAtlasKeyCount = numEntries;

	free(tmpPixels);

	if (numEntries == 0)
	{
		free(packer.pixels);
		return;
	}

	glGenTextures(1, &s_modelAtlas.glTexture);
	glBindTexture(GL_TEXTURE_2D, s_modelAtlas.glTexture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, s_modelAtlas.width, s_modelAtlas.height, 0,
	             GL_RGBA, GL_UNSIGNED_BYTE, packer.pixels);
	glBindTexture(GL_TEXTURE_2D, 0);

	free(packer.pixels);

	s_modelAtlasBuilt = 1;
	Platform_Log("[CTR NativeInst] Model atlas built: %d textures\n", numEntries);
}

/* ---------- Vertex decode from model command list ---------- */

typedef struct
{
	u8 x, y, z;
} InstCompVertex;

typedef struct
{
	int x, y, z;
} InstDecodedVertex;

struct InstDecodeState
{
	const u8 *vertData;
	const u32 *deltaArray;
	int bitIndex;
	int vertexIndex;
	int x_alu, y_alu, z_alu;
	InstDecodedVertex stack[256];
};

static int NativeDrawInstance_SignExtend(u32 val, int bits)
{
	int shift = 32 - bits;
	return ((int)(val << shift)) >> shift;
}

static int NativeDrawInstance_GetBits(const u8 *data, int *bitIndex, int numBits)
{
	int result = 0;
	int bi = *bitIndex;

	for (int i = 0; i < numBits; i++)
	{
		int byteIdx = bi >> 3;
		int bitIdx = bi & 7;
		result |= ((data[byteIdx] >> bitIdx) & 1) << i;
		bi++;
	}

	*bitIndex = bi;
	return result;
}

static int NativeDrawInstance_ReadDelta(const u8 *data, int *bitIndex, u8 bits, int temporalBase, int *accum)
{
	int value = NativeDrawInstance_GetBits(data, bitIndex, bits + 1);
	value = NativeDrawInstance_SignExtend(value, bits + 1);

	if (bits == 7)
	{
		*accum = (int)(s8)(u8)value;
	}
	else
	{
		*accum = (int)(s8)(u8)(*accum + value + temporalBase);
	}
	return *accum;
}

static void NativeDrawInstance_DecodeVertex(struct InstDecodeState *state, int stackIndex)
{
	if (state->deltaArray)
	{
		u32 temporal = state->deltaArray[state->vertexIndex];
		u8 xBits = (temporal >> 6) & 7;
		u8 zBits = (temporal >> 3) & 7;
		u8 yBits = temporal & 7;
		int bx = NativeDrawInstance_SignExtend(temporal >> 25, 7) << 1;
		int bz = NativeDrawInstance_SignExtend(temporal >> 17, 8);
		int by = NativeDrawInstance_SignExtend(temporal >> 9, 8);

		NativeDrawInstance_ReadDelta(state->vertData, &state->bitIndex, xBits, bx, &state->x_alu);
		NativeDrawInstance_ReadDelta(state->vertData, &state->bitIndex, zBits, bz, &state->y_alu);
		NativeDrawInstance_ReadDelta(state->vertData, &state->bitIndex, yBits, by, &state->z_alu);

		/* Match RenderBucket_UncompressAnimationFrame: y/z swapped at store
		   (stack.y = yBits stream, stack.z = zBits stream) */
		state->stack[stackIndex].x = state->x_alu;
		state->stack[stackIndex].y = state->z_alu;
		state->stack[stackIndex].z = state->y_alu;
	}
	else
	{
		InstCompVertex *verts = (InstCompVertex *)state->vertData;
		state->stack[stackIndex].x = verts[state->vertexIndex].x;
		state->stack[stackIndex].y = verts[state->vertexIndex].y;
		state->stack[stackIndex].z = verts[state->vertexIndex].z;
	}
}

/* ---------- Transform model vertex to world space ---------- */

static void NativeDrawInstance_TransformVertex(
	const InstDecodedVertex *vert, const struct ModelFrame *frame,
	const struct Instance *inst, const struct ModelHeader *mh,
	float *outX, float *outY, float *outZ)
{
	/*
	 * Model vertex construction (matching the GTE input):
	 *   GTE_X = (vert.x + frame.pos.x) * 4
	 *   GTE_Y = (vert.z + frame.pos.y) * 4   (axis remap: stack.z in high 16 of packedXY)
	 *   GTE_Z = (vert.y + frame.pos.z) * 4   (axis remap: stack.y in packedZ)
	 *
	 * Then the instance matrix transforms to world:
	 *   world = inst.matrix.m * model_vertex * scale + inst.matrix.t
	 */
	float mx = (float)(vert->x + frame->pos.x) * 4.0f;
	float my = (float)(vert->z + frame->pos.y) * 4.0f;
	float mz = (float)(vert->y + frame->pos.z) * 4.0f;

	/* Apply model+instance scale: inst->scale * mh->scale, both are /4096 for 1.0 */
	float sx = ((float)inst->scale.x * (float)mh->scale.x) / (4096.0f * 4096.0f);
	float sy = ((float)inst->scale.y * (float)mh->scale.y) / (4096.0f * 4096.0f);
	float sz = ((float)inst->scale.z * (float)mh->scale.z) / (4096.0f * 4096.0f);

	float smx = mx * sx;
	float smy = my * sy;
	float smz = mz * sz;

	/* Rotation: inst->matrix.m is row-major s16/4096 */
	float r00 = (float)inst->matrix.m[0][0] / 4096.0f;
	float r01 = (float)inst->matrix.m[0][1] / 4096.0f;
	float r02 = (float)inst->matrix.m[0][2] / 4096.0f;
	float r10 = (float)inst->matrix.m[1][0] / 4096.0f;
	float r11 = (float)inst->matrix.m[1][1] / 4096.0f;
	float r12 = (float)inst->matrix.m[1][2] / 4096.0f;
	float r20 = (float)inst->matrix.m[2][0] / 4096.0f;
	float r21 = (float)inst->matrix.m[2][1] / 4096.0f;
	float r22 = (float)inst->matrix.m[2][2] / 4096.0f;

	*outX = r00 * smx + r01 * smy + r02 * smz + (float)inst->matrix.t[0];
	*outY = r10 * smx + r11 * smy + r12 * smz + (float)inst->matrix.t[1];
	*outZ = r20 * smx + r21 * smy + r22 * smz + (float)inst->matrix.t[2];
}

/* ---------- Emit one instance's triangles into the frame vertex buffer ---------- */

static float s_instCurTexinfo[4] = {-1, -1, -1, -1};

static void NativeDrawInstance_EmitTriangle(
	const float *p0, const float *p1, const float *p2,
	const float *uv0, const float *uv1, const float *uv2,
	const float *c0, const float *c1, const float *c2)
{
	if (s_instVertCount + 3 > INST_MAX_VERTS) return;

	struct NativeInstVertex *v = &s_instVerts[s_instVertCount];

	v[0].pos[0] = p0[0]; v[0].pos[1] = p0[1]; v[0].pos[2] = p0[2];
	v[0].uv[0] = uv0[0]; v[0].uv[1] = uv0[1];
	v[0].color[0] = c0[0]; v[0].color[1] = c0[1]; v[0].color[2] = c0[2]; v[0].color[3] = c0[3];
	memcpy(v[0].texinfo, s_instCurTexinfo, sizeof(s_instCurTexinfo));

	v[1].pos[0] = p1[0]; v[1].pos[1] = p1[1]; v[1].pos[2] = p1[2];
	v[1].uv[0] = uv1[0]; v[1].uv[1] = uv1[1];
	v[1].color[0] = c1[0]; v[1].color[1] = c1[1]; v[1].color[2] = c1[2]; v[1].color[3] = c1[3];
	memcpy(v[1].texinfo, s_instCurTexinfo, sizeof(s_instCurTexinfo));

	v[2].pos[0] = p2[0]; v[2].pos[1] = p2[1]; v[2].pos[2] = p2[2];
	v[2].uv[0] = uv2[0]; v[2].uv[1] = uv2[1];
	v[2].color[0] = c2[0]; v[2].color[1] = c2[1]; v[2].color[2] = c2[2]; v[2].color[3] = c2[3];
	memcpy(v[2].texinfo, s_instCurTexinfo, sizeof(s_instCurTexinfo));

	s_instVertCount += 3;
}

static void NativeDrawInstance_GetColorRGB(u32 colorWord, float *out)
{
	out[0] = (float)(colorWord & 0xFF) / 255.0f;
	out[1] = (float)((colorWord >> 8) & 0xFF) / 255.0f;
	out[2] = (float)((colorWord >> 16) & 0xFF) / 255.0f;
	out[3] = 1.0f;
}

static void NativeDrawInstance_GetTexUVs(const struct TextureLayout *tex, int corner, float *outU, float *outV)
{
	int entryIdx = NativeDrawInstance_FindAtlasEntry(tex);
	if (entryIdx < 0)
	{
		*outU = -1.0f;
		*outV = -1.0f;
		return;
	}

	struct AtlasEntry *entry = &s_modelAtlas.entries[entryIdx];
	switch (corner)
	{
	case 0: *outU = entry->u0; *outV = entry->v0; break;
	case 1: *outU = entry->u1; *outV = entry->v1; break;
	case 2: *outU = entry->u2; *outV = entry->v2; break;
	case 3: *outU = entry->u3; *outV = entry->v3; break;
	default: *outU = 0.0f; *outV = 0.0f; break;
	}
}

static void NativeDrawInstance_ProcessModel(
	const struct Instance *inst,
	const struct ModelHeader *mh,
	const struct ModelFrame *frame,
	const u32 *deltaArray)
{
	u32 *cmdList = (u32 *)mh->ptrCommandList;
	if (!cmdList) return;

	struct InstDecodeState state;
	memset(&state, 0, sizeof(state));

	if (deltaArray)
	{
		state.deltaArray = deltaArray;
		state.vertData = (const u8 *)frame + frame->vertexOffset;
	}
	else
	{
		state.deltaArray = NULL;
		state.vertData = (const u8 *)frame + frame->vertexOffset;
	}

	/* Strip state (matching DrawFunc_Normal logic) */
	float positions[4][3];
	float colors[4][4];
	float uvs[4][2];
	int stripLength = 0;
	u32 primCommand = 0;

	/* Color table */
	u32 *colorTable = (u32 *)mh->ptrColors;

	u32 *pCmd = cmdList + 1;
	int cmdSafety = 0;
	while (*pCmd != 0xFFFFFFFF && cmdSafety < 10000)
	{
		u32 command = *pCmd++;
		cmdSafety++;
		u8 flags = (command >> 24) & 0xFF;
		u8 stackIndex = (command >> 16) & 0xFF;

		/* Color-only command */
		if ((command >> 16) == 0)
		{
			u32 colorOffsetA = (command >> 7) & 0x1FC;
			u32 colorOffsetB = command & 0x1FC;
			u32 colA = colorTable ? colorTable[colorOffsetA / 4] : 0x808080;
			u32 colB = colorTable ? colorTable[colorOffsetB / 4] : 0x808080;
			NativeDrawInstance_GetColorRGB(colA, colors[1]);
			NativeDrawInstance_GetColorRGB(colA, colors[2]);
			NativeDrawInstance_GetColorRGB(colB, colors[3]);
			continue;
		}

		/* Decode vertex */
		if ((flags & 4) == 0)
		{
			NativeDrawInstance_DecodeVertex(&state, stackIndex);
			state.vertexIndex++;
		}

		/* Shift strip buffers */
		memcpy(positions[0], positions[1], 3 * sizeof(float));
		memcpy(positions[1], positions[2], 3 * sizeof(float));
		memcpy(positions[2], positions[3], 3 * sizeof(float));
		memcpy(colors[0], colors[1], 4 * sizeof(float));
		memcpy(colors[1], colors[2], 4 * sizeof(float));
		memcpy(colors[2], colors[3], 4 * sizeof(float));
		memcpy(uvs[0], uvs[1], 2 * sizeof(float));
		memcpy(uvs[1], uvs[2], 2 * sizeof(float));
		memcpy(uvs[2], uvs[3], 2 * sizeof(float));

		/* Transform new vertex to world space */
		NativeDrawInstance_TransformVertex(
			&state.stack[stackIndex], frame, inst, mh,
			&positions[3][0], &positions[3][1], &positions[3][2]);

		/* Get vertex color */
		u32 colorOffset = (command >> 7) & 0x1FC;
		u32 col = colorTable ? colorTable[colorOffset / 4] : 0x808080;
		NativeDrawInstance_GetColorRGB(col, colors[3]);

		/* Get UV (corner 0 of texture; we assign tri corners below) */
		uvs[3][0] = 0.0f;
		uvs[3][1] = 0.0f;

		/* Strip management */
		int startsNewStrip = (flags & 0x80) != 0;
		if (startsNewStrip || stripLength == 0)
		{
			primCommand = command;
		}
		if (startsNewStrip)
		{
			stripLength = 0;
		}

		int reuseFirstVertex = (stripLength > 2) && ((flags & 0x40) != 0);
		if (reuseFirstVertex)
		{
			memcpy(positions[1], positions[0], 3 * sizeof(float));
			memcpy(colors[1], colors[0], 4 * sizeof(float));
			memcpy(uvs[1], uvs[0], 2 * sizeof(float));
		}

		if (stripLength < 2)
		{
			stripLength++;
			continue;
		}

		/* Emit triangle */
		u32 drawCommand = (stripLength == 2) ? primCommand : command;
		int texIdx = drawCommand & 0x1FF;
		struct TextureLayout *tex = NULL;

		if (texIdx > 0 && mh->ptrTexLayout)
		{
			tex = mh->ptrTexLayout[texIdx - 1];
		}

		/* Assign UVs from texture corners (0,1,2 for tri) */
		float triUV[3][2];
		if (tex)
		{
			NativeDrawInstance_GetTexUVs(tex, 0, &triUV[0][0], &triUV[0][1]);
			NativeDrawInstance_GetTexUVs(tex, 1, &triUV[1][0], &triUV[1][1]);
			NativeDrawInstance_GetTexUVs(tex, 2, &triUV[2][0], &triUV[2][1]);
		}
		else
		{
			triUV[0][0] = 0; triUV[0][1] = 0;
			triUV[1][0] = 0; triUV[1][1] = 0;
			triUV[2][0] = 0; triUV[2][1] = 0;
		}

		NativeDrawInstance_EmitTriangle(
			positions[1], positions[2], positions[3],
			triUV[0], triUV[1], triUV[2],
			colors[1], colors[2], colors[3]);

		stripLength++;
	}
}

/* ---------- Resolve animation frame for an instance ---------- */

static struct ModelFrame *NativeDrawInstance_GetFrame(
	const struct Instance *inst, const struct ModelHeader *mh,
	const u32 **outDeltaArray)
{
	*outDeltaArray = NULL;

	if (mh->numAnimations == 0 || !mh->ptrAnimations)
	{
		/* Static model */
		*outDeltaArray = (const u32 *)mh->unk3;
		return mh->ptrFrameData;
	}

	int animIdx = inst->animIndex;
	if (animIdx >= (int)mh->numAnimations) animIdx = 0;

	struct ModelAnim *anim = mh->ptrAnimations[animIdx];
	if (!anim) return mh->ptrFrameData;

	int numFrames = anim->numFrames & 0x7FFF;
	if (numFrames == 0) return mh->ptrFrameData;

	int frameIdx = inst->animFrame;
	if (anim->numFrames & 0x8000)
	{
		frameIdx >>= 1;
	}

	if (frameIdx < 0) frameIdx = 0;
	if (frameIdx >= numFrames) frameIdx = numFrames - 1;

	*outDeltaArray = anim->ptrDeltaArray;

	/* Frames stored after ModelAnim header */
	u8 *frameBase = (u8 *)anim + sizeof(struct ModelAnim);
	return (struct ModelFrame *)(frameBase + frameIdx * anim->frameSize);
}

/* ---------- Select LOD ---------- */

static struct ModelHeader *NativeDrawInstance_SelectLOD(const struct Instance *inst)
{
	struct Model *model = inst->model;
	if (!model || !model->headers || model->numHeaders <= 0) return NULL;

	/* Use highest LOD (closest/best quality) */
	return &model->headers[0];
}

/* ---------- Process all visible instances ---------- */

static void NativeDrawInstance_ProcessAllInstances(struct PushBuffer *pb)
{
	struct GameTracker *gGT = sdata->gGT;
	if (!gGT) return;
	(void)pb;

	/* Walk JitPool taken list (dynamic instances: karts, weapons, items) */
	struct Item *item = gGT->JitPools.instance.taken.first;
	while (item)
	{
		struct Instance *inst = (struct Instance *)item;

		if (inst->model && !(inst->flags & 0x80))
		{
			struct ModelHeader *mh = NativeDrawInstance_SelectLOD(inst);
			if (mh && mh->ptrCommandList)
			{
				const u32 *deltaArray;
				struct ModelFrame *frame = NativeDrawInstance_GetFrame(inst, mh, &deltaArray);
				if (frame)
				{
					NativeDrawInstance_ProcessModel(inst, mh, frame, deltaArray);
				}
			}
		}

		item = item->next;
	}

	/* Walk level-placed visible instances (from cameraDC[0].visInstSrc) */
	if (gGT->cameraDC[0].visInstSrc)
	{
		struct Instance **visInst = gGT->cameraDC[0].visInstSrc;
		while (*visInst)
		{
			struct Instance *inst = *visInst;

			if (inst->model && !(inst->flags & 0x80))
			{
				struct ModelHeader *mh = NativeDrawInstance_SelectLOD(inst);
				if (mh && mh->ptrCommandList)
				{
					const u32 *deltaArray;
					struct ModelFrame *frame = NativeDrawInstance_GetFrame(inst, mh, &deltaArray);
					if (frame)
					{
						NativeDrawInstance_ProcessModel(inst, mh, frame, deltaArray);
					}
				}
			}

			visInst++;
		}
	}
}

/* ---------- Public API ---------- */

static int s_instInitialized = 0;

static void NativeDrawInstance_EnsureGLResources(void)
{
	if (s_instInitialized) return;
	s_instInitialized = 1;

	unsigned int vert = NativeDrawLevel_CompileShader(GL_VERTEX_SHADER, s_instVertSrc);
	unsigned int frag = NativeDrawLevel_CompileShader(GL_FRAGMENT_SHADER, s_instFragSrc);
	if (!vert || !frag)
	{
		if (vert) glDeleteShader(vert);
		if (frag) glDeleteShader(frag);
		return;
	}

	s_instShaderProgram = NativeDrawLevel_LinkProgram(vert, frag);
	glDeleteShader(vert);
	glDeleteShader(frag);

	if (s_instShaderProgram)
	{
		s_instShaderMvpLoc = glGetUniformLocation(s_instShaderProgram, "u_viewport");
		s_instShaderTexLoc = glGetUniformLocation(s_instShaderProgram, "u_atlas");
		s_instShaderVramLoc = glGetUniformLocation(s_instShaderProgram, "u_vram");
		s_instShaderVramRawLoc = glGetUniformLocation(s_instShaderProgram, "u_vramRaw");
	}

	s_instVerts = (struct NativeInstVertex *)malloc(INST_MAX_VERTS * sizeof(struct NativeInstVertex));
	if (!s_instVerts) return;
	s_instSemiVerts = (struct NativeInstVertex *)malloc(INST_SEMI_MAX_VERTS * sizeof(struct NativeInstVertex));
	if (!s_instSemiVerts) return;

	glGenVertexArrays(1, &s_instVAO);
	glBindVertexArray(s_instVAO);

	glGenBuffers(1, &s_instVBO);
	glBindBuffer(GL_ARRAY_BUFFER, s_instVBO);
	glBufferData(GL_ARRAY_BUFFER, INST_MAX_VERTS * sizeof(struct NativeInstVertex), NULL, GL_DYNAMIC_DRAW);

	int stride = sizeof(struct NativeInstVertex);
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

	Platform_Log("[CTR NativeInst] GL resources created (shader=%u)\n", s_instShaderProgram);
}

void NativeDrawInstance_Init(void)
{
	/* Deferred — GL resources created on first render when models are ready */
}

void NativeDrawInstance_Shutdown(void)
{
	if (s_instShaderProgram) { glDeleteProgram(s_instShaderProgram); s_instShaderProgram = 0; }
	if (s_instVAO) { glDeleteVertexArrays(1, &s_instVAO); s_instVAO = 0; }
	if (s_instVBO) { glDeleteBuffers(1, &s_instVBO); s_instVBO = 0; }
	free(s_instVerts); s_instVerts = NULL;
	free(s_instSemiVerts); s_instSemiVerts = NULL;
	NativeAtlas_Destroy(&s_modelAtlas);
	s_modelAtlasBuilt = 0;
	s_modelAtlasKeyCount = 0;
	s_instInitialized = 0;
}

void NativeDrawInstance_OnLevelLoad(void)
{
	NativeDrawInstance_OnLevelUnload();
	/* Atlas will be built lazily on first render (VRAM may not be ready yet) */
}

void NativeDrawInstance_OnLevelUnload(void)
{
	NativeAtlas_Destroy(&s_modelAtlas);
	s_modelAtlasBuilt = 0;
	s_modelAtlasKeyCount = 0;
}

static int s_instDbgFrame = 0;

/*
 * Hook-based instance rendering.
 *
 * Instead of re-decoding the model command list ourselves (error-prone: the
 * format uses u8 vertices, temporal delta compression, and triangle-strip
 * winding), we let the game's own RenderBucket code decode + strip-assemble
 * each primitive correctly, then intercept at the single emit funnel
 * (RenderBucket_DispatchDrawInstPrimAtRange) and read the already-correct
 * model-space vertices from ctx->tempCoords[]. We transform them with the same
 * camera MVP the native level renderer uses, into a real z-buffer.
 *
 * Lifecycle each frame:
 *   NativeDrawInstance_BeginFrame()  — ensure atlas/GL, reset, arm hook
 *   (game runs RenderBucket_ExecuteAllInstances → hook calls EmitModelTri)
 *   NativeDrawInstance_Flush(pb)     — upload + draw with camera MVP
 */

static int s_instReady = 0;
static struct NativeCameraState s_instCamera;

int NativeDrawInstance_Active(void)
{
	return s_instReady;
}

void NativeDrawInstance_BeginFrame(void)
{
	s_instReady = 0;
	s_instVertCount = 0;
	s_instSemiVertCount = 0;

	struct GameTracker *gGT = sdata->gGT;
	if (!gGT) return;

	NativeDrawInstance_EnsureGLResources();
	if (!s_instShaderProgram || !s_instVerts || !s_instVAO) return;

	/* Build or rebuild the model atlas. VRAM textures may not be fully loaded
	   when models first appear, so rebuild periodically for the first few
	   seconds after a level loads. */
	{
		static int s_atlasRebuildCountdown = 0;
		if (!s_modelAtlasBuilt)
		{
			int hasModels = 0;
			for (int i = 0; i < 0xe3; i++)
			{
				if (gGT->modelPtr[i]) { hasModels = 1; break; }
			}
			if (hasModels)
			{
				NativeDrawInstance_BuildModelAtlas();
				s_atlasRebuildCountdown = 90;
			}
		}
		else if (s_atlasRebuildCountdown > 0)
		{
			s_atlasRebuildCountdown--;
			if (s_atlasRebuildCountdown == 0)
			{
				NativeAtlas_Destroy(&s_modelAtlas);
				s_modelAtlasBuilt = 0;
				s_modelAtlasKeyCount = 0;
				NativeDrawInstance_BuildModelAtlas();
			}
		}
	}

	s_instReady = 1;
}

/* Called by the game's RenderBucket emit funnel for each instance triangle.
 * Screen-space approach: reads GTE SXY/SZ registers (already projected by the
 * game's own gte_rtpt) for pixel-perfect positioning with real depth. */
static void NativeDrawInstance_EmitSemiTriangle(
	const float *p0, const float *p1, const float *p2,
	const float *uv0, const float *uv1, const float *uv2,
	const float *c0, const float *c1, const float *c2)
{
	if (s_instSemiVertCount + 3 > INST_SEMI_MAX_VERTS) return;

	struct NativeInstVertex *v = &s_instSemiVerts[s_instSemiVertCount];

	v[0].pos[0] = p0[0]; v[0].pos[1] = p0[1]; v[0].pos[2] = p0[2];
	v[0].uv[0] = uv0[0]; v[0].uv[1] = uv0[1];
	v[0].color[0] = c0[0]; v[0].color[1] = c0[1]; v[0].color[2] = c0[2]; v[0].color[3] = c0[3];
	memcpy(v[0].texinfo, s_instCurTexinfo, sizeof(s_instCurTexinfo));

	v[1].pos[0] = p1[0]; v[1].pos[1] = p1[1]; v[1].pos[2] = p1[2];
	v[1].uv[0] = uv1[0]; v[1].uv[1] = uv1[1];
	v[1].color[0] = c1[0]; v[1].color[1] = c1[1]; v[1].color[2] = c1[2]; v[1].color[3] = c1[3];
	memcpy(v[1].texinfo, s_instCurTexinfo, sizeof(s_instCurTexinfo));

	v[2].pos[0] = p2[0]; v[2].pos[1] = p2[1]; v[2].pos[2] = p2[2];
	v[2].uv[0] = uv2[0]; v[2].uv[1] = uv2[1];
	v[2].color[0] = c2[0]; v[2].color[1] = c2[1]; v[2].color[2] = c2[2]; v[2].color[3] = c2[3];
	memcpy(v[2].texinfo, s_instCurTexinfo, sizeof(s_instCurTexinfo));

	s_instSemiVertCount += 3;
}

void NativeDrawInstance_EmitScreenTri(
	int col0, int col1, int col2,
	struct TextureLayout *tex, int semiTrans)
{
	if (!s_instReady) return;

	u32 sxy0 = (u32)MFC2(12);
	u32 sxy1 = (u32)MFC2(13);
	u32 sxy2 = (u32)MFC2(14);
	u32 sz0 = (u32)MFC2(17);
	u32 sz1 = (u32)MFC2(18);
	u32 sz2 = (u32)MFC2(19);

	float p0[3] = { (float)(s16)(sxy0 & 0xFFFF), (float)(s16)(sxy0 >> 16), (float)sz0 };
	float p1[3] = { (float)(s16)(sxy1 & 0xFFFF), (float)(s16)(sxy1 >> 16), (float)sz1 };
	float p2[3] = { (float)(s16)(sxy2 & 0xFFFF), (float)(s16)(sxy2 >> 16), (float)sz2 };

	float c0[4], c1[4], c2[4];
	NativeDrawInstance_GetColorRGB((u32)col0, c0);
	NativeDrawInstance_GetColorRGB((u32)col1, c1);
	NativeDrawInstance_GetColorRGB((u32)col2, c2);

	float uv0[2], uv1[2], uv2[2];
	s_instCurTexinfo[0] = s_instCurTexinfo[1] = s_instCurTexinfo[2] = s_instCurTexinfo[3] = -1.0f;

	if (tex && s_modelAtlasBuilt)
	{
		NativeDrawInstance_GetTexUVs(tex, 0, &uv0[0], &uv0[1]);
		NativeDrawInstance_GetTexUVs(tex, 1, &uv1[0], &uv1[1]);
		NativeDrawInstance_GetTexUVs(tex, 2, &uv2[0], &uv2[1]);

		/* If atlas miss (sentinel -1), fall back to VRAM sampling */
		if (uv0[0] < 0.0f)
		{
			int bpp = (tex->tpage >> 7) & 3;
			int tpX = (tex->tpage & 0xF) * 64;
			int tpY = ((tex->tpage >> 4) & 1) * 256;
			int clutX = (tex->clut & 0x3F) * 16;
			int clutY = (tex->clut >> 6);

			float bppOffset = 0;
			if (bpp == 1) bppOffset = 2048.0f;
			else if (bpp == 2) bppOffset = 4096.0f;

			s_instCurTexinfo[0] = (float)tpX + bppOffset;
			s_instCurTexinfo[1] = (float)tpY;
			s_instCurTexinfo[2] = (float)clutX;
			s_instCurTexinfo[3] = (float)clutY;

			/* Compute VRAM pixel UVs for each corner */
			uv0[0] = (float)tex->u0 / 1024.0f; uv0[1] = (float)tex->v0 / 512.0f;
			uv1[0] = (float)tex->u1 / 1024.0f; uv1[1] = (float)tex->v1 / 512.0f;
			uv2[0] = (float)tex->u2 / 1024.0f; uv2[1] = (float)tex->v2 / 512.0f;
		}
	}
	else if (tex)
	{
		/* No atlas built yet — use VRAM fallback */
		int bpp = (tex->tpage >> 7) & 3;
		int tpX = (tex->tpage & 0xF) * 64;
		int tpY = ((tex->tpage >> 4) & 1) * 256;
		int clutX = (tex->clut & 0x3F) * 16;
		int clutY = (tex->clut >> 6);

		float bppOffset = 0;
		if (bpp == 1) bppOffset = 2048.0f;
		else if (bpp == 2) bppOffset = 4096.0f;

		s_instCurTexinfo[0] = (float)tpX + bppOffset;
		s_instCurTexinfo[1] = (float)tpY;
		s_instCurTexinfo[2] = (float)clutX;
		s_instCurTexinfo[3] = (float)clutY;

		uv0[0] = (float)tex->u0 / 1024.0f; uv0[1] = (float)tex->v0 / 512.0f;
		uv1[0] = (float)tex->u1 / 1024.0f; uv1[1] = (float)tex->v1 / 512.0f;
		uv2[0] = (float)tex->u2 / 1024.0f; uv2[1] = (float)tex->v2 / 512.0f;
	}
	else
	{
		uv0[0] = uv0[1] = uv1[0] = uv1[1] = uv2[0] = uv2[1] = -1.0f;
	}

	if (semiTrans)
		NativeDrawInstance_EmitSemiTriangle(p0, p1, p2, uv0, uv1, uv2, c0, c1, c2);
	else
		NativeDrawInstance_EmitTriangle(p0, p1, p2, uv0, uv1, uv2, c0, c1, c2);
}

void NativeDrawInstance_Flush(struct PushBuffer *pb)
{
	if (!s_instReady) { s_instReady = 0; return; }
	if (!pb || (s_instVertCount == 0 && s_instSemiVertCount == 0)) { s_instReady = 0; return; }

	extern void NativeDrawPrim_UploadVRAMForInstances(void);
	NativeDrawPrim_UploadVRAMForInstances();

	if ((s_instDbgFrame++ % 120) == 0)
		fprintf(stderr, "[CTR NativeInst] Flush: %d opaque + %d semi verts\n",
			s_instVertCount, s_instSemiVertCount);

	GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
	GLboolean blendWasEnabled = glIsEnabled(GL_BLEND);
	GLint prevProgram;
	glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);

	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDisable(GL_CULL_FACE);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	extern SDL_Rect NativeRenderer_GetPresentViewport(void);
	SDL_Rect pv = NativeRenderer_GetPresentViewport();
	glViewport(pv.x, pv.y, pv.w, pv.h);

	glUseProgram(s_instShaderProgram);
	float viewport[4] = {
		(float)pb->rect.x, (float)pb->rect.y,
		(float)pb->rect.w, (float)pb->rect.h
	};
	glUniform4fv(s_instShaderMvpLoc, 1, viewport);
	glUniform1i(s_instShaderTexLoc, 0);
	glUniform1i(s_instShaderVramLoc, 1);
	glUniform1i(s_instShaderVramRawLoc, 2);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, s_modelAtlas.glTexture);

	/* Bind VRAM textures for fallback (shared with prim renderer) */
	extern unsigned int NativeDrawPrim_GetVramTexture(void);
	extern unsigned int NativeDrawPrim_GetVramRawTexture(void);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, NativeDrawPrim_GetVramTexture());
	glActiveTexture(GL_TEXTURE2);
	glBindTexture(GL_TEXTURE_2D, NativeDrawPrim_GetVramRawTexture());
	glActiveTexture(GL_TEXTURE0);

	glBindVertexArray(s_instVAO);

	/* Pass 1: opaque — depth write ON, standard alpha blend */
	if (s_instVertCount > 0)
	{
		glDepthMask(GL_TRUE);
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

		glBindBuffer(GL_ARRAY_BUFFER, s_instVBO);
		glBufferSubData(GL_ARRAY_BUFFER, 0, s_instVertCount * sizeof(struct NativeInstVertex), s_instVerts);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glDrawArrays(GL_TRIANGLES, 0, s_instVertCount);
	}

	/* Pass 2: semi-transparent — depth write OFF, additive blend */
	if (s_instSemiVertCount > 0)
	{
		glDepthMask(GL_FALSE);
		glEnable(GL_BLEND);
		glBlendFunc(GL_ONE, GL_ONE);

		glBindBuffer(GL_ARRAY_BUFFER, s_instVBO);
		glBufferSubData(GL_ARRAY_BUFFER, 0, s_instSemiVertCount * sizeof(struct NativeInstVertex), s_instSemiVerts);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glDrawArrays(GL_TRIANGLES, 0, s_instSemiVertCount);
	}

	glBindVertexArray(0);
	glDepthMask(GL_FALSE);
	glUseProgram(prevProgram);
	if (!depthWasEnabled) glDisable(GL_DEPTH_TEST);
	if (!blendWasEnabled) glDisable(GL_BLEND);

	s_instReady = 0;
}

/* Legacy entry retained for the old call sites — now a no-op (hook drives it). */
void NativeDrawInstance_Render(struct PushBuffer *pb)
{
	(void)pb;
	(void)NativeDrawInstance_ProcessAllInstances;
}

#endif /* CTR_NATIVE */
