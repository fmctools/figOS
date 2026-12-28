// Springs and flings for the round shell: the motion of Compose (androidx.compose.animation.core.SpringSimulation)
// and of Wear OS Material 3's MotionScheme, in C. A spring is solved in closed form for each step, so it lands in the
// same place whatever the frame times were (a 16 ms frame, a 34 ms frame, a 200 ms stall): there's no integrator to
// blow up.
#pragma once
#include <stdbool.h>

typedef struct {
    float stiffness;      // k, with unit mass: the natural frequency is √k rad/s
    float damping;        // damping ratio ζ: 1 critical (no overshoot), < 1 bouncy, > 1 sluggish
} fig_spring_spec_t;

// Compose's Spring constants (androidx.compose.animation.core.Spring)
#define FIG_SPRING_STIFFNESS_HIGH 10000.0f
#define FIG_SPRING_STIFFNESS_MEDIUM 1500.0f
#define FIG_SPRING_STIFFNESS_MEDIUM_LOW 400.0f
#define FIG_SPRING_STIFFNESS_LOW 200.0f
#define FIG_SPRING_STIFFNESS_VERY_LOW 50.0f
#define FIG_SPRING_DAMPING_HIGH_BOUNCY 0.2f
#define FIG_SPRING_DAMPING_MEDIUM_BOUNCY 0.5f
#define FIG_SPRING_DAMPING_LOW_BOUNCY 0.75f
#define FIG_SPRING_DAMPING_NO_BOUNCY 1.0f

// Wear OS Material 3 MotionScheme (wear/compose/compose-material3/.../MotionScheme.kt). "Spatial" moves things
// (position, size, shape); "effects" fades and recolours and never overshoots.
#define FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL ((fig_spring_spec_t){ 350.0f, 0.75f })
#define FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL ((fig_spring_spec_t){ 800.0f, 0.70f })
#define FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL ((fig_spring_spec_t){ 200.0f, 0.80f })
#define FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL ((fig_spring_spec_t){ 500.0f, 1.0f })
#define FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL ((fig_spring_spec_t){ 1400.0f, 1.0f })
#define FIG_SPRING_WEAR_STANDARD_SLOW_SPATIAL ((fig_spring_spec_t){ 260.0f, 1.0f })
#define FIG_SPRING_WEAR_DEFAULT_EFFECTS ((fig_spring_spec_t){ 500.0f, 1.0f })
#define FIG_SPRING_WEAR_FAST_EFFECTS ((fig_spring_spec_t){ 1400.0f, 1.0f })
#define FIG_SPRING_WEAR_SLOW_EFFECTS ((fig_spring_spec_t){ 260.0f, 1.0f })

// Phone Material 3 Expressive tokens (compose/material3 ExpressiveMotionTokens.kt v0_14_0), for reference
#define FIG_SPRING_M3_EXPRESSIVE_DEFAULT_SPATIAL ((fig_spring_spec_t){ 380.0f, 0.8f })
#define FIG_SPRING_M3_EXPRESSIVE_FAST_SPATIAL ((fig_spring_spec_t){ 800.0f, 0.6f })
#define FIG_SPRING_M3_EXPRESSIVE_SLOW_SPATIAL ((fig_spring_spec_t){ 200.0f, 0.8f })
#define FIG_SPRING_M3_EXPRESSIVE_DEFAULT_EFFECTS ((fig_spring_spec_t){ 1600.0f, 1.0f })
#define FIG_SPRING_M3_EXPRESSIVE_FAST_EFFECTS ((fig_spring_spec_t){ 3800.0f, 1.0f })
#define FIG_SPRING_M3_EXPRESSIVE_SLOW_EFFECTS ((fig_spring_spec_t){ 800.0f, 1.0f })

/// A spec made quicker the way Wear's buttons do (fastSpatialSpec().faster(200)): more stiffness, same ratio.
static inline fig_spring_spec_t fig_spring_faster(fig_spring_spec_t s, float stiffness) { s.stiffness += stiffness; return s; }

typedef struct {
    float value, velocity, target;
    fig_spring_spec_t spec;
    float threshold;      // "visibility threshold": closer than this and slower than threshold × 62.5 /s is at rest
    bool resting;
    bool fresh;           // just set off from rest: its next step is a frame's at most, whatever dt says
} fig_spring_t;

void fig_spring_init(fig_spring_t *s, float value, fig_spring_spec_t spec, float threshold);
/// Heads for a new target from where it is, keeping its velocity (an interrupted animation stays continuous).
void fig_spring_to(fig_spring_t *s, float target);
/// Jumps there, still.
void fig_spring_snap(fig_spring_t *s, float value);
/// Adds velocity (a fling handed over to an overscroll, a nudge).
void fig_spring_kick(fig_spring_t *s, float velocity);
/// Advances by dt seconds (any dt ≥ 0, solved exactly); true while it's still moving.
bool fig_spring_step(fig_spring_t *s, float dt);
static inline bool fig_spring_moving(const fig_spring_t *s) { return !s->resting; }
/// About how long a spec takes to settle from a displacement and a starting velocity (for planning a transition).
float fig_spring_settle_seconds(fig_spring_spec_t spec, float displacement, float velocity, float threshold);

// ----- fling: Android's spline-based decay (OverScroller / Compose's AndroidFlingSpline), what Wear's lists use -----

// ----- velocity from touch samples (least squares over the last 100 ms, like Compose's VelocityTracker) -----

#define VT_SAMPLES 20
