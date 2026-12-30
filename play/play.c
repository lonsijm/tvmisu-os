/* tvmisu-play: runs one libretro core with one game on a 15 kHz SCART screen, line for line as the console did.
   A program of its own, separate from the Tvmisu interface. Copyright 2026 Tvmisu. MIT licence, see LICENSE.

   tvmisu-play CARD CORE GAME SAVES NAME WORDS [resume]
   CARD /dev/dri/cardN with one DPI output; SAVES folder; NAME of the save files (NAME.srm, .state, .auto); WORDS folder with the pictures
   saved, loaded and nothing (written by the interface). Select + R1 saves, Select + L1 loads, Select + Start leaves.
   On leaving, the place is kept in NAME.auto; "resume" goes on from there. Only the four checked modes: 240p60 and 288p50, and with twice the
   lines 480i60 and 576i50 for consoles that draw with OpenGL ES (Dreamcast, PlayStation 2). TVMISU_SYSTEM: folder with the console's own files (BIOS).
   Select + right or left puts in the next or the last disc.
   The libretro interface is written from its public description (libretro.h, MIT). */
#define _GNU_SOURCE
#include <sys/syscall.h>
#include <stdatomic.h>
#include <sys/sysmacros.h>
#include <strings.h>
#include <dirent.h>
#include <dlfcn.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>                                /* only the names; the library is opened when it is needed */

/* ---- libretro */
struct sysinfo_ { const char *name, *version, *exts; bool full, blk; };
struct geometry { unsigned w, h, mw, mh; float aspect; };
struct timing { double fps, rate; };
struct avinfo { struct geometry g; struct timing t; };
struct gameinfo { const char *path; const void *data; size_t size; const char *meta; };
static struct {
    void (*init)(void), (*deinit)(void), (*run)(void), (*reset)(void), (*unload)(void);
    void (*info)(struct sysinfo_ *), (*av)(struct avinfo *);
    void (*env)(bool (*)(unsigned, void *)), (*video)(void (*)(const void *, unsigned, unsigned, size_t)), (*audio1)(void (*)(int16_t, int16_t)),
        (*audio)(size_t (*)(const int16_t *, size_t)), (*poll)(void (*)(void)), (*input)(int16_t (*)(unsigned, unsigned, unsigned, unsigned));
    bool (*load)(const struct gameinfo *), (*store)(void *, size_t), (*fetch)(const void *, size_t);
    void (*port)(unsigned, unsigned);
    unsigned (*region)(void); size_t (*state)(void), (*msize)(unsigned); void *(*mem)(unsigned);
} c;
static const char *card, *saves, *name, *words;
struct hw { unsigned type; void (*reset)(void); uintptr_t (*fbo)(void); void *(*proc)(const char *); bool depth, stencil, bottom; unsigned major, minor; bool cache; void (*destroy)(void); bool debug; };
static struct hw hw;                                      /* filled when the core draws with OpenGL ES */
static struct { bool (*eject)(bool), (*ejected)(void); unsigned (*index)(void); bool (*set)(unsigned); unsigned (*count)(void); void *more[2]; } discs;
static int format; static volatile sig_atomic_t leave; static unsigned frame;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

/* ---- picture */
static int fd; static uint32_t crtc, conn, fb[3], pitch[3]; static uint8_t *map[3]; static size_t mapsize[3];
static uint32_t handle[3]; static int back, front, pend = -1, ready = -1, waiting, H, fast; static unsigned long late; static double last_flip;
enum { WIDE = 644, LEFT = 38 };                           /* 256 or 320 points of a console line take 644 of our 720 at 13.5 MHz */
static struct { uint16_t a, b, k; } cut[WIDE]; static unsigned cut_w;

static void settle(void) {
    if (!waiting) return;
    struct pollfd p = { fd, POLLIN, 0 }; char buf[256];
    if (poll(&p, 1, 200) > 0 && read(fd, buf, sizeof buf) > 0) { double t = now(); if (last_flip && t - last_flip > 1.5 / (fast ? 60 : 50)) late++; last_flip = t; }
    waiting = 0;
}

static uint32_t hdmi, black_fb;                           /* hdmi: number of the socket, 0 for the board */
static int wide_screen(struct drm_mode_modeinfo *m, int lines) {
    if (!black_fb) {
        struct drm_mode_create_dumb d = { .height = 1080, .width = 1920, .bpp = 32 }; if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &d)) return -1;
        struct drm_mode_fb_cmd f = { .width = 1920, .height = 1080, .pitch = d.pitch, .bpp = 32, .depth = 24, .handle = d.handle }; if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &f)) return -1;
        black_fb = f.fb_id;
    }
    struct drm_mode_crtc s = { .set_connectors_ptr = (uintptr_t)&conn, .count_connectors = 1, .crtc_id = crtc, .fb_id = black_fb, .mode_valid = 1, .mode = *m };
    if (ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &s)) return -1;
    uint32_t ids[64]; struct drm_mode_get_plane_res r = { .plane_id_ptr = (uintptr_t)ids, .count_planes = 64 }; if (ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &r)) return -1;
    for (unsigned i = 0; i < r.count_planes && i < 64; i++) {
        struct drm_mode_get_plane p = { .plane_id = ids[i] }; if (ioctl(fd, DRM_IOCTL_MODE_GETPLANE, &p) || p.crtc_id != crtc) continue;
        struct drm_mode_set_plane q = { .plane_id = ids[i], .crtc_id = crtc, .fb_id = fb[0], .crtc_x = 240, .crtc_w = 1440, .crtc_h = 1080, .src_w = 720 << 16, .src_h = (uint32_t)lines << 16 };
        return ioctl(fd, DRM_IOCTL_MODE_SETPLANE, &q);
    }
    return -1;
}
static int find_socket(void) {
    struct drm_set_client_cap cap = { DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1 }; if (ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap)) return -1;
    uint32_t a[16], e[8]; struct drm_mode_card_res r = { .crtc_id_ptr = (uintptr_t)a, .count_crtcs = 16 }; if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r)) return -1;
    struct drm_mode_get_connector c = { .connector_id = hdmi, .encoders_ptr = (uintptr_t)e, .count_encoders = 8 }; struct drm_mode_modeinfo none; c.modes_ptr = (uintptr_t)&none; c.count_modes = 1;
    if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) || !c.count_encoders) return -1;
    struct drm_mode_get_encoder n = { .encoder_id = e[0] }; if (ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &n)) return -1;
    for (unsigned i = 0; i < r.count_crtcs && i < 16; i++) if (n.possible_crtcs >> i & 1) { crtc = a[i]; conn = hdmi; return 0; }
    return -1;
}

static int screen(int lines) {
    static const int m240[4] = { 240, 244, 247, 262 }, m288[4] = { 288, 291, 294, 312 }, m480[4] = { 480, 488, 494, 525 }, m576[4] = { 576, 581, 586, 625 }, h60[4] = { 720, 723, 785, 858 }, h50[4] = { 720, 724, 788, 864 };
    int two = lines > 300; fast = lines == 240 || lines == 480; const int *v = lines == 240 ? m240 : lines == 480 ? m480 : lines == 576 ? m576 : m288, *h = fast ? h60 : h50;
    settle(); uint32_t old_fb[3], old_handle[3]; memcpy(old_fb, fb, sizeof old_fb); memcpy(old_handle, handle, sizeof old_handle);
    for (int i = 0; i < 3; i++) {
        if (map[i]) { munmap(map[i], mapsize[i]); map[i] = 0; }
        struct drm_mode_create_dumb d = { .height = lines, .width = 720, .bpp = 32 };
        if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &d)) return -1;
        struct drm_mode_fb_cmd f = { .width = 720, .height = lines, .pitch = d.pitch, .bpp = 32, .depth = 24, .handle = d.handle };
        struct drm_mode_map_dumb o = { .handle = d.handle };
        if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &f) || ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &o)) return -1;
        map[i] = mmap(0, d.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, o.offset);
        if (map[i] == MAP_FAILED) return -1;
        memset(map[i], 0, d.size); fb[i] = f.fb_id; pitch[i] = d.pitch; mapsize[i] = d.size; handle[i] = d.handle;
    }
    struct drm_mode_modeinfo m = { .clock = 13500, .hdisplay = h[0], .hsync_start = h[1], .hsync_end = h[2], .htotal = h[3], .vdisplay = v[0], .vsync_start = v[1], .vsync_end = v[2], .vtotal = v[3],
                                   .flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC | (two ? DRM_MODE_FLAG_INTERLACE : 0) };
    double line = 13.5e6 / m.htotal, pics = line / m.vtotal * (two ? 2 : 1);
    if (hdmi) {                                           /* a flat TV: the usual 1920 x 1080, with the page made larger by the display unit (ui/hdmi.py) */
        int f = fast; struct drm_mode_modeinfo w = { .clock = 148500, .hdisplay = 1920, .hsync_start = f ? 2008 : 2448, .hsync_end = f ? 2052 : 2492, .htotal = f ? 2200 : 2640, .vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125, .vrefresh = f ? 60 : 50, .flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC };
        if (wide_screen(&w, lines)) return -1;
        goto set;
    }
    if (line < 15500 || line > 15800 || pics < 49 || pics > 61) return -1;                    /* anything else could harm the tube */
    struct drm_mode_crtc s = { .set_connectors_ptr = (uintptr_t)&conn, .count_connectors = 1, .crtc_id = crtc, .fb_id = fb[0], .mode_valid = 1, .mode = m };
    if (ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &s)) return -1;
set:
    if (!hw.type) for (int i = 0; i < 3; i++) if (old_fb[i]) { ioctl(fd, DRM_IOCTL_MODE_RMFB, &old_fb[i]); struct drm_mode_destroy_dumb k = { .handle = old_handle[i] }; ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &k); }
    H = lines; back = 1; front = 0; pend = ready = -1; last_flip = 0; return 0;
}

static int open_screen(void) {
    fd = open(card, O_RDWR | O_CLOEXEC); if (fd < 0) return -1;
    for (int i = 0; i < 40 && ioctl(fd, DRM_IOCTL_SET_MASTER, 0); i++) usleep(50000);
    if (getenv("TVMISU_HDMI") && (hdmi = atoi(getenv("TVMISU_HDMI")))) return find_socket();
    struct drm_mode_card_res r = { 0 }; uint32_t a[4], b[4];
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r) || r.count_crtcs != 1 || r.count_connectors != 1) return -1;
    memset(&r, 0, sizeof r); r.crtc_id_ptr = (uintptr_t)a; r.connector_id_ptr = (uintptr_t)b; r.count_crtcs = r.count_connectors = 1;
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r)) return -1;
    crtc = a[0]; conn = b[0]; return 0;
}

struct word { int w, h; uint8_t *px; } said, word_[7]; static int said_for;     /* 0 saved, 1 loaded, 2 nothing, 3 to 6 disc 1 to 4 */
static void say(int i) { said = word_[i]; said_for = 80; }
static void load_words(void) {
    static const char *n[7] = { "saved", "loaded", "nothing", "disc1", "disc2", "disc3", "disc4" };
    for (int i = 0; i < 7; i++) {
        char p[512]; int32_t s[2]; snprintf(p, sizeof p, "%s/%s", words, n[i]); FILE *f = fopen(p, "rb"); if (!f) continue;
        if (fread(s, 4, 2, f) == 2 && s[0] > 0 && s[0] <= 720 && s[1] > 0 && s[1] <= 100 && (word_[i].px = malloc(s[0] * s[1] * 4)) && fread(word_[i].px, 4, s[0] * s[1], f) == (size_t)(s[0] * s[1])) word_[i].w = s[0], word_[i].h = s[1];
        fclose(f);
    }
}

