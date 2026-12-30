// The semantics tree on the host (sem.c): what the toolkit drew in the last frame, as a flat list of nodes in screen
// pixels. The OS's toolkit calls these through FIG_SEM (components/figos/ui/sem.h), only in host builds. Scenario words
// read it (`expect text`, `expect target`, host.c) and the layout checks run on it each time a screen comes to rest.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_text.h"

typedef enum {
    SEM_TEXT,          // text drawn (a layer or curved text): its label, its ink's box, its glyph pixels outside the glass
    SEM_TARGET,        // something a finger can hit: its hit box (toolkit controls, list rows, the EdgeButton, the top bar's slots)
    SEM_BAR,           // the top bar's slots and TimeText: what content must stay clear of
    SEM_BOX,           // a box the OS gives a callback to draw in (a list row, a hero, a tile's main slot)
    SEM_SPILL,         // drawing that left the box it was given (in SEM_BOX's terms: which box, how far)
    SEM_LISTEND,       // a list's last row as it rests at the end of the list: its scale, its box, whether a tap on it hits it
} sem_kind_t;

typedef enum { SEM_PART_SCREEN, SEM_PART_CHROME, SEM_PART_OVERLAY } sem_part_t;   // a screen's own drawing, the OS's over it
                                                                                  // (top bar, EdgeButton, TimeText), dialogs
typedef struct {
    sem_kind_t kind;
    sem_part_t part;
    char label[64];
    float x0, y0, x1, y1;          // screen px
    float a;                       // alpha it was drawn at
    int out;                       // SEM_TEXT: glyph pixels outside the glass; SEM_SPILL: px past the box
    float s;                       // SEM_LISTEND: the row's scale
    bool ok;                       // SEM_LISTEND: a tap on the row's middle hits it
    const char *screen;            // the screen whose callback drew it
    char box[48];                  // SEM_SPILL: the box's name
    bool inlist;                   // drawn inside a list's row
    int ink;                       // SEM_TEXT: its glyph pixels in all (out of them, `out` outside the glass)
    float arc[6];                  // SEM_TEXT, curved: its centre, radii from…to, angles from…to (degrees); all 0: straight
} sem_node_t;

// the recorder (the OS's hooks)
void host_sem_layer_name(const fig_text_layer_t *l, const char *s);
void host_sem_text_layer(const fig_text_layer_t *l, float x, float y, float k, float a);
void host_sem_curved(const char *s, float cx, float cy, float r, float px, float a0, float a1, float a);
void host_sem_target(const char *label, float x0, float y0, float x1, float y1);
void host_sem_mute_targets(bool on);                  // a picture of a screen (a preview): its buttons aren't targets
void host_sem_bar(const char *label, float x0, float y0, float x1, float y1, float a);
int host_sem_part(int part);                        // sem_part_t: what is drawn from now on; returns the part before
void host_sem_box_push(const char *name, float x0, float y0, float x1, float y1);
void host_sem_box_pop(void);
void host_sem_ink(float x0, float y0, float x1, float y1, float a);   // a primitive's bounds (checked against the box)
void host_sem_listend(const char *label, float s, float x0, float y0, float x1, float y1, bool hits, float r);
/// A node for a band on the round glass: angles a0…a1 (degrees, 0 at 3 o'clock, clockwise), radii r_in…r_out, its box.
void host_sem_arc(int kind, const char *label, float cx, float cy, float r_in, float r_out, float a0, float a1, float a);

// the layout checks (each time a screen comes to rest): what they found in the tree now
typedef struct {
    const char *check;             // glass-clip, small-target, top-bar-overlap, text-overlap, list-end, outside-box
    const char *screen;
    char label[64];
    char key[160];                 // check|screen|label: reported once a run
    char msg[256];
    float box[2][4];               // what to circle on the shot (x0 y0 x1 y1), one or two
    int nbox;
} sem_problem_t;
int host_sem_check(sem_problem_t *out, int cap, float min_target_px);

void host_sem_time(bool in);                        // the recorder's own time, from outside sem.c (taken out of draw time)

// the harness (host.c)
void host_sem_frame_keep(void);                     // …of a part of it: the last tree stays
void host_sem_frame_begin(void);                    // a frame is drawn: start a new tree
void host_sem_frame_end(void);                      // it was sent: it is the tree now
int host_sem_count(void);
const sem_node_t *host_sem_at(int i);
