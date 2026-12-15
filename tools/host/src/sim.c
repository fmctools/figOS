// The simulator: the whole firmware (the OS, its apps, main.c) running in real time on the Mac, shown in a window at
// the panel's true pixel size and/or driven over a control socket, with the same command words as a scenario and as
// figos dev on the board (tap, drag, swipe, press, button, wait, shot, film, record, open, home, info, log).
//
//   window:  the mouse is the finger; Up or T holds the top button, Down or B the bottom one; W A S D tilt the
//            accelerometer, Space shakes it; the scroll wheel goes to the apps' extensions (host_ext.h), or on a board
//            with a knob (caps "knob") turns it, one detent a notch, as do [ and ] (\ or Enter presses it); P saves a
//            screenshot, R starts and stops a recording (frames for a GIF); Esc quits. The bezel turns red for a moment after a frame the
//            profile's cost model says would miss its budget on the device. A board with LEDs (caps "leds") shows them
//            round the glass, each at its place (fig_leds_angle), as glows (leds_view.c).
//   socket:  a Unix socket (bin/figos passes one per checkout: $TMPDIR/figos-HASH.sock; without socket=, $TMPDIR/figos-sim.sock):
//            one command a line; each reply is lines ending with ".". A path that doesn't fit (104 bytes on macOS) or a socket
//            that can't be made stops the simulator with the reason.
//            On Windows (no Unix sockets from Python there) a TCP socket on 127.0.0.1 instead, its port written into
//            that file as "tcp PORT" (tools/board/boards.py, ctl_connect).
//
// Options (--sim-opt, repeatable): headless (no window), socket=PATH, zoom=Z (window size: Z × the true pixel size).
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#define sock_close(fd) closesocket(fd)
#define sock_read(fd, b, n) recv((fd), (b), (int)(n), 0)
#define sock_write(fd, b, n) send((fd), (b), (int)(n), 0)
#define sock_again() (WSAGetLastError() == WSAEWOULDBLOCK)
static void sock_nonblock(int fd) { u_long one = 1; ioctlsocket(fd, FIONBIO, &one); }
#else
#include <sys/socket.h>
#include <sys/un.h>
#define sock_close(fd) close(fd)
#define sock_read(fd, b, n) read((fd), (b), (n))
#define sock_write(fd, b, n) write((fd), (b), (n))
#define sock_again() (errno == EAGAIN || errno == EWOULDBLOCK)
static void sock_nonblock(int fd) { fcntl(fd, F_SETFL, O_NONBLOCK); }
#endif

#include "gfx.h"
#include "host.h"
#include "board.h"

#ifdef HOST_SDL
#include <SDL.h>
#endif

#include "host_ext.h"

static struct { bool headless; char sock[512]; float zoom; bool glass; float ppi; char owner[48]; } so = { .zoom = 1 };   // owner: Windows, the file's text
static bool quit;
static int lsock = -1;

void host_sim_opt(const char *kv)
{
    if (!strcmp(kv, "headless")) so.headless = true;
    else if (!strncmp(kv, "socket=", 7)) snprintf(so.sock, sizeof so.sock, "%s", kv + 7);
    else if (!strncmp(kv, "zoom=", 5)) so.zoom = (float)atof(kv + 5);
    else if (!strcmp(kv, "glass")) so.glass = true;
    else if (!strncmp(kv, "ppi=", 4)) so.ppi = (float)atof(kv + 4);    // the Mac display's real pixels per inch (one setting: bin/figos)
    else if (!strcmp(kv, "finger")) host_in.finger = true;                // the mouse as a fingertip (board_host.c)     // the window through the glass view (colour.c; uncalibrated)
    else if (!strcmp(kv, "pace")) { extern void host_pace_on(void); host_pace_on(); }   // frames at the board's cadence (the cost model's)
    else fprintf(stderr, "sim: unknown option %s\n", kv);
}

static const char *out_dir(void) { const char *o = getenv("FIGOS_SIM_OUT"); return o ? o : "."; }

// ----- the window -----

#ifdef HOST_SDL
static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static uint32_t *argb;
static double redUntil;
static int shots, recs;
static bool recording;
static int band;                                         // the LEDs' band under the panel, panel px (0: no LEDs)
#define BEZEL 34                                         // the bezel drawn round the glass of a board with side buttons
static bool clickTop, clickBottom;                       // a mouse held on a bezel button

