// SPDX-License-Identifier: MIT (ported from cmf-watch-sdk fw/wp2-loader/src/display.rs; see ../../README.md)
//! figOS's RGB888 frame goes to the panel through view 16's own surface, as is: the LCDC converts it to the panel's
//! RGB565 (cmf-watch-sdk docs/recon.md, "figOS firmware, RGB888 frames"). LVGL stops refreshing the view meanwhile.
//! figOS (app thread) queues a frame; the UI thread (the view's message, or its timer) posts it.
use core::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering};
use wp2_core::load::sync_psram;
use wp2_core::stock::{SURFACE_BEGIN_DRAW, SURFACE_BEGIN_FRAME, SURFACE_END_DRAW, SURFACE_END_FRAME, VIEW_PAUSE_DRAW,
                      VIEW_POST_MESSAGE, VIEW_RESUME_DRAW};

// the stock view dispatcher forwards messages with bit 7 set to the view's proc
pub const FRAME_READY_MSG: u32 = 0xFA;

pub static SURFACE: AtomicU32 = AtomicU32::new(0);
pub static VIEW_CTX: AtomicU32 = AtomicU32::new(0);
pub static VIEW_ID: AtomicU32 = AtomicU32::new(0);
pub static DISP: AtomicU32 = AtomicU32::new(0);
// the view got the focus back or the panel came on: the stock resumed LVGL's refresh, the next tick pauses it again and
// figOS repaints
pub static REPAUSE: AtomicBool = AtomicBool::new(false);
// a frame queued by figOS: its pixels (0: none) and its area packed x0, y0 | x1, y1 (i16 each)
static RGB_PX: AtomicU32 = AtomicU32::new(0);
static RGB_AREA: [AtomicU32; 2] = [AtomicU32::new(0), AtomicU32::new(0)];
static MESSAGE_PENDING: AtomicBool = AtomicBool::new(false);
// timing of the send (console `fps`): frames, ms queued before the post, in sync_psram, in the rest of the post, and
// from the post until the composer let go of the frame (as figOS's polling saw it)
static ST: [AtomicU32; 5] = [const { AtomicU32::new(0) }; 5];
static T_QUEUED: AtomicU32 = AtomicU32::new(0);
static T_POSTED: AtomicU32 = AtomicU32::new(0);
fn st_add(i: usize, v: u32) { ST[i].fetch_add(v, Ordering::Relaxed); }
#[unsafe(no_mangle)]
extern "C" fn wp2_surface_stats(out: *mut u32) {
    for i in 0..5 { unsafe { out.add(i).write(ST[i].swap(0, Ordering::Relaxed)) } }
}

fn at<T: Copy>(off: u32) -> T {
    unsafe { ((SURFACE.load(Ordering::Relaxed) + off) as *const T).read_volatile() }
}

pub fn usable() -> bool {
    SURFACE.load(Ordering::Relaxed) != 0 && at::<u8>(0x18) == 2 && at::<u16>(0) == 466 && at::<u16>(2) == 466
}

pub fn lvgl(on: bool) {
    let view = VIEW_CTX.load(Ordering::Relaxed);
    if view == 0 {
        return;
    }
    if on {
        stock!(VIEW_RESUME_DRAW, fn(u32, bool))(view, true);
    } else {
        stock!(VIEW_PAUSE_DRAW, fn(u32))(view);
    }
}

/// The surface's posts in flight, which the composer counts down as it lets go of a frame.
fn in_flight() -> &'static AtomicI32 {
    unsafe { &*((SURFACE.load(Ordering::Relaxed) + 0x38) as *const AtomicI32) }
}

/// The composer still reads a frame posted here.
pub fn posting() -> bool {
    usable() && in_flight().load(Ordering::Acquire) > 0
}

// a posted frame the composer never let go of (seen in the emulator: figOS waited for it, then restarted the watch):
// given up after LOST_MS with the screen on; how many, for Diagnostics
const LOST_MS: u32 = 1000;
static WAITING_SINCE: AtomicU32 = AtomicU32::new(0);
static LOST: AtomicU32 = AtomicU32::new(0);
#[unsafe(no_mangle)]
extern "C" fn wp2_frames_lost() -> u32 { LOST.load(Ordering::Relaxed) }

