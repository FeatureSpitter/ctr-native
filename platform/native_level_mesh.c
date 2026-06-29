#ifdef CTR_NATIVE

/*
 * Native Level Mesh Builder
 * Converts QuadBlock geometry into a static GL VBO/IBO for direct rendering.
 * Each QuadBlock has 4 sub-faces × 2 triangles = 8 triangles per block.
 */

static const int s_nativeFaceIndices[4][4] = {
	{0, 4, 5, 6},
	{4, 1, 6, 7},
	{5, 6, 2, 8},
	{6, 7, 8, 3},
};

static void NativeLevelMesh_EmitFace(struct NativeLevelVertex *verts, u32 *indices,
                                     int *vertCount, int *idxCount,
                                     const struct QuadBlock *block,
                                     const struct LevVertex *vertArray,
                                     const int *faceVtxIndices,
                                     const struct AtlasEntry *atlasEntry)
{
	int baseVert = *vertCount;

	float uvs[4][2];
	if (atlasEntry && atlasEntry->valid)
	{
		uvs[0][0] = atlasEntry->u0; uvs[0][1] = atlasEntry->v0;
		uvs[1][0] = atlasEntry->u1; uvs[1][1] = atlasEntry->v1;
		uvs[2][0] = atlasEntry->u2; uvs[2][1] = atlasEntry->v2;
		uvs[3][0] = atlasEntry->u3; uvs[3][1] = atlasEntry->v3;
	}
	else
	{
		uvs[0][0] = 0; uvs[0][1] = 0;
		uvs[1][0] = 1; uvs[1][1] = 0;
		uvs[2][0] = 0; uvs[2][1] = 1;
		uvs[3][0] = 1; uvs[3][1] = 1;
	}

	for (int i = 0; i < 4; i++)
	{
		int vi = faceVtxIndices[i];
		u16 vertIdx = block->index[vi];
		const struct LevVertex *lv = &vertArray[vertIdx];

		struct NativeLevelVertex *v = &verts[baseVert + i];
		v->pos[0] = (float)lv->pos.x;
		v->pos[1] = (float)lv->pos.y;
		v->pos[2] = (float)lv->pos.z;
		v->uv[0] = uvs[i][0];
		v->uv[1] = uvs[i][1];
		v->color[0] = (float)lv->color_hi[0] / 255.0f;
		v->color[1] = (float)lv->color_hi[1] / 255.0f;
		v->color[2] = (float)lv->color_hi[2] / 255.0f;
		v->color[3] = 1.0f;
	}

	/* Quad as 2 triangles: 0-1-2, 1-3-2 */
	int idx = *idxCount;
	indices[idx + 0] = baseVert + 0;
	indices[idx + 1] = baseVert + 1;
	indices[idx + 2] = baseVert + 2;
	indices[idx + 3] = baseVert + 1;
	indices[idx + 4] = baseVert + 3;
	indices[idx + 5] = baseVert + 2;

	*vertCount = baseVert + 4;
	*idxCount = idx + 6;
}

void NativeLevelMesh_Build(struct NativeLevelMesh *mesh, struct mesh_info *mi,
                           struct NativeAtlas *atlas)
{
	memset(mesh, 0, sizeof(*mesh));
	if (!mi || mi->numQuadBlock <= 0) return;

	int numBlocks = mi->numQuadBlock;
	int maxVerts = numBlocks * 4 * 4;  /* 4 faces × 4 verts per face */
	int maxIndices = numBlocks * 4 * 6; /* 4 faces × 6 indices (2 tris) */

	struct NativeLevelVertex *verts = (struct NativeLevelVertex *)calloc(maxVerts, sizeof(struct NativeLevelVertex));
	u32 *indices = (u32 *)calloc(maxIndices, sizeof(u32));
	if (!verts || !indices)
	{
		free(verts);
		free(indices);
		return;
	}

	struct QuadBlock *blocks = mi->ptrQuadBlockArray;
	struct LevVertex *vertArray = mi->ptrVertexArray;
	int vertCount = 0;
	int idxCount = 0;

	NativeAtlas_BeginLookup(atlas, mi);

	for (int b = 0; b < numBlocks; b++)
	{
		struct QuadBlock *block = &blocks[b];

		for (int face = 0; face < 4; face++)
		{
			struct TextureLayout *tex = NativeAtlas_GetBestLOD(block->ptr_texture_mid[face]);
			int entryIdx = NativeAtlas_FindEntry(tex);
			struct AtlasEntry *entry = (entryIdx >= 0) ? NativeAtlas_GetEntry(atlas, entryIdx) : NULL;

			NativeLevelMesh_EmitFace(verts, indices, &vertCount, &idxCount,
			                         block, vertArray, s_nativeFaceIndices[face], entry);
		}
	}

	mesh->numVertices = vertCount;
	mesh->numIndices = idxCount;
	mesh->numBlocks = numBlocks;
	mesh->indicesPerBlock = 24; /* 4 faces × 6 indices */

	/* Upload to GL */
	glGenVertexArrays(1, &mesh->vao);
	glBindVertexArray(mesh->vao);

	glGenBuffers(1, &mesh->vbo);
	glBindBuffer(GL_ARRAY_BUFFER, mesh->vbo);
	glBufferData(GL_ARRAY_BUFFER, vertCount * sizeof(struct NativeLevelVertex), verts, GL_STATIC_DRAW);

	glGenBuffers(1, &mesh->ibo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh->ibo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, idxCount * sizeof(u32), indices, GL_STATIC_DRAW);

	/* Vertex attribs: pos(3f), uv(2f), color(4f) */
	int stride = sizeof(struct NativeLevelVertex);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void *)0);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void *)(3 * sizeof(float)));
	glEnableVertexAttribArray(2);
	glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, (void *)(5 * sizeof(float)));

	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

	Platform_Log("[CTR LevelMesh] Built: %d blocks, %d verts, %d indices (%d tris)\n",
	             numBlocks, vertCount, idxCount, idxCount / 3);

	free(verts);
	free(indices);
}

void NativeLevelMesh_Destroy(struct NativeLevelMesh *mesh)
{
	if (mesh->vao) { glDeleteVertexArrays(1, &mesh->vao); mesh->vao = 0; }
	if (mesh->vbo) { glDeleteBuffers(1, &mesh->vbo); mesh->vbo = 0; }
	if (mesh->ibo) { glDeleteBuffers(1, &mesh->ibo); mesh->ibo = 0; }
	mesh->numIndices = 0;
	mesh->numVertices = 0;
}

#endif /* CTR_NATIVE */