static inline uint32_t rgb(const uint8_t *line, unsigned x) {
    if (format == 1) return ((const uint32_t *)line)[x] & 0xffffff;
    uint32_t v = ((const uint16_t *)line)[x], r, g, b;
    if (format == 2) { r = v >> 11; g = v >> 5 & 63; b = v & 31; g = g << 2 | g >> 4; } else { r = v >> 10 & 31; g = v >> 5 & 31; b = v & 31; g = g << 3 | g >> 2; }
    return (r << 3 | r >> 2) << 16 | g << 8 | (b << 3 | b >> 2);
}
static inline uint32_t blend(uint32_t a, uint32_t b, unsigned k) {      /* k/256 of b */
    uint32_t rb = ((a & 0xff00ff) * (256 - k) + (b & 0xff00ff) * k) >> 8 & 0xff00ff, g = ((a & 0xff00) * (256 - k) + (b & 0xff00) * k) >> 8 & 0xff00; return rb | g;
}

static void words_on(void) {                              /* "Saved" and so on over the picture */
    if (said_for <= 0 || !said.px) return;
    said_for--; int x0 = (720 - said.w) / 2, y0 = H - H / 8 - said.h * (H > 300 ? 2 : 1);
    for (int y = 0; y < said.h * (H > 300 ? 2 : 1); y++) for (int x = 0; x < said.w; x++) {
        const uint8_t *s = said.px + (y / (H > 300 ? 2 : 1) * said.w + x) * 4; uint32_t *d = (uint32_t *)(map[back] + (size_t)(y0 + y) * pitch[back]) + x0 + x;
        *d = blend(*d, s[0] | s[1] << 8 | (uint32_t)s[2] << 16, s[3] + (s[3] >> 7));
    }
}

/* ---- OpenGL ES: the core draws into a texture; that is copied by the graphics unit straight into the memory the screen shows */
typedef unsigned GLu; typedef int GLi; enum { FB = 0x8D40, FB_READ = 0x8CA8, FB_DRAW = 0x8CA9, TEX = 0x0DE1, RB = 0x8D41 };
static struct {
    void (*GenFramebuffers)(GLi, GLu *), (*BindFramebuffer)(GLu, GLu), (*GenTextures)(GLi, GLu *), (*DeleteTextures)(GLi, const GLu *), (*BindTexture)(GLu, GLu), (*TexParameteri)(GLu, GLu, GLi), (*TexStorage2D)(GLu, GLi, GLu, GLi, GLi),
        (*GenRenderbuffers)(GLi, GLu *), (*BindRenderbuffer)(GLu, GLu), (*RenderbufferStorage)(GLu, GLu, GLi, GLi), (*FramebufferRenderbuffer)(GLu, GLu, GLu, GLu), (*FramebufferTexture2D)(GLu, GLu, GLu, GLu, GLi),
        (*BlitFramebuffer)(GLi, GLi, GLi, GLi, GLi, GLi, GLi, GLi, GLu, GLu), (*ClearColor)(float, float, float, float), (*Clear)(GLu), (*Finish)(void), (*GetIntegerv)(GLu, GLi *), (*GetFloatv)(GLu, float *), (*Enable)(GLu), (*Disable)(GLu),
        (*ColorMask)(uint8_t, uint8_t, uint8_t, uint8_t), (*GetBooleanv)(GLu, uint8_t *), (*EGLImageTargetTexture2DOES)(GLu, void *);
    GLu (*CheckFramebufferStatus)(GLu); uint8_t (*IsEnabled)(GLu); const char *(*GetString)(GLu);
} g;
static void *(*egl_proc)(const char *), *(*egl_image)(void *, void *, unsigned, void *, const int *), *egl_dpy, *egl_ctx, *gles; static GLu core_fb, core_tex, core_rb, out_fb[3], out_tex[3]; static double gpu; static unsigned gpu_n;
static void *proc(const char *n) { void *p = gles ? dlsym(gles, n) : 0; return p ? p : egl_proc(n); }
static uintptr_t core_target(void) { return core_fb; }
static int gl_open(void) {
    void *e = dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL), *b = dlopen("libgbm.so.1", RTLD_NOW | RTLD_GLOBAL); gles = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL); if (!e || !b || !gles) return -1;
    void *(*gbm)(int) = dlsym(b, "gbm_create_device"); *(void **)&egl_proc = dlsym(e, "eglGetProcAddress"); int f = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC); void *dev = f < 0 ? 0 : gbm(f); if (!dev) return -1;
    void *(*display)(unsigned, void *, const intptr_t *) = dlsym(e, "eglGetPlatformDisplay"), *(*context)(void *, void *, void *, const int *) = dlsym(e, "eglCreateContext");
    unsigned (*init)(void *, int *, int *) = dlsym(e, "eglInitialize"), (*api)(unsigned) = dlsym(e, "eglBindAPI"), (*current)(void *, void *, void *, void *) = dlsym(e, "eglMakeCurrent");
    int want[] = { 0x3098, 3, 0x30FB, 1, 0x3038 };
    if (!(egl_dpy = display(0x31D7, dev, 0)) || !init(egl_dpy, 0, 0) || !api(0x30A0) || !(egl_ctx = context(egl_dpy, 0, 0, want)) || !current(egl_dpy, 0, 0, egl_ctx)) return -1;
    *(void **)&egl_image = egl_proc("eglCreateImageKHR");
#define G(f) if (!(*(void **)&g.f = proc("gl" #f))) { fprintf(stderr, "no gl" #f "\n"); return -1; }
    G(GenFramebuffers) G(BindFramebuffer) G(GenTextures) G(DeleteTextures) G(BindTexture) G(TexParameteri) G(TexStorage2D) G(GenRenderbuffers) G(BindRenderbuffer) G(RenderbufferStorage) G(FramebufferRenderbuffer) G(FramebufferTexture2D)
    G(BlitFramebuffer) G(ClearColor) G(Clear) G(Finish) G(GetIntegerv) G(GetFloatv) G(Enable) G(Disable) G(ColorMask) G(GetBooleanv) G(EGLImageTargetTexture2DOES) G(CheckFramebufferStatus) G(IsEnabled) G(GetString)
    fprintf(stderr, "%s, %s\n", g.GetString(0x1F01), g.GetString(0x1F02)); return egl_image ? 0 : -1;
}
static int gl_target(int w, int h) {
    g.GenTextures(1, &core_tex); g.BindTexture(TEX, core_tex); g.TexStorage2D(TEX, 1, 0x8058, w, h); g.TexParameteri(TEX, 0x2801, 0x2600); g.TexParameteri(TEX, 0x2800, 0x2600); g.BindTexture(TEX, 0);
    g.GenRenderbuffers(1, &core_rb); g.BindRenderbuffer(RB, core_rb); g.RenderbufferStorage(RB, 0x88F0, w, h); g.BindRenderbuffer(RB, 0);
    g.GenFramebuffers(1, &core_fb); g.BindFramebuffer(FB, core_fb); g.FramebufferTexture2D(FB, 0x8CE0, TEX, core_tex, 0); g.FramebufferRenderbuffer(FB, 0x821A, RB, core_rb);
    int ok = g.CheckFramebufferStatus(FB) == 0x8CD5; g.ClearColor(0, 0, 0, 1); g.Clear(0x4500); g.BindFramebuffer(FB, 0); return ok ? 0 : -1;
}
static int gl_screen(void) {                              /* after every change of the mode: the two pictures of the screen as targets */
    GLi was; g.GetIntegerv(0x8CA6, &was); if (!out_fb[0]) g.GenFramebuffers(3, out_fb); else g.DeleteTextures(3, out_tex);
    for (int i = 0; i < 3; i++) {
        struct drm_prime_handle h = { .handle = handle[i], .flags = DRM_CLOEXEC | DRM_RDWR }; if (ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &h)) return -1;
        int a[] = { 0x3057, 720, 0x3056, H, 0x3271, 0x34325258 /* XR24 */, 0x3272, h.fd, 0x3273, 0, 0x3274, (int)pitch[i], 0x3038 }; void *im = egl_image(egl_dpy, 0, 0x3270, 0, a); close(h.fd); if (!im) return -1;
        g.GenTextures(1, &out_tex[i]); g.BindTexture(TEX, out_tex[i]); g.EGLImageTargetTexture2DOES(TEX, im); g.BindTexture(TEX, 0); g.BindFramebuffer(FB, out_fb[i]); g.FramebufferTexture2D(FB, 0x8CE0, TEX, out_tex[i], 0);
        if (g.CheckFramebufferStatus(FB) != 0x8CD5) return -1;
    }
    g.BindFramebuffer(FB, was); return 0;
}
static void gl_video(int w, int h) {
    double t = now(); GLi rd, dr; uint8_t cut_ = g.IsEnabled(0x0C11), mask[4]; float col[4]; g.GetIntegerv(0x8CAA, &rd); g.GetIntegerv(0x8CA6, &dr); g.GetBooleanv(0x0C23, mask); g.GetFloatv(0x0C22, col);
    if (cut_) g.Disable(0x0C11); g.ColorMask(1, 1, 1, 1); g.ClearColor(0, 0, 0, 1);
    g.BindFramebuffer(FB_DRAW, out_fb[back]); g.Clear(0x4000); g.BindFramebuffer(FB_READ, core_fb);
    int ow = w >= 600 && w <= 720 ? w : 640, oh = h <= H ? h : H, x = (720 - ow) / 2, y = (H - oh) / 2; if (h <= H / 2) oh = h * 2, y = (H - oh) / 2;       /* 640 points at 13.5 MHz are the console's own */
    g.BlitFramebuffer(0, 0, w, h, x, hw.bottom ? y + oh : y, x + ow, hw.bottom ? y : y + oh, 0x4000, ow == w && oh == h ? 0x2600 : 0x2601); g.Finish();
    g.BindFramebuffer(FB_READ, rd); g.BindFramebuffer(FB_DRAW, dr); if (cut_) g.Enable(0x0C11); g.ColorMask(mask[0], mask[1], mask[2], mask[3]); g.ClearColor(col[0], col[1], col[2], col[3]); gpu += now() - t; gpu_n++;
}
#ifdef BLIND
#define OUT_NEXT 0
#else
#define OUT_NEXT &e
#endif
/* ---- Vulkan: the only way in which the Dreamcast core sorts see-through surfaces point by point, as the console does */
struct vimage { VkImageView view; VkImageLayout layout; VkImageViewCreateInfo info; };                       /* libretro's Vulkan interface, version 5 */
struct viface { int type; unsigned version; void *handle; VkInstance inst; VkPhysicalDevice gpu; VkDevice dev; PFN_vkGetDeviceProcAddr dproc; PFN_vkGetInstanceProcAddr iproc; VkQueue queue; unsigned family;
    void (*set_image)(void *, const struct vimage *, uint32_t, const VkSemaphore *, uint32_t); uint32_t (*index)(void *), (*mask)(void *); void (*commands)(void *, uint32_t, const VkCommandBuffer *), (*wait)(void *), (*lock)(void *), (*unlock)(void *), (*signal)(void *, VkSemaphore); };
