// SPDX-License-Identifier: MIT (ported from cmf-watch-sdk fw/wp2-stub/src/fx.rs)
//! figOS's transitions on the stock's composer (../../motion.rs). Two hooks, both on the stock's display threads, whose
//! stacks have ~200 bytes to spare: layers are written in place in the stock's array, and nothing here blocks but the
//! stock's own calls. The code is in NOR and outlives the image; the state is the image's, by StubRam `open_timer`
//! (Cinder's, unused in this firmware; 0 while no image runs).
use crate::motion::{band, repaint, slide, zoom, Motion, HOLD, IDLE, LIVE, ONE, W, ZOOM_IN};
use core::sync::atomic::Ordering::{Acquire, Relaxed, Release};
use wp2_core::layout::stub_ram;
use wp2_core::stock::SYS_CLOCK_TICK_GET;

macro_rules! stock {
    ($addr:expr, fn($($t:ty),*) $(-> $r:ty)?) => {
        unsafe { core::mem::transmute::<usize, extern "C" fn($($t),*) $(-> $r)?>($addr as usize) }
    };
}

// JX402 1.0.0.73 (cmf-watch-sdk docs/recon.md, "Page dots", "Transitions on the composer")
const POST: usize = 0x1010_184D; // display_composer_post(layers, count, flags)
const DE_COMPOSE: usize = 0x2FFB_35BD; // the display engine driver's compose
const BLEND: u8 = 2; // over what is below, by the colour's alpha
/// The colour of a layer with pixels, which nothing else reads: scale it (4096 = 1).
const SCALED: u32 = 0x5A5A_0000;
const RGB_888: u32 = 1;
const ALL: [i32; 4] = [0, 0, W - 1, W - 1];

/// ui_layer_t; areas are x1, y1, x2, y2, both ends in.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Layer {
    buf: u32, // graphic_buffer_t, 0: `color`
    color: u32,
    crop: [i16; 4],
    frame: [i16; 4],
    blending: u8,
    _pad: [u8; 2],
    resident: u8, // 0: the composer holds a reference to `buf` until the frame is out
    cleanup: u32,
    data: u32,
}
const _: () = assert!(core::mem::size_of::<Layer>() == 0x24);
const NONE: Layer = Layer { buf: 0, color: 0, crop: [0; 4], frame: [0; 4], blending: 0, _pad: [0; 2], resident: 0, cleanup: 0, data: 0 };

fn motion() -> Option<&'static Motion> {
    unsafe { (stub_ram().open_timer as *const Motion).as_ref() }
}

pub fn now() -> u32 {
    stock!(SYS_CLOCK_TICK_GET, fn() -> u64)() as u32
}

/// Replaces `bl display_composer_post` at 0x1018D0BE, the view manager's only one.
pub extern "C" fn post(layers: *mut Layer, count: u32, flags: u32) -> i32 {
    let send = |l, n, f| stock!(POST, fn(*mut Layer, u32, u32) -> i32)(l, n, f);
    let Some(m) = motion() else { return send(layers, count, flags) };
    let phase = m.phase.load(Acquire);
    if phase == IDLE || !(1..=3).contains(&count) {
        return send(layers, count, flags);
    }
    let own = |k: usize| unsafe { layers.add(k).read() };
    // figOS's own frame is here: the stock's again
    if phase == HOLD && (0..count as usize).any(|k| { let b = own(k).buf; b != 0 && unsafe { *((b + 0xC) as *const u32) } == m.next.load(Relaxed) }) {
        m.phase.store(IDLE, Relaxed);
        return send(layers, count, flags);
    }
    // the stock's frames that don't show are done with, as its view manager drops its own
    for k in 0..count as usize {
        let l = own(k);
        if l.cleanup != 0 {
            stock!(l.cleanup, fn(u32))(l.data);
        }
    }
    let t = now();
    // (the stock's array has 3, its layers are the last `count`)
    let end = unsafe { layers.add(count as usize) };
    let (live, k) = (m.how.load(Relaxed) == LIVE, m.want.load(Acquire));
    let n = if live {
        unsafe { put(end.sub(1), m.bufs[k as usize & 1].as_ptr() as u32, 0, ALL, 0, 0) };
        1
    } else {
        compose(m, end, m.out(t))
    };
    // FIRST_ and LAST_POST_IN_FRAME: all of the panel
    let r = send(unsafe { end.sub(n) }, n as u32, flags | 3);
    if live {
        m.shown.store(k, Release); // (the composer holds it by now)
    }
    if phase != HOLD {
        let gap = t.wrapping_sub(m.last.swap(t, Relaxed));
        m.posts.fetch_add(1, Relaxed);
        if gap < 500 {
            m.ms.fetch_add(gap, Relaxed);
            m.worst.fetch_max(gap, Relaxed);
        }
        if !live || m.want.load(Acquire) != k {
            repaint();
        }
    }
    r
}

