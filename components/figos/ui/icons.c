#define FIG_ICON_PATHS_IMPL
#include "fig_os.h"
#include "icons.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "text.h"

#define SLOTS 24

typedef struct { int16_t id, size; uint32_t tick; fig_text_layer_t l; uint8_t *cov; } slot_t;
static slot_t *slots;           // PSRAM
static uint32_t tick;

typedef struct { float x, y0, y1, dxdy; int dir; } edge_t;

static int cmp_f(const void *a, const void *b) { float d = ((const float *)a)[0] - ((const float *)b)[0]; return d < 0 ? -1 : d > 0; }

/// Non-zero coverage of the icon at size px into cov (size × size): 4 sub-rows a row, crossings sorted with their
/// winding, each span added at quarter-pixel resolution. Once per icon and size, so floats are fine here.
static void raster(const icon_path_t *ip, int size, uint8_t *cov)
{
    const float k = size / (24.0f * 64);
    int ne = 0;
    for (int c = 0; c < ip->n; c++) ne += ip->s[c + 1] - ip->s[c];
    edge_t *e = malloc(sizeof(edge_t) * (ne + 1));
    uint16_t *acc = calloc((size_t)size * 4, sizeof(uint16_t));
    float (*xs)[2] = malloc(sizeof(float[2]) * (ne + 1));
    if (!e || !acc || !xs) { free(e); free(acc); free(xs); return; }
    int m = 0;
    for (int c = 0; c < ip->n; c++) {
        int a = ip->s[c], b = ip->s[c + 1];
        for (int i = a; i < b; i++) {
            int j = i + 1 < b ? i + 1 : a;
            float x0 = ip->p[2 * i] * k, y0 = ip->p[2 * i + 1] * k, x1 = ip->p[2 * j] * k, y1 = ip->p[2 * j + 1] * k;
            if (y0 == y1) continue;
            int dir = y1 > y0 ? 1 : -1;
            if (y0 > y1) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
            e[m++] = (edge_t){ x0, y0, y1, (x1 - x0) / (y1 - y0), dir };
        }
    }
    for (int y = 0; y < size; y++) {
        memset(acc, 0, sizeof(uint16_t) * size * 4);
        for (int s = 0; s < 4; s++) {
            float sy = y + 0.125f + 0.25f * s;
            int n = 0;
            for (int i = 0; i < m; i++)
                if (sy >= e[i].y0 && sy < e[i].y1) { xs[n][0] = e[i].x + (sy - e[i].y0) * e[i].dxdy; xs[n][1] = (float)e[i].dir; n++; }
            qsort(xs, n, sizeof xs[0], cmp_f);
            int w = 0;
            for (int i = 0; i + 1 < n; i++) {
                w += (int)xs[i][1];
                if (!w) continue;
                // [xs[i], xs[i+1]) inside: quarter pixels
                int q0 = (int)ceilf(xs[i][0] * 4 - 0.5f), q1 = (int)ceilf(xs[i + 1][0] * 4 - 0.5f);
                if (q0 < 0) q0 = 0;
                if (q1 > size * 4) q1 = size * 4;
                for (int q = q0; q < q1; q++) acc[q]++;
            }
        }
        for (int x = 0; x < size; x++) {
            int v = acc[4 * x] + acc[4 * x + 1] + acc[4 * x + 2] + acc[4 * x + 3];   // 0…16
            cov[y * size + x] = (uint8_t)(v >= 16 ? 255 : v * 16);
        }
    }
    free(e); free(acc); free(xs);
}

static const fig_text_layer_t *layer(int id, int size)
{
    if (!slots) { slots = heap_caps_calloc(SLOTS, sizeof(slot_t), MALLOC_CAP_SPIRAM); if (!slots) return NULL; }
    slot_t *old = &slots[0];
    for (int i = 0; i < SLOTS; i++) {
        slot_t *s = &slots[i];
        if (s->cov && s->id == id && s->size == size) { s->tick = ++tick; return &s->l; }
        if (!s->cov || s->tick < old->tick) old = s;
        if (!s->cov) { old = s; break; }
    }
    if (old->cov) heap_caps_free(old->cov);
    old->cov = heap_caps_calloc((size_t)size * size, 1, MALLOC_CAP_SPIRAM);
    if (!old->cov) return NULL;
    raster(&FIG_ICON_PATHS[id - 1], size, old->cov);
    old->id = (int16_t)id; old->size = (int16_t)size; old->tick = ++tick;
    old->l = (fig_text_layer_t){ (int16_t)size, (int16_t)size, 0, 0, (float)size, (float)size, 1, false, old->cov };
    return &old->l;
}

/// The icon's layer, known to the frame's hash by its id and size (text.h).
static const fig_text_layer_t *layer_known(int id, int size)
{
    const fig_text_layer_t *l = layer(id, size);
    if (l) text__layer_known(l, 0x1C000000u | (uint32_t)id << 12 | (uint32_t)size);
    return l;
}

void icon_draw(int id, float cx, float cy, float size, float k, fig_color_t c, float a)
{
    if (id <= 0 || id >= FIG_ICON_COUNT || size < 2 || a <= 0.004f) return;
#if GFX_SCALED
    {   // rasterised at the panel's size (reference px × FIG_REF_K), placed in panel px
        int sp = (int)(size * FIG_REF_K + 0.5f);
        if (sp < 2) sp = 2;
        const fig_text_layer_t *lp = layer_known(id, sp);
        if (!lp) return;
        float dp = sp * k;
        text__layer_draw_px(lp, gfx_px(cx) - dp / 2, gfx_px(cy) - dp / 2, k, c, a);
        return;
    }
#endif
    int s = (int)(size + 0.5f);
    const fig_text_layer_t *l = layer_known(id, s);
    if (!l) return;
    float d = s * k;
    if (fabsf(k - 1) < 1e-4f) fig_text_layer_draw(l, cx - s / 2.0f, cy - s / 2.0f, c, a);
    else fig_text_layer_draw_scaled(l, cx - d / 2, cy - d / 2, k, c, a);
}
