/*
 * Frame-rate work, included by dinput8.c after lighting.c.
 *
 * - async_readback=1 (Ctrl+F7 in game): the engine reads small blocks of the
 *   depth buffer back (glReadPixels) to see whether the sun and the lights'
 *   coronas are hidden. Each read makes the CPU wait until the GPU has drawn
 *   everything before it. Here the read goes into a pixel buffer object and
 *   the caller gets the one made two frames ago at about the same place on
 *   screen, so nobody waits.
 * - no_finish=1 (Ctrl+F6): glFinish (wait for the GPU) at the end of the
 *   frame, when the engine asks for it, is skipped.
 * - perf=1 with debug=1: every 5 s, the frame rate and the slowest frame; every
 *   other 5 s, where the time of a frame goes (with a glFinish between the
 *   parts, which is slower but tells the GPU's share).
 */

typedef void(WINAPI *gl_void_fn)(void);
typedef void(WINAPI *gl_read_fn)(int, int, int, int, unsigned, unsigned, void *);
typedef void(WINAPI *gl_copytex_fn)(unsigned, int, int, int, int, int, int, int);
typedef BOOL(WINAPI *wgl_make_fn)(HDC, HGLRC);
typedef void(WINAPI *gl_genbuf_fn)(int, unsigned *);
typedef HGLRC(WINAPI *wgl_cur_fn)(void);

static int g_opt_perf, g_opt_async_rb, g_opt_no_finish;
static gl_void_fn p_glFinish;
static gl_read_fn p_glReadPixels;
static gl_copytex_fn p_glCopyTexSubImage2D, p_glCopyTexImage2D;
static wgl_make_fn p_wglMakeCurrent;
static wgl_cur_fn p_wglGetCurrentContext;
static gl_genbuf_fn p_rb_gen;
static gl_bindbuf_fn p_rb_bind;
static gl_bufdata_fn p_rb_data;
static gl_map_fn p_rb_map;
static gl_unmap_fn p_rb_unmap;

/* counters of the log period (g_pf_draws, g_pf_upload: lighting.c) */
static unsigned g_pf_reads, g_pf_reads_async, g_pf_finish, g_pf_copies, g_pf_switches;

/* ---- asynchronous depth reads ---- */

#define RB_SLOTS 64
#define RB_RING 3
#define RB_MAX_BYTES (128 * 128 * 4)
static struct {
    int x, y, w, h;
    unsigned fmt, type;
    unsigned pbo[RB_RING];
    unsigned issued[RB_RING]; /* frame + 1 when filled, 0 empty */
    unsigned used;            /* last frame */
} g_rb[RB_SLOTS];
static unsigned g_frame = 1;
static HGLRC g_rb_ctx; /* the PBOs belong to this context */

static int rb_ready(void)
{
    if (p_rb_gen)
        return 1;
    if (!p_VGLGetProcAddress)
        return 0;
    p_rb_gen = (gl_genbuf_fn)(void *)p_VGLGetProcAddress("glGenBuffersARB");
    p_rb_bind = (gl_bindbuf_fn)(void *)p_VGLGetProcAddress("glBindBufferARB");
    p_rb_data = (gl_bufdata_fn)(void *)p_VGLGetProcAddress("glBufferDataARB");
    p_rb_map = (gl_map_fn)(void *)p_VGLGetProcAddress("glMapBufferARB");
    p_rb_unmap = (gl_unmap_fn)(void *)p_VGLGetProcAddress("glUnmapBufferARB");
    if (!p_rb_gen || !p_rb_bind || !p_rb_data || !p_rb_map || !p_rb_unmap) {
        p_rb_gen = NULL;
        g_opt_async_rb = 0;
        dbg("perf: no pixel buffer objects, depth reads stay as they are");
        return 0;
    }
    return 1;
}

