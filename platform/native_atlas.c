#ifdef CTR_NATIVE

#include <string.h>

extern u16 vram[];

struct AtlasTexKey
{
	u16 tpage;
	u16 clut;
	u8 u0, v0, u1, v1, u2, v2, u3, v3;
};

struct AtlasPacker
{
	int cursorX;
	int cursorY;
	int rowHeight;
	int atlasW;
	int atlasH;
	u8 *pixels;
};

static int NativeAtlas_KeyEqual(const struct AtlasTexKey *a, const struct AtlasTexKey *b)
{
	return memcmp(a, b, sizeof(struct AtlasTexKey)) == 0;
}

static u32 NativeAtlas_PSXColorToRGBA(u16 psx)
{
	if (psx == 0) return 0;

	u8 r = (u8)(((psx & 0x1F) * 255 + 15) / 31);
	u8 g = (u8)((((psx >> 5) & 0x1F) * 255 + 15) / 31);
	u8 b = (u8)((((psx >> 10) & 0x1F) * 255 + 15) / 31);
	u8 a = 255;
	return (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)a << 24);
}

static u16 NativeAtlas_ReadVRAM(int x, int y)
{
	if (x < 0 || x >= VRAM_WIDTH || y < 0 || y >= VRAM_HEIGHT) return 0;
	return vram[y * VRAM_WIDTH + x];
}

static u16 NativeAtlas_SampleCLUT(int clutX, int clutY, int index)
{
	return NativeAtlas_ReadVRAM(clutX + index, clutY);
}

static u32 NativeAtlas_DecodeTexel(int texelX, int texelY, int pageBaseX, int pageBaseY,
                                   int clutX, int clutY, int format)
{
	u16 raw;
	int vramX, vramY;

	vramY = pageBaseY + texelY;

	switch (format)
	{
	case 0: /* 4-bit */
	{
		vramX = pageBaseX + texelX / 4;
		raw = NativeAtlas_ReadVRAM(vramX, vramY);
		int nibbleIndex = texelX & 3;
		int clutIndex = (raw >> (nibbleIndex * 4)) & 0xF;
		u16 color = NativeAtlas_SampleCLUT(clutX, clutY, clutIndex);
		return NativeAtlas_PSXColorToRGBA(color);
	}
	case 1: /* 8-bit */
	{
		vramX = pageBaseX + texelX / 2;
		raw = NativeAtlas_ReadVRAM(vramX, vramY);
		int byteIndex = texelX & 1;
		int clutIndex = (raw >> (byteIndex * 8)) & 0xFF;
		u16 color = NativeAtlas_SampleCLUT(clutX, clutY, clutIndex);
		return NativeAtlas_PSXColorToRGBA(color);
	}
	case 2: /* 16-bit */
	default:
	{
		vramX = pageBaseX + texelX;
		raw = NativeAtlas_ReadVRAM(vramX, vramY);
		return NativeAtlas_PSXColorToRGBA(raw);
	}
	}
}

static void NativeAtlas_DecodeTexture(const struct TextureLayout *tex, u8 *outPixels,
                                      int outW, int outH)
{
	int tpage = tex->tpage;
	int format = (tpage >> 7) & 0x3;
	if (format == 3) format = 2;

	int pageBaseX = (tpage & 0xF) * 64;
	int pageBaseY = ((tpage >> 4) & 1) * 256;

	int clutX = (tex->clut & 0x3F) << 4;
	int clutY = tex->clut >> 6;

	int minU = tex->u0;
	int minV = tex->v0;
	if (tex->u1 < minU) minU = tex->u1;
	if (tex->u2 < minU) minU = tex->u2;
	if (tex->u3 < minU) minU = tex->u3;
	if (tex->v1 < minV) minV = tex->v1;
	if (tex->v2 < minV) minV = tex->v2;
	if (tex->v3 < minV) minV = tex->v3;

	for (int y = 0; y < outH; y++)
	{
		for (int x = 0; x < outW; x++)
		{
			u32 color = NativeAtlas_DecodeTexel(minU + x, minV + y, pageBaseX, pageBaseY,
			                                    clutX, clutY, format);
			int idx = (y * outW + x) * 4;
			outPixels[idx + 0] = (u8)(color & 0xFF);
			outPixels[idx + 1] = (u8)((color >> 8) & 0xFF);
			outPixels[idx + 2] = (u8)((color >> 16) & 0xFF);
			outPixels[idx + 3] = (u8)((color >> 24) & 0xFF);
		}
	}
}

