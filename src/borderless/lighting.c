/*
 * Dynamic lighting (work in progress), included by dinput8.c.
 *
 * Step 1, the probe (light_probe=1 and debug=1 in em4p.ini) logs every draw
 * call of a few frames (by itself at night, or Ctrl+F9) with the GL state that matters for
 * relighting the scene (blend, depth, matrices, vertex and colour arrays, VBO,
 * shader program), so we can see where the 3D scene ends, how the glows are
 * drawn and in which space their vertices are.
 */

#include <stdio.h>
#include <string.h>
#include <math.h>

static unsigned g_pf_draws, g_pf_upload; /* frame-rate counters, logged by perf.c */
static void perf_clear(unsigned mask);

typedef void(WINAPI *gl_getf_fn)(unsigned, float *);
typedef void(WINAPI *gl_geti_fn)(unsigned, int *);
typedef void(WINAPI *gl_getp_fn)(unsigned, void **);
typedef unsigned char(WINAPI *gl_isen_fn)(unsigned);
typedef void(WINAPI *gl_clear_fn)(unsigned);
typedef void(WINAPI *gl_vp_fn)(int, int, int, int);
typedef unsigned(WINAPI *gl_handle_fn)(unsigned);
typedef PROC(WINAPI *wgl_proc_fn)(LPCSTR);

static gl_getf_fn p_glGetFloatv;
static gl_geti_fn p_glGetIntegerv;
static gl_getp_fn p_glGetPointerv;
static gl_isen_fn p_glIsEnabled;
static gl_arrays_fn p_glDrawArrays;
static gl_elements_fn p_glDrawElements;
static gl_clear_fn p_glClear;
static gl_vp_fn p_glViewport;
static gl_handle_fn p_glGetHandleARB;
static wgl_proc_fn p_wglGetProcAddress; /* not linked: opengl32 is the game's */

/* g_opt_probe: declared in dinput8.c */
static int g_probe;      /* 0 idle, 2 capturing */
static int g_probe_lines;
static int g_probe_draws, g_probe_clears;
static unsigned g_stat_clears, g_stat_masks, g_stat_draws, g_stat_tick; /* every 5 s in the log */
static unsigned g_frame_draws, g_total_draws; /* draws since the last clear, since the start */
static int g_probe_auto_done;
static float g_probe_mv[16], g_probe_pr[16];

#define PROBE_MAX_LINES 6000

static void probe_line(const char *s)
{
    if (g_probe_lines++ < PROBE_MAX_LINES)
        dbg("%s", s);
}

static void probe_matrix(const char *name, const float *m)
{
    char b[400];
    snprintf(b, sizeof(b), "  %s [%.4g %.4g %.4g %.4g | %.4g %.4g %.4g %.4g | %.4g %.4g %.4g %.4g | %.4g %.4g %.4g %.4g]",
             name, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14],
             m[15]);
    probe_line(b);
}

/*
 * Write the GLSL sources of program `prog` to em4p_glsl_<prog>.txt (next to
 * the game), once per program.
 */
typedef void(WINAPI *gl_attached_fn)(unsigned, int, int *, unsigned *);
typedef void(WINAPI *gl_source_fn)(unsigned, int, int *, char *);
typedef void(WINAPI *gl_objparam_fn)(unsigned, unsigned, int *);

static void dump_program(unsigned prog)
{
    static unsigned done[128];
    static int ndone;
    static gl_attached_fn attached;
    static gl_source_fn source;
    static gl_objparam_fn param;
    for (int i = 0; i < ndone; i++)
        if (done[i] == prog)
            return;
    if (ndone == 128)
        return;
    done[ndone++] = prog;
    if (!attached) {
        attached = (gl_attached_fn)(void *)p_wglGetProcAddress("glGetAttachedObjectsARB");
        source = (gl_source_fn)(void *)p_wglGetProcAddress("glGetShaderSourceARB");
        param = (gl_objparam_fn)(void *)p_wglGetProcAddress("glGetObjectParameterivARB");
    }
    if (!attached || !source || !param)
        return;
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH - 40);
    while (n && path[n - 1] != '\\')
        n--;
    wsprintfA(path + n, "em4p_glsl_%u.txt", prog);
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    unsigned objs[8];
    int count = 0;
    attached(prog, 8, &count, objs);
    for (int i = 0; i < count; i++) {
        int type = 0, len = 0;
        param(objs[i], 0x8B4E, &type); /* GL_OBJECT_SUBTYPE_ARB: vertex 8B31, fragment 8B30 */
        param(objs[i], 0x8B88, &len);  /* GL_OBJECT_SHADER_SOURCE_LENGTH_ARB */
        char head[96];
        int hn = wsprintfA(head, "// ---- shader %u, %s\r\n", objs[i], type == 0x8B31 ? "vertex" : "fragment");
        DWORD w;
        WriteFile(f, head, (DWORD)hn, &w, NULL);
        if (len > 0 && len < 1 << 20) {
            char *src = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)len + 1);
            if (src) {
                int got = 0;
                source(objs[i], len + 1, &got, src);
                WriteFile(f, src, (DWORD)got, &w, NULL);
                WriteFile(f, "\r\n", 2, &w, NULL);
                HeapFree(GetProcessHeap(), 0, src);
            }
        }
    }
    CloseHandle(f);
    dbg("probe: program %u, %d shaders saved", prog, count);
}

/* Log one draw call and the state it is drawn with. */
static void probe_draw(const char *fn, unsigned mode, int count, unsigned itype, const void *idx)
{
    char b[512];
    float mv[16], pr[16];
    int vbo = 0, ibo = 0, tex = 0, src = 0, dst = 0, dmask = 0, prog = 0;
    int vsz = 0, vty = 0, vst = 0, csz = 0, cty = 0, cst = 0;
    void *vp = NULL, *cp = NULL;
    p_glGetFloatv(0x0BA6, mv);
    p_glGetFloatv(0x0BA7, pr);
    p_glGetIntegerv(0x8894, &vbo);
    p_glGetIntegerv(0x8895, &ibo);
    p_glGetIntegerv(0x8069, &tex);
    p_glGetIntegerv(0x0BE1, &src);
    p_glGetIntegerv(0x0BE0, &dst);
    p_glGetIntegerv(0x0B72, &dmask);
    int blend = p_glIsEnabled(0x0BE2), dtest = p_glIsEnabled(0x0B71), light = p_glIsEnabled(0x0B50);
    int va = p_glIsEnabled(0x8074), ca = p_glIsEnabled(0x8076);
    if (va) {
        p_glGetIntegerv(0x807A, &vsz);
        p_glGetIntegerv(0x807B, &vty);
        p_glGetIntegerv(0x807C, &vst);
        p_glGetPointerv(0x808E, &vp);
    }
    if (ca) {
        p_glGetIntegerv(0x8081, &csz);
        p_glGetIntegerv(0x8082, &cty);
        p_glGetIntegerv(0x8083, &cst);
        p_glGetPointerv(0x8090, &cp);
    }
    if (!p_glGetHandleARB)
        p_glGetHandleARB = (gl_handle_fn)(void *)p_wglGetProcAddress("glGetHandleARB");
    if (p_glGetHandleARB)
        prog = (int)p_glGetHandleARB(0x8B40);
    if (prog)
        dump_program((unsigned)prog);
    g_probe_draws++;
    snprintf(b, sizeof(b),
             "#%d %s mode=%u n=%d%s blend=%d(%x,%x) depth=%d mask=%d light=%d tex=%d prog=%d vbo=%d ibo=%d "
             "vtx=%d:%d(%x)/%d@%p col=%d:%d(%x)/%d@%p",
             g_probe_draws, fn, mode, count, itype ? (itype == 0x1403 ? " u16" : " u32") : "", blend, src, dst, dtest,
             dmask, light, tex, prog, vbo, ibo, va, vsz, vty, vst, vp, ca, csz, cty, cst, cp);
    probe_line(b);
    if (memcmp(mv, g_probe_mv, sizeof(mv)) != 0) {
        memcpy(g_probe_mv, mv, sizeof(mv));
        probe_matrix("modelview", mv);
    }
    if (memcmp(pr, g_probe_pr, sizeof(pr)) != 0) {
        memcpy(g_probe_pr, pr, sizeof(pr));
        probe_matrix("projection", pr);
    }
    /* Client-side float vertices: show the first ones (and their colours). */
    if (va && !vbo && vp && vty == 0x1406 && vsz >= 3 && count > 0) {
        int stride = vst ? vst : vsz * 4, show = count < 4 ? count : 4;
        for (int i = 0; i < show; i++) {
            int k = i;
            if (idx && !ibo)
                k = itype == 0x1403 ? ((const unsigned short *)idx)[i] : (int)((const unsigned *)idx)[i];
            else if (itype)
                break; /* indices in a buffer object */
            const float *v = (const float *)((const BYTE *)vp + (size_t)k * (size_t)stride);
            char c[64] = "";
            if (ca && !vbo && cp && cty == 0x1401) {
                const BYTE *q = (const BYTE *)cp + (size_t)k * (size_t)(cst ? cst : csz);
                snprintf(c, sizeof(c), " rgba %u %u %u %u", q[0], q[1], q[2], csz > 3 ? q[3] : 255);
            }
            snprintf(b, sizeof(b), "    v%d (%.1f %.1f %.1f)%s", k, v[0], v[1], v[2], c);
            probe_line(b);
        }
    }
}

