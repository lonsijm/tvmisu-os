/* Copyright (C) 2026 Tvmisu. SPDX-License-Identifier: GPL-2.0-or-later */
/* The direct way for films on a flat TV (hdmi.py: way). The Pi's decoder for HEVC writes its pictures straight to the display unit; mpv draws only
   what lies over them. mpv knows nothing of colours on this way, so this small library, loaded into mpv for such films only, adds them:
   - to the change of mode it adds what the TV has to know (HDR, colours of BT.2020, more than 8 bits) and how the display unit reads the film;
     to every later one, when mpv gives the screen back, the ordinary values again;
   - on an HDR screen it translates all that mpv has drawn (subtitles, bar, buttons): white would otherwise be as bright as the sun in the film.
   TVMISU_ON, TVMISU_OFF: "object:property:value,..."; the value "hdr" stands for TVMISU_HDR, the 32 bytes about the film as hex. TVMISU_CURVE: pq or hlg; with a + behind it the quick way for 50 and 60
   pictures a second, for which the exact one is too slow.
   - mpv 0.40 announces a film picture only as large as the part it shows, so "Fill screen" would reach beyond it and be refused: TVMISU_SIZE, "3840x2160", puts that right.
   If the screen does not accept it, mpv ends with 7 and the interface plays the film the old way. Own code; names as in libdrm's and OpenGL's public headers. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define REAL(name) (__typeof__(&name))dlsym(RTLD_NEXT, #name)
#define MODESET 0x400
#define TEST 0x100
#define FLIP 1

int drmModeAtomicAddProperty(void *, uint32_t, uint32_t, uint64_t);
int drmModeAtomicGetCursor(const void *);
void drmModeAtomicSetCursor(void *, int);
int drmModeCreatePropertyBlob(int, const void *, size_t, uint32_t *);

static void note(const char *s, int v) { fprintf(stderr, "direct: %s %d\n", s, v); FILE *f = fopen("/run/tvmisu/direct.log", "a"); if (f) { fprintf(f, "%s %d\n", s, v); fclose(f); } }

static uint32_t about_film(int fd) {
    static uint32_t id; const char *h = getenv("TVMISU_HDR"); unsigned char b[32];
    if (id || !h || strlen(h) != 64) return id;
    for (int i = 0; i < 32; i++) { unsigned v; if (sscanf(h + 2 * i, "%2x", &v) != 1) return 0; b[i] = v; }
    if (drmModeCreatePropertyBlob(fd, b, 32, &id)) id = 0;
    return id;
}

static void add(int fd, void *req, const char *list) {
    while (list && *list) {
        unsigned o, p; char v[24];
        if (sscanf(list, "%u:%u:%23[^,]", &o, &p, v) == 3) drmModeAtomicAddProperty(req, o, p, strcmp(v, "hdr") ? strtoull(v, 0, 10) : about_film(fd));
        list = strchr(list, ','); if (list) list++;
    }
}

int drmModeAddFB2WithModifiers(int fd, uint32_t w, uint32_t h, uint32_t format, const uint32_t handles[4], const uint32_t pitches[4], const uint32_t offsets[4], const uint64_t modifier[4], uint32_t *id, uint32_t flags) {
    static __typeof__(&drmModeAddFB2WithModifiers) real; static unsigned fw, fh; const char *size = getenv("TVMISU_SIZE");
    if (!real) { real = REAL(drmModeAddFB2WithModifiers); if (!size || sscanf(size, "%ux%u", &fw, &fh) != 2) fw = fh = 0; }
    int film = format == 0x30333050 || format == 0x3231564E;                                   /* P030, NV12: what the decoder gives */
    return real(fd, film && w < fw ? fw : w, film && h < fh ? fh : h, format, handles, pitches, offsets, modifier, id, flags);
}

int drmModeAtomicCommit(int fd, void *req, uint32_t flags, void *data) {
    static __typeof__(&drmModeAtomicCommit) real; static int on, bad;
    if (!real) real = REAL(drmModeAtomicCommit);
    int film = !(flags & MODESET) || flags & FLIP;           /* mpv can also set colours of its own together with a picture: then ours stay */
    if (flags & MODESET && !(flags & TEST)) {
        int at = drmModeAtomicGetCursor(req); add(fd, req, getenv(on && !film ? "TVMISU_OFF" : "TVMISU_ON"));
        int r = real(fd, req, flags, data);
        if (r && on) { drmModeAtomicSetCursor(req, at); r = real(fd, req, flags, data); }      /* giving back must work */
        if (!on) { note("mode set:", r); if (r) _exit(7); on = 1; }
        return r;
    }
    int r = real(fd, req, flags, data);
    /* counted over the whole film: after a refusal mpv leaves the film out, and pictures without it are accepted */
    if (r && r != -EBUSY && on && ++bad == 1) note("picture refused:", r);
    if (bad > 40) { note("gives up after", bad); _exit(7); }
    return r;
}

