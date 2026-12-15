// Crash: an installable app that breaks on purpose, to show that a fault closes the app and not the device
// (design/os/installable-apps.md). Its top half writes outside its memory; its bottom half hands the OS a pointer
// outside its memory; its EdgeButton never returns (an endless loop). Each closes the app with a message.
#include "figos_app.h"

FIG_APP("crash", "Crash", "E05A47", "bolt");

FIG_EXPORT(enter) void enter(void) { fig_edge_button(FIG_S("Loop"), FIG_I_REFRESH); }

FIG_EXPORT(draw) void draw(void)
{
    fig_fill_rrect(83, 96, 300, 110, 55, FIG_C_ERROR_CONTAINER, 1);
    fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Write outside"), 233, 151, FIG_ALIGN_MIDDLE, FIG_C_ON_ERROR_CONTAINER, 1);
    fig_fill_rrect(83, 226, 300, 110, 55, FIG_C_SURFACE_CONTAINER, 1);
    fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Bad pointer"), 233, 281, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
}

FIG_EXPORT(tap) void tap(float x, float y)
{
    if (y < 216) {
        volatile int *p = (volatile int *)0x7ffffff0;   // far past its 64 KB of memory
        *p = 1;
    } else {
        fig_log((const char *)0x10, 0x7fffffff);           // a length that runs past the end of its memory
    }
}

FIG_EXPORT(edge_tap) void edge_tap(void)
{
    volatile int n = 0;
    for (;;) n++;
}