/// The side buttons on the bezel, at their places round the glass (core/board.h): a short rounded bar beyond the
/// glass's edge, lit while the button is down (the keyboard, the mouse on it, or a scenario's own press).
static float btn_deg(int which) { return which ? BOARD_BTN_BOTTOM_DEG : BOARD_BTN_TOP_DEG; }
static bool on_button(float px, float py, int which)     // (px, py): texture px
{
    float cx = band + FIG_W / 2.0f, cy = band + FIG_H / 2.0f, dx = px - cx, dy = py - cy;
    float r = sqrtf(dx * dx + dy * dy), ang = atan2f(dx, -dy) * 180 / 3.14159265f;   // clockwise from 12
    float d = fabsf(fmodf(ang - btn_deg(which) + 540, 360) - 180);
    return r > FIG_W / 2.0f + 2 && r < FIG_W / 2.0f + band && d < 12;
}
static void paint_buttons(uint32_t *px, int tw, int th)
{
    if (band < BEZEL || (host_caps & BOARD_CAP_KNOB)) return;
    float cx = band + FIG_W / 2.0f, cy = band + FIG_H / 2.0f, rm = FIG_W / 2.0f + band * 0.55f, half = 9, thick = band * 0.42f;
    for (int w = 0; w < 2; w++) {
        if (!(host_caps & (w ? BOARD_CAP_BOTTOM : BOARD_CAP_TOP))) continue;
        bool down = w ? (host_in.bottom || clickBottom) : (host_in.top || clickTop);
        uint32_t c = down ? 0xFFB9B4C8 : 0xFF3C3D42;
        float a0 = btn_deg(w) * 3.14159265f / 180;
        for (int y = 0; y < th; y++)
            for (int x = 0; x < tw; x++) {
                float dx = x + 0.5f - cx, dy = y + 0.5f - cy, r = sqrtf(dx * dx + dy * dy);
                if (fabsf(r - rm) > thick / 2 + 1) continue;
                float ang = atan2f(dx, -dy), da = fabsf(fmodf(ang - a0 + 3 * 3.14159265f, 2 * 3.14159265f) - 3.14159265f) * rm;
                // a capsule along the arc: its length 2·half degrees, round ends of radius thick/2
                float along = da - (half * 3.14159265f / 180 * rm - thick / 2), across = fabsf(r - rm);
                float dist = along > 0 ? sqrtf(along * along + across * across) : across;
                float cov = thick / 2 + 0.5f - dist;
                if (cov <= 0) continue;
                if (cov > 1) cov = 1;
                uint32_t b = px[y * tw + x];
                uint32_t o = 0xFF000000;
                for (int k = 0; k < 24; k += 8) o |= (uint32_t)(((b >> k) & 255) * (1 - cov) + ((c >> k) & 255) * cov) << k;
                px[y * tw + x] = o;
            }
    }
}
static float wheelAcc;                                   // a trackpad's fractional notches, until one is whole

static void window_open(void)
{
#ifdef _WIN32
    SDL_SetMainReady();                                  // (SDL_MAIN_HANDLED: host.c's main is the program's, not SDL's)
#endif
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { fprintf(stderr, "sim: no window (%s): running headless\n", SDL_GetError()); so.headless = true; return; }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    win = SDL_CreateWindow("figOS", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, FIG_W, FIG_H, SDL_WINDOW_ALLOW_HIGHDPI);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    int ow, oh;
    SDL_GetRendererOutputSize(ren, &ow, &oh);
    float dpr = (float)ow / FIG_W;                       // device pixels per point (2 on a Retina display)
    // the glass at its true diameter: the profile's glass_mm at the display's real pixels per inch (ppi=, from
    // FIGOS_SIM_PPI or bin/figos's setting; without one, one panel pixel = one screen pixel), times zoom
    extern double host_glass_mm(void);
    float devpx = so.ppi > 0 && host_glass_mm() > 0 ? (float)(host_glass_mm() / 25.4 * so.ppi) : FIG_W;
    int pts = (int)lroundf(devpx / dpr * so.zoom);
    if (so.ppi > 0) printf("sim: the window %d pt (%.0f device px) wide: %.1f mm of glass at %.0f ppi\n", pts, devpx, host_glass_mm(), so.ppi);
    band = host_leds_margin(FIG_W / 2.0f);              // (a board with LEDs: a margin round the panel where they glow)
    if ((host_caps & (BOARD_CAP_TOP | BOARD_CAP_BOTTOM)) && !(host_caps & BOARD_CAP_KNOB) && band < BEZEL)
        band = BEZEL;                                    // (side buttons: a bezel round the glass to draw them on)
    SDL_SetWindowSize(win, (int)lroundf((float)pts * (FIG_W + 2 * band) / FIG_W), (int)lroundf((float)pts * (FIG_H + 2 * band) / FIG_H));
    SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    SDL_RaiseWindow(win);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, FIG_W + 2 * band, FIG_H + 2 * band);
    argb = malloc(sizeof(uint32_t) * (FIG_W + 2 * band) * (FIG_H + 2 * band));
}

