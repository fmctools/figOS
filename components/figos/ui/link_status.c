// The OS's view of a Link app's connection (link_status.h).
#include "fig_os.h"
#include "fig_link_status.h"

#include <stdio.h>
#include <string.h>

#include "figos.h"
#include "icons.h"
#include "text.h"
#include "fig_theme.h"
#include "widgets.h"
#include "fig_loading.h"

int fig_link_status_icon(const fig_link_status_t *st)
{
    switch (st->state) {
    case FIG_LINK_ST_DENIED: case FIG_LINK_ST_REFUSED: return FIG_ICON_LOCK;
    case FIG_LINK_ST_NO_WIFI: return FIG_ICON_WIFI_OFF;
    case FIG_LINK_ST_ASLEEP: return FIG_ICON_CLEAR_NIGHT;
    case FIG_LINK_ST_OTHER_WIFI: return FIG_ICON_WIFI;
    case FIG_LINK_ST_APP_NOT_RUNNING: case FIG_LINK_ST_NOT_ANSWERING: return FIG_ICON_LAPTOP_OFF;
    default: return FIG_ICON_LAPTOP;
    }
}

bool fig_link_status_problem(const fig_link_status_t *st)
{
    return st->state != FIG_LINK_ST_CONNECTED && st->state != FIG_LINK_ST_CONNECTING && st->state != FIG_LINK_ST_NO_HOST &&
           st->state != FIG_LINK_ST_DENIED;
}

#define DISC 64.0f                       // the icon's disc, and the loading indicator in its place

bool fig_link_status_busy(const fig_link_status_t *st) { return st->state == FIG_LINK_ST_CONNECTING || st->waking; }
void fig_link_status_moving(const fig_xf_t *f, float a, const fig_link_status_t *st, float cy)
{
    if (fig_link_status_busy(st)) fig_loading(f, a, 233, cy, DISC, true);
}
bool fig_link_status_box(const fig_link_status_t *st, float cy, int box[4])
{
    return fig_link_status_busy(st) && fig_loading_box(233, cy, DISC, box);
}

void fig_link_status_draw(const fig_xf_t *f, float a, const fig_link_status_t *st, float cy)
{
    const fig_theme_t *th = fig_theme();
    bool bad = fig_link_status_problem(st);
    if (!fig_link_status_busy(st)) {     // (busy: the loading indicator is the screen's moving part, never in .draw: the
                                         // still frame is hashed without it, so only its box is sent)
        fig_circle(f, 233, cy, DISC / 2, bad ? th->warningContainer : th->primaryContainer, a);
        fig_icon(f, fig_link_status_icon(st), 233, cy, 36, bad ? th->onWarningContainer : th->onPrimaryContainer, a);
    }
    // the title on three lines at most (a Mac's name can be long), the body under it in the smaller type: both fit
    // the glass's chord between the disc and a screen's EdgeButton (cy 120: the body ends above y 340)
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, st->title, 372, 3, FIG_TEXT_CENTER);
    float y = cy + 44, th_h = t ? t->box_h : 30;
    if (t) fig_layer(t, f, 233 - 186, y, th->onSurface, a);
    int tl = t ? t->lines : 1;
    const fig_text_layer_t *b = fig_text_layer(&FIG_TYPE_BODY_SMALL, st->body, 372, tl >= 3 ? 2 : 3, FIG_TEXT_CENTER);
    if (b) fig_layer(b, f, 233 - 186, y + th_h + FIG_SPACE_XXS, th->onSurfaceVariant, a);
}

static const char *tap_line(const fig_link_status_t *st)
{
    if (!st->action) return NULL;
    if (!strcmp(st->action, "Wake")) return "Tap to wake it";
    if (!strcmp(st->action, "Retry")) return "Tap to try again";        // (steady: it tries again on its own meanwhile)
    if (!strcmp(st->action, "Pair")) return "Tap to pair";
    if (!strcmp(st->action, "Allow")) return "Tap to allow";
    return NULL;
}

#define CARD_PAD FIG_PAD_SCREEN
#define CARD_ICON 72                     // the icon's column

int fig_link_status_card_h(const fig_link_status_t *st, int w)
{
    float tw = (float)w - CARD_ICON - CARD_PAD;
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_SMALL, st->title, tw, 3, FIG_TEXT_LEFT);
    float h = CARD_PAD + (t ? t->box_h : 30);
    const fig_text_layer_t *b = fig_text_layer(&FIG_TYPE_BODY_SMALL, st->body, tw, 4, FIG_TEXT_LEFT);
    h += FIG_SPACE_XXS + (b ? b->box_h : 40);
    if (tap_line(st)) h += FIG_SPACE_XS + 24;
    return (int)(h + CARD_PAD + 0.5f);
}

void fig_link_status_card(const fig_xf_t *f, float a, const fig_link_status_t *st, float w, float h, float r, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    bool bad = fig_link_status_problem(st);
    fig_color_t bg = bad ? th->warningContainer : th->surfaceContainer, on = bad ? th->onWarningContainer : th->onSurface;
    fig_rrect(f, 0, 0, w, h, r, bg, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, on, a * FIG_STATE_PRESSED);
    fig_icon(f, fig_link_status_icon(st), CARD_PAD + 22, CARD_PAD + 22, 32, on, a);
    float tw = w - CARD_ICON - CARD_PAD, y = CARD_PAD;
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_SMALL, st->title, tw, 3, FIG_TEXT_LEFT);
    if (t) { fig_layer(t, f, CARD_ICON, y, on, a); y += t->box_h; } else y += 30;
    const fig_text_layer_t *b = fig_text_layer(&FIG_TYPE_BODY_SMALL, st->body, tw, 4, FIG_TEXT_LEFT);
    y += FIG_SPACE_XXS;
    if (b) { fig_layer(b, f, CARD_ICON, y, on, a); y += b->box_h; } else y += 40;
    const char *tl = tap_line(st);
    if (tl) {
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_SMALL, tl, 0, 1, FIG_TEXT_LEFT);
        if (l) fig_layer(l, f, CARD_ICON, y + FIG_SPACE_XS, bad ? on : th->primary, a);
    }
}

void fig_link_status_act(const struct fig_app *app, const fig_link_status_t *st, void (*answer)(bool, void *), void *ctx)
{
    if (!st->action) return;
    if (!strcmp(st->action, "Pair") && st->state == FIG_LINK_ST_REFUSED) { fig_link_retry(app); return; }
    if (!strcmp(st->action, "Pair") || !strcmp(st->action, "Allow")) { fig_link_request_permission(app, answer, ctx); return; }
    fig_link_retry(app);                 // Retry, and Wake (a host found asleep is woken by its retry)
}

uint32_t fig_link_status_sig(const fig_link_status_t *st)
{
    uint32_t h = 2166136261u;
    const char *parts[3] = { st->title, st->body, st->action ? st->action : "" };
    for (int k = 0; k < 3; k++) for (const char *c = parts[k]; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    h = (h ^ (uint32_t)st->state) * 16777619u;
    return (h ^ (st->waking ? 2u : 0u)) * 16777619u;   // (not .retrying: it comes and goes every few seconds)
}