struct vcontext { VkPhysicalDevice gpu; VkDevice dev; VkQueue queue; uint32_t family; VkQueue show; uint32_t show_family; };
struct vtalk { int type; unsigned version; const VkApplicationInfo *(*app)(void); bool (*create)(struct vcontext *, VkInstance, VkPhysicalDevice, VkSurfaceKHR, PFN_vkGetInstanceProcAddr, const char **, unsigned, const char **, unsigned, const VkPhysicalDeviceFeatures *); void (*destroy)(void); };
#define VK_FUNCS(F) F(GetDeviceQueue) F(CreateCommandPool) F(AllocateCommandBuffers) F(ResetCommandBuffer) F(BeginCommandBuffer) F(EndCommandBuffer) F(CreateFence) F(WaitForFences) F(GetFenceStatus) F(ResetFences) F(QueueSubmit) F(CreateImage) F(GetImageMemoryRequirements) F(AllocateMemory) F(FreeMemory) F(BindImageMemory) \
    F(CreateBuffer) F(DestroyBuffer) F(DestroyImage) F(GetBufferMemoryRequirements) F(BindBufferMemory) F(MapMemory) F(CmdPipelineBarrier) F(CmdBlitImage) F(CmdClearColorImage) F(CmdCopyImageToBuffer) F(GetMemoryFdPropertiesKHR) F(DeviceWaitIdle)
#define F(n) static PFN_vk##n v##n;
VK_FUNCS(F)
#undef F
static PFN_vkGetInstanceProcAddr viproc; static struct viface vi; static struct vtalk *vtalk_; static struct vcontext vc; static struct vimage core_im; static pthread_mutex_t vlock_ = PTHREAD_MUTEX_INITIALIZER;
static VkImage mid; static VkDeviceMemory mid_m, out_m[3]; static VkBuffer out_b[3]; static VkCommandBuffer vcmds[3], vcmd; static VkFence vfences[3]; static int turn, last_ = 0; static VkPhysicalDeviceMemoryProperties vmem;
static void v_image(void *h, const struct vimage *i, uint32_t n, const VkSemaphore *s, uint32_t q) { (void)h; (void)n; (void)s; (void)q; core_im = *i; }
static uint32_t v_index(void *h) { (void)h; return turn; }
static uint32_t v_mask(void *h) { (void)h; return 7; }
static void v_commands(void *h, uint32_t n, const VkCommandBuffer *b) { (void)h; (void)n; (void)b; }
static void v_wait(void *h) { (void)h; vWaitForFences(vc.dev, 1, &vfences[turn], 1, 1000000000); }
static void v_lock(void *h) { (void)h; pthread_mutex_lock(&vlock_); }
static void v_unlock(void *h) { (void)h; pthread_mutex_unlock(&vlock_); }
static void v_signal(void *h, VkSemaphore s) { (void)h; (void)s; }
static int vk_open(void) {                                /* 0 when there is a graphics unit for it */
    const char *drv = "/usr/share/vulkan/icd.d/broadcom_icd.json"; if (access(drv, R_OK)) return -1;
    setenv("VK_DRIVER_FILES", drv, 1); void *l = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_GLOBAL); if (!l || !(viproc = (PFN_vkGetInstanceProcAddr)dlsym(l, "vkGetInstanceProcAddr"))) return -1; return 0;
}
static uint32_t v_type(uint32_t bits, VkMemoryPropertyFlags w) { for (uint32_t i = 0; i < vmem.memoryTypeCount; i++) if (bits >> i & 1 && (vmem.memoryTypes[i].propertyFlags & w) == w) return i; for (uint32_t i = 0; i < 32; i++) if (bits >> i & 1) return i; return 0; }
static PFN_vkCreateDevice make_dev;
static const char *share[] = { "VK_KHR_external_memory", "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf" };
static VKAPI_ATTR VkResult VKAPI_CALL v_make(VkPhysicalDevice g, const VkDeviceCreateInfo *c, const VkAllocationCallbacks *a, VkDevice *d) {      /* the core forgets what we need to reach the screen */
    const char *e[64]; uint32_t n = 0; for (; n < c->enabledExtensionCount && n < 60; n++) e[n] = c->ppEnabledExtensionNames[n];
    for (int i = 0; i < 3; i++) { uint32_t k = 0; while (k < n && strcmp(e[k], share[i])) k++; if (k == n) e[n++] = share[i]; }
    VkDeviceCreateInfo m = *c; m.enabledExtensionCount = n; m.ppEnabledExtensionNames = e; return make_dev(g, &m, a, d);
}
/* The PlayStation 2 core draws shadows and the like object by object: first a small helping picture of exactly the place that changes, then the object itself, for which the whole picture is
   loaded and stored again. Our graphics unit works in tiles, so that costs most of its time. We stand between the two and give it only the place that changes. The core stays as it is. */
static bool trim; static atomic_bool drop; static atomic_uint helped; struct pass { VkRenderPass h; bool keeps, helper; }; static struct pass passes[512]; static atomic_int npass;
#define TRIMMED(F) F(CreateRenderPass) F(CmdBeginRenderPass) F(CmdEndRenderPass) F(CmdDraw) F(CmdDrawIndexed) F(CmdCopyImage)
#define F(n) static PFN_vk##n o_##n;
TRIMMED(F)
#undef F
static __thread struct { VkRect2D place; VkExtent2D of; bool known, small, helper, waits, leave; int draws; VkRenderPassBeginInfo whole; VkSubpassContents how; } trim_;
static struct pass *pass_of(VkRenderPass h) { int n = atomic_load(&npass); for (int i = n - 1; i >= 0; i--) if (passes[i].h == h) return passes + i; return 0; }
static VKAPI_ATTR VkResult VKAPI_CALL t_CreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *c, const VkAllocationCallbacks *a, VkRenderPass *o) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER; VkResult r = o_CreateRenderPass(d, c, a, o); if (r) return r;
    struct pass p = { *o, c->attachmentCount > 0, c->attachmentCount && c->pAttachments[0].format == VK_FORMAT_R32_SFLOAT }; for (uint32_t i = 0; i < c->attachmentCount; i++) if (c->pAttachments[i].loadOp != VK_ATTACHMENT_LOAD_OP_LOAD || c->pAttachments[i].storeOp != VK_ATTACHMENT_STORE_OP_STORE) p.keeps = false;
    pthread_mutex_lock(&one); int n = atomic_load(&npass); if (n < 512) { passes[n] = p; atomic_store(&npass, n + 1); } pthread_mutex_unlock(&one); return r;
}
static VKAPI_ATTR void VKAPI_CALL t_CmdBeginRenderPass(VkCommandBuffer b, const VkRenderPassBeginInfo *i, VkSubpassContents how) {
    struct pass *p = pass_of(i->renderPass); trim_.small = false; trim_.draws = 0;
    if (p && p->helper) { trim_.place = i->renderArea; trim_.known = true; atomic_fetch_add(&helped, 1); trim_.leave = drop; if (trim_.leave) { trim_.helper = true; return; } }
    else {
        VkRect2D a = trim_.place, w = i->renderArea;
        if (trim_.known && p && p->keeps && !i->pNext && !w.offset.x && !w.offset.y && a.extent.width && a.extent.height && a.offset.x + a.extent.width <= w.extent.width && a.offset.y + a.extent.height <= w.extent.height) {
            VkRenderPassBeginInfo s = *i; int x0 = a.offset.x & ~63, y0 = a.offset.y & ~63; uint32_t x1 = (a.offset.x + a.extent.width + 63) & ~63u, y1 = (a.offset.y + a.extent.height + 63) & ~63u;      /* whole tiles */
            if (x1 > w.extent.width) x1 = w.extent.width; if (y1 > w.extent.height) y1 = w.extent.height;
            s.renderArea = (VkRect2D){ { x0, y0 }, { x1 - x0, y1 - y0 } }; trim_.whole = *i; trim_.whole.pClearValues = 0; trim_.whole.clearValueCount = 0; trim_.how = how; trim_.small = true; trim_.known = false; if (trim_.leave) { trim_.waits = true; return; } o_CmdBeginRenderPass(b, &s, how); return;
        }
        trim_.known = false;
    }
    o_CmdBeginRenderPass(b, i, how);
}
static bool more(VkCommandBuffer b) {                      /* false: this one is left out */
    if (trim_.helper) return false;
    if (trim_.waits) { if (trim_.leave) { trim_.leave = false; return false; } trim_.waits = trim_.small = false; o_CmdBeginRenderPass(b, &trim_.whole, trim_.how); return true; }
    if (trim_.small && trim_.draws++) { trim_.small = false; o_CmdEndRenderPass(b); o_CmdBeginRenderPass(b, &trim_.whole, trim_.how); }      /* the place is only known for the first object */
    return true;
}
static VKAPI_ATTR void VKAPI_CALL t_CmdEndRenderPass(VkCommandBuffer b) { bool none = trim_.helper || trim_.waits; trim_.small = trim_.helper = trim_.waits = false; if (!none) o_CmdEndRenderPass(b); }
static VKAPI_ATTR void VKAPI_CALL t_CmdDraw(VkCommandBuffer b, uint32_t n, uint32_t i, uint32_t v, uint32_t f) { if (more(b)) o_CmdDraw(b, n, i, v, f); }
static VKAPI_ATTR void VKAPI_CALL t_CmdDrawIndexed(VkCommandBuffer b, uint32_t n, uint32_t i, uint32_t x, int32_t v, uint32_t f) { if (more(b)) o_CmdDrawIndexed(b, n, i, x, v, f); }
static VKAPI_ATTR void VKAPI_CALL t_CmdCopyImage(VkCommandBuffer b, VkImage x, VkImageLayout l, VkImage y, VkImageLayout m, uint32_t n, const VkImageCopy *r) {      /* the place is copied so that the object can see what lies under it */
    if (n == 1 && r->srcOffset.x == r->dstOffset.x && r->srcOffset.y == r->dstOffset.y) { trim_.place = (VkRect2D){ { r->srcOffset.x, r->srcOffset.y }, { r->extent.width, r->extent.height } }; trim_.known = true; } else trim_.known = false;
    o_CmdCopyImage(b, x, l, y, m, n, r);
}
static void *trimmed(const char *n, void *f) {
#define F(x) if (f && !strcmp(n, "vk" #x)) { o_##x = (PFN_vk##x)f; return (void *)t_##x; }
    TRIMMED(F)
#undef F
    return f;
}
static PFN_vkGetDeviceProcAddr o_dproc; static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL t_dproc(VkDevice d, const char *n) { return (PFN_vkVoidFunction)trimmed(n, (void *)o_dproc(d, n)); }
static PFN_vkGetInstanceProcAddr o_iproc; static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL t_iproc(VkInstance i, const char *n) { void *f = (void *)o_iproc(i, n); if (f && !strcmp(n, "vkGetDeviceProcAddr")) { o_dproc = (PFN_vkGetDeviceProcAddr)f; return (PFN_vkVoidFunction)t_dproc; } return (PFN_vkVoidFunction)trimmed(n, f); }
__attribute__((visibility("default"))) void *dlsym(void *restrict h, const char *restrict n) {      /* the core asks the system itself for its functions; this one is found first (-rdynamic) */
    static void *(*real)(void *, const char *); if (!real) real = (void *(*)(void *, const char *))dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34"); void *f = real(h, n);
    if (!trim || !f || strncmp(n, "vk", 2)) return f;
    if (!strcmp(n, "vkGetInstanceProcAddr")) { o_iproc = (PFN_vkGetInstanceProcAddr)f; return (void *)t_iproc; }
    if (!strcmp(n, "vkGetDeviceProcAddr")) { o_dproc = (PFN_vkGetDeviceProcAddr)f; return (void *)t_dproc; }
    return trimmed(n, f);
}
/* The graphics driver takes and gives back the same pieces of memory hundreds of times a picture. Opening one costs far more than using it, so an opened piece stays open until the driver
   really throws it away (its own store of pieces keeps them). Only for pieces of the graphics unit (v3d). */