/* The slot for a read: same size and format, at about the same place, recently used. */
static int rb_slot(int x, int y, int w, int h, unsigned fmt, unsigned type)
{
    int best = -1, best_d = 64 * 64 + 1, free_slot = -1;
    for (int i = 0; i < RB_SLOTS; i++) {
        if (!g_rb[i].pbo[0] || g_frame - g_rb[i].used > 30) {
            if (free_slot < 0 || (g_rb[i].pbo[0] && !g_rb[free_slot].pbo[0]))
                free_slot = i; /* prefer one that has its buffers */
            continue;
        }
        if (g_rb[i].used == g_frame || g_rb[i].w != w || g_rb[i].h != h || g_rb[i].fmt != fmt ||
            g_rb[i].type != type)
            continue;
        int d = (g_rb[i].x - x) * (g_rb[i].x - x) + (g_rb[i].y - y) * (g_rb[i].y - y);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    if (best >= 0)
        return best;
    if (free_slot < 0)
        return -1;
    int s = free_slot, size = w * h * 4;
    if (!g_rb[s].pbo[0]) {
        p_rb_gen(RB_RING, g_rb[s].pbo);
        if (!g_rb[s].pbo[0])
            return -1;
    }
    for (int k = 0; k < RB_RING; k++) {
        p_rb_bind(0x88EB, g_rb[s].pbo[k]); /* GL_PIXEL_PACK_BUFFER */
        p_rb_data(0x88EB, RB_MAX_BYTES < size ? size : RB_MAX_BYTES, NULL, 0x88E1); /* STREAM_READ */
        g_rb[s].issued[k] = 0;
    }
    p_rb_bind(0x88EB, 0);
    g_rb[s].w = w;
    g_rb[s].h = h;
    g_rb[s].fmt = fmt;
    g_rb[s].type = type;
    return s;
}

static void WINAPI perf_glReadPixels(int x, int y, int w, int h, unsigned fmt, unsigned type, void *px)
{
    g_pf_reads++;
    int four = (fmt == 0x1902 && (type == 0x1405 || type == 0x1406)) || /* depth as uint / float */
               ((fmt == 0x1908 || fmt == 0x80E1) && type == 0x1401);  /* RGBA / BGRA bytes */
    HGLRC ctx = p_wglGetCurrentContext();
    if (!g_opt_async_rb || !four || w <= 0 || h <= 0 || w * h * 4 > RB_MAX_BYTES || !px || !rb_ready() ||
        (g_rb_ctx && ctx != g_rb_ctx)) {
        p_glReadPixels(x, y, w, h, fmt, type, px);
        return;
    }
    g_rb_ctx = ctx;
    int s = rb_slot(x, y, w, h, fmt, type);
    if (s < 0) {
        p_glReadPixels(x, y, w, h, fmt, type, px);
        return;
    }
    int cur = (int)(g_frame % RB_RING), old = (int)((g_frame + 1) % RB_RING); /* old: written RB_RING-1 frames ago */
    int have_old = g_rb[s].issued[old] != 0;
    p_rb_bind(0x88EB, g_rb[s].pbo[cur]);
    p_glReadPixels(x, y, w, h, fmt, type, NULL); /* into the buffer: no wait */
    g_rb[s].issued[cur] = g_frame;
    if (have_old) {
        p_rb_bind(0x88EB, g_rb[s].pbo[old]);
        void *m = p_rb_map(0x88EB, 0x88B8); /* READ_ONLY */
        if (m) {
            memcpy(px, m, (size_t)(w * h * 4));
            p_rb_unmap(0x88EB);
            g_pf_reads_async++;
        } else {
            have_old = 0;
        }
    }
    p_rb_bind(0x88EB, 0);
    if (!have_old)
        p_glReadPixels(x, y, w, h, fmt, type, px); /* the first time at this place */
    g_rb[s].x = x;
    g_rb[s].y = y;
    g_rb[s].used = g_frame;
}

static void WINAPI perf_glFinish(void)
{
    g_pf_finish++;
    if (!g_opt_no_finish)
        p_glFinish();
}

/*
 * occlusion_query=1 (with r_hwocclusion=1 in em4.cfg): the engine can skip
 * the objects hidden behind others, but only with GL_NV_occlusion_query,
 * which Intel and AMD drivers do not have. The standard occlusion queries
 * (OpenGL 1.5) do the same: the extension is announced and its functions
 * are made of them. The engine reads a result without asking whether it is
 * ready, which would make it wait for the GPU; here an answer not ready yet
 * is the last one known for that query (at first: visible).
 */
typedef const unsigned char *(WINAPI *gl_str_fn)(unsigned);
typedef void(WINAPI *gl_genq_fn)(int, unsigned *);
typedef unsigned char(WINAPI *gl_isq_fn)(unsigned);
typedef void(WINAPI *gl_beginq_fn)(unsigned, unsigned);
typedef void(WINAPI *gl_endq_fn)(unsigned);
typedef void(WINAPI *gl_getqo_fn)(unsigned, unsigned, unsigned *);

static int g_opt_occlusion;
static gl_str_fn p_glGetString;
static gl_genq_fn p_occ_gen, p_occ_del;
static gl_isq_fn p_occ_is;
static gl_beginq_fn p_occ_begin;
static gl_endq_fn p_occ_end;
static gl_getqo_fn p_occ_get;
#define OCC_MAX 65536
static unsigned g_occ_last[OCC_MAX]; /* last pixel count + 1, 0: none yet */
static unsigned g_pf_occ, g_pf_occ_late;
static int g_occ_off; /* Ctrl+F5: every object visible again */

static void WINAPI occ_gen(int n, unsigned *ids) { p_occ_gen(n, ids); }
static void WINAPI occ_del(int n, const unsigned *ids)
{
    for (int i = 0; i < n; i++)
        if (ids[i] < OCC_MAX)
            g_occ_last[ids[i]] = 0;
    p_occ_del(n, (unsigned *)ids);
}
static unsigned char WINAPI occ_is(unsigned id) { return p_occ_is(id); }
static void WINAPI occ_begin(unsigned id) { p_occ_begin(0x8914, id); } /* GL_SAMPLES_PASSED */
static void WINAPI occ_end(void) { p_occ_end(0x8914); }

static void WINAPI occ_get(unsigned id, unsigned pname, unsigned *out)
{
    if (pname == 0x8867) { /* PIXEL_COUNT_AVAILABLE = QUERY_RESULT_AVAILABLE */
        *out = 0;
        p_occ_get(id, 0x8867, out);
        return;
    }
    g_pf_occ++;
    if (g_occ_off) {
        *out = 1000;
        return;
    }
    unsigned ready = 0;
    p_occ_get(id, 0x8867, &ready);
    if (ready) {
        unsigned n = 0;
        p_occ_get(id, 0x8866, &n); /* PIXEL_COUNT = QUERY_RESULT */
        if (id < OCC_MAX)
            g_occ_last[id] = n + 1;
        *out = n;
        return;
    }
    g_pf_occ_late++;
    *out = id < OCC_MAX && g_occ_last[id] ? g_occ_last[id] - 1 : 1000;
}

static const unsigned char *WINAPI occ_glGetString(unsigned name)
{
    static char *ext;
    const unsigned char *s = p_glGetString(name);
    if (name != 0x1F03 || !s || strstr((const char *)s, "GL_NV_occlusion_query"))
        return s;
    if (!ext) {
        size_t n = strlen((const char *)s);
        ext = (char *)HeapAlloc(GetProcessHeap(), 0, n + 32);
        if (!ext)
            return s;
        memcpy(ext, s, n);
        memcpy(ext + n, " GL_NV_occlusion_query", 23);
        dbg("perf: GL_NV_occlusion_query announced (made of the standard queries)");
    }
    return (const unsigned char *)ext;
}

/* The NV functions the engine asks vBase71 for: ours, if the standard ones exist. */
static PROC occ_proc(const char *name)
{
    if (!g_opt_occlusion || strncmp(name, "gl", 2) != 0 || !strstr(name, "OcclusionQuer"))
        return NULL;
    if (!p_occ_get) {
        p_occ_gen = (gl_genq_fn)(void *)p_VGLGetProcAddress("glGenQueriesARB");
        p_occ_del = (gl_genq_fn)(void *)p_VGLGetProcAddress("glDeleteQueriesARB");
        p_occ_is = (gl_isq_fn)(void *)p_VGLGetProcAddress("glIsQueryARB");
        p_occ_begin = (gl_beginq_fn)(void *)p_VGLGetProcAddress("glBeginQueryARB");
        p_occ_end = (gl_endq_fn)(void *)p_VGLGetProcAddress("glEndQueryARB");
        p_occ_get = (gl_getqo_fn)(void *)p_VGLGetProcAddress("glGetQueryObjectuivARB");
        if (!p_occ_gen || !p_occ_del || !p_occ_is || !p_occ_begin || !p_occ_end || !p_occ_get) {
            p_occ_get = NULL;
            dbg("perf: no standard occlusion queries");
            return NULL;
        }
    }
    if (!strcmp(name, "glGenOcclusionQueriesNV"))
        return (PROC)(void *)occ_gen;
    if (!strcmp(name, "glDeleteOcclusionQueriesNV"))
        return (PROC)(void *)occ_del;
    if (!strcmp(name, "glIsOcclusionQueryNV"))
        return (PROC)(void *)occ_is;
    if (!strcmp(name, "glBeginOcclusionQueryNV"))
        return (PROC)(void *)occ_begin;
    if (!strcmp(name, "glEndOcclusionQueryNV"))
        return (PROC)(void *)occ_end;
    if (!strcmp(name, "glGetOcclusionQueryivNV") || !strcmp(name, "glGetOcclusionQueryuivNV"))
        return (PROC)(void *)occ_get;
    return NULL;
}

/* ---- the profile ---- */

#define PF_SEGS 24
static LARGE_INTEGER g_pf_freq, g_pf_t0, g_pf_seg_t0, g_pf_period_t0;
static int g_pf_detail; /* this period measures the parts */
static unsigned g_pf_frames;
static double g_pf_worst;
static int g_pf_seg;
static struct {
    char label[24];
    double ms;
    unsigned draws;
} g_pf_segs[PF_SEGS];
static unsigned g_pf_seg_draws0;

static double pf_ms(LARGE_INTEGER a, LARGE_INTEGER b)
{
    return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)g_pf_freq.QuadPart;
}