static void WINAPI probe_glDrawArrays(unsigned mode, int first, int count)
{
    g_stat_draws++;
    g_frame_draws++;
    g_total_draws++;
    if (g_probe == 2)
        probe_draw("arrays", mode, count, 0, (const void *)(INT_PTR)first);
    p_glDrawArrays(mode, first, count);
}

static void WINAPI probe_glDrawElements(unsigned mode, int count, unsigned type, const void *idx)
{
    g_stat_draws++;
    g_frame_draws++;
    g_total_draws++;
    if (g_probe == 2)
        probe_draw("elements", mode, count, type, idx);
    p_glDrawElements(mode, count, type, idx);
}

static int night_value(void)
{
    DWORD game = g_lights_game ? *(DWORD *)(DWORD_PTR)g_lights_game : 0;
    DWORD obj = game && g_lights_offset ? *(DWORD *)(DWORD_PTR)(game + g_lights_offset) : 0;
    return obj ? (int)*(unsigned *)(DWORD_PTR)(obj + 0x74) : -1;
}

static void probe_start(void)
{
    g_probe = 2;
    g_probe_lines = g_probe_draws = g_probe_clears = 0;
    memset(g_probe_mv, 0, sizeof(g_probe_mv));
    memset(g_probe_pr, 0, sizeof(g_probe_pr));
    dbg("probe: start, night value %d", night_value());
}

/*
 * The engine gets SwapBuffers at run time (vBase71), so frames are counted by
 * the clears of the colour buffer: the capture runs from one until the
 * fourth after it (a few frames, in case some clears are for off-screen
 * passes).
 */
/*
 * Capture once by itself after 500000 draws (~10 s in a map),
 * or on Ctrl+F9 (F12 is Steam's screenshot key).
 */
static int probe_trigger(void)
{
    if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_F9) & 0x8000))
        return 1;
    if (!g_probe_auto_done && g_total_draws > 500000) {
        g_probe_auto_done = 1;
        return 1;
    }
    return 0;
}

static void WINAPI probe_glClear(unsigned mask)
{
    g_stat_clears++;
    g_stat_masks |= mask;
    if (GetTickCount() - g_stat_tick >= 5000) {
        dbg("gl: %u clears (bits %x), %u draws in %u ms, night %d", g_stat_clears, g_stat_masks, g_stat_draws,
            GetTickCount() - g_stat_tick, night_value());
        g_stat_tick = GetTickCount();
        g_stat_clears = g_stat_masks = g_stat_draws = 0;
    }
    if (mask & 0x4000) {
        if (g_probe == 2 && ++g_probe_clears > 3) {
            g_probe = 0;
            dbg("probe: end, %d draws, %d lines", g_probe_draws, g_probe_lines);
        } else if (g_probe == 0 && probe_trigger()) {
            probe_start();
        }
        g_frame_draws = 0;
    }
    if (g_probe == 2) {
        char b[64];
        snprintf(b, sizeof(b), "clear %x", mask);
        probe_line(b);
    }
    p_glClear(mask);
}

static void WINAPI probe_glViewport(int x, int y, int w, int h)
{
    if (g_probe == 2) {
        char b[80];
        snprintf(b, sizeof(b), "viewport %d %d %d %d", x, y, w, h);
        probe_line(b);
    }
    p_glViewport(x, y, w, h);
}

static void probe_install(void)
{
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) {
        dbg("probe: opengl32 not loaded");
        return;
    }
#define GLP(var, type, name) var = (type)(void *)GetProcAddress(gl, name)
    GLP(p_glGetFloatv, gl_getf_fn, "glGetFloatv");
    GLP(p_glGetIntegerv, gl_geti_fn, "glGetIntegerv");
    GLP(p_glGetPointerv, gl_getp_fn, "glGetPointerv");
    GLP(p_glIsEnabled, gl_isen_fn, "glIsEnabled");
    GLP(p_glDrawArrays, gl_arrays_fn, "glDrawArrays");
    GLP(p_glDrawElements, gl_elements_fn, "glDrawElements");
    GLP(p_glClear, gl_clear_fn, "glClear");
    GLP(p_glViewport, gl_vp_fn, "glViewport");
    GLP(p_wglGetProcAddress, wgl_proc_fn, "wglGetProcAddress");
#undef GLP
    hook_import("opengl32.dll", "glDrawArrays", (void *)probe_glDrawArrays);
    hook_import("opengl32.dll", "glDrawElements", (void *)probe_glDrawElements);
    hook_import("opengl32.dll", "glClear", (void *)probe_glClear);
    hook_import("opengl32.dll", "glViewport", (void *)probe_glViewport);
    dbg("probe: ready, captures by itself in game, or Ctrl+F9");
}

/* ---------------------------------------------------------- dynamic lights */

/*
 * Step 2, the lights (dynamic_lights=1 in em4p.ini).
 *
 * The game has one real light, the sun; sirens, headlights and street lamps
 * are glows it draws at the end of the scene: 8-vertex strips from a VBO,
 * 24 bytes a vertex (position, then the colour as 4 bytes at +0x14), with
 * the owner's modelview, additively blended. Each glow drawn becomes a point
 * light: its centre (to world space through the camera, which is the
 * terrain's modelview), its colour, a radius from its size. Glows close to
 * each other are merged. The lights found in one frame light the next.
 *
 * The terrain and model fragment shaders (GLSL, compiled by vision71 through
 * vBase71's VGLGetProcAddress) are rewritten as they are created: their
 * main() becomes em4p_main(), the texture colour is kept (em4p_albedo), and
 * a new main() adds albedo * the light of up to EM4P_LIGHTS lights per pixel.
 * The pixel's view-space position comes from gl_FragCoord and the inverse
 * projection, its normal from the position's screen derivatives.
 */
#define EM4P_LIGHTS 24
#define CAP_MAX 96