#include <sys/ioctl.h>
#include <sys/mman.h>
struct v3d_map { uint32_t handle, flags; uint64_t offset; }; struct gem_close { uint32_t handle, pad; };
#define V3D_MMAP_BO _IOWR('d', 0x43, struct v3d_map)
#define GEM_CLOSE_ _IOW('d', 0x09, struct gem_close)
#define PIECES 65536
static struct piece { void *at; size_t len; uint64_t offset; int fd; bool open; } *piece; static uint32_t slot[PIECES * 2]; static pthread_mutex_t pieces = PTHREAD_MUTEX_INITIALIZER; static bool hold; static atomic_ulong saved, opened;
static uint32_t slot_of(const void *p) { return (uint32_t)((uintptr_t)p >> 12) * 2654435761u >> 15; }          /* 17 bits: address -> handle, nearest free place after it */
static uint32_t *find_slot(const void *p) { uint32_t i = slot_of(p); for (int k = 0; k < 64; k++, i = (i + 1) & (PIECES * 2 - 1)) if (slot[i] && slot[i] != ~0u && piece[slot[i]].at == p) return slot + i; return 0; }
static void put_slot(const void *p, uint32_t h) { uint32_t i = slot_of(p); for (int k = 0; k < 64; k++, i = (i + 1) & (PIECES * 2 - 1)) if (!slot[i] || slot[i] == ~0u) { slot[i] = h; return; } }
static __thread uint32_t asked; static __thread uint64_t asked_at;
static int real_munmap(void *a, size_t n) { return syscall(SYS_munmap, a, n); }
__attribute__((visibility("default"))) int drmIoctl(int fd, unsigned long what, void *arg) {
    if (hold && what == GEM_CLOSE_) {
        uint32_t h = ((struct gem_close *)arg)->handle; pthread_mutex_lock(&pieces);
        if (h < PIECES && piece[h].at && piece[h].fd == fd) { uint32_t *s = find_slot(piece[h].at); if (s) *s = ~0u; if (!piece[h].open) real_munmap(piece[h].at, piece[h].len); piece[h].at = 0; } pthread_mutex_unlock(&pieces);
    }
    int r; do r = ioctl(fd, what, arg); while (r == -1 && (errno == EINTR || errno == EAGAIN));
    if (hold && !r && what == V3D_MMAP_BO) { asked = ((struct v3d_map *)arg)->handle; asked_at = ((struct v3d_map *)arg)->offset; } return r;
}
__attribute__((visibility("default"))) void *mmap64(void *a, size_t n, int prot, int flags, int fd, off64_t off) {
    uint32_t h = asked; bool ours = hold && !a && fd >= 0 && h && h < PIECES && (uint64_t)off == asked_at && prot == (PROT_READ | PROT_WRITE) && flags == MAP_SHARED; asked = 0;
    if (ours) { pthread_mutex_lock(&pieces); struct piece *p = piece + h; if (p->at && !p->open && p->fd == fd && p->offset == (uint64_t)off && p->len == n) { p->open = true; void *at = p->at; pthread_mutex_unlock(&pieces); atomic_fetch_add(&saved, 1); return at; } pthread_mutex_unlock(&pieces); }
    void *at = (void *)syscall(SYS_mmap, a, n, prot, flags, fd, off);
    if (ours && at != MAP_FAILED) { atomic_fetch_add(&opened, 1); pthread_mutex_lock(&pieces); if (!piece[h].at) { piece[h] = (struct piece){ at, n, off, fd, true }; put_slot(at, h); if (!find_slot(at)) piece[h].at = 0; } pthread_mutex_unlock(&pieces); }
    return at;
}
__attribute__((visibility("default"))) int munmap(void *a, size_t n) {
    if (hold) { pthread_mutex_lock(&pieces); uint32_t *s = find_slot(a); if (s) { struct piece *p = piece + *s; if (p->open && p->len == n) { p->open = false; pthread_mutex_unlock(&pieces); return 0; } } pthread_mutex_unlock(&pieces); }
    return real_munmap(a, n);
}
static void hold_pieces(void) { piece = calloc(PIECES, sizeof *piece); if (!piece) return; setenv("V3DV_MAX_BO_CACHE_SIZE", "256", 0); hold = true; }
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL v_proc(VkInstance i, const char *n) { PFN_vkVoidFunction f = viproc(i, n); if (f && !strcmp(n, "vkCreateDevice")) { make_dev = (PFN_vkCreateDevice)f; return (PFN_vkVoidFunction)v_make; } return f; }
static int vk_device(void) {                              /* the core makes the device itself, with what it needs */
    if (!vtalk_ || !vtalk_->create) return -1;
    VkApplicationInfo own = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Tvmisu", .apiVersion = VK_API_VERSION_1_1 }; const VkApplicationInfo *a = vtalk_->app ? vtalk_->app() : 0;
    VkInstanceCreateInfo ic = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = a ? a : &own }; VkInstance in;
    if (((PFN_vkCreateInstance)viproc(0, "vkCreateInstance"))(&ic, 0, &in)) return -1;
    VkPhysicalDevice g; uint32_t one = 1; if (((PFN_vkEnumeratePhysicalDevices)viproc(in, "vkEnumeratePhysicalDevices"))(in, &one, &g) < 0 || !one) return -1;
    ((PFN_vkGetPhysicalDeviceMemoryProperties)viproc(in, "vkGetPhysicalDeviceMemoryProperties"))(g, &vmem);
    VkPhysicalDeviceFeatures none = { 0 };
    if (!vtalk_->create(&vc, in, g, 0, v_proc, share, 3, 0, 0, &none)) return -1;
    PFN_vkGetDeviceProcAddr dp = (PFN_vkGetDeviceProcAddr)viproc(in, "vkGetDeviceProcAddr");
#define F(n) if (!(v##n = (PFN_vk##n)dp(vc.dev, "vk" #n))) { fprintf(stderr, "no vk" #n "\n"); return -1; }
    VK_FUNCS(F)
#undef F
    vi = (struct viface){ 0, 5, &vi, in, vc.gpu, vc.dev, dp, v_proc, vc.queue, vc.family, v_image, v_index, v_mask, v_commands, v_wait, v_lock, v_unlock, v_signal };
    VkCommandPoolCreateInfo pc = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = vc.family }; VkCommandPool pool; if (vCreateCommandPool(vc.dev, &pc, 0, &pool)) return -1;
    VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 3 }; VkFenceCreateInfo fc = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
    fprintf(stderr, "Vulkan\n"); for (int i = 0; i < 3; i++) if (vCreateFence(vc.dev, &fc, 0, &vfences[i])) return -1; return vAllocateCommandBuffers(vc.dev, &ca, vcmds) ? -1 : 0;
}
static int vk_screen(void) {                              /* the two pictures of the screen as places to copy to */
    vDeviceWaitIdle(vc.dev); if (mid) { vDestroyImage(vc.dev, mid, 0); vFreeMemory(vc.dev, mid_m, 0); for (int i = 0; i < 3; i++) { vDestroyBuffer(vc.dev, out_b[i], 0); vFreeMemory(vc.dev, out_m[i], 0); } }
    VkImageCreateInfo c = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM, .extent = { 720, H, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = 1, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements r; if (vCreateImage(vc.dev, &c, 0, &mid)) return -1; vGetImageMemoryRequirements(vc.dev, mid, &r);
    VkMemoryAllocateInfo a = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = v_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) }; if (vAllocateMemory(vc.dev, &a, 0, &mid_m) || vBindImageMemory(vc.dev, mid, mid_m, 0)) return -1;
    for (int i = 0; i < 3; i++) {
        VkExternalMemoryBufferCreateInfo e = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
        VkBufferCreateInfo b = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = OUT_NEXT, .size = mapsize[i], .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT }; (void)e; if (vCreateBuffer(vc.dev, &b, 0, &out_b[i])) return -1; vGetBufferMemoryRequirements(vc.dev, out_b[i], &r);
#ifdef BLIND
        VkMemoryAllocateInfo m = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = v_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) }; if (vAllocateMemory(vc.dev, &m, 0, &out_m[i]) || vMapMemory(vc.dev, out_m[i], 0, VK_WHOLE_SIZE, 0, (void **)&map[i])) return -1;
#else
        struct drm_prime_handle h = { .handle = handle[i], .flags = DRM_CLOEXEC | DRM_RDWR }; if (ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &h)) return -1;
        VkMemoryFdPropertiesKHR q = { VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR }; if (vGetMemoryFdPropertiesKHR(vc.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, h.fd, &q)) return -1;
        VkImportMemoryFdInfoKHR f = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = h.fd };
        VkMemoryAllocateInfo m = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &f, .allocationSize = r.size > mapsize[i] ? r.size : mapsize[i], .memoryTypeIndex = v_type(r.memoryTypeBits & q.memoryTypeBits, 0) }; if (vAllocateMemory(vc.dev, &m, 0, &out_m[i])) return -1;
