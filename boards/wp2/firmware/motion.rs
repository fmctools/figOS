// SPDX-License-Identifier: MIT (the technique: cmf-watch-sdk fw/wp2-stub/src/fx.rs, docs/recon.md "Transitions on the
// composer")
//! A screen transition as the display's own work: two still RGB888 pictures of figOS's that the composer moves at each
//! vsync, so it runs at the panel's rate while figOS draws nothing. The state (in the image, shell/src/surface.rs) and
//! the maths, for both halves: the image writes it on figOS's thread, the stub's hooks (stub/src/fx.rs) read it on the
//! stock's display threads, which run above figOS's: a read sees no half-written position (`pos` has two, `at` says
//! which). Compiled into both; its tests: `rustc --test motion.rs`.
#![allow(dead_code)]
use core::sync::atomic::{AtomicI32, AtomicU32, Ordering::*};

pub const W: i32 = 466;
pub const ONE: i32 = 65536;

/// The stock's frames pass.
pub const IDLE: u32 = 0;
/// The pictures have the panel, each vsync a frame.
pub const MOVING: u32 = 1;
/// It is over: the last position stays until figOS's own frame (`next`) comes, so nothing stale shows between them.
pub const HOLD: u32 = 2;

// how (board.h board_move_t)
pub const RIGHT: u32 = 0;
pub const UP: u32 = 1;
pub const DOWN: u32 = 2;
pub const ZOOM_IN: u32 = 3;
pub const ZOOM_OUT: u32 = 4;
/// Not a transition: figOS's frames as they come (a list that moves), `want` the one to show. The stock's surface takes
/// one only when the panel is done with the last; here the next is ready meanwhile.
pub const LIVE: u32 = 5;

#[repr(C)]
pub struct Motion {
    pub phase: AtomicU32,
    pub how: AtomicU32,
    /// the stock's graphic_buffers of the two pictures: the one on top (a zoom: the old screen), the one under it
    pub bufs: [[AtomicU32; 8]; 2],
    /// how far the top one is out (0…ONE), its speed (ONE a second), when (ms)
    pub pos: [[AtomicI32; 3]; 2],
    pub at: AtomicU32,
    /// HOLD: the pixels of figOS's next frame
    pub next: AtomicU32,
    /// LIVE: the picture figOS wants shown, the one the composer got last
    pub want: AtomicU32,
    pub shown: AtomicU32,
    /// console `fps`: frames posted, ms from the first to the last of each run, the longest gap; the last post's ms
    pub posts: AtomicU32,
    pub ms: AtomicU32,
    pub worst: AtomicU32,
    pub last: AtomicU32,
}

impl Motion {
    pub const fn new() -> Self {
        Motion {
            phase: AtomicU32::new(IDLE),
            how: AtomicU32::new(0),
            bufs: [const { [const { AtomicU32::new(0) }; 8] }; 2],
            pos: [const { [const { AtomicI32::new(0) }; 3] }; 2],
            at: AtomicU32::new(0),
            next: AtomicU32::new(0),
            want: AtomicU32::new(0),
            shown: AtomicU32::new(0),
            posts: AtomicU32::new(0),
            ms: AtomicU32::new(0),
            worst: AtomicU32::new(0),
            last: AtomicU32::new(0),
        }
    }

    pub fn place(&self, out: i32, speed: i32, now: u32) {
        let k = self.at.load(Relaxed) ^ 1;
        for (cell, v) in self.pos[k as usize & 1].iter().zip([out, speed, now as i32]) {
            cell.store(v, Relaxed);
        }
        self.at.store(k, Release);
    }

    /// Where the top one is now: on from the last word of figOS's, whose thread may get no time for a few frames.
    pub fn out(&self, now: u32) -> i32 {
        let [out, speed, at] = [0, 1, 2].map(|i| self.pos[self.at.load(Acquire) as usize & 1][i].load(Relaxed));
        let ms = (now as i32).wrapping_sub(at).clamp(0, 60);
        (out + speed / 1000 * ms).clamp(0, ONE)
    }
}