typedef PROC(__cdecl *vgl_proc_fn)(const char *);
typedef void(WINAPI *gl_shsrc_fn)(unsigned, int, const char **, const int *);
typedef void(WINAPI *gl_prog_fn)(unsigned);
typedef void(WINAPI *gl_bindbuf_fn)(unsigned, unsigned);
typedef int(WINAPI *gl_uloc_fn)(unsigned, const char *);
typedef void(WINAPI *gl_u4fv_fn)(int, int, const float *);
typedef void(WINAPI *gl_u1f_fn)(int, float);
typedef void(WINAPI *gl_bufdata_fn)(unsigned, ptrdiff_t, const void *, unsigned);
typedef void(WINAPI *gl_bufsub_fn)(unsigned, ptrdiff_t, ptrdiff_t, const void *);
typedef void *(WINAPI *gl_map_fn)(unsigned, unsigned);
typedef unsigned char(WINAPI *gl_unmap_fn)(unsigned);
typedef void(WINAPI *gl_ptr_fn)(int, unsigned, int, const void *);
typedef void(WINAPI *gl_blend2_fn)(unsigned, unsigned);

static vgl_proc_fn p_VGLGetProcAddress;
static gl_shsrc_fn p_glShaderSourceARB;
static gl_prog_fn p_glLinkProgramARB, p_glUseProgramObjectARB;
static gl_bindbuf_fn p_glBindBufferARB;
static gl_uloc_fn p_glGetUniformLocationARB;
static gl_u4fv_fn p_glUniform4fvARB;
static gl_u1f_fn p_glUniform1fARB;
static gl_bufdata_fn p_glBufferDataARB;
static gl_bufsub_fn p_glBufferSubDataARB;
static gl_map_fn p_glMapBufferARB;
static gl_unmap_fn p_glUnmapBufferARB;
static gl_ptr_fn p_glVertexPointer, p_glColorPointer;
static gl_blend2_fn p_glBlendFunc2;

/* g_opt_dyn, g_opt_dyn_gain, g_opt_dyn_radius: dinput8.c; g_opt_sun below */

/* per program (ids are small): uniform locations, -1 = not ours */
#define PROG_MAX 1024
static struct {
    short lp, lc, n, vp, terrain, sun, sunc, amb, grid;
    unsigned stamp;
} g_prog[PROG_MAX];
static unsigned g_cur_prog, g_array_buf;
static int g_vtx_stride, g_col_stride;
static size_t g_vtx_off, g_col_off;
static unsigned g_blend_dst;
static int g_vp[4];

/* camera of the current pass */
static float g_cam[16], g_cam_inv[16];
static int g_cam_set;        /* this pass has seen the terrain */
static unsigned g_cam_stamp; /* bumped when the camera is read */

typedef struct {
    float p[3], r, c[3], weight;
} light_t;
static light_t g_cap[CAP_MAX], g_use[CAP_MAX]; /* world space: being found, in use */
static int g_ncap, g_nuse;
static float g_view_lp[EM4P_LIGHTS * 4], g_view_lc[EM4P_LIGHTS * 4];
static int g_nview;

/*
 * Reading a glow's vertices back from its buffer object makes the CPU wait
 * for the GPU. Instead, a copy of every small array buffer (up to 16
 * vertices: the glows) is kept as the engine fills it (BufferData,
 * BufferSubData, or Map ... Unmap).
 */
#define SHADOW_MAX_ID 16384
#define SHADOW_BYTES (16 * 24)
static BYTE *g_shadow[SHADOW_MAX_ID]; /* NULL: not small, or never filled */
static int g_shadow_size[SHADOW_MAX_ID];
static void *g_mapped; /* the array buffer mapped now */

static BYTE *shadow_of(unsigned id, int size)
{
    if (id == 0 || id >= SHADOW_MAX_ID)
        return NULL;
    if (size > SHADOW_BYTES || size <= 0) {
        g_shadow_size[id] = 0;
        return NULL;
    }
    if (!g_shadow[id])
        g_shadow[id] = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, SHADOW_BYTES);
    g_shadow_size[id] = g_shadow[id] ? size : 0;
    return g_shadow[id];
}

static void WINAPI dyn_glBufferDataARB(unsigned target, ptrdiff_t size, const void *data, unsigned usage)
{
    g_pf_upload += (unsigned)size;
    if (target == 0x8892) {
        BYTE *sh = shadow_of(g_array_buf, (int)size);
        if (sh && data)
            memcpy(sh, data, (size_t)size);
    }
    p_glBufferDataARB(target, size, data, usage);
}

static void WINAPI dyn_glBufferSubDataARB(unsigned target, ptrdiff_t off, ptrdiff_t size, const void *data)
{
    g_pf_upload += (unsigned)size;
    if (target == 0x8892 && g_array_buf < SHADOW_MAX_ID && g_shadow_size[g_array_buf] && data && off >= 0 &&
        off + size <= g_shadow_size[g_array_buf])
        memcpy(g_shadow[g_array_buf] + off, data, (size_t)size);
    p_glBufferSubDataARB(target, off, size, data);
}

static void *WINAPI dyn_glMapBufferARB(unsigned target, unsigned access)
{
    void *p = p_glMapBufferARB(target, access);
    if (target == 0x8892)
        g_mapped = p;
    return p;
}

static unsigned char WINAPI dyn_glUnmapBufferARB(unsigned target)
{
    if (target == 0x8892 && g_mapped) {
        if (g_array_buf < SHADOW_MAX_ID && g_shadow_size[g_array_buf])
            memcpy(g_shadow[g_array_buf], g_mapped, (size_t)g_shadow_size[g_array_buf]);
        g_mapped = NULL;
    }
    return p_glUnmapBufferARB(target);
}

static void mat_mul_point(const float *m, const float *v, float *o)
{
    for (int i = 0; i < 3; i++)
        o[i] = m[i] * v[0] + m[4 + i] * v[1] + m[8 + i] * v[2] + m[12 + i];
}

/* Inverse of an affine matrix (column-major, last row 0 0 0 1). */
static int mat_inv_affine(const float *m, float *o)
{
    float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], k = m[10];
    float A = e * k - f * h, B = -(d * k - f * g), C = d * h - e * g;
    float det = a * A + b * B + c * C;
    if (det > -1e-8f && det < 1e-8f)
        return 0;
    float id = 1.0f / det;
    float r[9] = {A * id, -(b * k - c * h) * id, (b * f - c * e) * id,
                  B * id, (a * k - c * g) * id,  -(a * f - c * d) * id,
                  C * id, -(a * h - b * g) * id, (a * e - b * d) * id};
    /* r is row-major: r[row*3+col] */
    for (int col = 0; col < 3; col++)
        for (int row = 0; row < 3; row++)
            o[col * 4 + row] = r[row * 3 + col];
    o[3] = o[7] = o[11] = 0;
    o[15] = 1;
    for (int row = 0; row < 3; row++)
        o[12 + row] = -(r[row * 3] * m[12] + r[row * 3 + 1] * m[13] + r[row * 3 + 2] * m[14]);
    return 1;
}

/* The lights in use, to the current camera's view space: the nearest first. */
static float g_proj[16]; /* projection of the pass, read with the camera */
static int g_opt_dyn_max = 24; /* dynamic_lights_max: lights in view at most */
static int g_dyn_off;     /* Ctrl+F8 */

/* Is the sphere (view space) at least partly inside the side planes of the view? */
static int sphere_visible(const float *v, float r)
{
    float xs = g_proj[0], ys = g_proj[5];
    if (v[2] > r)
        return 0; /* behind the camera */
    if (xs <= 0 || ys <= 0)
        return 1;
    float nx = 1.0f / sqrtf(xs * xs + 1), ny = 1.0f / sqrtf(ys * ys + 1);
    return (xs * v[0] + v[2]) * nx <= r && (-xs * v[0] + v[2]) * nx <= r && (ys * v[1] + v[2]) * ny <= r &&
           (-ys * v[1] + v[2]) * ny <= r;
}

