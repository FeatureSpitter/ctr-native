#ifdef CTR_NATIVE

/*
 * Native Level Renderer
 * Renders level terrain directly with OpenGL using z-buffer, bypassing the
 * PS1 OT/primitive pipeline. Uses texture atlas + static VBO/IBO.
 */

static struct NativeAtlas s_levelAtlas;
static struct NativeLevelMesh s_levelMesh;
static struct NativeCameraState s_levelCamera;
static unsigned int s_levelShaderProgram = 0;
static int s_levelShaderMvpLoc = -1;
static int s_levelShaderTexLoc = -1;
static int s_nativeRendererActive = 1;

static const char *s_nativeLevelVertSrc =
	"#version 140\n"
	"uniform mat4 u_mvp;\n"
	"in vec3 a_position;\n"
	"in vec2 a_uv;\n"
	"in vec4 a_color;\n"
	"out vec2 v_uv;\n"
	"out vec4 v_color;\n"
	"void main() {\n"
	"    gl_Position = u_mvp * vec4(a_position, 1.0);\n"
	"    v_uv = a_uv;\n"
	"    v_color = a_color;\n"
	"}\n";

static const char *s_nativeLevelFragSrc =
	"#version 140\n"
	"uniform sampler2D u_atlas;\n"
	"in vec2 v_uv;\n"
	"in vec4 v_color;\n"
	"out vec4 fragColor;\n"
	"void main() {\n"
	"    vec4 tex = texture(u_atlas, v_uv);\n"
	"    if (tex.a < 0.01) discard;\n"
	"    fragColor = tex * v_color * 2.0;\n"
	"}\n";

static unsigned int NativeDrawLevel_CompileShader(unsigned int type, const char *src)
{
	unsigned int shader = glCreateShader(type);
	glShaderSource(shader, 1, &src, NULL);
	glCompileShader(shader);

	int success;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
	if (!success)
	{
		char log[512];
		glGetShaderInfoLog(shader, sizeof(log), NULL, log);
		Platform_LogError("[CTR NativeLevel] Shader compile error: %s\n", log);
		glDeleteShader(shader);
		return 0;
	}
	return shader;
}

static unsigned int NativeDrawLevel_LinkProgram(unsigned int vert, unsigned int frag)
{
	unsigned int prog = glCreateProgram();
	glAttachShader(prog, vert);
	glAttachShader(prog, frag);

	glBindAttribLocation(prog, 0, "a_position");
	glBindAttribLocation(prog, 1, "a_uv");
	glBindAttribLocation(prog, 2, "a_color");

	glLinkProgram(prog);

	int success;
	glGetProgramiv(prog, GL_LINK_STATUS, &success);
	if (!success)
	{
		char log[512];
		glGetProgramInfoLog(prog, sizeof(log), NULL, log);
		Platform_LogError("[CTR NativeLevel] Shader link error: %s\n", log);
		glDeleteProgram(prog);
		return 0;
	}
	return prog;
}

void NativeDrawLevel_Init(void)
{
	fprintf(stderr, "[CTR NativeLevel] Init starting...\n");
	unsigned int vert = NativeDrawLevel_CompileShader(GL_VERTEX_SHADER, s_nativeLevelVertSrc);
	unsigned int frag = NativeDrawLevel_CompileShader(GL_FRAGMENT_SHADER, s_nativeLevelFragSrc);
	if (!vert || !frag)
	{
		if (vert) glDeleteShader(vert);
		if (frag) glDeleteShader(frag);
		return;
	}

	s_levelShaderProgram = NativeDrawLevel_LinkProgram(vert, frag);
	glDeleteShader(vert);
	glDeleteShader(frag);

	if (s_levelShaderProgram)
	{
		s_levelShaderMvpLoc = glGetUniformLocation(s_levelShaderProgram, "u_mvp");
		s_levelShaderTexLoc = glGetUniformLocation(s_levelShaderProgram, "u_atlas");
		Platform_Log("[CTR NativeLevel] Shader compiled OK (prog=%u)\n", s_levelShaderProgram);
	}

	memset(&s_levelAtlas, 0, sizeof(s_levelAtlas));
	memset(&s_levelMesh, 0, sizeof(s_levelMesh));
	memset(&s_levelCamera, 0, sizeof(s_levelCamera));
	s_nativeRendererActive = 0;
}

void NativeDrawLevel_Shutdown(void)
{
	NativeDrawLevel_OnLevelUnload();
	if (s_levelShaderProgram)
	{
		glDeleteProgram(s_levelShaderProgram);
		s_levelShaderProgram = 0;
	}
}