#endif
        if (vBindBufferMemory(vc.dev, out_b[i], out_m[i], 0)) return -1;
    }
    return 0;
}
static void v_turn(VkImage im, VkImageLayout a, VkImageLayout b) {
    VkImageMemoryBarrier m = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = a, .newLayout = b, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im, .subresourceRange = { 1, 0, 1, 0, 1 } };
    vCmdPipelineBarrier(vcmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, &m);
}
static void vk_video(int w, int h) {                      /* the graphics unit works on while the game goes on; at most one picture is on its way */
    if (pend >= 0) { vWaitForFences(vc.dev, 1, &vfences[last_], 1, 1000000000); ready = pend; pend = -1; }
    for (back = 0; back == front || back == ready; back++) ;
    VkImage im = core_im.info.image; if (!im) return; double t = now(); int ow = w >= 600 && w <= 720 ? w : 640, oh = h <= H ? h : H, x, y; if (h <= H / 2) oh = h * 2; x = (720 - ow) / 2; y = (H - oh) / 2;
    VkCommandBufferBeginInfo b = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; vcmd = vcmds[turn]; vWaitForFences(vc.dev, 1, &vfences[turn], 1, 1000000000); vResetCommandBuffer(vcmd, 0); vBeginCommandBuffer(vcmd, &b);
    v_turn(im, core_im.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); v_turn(mid, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue black = { .float32 = { 0, 0, 0, 1 } }; VkImageSubresourceRange all = { 1, 0, 1, 0, 1 }; vCmdClearColorImage(vcmd, mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all); v_turn(mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit q = { { 1, 0, 0, 1 }, { { 0, 0, 0 }, { w, h, 1 } }, { 1, 0, 0, 1 }, { { x, y, 0 }, { x + ow, y + oh, 1 } } }; vCmdBlitImage(vcmd, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &q, ow == w && oh == h ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    v_turn(im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, core_im.layout); v_turn(mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c = { .bufferRowLength = pitch[back] / 4, .imageSubresource = { 1, 0, 0, 1 }, .imageExtent = { 720, H, 1 } }; vCmdCopyImageToBuffer(vcmd, mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out_b[back], 1, &c); vEndCommandBuffer(vcmd);
    VkSubmitInfo s = { VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &vcmd }; vResetFences(vc.dev, 1, &vfences[turn]); v_lock(0); int bad = vQueueSubmit(vc.queue, 1, &s, vfences[turn]); v_unlock(0); if (!bad) { pend = back; last_ = turn; turn = (turn + 1) % 3; } gpu += now() - t; gpu_n++;
}
static int hw_screen(void) { return hw.type == 6 ? vk_screen() : gl_screen(); }
static int tall;                                           /* a PlayStation game that draws 480 lines, mostly menus: shown interlaced, as the console does */
static bool disc;                                         /* the game is on a disc: it waits for a drive now and then */
static double game_fps, game_rate; static void beat_of(double fps, double r); static unsigned long swaps;
static int want(double fps) { int hz = fps < 55 ? 50 : 60; return hw.type || tall ? hz == 50 ? 576 : 480 : hz == 50 ? 288 : 240; }

static bool drew;
static void video(const void *data, unsigned w, unsigned h, size_t p) {
    if (!data) return;
    settle();
    if (data == (void *)-1) { if (hw.type) { if (hw.type == 6) { vk_video(w, h); return; } gl_video(w, h); words_on(); drew = true; } return; }
    if (disc && H) {
        static int other; int t = h > 300; other = t != tall ? other + 1 : 0;      /* not for a single picture: the change takes the TV a moment */
        if (other > (frame < 5 ? 0 : 12)) { tall = t; other = 0; swaps++; fprintf(stderr, "picture %u: %u lines\n", frame, h); if (screen(want(game_fps))) { leave = 2; return; } beat_of(game_fps, game_rate); }
    }
    if (w != cut_w) {                                     /* each of our points shows exactly the part of the console's points that it covers */
        for (int x = 0; x < WIDE; x++) {
            double a = (double)x * w / WIDE, b = (double)(x + 1) * w / WIDE; unsigned i = a, j = b - 1e-9; if (j >= w) j = w - 1;
            cut[x].a = i; cut[x].b = j; cut[x].k = i == j ? 0 : (uint16_t)((b - j) / (b - a) * 256 + .5);
        }
        cut_w = w;
    }
    int twice = h > (unsigned)H + 16, half = H > 300 && h <= 300, lines = twice ? h / 2 : half ? h * 2 : h, skip = lines > H ? (lines - H) / 2 : 0, top = lines < H ? (H - lines) / 2 : 0; if (lines > H) lines = H;
    static uint32_t row[720]; uint32_t *in = malloc((w + 1) * 4); if (!in) return;
    for (int y = 0; y < H; y++) {
        uint8_t *out = map[back] + (size_t)y * pitch[back];
        if (y < top || y >= top + lines) { memset(out, 0, 2880); continue; }
        int q = y - top + skip; if (half) q /= 2; const uint8_t *l = (const uint8_t *)data + (size_t)(twice ? q * 2 : q) * p;
        for (unsigned x = 0; x < w; x++) in[x] = rgb(l, x);
        if (twice) for (unsigned x = 0; x < w; x++) in[x] = blend(in[x], rgb(l + p, x), 128);
        for (int x = 0; x < WIDE; x++) row[LEFT + x] = cut[x].k ? blend(in[cut[x].a], in[cut[x].b], cut[x].k) : in[cut[x].a];
        memcpy(out, row, 2880);
    }
    free(in);
    words_on();
    drew = true;
}
static void newest(void) {                                /* which picture comes next */
    if (hw.type == 6) {
        if (pend >= 0 && vGetFenceStatus(vc.dev, vfences[last_]) == VK_SUCCESS) { ready = pend; pend = -1; }
        if (ready >= 0) { back = ready; ready = -1; words_on(); drew = true; }
    }
    if (drew) front = back;
}
static void flip(void) {                                  /* shows the new picture, or the last one again, and waits for the TV's beat */
    newest();
    struct drm_mode_crtc_page_flip f = { .crtc_id = crtc, .fb_id = fb[front], .flags = DRM_MODE_PAGE_FLIP_EVENT };
    settle(); if (!ioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &f)) waiting = 1; else usleep(16000);
    if (drew) back = (front + 1) % 3;
    drew = false; settle();
}

/* ---- sound: made a little faster or slower so that it always fits the picture */
static long spare = 2400; static void *pcm; static double rate = 48000, at; static int16_t past[8]; static int16_t outbuf[32768]; static int outn; static unsigned long gaps;
static int (*a_open)(void **, const char *, int, int), (*a_set)(void *, int, int, unsigned, unsigned, int, unsigned), (*a_recover)(void *, int, int), (*a_drop)(void *);
static long (*a_write)(void *, const void *, unsigned long); static int (*a_delay)(void *, long *), (*a_state)(void *), (*a_start)(void *);
/* what the console does itself: a Neo Geo 59.19, a PlayStation 59.83. One step is one picture of the TV, so the sound is stretched by the same hair. */
static void beat_of(double fps, double r) { game_fps = fps; game_rate = r; double tv = hdmi ? fast ? 60 : 50 : H == 480 ? 13.5e6 / 858 / 262.5 : H == 576 ? 50 : H == 240 ? 13.5e6 / 858 / 262 : H == 288 ? 13.5e6 / 864 / 312 : fps; rate = !hw.type && tv / fps > .95 && tv / fps < 1.05 ? r * tv / fps : r; }
static void open_sound(void) {
    void *l = dlopen("libasound.so.2", RTLD_NOW); if (!l) return;
    a_open = dlsym(l, "snd_pcm_open"); a_set = dlsym(l, "snd_pcm_set_params"); a_recover = dlsym(l, "snd_pcm_recover"); a_write = dlsym(l, "snd_pcm_writei"); a_delay = dlsym(l, "snd_pcm_delay"); a_drop = dlsym(l, "snd_pcm_drop"); a_state = dlsym(l, "snd_pcm_state"); a_start = dlsym(l, "snd_pcm_start");
    for (int i = 0; i < 20 && a_open(&pcm, hdmi ? "flat_tv" : "scart", 0, 1); i++) { pcm = 0; usleep(50000); }
    int far = hw.type || disc; if (far) spare = 4320;     /* a longer step of a console with discs must not be heard */
    if (pcm && a_set(pcm, 2, 3, 2, 48000, 1, far ? 170000 : 80000)) { spare = 2400; if (a_set(pcm, 2, 3, 2, 48000, 1, 80000)) pcm = 0; }
    if (pcm) { static int16_t quiet[2 * 4320]; a_write(pcm, quiet, spare); }
}
/* Games differ in loudness, too: a quiet one is lifted slowly, by 9 dB at the most, never lowered; a peak is caught at once. Silence does not count. */
static float lift = 1, press_ = 1;
static void even(int16_t *p) {
    static double sum, mean; static int n; double l = p[0] / 32768., r = p[1] / 32768.; sum += l * l + r * r;
    if (++n == 4800) {                                    /* every tenth of a second */
        double e = sum / 9600; n = 0; sum = 0;
        if (e > 1e-5) { mean = !mean ? e : mean + (e - mean) * (e > mean ? .03 : .01); double want = sqrt(.0126 / mean); want = want < 1 ? 1 : want > 2.8 ? 2.8 : want; lift *= want > lift ? fmin(1.012, want / lift) : fmax(.96, want / lift); }
    }
    double top = fmax(fabs(l), fabs(r)) * lift; press_ += (1 - press_) * .0001f; if (top * press_ > .89) press_ = .89 / top;
    for (int i = 0; i < 2; i++) p[i] = (int16_t)(p[i] * (double)lift * press_);
}
/* A game that is too slow makes too little sound. Then the sound is drawn out without changing its pitch: pieces of 10 ms are laid over each other where they fit best. */
static bool slowly; static double speed = 1; static int16_t raw[2 * 48000], tail_[2 * 480]; static int rawn; static double rawp; static bool tailed;
static void stretch(long d) {
    while (d + outn < spare && outn < 15000) {
        int p = (int)rawp, o = 0; if (p + 240 + 960 > rawn) break;
        if (tailed) {
            double most = -1e30; int from = p < 240 ? -p : -240;
            for (int fine = 0; fine < 2; fine++) { int a = fine ? o - 3 : from, b = fine ? o + 3 : 240, st = fine ? 1 : 4; if (a < from) a = from; if (b > 240) b = 240;
                for (int k = a; k <= b; k += st) { double c = 0, e = 1; const int16_t *q = raw + (p + k) * 2; for (int i = 0; i < 480; i += 3) { double u = tail_[i * 2] + tail_[i * 2 + 1], v = q[i * 2] + q[i * 2 + 1]; c += u * v; e += v * v; } c = c / sqrt(e); if (c > most) most = c, o = k; } }
        }
        const int16_t *q = raw + (p + o) * 2;
        for (int i = 0; i < 480; i++) for (int ch = 0; ch < 2; ch++) { double k = (i + .5) / 480; outbuf[(outn + i) * 2 + ch] = tailed ? (int16_t)(tail_[i * 2 + ch] * (1 - k) + q[i * 2 + ch] * k) : q[i * 2 + ch]; }
        memcpy(tail_, q + 960, sizeof tail_); tailed = true; outn += 480;
        double fill = rawn - rawp - 1200, off = (fill - 1200) / 1200, k = speed > .985 && fabs(off) < .8 ? 1 : speed * (1 + .15 * (off > 1 ? 1 : off < -1 ? -1 : off)); rawp += 480 * (k < .35 ? .35 : k > 1.08 ? 1.08 : k);
    }
    int gone = (int)rawp - 240; if (gone > 0) { if (gone > rawn) gone = rawn; memmove(raw, raw + gone * 2, (size_t)(rawn - gone) * 4); rawn -= gone; rawp -= gone; }
}
static void sample(int16_t l, int16_t r, double step) {
    memmove(past, past + 2, 12); past[6] = l; past[7] = r;
    int16_t *to = slowly ? raw : outbuf; int *n = slowly ? &rawn : &outn, room = slowly ? 47000 : 16000;
    for (; at < 1 && *n < room; at += step) for (int ch = 0; ch < 2; ch++) {
        double a = past[ch], b = past[2 + ch], d = past[4 + ch], e = past[6 + ch], t = at;
        double v = b + .5 * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a)));
        to[*n * 2 + ch] = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; if (ch) even(to + (*n)++ * 2);
    }
    at -= 1;
}
static double step_now(void) { if (slowly) return rate / 48000; long d = 0; if (pcm && a_delay(pcm, &d) < 0) d = spare; double off = (d + outn - spare) / (double)spare; off = off > 1 ? 1 : off < -1 ? -1 : off; return rate / 48000 * (1 + off * .006); }
static unsigned long heard;                                /* sound pictures the core has made: the only honest clock of the game */
static size_t audio(const int16_t *d, size_t n) { heard += n; double s = step_now(); for (size_t i = 0; i < n; i++) sample(d[i * 2], d[i * 2 + 1], s); return n; }
static void audio1(int16_t l, int16_t r) { static double s; static unsigned f = -1; if (f != frame) { f = frame; s = step_now(); } heard++; sample(l, r, s); }
static void push(void) {
    if (!pcm) { outn = 0; return; }
    if (slowly) { long d = 0; stretch(a_delay(pcm, &d) < 0 ? 0 : d); }
    int done = 0;
    while (done < outn) {
        long n = a_write(pcm, outbuf + done * 2, outn - done);
        if (n == -EAGAIN) break;
        if (n < 0) { gaps++; if (a_recover(pcm, (int)n, 1) < 0) break; static int16_t quiet[2 * 4320]; a_write(pcm, quiet, spare); continue; }
        done += n;
    }
    if (done && a_state(pcm) == 2) a_start(pcm);          /* after a break (loading, saving) ALSA would wait for a full store; drawn-out sound never fills it, so it stayed silent for good */
    memmove(outbuf, outbuf + done * 2, (outn - done) * 4); outn -= done; if (outn > 8000) outn = 0;
}

