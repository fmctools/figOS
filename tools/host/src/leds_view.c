// The board's LEDs as a person would see them (the CrowPanel 1.28's five WS2812s, side-emitting, round the edge of the
// round display): soft glows just outside the glass, each at its real place (fig_leds_angle, the OS's: the same angles
// an app composes with). Used by the window (sim.c) and by shots, the contact sheet and films (host.c) on a board with
// "leds". What they show is what the OS sent, host_leds[] (board_host.c, filled by sys/leds.c each frame), turned back
// into light as the LED gives it off (linear in the value sent) and added as light: two lights sharing a point look
// as bright as one, as on the board.
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "host.h"
#include "board.h"
#include "fig_hw.h"

// in units of the glass's radius R
#define LED_RING 1.12f             // the LEDs' circle, just outside the glass
#define LED_SIG_T 0.075f           // the glow's spread along the rim (side-emitting: wider than deep)
#define LED_SIG_R 0.045f           // and across it
#define LED_DOT 0.032f             // the package, seen when off
#define LED_REF 0.35f              // the value sent (of 255) that reads as full: Medium's ceiling at the default brightness

bool host_leds_shown(void) { return (host_caps & BOARD_CAP_LEDS) && host_led_n > 0; }

/// The margin round the panel that holds the glows, in px for a glass of radius R (even, so a half-scale sheet halves
/// it): a picture with the lights is (2R + 2M) square, the panel at (M, M). 0 without LEDs.
int host_leds_margin(float R)
{
    if (!host_leds_shown()) return 0;
    int m = (int)lroundf(R * 0.40f);
    return m + (m & 1);
}

/// LED i's centre for a glass of radius R centred at (cx, cy), and the rim's direction there (the angle from +x, y down).
static void led_at(int i, float cx, float cy, float R, float *x, float *y, float *ang)
{
    float a = fig_leds_angle(i);                   // radians clockwise from 12
    if (a < 0) a = 0;
    *x = cx + sinf(a) * R * LED_RING; *y = cy - cosf(a) * R * LED_RING; *ang = a - 3.14159265f / 2;
}

/// Paints the glows into an image (RGB888 when argb is NULL, else 0xAARRGGBB), W × H, around a glass of radius R at
/// (cx, cy): added as light to what is there, outside the glass only; an off LED a faint dot.
void host_leds_paint(uint8_t *rgb, uint32_t *argb, int W, int H, float cx, float cy, float R)
{
    if (!host_leds_shown()) return;
    int n = host_led_n > 16 ? 16 : host_led_n;
    float lx[16], ly[16], la[16], lin[16][3], amp[16];
    for (int i = 0; i < n; i++) {
        led_at(i, cx, cy, R, &lx[i], &ly[i], &la[i]);
        amp[i] = 0;
        for (int k = 0; k < 3; k++) {              // light given off: linear in the value sent; Medium's full reads 1
            lin[i][k] = fminf(host_leds[3 * i + k] / 255.0f / LED_REF, 3.0f);
            if (lin[i][k] > amp[i]) amp[i] = lin[i][k];
        }
    }
    float reach = R * LED_SIG_T * 3.4f, st = R * LED_SIG_T, sr = R * LED_SIG_R, sc = R * 0.02f, dr = R * LED_DOT;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float px = x + 0.5f, py = y + 0.5f, gx = px - cx, gy = py - cy;
            if (gx * gx + gy * gy <= R * R) continue;              // the glass is the panel's
            float add[3] = { 0, 0, 0 }, dot = 0;
            for (int i = 0; i < n; i++) {
                float dx = px - lx[i], dy = py - ly[i];
                if (fabsf(dx) > reach || fabsf(dy) > reach) continue;
                float c = cosf(la[i]), s = sinf(la[i]);
                float t = dx * c + dy * s, r = -dx * s + dy * c;   // along the rim (t) and across it (r)
                float d2 = r * r + t * t;
                if (d2 < dr * dr) dot = fmaxf(dot, 1 - sqrtf(d2) / dr);
                if (amp[i] < 0.002f) continue;
                float halo = expf(-(t * t) / (2 * st * st) - (r * r) / (2 * sr * sr));
                float core = expf(-d2 / (2 * sc * sc));
                for (int k = 0; k < 3; k++) add[k] += lin[i][k] * (halo * 0.55f + core * 0.5f) + amp[i] * core * 0.25f;   // a whiter core
            }
            if (dot <= 0 && add[0] + add[1] + add[2] < 0.0005f) continue;
            uint8_t p[3];
            if (argb) { uint32_t v = argb[y * W + x]; p[0] = (uint8_t)(v >> 16); p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)v; }
            else memcpy(p, rgb + ((size_t)y * W + x) * 3, 3);
            for (int k = 0; k < 3; k++) {
                float base = p[k] + fminf(dot * 3.0f, 1.0f) * 14;   // the package: a faint dot, lighter than the bezel
                float l = powf(fminf(base, 255) / 255, 2.2f) + add[k];   // added as light, shown through the display's gamma
                float v = 255 * powf(fminf(l, 1), 1 / 2.2f);
                p[k] = (uint8_t)(v + 0.5f);
            }
            if (argb) argb[y * W + x] = 0xFF000000u | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
            else memcpy(rgb + ((size_t)y * W + x) * 3, p, 3);
        }
}

/// How many LEDs are lit now (any channel over 2 of 255).
int host_leds_lit(void)
{
    int k = 0;
    for (int i = 0; i < host_led_n && i < 16; i++) if (host_leds[3 * i] > 2 || host_leds[3 * i + 1] > 2 || host_leds[3 * i + 2] > 2) k++;
    return k;
}
