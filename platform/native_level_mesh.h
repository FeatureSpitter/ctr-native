#ifndef NATIVE_LEVEL_MESH_H
#define NATIVE_LEVEL_MESH_H

struct NativeLevelVertex
{
	float pos[3];
	float uv[2];
	float color[4];
};

struct NativeLevelMesh
{
	unsigned int vao;
	unsigned int vbo;
	unsigned int ibo;
	int numIndices;
	int numVertices;
	int numBlocks;
	int indicesPerBlock;
};

#endif
