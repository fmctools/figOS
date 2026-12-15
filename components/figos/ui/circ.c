// The circular controls' shared parts and the colour fields (fig_theme.h, fig_circular.h).
#include "circ.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"

// ----- the colour fields: figOS's flat colours for these controls. A value with SET is given; the rest
// come from the theme of the screen being drawn and its seed's tones. -----
#define SET 0x1000000u
enum { F_FIELD, F_BAND, F_LOWER, F_KNOB, F_KNOBHI, F_GHOST, F_TICK, F_VIVID, F_DISC, F_BOXFILL, F_PRIMARY, F_ONPRIMARY,
       F_ONSURFACE, F_ONSURFACEVARIANT, F_OUTLINEVARIANT, F_SCLOW, F_PILLREST, F_ONPILLREST, F_BAR, F_BARINK, F_STATUS, F_N };
#define V(h) (SET | (h))
static const uint32_t FIELDS[FIG_FIELD_COUNT][F_N] = {
    [FIG_FIELD_HEAT] = {     // thermostat: the field above the ruler, the ruler's band a shade darker, the field below brighter,
                             // the knob the upper field's colour (darker than what it sits on), a dull olive ghost, near-black ink
        [F_FIELD] = V(0xE0CF49), [F_BAND] = V(0xD6C344), [F_LOWER] = V(0xF1DE4F), [F_KNOB] = V(0xE0CF49), [F_KNOBHI] = V(0xD6C344),
        [F_GHOST] = V(0xBAAA3A), [F_ONSURFACE] = V(0x151405), [F_ONSURFACEVARIANT] = V(0x4A4414), [F_TICK] = V(0xA89838),
        [F_VIVID] = V(0xE43F24), [F_BAR] = V(0xD6C344), [F_BARINK] = V(0x151405) },
    [FIG_FIELD_DOT] = {      // dot dial: a black disc on a flat orange field, the dot the field's own orange
        [F_FIELD] = V(0xF65F36), [F_DISC] = V(0x000000), [F_PRIMARY] = V(0xF65F36), [F_OUTLINEVARIANT] = V(0x894F3F) },
    [FIG_FIELD_RING] = {     // completing ring: a grey field; the ring black where unfilled, the filled piece near-white, the centre black
        [F_FIELD] = V(0xC4C4BF), [F_PILLREST] = V(0x000000), [F_PRIMARY] = V(0xF8F6F3), [F_ONPRIMARY] = V(0x1E201C),
        [F_ONPILLREST] = V(0xCDCCC7), [F_SCLOW] = V(0x2B2C29), [F_ONSURFACE] = V(0xFFFFFF), [F_ONSURFACEVARIANT] = V(0xC1C1BD),
        [F_DISC] = V(0x000000), [F_BAR] = V(0xABACA6), [F_BARINK] = V(0x1A1C18), [F_STATUS] = V(0x333531) },
    [FIG_FIELD_PAD] = {      // cross pad: a cream page, a slightly deeper cream disc, orange lines and dot, brown words
        [F_FIELD] = V(0xF6F1DE), [F_DISC] = V(0xE8E3CE), [F_VIVID] = V(0xEC5227), [F_ONSURFACEVARIANT] = V(0x6D382A),
        [F_ONSURFACE] = V(0x53291E), [F_BAR] = V(0xD7D2BB), [F_BARINK] = V(0x492116), [F_STATUS] = V(0x6D382A) },
    [FIG_FIELD_LIGHT] = {    // twin wheels: light wheels on a light page, dark numerals, a hairline box
        [F_FIELD] = V(0xFAFAFA), [F_SCLOW] = V(0xEDEDED), [F_BOXFILL] = V(0xFAFAFA), [F_OUTLINEVARIANT] = V(0xC9C9C9),
        [F_ONSURFACE] = V(0x101010), [F_ONSURFACEVARIANT] = V(0x2E2E2E), [F_BAR] = V(0xE2E2E2), [F_BARINK] = V(0x141414),
        [F_STATUS] = V(0x3A3A3A) },
};

// A field is one flat colour over the whole glass, where the panel's RGB565 dither shows (theme.c): its values
// are sent as the input whose dithered mean is closest to them.
fig_color_t fig__panel_true(uint32_t rgb);
#define panel_true fig__panel_true
static fig_color_t *trued;          // FIG_FIELD_COUNT × F_N, PSRAM: each field's given values, compensated once