/* ---- controllers: positions as on the SNES pad, whatever is printed on the buttons */
enum { B, Y, SELECT, START, UP, DOWN, LEFT_, RIGHT, A, X, L1, R1, L2, R2, L3, R3 };
static struct pad { int fd, port; char path[32]; uint32_t held, hat, stick; int16_t v[8]; int le; struct { int lo, hi; } ax[8]; } pads[8];
static uint32_t port_[2]; static int16_t axis[2][8]; static double looked;
static unsigned shock;                                    /* the core's number for a PlayStation pad with sticks */
static bool sticks[2];                                    /* the game has switched them on; otherwise the left stick acts as the cross */
static int code_of(int k) {
    switch (k) {
    case BTN_SOUTH: case BTN_TRIGGER: case KEY_X: return B;   case BTN_EAST: case BTN_THUMB: case KEY_C: return A;
    case BTN_NORTH: case BTN_THUMB2: case KEY_S: return Y;    case BTN_WEST: case BTN_TOP: case KEY_D: return X;
    case BTN_TL: case BTN_TOP2: case KEY_A: return L1;        case BTN_TR: case BTN_PINKIE: case KEY_F: return R1;
    case BTN_TL2: case BTN_BASE: return L2;                   case BTN_TR2: case BTN_BASE2: return R2;
    case BTN_THUMBL: return L3;                               case BTN_THUMBR: return R3;
    case BTN_SELECT: case BTN_BASE3: case KEY_BACKSPACE: return SELECT; case BTN_START: case BTN_BASE4: case KEY_ENTER: return START;
    case BTN_DPAD_UP: case KEY_UP: return UP;                 case BTN_DPAD_DOWN: case KEY_DOWN: return DOWN;
    case BTN_DPAD_LEFT: case KEY_LEFT: return LEFT_;          case BTN_DPAD_RIGHT: case KEY_RIGHT: return RIGHT;
    } return -1;
}
static void look(void) {
    static struct timespec seen; struct stat s; if (now() < looked) return; looked = now() + 1;       /* only when something was plugged in: opening devices takes time */
    if (stat("/dev/input", &s) || (s.st_mtim.tv_sec == seen.tv_sec && s.st_mtim.tv_nsec == seen.tv_nsec)) return;
    if (seen.tv_sec) usleep(100000);                      /* a new device needs a moment until it may be opened */
    seen = s.st_mtim;
    DIR *d = opendir("/dev/input"); struct dirent *e; if (!d) return;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5) || strlen(e->d_name) > 12) continue;
        char path[32]; snprintf(path, sizeof path, "/dev/input/%.12s", e->d_name); int free_ = -1, have = 0;
        for (int i = 0; i < 8; i++) { if (!pads[i].path[0]) { if (free_ < 0) free_ = i; } else if (!strcmp(pads[i].path, path)) have = 1; }
        if (have || free_ < 0) continue;
        int f = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC); if (f < 0) continue;
        uint8_t keys[KEY_MAX / 8 + 1] = { 0 }; ioctl(f, EVIOCGBIT(EV_KEY, sizeof keys), keys);
#define HAS(k) (keys[(k) / 8] >> (k) % 8 & 1)
        int pad = HAS(BTN_SOUTH) || HAS(BTN_TRIGGER); if (!pad && !HAS(KEY_ENTER)) { close(f); continue; }
        struct pad *p = &pads[free_]; memset(p, 0, sizeof *p); p->fd = f; strcpy(p->path, path); struct input_absinfo gas; p->le = !ioctl(f, EVIOCGABS(ABS_GAS), &gas) && gas.maximum > gas.minimum;       /* Xbox over Bluetooth: triggers on other axes, the right stick on theirs */
        const int ax[8] = { ABS_X, ABS_Y, ABS_HAT0X, ABS_HAT0Y, p->le ? ABS_BRAKE : ABS_Z, p->le ? ABS_GAS : ABS_RZ, p->le ? ABS_Z : ABS_RX, p->le ? ABS_RZ : ABS_RY };
        if (pad) { int one = 0; for (int i = 0; i < 8; i++) if (i != free_ && pads[i].path[0] && pads[i].port == 1) one = 1; p->port = one ? 2 : 1;       /* player one is who started the game (TVMISU_PAD), else the first controller */
            const char *first = getenv("TVMISU_PAD"); if (first && *first && !access(first, F_OK) && !one) p->port = strcmp(first, path) ? 2 : 1;
           
            for (int i = 0; i < 8; i++) { struct input_absinfo a; if (!ioctl(f, EVIOCGABS(ax[i]), &a) && a.maximum > a.minimum) { p->ax[i].lo = a.minimum; p->ax[i].hi = a.maximum; } } }
    }
    closedir(d);
}
static void read_pads(void) {
    look(); port_[0] = port_[1] = 0; memset(axis, 0, sizeof axis);
    for (int i = 0; i < 8; i++) {
        struct pad *p = &pads[i]; if (!p->path[0]) continue; struct input_event e; ssize_t n;
        while ((n = read(p->fd, &e, sizeof e)) == sizeof e) {
            if (e.type == EV_KEY) { int k = code_of(e.code); if (k >= 0) p->held = e.value ? p->held | 1u << k : p->held & ~(1u << k); }
            else if (e.type == EV_ABS) {
                int j = e.code == ABS_X ? 0 : e.code == ABS_Y ? 1 : e.code == ABS_HAT0X ? 2 : e.code == ABS_HAT0Y ? 3 : e.code == (p->le ? ABS_BRAKE : ABS_Z) ? 4 : e.code == (p->le ? ABS_GAS : ABS_RZ) ? 5 : e.code == (p->le ? ABS_Z : ABS_RX) ? 6 : e.code == (p->le ? ABS_RZ : ABS_RY) ? 7 : -1; if (j < 0 || p->ax[j].hi == p->ax[j].lo) continue;
                double v = (double)(e.value - p->ax[j].lo) / (p->ax[j].hi - p->ax[j].lo) * 2 - 1; p->v[j] = (int16_t)(v * 32767); uint32_t *w = j < 2 ? &p->stick : &p->hat;
                if (j >= 6) continue;
                if (j >= 4) { uint32_t b = 1u << (j == 4 ? L2 : R2); p->hat = v > .2 ? p->hat | b : p->hat & ~b; continue; }
                uint32_t lo = 1u << (j % 2 ? UP : LEFT_), hi = 1u << (j % 2 ? DOWN : RIGHT); *w &= ~(lo | hi); if (v < -.45) *w |= lo; if (v > .45) *w |= hi;
            }
        }
        if (n < 0 && errno != EAGAIN) { close(p->fd); memset(p, 0, sizeof *p); looked = 0; continue; }
        port_[p->port == 2] |= p->held | p->hat | (hw.type || sticks[p->port == 2] ? 0 : p->stick);
        if (p->port) for (int j = 0; j < 8; j++) { int16_t v = j < 4 || j > 5 ? p->v[j] : p->ax[j].hi == p->ax[j].lo ? 0 : p->v[j] / 2 + 16384; if (abs(v) > abs(axis[p->port == 2][j])) axis[p->port == 2][j] = v; }
    }
}
static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port < 2 && (device & 255) == 5) {                /* the two sticks; pressing triggers little by little */
        if (index < 2 && id < 2) { int v = axis[port][index * 6 + id]; return shock && abs(v) < 2600 ? 0 : v; }      /* a stick at rest is never quite in the middle */
        if (index == 2 && id < 16) { int full = port_[port] >> id & 1; return (id == L2 || id == R2) && axis[port][id == L2 ? 4 : 5] > 800 ? axis[port][id == L2 ? 4 : 5] : full ? 32767 : 0; }
        return 0;
    }
    return port < 2 && (device & 255) == 1 && id < 16 ? port_[port] >> id & 1 : 0; }
static void poll_none(void) {}

/* ---- keeping */
static void path_of(char *p, const char *end) { snprintf(p, 1024, "%s/%s%s", saves, name, end); }
static int keep(const char *end, const void *d, size_t n) {
    char p[1024], q[1040]; path_of(p, end); snprintf(q, sizeof q, "%s.new", p); FILE *f = fopen(q, "wb"); if (!f) return -1;
    int bad = fwrite(d, 1, n, f) != n; bad |= fflush(f) || fsync(fileno(f)); bad |= fclose(f); if (bad) { unlink(q); return -1; } return rename(q, p);
}
static void *fetch(const char *end, size_t *n) {
    char p[1024]; path_of(p, end); FILE *f = fopen(p, "rb"); if (!f) return 0; struct stat s; void *d = 0;
    if (!fstat(fileno(f), &s) && s.st_size > 0 && s.st_size < 256 << 20 && (d = malloc(s.st_size)) && fread(d, 1, s.st_size, f) != (size_t)s.st_size) { free(d); d = 0; } *n = d ? s.st_size : 0; fclose(f); return d;
}
/* the card can take a tenth of a second, so it is written beside the running game */
struct job { char end[8]; void *d; size_t n; }; static pthread_t writer; static int writing;
static void *work(void *a) { struct job *j = a; if (keep(j->end, j->d, j->n)) fprintf(stderr, "saving failed\n"); free(j->d); free(j); return 0; }
static void written(void) { if (writing) pthread_join(writer, 0); writing = 0; }
static int later(const char *end, const void *d, size_t n) {
    struct job *j = calloc(1, sizeof *j); if (!j || !(j->d = malloc(n))) { free(j); return 0; }
    memcpy(j->d, d, n); j->n = n; strcpy(j->end, end); written(); writing = !pthread_create(&writer, 0, work, j); if (!writing) work(j); return 1;
}
/* A state does not say which disc was in the drive: that is kept beside it, in NAME.auto.disc or NAME.state.disc */
static int door;                                           /* pictures until the lid closes again */
static void lid(void) { if (door) { door = 0; discs.eject(false); } }
static int many(void) { return discs.set && discs.index && discs.count && discs.count() > 1; }
static FILE *disc_file(const char *end, const char *how) { char p[4096]; snprintf(p, sizeof p, "%s/%s%s.disc", saves, name, end); return fopen(p, how); }
static void insert(unsigned i) { if (discs.eject(true) && discs.set(i)) fprintf(stderr, "disc %u of %u again\n", i + 1, discs.count()); discs.eject(false); }
static int store(const char *end) {
    lid(); size_t n = c.state(); void *d = n ? calloc(1, n) : 0; int ok = d && c.store(d, n) && later(end, d, n); free(d);
    if (ok && many()) { FILE *f = disc_file(end, "w"); if (f) { fprintf(f, "%u\n", discs.index()); fclose(f); } }
    return ok; }