/* A part of the frame ends here; the next one is called `label`. */
static void pf_mark(const char *fmt, ...)
{
    if (!g_opt_perf || !g_pf_detail)
        return;
    p_glFinish();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (g_pf_seg >= 0 && g_pf_seg < PF_SEGS) {
        g_pf_segs[g_pf_seg].ms += pf_ms(g_pf_seg_t0, t);
        g_pf_segs[g_pf_seg].draws += g_pf_draws - g_pf_seg_draws0;
    }
    g_pf_seg_t0 = t;
    g_pf_seg_draws0 = g_pf_draws;
    if (++g_pf_seg < PF_SEGS && !g_pf_segs[g_pf_seg].label[0]) {
        va_list ap;
        va_start(ap, fmt);
        wvsprintfA(g_pf_segs[g_pf_seg].label, fmt, ap);
        va_end(ap);
    }
}

static void pf_keys(void)
{
    static int down[3];
    static const int vk[3] = {VK_F5, VK_F6, VK_F7};
    int ctrl = GetAsyncKeyState(VK_CONTROL) & 0x8000;
    for (int i = 0; i < 3; i++) {
        int k = ctrl && (GetAsyncKeyState(vk[i]) & 0x8000);
        if (k && !down[i]) {
            if (i == 0)
                g_occ_off = !g_occ_off;
            else if (i == 1)
                g_opt_no_finish = !g_opt_no_finish;
            else
                g_opt_async_rb = !g_opt_async_rb;
            dbg("perf: occlusion culling %s, glFinish %s, depth reads %s", g_occ_off ? "off" : "on",
                g_opt_no_finish ? "skipped" : "kept", g_opt_async_rb ? "async" : "waiting");
        }
        down[i] = k;
    }
}