/// The frame's layers, the last just before `end`: how many.
#[inline(never)]
fn compose(m: &Motion, end: *mut Layer, out: i32) -> usize {
    let how = m.how.load(Relaxed);
    let buf = |k: usize| m.bufs[k].as_ptr() as u32;
    if how >= ZOOM_IN {
        let (new, scale, dark) = zoom(how, out);
        unsafe {
            put(end.sub(3), 0, 0xFF00_0000, ALL, 0, 0);
            put(end.sub(2), buf(usize::from(new)), SCALED | scale, ALL, 0, 0);
            put(end.sub(1), 0, dark << 24, ALL, 0, 0);
        }
        return 3;
    }
    let s = slide(how, out.clamp(0, ONE));
    let mut n = 0;
    let mut add = |buf, color, r, x, y| {
        n += 1;
        unsafe { put(end.sub(n), buf, color, r, x, y) };
    };
    if let Some(r) = s.top {
        add(buf(0), 0, r, s.x, s.y);
    }
    if let Some(r) = s.under {
        if s.dark != 0 {
            add(0, s.dark << 24, r, 0, 0);
        }
        add(buf(1), 0, r, s.under_x, 0);
    }
    n
}

/// `buf` with its corner at (x, y), seen in r; without one, `color` over what is below.
#[inline(never)]
unsafe fn put(at: *mut Layer, buf: u32, color: u32, r: [i32; 4], x: i32, y: i32) {
    unsafe {
        at.write(NONE);
        (*at).buf = buf;
        (*at).color = color;
        for i in 0..4 {
            (*at).frame[i] = r[i] as i16;
            (*at).crop[i] = (r[i] - if i & 1 == 0 { x } else { y }) as i16;
        }
        if buf == 0 && color >> 24 != 0xFF {
            (*at).blending = BLEND;
        }
    }
}

/// The driver's layer, and what it has of the pixels.
#[repr(C)]
pub struct Overlay {
    pixels: *mut Pixels,
    color: u32,
    frame: [i16; 4], // x, y, w, h
    blending: u32,
    _14: u32,
}
#[repr(C)]
struct Pixels {
    size: u32,
    format: u32,
    pitch: u32,
    w: u32,
    h: u16,
    _pad: u16,
    _14: u32,
    at: u32,
}

/// Replaces the driver's compose (its API's word 0x101F6DC0), which the composer calls for each of a frame's bands: a
/// layer of ours that carries a scale gets the pixels that belong into the band, and the driver scales what has another
/// size than its frame. (dev, inst, target, layers, count on the stack): on to it with nothing of ours left on the stack.
#[unsafe(naked)]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wp2_de(dev: u32, inst: u32, target: u32, layers: *mut Overlay, count: u32) -> i32 {
    core::arch::naked_asm!(
        "push {{r0-r4, lr}}",
        "mov r0, r3",
        "ldr r1, [sp, #24]",
        "bl {scale}",
        "pop {{r0-r4, lr}}",
        "movw r12, #{lo}",
        "movt r12, #{hi}",
        "bx r12",
        scale = sym scale_layers,
        lo = const DE_COMPOSE & 0xFFFF,
        hi = const DE_COMPOSE >> 16,
    )
}

extern "C" fn scale_layers(layers: *mut Overlay, count: u32) {
    for o in unsafe { core::slice::from_raw_parts_mut(layers, count as usize) } {
        if o.pixels.is_null() || o.color & 0xFFFF_0000 != SCALED {
            continue;
        }
        let px = unsafe { &mut *o.pixels };
        match band(o.color & 0xFFFF, o.frame.map(i32::from)) {
            Some((s, d)) if px.format == RGB_888 => {
                // from the composer's own start of the band, unscaled, to ours
                let to = (s[1] - i32::from(o.frame[1])) * px.pitch as i32 + (s[0] - i32::from(o.frame[0])) * 3;
                px.at = px.at.wrapping_add(to as u32);
                (px.w, px.h) = (s[2] as u32, s[3] as u16);
                o.frame = d.map(|v| v as i16);
                o.color = 0;
            }
            _ => (o.pixels, o.color) = (core::ptr::null_mut(), 0xFF00_0000),
        }
    }
}
