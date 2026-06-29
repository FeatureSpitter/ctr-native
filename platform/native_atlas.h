#ifndef NATIVE_ATLAS_H
#define NATIVE_ATLAS_H

#define NATIVE_ATLAS_MAX_SIZE 4096
#define NATIVE_ATLAS_MAX_ENTRIES 4096
#define NATIVE_ATLAS_PADDING 1

struct AtlasEntry
{
	float u0, v0;
	float u1, v1;
	float u2, v2;
	float u3, v3;
	int valid;
};

struct NativeAtlas
{
	unsigned int glTexture;
	int width;
	int height;
	int numEntries;
	struct AtlasEntry entries[NATIVE_ATLAS_MAX_ENTRIES];
};

/* Functions declared in native_atlas.c (unity build — no forward decl of mesh_info needed) */

#endif