static void lights_to_view(void)
{
    static int order[CAP_MAX];
    static float dist[CAP_MAX];
    float gain = (float)g_opt_dyn_gain / 100.0f;
    int n = 0;
    for (int i = 0; i < g_nuse && !g_dyn_off && g_opt_dyn; i++) {
        float v[3];
        mat_mul_point(g_cam, g_use[i].p, v);
        if (!sphere_visible(v, g_use[i].r)) /* lights nothing on screen */
            continue;
        dist[i] = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
        int k = n++;
        while (k > 0 && dist[order[k - 1]] > dist[i]) {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = i;
    }
    int most = g_opt_dyn_max < 1 ? 1 : g_opt_dyn_max > EM4P_LIGHTS ? EM4P_LIGHTS : g_opt_dyn_max;
    g_nview = n < most ? n : most;
    for (int j = 0; j < g_nview; j++) {
        light_t *l = &g_use[order[j]];
        mat_mul_point(g_cam, l->p, &g_view_lp[j * 4]);
        g_view_lp[j * 4 + 3] = 1.0f / (l->r * l->r); /* the shader multiplies, no division */
        for (int c = 0; c < 3; c++)
            g_view_lc[j * 4 + c] = l->c[c] * gain;
        g_view_lc[j * 4 + 3] = 0;
    }
}

/*
 * The light grid. A pixel testing every light costs about 0.2 ms per light at
 * 1080p on an Intel UHD. Instead the screen is cut into tiles; for each tile
 * the CPU lists the lights whose sphere can reach it (up to GRID_PER, the
 * nearest first) in a small texture on unit GRID_UNIT, two RGBA8 texels per
 * tile holding light index + 1 (0: none). A pixel reads its tile's two texels
 * and lights itself with those only.
 */
#define GRID_UNIT 7
#define GRID_PER 8
#define GRID_MAX_X 32
#define GRID_MAX_Y 32
typedef void(WINAPI *gl_gentex_fn)(int, unsigned *);
typedef void(WINAPI *gl_bindtex_fn)(unsigned, unsigned);
typedef void(WINAPI *gl_teximg_fn)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
typedef void(WINAPI *gl_texsub_fn)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
typedef void(WINAPI *gl_texpar_fn)(unsigned, unsigned, int);
typedef void(WINAPI *gl_active_fn)(unsigned);
typedef void(WINAPI *gl_u1i_fn)(int, int);
static gl_gentex_fn p_glGenTextures;
static gl_bindtex_fn p_glBindTexture;
static gl_teximg_fn p_glTexImage2D;
static gl_texsub_fn p_glTexSubImage2D;
static gl_texpar_fn p_glTexParameteri;
static gl_active_fn p_glActiveTextureARB;
static gl_u1i_fn p_glUniform1iARB;
static unsigned g_grid_tex;
static int g_grid_ok = 1; /* 0: could not be made, test every light */
static float g_grid_k[4];  /* 1 / tile size, 1 / texture width, 1 / texture height, grid on (1) */
static BYTE g_grid[GRID_MAX_Y][GRID_MAX_X * 2][4];

static int grid_ready(void)
{
    if (g_grid_tex)
        return 1;
    if (!g_grid_ok)
        return 0;
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    p_glGenTextures = (gl_gentex_fn)(void *)GetProcAddress(gl, "glGenTextures");
    p_glBindTexture = (gl_bindtex_fn)(void *)GetProcAddress(gl, "glBindTexture");
    p_glTexImage2D = (gl_teximg_fn)(void *)GetProcAddress(gl, "glTexImage2D");
    p_glTexSubImage2D = (gl_texsub_fn)(void *)GetProcAddress(gl, "glTexSubImage2D");
    p_glTexParameteri = (gl_texpar_fn)(void *)GetProcAddress(gl, "glTexParameteri");
    if (!p_glGetIntegerv)
        p_glGetIntegerv = (gl_geti_fn)(void *)GetProcAddress(gl, "glGetIntegerv");
    p_glActiveTextureARB = (gl_active_fn)(void *)p_VGLGetProcAddress("glActiveTextureARB");
    p_glUniform1iARB = (gl_u1i_fn)(void *)p_VGLGetProcAddress("glUniform1iARB");
    if (!p_glGenTextures || !p_glBindTexture || !p_glTexImage2D || !p_glTexSubImage2D || !p_glTexParameteri ||
        !p_glGetIntegerv || !p_glActiveTextureARB || !p_glUniform1iARB) {
        g_grid_ok = 0;
        dbg("lights: no light grid (GL functions missing), every pixel tests every light");
        return 0;
    }
    int active = 0x84C0, old = 0;
    p_glGetIntegerv(0x84E0, &active); /* GL_ACTIVE_TEXTURE */
    p_glActiveTextureARB(0x84C0 + GRID_UNIT);
    p_glGetIntegerv(0x8069, &old); /* GL_TEXTURE_BINDING_2D */
    p_glGenTextures(1, &g_grid_tex);
    p_glBindTexture(0x0DE1, g_grid_tex);
    p_glTexParameteri(0x0DE1, 0x2801, 0x2600); /* MIN_FILTER NEAREST */
    p_glTexParameteri(0x0DE1, 0x2800, 0x2600); /* MAG_FILTER NEAREST */
    p_glTexParameteri(0x0DE1, 0x2802, 0x812F); /* WRAP_S CLAMP_TO_EDGE */
    p_glTexParameteri(0x0DE1, 0x2803, 0x812F);
    p_glTexImage2D(0x0DE1, 0, 0x8058, GRID_MAX_X * 2, GRID_MAX_Y, 0, 0x1908, 0x1401, NULL); /* RGBA8 */
    if (old)
        dbg("lights: texture unit %d was in use (%d), the grid takes it", GRID_UNIT, old);
    p_glActiveTextureARB((unsigned)active);
    dbg("lights: light grid on texture unit %d", GRID_UNIT);
    return 1;
}

/* After lights_to_view: fill and upload the grid for the viewport and projection of this pass. */
static void grid_build(void)
{
    g_grid_k[3] = 0;
    if (g_nview <= 0 || !grid_ready())
        return;
    const float *P = g_proj;
    int W = g_vp[2], H = g_vp[3];
    if (W <= 0 || H <= 0 || P[0] == 0 || P[5] == 0)
        return;
    int ts = 64;
    while ((W + ts - 1) / ts > GRID_MAX_X || (H + ts - 1) / ts > GRID_MAX_Y)
        ts *= 2;
    int tx = (W + ts - 1) / ts, ty = (H + ts - 1) / ts;
    static BYTE count[GRID_MAX_Y][GRID_MAX_X];
    memset(count, 0, sizeof count);
    memset(g_grid, 0, sizeof g_grid);
    for (int j = 0; j < g_nview; j++) { /* nearest first: they win the places */
        const float *v = &g_view_lp[j * 4];
        float r = sqrtf(1.0f / v[3]), d = -v[2]; /* in front: z < 0 */
        int x0 = 0, x1 = tx - 1, y0 = 0, y1 = ty - 1;
        if (d - r > 1.0f) { /* wholly in front: the box around it seen from the nearest and farthest depth */
            float n0 = 1.0f / (d - r), f0 = 1.0f / (d + r);
            float xa = P[0] * (v[0] - r), xb = P[0] * (v[0] + r), ya = P[5] * (v[1] - r), yb = P[5] * (v[1] + r);
            float lx = (xa * n0 < xa * f0 ? xa * n0 : xa * f0) - P[8], hx = (xb * n0 > xb * f0 ? xb * n0 : xb * f0) - P[8];
            float ly = (ya * n0 < ya * f0 ? ya * n0 : ya * f0) - P[9], hy = (yb * n0 > yb * f0 ? yb * n0 : yb * f0) - P[9];
            float px0 = (lx + 1) * 0.5f * W, px1 = (hx + 1) * 0.5f * W;
            float py0 = (ly + 1) * 0.5f * H, py1 = (hy + 1) * 0.5f * H;
            if (px1 < 0 || py1 < 0 || px0 >= W || py0 >= H)
                continue;
            x0 = px0 <= 0 ? 0 : (int)px0 / ts;
            x1 = px1 >= W ? tx - 1 : (int)px1 / ts;
            y0 = py0 <= 0 ? 0 : (int)py0 / ts;
            y1 = py1 >= H ? ty - 1 : (int)py1 / ts;
        }
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                int c = count[y][x];
                if (c >= GRID_PER)
                    continue;
                g_grid[y][x * 2 + c / 4][c % 4] = (BYTE)(j + 1);
                count[y][x] = (BYTE)(c + 1);
            }
    }
    int active = 0x84C0;
    p_glGetIntegerv(0x84E0, &active);
    p_glActiveTextureARB(0x84C0 + GRID_UNIT);
    p_glBindTexture(0x0DE1, g_grid_tex);
    for (int y = 0; y < ty; y++) /* row by row: the rows of g_grid are GRID_MAX_X * 2 wide */
        p_glTexSubImage2D(0x0DE1, 0, 0, y, tx * 2, 1, 0x1908, 0x1401, g_grid[y]);
    p_glActiveTextureARB((unsigned)active);
    g_grid_k[0] = 1.0f / (float)ts;
    g_grid_k[1] = 1.0f / (float)(GRID_MAX_X * 2);
    g_grid_k[2] = 1.0f / (float)GRID_MAX_Y;
    g_grid_k[3] = 1;
}

