// The app menu: an app's choices and its settings, as the blind its top bar's button brings down (top_bar.h).
//
//   static const fig_menu_t PLACES = { .app = &NAME_APP, .title = "Places", .count = n, .item = item, .pick = pick,
//                                      .settings_menu = &SETTINGS };
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_nav.h"

struct fig_app;
struct fig_top_bar;

typedef struct {
    const char *label, *sub;             // its name, a status line (copied by the list when it's built)
    int sub_role;                        // 0 onSurfaceVariant, 1 tertiary (needs you), 2 error
    int icon;                            // FIG_ICON_* or −1 …
    void (*draw_avatar)(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx);   // … or an avatar
    void *ctx;
    bool checked;                        // the current one (a choice: its radio on, the row primaryContainer)
    uint8_t kind;                        // FIG_MENU_CHOICE (0: a radio row; a tap picks, the blind folds after 250 ms),
                                         // FIG_MENU_ACTION (a tap folds the blind, then .pick runs), FIG_MENU_SWITCH (a
                                         // tap runs .pick at once and the blind stays open; .on is its state)
    bool on;                             // a switch row's state
    bool apart;                          // set 16 px apart from the row before it
    const struct fig_menu *submenu;      // FIG_MENU_SUBMENU: the rows that replace these, within the same blind
} fig_menu_item_t;
enum { FIG_MENU_CHOICE = 0, FIG_MENU_ACTION = 1, FIG_MENU_SWITCH = 2,
       FIG_MENU_SUBMENU = 3,             // (1.13) a tap brings .submenu's rows down in place, with a "‹ Back" row at the top;
                                         // .sub shows its current value
       FIG_MENU_INFO = 4 };              // (1.13) a fact, not a target: no press, no action ("Speed: 38 ms")

typedef struct fig_menu {
    const struct fig_app *app;           // its colours
    const char *title;                   // the list's header ("Agents")
    int (*count)(void);
    void (*item)(int i, fig_menu_item_t *out);
    /// An item tapped: the menu goes back into the selector first, then this runs (on the screen it opened from).
    void (*pick)(int i);
    /// Bumps when the items change (the list is built again); NULL: built when it opens only.
    int (*version)(void);
    /// Its settings as a submenu: the last row, set apart ("Settings", FIG_ICON_SETTINGS), opens it within the blind. The top
    /// bar never pushes a page: in a blind use this, not .settings (a pushed screen, an error there).
    const struct fig_menu *settings_menu;
    /// A tool blind: the blind holds one live tool instead of rows (Notes' Quick note: the recording). It is still a
    /// blind: it comes down out of its button, keeps its handle at its bottom and goes back up (a swipe up from anywhere
    /// in it, a tap below it, back, the top button). Its rows (count, item) are not used; one tool blind is not a
    /// one-row blind (figos check).
    const struct fig_blind_tool *tool;
} fig_menu_t;

/// A tool blind's tool (fig_menu_t.tool). Every way the blind goes back up calls .closed once (after .opened): what
/// closing means is the tool's (Notes saves the recording; its × sets "drop it" first, then fig_menu_close()).
typedef struct fig_blind_tool {
    float height;                                   // the blind's bottom edge, y px (its handle in the last 44 px)
    void (*opened)(void);                           // it committed to coming down (a tap; a pull past its threshold)
    void (*closed)(void);                           // it began to go back up, whichever way
    void (*draw)(const fig_xf_t *f, float a);           // its content, in screen px through f, at a (the blind's own layer)
    void (*draw_moving)(const fig_xf_t *f, float a);    // the part that moves each frame (a level), over draw; and its box:
    bool (*moving_box)(int box[4]);                 //   while the blind is open and still only that box is sent
    void (*press)(float x, float y, bool down);     // a finger on its content (state layers)
    void (*tap)(float x, float y);                  // a tap on its content (above the handle's strip)
} fig_blind_tool_t;

// The blind goes back up with a swipe up from its handle or the strip below it (anywhere when its list doesn't scroll),
// a tap below it, back, the top button and the bottom button's press. A picked row folds it, then .pick runs.
/// Folds it back (with its motion); fig_menu_close_now: at once.
void fig_menu_close(void);
void fig_menu_close_now(void);
/// A blind is open or moving.
bool fig_menu_up(void);