static struct mesh_info *s_pendingMeshInfo = NULL;

void NativeDrawLevel_OnLevelLoad(struct mesh_info *mi)
{
	if (!s_levelShaderProgram || !mi) return;

	Platform_Log("[CTR NativeLevel] OnLevelLoad (deferred): numQuadBlock=%d numVertex=%d\n",
	             mi->numQuadBlock, mi->numVertex);

	NativeDrawLevel_OnLevelUnload();
	s_pendingMeshInfo = mi;
}

static void NativeDrawLevel_BuildDeferred(void)
{
	struct mesh_info *mi = s_pendingMeshInfo;
	s_pendingMeshInfo = NULL;

	fprintf(stderr, "[CTR NativeLevel] BuildDeferred: mi=%p numQuadBlock=%d numVertex=%d\n",
	        (void *)mi, mi ? mi->numQuadBlock : -1, mi ? mi->numVertex : -1);

	if (!mi || mi->numQuadBlock <= 0)
	{
		fprintf(stderr, "[CTR NativeLevel] Deferred build skipped\n");
		return;
	}

	fprintf(stderr, "[CTR NativeLevel] Building atlas...\n");
	NativeAtlas_Build(&s_levelAtlas, mi);
	fprintf(stderr, "[CTR NativeLevel] Atlas result: glTexture=%u numEntries=%d\n",
	        s_levelAtlas.glTexture, s_levelAtlas.numEntries);
	if (!s_levelAtlas.glTexture)
	{
		fprintf(stderr, "[CTR NativeLevel] Atlas build failed\n");
		return;
	}

	fprintf(stderr, "[CTR NativeLevel] Building mesh...\n");
	NativeLevelMesh_Build(&s_levelMesh, mi, &s_levelAtlas);
	fprintf(stderr, "[CTR NativeLevel] Mesh result: vao=%u numIndices=%d\n",
	        s_levelMesh.vao, s_levelMesh.numIndices);
	if (!s_levelMesh.vao)
	{
		fprintf(stderr, "[CTR NativeLevel] Mesh build failed\n");
		NativeAtlas_Destroy(&s_levelAtlas);
		return;
	}

	s_nativeRendererActive = 1;
	fprintf(stderr, "[CTR NativeLevel] ACTIVE — %d blocks, %d indices\n",
	        s_levelMesh.numBlocks, s_levelMesh.numIndices);
}

void NativeDrawLevel_OnLevelUnload(void)
{
	s_nativeRendererActive = 0;
	NativeLevelMesh_Destroy(&s_levelMesh);
	NativeAtlas_Destroy(&s_levelAtlas);
}

void NativeDrawLevel_Render(struct PushBuffer *pb)
{
	if (s_pendingMeshInfo && s_pendingMeshInfo->numQuadBlock > 0)
		NativeDrawLevel_BuildDeferred();

	if (!pb) return;

	Platform_BeginScene();

	if (!s_nativeRendererActive) return;

	NativeCamera_Update(&s_levelCamera, pb);

	/* Background clear handled by Platform_BeginScene (activeDrawEnv colors) */

	/* Save GL state */
	GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
	GLboolean blendWasEnabled = glIsEnabled(GL_BLEND);
	GLint prevProgram;
	glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);

	/* Set up for 3D rendering */
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_TRUE);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glClear(GL_DEPTH_BUFFER_BIT);

	glUseProgram(s_levelShaderProgram);
	glUniformMatrix4fv(s_levelShaderMvpLoc, 1, GL_FALSE, s_levelCamera.mvpMatrix);
	glUniform1i(s_levelShaderTexLoc, 0);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, s_levelAtlas.glTexture);

	glBindVertexArray(s_levelMesh.vao);
	glDrawElements(GL_TRIANGLES, s_levelMesh.numIndices, GL_UNSIGNED_INT, 0);
	glBindVertexArray(0);


	/* Restore GL state */
	glDepthMask(GL_FALSE);
	glUseProgram(prevProgram);
	if (!depthWasEnabled) glDisable(GL_DEPTH_TEST);
	if (blendWasEnabled) glEnable(GL_BLEND);
}

int NativeDrawLevel_IsActive(void)
{
	return s_nativeRendererActive;
}

int NativeDrawLevel_HasGeometry(void)
{
	return s_nativeRendererActive && s_levelMesh.vao != 0;
}

void NativeDrawLevel_SetActive(int active)
{
	s_nativeRendererActive = active;
}

#endif /* CTR_NATIVE */