/*
 * Natural light (dynamic_sun=N in em4p.ini, N% strength, 0 = off). The game
 * lights the scene with a gradient texture and a fixed sun direction. Here a
 * sun crosses the sky with the game's clock (hour = [day/night + 0x70] * 24):
 * it rises at 6:00, is highest at 12:00, sets at 18:00, warm near the horizon
 * and white at noon; at night a dim bluish moon does the same. Each pixel is
 * scaled by ambient + colour * max(N.L, 0), normalised so that the average
 * brightness stays the game's: only the relief and the tint change.
 */
static int g_opt_sun = 60;
static float g_sun_view[4], g_sun_col[4], g_amb_col[4];

static float smooth01(float e0, float e1, float x)
{
    float t = (x - e0) / (e1 - e0);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3 - 2 * t);
}

static void sun_update(void)
{
    g_sun_view[3] = 0;
    DWORD game = g_lights_game ? *(DWORD *)(DWORD_PTR)g_lights_game : 0;
    DWORD obj = game && g_lights_offset ? *(DWORD *)(DWORD_PTR)(game + g_lights_offset) : 0;
    if (!obj || g_opt_sun <= 0 || g_dyn_off)
        return;
    float h = *(float *)(DWORD_PTR)(obj + 0x70) * 24.0f;
    if (!(h >= 0 && h <= 24))
        return;
    int day = h >= 6 && h < 18;
    float t = day ? (h - 6) / 12 : (h >= 18 ? h - 18 : h + 6) / 12; /* 0 rising .. 1 setting */
    float a = 3.14159265f * t, el = sinf(a);
    float w[3] = {-cosf(a), 0.3f, el}; /* world: z is up */
    float len = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    float col[3], amb[3], k = smooth01(0.0f, 0.15f, el);
    if (day) {
        float noon = smooth01(0.0f, 0.5f, el);
        col[0] = 1.0f * k;
        col[1] = (0.6f + 0.37f * noon) * k;
        col[2] = (0.35f + 0.57f * noon) * k;
        amb[0] = 0.55f;
        amb[1] = 0.6f;
        amb[2] = 0.7f;
    } else {
        col[0] = 0.33f * k;
        col[1] = 0.39f * k;
        col[2] = 0.54f * k;
        amb[0] = 0.35f;
        amb[1] = 0.4f;
        amb[2] = 0.55f;
    }
    /* average N.L taken as 0.5: divide so that it maps to 1 */
    float lum = 0.3f * (amb[0] + 0.5f * col[0]) + 0.59f * (amb[1] + 0.5f * col[1]) + 0.11f * (amb[2] + 0.5f * col[2]);
    if (lum < 0.01f)
        return;
    for (int i = 0; i < 3; i++) {
        g_sun_col[i] = col[i] / lum;
        g_amb_col[i] = amb[i] / lum;
        /* to view space: rotation only */
        g_sun_view[i] = (g_cam[i] * w[0] + g_cam[4 + i] * w[1] + g_cam[8 + i] * w[2]) / len;
    }
    g_sun_view[3] = (float)g_opt_sun / 100.0f;
}

/* Before a draw with one of our programs: give it this pass's lights. */
static void upload_lights(void)
{
    unsigned p = g_cur_prog;
    if (p >= PROG_MAX || g_prog[p].n < 0 || g_prog[p].stamp == g_cam_stamp)
        return;
    g_prog[p].stamp = g_cam_stamp;
    /*
     * gl_FragCoord to view space, perspective projection P (column-major):
     *   z = -P14 / (2 fz + P10 - 1),  x = -z (fx A + B),  y = -z (fy C + D)
     *   A = 2 / (w P0), B = (P8 - 1 - 2 x0 / w) / P0, same for y with P5, P9
     */
    float w = (float)(g_vp[2] > 0 ? g_vp[2] : 1), h = (float)(g_vp[3] > 0 ? g_vp[3] : 1);
    const float *P = g_proj;
    int persp = g_cam_set && P[0] != 0 && P[5] != 0 && P[14] != 0 && fabsf(P[11] + 1.0f) < 0.01f &&
                fabsf(P[15]) < 0.01f;
    float vp[12] = {0, 0, 0, 0, 0, 0, (float)g_vp[0], (float)g_vp[1], 0, 0, 0, 0};
    if (persp) {
        vp[0] = 2.0f / (w * P[0]);
        vp[1] = (P[8] - 1.0f - 2.0f * (float)g_vp[0] / w) / P[0];
        vp[2] = 2.0f / (h * P[5]);
        vp[3] = (P[9] - 1.0f - 2.0f * (float)g_vp[1] / h) / P[5];
        vp[4] = P[14];
        vp[5] = P[10] - 1.0f;
        memcpy(&vp[8], g_grid_k, sizeof g_grid_k);
    }
    p_glUniform4fvARB(g_prog[p].vp, 3, vp);
    if (g_prog[p].grid >= 0 && p_glUniform1iARB)
        p_glUniform1iARB(g_prog[p].grid, GRID_UNIT);
    p_glUniform1fARB(g_prog[p].n, persp ? (float)g_nview : 0.0f);
    if (g_nview > 0) {
        p_glUniform4fvARB(g_prog[p].lp, g_nview, g_view_lp);
        p_glUniform4fvARB(g_prog[p].lc, g_nview, g_view_lc);
    }
    if (g_prog[p].terrain >= 0)
        p_glUniform1fARB(g_prog[p].terrain, 2.0f);
    if (g_prog[p].sun >= 0) {
        float off[4] = {0, 0, 0, 0};
        p_glUniform4fvARB(g_prog[p].sun, 1, persp ? g_sun_view : off);
        p_glUniform4fvARB(g_prog[p].sunc, 1, g_sun_col);
        p_glUniform4fvARB(g_prog[p].amb, 1, g_amb_col);
    }
}