/// A slide's frame: where the top picture is (x, y; even, as the display engine takes), the under one's x, the
/// rectangles [x0, y0, x1, y1] (ends included) each is seen in, None: not at all, and the alpha of the black over the
/// under one. The rectangles don't overlap: the engine reads each of the panel's pixels once.
/// ponytail: the top picture's edge is straight, not its circle: cutting it round means redrawing its corners at each
/// vsync (ember's `cut`); worth it only if the straight edge shows on the black.
pub struct Slide {
    pub top: Option<[i32; 4]>,
    pub under: Option<[i32; 4]>,
    pub x: i32,
    pub y: i32,
    pub under_x: i32,
    pub dark: u32,
}

pub fn slide(how: u32, out: i32) -> Slide {
    let part = |of: i32| ((of as i64 * out as i64) >> 16) as i32;
    let d = part(W) & !1;
    let e = W - 1;
    let (top, under, x, y) = match how {
        UP => ([0, 0, e, e - d], [0, W - d, e, e], 0, -d),
        DOWN => ([0, d, e, e], [0, 0, e, d - 1], 0, d),
        _ => ([d, 0, e, e], [0, 0, d - 1, e], d, 0),
    };
    // what a sheet leaves of the screen under it, a riser, a page (nav.c draw_rows' 0.5 and 0.6; ember's 19/32)
    let full = match how { UP => 128, DOWN => 153, _ => 151 };
    Slide {
        top: (d < W).then_some(top),
        under: (d > 0).then_some(under),
        x,
        y,
        under_x: if how == RIGHT { -((W / 4 - part(W / 4) + 1) & !1) } else { 0 },
        dark: (full - ((full as i64 * out as i64) >> 16)) as u32,
    }
}

/// A zoom through the dark at `t`: whether it is the new screen's turn, the scale (4096 = 1), the alpha of the black.
/// ZOOM_IN (an app opening): the old one grows out of sight, the new one comes from small; ZOOM_OUT the other way round.
pub fn zoom(how: u32, t: i32) -> (bool, u32, u32) {
    const TURN: i32 = ONE * 2 / 5;
    let new = t >= TURN;
    let off = if new { (ONE - t) as i64 * ONE as i64 / (ONE - TURN) as i64 } else { t as i64 * ONE as i64 / TURN as i64 };
    let by = ((off * 1024) >> 16) as i32;
    (new, (4096 + if new == (how == ZOOM_IN) { -by } else { by }) as u32, ((off * 255) >> 16) as u32)
}

/// A scaled layer's part in the frame's rectangle [x, y, w, h]: the pixels it shows and where; None: nothing there.
/// The composer cuts a frame into 7 of these.
pub fn band(scale: u32, f: [i32; 4]) -> Option<([i32; 4], [i32; 4])> {
    let (s, c) = (scale as i32, W / 2);
    let half = (c * s) >> 12;
    let (mut src, mut dst) = ([0; 4], [0; 4]);
    for i in 0..2 {
        let from = f[i].max((c - half + 1) & !1);
        let to = (f[i] + f[i + 2]).min((c + half) & !1);
        if to - from < 2 {
            return None;
        }
        let at = |v: i32| (c + (v - c) * 4096 / s).clamp(0, W);
        let a = at(from) & !1;
        (dst[i], dst[i + 2]) = (from, to - from);
        (src[i], src[i + 2]) = (a, ((at(to) + 1) & !1).min(W) - a);
    }
    Some((src, dst))
}