/* ---- what mpv has drawn, in the colours and the brightness of an HDR film: paper white at 203 nits */
typedef unsigned U; typedef int I;
#define GL(ret, name, ...) static ret (*name)(__VA_ARGS__);
#define ALL GL(const char *, glGetString, U) GL(void, glGetIntegerv, U, I *) GL(U, glGetError, void) GL(U, glCreateShader, U) GL(void, glShaderSource, U, I, const char **, const I *) \
    GL(void, glCompileShader, U) GL(U, glCreateProgram, void) GL(void, glAttachShader, U, U) GL(void, glLinkProgram, U) GL(void, glGetProgramiv, U, U, I *) GL(void, glGetShaderInfoLog, U, I, I *, char *) \
    GL(void, glUseProgram, U) GL(void, glGenTextures, I, U *) GL(void, glBindTexture, U, U) GL(void, glTexParameteri, U, U, I) GL(void, glCopyTexImage2D, U, I, U, I, I, I, I, I) \
    GL(void, glCopyTexSubImage2D, U, I, I, I, I, I, I, I) GL(void, glActiveTexture, U) GL(void, glDrawArrays, U, I, I) GL(void, glEnable, U) GL(void, glDisable, U) GL(unsigned char, glIsEnabled, U) \
    GL(void, glViewport, I, I, I, I) GL(void, glBindFramebuffer, U, U) GL(int, glGetUniformLocation, U, const char *) GL(void, glUniform1i, I, I) \
    GL(void, glBlendColor, float, float, float, float) GL(void, glBlendFuncSeparate, U, U, U, U) \
    GL(void, glGenVertexArrays, I, U *) GL(void, glBindVertexArray, U)
ALL
#undef GL
#define GL(ret, name, ...) if (!(name = get(#name))) { note("missing: " #name, 0); return 0; }
void *eglGetProcAddress(const char *);
unsigned eglQuerySurface(void *, void *, int, int *);
unsigned eglSwapBuffers(void *, void *);

static const char *VERT = "out vec2 at; void main() { vec2 p = vec2(gl_VertexID == 1 ? 3. : -1., gl_VertexID == 2 ? 3. : -1.); at = p * .5 + .5; gl_Position = vec4(p, 0., 1.); }";
static const char *FRAG = "in vec2 at; out vec4 o; uniform sampler2D t; uniform int hlg;\n"
    "void main() { vec4 c = texture(t, at); if (c.r + c.g + c.b < .002) { o = vec4(0., 0., 0., c.a); return; }\n"
    " vec3 l = pow(min(c.rgb / c.a, 1.), vec3(2.2)); l = mat3(.6274, .0691, .0164, .3293, .9195, .0880, .0433, .0114, .8956) * l;\n"
    " if (hlg == 1) { l *= .265; l = mix(sqrt(3. * l), .17883277 * log(max(12. * l - .28466892, 1e-4)) + .55991073, step(1. / 12., l)); }\n"
    " else { l = pow(l * .0203, vec3(.15930176)); l = pow((.8359375 + 18.8515625 * l) / (1. + 18.6875 * l), vec3(78.84375));}\n"
    " o = vec4(l * c.a, c.a); }";

static const char *ONES = "in vec2 at; out vec4 o; void main() { o = vec4(1.); }";