/// UI thread, each tick: the only one that posts, so between its look and its write only the composer's own
/// count-down can come, and the exchange then fails.
fn give_up_lost() {
    if !usable() {
        return;
    }
    let n = in_flight().load(Ordering::Acquire);
    if n < 0 { // one given up came back after all
        let _ = in_flight().compare_exchange(n, 0, Ordering::AcqRel, Ordering::Relaxed);
    }
    let now = crate::millis() | 1;
    let since = WAITING_SINCE.load(Ordering::Relaxed);
    if n <= 0 {
        WAITING_SINCE.store(0, Ordering::Relaxed);
    } else if since == 0 || crate::event_paused() {
        WAITING_SINCE.store(now, Ordering::Relaxed);
    } else if now.wrapping_sub(since) > LOST_MS && in_flight().compare_exchange(n, 0, Ordering::AcqRel, Ordering::Relaxed).is_ok() {
        LOST.fetch_add(1, Ordering::Relaxed);
        WAITING_SINCE.store(0, Ordering::Relaxed);
        crate::log(c"[figos] a frame the display kept for %u ms: given up\n", now.wrapping_sub(since));
    }
}

/// App thread: figOS's frame (466 × 466 R, G, B bytes) and the rectangle to post, inclusive. 0 queued, 1 the last one
/// is still queued, -1 not shown now (paused: dropped, RESUME repaints), -2 a bad area.
pub fn queue(px: u32, area: [i16; 4]) -> i32 {
    let [x0, y0, x1, y1] = area;
    if !(0 <= x0 && x0 <= x1 && x1 < 466 && 0 <= y0 && y0 <= y1 && y1 < 466) {
        return -2;
    }
    if crate::event_paused() || !usable() {
        return -1;
    }
    if RGB_PX.load(Ordering::Acquire) != 0 {
        return 1;
    }
    RGB_AREA[0].store((x0 as u16 as u32) | (y0 as u16 as u32) << 16, Ordering::Relaxed);
    RGB_AREA[1].store((x1 as u16 as u32) | (y1 as u16 as u32) << 16, Ordering::Relaxed);
    T_QUEUED.store(crate::millis(), Ordering::Relaxed);
    RGB_PX.store(px, Ordering::Release);
    // at most one wakeup queued; the UI timer posts the frame anyway if the message is lost. The stock send raises
    // the caller's priority for the whole post and takes a queue slot without waiting (cmf-watch-sdk display.rs).
    if !MESSAGE_PENDING.swap(true, Ordering::AcqRel) {
        let view = VIEW_ID.load(Ordering::Relaxed);
        if stock!(VIEW_POST_MESSAGE, fn(u32, u32, u32, u32) -> i32)(view, FRAME_READY_MSG, 0, 0) != 0 {
            MESSAGE_PENDING.store(false, Ordering::Release);
        }
    }
    0
}

/// App thread: the queued frame is not posted yet, or the composer still reads the last one.
pub fn busy() -> bool {
    let b = RGB_PX.load(Ordering::Acquire) != 0 || posting();
    let t = T_POSTED.load(Ordering::Relaxed);
    if !b && t != 0 && T_POSTED.swap(0, Ordering::Relaxed) == t {
        st_add(4, crate::millis().wrapping_sub(t));
    }
    b
}

/// UI thread: the view's FRAME_READY message.
pub fn on_message() {
    MESSAGE_PENDING.store(false, Ordering::Release);
    tick();
}

/// UI thread, each timer tick and on FRAME_READY.
pub fn tick() {
    give_up_lost();
    restore();
    if REPAUSE.swap(false, Ordering::Relaxed) {
        lvgl(false);
        if !crate::repaint() {
            REPAUSE.store(true, Ordering::Relaxed);
        }
    }
    if crate::event_paused() {
        RGB_PX.store(0, Ordering::Release); // dropped: figOS repaints everything on RESUME
        return;
    }
    let px = RGB_PX.load(Ordering::Acquire);
    if px == 0 || posting() {
        return;
    }
    let (a, b) = (RGB_AREA[0].load(Ordering::Relaxed), RGB_AREA[1].load(Ordering::Relaxed));
    let t0 = crate::millis();
    st_add(0, 1);
    st_add(1, t0.wrapping_sub(T_QUEUED.load(Ordering::Relaxed)));
    post_rgb(px, [a as i16, (a >> 16) as i16, b as i16, (b >> 16) as i16]);
    let t2 = crate::millis();
    st_add(3, t2.wrapping_sub(t0));
    T_POSTED.store(t2 | 1, Ordering::Relaxed);
    WAITING_SINCE.store(t2 | 1, Ordering::Relaxed);
    RGB_PX.store(0, Ordering::Release);
}

/// UI thread, the view going away: nothing queued, the stock's buffers all free again, LVGL draws the view again.
pub fn stop() {
    RGB_PX.store(0, Ordering::Release);
    restore();
    free_buffers();
    lvgl(true);
    SURFACE.store(0, Ordering::Relaxed);
    DISP.store(0, Ordering::Relaxed);
    VIEW_CTX.store(0, Ordering::Relaxed);
}