static void NativeAtlas_GetTextureDimensions(const struct TextureLayout *tex, int *outW, int *outH)
{
	int minU = tex->u0, maxU = tex->u0;
	int minV = tex->v0, maxV = tex->v0;

	if (tex->u1 < minU) minU = tex->u1;
	if (tex->u1 > maxU) maxU = tex->u1;
	if (tex->u2 < minU) minU = tex->u2;
	if (tex->u2 > maxU) maxU = tex->u2;
	if (tex->u3 < minU) minU = tex->u3;
	if (tex->u3 > maxU) maxU = tex->u3;

	if (tex->v1 < minV) minV = tex->v1;
	if (tex->v1 > maxV) maxV = tex->v1;
	if (tex->v2 < minV) minV = tex->v2;
	if (tex->v2 > maxV) maxV = tex->v2;
	if (tex->v3 < minV) minV = tex->v3;
	if (tex->v3 > maxV) maxV = tex->v3;

	*outW = maxU - minU + 1;
	*outH = maxV - minV + 1;
}

static struct TextureLayout *NativeAtlas_ResolveTexturePtr(void *ptr)
{
	uintptr_t p = (uintptr_t)ptr;
	if (p == 0) return NULL;

	if ((p & 1) != 0)
	{
		return *(struct TextureLayout **)(p - 1);
	}
	return (struct TextureLayout *)ptr;
}

static struct TextureLayout *NativeAtlas_GetBestLOD(void *ptr)
{
	uintptr_t p = (uintptr_t)ptr;
	if (p == 0) return NULL;

	if ((p & 1) != 0)
	{
		return *(struct TextureLayout **)(p - 1);
	}

	struct IconGroup4 *group = (struct IconGroup4 *)ptr;
	return &group->near;
}

static int NativeAtlas_PackerPlace(struct AtlasPacker *packer, int w, int h,
                                   int *outX, int *outY)
{
	int padW = w + NATIVE_ATLAS_PADDING * 2;
	int padH = h + NATIVE_ATLAS_PADDING * 2;

	if (packer->cursorX + padW > packer->atlasW)
	{
		packer->cursorX = 0;
		packer->cursorY += packer->rowHeight;
		packer->rowHeight = 0;
	}

	if (packer->cursorY + padH > packer->atlasH)
	{
		return 0;
	}

	*outX = packer->cursorX + NATIVE_ATLAS_PADDING;
	*outY = packer->cursorY + NATIVE_ATLAS_PADDING;
	packer->cursorX += padW;
	if (padH > packer->rowHeight) packer->rowHeight = padH;
	return 1;
}

static void NativeAtlas_BlitPixels(struct AtlasPacker *packer, int dstX, int dstY,
                                   const u8 *src, int srcW, int srcH)
{
	for (int y = 0; y < srcH; y++)
	{
		u8 *dst = packer->pixels + ((dstY + y) * packer->atlasW + dstX) * 4;
		const u8 *row = src + y * srcW * 4;
		memcpy(dst, row, srcW * 4);
	}
}