static U plain, prog, tex, vao; static I tw, th;
static void *get(const char *n) { void *p = eglGetProcAddress(n); return p ? p : dlsym(RTLD_DEFAULT, n); }
static int prepare(void) {
    ALL
    const char *v = glGetString(0x1F02); int es = v && strstr(v, "OpenGL ES") != 0; I ok = 0, both = 1;
    for (int k = 0; k < 2; k++) {
        U p = glCreateProgram();
        for (int i = 0; i < 2; i++) {
            const char *s[2] = { es ? "#version 300 es\nprecision highp float; precision highp sampler2D;\n" : "#version 140\n", !i ? VERT : k ? ONES : FRAG }; U sh = glCreateShader(i ? 0x8B30 : 0x8B31);
            glShaderSource(sh, 2, s, 0); glCompileShader(sh); char log[400] = ""; glGetShaderInfoLog(sh, 399, 0, log); if (log[0]) fprintf(stderr, "direct: %s\n", log); glAttachShader(p, sh);
        }
        glLinkProgram(p); glGetProgramiv(p, 0x8B82, &ok); both &= ok; if (k) plain = p; else prog = p;
    }
    ok = both; glGenTextures(1, &tex); glGenVertexArrays(1, &vao); note(es ? "colours, ES:" : "colours:", ok);
    return ok;
}

unsigned eglSwapBuffers(void *dpy, void *surface) {
    static __typeof__(&eglSwapBuffers) real; static int state, hlg, quick; int w = 0, h = 0;
    if (!real) real = REAL(eglSwapBuffers);
    if (!state) { const char *c = getenv("TVMISU_CURVE"); hlg = c && !strncmp(c, "hlg", 3); quick = c && strchr(c, '+') != 0; state = c && *c && prepare() ? 1 : -1; }
    if (state == 1 && eglQuerySurface(dpy, surface, 0x3057, &w) && eglQuerySurface(dpy, surface, 0x3056, &h) && w > 0 && h > 0) {
        I view[4], unit, bound, used, array, fb; unsigned char blend = glIsEnabled(0x0BE2), cut = glIsEnabled(0x0C11);
        glGetIntegerv(0x0BA2, view); glGetIntegerv(0x84E0, &unit); glGetIntegerv(0x8B8D, &used); glGetIntegerv(0x85B5, &array); glGetIntegerv(0x8CA6, &fb);
        glBindFramebuffer(0x8D40, 0);
        if (quick) {                                      /* v becomes peak * v * (2 - v), close to the curve, by mixing alone: the picture need not be read back */
            I f[4]; float peak = hlg ? .75f : .58f; glGetIntegerv(0x80C9, f); glGetIntegerv(0x80C8, f + 1); glGetIntegerv(0x80CB, f + 2); glGetIntegerv(0x80CA, f + 3);
            glEnable(0x0BE2); glDisable(0x0C11); glViewport(0, 0, w, h); glUseProgram(plain); glBindVertexArray(vao);
            glBlendFuncSeparate(0x0306, 0x0307, 0, 1); glDrawArrays(4, 0, 3); glBlendColor(peak, peak, peak, 1); glBlendFuncSeparate(0, 0x8001, 0, 1); glDrawArrays(4, 0, 3);
            glBlendFuncSeparate(f[0], f[1], f[2], f[3]); glBindVertexArray(array); glUseProgram(used); glViewport(view[0], view[1], view[2], view[3]); glBindFramebuffer(0x8D40, fb);
            if (!blend) glDisable(0x0BE2);
            if (cut) glEnable(0x0C11);
            return real(dpy, surface);
        }
        glActiveTexture(0x84C0); glGetIntegerv(0x8069, &bound); glBindTexture(0x0DE1, tex);
        if (tw != w || th != h) {
            glCopyTexImage2D(0x0DE1, 0, 0x1908, 0, 0, w, h, 0); tw = w; th = h;
            glTexParameteri(0x0DE1, 0x2801, 0x2600); glTexParameteri(0x0DE1, 0x2800, 0x2600); glTexParameteri(0x0DE1, 0x2802, 0x812F); glTexParameteri(0x0DE1, 0x2803, 0x812F);
        } else glCopyTexSubImage2D(0x0DE1, 0, 0, 0, 0, 0, w, h);
        glDisable(0x0BE2); glDisable(0x0C11); glViewport(0, 0, w, h); glUseProgram(prog); glUniform1i(glGetUniformLocation(prog, "t"), 0); glUniform1i(glGetUniformLocation(prog, "hlg"), hlg);
        glBindVertexArray(vao); glDrawArrays(4, 0, 3);
        glBindVertexArray(array); glUseProgram(used); glBindTexture(0x0DE1, bound); glActiveTexture(unit); glViewport(view[0], view[1], view[2], view[3]); glBindFramebuffer(0x8D40, fb);
        if (blend) glEnable(0x0BE2);
        if (cut) glEnable(0x0C11);
        static int told; U e = glGetError(); if (e && !told) { told = 1; note("drawing:", e); }
    }
    return real(dpy, surface);
}