/* A new frame: the colour clear of the window (not of the square shadow buffer). */
static void perf_frame(void)
{
    pf_keys();
    g_frame++;
    if (!g_opt_perf || !g_opt_debug)
        return;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (!g_pf_freq.QuadPart) {
        QueryPerformanceFrequency(&g_pf_freq);
        g_pf_period_t0 = g_pf_t0 = t;
        g_pf_seg = -1;
        return;
    }
    if (g_pf_detail)
        pf_mark("end");
    double ms = pf_ms(g_pf_t0, t);
    if (ms > g_pf_worst)
        g_pf_worst = ms;
    g_pf_t0 = t;
    g_pf_frames++;
    double period = pf_ms(g_pf_period_t0, t);
    if (period >= 5000.0) {
        double f = g_pf_frames ? (double)g_pf_frames : 1;
        char line[400];
        snprintf(line, sizeof line,
                 "perf: %.1f fps%s, %.1f ms/frame, slowest %.1f ms [lights %s, occlusion %s, glFinish %s, depth "
                 "reads %s]",
                 f * 1000.0 / period, g_pf_detail ? " (measuring the parts: slower)" : "", period / f, g_pf_worst,
                 g_dyn_off || !g_opt_dyn ? "off" : "on", !g_opt_occlusion ? "-" : g_occ_off ? "off" : "on",
                 g_opt_no_finish ? "skipped" : "kept", g_opt_async_rb ? "async" : "waiting");
        dbg("%s", line);
        snprintf(line, sizeof line,
                 "  per frame: %.0f draws, %.1f depth reads (%.1f async), %.1f glFinish, %.1f copies, %.1f context "
                 "switches, %.0f KB uploaded, %.0f occlusion results (%.0f not ready)",
                 g_pf_draws / f, g_pf_reads / f, g_pf_reads_async / f, g_pf_finish / f, g_pf_copies / f,
                 g_pf_switches / f, g_pf_upload / f / 1024.0, g_pf_occ / f, g_pf_occ_late / f);
        dbg("%s", line);
        if (g_pf_detail)
            for (int i = 0; i < PF_SEGS && g_pf_segs[i].label[0]; i++) {
                snprintf(line, sizeof line, "  part %2d %-22.23s %6.2f ms %6.0f draws", i, g_pf_segs[i].label,
                         g_pf_segs[i].ms / f, g_pf_segs[i].draws / f);
                dbg("%s", line);
            }
        memset(g_pf_segs, 0, sizeof g_pf_segs);
        g_pf_frames = 0;
        g_pf_worst = 0;
        g_pf_draws = g_pf_reads = g_pf_reads_async = g_pf_finish = g_pf_copies = g_pf_switches = g_pf_upload = 0;
        g_pf_occ = g_pf_occ_late = 0;
        g_pf_period_t0 = t;
        g_pf_detail = !g_pf_detail;
    }
    g_pf_seg = -1;
    g_pf_seg_t0 = t;
    g_pf_seg_draws0 = g_pf_draws;
    if (g_pf_detail)
        pf_mark("scene %dx%d", g_vp[2], g_vp[3]);
}