// per graphic buffer posted with RGB888 pixels: the buffer, then its stock stride word, format and pixels (buffer 0:
// nothing to restore); the surface's own format, valid while either is
static SAVED: [[AtomicU32; 4]; 2] = [const { [const { AtomicU32::new(0) }; 4] }; 2];
static SURF_FORMAT: AtomicU32 = AtomicU32::new(0);

/// The display driver's draw buffers (driver +0x18: +0x10 u8 how many, +0x1C free, +0x20 held elsewhere) count one
/// more free each time the composer is done with a frame, and only LVGL's flush takes one: figOS's frames push the
/// count past all free, and the view's destroy waits for exactly all free (0x1018F760), forever: the OTA's app
/// switch timed out. LVGL draws nothing while figOS runs (paused), so all are free.
fn free_buffers() {
    let disp = DISP.load(Ordering::Relaxed);
    if disp == 0 {
        return;
    }
    unsafe {
        let q = (*(disp as *const u32) as *const u32).add(6).read_volatile();
        let n = ((q + 0x10) as *const u8).read_volatile() as u32;
        let held = ((q + 0x20) as *const u32).read_volatile();
        ((q + 0x1C) as *mut u32).write_volatile(n + held);
    }
}

fn pending() -> bool {
    SAVED.iter().any(|b| b[0].load(Ordering::Relaxed) != 0)
}

/// The stock's own fields back in the buffers posted with RGB888 pixels, once the composer is done with them (and
/// before LVGL or a stock popup draws there).
fn restore() {
    let s = SURFACE.load(Ordering::Relaxed);
    if !pending() || (s != 0 && in_flight().load(Ordering::Acquire) > 0) {
        return;
    }
    for saved in &SAVED {
        let buf = saved[0].swap(0, Ordering::Relaxed);
        if buf == 0 || s == 0 {
            continue;
        }
        let v = |k: usize| saved[k].load(Ordering::Relaxed);
        unsafe {
            ((buf + 4) as *mut u32).write_volatile(v(1));
            ((buf + 8) as *mut u32).write_volatile(v(2));
            ((buf + 0xC) as *mut u32).write_volatile(v(3));
        }
    }
    if s != 0 {
        unsafe { ((s + 4) as *mut u32).write_volatile(SURF_FORMAT.load(Ordering::Relaxed)) };
    }
}

/// Posts the area of figOS's RGB888 frame as is. The buffer begin_draw hands out shows those pixels for this one post:
/// its fields and the surface's format are the stock's again once the composer is done (restore).
fn post_rgb(px: u32, area: [i16; 4]) {
    let s = SURFACE.load(Ordering::Relaxed);
    let (y0, y1) = (area[1] as u32, area[3] as u32 + 1);
    let t = crate::millis();
    sync_psram((px + y0 * 466 * 3) as *mut u8, (y1 - y0) * 466 * 3);
    st_add(2, crate::millis().wrapping_sub(t));
    // the dirty box emptied: the stock copies nothing into the back buffer
    unsafe { ((s + 8) as *mut [i16; 4]).write_volatile([466, 466, 0, 0]) };
    if stock!(SURFACE_BEGIN_FRAME, fn(u32) -> i32)(s) != 0 {
        return;
    }
    let mut buf = 0u32;
    if stock!(SURFACE_BEGIN_DRAW, fn(u32, u32, *mut u32) -> i32)(s, 3, &mut buf) == 0 && buf != 0 {
        // graphic_buffer: +4 stride (px) u16, +6 bpp u8, +8 format, +0xC pixels; the surface's format at +4
        let field = |off: u32| (buf + off) as *mut u32;
        if !SAVED.iter().any(|b| b[0].load(Ordering::Relaxed) == buf) {
            if !pending() {
                SURF_FORMAT.store(unsafe { ((s + 4) as *const u32).read_volatile() }, Ordering::Relaxed);
            }
            let slot = &SAVED[usize::from(SAVED[0][0].load(Ordering::Relaxed) != 0)];
            for (k, off) in [(1, 4), (2, 8), (3, 0xC)] {
                slot[k].store(unsafe { field(off).read_volatile() }, Ordering::Relaxed);
            }
            slot[0].store(buf, Ordering::Relaxed);
        }
        let stride = SAVED.iter().find(|b| b[0].load(Ordering::Relaxed) == buf).map_or(0, |b| b[1].load(Ordering::Relaxed));
        unsafe {
            field(4).write_volatile((stride & 0xFF00_0000) | 24 << 16 | 466);
            field(8).write_volatile(1); // PIXEL_FORMAT_RGB_888
            field(0xC).write_volatile(px);
            ((s + 4) as *mut u32).write_volatile(1);
        }
        stock!(SURFACE_END_DRAW, fn(u32, *const [i16; 4]) -> i32)(s, &area);
    }
    stock!(SURFACE_END_FRAME, fn(u32) -> i32)(s);
}