static void key(SDL_Keycode k, bool down)
{
    switch (k) {
    case SDLK_UP: case SDLK_t: host_in.top = down; break;
    case SDLK_DOWN: case SDLK_b: host_in.bottom = down; break;
    case SDLK_w: host_in.ay = down ? -0.6f : 0; break;
    case SDLK_s: host_in.ay = down ? 0.6f : 0; break;
    case SDLK_a: host_in.ax = down ? -0.6f : 0; break;
    case SDLK_d: host_in.ax = down ? 0.6f : 0; break;
    case SDLK_BACKSLASH: case SDLK_RETURN: case SDLK_KP_ENTER: if (host_caps & BOARD_CAP_KNOB) host_in.knob_down = down; break;
    case SDLK_RIGHTBRACKET: if (down && (host_caps & BOARD_CAP_KNOB)) { host_in.knob++; host_in.knob_turns++; } break;    // a detent clockwise
    case SDLK_LEFTBRACKET: if (down && (host_caps & BOARD_CAP_KNOB)) { host_in.knob--; host_in.knob_turns++; } break;
    default: break;
    }
    host_in.az = sqrtf(fmaxf(0, 1 - host_in.ax * host_in.ax - host_in.ay * host_in.ay));
    if (!down) return;
    char line[600], reply[1024];
    if (k == SDLK_SPACE) host_command("shake", reply, sizeof reply);
    else if (k == SDLK_p) {
        snprintf(line, sizeof line, "shot sim-shot-%d", ++shots);
        host_command(line, reply, sizeof reply);
        printf("%s\n", reply); fflush(stdout);
    } else if (k == SDLK_r) {
        if (recording) host_command("record stop", reply, sizeof reply);
        else { snprintf(line, sizeof line, "record %s/sim-rec-%d", out_dir(), ++recs); host_command(line, reply, sizeof reply); }
        recording = !recording;
        printf("sim: recording %s\n", recording ? "on" : "off"); fflush(stdout);
    } else if (k == SDLK_ESCAPE) quit = true;
}