void NativeAtlas_Build(struct NativeAtlas *atlas, struct mesh_info *mesh)
{
	memset(atlas, 0, sizeof(*atlas));

	if (!mesh || mesh->numQuadBlock <= 0)
	{
		Platform_Log("[CTR Atlas] Skipped: mesh=%p numQuadBlock=%d\n",
		             (void *)mesh, mesh ? mesh->numQuadBlock : -1);
		return;
	}

	atlas->width = NATIVE_ATLAS_MAX_SIZE;
	atlas->height = NATIVE_ATLAS_MAX_SIZE;

	struct AtlasPacker packer;
	memset(&packer, 0, sizeof(packer));
	packer.atlasW = atlas->width;
	packer.atlasH = atlas->height;
	packer.pixels = (u8 *)calloc(atlas->width * atlas->height * 4, 1);
	if (!packer.pixels) return;

	struct AtlasTexKey *keys = (struct AtlasTexKey *)calloc(NATIVE_ATLAS_MAX_ENTRIES, sizeof(struct AtlasTexKey));
	if (!keys) { free(packer.pixels); return; }

	int numEntries = 0;
	struct QuadBlock *blocks = mesh->ptrQuadBlockArray;
	int numBlocks = mesh->numQuadBlock;

	/* Temporary decode buffer (max texture 256x256) */
	u8 *tmpPixels = (u8 *)malloc(256 * 256 * 4);
	if (!tmpPixels) { free(packer.pixels); free(keys); return; }

	for (int b = 0; b < numBlocks; b++)
	{
		struct QuadBlock *block = &blocks[b];

		/* Process 4 mid-texture faces + 1 low texture = 5 per block */
		void *texPtrs[5];
		texPtrs[0] = block->ptr_texture_mid[0];
		texPtrs[1] = block->ptr_texture_mid[1];
		texPtrs[2] = block->ptr_texture_mid[2];
		texPtrs[3] = block->ptr_texture_mid[3];
		texPtrs[4] = block->ptr_texture_low;

		for (int t = 0; t < 5; t++)
		{
			struct TextureLayout *tex = NativeAtlas_GetBestLOD(texPtrs[t]);
			if (!tex) continue;

			struct AtlasTexKey key;
			key.tpage = tex->tpage;
			key.clut = tex->clut;
			key.u0 = tex->u0; key.v0 = tex->v0;
			key.u1 = tex->u1; key.v1 = tex->v1;
			key.u2 = tex->u2; key.v2 = tex->v2;
			key.u3 = tex->u3; key.v3 = tex->v3;

			/* Check for duplicate */
			int found = -1;
			for (int e = 0; e < numEntries; e++)
			{
				if (NativeAtlas_KeyEqual(&keys[e], &key))
				{
					found = e;
					break;
				}
			}
			if (found >= 0) continue;
			if (numEntries >= NATIVE_ATLAS_MAX_ENTRIES) continue;

			int texW, texH;
			NativeAtlas_GetTextureDimensions(tex, &texW, &texH);
			if (texW <= 0 || texH <= 0 || texW > 256 || texH > 256) continue;

			int placeX, placeY;
			if (!NativeAtlas_PackerPlace(&packer, texW, texH, &placeX, &placeY))
				continue;

			NativeAtlas_DecodeTexture(tex, tmpPixels, texW, texH);
			NativeAtlas_BlitPixels(&packer, placeX, placeY, tmpPixels, texW, texH);

			/* Compute atlas UVs (normalized) */
			float invW = 1.0f / (float)atlas->width;
			float invH = 1.0f / (float)atlas->height;

			int minU = tex->u0, minV = tex->v0;
			if (tex->u1 < minU) minU = tex->u1;
			if (tex->u2 < minU) minU = tex->u2;
			if (tex->u3 < minU) minU = tex->u3;
			if (tex->v1 < minV) minV = tex->v1;
			if (tex->v2 < minV) minV = tex->v2;
			if (tex->v3 < minV) minV = tex->v3;

			struct AtlasEntry *entry = &atlas->entries[numEntries];
			entry->u0 = ((float)placeX + (float)(tex->u0 - minU)) * invW;
			entry->v0 = ((float)placeY + (float)(tex->v0 - minV)) * invH;
			entry->u1 = ((float)placeX + (float)(tex->u1 - minU)) * invW;
			entry->v1 = ((float)placeY + (float)(tex->v1 - minV)) * invH;
			entry->u2 = ((float)placeX + (float)(tex->u2 - minU)) * invW;
			entry->v2 = ((float)placeY + (float)(tex->v2 - minV)) * invH;
			entry->u3 = ((float)placeX + (float)(tex->u3 - minU)) * invW;
			entry->v3 = ((float)placeY + (float)(tex->v3 - minV)) * invH;
			entry->valid = 1;

			keys[numEntries] = key;
			numEntries++;
		}
	}

	atlas->numEntries = numEntries;

	free(keys);
	free(tmpPixels);

	if (numEntries == 0)
	{
		free(packer.pixels);
		return;
	}

	/* Upload to GL */
	glGenTextures(1, &atlas->glTexture);
	glBindTexture(GL_TEXTURE_2D, atlas->glTexture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, atlas->width, atlas->height, 0,
	             GL_RGBA, GL_UNSIGNED_BYTE, packer.pixels);
	glBindTexture(GL_TEXTURE_2D, 0);

	Platform_Log("[CTR Atlas] Built: %d unique textures, %dx%d atlas, GL tex=%u\n",
	             numEntries, atlas->width, atlas->height, atlas->glTexture);

	free(packer.pixels);
}

