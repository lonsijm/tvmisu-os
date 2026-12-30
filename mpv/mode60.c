/* Copyright (C) 2026 Tvmisu. SPDX-License-Identifier: GPL-2.0-or-later */
/* Films with 30 or 60 pictures a second are shown with 480 lines and 60 half pictures. The display driver offers only its start mode;
   this small library, loaded into mpv for such films only, puts the checked 480i60 (same numbers as test/modes.py) in its place.
   Structures as in libdrm's public xf86drmMode.h. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <string.h>
struct mode { uint32_t clock; uint16_t h, hs, he, ht, hskew, v, vs, ve, vt, vscan; uint32_t refresh, flags, type; char name[32]; };
struct connector { uint32_t id, encoder, type, type_id; int connection; uint32_t mm_w, mm_h; int subpixel, count_modes; struct mode *modes; };

struct connector *drmModeGetConnector(int fd, uint32_t id) {
    static struct connector *(*real)(int, uint32_t);
    if (!real) real = (struct connector *(*)(int, uint32_t))dlsym(RTLD_NEXT, "drmModeGetConnector");
    struct connector *c = real ? real(fd, id) : 0;
    if (c && c->count_modes == 1 && c->modes[0].clock == 13500 && c->modes[0].v == 576) {
        struct mode m = { 13500, 720, 723, 785, 858, 0, 480, 488, 494, 525, 0, 60, 2 | 8 | 16, c->modes[0].type, "480i60" };
        c->modes[0] = m;
    }
    return c;
}
