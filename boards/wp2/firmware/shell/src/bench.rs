// SPDX-License-Identifier: MIT
//! The console's `sramtest` (boards/wp2 board.c): one drawing loop of figOS's, timed where it is linked (the image, in
//! PSRAM, fetched through the SPI1 cache the frame also goes through) and from a copy on the UI thread's stack (SRAM,
//! if that is where the stock put the stack: the answer says where it is). figOS's thread asks; the UI tick runs it.
use core::sync::atomic::{AtomicU32, Ordering};

const COPY_MAX: usize = 1024;

// the loop (Thumb address), its length to copy, its argument; 0: nothing asked
static ASK: [AtomicU32; 3] = [const { AtomicU32::new(0) }; 3];
// PSRAM ms, copy ms, the copy's address; ready once DONE is 1
static OUT: [AtomicU32; 3] = [const { AtomicU32::new(0) }; 3];
static DONE: AtomicU32 = AtomicU32::new(0);

/// figOS's thread: false while one runs or the loop is longer than the copy holds.
#[unsafe(no_mangle)]
extern "C" fn wp2_bench_start(code: u32, len: u32, arg: u32) -> bool {
    if len as usize > COPY_MAX || ASK[0].load(Ordering::Acquire) != 0 {
        return false;
    }
    DONE.store(0, Ordering::Relaxed);
    ASK[1].store(len, Ordering::Relaxed);
    ASK[2].store(arg, Ordering::Relaxed);
    ASK[0].store(code, Ordering::Release);
    true
}

/// figOS's thread: [PSRAM ms, copy ms, the copy's address] once it ran.
#[unsafe(no_mangle)]
extern "C" fn wp2_bench_result(out: &mut [u32; 3]) -> bool {
    if DONE.load(Ordering::Acquire) == 0 {
        return false;
    }
    for (o, v) in out.iter_mut().zip(&OUT) {
        *o = v.load(Ordering::Relaxed);
    }
    true
}

/// UI thread, each tick.
pub fn tick() {
    let code = ASK[0].load(Ordering::Acquire);
    if code == 0 {
        return;
    }
    let (len, arg) = (ASK[1].load(Ordering::Relaxed) as usize, ASK[2].load(Ordering::Relaxed));
    #[repr(align(8))]
    struct Copy([u8; COPY_MAX]);
    let mut copy = Copy([0; COPY_MAX]);
    unsafe { core::ptr::copy_nonoverlapping((code & !1) as *const u8, copy.0.as_mut_ptr(), len) };
    unsafe { core::arch::asm!("dsb", "isb") };
    let linked = unsafe { core::mem::transmute::<usize, extern "C" fn(u32)>(code as usize) };
    let copied = unsafe { core::mem::transmute::<usize, extern "C" fn(u32)>(copy.0.as_ptr() as usize | 1) };
    // each twice, the second timed: both start with the frame's rows as the first pass left them
    let time = |f: extern "C" fn(u32)| {
        f(arg);
        let t = crate::millis();
        f(arg);
        crate::millis().wrapping_sub(t)
    };
    OUT[0].store(time(linked), Ordering::Relaxed);
    OUT[1].store(time(copied), Ordering::Relaxed);
    OUT[2].store(copy.0.as_ptr() as u32, Ordering::Relaxed);
    ASK[0].store(0, Ordering::Release);
    DONE.store(1, Ordering::Release);
}