static fig_field_t *out;
const fig_field_t *fig_field(int id)
{
    if (!out) out = heap_caps_calloc(1, sizeof *out, MALLOC_CAP_SPIRAM);
    static fig_field_t fallback;
    fig_field_t *o = out ? out : &fallback;
    const fig_theme_t *th = fig_theme();
    const fig_color_t black = { 0, 0, 0 };
    *o = (fig_field_t){
        .field = black, .band = th->toneBand, .knob = th->toneKnob, .knobHi = th->toneKnobHi,
        .ghost = th->toneGhost, .tick = th->toneTick, .vivid = th->vivid, .disc = black, .boxFill = black,
        .primary = th->primary, .onPrimary = th->onPrimary, .onSurface = th->onSurface, .onSurfaceVariant = th->onSurfaceVariant,
        .outlineVariant = th->outlineVariant, .surfaceContainerLow = th->surfaceContainerLow, .pillRest = th->pillRest,
        .onPillRest = th->onPillRest, .bar = th->surfaceContainerHigh, .barInk = th->onSurface, .status = th->onSurfaceVariant,
    };
    if (id <= FIG_FIELD_NONE || id >= FIG_FIELD_COUNT) { o->lower = o->field; return o; }
    if (!trued) {
        trued = heap_caps_calloc(FIG_FIELD_COUNT * F_N, sizeof(fig_color_t), MALLOC_CAP_SPIRAM);
        if (trued) for (int i = 0; i < FIG_FIELD_COUNT; i++) for (int k = 0; k < F_N; k++) trued[i * F_N + k] = panel_true(FIELDS[i][k] & 0xffffff);
    }
    const uint32_t *v = FIELDS[id];
    fig_color_t *dst[F_N] = { &o->field, &o->band, &o->lower, &o->knob, &o->knobHi, &o->ghost, &o->tick, &o->vivid, &o->disc,
                              &o->boxFill, &o->primary, &o->onPrimary, &o->onSurface, &o->onSurfaceVariant, &o->outlineVariant,
                              &o->surfaceContainerLow, &o->pillRest, &o->onPillRest, &o->bar, &o->barInk, &o->status };
    for (int k = 0; k < F_N; k++) if (v[k] & SET) *dst[k] = trued ? trued[id * F_N + k] : fig_hex(v[k] & 0xffffff);
    if (!(v[F_LOWER] & SET)) o->lower = o->field;          // no lower field: the field goes on below
    if (!(v[F_DISC] & SET)) o->disc = o->field;
    return o;
}
const fig_field_t *circ_pal(int field) { return fig_field(field); }

// ----- Android's fling (wear-kit.js FLING: Compose's spline decay, 2 px a dp) -----
float circ_fling(float v)
{
    if (v == 0) return 0;
    const float DECEL = logf(0.78f) / logf(0.9f), INFL = 0.35f, FRICTION = 0.015f, PHYS = 9.80665f * 39.37f * (160 * 2) * 0.84f;
    float l = logf(INFL * fabsf(v) / (FRICTION * PHYS));
    return FRICTION * PHYS * expf(DECEL / (DECEL - 1) * l);
}

void circ_click(void)
{
    static int64_t last;
    int64_t now = esp_timer_get_time();
    if (now - last < 40000) return;
    last = now;
    fig_sfx(FIG_SFX_CLICK);
}

// ----- text as the prototype sets it -----
const fig_text_style_t *circ_numeral(int px)
{
    static fig_text_style_t nxl, nl, nm;
    static bool made;
    if (!made) {
        nxl = fig_text_scaled(&FIG_TYPE_NUMERAL_DISPLAY, 120 / 96.0f); nl = fig_text_scaled(&FIG_TYPE_NUMERAL_DISPLAY, 100 / 96.0f);
        nm = fig_text_scaled(&FIG_TYPE_NUMERAL_DISPLAY, 80 / 96.0f); made = true;
    }
    return px >= 120 ? &nxl : px >= 100 ? &nl : px >= 80 ? &nm : &FIG_TYPE_NUMERAL_DISPLAY;
}

float circ_text_w(const fig_text_style_t *st, const char *s, float k) { return fig_text_width(st, s) * k; }

float circ_text(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float y, float k, int align, fig_color_t c,
                float a)
{
    if (!s || !*s || a <= 0.004f || k <= 0.01f) return 0;
    float K = k * f->k;
    if (fabsf(K - 1) < 1e-3f) {
        float w = fig_text_width(st, s), x0 = align == 1 ? x - w / 2 : align == 2 ? x - w : x;
        fig_text_draw(st, FIG_X(f, x0), FIG_Y(f, y + st->size * 0.35f), s, c, a);
        return w;
    }
    const fig_text_layer_t *l = fig_text_layer(st, s, 0, 1, FIG_TEXT_LEFT);
    if (!l) return 0;
    float w = l->box_w, x0 = align == 1 ? -w / 2 : align == 2 ? -w : 0;
    // the layer's box top-left, scaled about (x, y): the baseline sits at fig_text_baseline below the box's top
    float X = FIG_X(f, x) + K * x0, Y = FIG_Y(f, y) + K * (st->size * 0.35f - fig_text_baseline(st));
    fig_text_layer_draw_scaled(l, X, Y, K, c, a);
    return w;
}

float fig_circ_text(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float x, float y, float k, fig_color_t c, float a)
{
    return circ_text(st, s, f, x, y, k, 1, c, a);
}