/* glClear: every colour clear marks a part; the window's starts a frame. */
static void perf_clear(unsigned mask)
{
    static int mw, mh; /* the largest colour clear: the window */
    if (!(mask & 0x4000))
        return;
    if (g_vp[2] * g_vp[3] > mw * mh) {
        mw = g_vp[2];
        mh = g_vp[3];
    }
    if (g_vp[2] == mw && g_vp[3] == mh)
        perf_frame();
    else
        pf_mark("clear %dx%d", g_vp[2], g_vp[3]);
}

static void WINAPI perf_glClear(unsigned mask) /* only when lighting.c's hook is not there */
{
    perf_clear(mask);
    p_glClear(mask);
}

static void WINAPI perf_glViewport(int x, int y, int w, int h)
{
    g_vp[0] = x;
    g_vp[1] = y;
    g_vp[2] = w;
    g_vp[3] = h;
    p_glViewport(x, y, w, h);
}

static void WINAPI perf_glCopyTexSubImage2D(unsigned t, int l, int xo, int yo, int x, int y, int w, int h)
{
    g_pf_copies++;
    p_glCopyTexSubImage2D(t, l, xo, yo, x, y, w, h);
    pf_mark("after copy %dx%d", w, h);
}

static void WINAPI perf_glCopyTexImage2D(unsigned t, int l, unsigned f, int x, int y, int w, int h, int b)
{
    g_pf_copies++;
    p_glCopyTexImage2D(t, l, f, x, y, w, h, b);
    pf_mark("after copy %dx%d", w, h);
}