static void window_pump(void)
{
    if (!win) return;
    SDL_Event e;
    int ww, wh;
    SDL_GetWindowSize(win, &ww, &wh);
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT: quit = true; break;
        case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEMOTION: case SDL_MOUSEBUTTONUP: {
            // the window is the panel at its own pixels; the finger is kept in the 466 reference space, as scenarios give it
            float x = ((e.type == SDL_MOUSEMOTION ? e.motion.x : e.button.x) * (float)(FIG_W + 2 * band) / ww - band) * FIG_REF_W / FIG_W;
            float y = ((e.type == SDL_MOUSEMOTION ? e.motion.y : e.button.y) * (float)(FIG_H + 2 * band) / wh - band) * FIG_REF_H / FIG_H;
            {   // a click on a bezel button presses it while the mouse is held
                float tx = (e.type == SDL_MOUSEMOTION ? e.motion.x : e.button.x) * (float)(FIG_W + 2 * band) / ww;
                float ty = (e.type == SDL_MOUSEMOTION ? e.motion.y : e.button.y) * (float)(FIG_H + 2 * band) / wh;
                if (e.type == SDL_MOUSEBUTTONDOWN && band >= BEZEL && (on_button(tx, ty, 0) || on_button(tx, ty, 1))) {
                    if (on_button(tx, ty, 0)) { clickTop = true; host_in.top = true; } else { clickBottom = true; host_in.bottom = true; }
                    break;
                }
                if (e.type == SDL_MOUSEBUTTONUP && (clickTop || clickBottom)) {
                    if (clickTop) host_in.top = false;
                    if (clickBottom) host_in.bottom = false;
                    clickTop = clickBottom = false;
                    break;
                }
                if (clickTop || clickBottom) break;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && !host_on_glass((int)(x * FIG_REF_K), (int)(y * FIG_REF_K))) break;   // a click on the bezel isn't a touch
            if (e.type == SDL_MOUSEBUTTONDOWN) host_in.down = true;
            if (e.type == SDL_MOUSEBUTTONUP) host_in.down = false;
            host_in.x0 = host_in.x1 = x; host_in.y0 = host_in.y1 = y; host_in.t0 = host_in.t1 = host_now();
            break;
        }
        case SDL_MOUSEWHEEL:
            if (host_caps & BOARD_CAP_KNOB) {           // the knob: a notch toward you (scrolling down) a detent clockwise
                float d = -e.wheel.preciseY * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1);
                wheelAcc += d;
                while (wheelAcc >= 1) { host_in.knob++; host_in.knob_turns++; wheelAcc -= 1; }
                while (wheelAcc <= -1) { host_in.knob--; host_in.knob_turns++; wheelAcc += 1; }
            } else host_ext_wheel(e.wheel.preciseY);
            break;
        case SDL_KEYDOWN: if (!e.key.repeat) key(e.key.keysym.sym, true); break;
        case SDL_KEYUP: key(e.key.keysym.sym, false); break;
        }
    }
    float est, budget; const char *screen; int frames;
    host_frame_info(&est, &budget, &screen, &frames);
    if (est > budget) redUntil = host_now() + 0.3;
    bool red = host_now() < redUntil;
    uint32_t bezel = red ? 0xFF5A1E1E : 0xFF1B1C1E;
    int tw = FIG_W + 2 * band, th = FIG_H + 2 * band;     // the texture: the panel at (band, band)
    for (int i = 0; i < tw * th; i++) argb[i] = bezel;
    for (int y = 0; y < FIG_H; y++)
        for (int x = 0; x < FIG_W; x++) {
            if (!host_on_glass(x, y)) continue;
            uint16_t v = host_panel[y * FIG_W + x];
            uint32_t r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31, c = 0xFF000000 | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
            if (so.glass) {                            // the glass view: each pixel through the panel transform (colour.c)
                extern void colour_glass_apply(uint8_t *rgb, int npx);
                uint8_t p[3] = { (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c };
                colour_glass_apply(p, 1);
                c = 0xFF000000 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
            }
            argb[(y + band) * tw + x + band] = c;
        }
    if (band && (host_caps & BOARD_CAP_LEDS)) host_leds_paint(NULL, argb, tw, th, band + FIG_W / 2.0f, band + FIG_H / 2.0f, FIG_W / 2.0f);   // the LEDs round the glass
    paint_buttons(argb, tw, th);
    SDL_UpdateTexture(tex, NULL, argb, tw * 4);
    SDL_RenderClear(ren);
    SDL_RenderCopy(ren, tex, NULL, NULL);
    SDL_RenderPresent(ren);
    static double titleT;
    if (host_now() - titleT > 0.5) {
        titleT = host_now();
        char t[160];
        snprintf(t, sizeof t, "figOS · %s · %.1f ms est%s%s", screen, est, est > budget ? " · SLOW" : "", recording ? " · REC" : "");
        SDL_SetWindowTitle(win, t);
    }
}
#else
static void window_open(void) { fprintf(stderr, "sim: built without SDL2 (brew install sdl2; Windows: pacman -S mingw-w64-clang-x86_64-SDL2): running headless\n"); so.headless = true; }
static void window_pump(void) {}
#endif

// ----- the control socket -----

