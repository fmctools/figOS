// Analog: an installable watch face (tools/wasm/figos_app.h, face_draw). Hands, the day of the month, the battery.
// Build: tools/wasm/build.sh wasm-apps/analog/analog.c   Install: bin/figos install wasm-apps/analog/analog.wasm
// Then hold the face and pick it, or Settings › Apps › Analog › Use as face.
#include <math.h>
#include "figos_app.h"

FIG_APP("analog", "Analog", "9BC2E5", "timelapse");

#define C 233.0f

/// A line from r0 to r1 from the middle (r0 < 0: past it) at `turn` of the dial (0…1 clockwise from 12).
static void hand(float turn, float r0, float r1, float width, int color)
{
    float s = sinf(turn * 6.2831853f), c = -cosf(turn * 6.2831853f);
    fig_line(C + s * r0, C + c * r0, C + s * r1, C + c * r1, width, color, 1);
}

FIG_EXPORT(face_draw) void face_draw(void)
{
    int t = fig_clock();                      // seconds since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    for (int i = 0; i < 12; i++) hand(i / 12.0f, i % 3 ? 194 : 180, 204, i % 3 ? 4 : 8, i % 3 ? FIG_C_OUTLINE : FIG_C_ON_SURFACE);

    char b[12];
    int n = fig_itoa(fig_date() % 100, b);
    fig_fill_rrect(316, 209, 60, 48, 16, FIG_C_SURFACE_CONTAINER, 1);
    fig_text(FIG_T_LABEL_MEDIUM, b, n, 346, C, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY, 1);

    int bat = fig_battery();
    if (bat >= 0) {
        n = fig_itoa(bat & 255, b);
        b[n++] = '%';
        fig_text(FIG_T_LABEL_SMALL, b, n, C, 330, FIG_ALIGN_MIDDLE, (bat & 255) <= 15 && bat < 256 ? FIG_C_ERROR : FIG_C_ON_SURFACE_VARIANT, 1);
    }

    hand((float)(t % 43200) / 43200, 0, 112, 16, FIG_C_ON_SURFACE);
    hand((float)(t % 3600) / 3600, 0, 172, 10, FIG_C_ON_SURFACE);
    hand((float)(t % 60) / 60, -32, 186, 4, FIG_C_PRIMARY);
    fig_fill_circle(C, C, 12, FIG_C_PRIMARY, 1);
}
