// SPDX-License-Identifier: MIT
//! The console's `detest` (boards/wp2 board.c): a rectangle filled by the stock's Display Engine ("de_acts", the 2D
//! blitter its composer and LVGL use) in a buffer of figOS's. A probe: does it take RGB888 as its target, what does a
//! call cost, does the composer mind. On figOS's thread, where a renderer's fills would come from.
use core::sync::atomic::{AtomicBool, Ordering};
use wp2_core::load::sync_psram;

// stock 1.0.0.73: the Zephyr `struct device` of "de_acts" { name, config, api, state, data }. Its api is the vendor
// SDK's display_engine_driver_api (github.com/lvgl/lv_port_actions_technology, de_leopard.c; open, get_capabilities
// fill and blend compared with the stock's code): words 1 open, 2 close, 3 get_capabilities, 5 fill, 7 blend, 11 poll. fill and the
// rest of the drawing calls are in RAM, so they are called through the table.
const DE_DEV: usize = 0x101D_F060;
const RGB_888: u32 = 1; // PIXEL_FORMAT_RGB_888
const A8: u32 = 1 << 16; // PIXEL_FORMAT_A8

// display_buffer_t
#[repr(C)]
struct Desc {
    size: u32,
    format: u32,
    pitch: u32, // bytes a row
    width: u32,
    height: u16,
}
#[repr(C)]
struct Buf {
    desc: Desc,
    px_ofs: u8,
    addr: u32,
}
const _: () = assert!(core::mem::offset_of!(Buf, addr) == 24); // where the stock's fill reads it

/// w × h px at px (pitch bytes a row, PSRAM) filled with argb n times. out: the engine's output formats (bit 0:
/// RGB888), its state (display_sync_en << 8 | op_mode: 0 is "may draw"), open's answer (the instance; < 0 refused),
/// the last fill's (< 0 refused) and the last poll's (< 0: not done in 500 ms), ms for the fills, the slowest one's ms,
/// ms for one cache sync of the rows.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_fill(px: *mut u8, pitch: u32, w: u32, h: u32, argb: u32, n: u32, out: &mut [i32; 8]) {
    *out = [0; 8];
    let dev = DE_DEV as *const usize;
    let (api, data) = unsafe { (*dev.add(2) as *const usize, *dev.add(4) as *const u8) };
    let f = |i: usize| unsafe { *api.add(i) };
    let mut caps = [0u32; 5];
    stock!(f(3), fn(usize, *mut u32))(DE_DEV, caps.as_mut_ptr());
    out[0] = caps[3] as i32;
    out[1] = unsafe { (*data.add(9) as i32) << 8 | *data.add(10) as i32 };
    let inst = stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0);
    out[2] = inst;
    if inst < 0 {
        return;
    }
    let buf = Buf { desc: Desc { size: pitch * h, format: RGB_888, pitch, width: w, height: h as u16 }, px_ofs: 0, addr: px as u32 };
    let len = pitch * (h - 1) + w * 3;
    // the engine writes PSRAM past the CPU's cache: what the CPU wrote goes out first and is read again after
    let t = crate::millis();
    sync_psram(px, len);
    out[7] = crate::millis().wrapping_sub(t) as i32;
    let t = crate::millis();
    for _ in 0..n {
        let t1 = crate::millis();
        out[3] = stock!(f(5), fn(usize, i32, *const Buf, u32) -> i32)(DE_DEV, inst, &buf, argb);
        if out[3] < 0 {
            break;
        }
        out[4] = stock!(f(11), fn(usize, i32, i32) -> i32)(DE_DEV, inst, 500);
        if out[4] < 0 {
            // ponytail: the instance is left open (close waits for the command for ever); a probe, a restart frees it
            return;
        }
        out[6] = out[6].max(crate::millis().wrapping_sub(t1) as i32);
    }
    out[5] = crate::millis().wrapping_sub(t) as i32;
    stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    sync_psram(px, len);
}

// a fill the engine didn't finish in time: it isn't asked again (its instance stays open, close would wait for ever)
static GAVE_UP: AtomicBool = AtomicBool::new(false);