static void socket_open(void)
{
    if (!so.sock[0]) {
        const char *t = getenv("TMPDIR");
#ifdef _WIN32
        if (!t || !*t) t = getenv("TEMP");
#endif
        snprintf(so.sock, sizeof so.sock, "%s/figos-sim.sock", t && *t ? t : "/tmp");
    }
#ifdef _WIN32
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd)) { fprintf(stderr, "sim: no control socket: Winsock didn't start\n"); exit(2); }
    // a file whose port another simulator still answers on is that one's: stop rather than take it
    int oldPort = 0;
    FILE *of = fopen(so.sock, "r");
    if (of) { if (fscanf(of, "tcp %d", &oldPort) != 1) oldPort = 0; fclose(of); }
    if (oldPort > 0 && oldPort < 65536) {
        SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        struct sockaddr_in pa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK), .sin_port = htons((u_short)oldPort) };
        bool live = probe != INVALID_SOCKET && connect(probe, (struct sockaddr *)&pa, sizeof pa) == 0;
        if (probe != INVALID_SOCKET) closesocket(probe);
        if (live) { fprintf(stderr, "sim: another simulator answers on %s (port %d): stop it first (bin/figos dev quit)\n", so.sock, oldPort); exit(2); }
    }
    lsock = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };   // port 0: the system picks
    int alen = sizeof a;
    if (lsock < 0 || bind(lsock, (struct sockaddr *)&a, sizeof a) || listen(lsock, 4) || getsockname(lsock, (struct sockaddr *)&a, &alen)) {
        fprintf(stderr, "sim: no control socket (Winsock error %d)\n", WSAGetLastError());
        exit(2);
    }
    // the file says "tcp PORT PID" (ctl_connect reads the port; PID marks it as this process's, for the removal at quit)
    snprintf(so.owner, sizeof so.owner, "tcp %d %lu\n", ntohs(a.sin_port), (unsigned long)GetCurrentProcessId());
    char tmp[530];
    snprintf(tmp, sizeof tmp, "%s.tmp", so.sock);
    FILE *pf = fopen(tmp, "w");
    if (!pf) { fprintf(stderr, "sim: no control socket file at %s: %s\n", tmp, strerror(errno)); exit(2); }
    bool wrote = fputs(so.owner, pf) >= 0;
    if (fclose(pf) || !wrote) { fprintf(stderr, "sim: couldn't write the control socket file %s\n", tmp); remove(tmp); exit(2); }
    if (!MoveFileExA(tmp, so.sock, MOVEFILE_REPLACE_EXISTING)) {   // (whole or not at all: a client never reads half a port)
        fprintf(stderr, "sim: couldn't publish the control socket file %s (Windows error %lu)\n", so.sock, (unsigned long)GetLastError());
        remove(tmp);
        exit(2);
    }
#else
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(so.sock) >= sizeof a.sun_path) {
        fprintf(stderr, "sim: the control socket's path is %zu bytes, over the %zu a Unix socket's path may be: %s (pass a shorter --sim-opt socket=PATH)\n",
                strlen(so.sock), sizeof a.sun_path - 1, so.sock);
        exit(2);
    }
    snprintf(a.sun_path, sizeof a.sun_path, "%s", so.sock);
    // a socket another simulator still answers on is that one's: stop rather than take it
    int probe = socket(AF_UNIX, SOCK_STREAM, 0);
    if (probe >= 0 && connect(probe, (struct sockaddr *)&a, sizeof a) == 0) {
        fprintf(stderr, "sim: another simulator answers on %s: stop it first (bin/figos dev quit)\n", so.sock);
        exit(2);
    }
    if (probe >= 0) close(probe);
    unlink(so.sock);
    lsock = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lsock < 0 || bind(lsock, (struct sockaddr *)&a, sizeof a) || listen(lsock, 4)) {
        fprintf(stderr, "sim: no control socket at %s: %s\n", so.sock, strerror(errno));
        exit(2);
    }
#endif
    sock_nonblock(lsock);
    printf("sim: control socket %s\n", so.sock);
    fflush(stdout);
}

// the socket file goes at quit; on Windows only while it still names this process (a later simulator may have replaced
// a file this one had stopped answering on)
static void socket_unpublish(void)
{
#ifdef _WIN32
    char now[sizeof so.owner] = "";
    FILE *f = fopen(so.sock, "r");
    if (!f) return;
    size_t n = fread(now, 1, sizeof now - 1, f);
    fclose(f);
    now[n] = 0;
    if (strcmp(now, so.owner) == 0) remove(so.sock);
#else
    unlink(so.sock);
#endif
}