/* A glow is being drawn: turn it into a light for the next frame. */
static void capture_glow(int first, int count)
{
    if (!g_cam_set || count < 3 || count > 16 || first < 0 || g_array_buf >= SHADOW_MAX_ID)
        return;
    size_t start = g_vtx_off + (size_t)first * 24;
    if (!g_shadow_size[g_array_buf] || start + (size_t)count * 24 > (size_t)g_shadow_size[g_array_buf])
        return;
    const BYTE *buf = g_shadow[g_array_buf] + start;
    float mv[16], c[3] = {0, 0, 0}, ctr[3] = {0, 0, 0};
    p_glGetFloatv(0x0BA6, mv);
    for (int i = 0; i < count; i++) {
        const float *v = (const float *)(buf + i * 24);
        const BYTE *col = buf + i * 24 + 0x14;
        for (int k = 0; k < 3; k++) {
            ctr[k] += v[k] / (float)count;
            if (col[k] / 255.0f > c[k])
                c[k] = col[k] / 255.0f;
        }
    }
    float peak = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : (c[1] > c[2] ? c[1] : c[2]);
    if (peak < 0.04f)
        return; /* off (or a dim one by day) */
    float size = 0;
    for (int i = 0; i < count; i++) {
        const float *v = (const float *)(buf + i * 24);
        float d = (v[0] - ctr[0]) * (v[0] - ctr[0]) + (v[1] - ctr[1]) * (v[1] - ctr[1]) +
                  (v[2] - ctr[2]) * (v[2] - ctr[2]);
        if (d > size)
            size = d;
    }
    size = sqrtf(size);
    float view[3], world[3];
    mat_mul_point(mv, ctr, view);
    mat_mul_point(g_cam_inv, view, world);
    float r = size * 6.0f * (float)g_opt_dyn_radius / 100.0f;
    r = r < 250 ? 250 : r > 1600 ? 1600 : r;
    /* merge with a light nearby of a similar colour */
    for (int i = 0; i < g_ncap; i++) {
        light_t *l = &g_cap[i];
        float dx = l->p[0] - world[0], dy = l->p[1] - world[1], dz = l->p[2] - world[2];
        float dc = (l->c[0] - c[0]) * (l->c[0] - c[0]) + (l->c[1] - c[1]) * (l->c[1] - c[1]) +
                   (l->c[2] - c[2]) * (l->c[2] - c[2]);
        if (dx * dx + dy * dy + dz * dz < 150.0f * 150.0f && dc < 0.15f) {
            float w = l->weight + 1;
            for (int k = 0; k < 3; k++) {
                l->p[k] = (l->p[k] * l->weight + world[k]) / w;
                if (c[k] > l->c[k])
                    l->c[k] = c[k];
            }
            if (r > l->r)
                l->r = r;
            l->weight = w;
            return;
        }
    }
    if (g_ncap == CAP_MAX)
        return;
    light_t *l = &g_cap[g_ncap++];
    memcpy(l->p, world, sizeof(world));
    memcpy(l->c, c, sizeof(c));
    l->r = r;
    l->weight = 1;
}

/*
 * The game's own light objects. The engine only draws the glows that are on
 * screen, so a siren just off screen would not light the street you see. Em4
 * updates every light object each frame (0x4726a0 on Steam); where it has
 * found the light on (0x4728cd: `mov ecx,[esi+4]; cmp byte [ecx+5],0`) we
 * record it:
 *   [l+0x2c] + [l+0x4c]  world position (what the game tests for visibility)
 *   [l+0xc]              intensity 0..255 (flashing, fading)
 *   [l+4]                its definition: +0x9c list of glows, colour at
 *                        +0x14 (b, g, r); +0xb0 / +0xb1 "ignore the night"
 * These are the lights used; the glows drawn are only a fall-back.
 */
#define GAME_LIGHT_CODE "8B4E04 80790500 0F84???????? 8B86DC010000 83F805"

typedef struct {
    DWORD id;
    light_t l;
} game_light_t;
static game_light_t g_gcap[CAP_MAX];
static int g_ngcap, g_game_lights_ok;

__attribute__((used)) void __cdecl em4p_game_light(BYTE *l)
{
    if (!l || g_ngcap >= CAP_MAX)
        return;
    BYTE *def = *(BYTE **)(l + 4);
    BYTE *glow = def ? *(BYTE **)(def + 0x9c) : NULL;
    if (!glow)
        return;
    int val = def[0xb1] ? 255 : *(int *)(l + 0xc); /* its own flashing/fading, not the time of day */
    if (val <= 0)
        return;
    int r = glow[0x16] * val / 255, g = glow[0x15] * val / 255, b = glow[0x14] * val / 255;
    if (r < 10 && g < 10 && b < 10)
        return;
    for (int i = 0; i < g_ngcap; i++)
        if (g_gcap[i].id == (DWORD)(DWORD_PTR)l)
            return; /* updated twice in one frame */
    game_light_t *o = &g_gcap[g_ngcap++];
    const float *a = (const float *)(l + 0x2c), *d = (const float *)(l + 0x4c);
    o->id = (DWORD)(DWORD_PTR)l;
    for (int k = 0; k < 3; k++)
        o->l.p[k] = a[k] + d[k];
    o->l.c[0] = (float)r / 255.0f;
    o->l.c[1] = (float)g / 255.0f;
    o->l.c[2] = (float)b / 255.0f;
    o->l.r = 7.0f * (float)g_opt_dyn_radius;
    o->l.weight = 1;
}

void game_light_hook(void);
__asm__(".text\n"
        "_game_light_hook: pushal\n push %esi\n call _em4p_game_light\n add $4,%esp\n popal\n"
        "  mov 4(%esi),%ecx\n cmpb $0,5(%ecx)\n ret\n");

static void game_lights_install(void)
{
    DWORD at = find_code(GAME_LIGHT_CODE);
    if (!at) {
        dbg("lights: game light update NOT FOUND, using the glows drawn");
        return;
    }
    patch_call(at, 7, game_light_hook);
    g_game_lights_ok = 1;
    dbg("lights: game lights read at %x", (int)at);
}

/* The game's lights of this frame, merged when close, become the lights in use. */
static void game_lights_take(void)
{
    g_nuse = 0;
    for (int i = 0; i < g_ngcap; i++) {
        light_t *n = &g_gcap[i].l;
        int merged = 0;
        for (int j = 0; j < g_nuse && !merged; j++) {
            light_t *u = &g_use[j];
            float dx = u->p[0] - n->p[0], dy = u->p[1] - n->p[1], dz = u->p[2] - n->p[2];
            float dc = (u->c[0] - n->c[0]) * (u->c[0] - n->c[0]) + (u->c[1] - n->c[1]) * (u->c[1] - n->c[1]) +
                       (u->c[2] - n->c[2]) * (u->c[2] - n->c[2]);
            if (dx * dx + dy * dy + dz * dz < 300.0f * 300.0f && dc < 0.15f) {
                float w = u->weight + 1;
                for (int k = 0; k < 3; k++) {
                    u->p[k] = (u->p[k] * u->weight + n->p[k]) / w;
                    if (n->c[k] > u->c[k])
                        u->c[k] = n->c[k];
                }
                u->weight = w;
                merged = 1;
            }
        }
        if (!merged)
            g_use[g_nuse++] = *n;
    }
    g_ngcap = 0;
}

/* The terrain's modelview is the camera: read it once a pass. */
static void before_draw(void)
{
    if (g_cur_prog && g_cur_prog < PROG_MAX && g_prog[g_cur_prog].n >= 0) {
        if (!g_cam_set && g_prog[g_cur_prog].terrain >= 0) {
            p_glGetFloatv(0x0BA6, g_cam);
            p_glGetFloatv(0x0BA7, g_proj);
            if (mat_inv_affine(g_cam, g_cam_inv)) {
                g_cam_set = 1;
                g_cam_stamp++;
                lights_to_view();
                grid_build();
                sun_update();
            }
        }
        upload_lights();
    }
}

static void WINAPI dyn_glDrawArrays(unsigned mode, int first, int count)
{
    g_pf_draws++;
    before_draw();
    /* glows: additive, a VBO of 24-byte vertices with the colour at +0x14 */
    if (mode == 5 && g_blend_dst == 1 && g_array_buf && g_vtx_stride == 24 && g_col_stride == 24 &&
        g_col_off == g_vtx_off + 0x14 && g_cur_prog == 0)
        capture_glow(first, count);
    p_glDrawArrays(mode, first, count);
}

static void WINAPI dyn_glDrawElements(unsigned mode, int count, unsigned type, const void *idx)
{
    g_pf_draws++;
    before_draw();
    p_glDrawElements(mode, count, type, idx);
}