/// figOS's thread: one fill as a renderer would ask for it (board.c detest times it): w × h px at px (pitch bytes a
/// row) stored with argb, done when it returns 0. < 0 not done: -1 the engine gave up once, -2 `idle` and a frame of
/// figOS's is still with the composer, -3 no instance, -4 the fill refused, -5 not finished in 500 ms.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_rect(px: *mut u8, pitch: u32, w: u32, h: u32, argb: u32, idle: bool) -> i32 {
    if GAVE_UP.load(Ordering::Relaxed) {
        return -1;
    }
    if idle && crate::surface::posting() {
        return -2;
    }
    let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
    let f = |i: usize| unsafe { *api.add(i) };
    let inst = stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0);
    if inst < 0 {
        return -3;
    }
    let buf = Buf { desc: Desc { size: pitch * h, format: RGB_888, pitch, width: w, height: h as u16 }, px_ofs: 0, addr: px as u32 };
    // what the CPU wrote to these rows goes out to PSRAM and leaves its cache; nothing reads them until the engine is
    // done, so they are read from PSRAM again after it
    sync_psram(px, pitch * (h - 1) + w * 3);
    let r = stock!(f(5), fn(usize, i32, *const Buf, u32) -> i32)(DE_DEV, inst, &buf, argb);
    if r >= 0 && stock!(f(11), fn(usize, i32, i32) -> i32)(DE_DEV, inst, 500) < 0 {
        GAVE_UP.store(true, Ordering::Relaxed);
        return -5;
    }
    stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    if r < 0 { -4 } else { 0 }
}

/// figOS's thread: one blend as a renderer would ask for it (board.c deblend times it), in place: w × h px at px
/// (pitch bytes a row) are the background and the target. mask null: argb over them, its alpha the colour's. Else an
/// A8 mask (w × h, mpitch bytes a row, PSRAM) in argb's colour, its alpha times the mask. 0 done; < 0 as wp2_de_rect.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_blend(px: *mut u8, pitch: u32, w: u32, h: u32, argb: u32, mask: *mut u8, mpitch: u32) -> i32 {
    if GAVE_UP.load(Ordering::Relaxed) {
        return -1;
    }
    let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
    let f = |i: usize| unsafe { *api.add(i) };
    let inst = stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0);
    if inst < 0 {
        return -3;
    }
    let buf = Buf { desc: Desc { size: pitch * h, format: RGB_888, pitch, width: w, height: h as u16 }, px_ofs: 0, addr: px as u32 };
    let fg = Buf { desc: Desc { size: mpitch * h, format: A8, pitch: mpitch, width: w, height: h as u16 }, px_ofs: 0, addr: mask as u32 };
    sync_psram(px, pitch * (h - 1) + w * 3);
    if !mask.is_null() {
        sync_psram(mask, mpitch * (h - 1) + w);
    }
    // blend(dest, fg, fg_color, bg, bg_color): a buffer's colour is its pixels' (A8) and its alpha the plane's
    let fgp = if mask.is_null() { core::ptr::null() } else { &fg as *const Buf };
    let r = stock!(f(7), fn(usize, i32, *const Buf, *const Buf, u32, *const Buf, u32) -> i32)(DE_DEV, inst, &buf, fgp, argb, &buf, 0xFF00_0000);
    if r >= 0 && stock!(f(11), fn(usize, i32, i32) -> i32)(DE_DEV, inst, 500) < 0 {
        GAVE_UP.store(true, Ordering::Relaxed);
        return -5;
    }
    stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    if r < 0 { -4 } else { 0 }
}

/// figOS's thread: a picture as the stock moves its own: sw × sh px of RGB_888 at `src`, its rows packed,
/// scaled to w × h at px (pitch bytes a row) over black, at `alpha` (255: as it is). 0 done; < 0 as wp2_de_rect.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_picture(px: *mut u8, pitch: u32, w: u32, h: u32, src: *mut u8, sw: u32, sh: u32, alpha: u32) -> i32 {
    if GAVE_UP.load(Ordering::Relaxed) {
        return -1;
    }
    let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
    let f = |i: usize| unsafe { *api.add(i) };
    let inst = stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0);
    if inst < 0 {
        return -3;
    }
    let row = sw * 3;
    let to = Buf { desc: Desc { size: pitch * h, format: RGB_888, pitch, width: w, height: h as u16 }, px_ofs: 0, addr: px as u32 };
    let fg = Buf { desc: Desc { size: row * sh, format: RGB_888, pitch: row, width: sw, height: sh as u16 }, px_ofs: 0, addr: src as u32 };
    sync_psram(px, pitch * (h - 1) + w * 3);
    sync_psram(src, row * sh);
    let r = stock!(f(7), fn(usize, i32, *const Buf, *const Buf, u32, *const Buf, u32) -> i32)(DE_DEV, inst, &to, &fg, alpha << 24, core::ptr::null(), 0xFF00_0000);
    if r >= 0 && stock!(f(11), fn(usize, i32, i32) -> i32)(DE_DEV, inst, 500) < 0 {
        GAVE_UP.store(true, Ordering::Relaxed);
        return -5;
    }
    stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    if r < 0 { -4 } else { 0 }
}