static int restore(const char *end) {
    lid(); written(); size_t n; void *d = fetch(end, &n); unsigned i; FILE *f = d && many() ? disc_file(end, "r") : 0;
    if (f) { if (fscanf(f, "%u", &i) == 1 && i < discs.count() && i != discs.index()) insert(i); fclose(f); }
    int ok = d && c.fetch(d, n); free(d); return ok; }
/* Only the game knows whether the sticks are on. Beetle PSX writes it into a state, by name: one byte for each pad. That takes 5 ms, so not often and not when the game itself needs the time. */
static void ask_sticks(double busy) {
    static uint8_t *d; static size_t size; static double next; if (!shock || hw.type || busy > .008 || now() < next) return; next = now() + 3;
    size_t n = c.state(); if (!n) return; if (n != size) { free(d); d = malloc(n); size = d ? n : 0; if (d) memset(d, 1, n); } if (!d || !c.store(d, n)) return;
    static const char word[] = "\x11self->analog_mode"; const uint8_t *p = d, *end = d + n;
    for (int i = 0; i < 2 && (p = memmem(p, end - p, word, 18)) && p + 23 <= end; i++, p += 18) { if (sticks[i] != (p[22] == 1)) fprintf(stderr, "picture %u: sticks of player %d %s\n", frame, i + 1, p[22] == 1 ? "on" : "off"); sticks[i] = p[22] == 1; }
}
static uint32_t sum(const uint8_t *d, size_t n) { uint32_t h = 2166136261u; for (size_t i = 0; i < n; i++) h = (h ^ d[i]) * 16777619u; return h; }
static void battery(void) {                               /* what the cartridge itself saves */
    static uint32_t was; static int first = 1; uint8_t *m = c.mem(0); size_t n = c.msize(0); if (!m || !n) return;
    uint32_t h = sum(m, n); if (!first && h != was) later(".srm", m, n); was = h; first = 0;
}

struct var { const char *key, *value; };
static struct var vars[400]; static int nvars;
static const struct var mine[] = { { "internal_resolution", "640x480" }, { "psx_internal_resolution", "1x(native)" }, { "psx_cd_access_method", "async" }, { "psx_analog_toggle", "enabled" }, { "GPU_Renderer", "Software" }, { "cable_type", "TV (RGB)" }, { "broadcast", "NTSC" }, { "threaded_rendering", "disabled" }, { "enable_dsp", "enabled" }, { "alpha_sorting", "per-triangle (normal)" },
    { "gdrom_fast_loading", "disabled" }, { "region", "USA" }, { "language", "English" }, { "hle_bios", "disabled" }, { "anisotropic_filtering", "off" }, { "per_content_vmus", "VMU A1" }, { "show_vmu_screen_settings", "disabled" }, { "emulate_bba", "disabled" }, { "upnp", "disabled" }, { "dcnet", "disabled" }, { "network_output", "disabled" } };
/* Games whose see-through surfaces are only right when sorted point by point. That costs the graphics unit a lot: games with 60 pictures a second become slow (Dead or Alive 2: 93 %). */
static bool by_point(void) { static const char *const l[] = { "shenmue" }; for (unsigned i = 0; i < sizeof l / sizeof *l; i++) if (name && strcasestr(name, l[i])) return hw.type == 6 || !hw.type; return false; }
/* PlayStation 2: many games ask too much of the Pi's graphics unit and would run in slow motion. Then the picture is made simpler, and if that is not enough the game is told
   that it has less time: it leaves pictures out and keeps its tempo. Not with games that draw 60 a second: most of them move one step per picture and would go in slow motion with the right
   music (seen in the fight clock of Dead or Alive 2). The step is kept for the game (NAME.pace). */
static int pace = -1, pace_slow; static bool pace_new; static int light;      /* light: the small helping steps (faint shadows) are left out */
static FILE *pace_file(const char *how) { char p[4096]; snprintf(p, sizeof p, "%s/%s.pace", saves, name); return fopen(p, how); }
static void set_pace(int n) {
    static const char *const skip[] = { "disabled", "disabled", "moderate", "maximum" }; pace = n;
    for (int i = 0; i < nvars; i++) { if (!strcmp(vars[i].key, "armsx2_blending_accuracy")) vars[i].value = n ? "Minimum" : "Basic"; if (!strcmp(vars[i].key, "armsx2_ee_cycle_skip")) vars[i].value = skip[n]; }
}
static void find_pace(void) { int n = 0; for (int i = 0; i < nvars; i++) if (!strcmp(vars[i].key, "armsx2_ee_cycle_skip")) { FILE *f = pace_file("r"); if (f) { if (fscanf(f, "%d %d", &n, &light) < 1 || n < 0 || n > 3) n = 0; fclose(f); if (light) drop = true; } set_pace(n); return; } }
static void keep_pace(double tempo, double own) {         /* asked once a second; own: pictures the game drew */
    static unsigned was_; unsigned h = atomic_load(&helped); double each = own > 1 ? (h - was_) / own : 0; was_ = h; bool can = pace > 0 && !light && trim && each > 8;
    if (pace < 0 || (!can && (pace > 2 || (pace && own / tempo > 36)))) return;
    if (tempo > .93) { if (pace_slow > 0) pace_slow--; return; }
    if (tempo < .2 || own < 8 || ++pace_slow < 3) return;            /* nothing at all is a loading disc, not a slow picture */
    if (can) { light = 1; drop = true; } else { set_pace(pace + 1); pace_new = true; } pace_slow = -3; fprintf(stderr, "too slow (%.2f): step %d%s\n", tempo, pace, light ? ", light" : ""); FILE *f = pace_file("w"); if (f) { fprintf(f, "%d %d\n", pace, light); fclose(f); }
}
static void take_vars(const struct var *v) {              /* "What it is; first|second": the first is the usual one */
    for (nvars = 0; v->key && nvars < 400; v++) {
        const char *l = strchr(v->value, ';'); if (!l) continue; for (l++; *l == ' '; l++) ;
        size_t n = strcspn(l, "|"); const char *pick = 0;
        for (unsigned i = 0; i < sizeof mine / sizeof *mine; i++) { const char *u = strchr(v->key, '_'); if (u && !strcmp(u + 1, mine[i].key)) pick = mine[i].value; }
        if (strstr(v->key, "_alpha_sorting") && by_point() && strstr(l, "per-pixel")) pick = "per-pixel (accurate)";
        if (!strcmp(v->key, "armsx2_bios")) { const char *q = strstr(l, "e-20"); if (q) { while (q > l && q[-1] != '|') q--; pick = strndup(q, strcspn(q, "|")); } }      /* the European one speaks English; every one plays all games */
        { const char *u = strrchr(v->key, '-'); if (u && !strcmp(u, "-Free_play")) pick = "On"; }      /* Neo Geo: nobody has coins at home, Start is enough */
        if (pick) { size_t k = strlen(pick); const char *q = l; while (q && (strncmp(q, pick, k) || (q[k] && q[k] != '|'))) { q = strchr(q, '|'); if (q) q++; } if (!q) { fprintf(stderr, "%s has no %s: %s\n", v->key, pick, l); pick = 0; } }
        vars[nvars].key = strdup(v->key); vars[nvars++].value = pick ? pick : strndup(l, n);
    }
    find_pace();
}
#include <stdarg.h>
static void tell(unsigned level, const char *f, ...) { if (level < 2 && !getenv("TVMISU_LOUD")) return; va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); }

static const char *roomy(int i, const char *s) { static char p[2][4096]; snprintf(p[i], sizeof p[i], "%s", s); return p[i]; }      /* FinalBurn Neo copies 260 letters, however short the path is */
static bool env(unsigned cmd, void *d) {
    switch (cmd & 0xffff) {
    case 3: *(bool *)d = true; return true;               /* a picture may be repeated */
    case 9: { const char *e = getenv("TVMISU_SYSTEM"); *(const char **)d = roomy(0, e && *e ? e : saves); return true; }
    case 31: *(const char **)d = roomy(1, saves); return true;
    case 13: memcpy(&discs, d, sizeof discs); return true;
    case 14: { struct hw *h = d; if (h->type == 6) { if (getenv("TVMISU_GL") || vk_open()) return false; hw = *h; return true; } if (h->type != 2 && h->type != 4 && h->type != 5) return false; if (!egl_ctx && gl_open()) { fprintf(stderr, "no OpenGL ES\n"); return false; } h->fbo = core_target; h->proc = proc; hw = *h; return true; }
    case 15: { struct var *v = d; for (int i = 0; i < nvars; i++) if (!strcmp(vars[i].key, v->key)) { v->value = vars[i].value; return true; } v->value = 0; return false; }
    case 16: take_vars(d); return true;
    case 27: *(void **)d = tell; return true;
    case 56: *(unsigned *)d = getenv("TVMISU_GL") || vk_open() ? 4 : 6; return true;
    case 43: vtalk_ = d; return true;
    case 41: if (hw.type != 6 || !vi.dev) return false; *(void **)d = &vi; return true;
    case 10: if (*(int *)d < 0 || *(int *)d > 2) return false; format = *(int *)d; return true;
    case 17: *(bool *)d = pace_new; pace_new = false; return true;
    case 32: { struct avinfo *a = d; int w = want(a->t.fps); if (H && w != H && (screen(w) || (hw.type && hw_screen()))) leave = 2; if (H) beat_of(a->t.fps, a->t.rate); return true; }
    case 35: { const struct { const struct { const char *what; unsigned id; } *types; unsigned n; } *k = d; for (unsigned i = 0; k->types && i < k->n; i++) if (k->types[i].what && !strcmp(k->types[i].what, "DualShock")) shock = k->types[i].id; return true; }
    case 37: return true;
    } return false;
}
static void stop(int s) { (void)s; leave = 1; }