/* A new pass: if the last one was the scene, its glows are the new lights. */
static void WINAPI dyn_glClear(unsigned mask)
{
    static DWORD last_log;
    static unsigned frames, sent;
    static int key_down;
    int k = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_F8) & 0x8000);
    if (k && !key_down) {
        g_dyn_off = !g_dyn_off;
        dbg("lights: %s (Ctrl+F8)", g_dyn_off ? "off" : "on");
    }
    key_down = k;
    perf_clear(mask);
    if ((mask & 0x4000) && g_cam_set) {
        frames++;
        sent += (unsigned)g_nview;
        if (g_ngcap > 0) {
            game_lights_take();
        } else if (!g_game_lights_ok) {
            memcpy(g_use, g_cap, sizeof(light_t) * (size_t)g_ncap);
            g_nuse = g_ncap;
        } /* else: the game did not update its lights this frame, keep them */
        g_ncap = 0;
        if (g_opt_debug && GetTickCount() - last_log > 5000) {
            DWORD now = GetTickCount(), ms = last_log ? now - last_log : 0;
            last_log = now;
            dbg("lights: %u fps, %d lights, %u to the shaders on average%s", ms ? frames * 1000 / ms : 0, g_nuse,
                frames ? sent / frames : 0, g_dyn_off ? " (off)" : "");
            frames = sent = 0;
            for (int i = 0; i < g_nuse && i < 3; i++)
                dbg("  light %d at (%d %d %d) r %d rgb %d %d %d", i, (int)g_use[i].p[0], (int)g_use[i].p[1],
                    (int)g_use[i].p[2], (int)g_use[i].r, (int)(g_use[i].c[0] * 255), (int)(g_use[i].c[1] * 255),
                    (int)(g_use[i].c[2] * 255));
        }
    }
    if (mask & 0x4000)
        g_cam_set = 0;
    p_glClear(mask);
}

static void WINAPI dyn_glViewport(int x, int y, int w, int h)
{
    g_vp[0] = x;
    g_vp[1] = y;
    g_vp[2] = w;
    g_vp[3] = h;
    p_glViewport(x, y, w, h);
}

static void WINAPI dyn_glBlendFunc(unsigned s, unsigned d)
{
    g_blend_dst = d;
    p_glBlendFunc2(s, d);
}

static void WINAPI dyn_glVertexPointer(int size, unsigned type, int stride, const void *p)
{
    g_vtx_stride = stride;
    g_vtx_off = (size_t)p;
    p_glVertexPointer(size, type, stride, p);
}

static void WINAPI dyn_glColorPointer(int size, unsigned type, int stride, const void *p)
{
    g_col_stride = stride;
    g_col_off = (size_t)p;
    p_glColorPointer(size, type, stride, p);
}

static void WINAPI dyn_glBindBufferARB(unsigned target, unsigned buf)
{
    if (target == 0x8892)
        g_array_buf = buf;
    p_glBindBufferARB(target, buf);
}

static void WINAPI dyn_glUseProgramObjectARB(unsigned prog)
{
    g_cur_prog = prog;
    p_glUseProgramObjectARB(prog);
}

static const char LIGHT_GLSL[] =
    "\nuniform vec4 em4p_lp[24];\n"
    "uniform vec4 em4p_lc[24];\n"
    "uniform float em4p_n;\n"
    "uniform vec4 em4p_vp[3];\n"
    "uniform sampler2D em4p_grid;\n"
    "uniform vec4 em4p_sun;\n"
    "uniform vec4 em4p_sunc;\n"
    "uniform vec4 em4p_amb;\n"
    "vec3 em4p_one(float k, vec3 p, vec3 n)\n"
    "{\n"
    "  int i = int(k * 255.0 + 0.5) - 1;\n"
    "  vec3 d = em4p_lp[i].xyz - p;\n"
    "  float d2 = dot(d, d);\n"
    "  float f = 1.0 - d2 * em4p_lp[i].w;\n"
    "  if (f <= 0.0) return vec3(0.0);\n"
    "  float nl = max(dot(n, d * inversesqrt(d2)), 0.0);\n"
    "  return em4p_lc[i].rgb * (f * f) * (0.2 + 0.8 * nl);\n"
    "}\n"
    "vec3 em4p_light(vec3 p, vec3 n)\n"
    "{\n"
    "  vec3 sum = vec3(0.0);\n"
    "  if (em4p_vp[2].w > 0.5) {\n"
    "    vec2 t = floor((gl_FragCoord.xy - em4p_vp[1].zw) * em4p_vp[2].x);\n"
    "    vec2 uv = vec2((t.x * 2.0 + 0.5) * em4p_vp[2].y, (t.y + 0.5) * em4p_vp[2].z);\n"
    "    vec4 a = texture2D(em4p_grid, uv);\n"
    "    if (a.x > 0.0) {\n"
    "      sum += em4p_one(a.x, p, n);\n"
    "      if (a.y > 0.0) sum += em4p_one(a.y, p, n);\n"
    "      if (a.z > 0.0) sum += em4p_one(a.z, p, n);\n"
    "      if (a.w > 0.0) {\n"
    "        sum += em4p_one(a.w, p, n);\n"
    "        vec4 b = texture2D(em4p_grid, uv + vec2(em4p_vp[2].y, 0.0));\n"
    "        if (b.x > 0.0) sum += em4p_one(b.x, p, n);\n"
    "        if (b.y > 0.0) sum += em4p_one(b.y, p, n);\n"
    "        if (b.z > 0.0) sum += em4p_one(b.z, p, n);\n"
    "        if (b.w > 0.0) sum += em4p_one(b.w, p, n);\n"
    "      }\n"
    "    }\n"
    "    return sum;\n"
    "  }\n"
    "  for (int i = 0; i < 24; i++) {\n"
    "    if (float(i) >= em4p_n) break;\n"
    "    vec3 d = em4p_lp[i].xyz - p;\n"
    "    float d2 = dot(d, d);\n"
    "    float f = 1.0 - d2 * em4p_lp[i].w;\n"
    "    if (f > 0.0) {\n"
    "      float nl = max(dot(n, d * inversesqrt(d2)), 0.0);\n"
    "      sum += em4p_lc[i].rgb * (f * f) * (0.2 + 0.8 * nl);\n"
    "    }\n"
    "  }\n"
    "  return sum;\n"
    "}\n"
    "void main()\n"
    "{\n"
    "  em4p_main();\n"
    "  if (em4p_sun.w <= 0.0 && em4p_n < 0.5) return;\n"
    "  float z = -em4p_vp[1].x / (gl_FragCoord.z * 2.0 + em4p_vp[1].y);\n"
    "  vec3 p = vec3((gl_FragCoord.xy * em4p_vp[0].xz + em4p_vp[0].yw) * -z, z);\n"
    "  vec3 n = normalize(cross(dFdx(p), dFdy(p)));\n"
    "  if (dot(n, p) > 0.0) n = -n;\n"
    "  if (em4p_sun.w > 0.0) {\n"
    "    vec3 dyn = em4p_amb.rgb + em4p_sunc.rgb * max(dot(n, em4p_sun.xyz), 0.0);\n"
    "    gl_FragColor.rgb *= mix(vec3(1.0), dyn, em4p_sun.w);\n"
    "  }\n"
    "  if (em4p_n > 0.5) gl_FragColor.rgb += em4p_albedo.rgb * em4p_light(p, n);\n"
    "}\n";

/*
 * Rewrite a terrain or model fragment shader (they read the texture into
 * `vec4 base` and are lit by a "timeGradient" texture). Returns a new string
 * (HeapAlloc) or NULL to leave it alone.
 */