static void send_all(int fd, const char *s)
{
    size_t n = strlen(s);
    while (n) {
        ssize_t k = sock_write(fd, s, n);
        if (k < 0 && sock_again()) { usleep(1000); continue; }   // a non-blocking client
        if (k <= 0) return;
        s += k; n -= (size_t)k;
    }
}

// Clients stay connected as long as they like: each is read without blocking, and a complete line runs as a command
// (the window keeps running while one waits). A line longer than the buffer is answered with an error.
#define MAXCLI 8
static struct { int fd; size_t have; bool skip; char buf[4096]; } cli[MAXCLI];   // skip: the rest of a too-long line
static char reply[HOST_LOG_RING * HOST_LOG_LINE + 64];

static void client_drop(int i) { sock_close(cli[i].fd); cli[i].fd = -1; }

static void client_lines(int i)
{
    char *nl;
    while (cli[i].fd >= 0 && (nl = memchr(cli[i].buf, '\n', cli[i].have))) {
        *nl = 0;
        char *l = cli[i].buf;
        while (*l == ' ' || *l == '\r') l++;
        char *e = l + strlen(l);
        while (e > l && (e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        int fd = cli[i].fd;
        if (cli[i].skip) cli[i].skip = false;     // the end of a line already answered as too long
        else if (!strcmp(l, "quit")) { send_all(fd, "ok\n.\n"); quit = true; }
        else if (*l) { host_command(l, reply, sizeof reply); send_all(fd, reply); send_all(fd, "\n.\n"); }
        size_t used = (size_t)(nl + 1 - cli[i].buf);
        memmove(cli[i].buf, nl + 1, cli[i].have - used);
        cli[i].have -= used;
    }
}

static void socket_poll(void)
{
    if (lsock < 0) return;
    int fd;
    while ((fd = (int)accept(lsock, NULL, NULL)) >= 0) {
        int i = 0;
        while (i < MAXCLI && cli[i].fd > 0) i++;
        if (i == MAXCLI) { send_all(fd, "err too many clients\n.\n"); sock_close(fd); continue; }
        sock_nonblock(fd);
        cli[i].fd = fd; cli[i].have = 0; cli[i].skip = false;
    }
    for (int i = 0; i < MAXCLI; i++) {
        if (cli[i].fd <= 0) continue;
        ssize_t k = sock_read(cli[i].fd, cli[i].buf + cli[i].have, sizeof cli[i].buf - cli[i].have);
        if (k == 0 || (k < 0 && !sock_again())) { client_drop(i); continue; }
        if (k > 0) cli[i].have += (size_t)k;
        client_lines(i);
        if (cli[i].fd > 0 && cli[i].have == sizeof cli[i].buf) { send_all(cli[i].fd, "err line too long\n.\n"); cli[i].have = 0; cli[i].skip = true; }
    }
}

int host_sim(const char *scenario)
{
    if (!so.headless) window_open();
    host_pump = window_pump;
    socket_open();
    if (scenario) {
        FILE *f = fopen(scenario, "r");
        if (!f) { perror(scenario); return 2; }
        char line[1024], reply[2048];
        while (fgets(line, sizeof line, f) && !quit) {
            char *nl = strpbrk(line, "\r\n");
            if (nl) *nl = 0;
            const char *p = line;
            while (*p == ' ' || *p == '\t') p++;
            if (!*p || *p == '#') continue;
            if (host_command(p, reply, sizeof reply)) fprintf(stderr, "%s: %s\n", scenario, reply);
        }
        fclose(f);
    }
    printf("sim: running (%s)\n", so.headless ? "headless" : host_caps & BOARD_CAP_KNOB ? "window: mouse = finger, wheel or [ ] = knob, \\ or Enter = its press, P shot, R record, Esc quit"
                                                                  : "window: mouse = finger, Up/Down = buttons, P shot, R record, Esc quit");
    fflush(stdout);
    while (!quit) {
        host_sleep_until(host_now() + 1.0 / 60);
        window_pump();
        socket_poll();
    }
    if (lsock >= 0) { sock_close(lsock); socket_unpublish(); }
    return 0;
}