void NativeAtlas_Destroy(struct NativeAtlas *atlas)
{
	if (atlas->glTexture)
	{
		glDeleteTextures(1, &atlas->glTexture);
		atlas->glTexture = 0;
	}
	atlas->numEntries = 0;
}

struct AtlasEntry *NativeAtlas_GetEntry(struct NativeAtlas *atlas, int index)
{
	if (index < 0 || index >= atlas->numEntries) return NULL;
	return &atlas->entries[index];
}

/*
 * Lookup: given a TextureLayout pointer from a QuadBlock, find its atlas entry index.
 * Used by the mesh builder to assign UVs.
 */
static struct AtlasTexKey s_lookupKeys[NATIVE_ATLAS_MAX_ENTRIES];
static int s_lookupCount = 0;

void NativeAtlas_BeginLookup(struct NativeAtlas *atlas, struct mesh_info *mesh)
{
	s_lookupCount = 0;
	if (!mesh || mesh->numQuadBlock <= 0) return;

	struct QuadBlock *blocks = mesh->ptrQuadBlockArray;
	int numBlocks = mesh->numQuadBlock;

	for (int b = 0; b < numBlocks && s_lookupCount < NATIVE_ATLAS_MAX_ENTRIES; b++)
	{
		struct QuadBlock *block = &blocks[b];
		void *texPtrs[5];
		texPtrs[0] = block->ptr_texture_mid[0];
		texPtrs[1] = block->ptr_texture_mid[1];
		texPtrs[2] = block->ptr_texture_mid[2];
		texPtrs[3] = block->ptr_texture_mid[3];
		texPtrs[4] = block->ptr_texture_low;

		for (int t = 0; t < 5; t++)
		{
			struct TextureLayout *tex = NativeAtlas_GetBestLOD(texPtrs[t]);
			if (!tex) continue;

			struct AtlasTexKey key;
			key.tpage = tex->tpage;
			key.clut = tex->clut;
			key.u0 = tex->u0; key.v0 = tex->v0;
			key.u1 = tex->u1; key.v1 = tex->v1;
			key.u2 = tex->u2; key.v2 = tex->v2;
			key.u3 = tex->u3; key.v3 = tex->v3;

			int found = 0;
			for (int e = 0; e < s_lookupCount; e++)
			{
				if (NativeAtlas_KeyEqual(&s_lookupKeys[e], &key))
				{
					found = 1;
					break;
				}
			}
			if (!found && s_lookupCount < NATIVE_ATLAS_MAX_ENTRIES)
			{
				s_lookupKeys[s_lookupCount++] = key;
			}
		}
	}
}

int NativeAtlas_FindEntry(const struct TextureLayout *tex)
{
	if (!tex) return -1;

	struct AtlasTexKey key;
	key.tpage = tex->tpage;
	key.clut = tex->clut;
	key.u0 = tex->u0; key.v0 = tex->v0;
	key.u1 = tex->u1; key.v1 = tex->v1;
	key.u2 = tex->u2; key.v2 = tex->v2;
	key.u3 = tex->u3; key.v3 = tex->v3;

	for (int i = 0; i < s_lookupCount; i++)
	{
		if (NativeAtlas_KeyEqual(&s_lookupKeys[i], &key))
			return i;
	}
	return -1;
}

#endif /* CTR_NATIVE */