static char *patch_glsl(const char *src)
{
    const char *m = strstr(src, "void main()");
    const char *b = strstr(src, "vec4 base =");
    const char *b_end = b ? strchr(b, ';') : NULL;
    if (!strstr(src, "timeGradient") || !m || !b_end || b < m || strstr(src, "em4p_"))
        return NULL;
    int terrain = strstr(src, "gl_Color") == NULL; /* the terrain is not vertex-lit */
    size_t n = strlen(src) + sizeof(LIGHT_GLSL) + 256;
    char *o = (char *)HeapAlloc(GetProcessHeap(), 0, n);
    if (!o)
        return NULL;
    size_t at = 0;
    at += (size_t)wsprintfA(o + at, "vec4 em4p_albedo;\n%s", terrain ? "uniform float em4p_terrain;\n" : "");
    memcpy(o + at, src, (size_t)(m - src)); /* up to main */
    at += (size_t)(m - src);
    at += (size_t)wsprintfA(o + at, "void em4p_main()");
    const char *rest = m + strlen("void main()");
    memcpy(o + at, rest, (size_t)(b_end + 1 - rest)); /* to the end of `vec4 base = ...;` */
    at += (size_t)(b_end + 1 - rest);
    at += (size_t)wsprintfA(o + at, terrain ? " em4p_albedo = base * em4p_terrain;" : " em4p_albedo = base;");
    size_t tail = strlen(b_end + 1);
    memcpy(o + at, b_end + 1, tail);
    at += tail;
    memcpy(o + at, LIGHT_GLSL, sizeof(LIGHT_GLSL)); /* with its NUL */
    return o;
}

static void WINAPI dyn_glShaderSourceARB(unsigned sh, int count, const char **str, const int *len)
{
    size_t total = 1;
    for (int i = 0; i < count; i++)
        total += len && len[i] >= 0 ? (size_t)len[i] : strlen(str[i]);
    char *src = (char *)HeapAlloc(GetProcessHeap(), 0, total);
    char *patched = NULL;
    if (src) {
        size_t at = 0;
        for (int i = 0; i < count; i++) {
            size_t l = len && len[i] >= 0 ? (size_t)len[i] : strlen(str[i]);
            memcpy(src + at, str[i], l);
            at += l;
        }
        src[at] = 0;
        patched = g_opt_dyn || g_opt_sun > 0 ? patch_glsl(src) : NULL;
    }
    if (patched) {
        const char *one = patched;
        p_glShaderSourceARB(sh, 1, &one, NULL);
        dbg("lights: shader %u rewritten", sh);
        HeapFree(GetProcessHeap(), 0, patched);
    } else {
        p_glShaderSourceARB(sh, count, str, len);
    }
    if (src)
        HeapFree(GetProcessHeap(), 0, src);
}

static void WINAPI dyn_glLinkProgramARB(unsigned prog)
{
    p_glLinkProgramARB(prog);
    if (prog >= PROG_MAX)
        return;
    if (!p_glGetUniformLocationARB) {
        p_glGetUniformLocationARB = (gl_uloc_fn)(void *)p_VGLGetProcAddress("glGetUniformLocationARB");
        p_glUniform4fvARB = (gl_u4fv_fn)(void *)p_VGLGetProcAddress("glUniform4fvARB");
        p_glUniform1fARB = (gl_u1f_fn)(void *)p_VGLGetProcAddress("glUniform1fARB");
    }
    if (!p_glGetUniformLocationARB || !p_glUniform4fvARB || !p_glUniform1fARB)
        return;
    g_prog[prog].n = (short)p_glGetUniformLocationARB(prog, "em4p_n");
    g_prog[prog].lp = (short)p_glGetUniformLocationARB(prog, "em4p_lp");
    g_prog[prog].lc = (short)p_glGetUniformLocationARB(prog, "em4p_lc");
    g_prog[prog].vp = (short)p_glGetUniformLocationARB(prog, "em4p_vp");
    g_prog[prog].terrain = (short)p_glGetUniformLocationARB(prog, "em4p_terrain");
    g_prog[prog].sun = (short)p_glGetUniformLocationARB(prog, "em4p_sun");
    g_prog[prog].sunc = (short)p_glGetUniformLocationARB(prog, "em4p_sunc");
    g_prog[prog].amb = (short)p_glGetUniformLocationARB(prog, "em4p_amb");
    g_prog[prog].grid = (short)p_glGetUniformLocationARB(prog, "em4p_grid");
    g_prog[prog].stamp = 0;
    if (g_prog[prog].n >= 0)
        dbg("lights: program %u is ours%s", prog, g_prog[prog].terrain >= 0 ? " (terrain)" : "");
}

/* vision71 gets the GL extension functions from vBase71: hand it ours. */
static PROC occ_proc(const char *name); /* perf.c */

static PROC __cdecl dyn_VGLGetProcAddress(const char *name)
{
    PROC e = name ? occ_proc(name) : NULL;
    if (e)
        return e;
    PROC f = p_VGLGetProcAddress(name);
    if (!f || !name)
        return f;
#define SWAP(fn)                                                                                                   \
    if (strcmp(name, #fn) == 0) {                                                                                  \
        *(PROC *)&p_##fn = f;                                                                                       \
        return (PROC)(void *)dyn_##fn;                                                                             \
    }
    SWAP(glShaderSourceARB)
    SWAP(glLinkProgramARB)
    SWAP(glUseProgramObjectARB)
    SWAP(glBindBufferARB)
    SWAP(glBufferDataARB)
    SWAP(glBufferSubDataARB)
    SWAP(glMapBufferARB)
    SWAP(glUnmapBufferARB)
#undef SWAP
    return f;
}

static void dyn_install(void)
{
    HMODULE gl = GetModuleHandleA("opengl32.dll"), vb = GetModuleHandleA("vBase71.dll");
    if (!gl || !vb) {
        dbg("lights: opengl32 or vBase71 not loaded");
        return;
    }
    for (int i = 0; i < PROG_MAX; i++)
        g_prog[i].n = g_prog[i].lp = g_prog[i].lc = g_prog[i].vp = g_prog[i].terrain = g_prog[i].sun =
            g_prog[i].sunc = g_prog[i].amb = g_prog[i].grid = -1;
#define GLP(var, type, name) var = (type)(void *)GetProcAddress(gl, name)
    GLP(p_glGetFloatv, gl_getf_fn, "glGetFloatv");
    GLP(p_glDrawArrays, gl_arrays_fn, "glDrawArrays");
    GLP(p_glDrawElements, gl_elements_fn, "glDrawElements");
    GLP(p_glClear, gl_clear_fn, "glClear");
    GLP(p_glViewport, gl_vp_fn, "glViewport");
    GLP(p_glBlendFunc2, gl_blend2_fn, "glBlendFunc");
    GLP(p_glVertexPointer, gl_ptr_fn, "glVertexPointer");
    GLP(p_glColorPointer, gl_ptr_fn, "glColorPointer");
#undef GLP
    p_VGLGetProcAddress = (vgl_proc_fn)(void *)GetProcAddress(vb, "?VGLGetProcAddress@@YAP6GHXZPAD@Z");
    if (!p_VGLGetProcAddress || !p_glGetFloatv) {
        dbg("lights: VGLGetProcAddress NOT FOUND");
        return;
    }
    hook_import("vBase71.dll", "?VGLGetProcAddress@@YAP6GHXZPAD@Z", (void *)dyn_VGLGetProcAddress);
    hook_import("opengl32.dll", "glDrawArrays", (void *)dyn_glDrawArrays);
    hook_import("opengl32.dll", "glDrawElements", (void *)dyn_glDrawElements);
    hook_import("opengl32.dll", "glClear", (void *)dyn_glClear);
    hook_import("opengl32.dll", "glViewport", (void *)dyn_glViewport);
    hook_import("opengl32.dll", "glBlendFunc", (void *)dyn_glBlendFunc);
    hook_import("opengl32.dll", "glVertexPointer", (void *)dyn_glVertexPointer);
    hook_import("opengl32.dll", "glColorPointer", (void *)dyn_glColorPointer);
    if (g_opt_dyn) {
        game_lights_install();
        dbg("lights: dynamic lights on, gain %d%%, radius %d%%", g_opt_dyn_gain, g_opt_dyn_radius);
    }
    perf_install(1);
}