static BOOL WINAPI perf_wglMakeCurrent(HDC dc, HGLRC rc)
{
    g_pf_switches++;
    pf_mark("before switch");
    BOOL r = p_wglMakeCurrent(dc, rc);
    pf_mark("after switch");
    return r;
}

static void perf_install(int have_clear_hook)
{
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl)
        return;
#define GLP(var, type, name) var = (type)(void *)GetProcAddress(gl, name)
    GLP(p_glFinish, gl_void_fn, "glFinish");
    GLP(p_glReadPixels, gl_read_fn, "glReadPixels");
    GLP(p_glCopyTexSubImage2D, gl_copytex_fn, "glCopyTexSubImage2D");
    GLP(p_glCopyTexImage2D, gl_copytex_fn, "glCopyTexImage2D");
    GLP(p_wglMakeCurrent, wgl_make_fn, "wglMakeCurrent");
    GLP(p_wglGetCurrentContext, wgl_cur_fn, "wglGetCurrentContext");
    if (!have_clear_hook) {
        GLP(p_glClear, gl_clear_fn, "glClear");
        GLP(p_glViewport, gl_vp_fn, "glViewport");
    }
#undef GLP
    if (!p_glFinish || !p_glReadPixels || !p_glCopyTexSubImage2D || !p_glCopyTexImage2D || !p_wglMakeCurrent ||
        !p_wglGetCurrentContext || !p_glClear || !p_glViewport)
        return;
    if (!p_VGLGetProcAddress) {
        HMODULE vb = GetModuleHandleA("vBase71.dll");
        if (vb)
            p_VGLGetProcAddress = (vgl_proc_fn)(void *)GetProcAddress(vb, "?VGLGetProcAddress@@YAP6GHXZPAD@Z");
    }
    hook_import("opengl32.dll", "glFinish", (void *)perf_glFinish);
    hook_import("opengl32.dll", "glReadPixels", (void *)perf_glReadPixels);
    if (g_opt_perf && g_opt_debug) {
        hook_import("opengl32.dll", "glCopyTexSubImage2D", (void *)perf_glCopyTexSubImage2D);
        hook_import("opengl32.dll", "glCopyTexImage2D", (void *)perf_glCopyTexImage2D);
        hook_import("opengl32.dll", "wglMakeCurrent", (void *)perf_wglMakeCurrent);
    }
    if (g_opt_occlusion && have_clear_hook) { /* the NV functions come through lighting.c's hook */
        p_glGetString = (gl_str_fn)(void *)GetProcAddress(gl, "glGetString");
        if (p_glGetString)
            hook_import("opengl32.dll", "glGetString", (void *)occ_glGetString);
    }
    if (!have_clear_hook) {
        hook_import("opengl32.dll", "glClear", (void *)perf_glClear);
        hook_import("opengl32.dll", "glViewport", (void *)perf_glViewport);
    }
    dbg("perf: glFinish %s, depth reads %s%s", g_opt_no_finish ? "skipped" : "kept",
        g_opt_async_rb ? "async" : "waiting", g_opt_perf && g_opt_debug ? ", profiling" : "");
}
