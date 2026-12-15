#include "fig_os.h"
#include "fig_sheet.h"

#include "audio.h"
#include "figos.h"

void fig_sheet_handle(const fig_xf_t *f, float a)
{
    fig_gfx_fill_rrect(FIG_X(f, 205), FIG_Y(f, 436), 56 * f->k, 8 * f->k, 4 * f->k, fig_theme()->onSurfaceVariant, a * 0.7f);
}

void fig_sheet_top_handle(const fig_xf_t *f, float a)
{
    fig_gfx_fill_rrect(FIG_X(f, 205), FIG_Y(f, 82), 56 * f->k, 8 * f->k, 4 * f->k, fig_theme()->onSurfaceVariant, a * 0.85f);
}
bool fig_sheet_top_hit(float x, float y) { return y >= 66 && y < 140 && x > 83 && x < 383; }
static bool downOnHandle;
void fig_sheet_press(float x, float y, bool down) { if (down) downOnHandle = fig_sheet_top_hit(x, y); }
bool fig_sheet_tap(const fig_screen_t *sheet, float x, float y)
{
    if (!fig_sheet_top_hit(x, y) || fig_nav_top() != sheet) return false;
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_back();
    return true;
}

bool fig_sheet_handle_hit(float x, float y) { return x > 165 && x < 301 && y > 405 && y < 466; }

void fig_sheet_open(const fig_screen_t *sheet) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(sheet, FIG_ENTER_RISE); }

void fig_sheet_pull(const fig_screen_t *sheet, float x0, float y0) { fig_nav_grab(FIG_GRAB_RISE, sheet, x0, y0); }

bool fig_sheet_host_drag(const fig_screen_t *sheet, int phase, int axis, float dx, float dy)
{
    if (phase == FIG_DRAG_BEGIN && axis == 1 && dy < 0) fig_nav_grab(FIG_GRAB_RISE, sheet, FIG_REF_C, FIG_REF_H);
    return false;
}

bool fig_sheet_drag(const fig_screen_t *sheet, fig_list_t *L, int phase, int axis, float dy)
{
    if (phase == FIG_DRAG_BEGIN && axis == 1 && dy > 0 && (downOnHandle || fig_list_at_top(L))) {
        downOnHandle = false;
        fig_nav_grab(FIG_GRAB_RISE, sheet, FIG_REF_C, 0);
        return false;
    }
    if (phase == FIG_DRAG_BEGIN) downOnHandle = false;
    return fig_list_drag(L, phase, axis, dy);
}