/// All of the focused view (figOS's) is due at the next vsync, as the stock's drags ask for it (cmf-watch-sdk
/// docs/recon.md, "Page dots", "A frame on request"). JX402 1.0.0.73.
#[cfg(target_os = "none")]
pub fn repaint() {
    use core::mem::transmute;
    // the view manager: +0x10 its dirty area, +0x44 the focused view, +0x5E bit 0 a post is due, +0x64 its mutex
    const VIEWS: u32 = 0x3804_39B4;
    unsafe {
        let join: extern "C" fn(u32, u32, *const i16) = transmute(0x101B_EC29usize); // ui_region_merge(to, a, b)
        let lock: extern "C" fn(u32, i32) -> i32 = transmute(0x101B_E219usize); // os_mutex_lock(mutex, ms)
        let unlock: extern "C" fn(u32) -> i32 = transmute(0x1019_9DF5usize);
        let view = ((VIEWS + 0x44) as *const u32).read_volatile();
        // laid out, not hidden or paused
        if view == 0 || ((view + 0x10) as *const u8).read_volatile() & 0xD != 8 {
            return;
        }
        let area = [0i16, 0, W as i16 - 1, W as i16 - 1];
        let set = |a: u32| (a as *mut u8).write_volatile((a as *const u8).read_volatile() | 1);
        lock(VIEWS + 0x64, -1);
        join(VIEWS + 0x10, VIEWS + 0x10, area.as_ptr());
        set(view + 0x11);
        set(VIEWS + 0x5E);
        unlock(VIEWS + 0x64);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn slides_fill_the_panel_once() {
        for how in [RIGHT, UP, DOWN] {
            for out in (0..=ONE).step_by(97).chain([ONE]) {
                let s = slide(how, out);
                let area = |r: Option<[i32; 4]>| r.map_or(0, |[a, b, c, d]| {
                    assert!(a >= 0 && b >= 0 && c < W && d < W && a <= c && b <= d, "{how} {out}");
                    assert!(a % 2 == 0 && b % 2 == 0 && c % 2 == 1 && d % 2 == 1);
                    (c - a + 1) * (d - b + 1)
                });
                assert_eq!(area(s.top) + area(s.under), W * W);
                // each has pixels for all of its rectangle
                if let Some([a, b, c, d]) = s.top { assert!(a >= s.x && b >= s.y && c < s.x + W && d < s.y + W); }
                if let Some([a, _, c, _]) = s.under { assert!(a >= s.under_x && c < s.under_x + W && s.under_x % 2 == 0); }
            }
            assert_eq!((slide(how, 0).under, slide(how, ONE).top, slide(how, ONE).dark, slide(how, ONE).under_x), (None, None, 0, 0));
        }
    }

    #[test]
    fn zooms() {
        for how in [ZOOM_IN, ZOOM_OUT] {
            assert_eq!((zoom(how, 0), zoom(how, ONE)), ((false, 4096, 0), (true, 4096, 0)));
            let (a, b) = (zoom(how, ONE * 2 / 5 - 1), zoom(how, ONE * 2 / 5)); // black at the turn
            assert!(!a.0 && b.0 && a.2 >= 254 && b.2 == 255);
            assert_eq!((a.1 > 5000, b.1 < 3200), (how == ZOOM_IN, how == ZOOM_IN));
        }
    }

    #[test]
    fn bands() {
        assert_eq!(band(4096, [66, 100, 334, 66]), Some(([66, 100, 334, 66], [66, 100, 334, 66])));
        assert_eq!(band(3072, [100, 0, 266, 40]), None);
        for scale in (3072..=5120).step_by(64) {
            for f in [[0, 0, W, W], [100, 0, 266, 34], [0, 200, W, 66], [66, 400, 334, 66]] {
                let Some((s, d)) = band(scale, f) else { continue };
                for i in 0..2 {
                    assert!(s[i] >= 0 && s[i] + s[i + 2] <= W && s[i + 2] > 0 && d[i] >= f[i] && d[i] + d[i + 2] <= f[i] + f[i + 2]);
                    assert!((s[i + 2] * scale as i32 / 4096 - d[i + 2]).abs() <= 6);
                }
            }
        }
    }

    #[test]
    fn goes_on_by_itself() {
        let m = Motion::new();
        m.place(1000, 6_000_000, 500);
        assert_eq!((m.out(500), m.out(510), m.out(499)), (1000, 61_000, 1000));
        assert_eq!(m.out(9000), ONE); // clamped, and at most 60 ms ahead
        m.place(5000, 0, 520);
        assert_eq!(m.out(560), 5000);
    }
}