/* The processor saves power between two pictures and then needs too long for the next: full speed while a Dreamcast game runs */
static void hurry(int on) {
    for (int i = 0; i < 4; i++) { char p[80]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", i); FILE *f = fopen(p, "w"); if (f) { fputs(on ? "performance" : "ondemand", f); fclose(f); } }
}
/* The system reads 64 MB at once from the drive; a game that jumps about on its disc then waits for more than a second */
static void small_steps(const char *game, int on) {
    static char p[200]; static int old; struct stat t; FILE *f; if (on && old) return;
    if (on && !stat(game, &t)) { snprintf(p, sizeof p, "/sys/dev/block/%u:%u/../queue/read_ahead_kb", major(t.st_dev), minor(t.st_dev)); if ((f = fopen(p, "r"))) { if (fscanf(f, "%d", &old) != 1) old = 0; fclose(f); } }
    if (old && (f = fopen(p, "w"))) { fprintf(f, "%d", on ? 256 : old); fclose(f); }
}
/* The disc is read into memory bit by bit, so that the game does not wait for the drive. Not more than half of the free memory. */
static void read_ahead(const char *p, long long *left) {
    int f = open(p, O_RDONLY | O_CLOEXEC); if (f < 0) return; char *b = malloc(1 << 17); ssize_t n; double t = now();
    while (b && *left > 0 && !leave && (n = read(f, b, 1 << 17)) > 0) { *left -= n; t = now() - t; usleep(t > .1 ? 200000 : 1500 + t * 2e6); t = now(); }      /* a third of the drive's time at most, the rest is the game's */
    free(b); close(f);
}
static void *disc_ahead(void *game) {
    char line[4096], dir[4096]; snprintf(line, sizeof line, "%s", (char *)game); setpriority(PRIO_PROCESS, syscall(SYS_gettid), 19);
    long long left = 0; FILE *f = fopen("/proc/meminfo", "r"); if (f) { char l[200]; long long k; while (fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %lld", &k) == 1) left = k * 512; fclose(f); }
    const char *e = strrchr(line, '.');
    if (e && !strcasecmp(e, ".m3u")) { unsigned want = many() ? discs.index() : 0; f = fopen(line, "r"); line[0] = 0; char l[4096]; for (unsigned i = 0; f && fgets(l, sizeof l, f); i++) if (i == want) { l[strcspn(l, "\r\n")] = 0; strcpy(line, l); } if (f) fclose(f); e = strrchr(line, '.'); }
    if (!e) return 0;
    small_steps(line, 1);
    if (strcasecmp(e, ".gdi") && strcasecmp(e, ".cue")) { read_ahead(line, &left); return 0; }
    snprintf(dir, sizeof dir, "%s", line); char *q = strrchr(dir, '/'); if (!q) return 0; *q = 0; DIR *d = opendir(dir); struct dirent *x;
    while (d && (x = readdir(d))) { const char *z = strrchr(x->d_name, '.'); if (x->d_name[0] != '.' && z && (!strcasecmp(z, ".bin") || !strcasecmp(z, ".raw") || !strcasecmp(z, ".iso"))) { snprintf(line, sizeof line, "%s/%s", dir, x->d_name); read_ahead(line, &left); } }
    if (d) closedir(d); return 0;
}

int main(int n, char **v) {
    if (n < 7) { fprintf(stderr, "tvmisu-play CARD CORE GAME SAVES NAME WORDS [resume]\n"); return 2; }
    card = v[1]; saves = v[4]; name = v[5]; words = v[6]; signal(SIGTERM, stop); signal(SIGINT, stop);
    trim = strstr(v[2], "armsx2") && !getenv("NOTRIM"); drop = getenv("DROP") != 0; if (trim && !getenv("NOHOLD")) hold_pieces();
    void *l = dlopen(v[2], RTLD_NOW); if (!l) { fprintf(stderr, "%s\n", dlerror()); return 3; }
#define F(f, s) if (!(*(void **)&c.f = dlsym(l, "retro_" s))) { fprintf(stderr, "core lacks " s "\n"); return 3; }
    F(init, "init") F(deinit, "deinit") F(run, "run") F(reset, "reset") F(unload, "unload_game") F(info, "get_system_info") F(av, "get_system_av_info") F(env, "set_environment") F(video, "set_video_refresh")
    F(audio1, "set_audio_sample") F(audio, "set_audio_sample_batch") F(poll, "set_input_poll") F(input, "set_input_state") F(load, "load_game") F(store, "serialize") F(fetch, "unserialize") F(region, "get_region")
    F(state, "serialize_size") F(msize, "get_memory_size") F(mem, "get_memory_data")
    *(void **)&c.port = dlsym(l, "retro_set_controller_port_device"); c.env(env); c.init(); c.video(video); c.audio1(audio1); c.audio(audio); c.poll(poll_none); c.input(input);
    struct sysinfo_ si = { 0 }; c.info(&si); static char where[4096]; snprintf(where, sizeof where, "%s", v[3]); struct gameinfo g = { .path = where }; void *rom = 0;
    if (!si.full) { FILE *f = fopen(v[3], "rb"); struct stat s; if (!f || fstat(fileno(f), &s) || s.st_size > 64 << 20 || !(rom = malloc(s.st_size)) || fread(rom, 1, s.st_size, f) != (size_t)s.st_size) { fprintf(stderr, "game not readable\n"); return 4; } fclose(f); g.data = rom; g.size = s.st_size; }
    const char *end_ = strrchr(v[3], '.'); disc = end_ && (!strcasecmp(end_, ".cue") || !strcasecmp(end_, ".gdi") || !strcasecmp(end_, ".cdi") || !strcasecmp(end_, ".m3u") || !strcasecmp(end_, ".chd") || !strcasecmp(end_, ".iso") || !strcasecmp(end_, ".pbp"));
    if (disc) {                                           /* before the disc is opened: a file keeps the steps it was opened with */
        char first[4096]; snprintf(first, sizeof first, "%s", v[3]); FILE *f = strcasecmp(end_, ".m3u") ? 0 : fopen(v[3], "r"); if (f) { if (!fgets(first, sizeof first, f)) first[0] = 0; first[strcspn(first, "\r\n")] = 0; fclose(f); } small_steps(first, 1);
    }
    if (!c.load(&g)) { fprintf(stderr, "the core does not take this game\n"); small_steps(0, 0); return 4; }
    struct avinfo av = { 0 }; c.av(&av); rate = av.t.rate;
    size_t sn; void *srm = fetch(".srm", &sn); if (srm && c.mem(0) && sn == c.msize(0)) memcpy(c.mem(0), srm, sn); free(srm); battery();
    if (open_screen() || screen(want(av.t.fps))) { fprintf(stderr, "no screen: %s\n", strerror(errno)); return 5; }
    beat_of(av.t.fps, av.t.rate);
    if (hw.type) {
        if ((hw.type == 6 ? vk_device() : gl_target(av.g.mw > av.g.w ? av.g.mw : av.g.w, av.g.mh > av.g.h ? av.g.mh : av.g.h)) || hw_screen()) { fprintf(stderr, "the graphics unit does not reach the screen\n"); return 5; }
        hw.reset(); if (c.port) for (unsigned i = 0; i < 4; i++) c.port(i, i < 2 ? 1 : 0);
    }
    if (shock && !hw.type && c.port) for (unsigned i = 0; i < 2; i++) c.port(i, shock);
    load_words(); open_sound(); setpriority(PRIO_PROCESS, 0, -10);
    if (n > 7 && !strcmp(v[7], "resume")) { for (int i = 0; i < (hw.type ? 5 : 1); i++) c.run();      /* the PlayStation 2 takes a while to start and refuses a place before that */
        int i = 0, ok = restore(".auto"); for (; !ok && hw.type && i < 600 && !leave; i++) { c.run(); if (i % 10 == 9) ok = restore(".auto"); } if (i) fprintf(stderr, "place %s after %d pictures\n", ok ? "found" : "refused", i); outn = 0; }
    if (disc) { hurry(1); pthread_t t; static char game[4096]; snprintf(game, sizeof game, "%s", v[3]); if (!pthread_create(&t, 0, disc_ahead, game)) pthread_detach(t); }
    uint32_t used = 0; int held = 0; double start = 0, most = 0, all = 0, owed = 0, beat = 0, clock_ = 0; unsigned long told = 0;
    while (!leave) {
        read_pads(); uint32_t *p = &port_[0], S = 1u << SELECT;
        if (*p & S) {                                     /* Select alone reaches the game after a moment, so that the combinations stay out of it */
            held++; uint32_t hit = *p & (1u << R1 | 1u << L1 | 1u << START | (many() ? 1u << RIGHT | 1u << LEFT_ : 0));
            if (hit && !used) {
                used = hit;
                if (hit & 1u << START) leave = 1;
                else if (hit & (1u << RIGHT | 1u << LEFT_)) { unsigned a = discs.count(), i = discs.index(); i = (i + (hit & 1u << RIGHT ? 1 : a - 1)) % a; if (discs.eject(true) && discs.set(i)) { door = 60; fprintf(stderr, "disc %u of %u\n", i + 1, a); say(3 + (i < 4 ? i : 3)); } }
                else if (hit & 1u << R1) say(store(".state") ? 0 : 2); else say(restore(".state") ? 1 : 2);
            }
            if (used || held < 15) *p &= ~S;
        } else { if (held && held < 15 && !used) held = -4; else if (held > 0) held = 0; if (held < 0) { *p |= S; held++; } if (!(*p & used)) used = 0; }
        *p &= ~used; if (door && !--door) discs.eject(false); if (leave) break;
        double t = now(); if (!frame) start = t; if (!hw.type) c.run();
        else {                                            /* Flycast comes back after every picture the game draws: at 30 a second that is two of the TV's. The sound says how much time went by. */
            double t1 = now(); owed += beat ? (t1 - beat) * av.t.fps : 1; beat = t1; if (owed > 4) owed = 4;     /* a step may take longer than one picture of the TV, the next ones make up for it */
            for (int i = 0; i < 6 && owed >= .5 && now() - t < .009; i++) { unsigned long h = heard; c.run(); owed -= (heard - h) / rate * av.t.fps; }
            if (owed < -8) owed = -8;
        }
        ask_sticks(now() - t); push(); t = now() - t; all += t; if (t > most) most = t;
        flip(); frame++;
        if (frame % 600 == 0) battery();
        if (pace >= 0) { static double at_; static unsigned long h_; double u = now(); if (u - at_ >= .25) { if (at_) { double v = (heard - h_) / rate / (u - at_); speed += ((v > 1 ? 1 : v) - speed) * .4; if (frame > 120 && speed < .95 && speed > .2 && !slowly) { slowly = true; fprintf(stderr, "sound is drawn out\n"); } } at_ = u; h_ = heard; } }
        if (pace >= 0) { static double was; static unsigned long had; static unsigned drawn; double u = now(); if (u - was >= 1) { if (was && frame > 300) keep_pace((heard - had) / rate / (u - was), (gpu_n - drawn) / (u - was)); was = u; had = heard; drawn = gpu_n; } }
        if (frame % 300 == 0) { double u = now(); if (clock_) fprintf(stderr, "game speed %.3f\n", (heard - told) / rate / (u - clock_)); clock_ = u; told = heard;
            fprintf(stderr, "%u pictures, %.2f a second, %lu late, sound gaps %lu, work %.1f ms, longest %.1f ms, sound step %.5f, copy %.1f ms, own pictures %u\n", frame, frame / (now() - start), late, gaps, all / frame * 1e3, most * 1e3, step_now(), gpu_n ? gpu / gpu_n * 1e3 : 0, gpu_n); most = 0; }
    }
    const char *dump = getenv("TVMISU_DUMP"); if (dump) { FILE *f = fopen(dump, "wb"); if (f) { fwrite(map[front], 1, (size_t)H * 2880, f); fclose(f); } }     /* for checking without the TV */
    if (disc) { hurry(0); small_steps(0, 0); }
    store(".auto"); battery(); written(); if (pcm) a_drop(pcm);
    if (hw.type == 6) { vDeviceWaitIdle(vc.dev); pend = ready = -1; back = (front + 1) % 3; }
    memset(map[back], 0, mapsize[back]); drew = true; flip();
    fprintf(stderr, "%u pictures, %lu late, sound gaps %lu\n", frame, late, gaps); if (hold) fprintf(stderr, "pieces: %lu opened, %lu kept\n", atomic_load(&opened), atomic_load(&saved)); if (hw.type) { fflush(0); _exit(leave == 2 ? 5 : 0); }      /* cores with threads of their own do not always end cleanly */
    return leave == 2 ? 5 : 0;
}
