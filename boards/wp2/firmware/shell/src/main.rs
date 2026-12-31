// SPDX-License-Identifier: MIT (the stock bridge ported from cmf-watch-sdk fw/wp2-loader and firmwares/figos/shell;
// see ../../README.md)
//! The figOS image (S.pkg). The figOS stub (../stub) loads it and calls `figos_view` with view 16's messages on the
//! stock UI thread; at LAYOUT it takes the view's surface, an LVGL object for touch and crown, a timer, a memory arena,
//! and starts figOS (../.., C) on a thread of its own. The `wp2_*` functions are what boards/wp2/wp2.h declares; they
//! run on figOS's thread and talk to the UI thread through atomics and the event queue.
#![no_std]
#![no_main]

macro_rules! stock {
    ($addr:expr, fn($($t:ty),*) $(-> $r:ty)?) => {
        unsafe { core::mem::transmute::<usize, extern "C" fn($($t),*) $(-> $r)?>($addr as usize) }
    };
}

mod audio;
mod bench;
mod de;
#[path = "../../motion.rs"]
mod motion;
mod motor;
mod notes;
mod surface;

use core::ffi::c_void;
use core::ptr::{addr_of_mut, null_mut};
use core::sync::atomic::{AtomicBool, AtomicU32, AtomicUsize, Ordering};
use wp2_core::chan::{parse_store, store_header, STORE_HEADER, STORE_MAX};
use wp2_core::events::{map_key, popup_covers, Event, Queue, CROWN, PAUSE, RESUME, TOUCH_DOWN, TOUCH_MOVE, TOUCH_UP};
use wp2_core::fs;
use wp2_core::chan::{listening, MSG_MAX};
use wp2_core::layout::{data_path, stub_ram, APP_V11, E_IO, KICK_MAGIC, SHELL_SLOT};
use wp2_core::memory::{ALIGN, SERVICE_HEADROOM};
use wp2_core::model::WP2;
use wp2_core::pkg::crc32;
use wp2_core::port;
use wp2_core::stock::*;

const PRELOAD: u32 = 2;
const LAYOUT: u32 = 3;
const DELETE: u32 = 4;
const FOCUS: u32 = 7;
const DEFOCUS: u32 = 8;
// the panel came on again (0x1018E004, "view 16 repaint display"): the stock has resumed LVGL and drawn the view, black
const DISPLAY_ON: u32 = 0xC;
const KEY: u32 = 0xD;
const SUSPEND: u32 = 0x82;
const WAKE: u32 = 0x83;
const REFUSE: i32 = -2;
// the stub's own: data is its entry for the stock's deep-sleep scheduler (stub/src/main.rs, WAKER)
const WAKER_MSG: u32 = 0xF160;
// a key this soon after WAKE is the one that woke the panel
const WAKE_KEY_MS: u32 = 1500;
// a shell-only event kind (wp2_core::events has 1…13): a palm covered the glass, figOS locks
const COVER: u8 = 0x40;
// another: the panel doesn't show figOS's last frame any more, every pixel again
const REPAINT: u8 = 0x41;
// lowest preemptible priority (idle is 15): every stock thread but standby, actlog and shell_uart runs first, so figOS
// cannot stall BLE, sensors or the UI (cmf-watch-sdk docs/recon.md)
const PRIO: i32 = 14;
// the C heap: as much of the RES heap as keeps the stock's floor, at least MIN (two RGB888 frames, the text cache, a
// transition snapshot; cmf-watch-sdk docs/specs/2026-12-19-figos-firmware-design.md, "Measured"). Not more than it
// uses: out of RES memory the stock's allocator stops for good and the watch resets (recon.md, "JHeap never returns
// NULL"), and 3.5 MiB left it 971 KB, 462 at the lowest. Big passing buffers come from wp2_res_alloc
const ARENA_MIN: u32 = 2560 * 1024;
const ARENA_MAX: u32 = 2944 * 1024;
const TASK_STACK: u32 = 16 * 1024;
const NONE: u8 = 0xFF;
// JX402 1.0.0.73: set to 1 at "ota app start" (0x10058294), never cleared (the OTA ends in a reboot): the stock is
// updating, figOS stays paused till then
const OTA_STARTED: usize = 0x3804_84E1;
// sys_reboot(type) (0x100EEFF4, the console's AT REBOOT)
const SYS_REBOOT: usize = 0x100E_EFF5;
// how long DELETE waits for figOS's thread to stop where it holds no stock lock (wp2_event)
const STOP_MS: u32 = 500;
// figOS's thread silent this long (not in wp2_event, no file call): hung, the watch restarts (a dark or frozen face
// otherwise stays till the battery runs out). Boot, a frame, an installed app's callback (250 ms) and a NAND write are
// all far under it
const HANG_MS: u32 = 20_000;

// LVGL
const FLAG_CLICKABLE: u32 = 2;
const PRESSED: u32 = 1;
const PRESSING: u32 = 2;
const PRESS_LOST: u32 = 3; // the stock took the finger: no RELEASED follows
const RELEASED: u32 = 8;
const KNOB: u32 = 0x2D; // vendor event: param points to the i32 crown step

type Obj = *mut c_void;
type Cb = extern "C" fn(*mut c_void);

unsafe extern "C" {
    fn wp2_figos_main(arg: *mut c_void);
    fn wp2_rtos_run();
    fn xTaskCreate(f: unsafe extern "C" fn(*mut c_void), name: *const u8, stack: u32, arg: *mut c_void, prio: u32,
                   out: *mut c_void) -> i32;
}

// ----- state shared by the UI thread (figos_view, its timer and input callback) and figOS's thread -----
static QUEUE: Queue = Queue::new();
static DEFOCUSED: AtomicBool = AtomicBool::new(false);
static SUSPENDED: AtomicBool = AtomicBool::new(false);
static EVENT_PAUSED: AtomicBool = AtomicBool::new(false);
// millis() | 1 of the last WAKE; the panel was asleep (the next key only wakes it)
static WOKE_AT: AtomicU32 = AtomicU32::new(0);
static ASLEEP: AtomicBool = AtomicBool::new(false);
// the finger's last down or move point (x << 16 | y as u16): the lift's point is off by up to 80 px on the watch
static LAST_AT: AtomicU32 = AtomicU32::new(0);
static MOVE_QUEUED: AtomicBool = AtomicBool::new(false);
// the touch a move belongs to: queued before a lift, it must not read the next touch's point
static TOUCH_NO: AtomicU32 = AtomicU32::new(0);
// when the finger was at LAST_AT (ms)
static LAST_MS: AtomicU32 = AtomicU32::new(0);
static KEEP_ON: AtomicBool = AtomicBool::new(false);
static SLEEP_REQ: AtomicBool = AtomicBool::new(false);
static WAKE_HELD: AtomicBool = AtomicBool::new(false);
// the stub's scheduler entry (WAKER_MSG), 0: a stub without one
static WAKER: AtomicU32 = AtomicU32::new(0);
// UI thread: figOS was started (or failed to: once)
static STARTED: AtomicBool = AtomicBool::new(false);
static RUNNING: AtomicBool = AtomicBool::new(false);
// DELETE asks figOS's thread to stop; it says it has, in wp2_event
static STOP: AtomicBool = AtomicBool::new(false);
static STOPPED: AtomicBool = AtomicBool::new(false);
// millis() of figOS's thread's last sign of life (wp2_event, wp2_file_io); the UI thread's last tick
static BEAT: AtomicU32 = AtomicU32::new(0);
static TICK_AT: AtomicU32 = AtomicU32::new(0);
static ARENA: [AtomicUsize; 2] = [AtomicUsize::new(0), AtomicUsize::new(0)];
// figOS's blocks of the RES heap beside the arena (wp2_res_alloc)
static BLOCKS: [AtomicUsize; 4] = [const { AtomicUsize::new(0) }; 4];
// UI thread only
static mut HIT: Obj = null_mut();
static mut TIMER: *mut c_void = null_mut();

#[repr(C, align(8))]
struct ThreadBuf([u8; 0x118 + 0x2000]);
// k_thread (0x118) + the scheduler's stack (figOS's tasks have their own, from the arena); inside the image block
static mut THREAD: ThreadBuf = ThreadBuf([0; 0x118 + 0x2000]);

pub fn millis() -> u32 {
    stock!(SYS_CLOCK_TICK_GET, fn() -> u64)() as u32
}

// the stock printk (JX402 1.0.0.73, boards/wp2/rtos.c host_log): what went wrong at LAYOUT, on the UART
fn log(fmt: &core::ffi::CStr, a: u32) {
    stock!(0x101B_A195, fn(*const u8, u32))(fmt.as_ptr().cast(), a);
}

fn sleep(ms: u32) {
    stock!(OS_SLEEP, fn(u32))(ms)
}

pub fn event_paused() -> bool {
    EVENT_PAUSED.load(Ordering::Acquire)
}

// the fonts this image was linked against, on NOR from the figOS firmware (build.rs fonts)
fn fonts_match() -> bool {
    let at = const_u32(env!("FIGOS_FONTS_AT")) as *const u32;
    let head = unsafe { [at.read_volatile(), at.add(1).read_volatile(), at.add(3).read_volatile()] };
    head == [u32::from_le_bytes(*b"figO"), u32::from_le_bytes(*b"Sfnt"), const_u32(env!("FIGOS_FONTS_HASH"))]
}

const fn const_u32(s: &str) -> u32 {
    let (b, mut i, mut n) = (s.as_bytes(), 0, 0u32);
    while i < b.len() {
        n = n * 10 + (b[i] - b'0') as u32;
        i += 1;
    }
    n
}

// ----- view 16 -----

#[unsafe(no_mangle)]
#[unsafe(link_section = ".entry")]
pub extern "C" fn figos_view(view_id: u32, msg: u32, data: *mut c_void) -> i32 {
    match msg {
        PRELOAD => {
            if !fonts_match() {
                return REFUSE; // another firmware's NOR: figOS would draw text from whatever lies there
            }
            if heap_offer() < ARENA_MIN {
                return REFUSE; // no room for figOS's heap: the stub shows the stock clock, not a black face
            }
            stock!(VIEW_LAYOUT, fn(u32) -> i32)(view_id)
        }
        LAYOUT => {
            layout(view_id, data);
            0
        }
        FOCUS | DEFOCUS => {
            // a DEFOCUS while asleep is the AOD overlay, not a view over figOS
            DEFOCUSED.store(msg == DEFOCUS && !ASLEEP.load(Ordering::Relaxed), Ordering::Release);
            if msg == FOCUS {
                // the stock resumes LVGL's drawing on focus; the panel is on
                surface::REPAUSE.store(true, Ordering::Relaxed);
                SUSPENDED.store(false, Ordering::Release);
            }
            pause_tick();
            0
        }
        SUSPEND | WAKE => {
            ASLEEP.store(msg == SUSPEND, Ordering::Relaxed);
            SUSPENDED.store(msg == SUSPEND, Ordering::Release);
            WOKE_AT.store(if msg == WAKE { millis() | 1 } else { 0 }, Ordering::Relaxed);
            pause_tick();
            0
        }
        DISPLAY_ON => {
            surface::REPAUSE.store(true, Ordering::Relaxed);
            0
        }
        KEY => {
            key(data);
            0
        }
        surface::FRAME_READY_MSG => {
            pause_tick();
            surface::on_message();
            0
        }
        WAKER_MSG => {
            WAKER.store(data as u32, Ordering::Relaxed);
            0
        }
        DELETE => {
            delete();
            0
        }
        _ => 0,
    }
}

fn layout(view_id: u32, data: *mut c_void) {
    let disp = unsafe { *(data as *const Obj) };
    let scr = stock!(LV_DISP_GET_SCR_ACT, fn(Obj) -> Obj)(disp);
    surface::VIEW_ID.store(view_id, Ordering::Relaxed);
    surface::SURFACE.store(unsafe { *(data as *const u32).add(1) }, Ordering::Relaxed);
    surface::VIEW_CTX.store(data as u32 - 0x1C, Ordering::Relaxed);
    surface::DISP.store(disp as u32, Ordering::Relaxed);
    // a full-size image without a source draws nothing and takes touch and crown (a KNOB callback makes it the
    // display's knob object)
    let hit = stock!(LV_IMG_CREATE, fn(Obj) -> Obj)(scr);
    stock!(LV_OBJ_SET_SIZE, fn(Obj, i32, i32))(hit, 466, 466);
    stock!(LV_OBJ_ADD_FLAG, fn(Obj, u32))(hit, FLAG_CLICKABLE);
    for filter in [PRESSED, PRESSING, PRESS_LOST, RELEASED, KNOB] {
        stock!(LV_OBJ_ADD_EVENT_CB, fn(Obj, Cb, u32, *mut c_void) -> *mut c_void)(hit, input, filter, null_mut());
    }
    stock!(LV_DISP_ADD_KNOB_OBJ, fn(Obj))(hit);
    let timer = stock!(LV_TIMER_CREATE, fn(Cb, u32, *mut c_void) -> *mut c_void)(tick, 10, null_mut());
    unsafe { (HIT, TIMER) = (hit, timer) };
}

// UI tick: figOS starts once the view's surface has its two buffers, which it gets with the focus, after LAYOUT
fn start() {
    if STARTED.load(Ordering::Relaxed) || !surface::usable() {
        return;
    }
    STARTED.store(true, Ordering::Relaxed);
    surface::lvgl(false);
    let Some((p, n)) = take_arena() else {
        return log(c"[figos] no memory for the arena (%u bytes at most)\n", heap_offer()); // a black face
    };
    ARENA[0].store(p as usize, Ordering::Relaxed);
    ARENA[1].store(n as usize, Ordering::Relaxed);
    QUEUE.clear();
    let buf = unsafe { &mut *addr_of_mut!(THREAD) };
    // os_thread_create(buf, size, entry, p1, p2, p3, prio, options, delay_ms); figOS (prio 14) does not run before
    // this UI-thread pass ends
    let tid = stock!(OS_THREAD_CREATE, fn(*mut u8, u32, extern "C" fn(u32, u32, u32), u32, u32, u32, i32, u32, i32) -> u32)(
        buf.0.as_mut_ptr(), buf.0.len() as u32, thread, 0, 0, 0, PRIO, 0, 0,
    );
    if tid == 0 {
        free_arena();
        return log(c"[figos] no thread (%d)\n", 0);
    }
    log(c"[figos] started, arena %u bytes\n", n);
    STOP.store(false, Ordering::Relaxed);
    STOPPED.store(false, Ordering::Relaxed);
    BEAT.store(millis(), Ordering::Relaxed);
    RUNNING.store(true, Ordering::Release);
    // the BLE installer refuses to replace S.pkg while it runs; the host channel's MSG reaches figOS (wp2_link_recv)
    let ram = stub_ram();
    ram.inbox.clear();
    ram.app_flags = APP_V11;
    ram.running_slot = SHELL_SLOT;
    hold_face(true);
}

// The image block is freed right after this returns: no thread, timer or LVGL object may point into it.
fn delete() {
    if RUNNING.swap(false, Ordering::AcqRel) {
        // aborted inside a stock call (a frame posted, a file, a lock held) it left the UI thread stuck: the OTA's
        // launcher exit timed out. figOS (the lowest priority) gets the CPU while this waits, and stops in wp2_event.
        STOP.store(true, Ordering::Release);
        let at = millis();
        while !STOPPED.load(Ordering::Acquire) && millis().wrapping_sub(at) < STOP_MS {
            sleep(2);
        }
        stock!(K_THREAD_ABORT, fn(*mut u8))(addr_of_mut!(THREAD) as *mut u8);
        let ram = stub_ram();
        ram.running_slot = NONE;
        ram.app_flags = 0;
        ram.inbox.clear();
    }
    motor::off();
    audio::stop();
    wake(false);
    hold_face(false);
    // the composer done with figOS's last frame (it runs above the UI thread), then the stock's buffers are its own
    surface::end_move();
    let at = millis();
    while (surface::posting() || surface::held()) && millis().wrapping_sub(at) < STOP_MS {
        sleep(2);
    }
    surface::stop();
    let (hit, timer) = unsafe { (HIT, TIMER) };
    if !timer.is_null() {
        stock!(LV_TIMER_DEL, fn(*mut c_void))(timer);
    }
    if !hit.is_null() {
        stock!(LV_OBJ_DEL, fn(Obj))(hit);
    }
    unsafe { (HIT, TIMER) = (null_mut(), null_mut()) };
    free_arena();
    STARTED.store(false, Ordering::Relaxed);
}

// data: u32 key code, byte +4 = handled. The stock's back key (its right swipe) is swallowed: figOS reads its own
// swipes. The button and the crown go to figOS; nothing reaches the stock's handlers (app list, face).
// The last keys view 16 got (console `rtw`): the wrist gestures' codes are not all known yet
static KEYS: [AtomicU32; 8] = [const { AtomicU32::new(0) }; 8];
static KEYS_AT: AtomicU32 = AtomicU32::new(0);

#[unsafe(no_mangle)]
extern "C" fn wp2_keys(out: *mut u32, n: u32) -> u32 {
    let at = KEYS_AT.load(Ordering::Acquire);
    let k = n.min(8).min(at);
    for i in 0..k {
        unsafe { *out.add(i as usize) = KEYS[((at - 1 - i) % 8) as usize].load(Ordering::Relaxed) };
    }
    k
}

// a palm over the glass (the touch controller's big palm event, KEY_TP_COVER): the stock launcher's fast standby
// (0x1005DB08 → 0x100C1738) refuses while a wake lock it doesn't expect is held, and figOS's is (wake()); so figOS's
// lock goes first, figOS locks (it wakes on the face) and the panel sleeps now
const KEY_TP_COVER: u32 = 0xFFFF;
const FAST_STANDBY: u32 = 0x100C_1739;

fn key(data: *mut c_void) {
    let code = unsafe { *(data as *const u32) };
    let handled = || unsafe { *(data as *mut u8).add(4) = 1 };
    let at = KEYS_AT.fetch_add(1, Ordering::AcqRel);
    KEYS[(at % 8) as usize].store(code, Ordering::Relaxed);
    if code & 0xFFFF == KEY_BACK {
        return handled();
    }
    if code & 0xFFFF == KEY_TP_COVER && !ASLEEP.load(Ordering::Relaxed) && RUNNING.load(Ordering::Acquire) {
        handled();
        KEEP_ON.store(false, Ordering::Relaxed);
        wake(false);
        to_figos(Event { kind: COVER, ..Event::default() });
        stock!(FAST_STANDBY, fn())();
        return;
    }
    let Some(e) = map_key(code) else { return };
    handled();
    let woke = WOKE_AT.load(Ordering::Relaxed);
    if ASLEEP.swap(false, Ordering::Relaxed) || (woke != 0 && millis().wrapping_sub(woke) < WAKE_KEY_MS) {
        WOKE_AT.store(0, Ordering::Relaxed); // one key at most: the one that woke the panel
        return;
    }
    to_figos(e);
}

fn to_figos(e: Event) -> bool {
    RUNNING.load(Ordering::Acquire) && !event_paused() && QUEUE.push(e)
}

extern "C" fn input(e: *mut c_void) {
    let code = stock!(LV_EVENT_GET_CODE, fn(*mut c_void) -> u32)(e);
    let param = stock!(LV_EVENT_GET_PARAM, fn(*mut c_void) -> *mut c_void)(e);
    if code == KNOB {
        let step = if param.is_null() { 0 } else { unsafe { *(param as *const i32) } };
        if step != 0 {
            to_figos(Event { kind: CROWN, delta: step.signum() as i16, ..Event::default() });
        }
        return;
    }
    if code != PRESSED && code != PRESSING && code != PRESS_LOST && code != RELEASED {
        return;
    }
    let (x, y) = if code == RELEASED || code == PRESS_LOST {
        let at = LAST_AT.load(Ordering::Relaxed);
        ((at >> 16) as i16, at as i16)
    } else {
        // the event's parameter is the active indev
        let mut p = [-1i32; 2];
        stock!(LV_INDEV_GET_POINT, fn(*mut c_void, *mut i32))(param, p.as_mut_ptr());
        let c = |v: i32| v.clamp(i16::MIN.into(), i16::MAX.into()) as i16;
        (c(p[0]), c(p[1]))
    };
    let at = (x as u16 as u32) << 16 | y as u16 as u32;
    match code {
        PRESSED => {
            TOUCH_NO.fetch_add(1, Ordering::Release); // before LAST_AT (wp2_event reads them the other way round)
            MOVE_QUEUED.store(false, Ordering::Release);
            LAST_AT.store(at, Ordering::Release);
            to_figos(Event { kind: TOUCH_DOWN, x, y, delta: millis() as i16, ..Event::default() });
        }
        PRESSING => {
            // one move queued at most, its point read when figOS takes it (wp2_event): a slow frame gets where the
            // finger is now, and the queue keeps room for the lift
            let moved = LAST_AT.swap(at, Ordering::Relaxed) != at;
            if moved {
                LAST_MS.store(millis(), Ordering::Relaxed);
            }
            if moved && !MOVE_QUEUED.swap(true, Ordering::AcqRel)
                && !to_figos(Event { kind: TOUCH_MOVE, x, y, delta: TOUCH_NO.load(Ordering::Relaxed) as i16, ..Event::default() })
            {
                MOVE_QUEUED.store(false, Ordering::Release);
            }
        }
        _ => {
            to_figos(Event { kind: TOUCH_UP, x, y, delta: millis() as i16, ..Event::default() });
        }
    }
}

extern "C" fn tick(_timer: *mut c_void) {
    start();
    pause_tick();
    hang_tick();
    surface::tick();
    bench::tick();
    motor::watchdog();
    audio::tick(RUNNING.load(Ordering::Acquire) && !motor::PAUSED.load(Ordering::Relaxed));
    // figOS asked for the panel off (the wrist turned away): as the palm cover in key(), on the UI thread
    if SLEEP_REQ.swap(false, Ordering::AcqRel) && !ASLEEP.load(Ordering::Relaxed) && RUNNING.load(Ordering::Acquire) {
        KEEP_ON.store(false, Ordering::Relaxed);
        wake(false);
        stock!(FAST_STANDBY, fn())();
    }
    wake(KEEP_ON.load(Ordering::Relaxed) && RUNNING.load(Ordering::Acquire) && !motor::PAUSED.load(Ordering::Relaxed));
}

/// figOS sends only what changed: after the stock drew over it, or the panel came on (it takes no frame while off), all
/// of it is due. False: the queue is full, ask again.
fn repaint() -> bool {
    event_paused() || !RUNNING.load(Ordering::Acquire) || QUEUE.push(Event { kind: REPAINT, ..Event::default() })
}

// A stock popup over figOS (or another view focused) pauses it: the motor off, no events, no frames. The screen asleep
// pauses its frames only (with the AOD on the stub keeps SUSPEND from us: figOS draws its ambient face).
fn pause_tick() {
    let (flags, ids) = unsafe {
        let p = POPUP_FLAGS as *const u8;
        (p.read_volatile(), [(p.add(2) as *const u16).read_volatile(), (p.add(4) as *const u16).read_volatile()])
    };
    let ota = unsafe { (OTA_STARTED as *const u8).read_volatile() } != 0;
    let covered = DEFOCUSED.load(Ordering::Acquire) || popup_covers(flags, ids) || ota;
    motor::PAUSED.store(covered, Ordering::Release);
    let paused = covered || SUSPENDED.load(Ordering::Acquire);
    if paused == EVENT_PAUSED.swap(paused, Ordering::AcqRel) || !RUNNING.load(Ordering::Acquire) {
        return;
    }
    MOVE_QUEUED.store(false, Ordering::Release); // a move the clear below drops
    if paused {
        QUEUE.clear();
        QUEUE.push(Event { kind: PAUSE, ..Event::default() });
    } else if !QUEUE.push(Event { kind: RESUME, ..Event::default() }) {
        QUEUE.clear();
        QUEUE.push(Event { kind: RESUME, ..Event::default() });
    }
}

// A hung figOS (a loop that never yields, a deadlock among its tasks) can't be stopped safely mid-call: the watch
// restarts. Not while a stock OTA runs (figOS is paused, and the OTA reboots anyway). A gap in the UI thread's own ticks
// (the system asleep, the UI busy) counts from now: only figOS silent while the UI ran is a hang.
fn hang_tick() {
    let now = millis();
    if now.wrapping_sub(TICK_AT.swap(now, Ordering::Relaxed)) > 1000 {
        BEAT.store(now, Ordering::Relaxed);
    }
    let ota = unsafe { (OTA_STARTED as *const u8).read_volatile() } != 0;
    if !RUNNING.load(Ordering::Acquire) || ota || now.wrapping_sub(BEAT.load(Ordering::Relaxed)) < HANG_MS {
        return;
    }
    log(c"[figos] hung: no sign of life for %u ms, restarting\n", now.wrapping_sub(BEAT.load(Ordering::Relaxed)));
    stock!(SYS_REBOOT, fn(u32))(70); // (the reason board.c board_diag shows)
}

fn wake(on: bool) {
    if WAKE_HELD.swap(on, Ordering::AcqRel) == on {
        return;
    }
    // the wake lock's owner id: the face's view
    if on { stock!(WAKE_LOCK, fn(u32))(16) } else { stock!(WAKE_UNLOCK, fn(u32))(16) }
}

// The launcher's "return to watch face" would jump to view 16 again: off while figOS runs (cmf-watch-sdk docs/recon.md,
// "Return to watch face")
fn hold_face(on: bool) {
    unsafe { (RETURN_CB as *mut u32).write_volatile(if on { 0 } else { RETURN_CLOCK }) };
}

// The RES heap's free space above the stock's floor (the reserve its own views need), as the loader's memory service
// granted it (cmf-watch-sdk fw/wp2-loader/src/memory.rs).
fn take_arena() -> Option<(*mut u8, u32)> {
    let (p, n) = port::with_heap_lock(|| {
        let heap = unsafe { port::heap_snapshot(&WP2) }.ok()?;
        let n = heap.grantable(ARENA_MAX, ALIGN, SERVICE_HEADROOM);
        if n < ARENA_MIN {
            return None;
        }
        let p = unsafe { port::alloc_unchecked(&WP2, wp2_core::heap::RES, n, ALIGN) };
        if p.is_null() {
            return None;
        }
        if !unsafe { port::heap_snapshot(&WP2) }.is_ok_and(|h| h.keeps_stock_reserve()) {
            unsafe { port::free(&WP2, wp2_core::heap::RES, p) };
            return None;
        }
        Some((p, n))
    })?;
    unsafe { p.write_bytes(0, n as usize) };
    Some((p, n))
}

fn heap_offer() -> u32 {
    port::with_heap_lock(|| unsafe { port::heap_snapshot(&WP2) }.map_or(0, |h| h.grantable(u32::MAX, ALIGN, SERVICE_HEADROOM)))
}

// A big buffer figOS holds for a while (a transition's picture, a recording) that its arena has no room for: from the RES
// heap when the stock's floor stays free, else NULL. figOS's thread only.
#[unsafe(no_mangle)]
extern "C" fn wp2_res_alloc(n: u32) -> *mut u8 {
    let Some(slot) = BLOCKS.iter().find(|b| b.load(Ordering::Relaxed) == 0) else { return null_mut() };
    let p = port::with_heap_lock(|| unsafe {
        match port::heap_snapshot(&WP2) {
            Ok(h) if h.grantable(n, ALIGN, SERVICE_HEADROOM) >= n => port::alloc_unchecked(&WP2, wp2_core::heap::RES, n, ALIGN),
            _ => null_mut(),
        }
    });
    slot.store(p as usize, Ordering::Relaxed);
    p
}

// false: not one of wp2_res_alloc's
#[unsafe(no_mangle)]
extern "C" fn wp2_res_free(p: *mut u8) -> bool {
    let Some(slot) = BLOCKS.iter().find(|b| !p.is_null() && b.load(Ordering::Relaxed) == p as usize) else { return false };
    slot.store(0, Ordering::Relaxed);
    port::with_heap_lock(|| unsafe { port::free(&WP2, wp2_core::heap::RES, p) });
    true
}

fn free_arena() {
    for b in &BLOCKS {
        wp2_res_free(b.load(Ordering::Relaxed) as *mut u8);
    }
    let p = ARENA[0].swap(0, Ordering::Relaxed) as *mut u8;
    ARENA[1].store(0, Ordering::Relaxed);
    port::with_heap_lock(|| unsafe { port::free(&WP2, wp2_core::heap::RES, p) });
}

// ----- figOS's thread -----

extern "C" fn thread(_: u32, _: u32, _: u32) {
    unsafe {
        if xTaskCreate(wp2_figos_main, c"main".as_ptr().cast(), TASK_STACK, null_mut(), 1, null_mut()) == 1 {
            wp2_rtos_run();
        }
    }
    park()
}

fn park() -> ! {
    loop {
        sleep(1000);
    }
}

#[unsafe(no_mangle)]
extern "C" fn wp2_millis() -> u32 {
    millis()
}

// The stock's PMU clock, ms in 125 ms steps: it runs in deep sleep (0x100E5B58, cmf-watch-sdk docs/recon.md, "Period
// tasks"). It keeps its sum in RAM without a lock, and the stock's scheduler calls it too: no interrupt in between
#[unsafe(no_mangle)]
extern "C" fn wp2_clock() -> u64 {
    let primask: u32;
    unsafe { core::arch::asm!("mrs {}, PRIMASK", "cpsid i", out(reg) primask) };
    let ms = stock!(0x100E_5B59, fn() -> u64)();
    unsafe { core::arch::asm!("msr PRIMASK, {}", in(reg) primask) };
    ms
}

// The watch awake with its panel lit in ms, through deep sleep and figOS's own end (the stub's WAKER); 0: not any more,
// and what a wake lit is let go
#[unsafe(no_mangle)]
extern "C" fn wp2_wake_in(ms: u32) {
    let ops = WAKER.load(Ordering::Relaxed);
    if ops == 0 {
        return;
    }
    let at = if ms == 0 { 0 } else { ((wp2_clock() as u32).wrapping_add(ms) & !1).max(2) };
    stock!(0x101B_9F09, fn(u32, u32, u32) -> i32)(ops, at, 0);
    stock!(WAKE_UNLOCK, fn(u32))(0xF3);
}

// figOS's thread asleep for ms (the stock's threads run meanwhile); from any context of figOS's, its scheduler's too
#[unsafe(no_mangle)]
extern "C" fn wp2_sleep(ms: u32) {
    sleep(ms)
}

#[unsafe(no_mangle)]
extern "C" fn wp2_event(timeout_ms: u32, out: &mut Event) -> bool {
    let start = millis();
    loop {
        BEAT.store(millis(), Ordering::Relaxed);
        // the one place figOS's thread holds no stock lock: it stops here for DELETE
        if STOP.load(Ordering::Acquire) {
            STOPPED.store(true, Ordering::Release);
            park();
        }
        if let Some(mut e) = QUEUE.pop() {
            if e.kind == TOUCH_MOVE {
                let mine = || TOUCH_NO.load(Ordering::Acquire) as i16 == e.delta;
                if mine() {
                    MOVE_QUEUED.store(false, Ordering::Release);
                }
                let at = LAST_AT.load(Ordering::Acquire);
                if mine() {
                    (e.x, e.y) = ((at >> 16) as i16, at as i16);
                }
                e.delta = LAST_MS.load(Ordering::Relaxed) as i16; // (mine only told whose it is)
            }
            *out = e;
            return true;
        }
        let spent = millis().wrapping_sub(start);
        if spent >= timeout_ms {
            return false;
        }
        // (5 ms for 1 asked made every frame's wait longer). Paused, nothing but the RESUME is waited for: fewer wake-ups
        // with the screen off. ponytail: the panel's first frame up to 15 ms later; a k_wakeup from pause_tick has none
        sleep((timeout_ms - spent).min(if event_paused() { 20 } else { 5 }));
    }
}

#[unsafe(no_mangle)]
extern "C" fn wp2_unix_time() -> i64 {
    // rtc_app: the RTC device at +4, 0 until the phone set the clock (0x100C14B4, 0x100C1458)
    const RTC_APP: u32 = 0x2FFB_449C;
    const ZONE_MAX: i32 = 14 * 3600;
    if unsafe { ((RTC_APP + 4) as *const u32).read_volatile() } == 0 {
        return -1;
    }
    let mut raw = [0u8; 16];
    stock!(RTC_GET_TIME, fn(*mut u8))(raw.as_mut_ptr());
    let zone = stock!(TIME_ZONE, fn() -> i32)();
    let zone = if zone.abs() <= ZONE_MAX { zone as i64 } else { 0 }; // never synced: not a real offset
    let (second, minute, hour, day, month) = (raw[0] as i64, raw[1] as i64, raw[2] as i64, raw[3] as i64, raw[4] as i64);
    let year = u16::from_le_bytes([raw[6], raw[7]]) as i64;
    // days from civil (Howard Hinnant's algorithm), the stock clock's local time back to UTC
    let (y, m) = if month <= 2 { (year - 1, month + 9) } else { (year, month - 3) };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let doy = (153 * m + 2) / 5 + day - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    let days = era * 146097 + doe - 719468;
    days * 86400 + hour * 3600 + minute * 60 + second - zone
}

// the phone's offset from UTC in seconds (its time sync sets it), i32::MIN before one
#[unsafe(no_mangle)]
extern "C" fn wp2_zone() -> i32 {
    const RTC_APP: u32 = 0x2FFB_449C;
    if unsafe { ((RTC_APP + 4) as *const u32).read_volatile() } == 0 {
        return i32::MIN;
    }
    let zone = stock!(TIME_ZONE, fn() -> i32)();
    if zone.abs() <= 14 * 3600 { zone } else { i32::MIN }
}

#[unsafe(no_mangle)]
extern "C" fn wp2_battery(charger: &mut bool, charging: &mut bool) -> i32 {
    let capacity = stock!(POWER_CAPACITY, fn() -> i32)();
    if capacity < 0 {
        return -1;
    }
    let status = stock!(POWER_STATUS, fn() -> i32)();
    *charging = status == 3;
    *charger = stock!(POWER_DC5V, fn() -> i32)() > 0;
    capacity.clamp(0, 100)
}

#[unsafe(no_mangle)]
extern "C" fn wp2_vibrate(duty_permille: u16) {
    // the stock PWM's ~31 Hz (cmf-watch-sdk docs/recon.md "Stock PWM frequency"); 0 Hz never ran the motor
    motor::motor(duty_permille, 31);
}

#[unsafe(no_mangle)]
extern "C" fn wp2_sleep_now() {
    SLEEP_REQ.store(true, Ordering::Release);
}

#[unsafe(no_mangle)]
extern "C" fn wp2_keep_screen_on(on: bool) {
    KEEP_ON.store(on, Ordering::Relaxed);
}

// the screen sleeps into figOS's always-on display (StubRam aod: the figOS stub's AOD hook, cleared at late-resume)
#[unsafe(no_mangle)]
extern "C" fn wp2_ambient() -> bool {
    unsafe { core::ptr::read_volatile(&stub_ram().aod) != 0 }
}

// The phone, read from the stock's RAM (JX402 1.0.0.73; cmf-watch-sdk docs/recon.md "figOS firmware, phone link and
// messages"). linkFlag: SetLinkFlg 0x100D0990 sets it once the phone app synced the time, ClearLinkFlg 0x100D0948 clears it
const LINK_FLAG: usize = 0x3804_AE43;
// the message list FUN_100C45A4 fills (ANCS and the phone app): 10 entries, +0 recency (1 newest, 0 empty), +4 time
const MESSAGES: usize = 0x3800_BFD4;
const MESSAGE_LEN: usize = 0xFC;
// figOS thread only: the (slot, time) of the entry last posted (None before the first call), and the entry to post
// next as it read at the last call
static mut NOTE_SEEN: Option<Option<(usize, u32)>> = None;
static mut NOTE_LAST: [u8; MESSAGE_LEN] = [0; MESSAGE_LEN];

fn message_byte(slot: usize, k: usize) -> u8 {
    unsafe { ((MESSAGES + slot * MESSAGE_LEN + k) as *const u8).read_volatile() }
}

#[unsafe(no_mangle)]
extern "C" fn wp2_phone_link() -> bool {
    unsafe { (LINK_FLAG as *const u8).read_volatile() != 0 }
}

// a wp2apps host (FMC Companion) is on the link: it never sends the time sync that sets the stock's link flag
#[unsafe(no_mangle)]
extern "C" fn wp2_host_link() -> bool {
    listening(stub_ram().host_key)
}

// The entries that came since the last one posted, oldest first (notes.rs), one a call; each once it read the same at
// two calls: the stock writes it in place, so this one call later
#[unsafe(no_mangle)]
extern "C" fn wp2_note(out: &mut [u8; MESSAGE_LEN]) -> bool {
    let ranks: [u8; notes::SLOTS] = core::array::from_fn(|slot| message_byte(slot, 0));
    let times: [u32; notes::SLOTS] =
        core::array::from_fn(|slot| u32::from_le_bytes(core::array::from_fn(|k| message_byte(slot, 4 + k))));
    let (seen, last) = unsafe { (&mut *addr_of_mut!(NOTE_SEEN), &mut *addr_of_mut!(NOTE_LAST)) };
    let posted = *seen.get_or_insert_with(|| ranks.iter().position(|&r| r == 1).map(|slot| (slot, times[slot])));
    let Some(slot) = notes::next(&ranks, &times, posted) else { return false };
    let e: [u8; MESSAGE_LEN] = core::array::from_fn(|k| message_byte(slot, k));
    // its rank (byte 0) moves when another comes: only the message itself has to hold still
    let stable = e[1..] == last[1..];
    *last = e;
    if !stable {
        return false;
    }
    *seen = Some(Some((slot, u32::from_le_bytes([e[4], e[5], e[6], e[7]]))));
    *out = e;
    true
}

// the entry of this recency (1 newest … 10), read the same twice
#[unsafe(no_mangle)]
extern "C" fn wp2_message(rank: i32, out: &mut [u8; MESSAGE_LEN]) -> bool {
    let Some(slot) = (0..10).find(|&slot| i32::from(message_byte(slot, 0)) == rank) else { return false };
    let read = || core::array::from_fn::<u8, MESSAGE_LEN, _>(|k| message_byte(slot, k));
    let e = read();
    if e != read() || i32::from(e[0]) != rank {
        return false;
    }
    *out = e;
    true
}

#[unsafe(no_mangle)]
extern "C" fn wp2_present_rgb(px: *const u8, x0: i32, y0: i32, x1: i32, y1: i32) -> i32 {
    surface::queue(px as u32, [x0 as i16, y0 as i16, x1 as i16, y1 as i16])
}

#[unsafe(no_mangle)]
extern "C" fn wp2_rgb_busy() -> bool {
    surface::busy()
}

#[unsafe(no_mangle)]
extern "C" fn wp2_arena(bytes: &mut usize) -> *mut u8 {
    *bytes = ARENA[1].load(Ordering::Relaxed);
    ARENA[0].load(Ordering::Relaxed) as *mut u8
}

#[unsafe(no_mangle)]
extern "C" fn wp2_exit(_code: i32) -> ! {
    // figOS's Restart (esp_restart): the watch restarts; a parked figOS would leave a frozen face
    stock!(SYS_REBOOT, fn(u32))(71); // (Diagnostics: figOS asked, not the stock)
    park()
}

// ----- figOS's settings blob: /NAND:/wp2apps/S.dat (the file the App Loader kept for the shell slot, so settings
// carry over), a 12-byte header with its CRC, written to S.new and renamed over -----

#[unsafe(no_mangle)]
extern "C" fn wp2_save(data: *const u8, len: i32) -> i32 {
    let len = len as usize;
    if len > STORE_MAX || (data.is_null() && len > 0) {
        return -1;
    }
    let (dat, new) = (data_path(SHELL_SLOT, false), data_path(SHELL_SLOT, true));
    fs::unlink(&new);
    if len == 0 {
        fs::unlink(&dat);
        return 0;
    }
    let bytes = unsafe { core::slice::from_raw_parts(data, len) };
    let mut file: fs::File = [0; 0x2C];
    if fs::open(&mut file, &new, fs::WRITE | fs::CREATE) < 0 {
        return E_IO;
    }
    let ok = fs::write(&mut file, &store_header(bytes)) == STORE_HEADER as i32 && fs::write(&mut file, bytes) == len as i32;
    if fs::close(&mut file) < 0 || !ok {
        fs::unlink(&new);
        return E_IO;
    }
    fs::unlink(&dat);
    if fs::rename(&new, &dat) < 0 { E_IO } else { 0 }
}

#[unsafe(no_mangle)]
extern "C" fn wp2_load(buf: *mut u8, cap: i32) -> i32 {
    let buf = unsafe { core::slice::from_raw_parts_mut(buf, cap.max(0) as usize) };
    let mut bad = false;
    // S.new only survives a save cut between unlink and rename; a half-written one fails the CRC
    for path in [data_path(SHELL_SLOT, false), data_path(SHELL_SLOT, true)] {
        let mut file: fs::File = [0; 0x2C];
        if fs::open(&mut file, &path, fs::READ) < 0 {
            continue;
        }
        let mut h = [0u8; STORE_HEADER];
        let r = match fs::read_exact(&mut file, &mut h).then(|| parse_store(&h)).flatten() {
            Some((len, _)) if len > buf.len() => Some(-1),
            Some((len, crc)) if len == 0 || (fs::read_exact(&mut file, &mut buf[..len]) && crc32(0, &buf[..len]) == crc) => {
                Some(len as i32)
            }
            _ => None,
        };
        fs::close(&mut file);
        match r {
            Some(n) => return n,
            None => bad = true,
        }
    }
    if bad { E_IO } else { 0 }
}

// ----- the host channel (cmf-watch-sdk docs/abi-1.1.md): the stub's MSG (0x90A5) to the running slot lands in its
// inbox, and what figOS queues in the outbox goes to the host as EVENT (0xB0A6); figOS's thread is the inbox's
// consumer and the outbox's producer, as the App Loader's app thread was (fw/wp2-loader svc.rs) -----

// the oldest host message into buf: its length, 0 none, < 0 buf too small
#[unsafe(no_mangle)]
extern "C" fn wp2_link_recv(buf: *mut u8, cap: u32) -> i32 {
    let inbox = &stub_ram().inbox;
    let Some(m) = inbox.peek(0) else { return 0 };
    let n = usize::from(m.len);
    if buf.is_null() || (cap as usize) < n {
        return -1;
    }
    unsafe { core::ptr::copy_nonoverlapping(m.data.as_ptr(), buf, n) };
    inbox.pop();
    n as i32
}

// a message to the host (1..=MSG_MAX bytes): 0 queued, -107 no host listening, -11 the outbox full
#[unsafe(no_mangle)]
extern "C" fn wp2_link_send(data: *const u8, len: u32) -> i32 {
    let len = len as usize;
    if data.is_null() || !(1..=MSG_MAX).contains(&len) {
        return -1;
    }
    let ram = stub_ram();
    if !listening(ram.host_key) {
        return -107;
    }
    if !ram.outbox.push(SHELL_SLOT, unsafe { core::slice::from_raw_parts(data, len) }) {
        return -11;
    }
    // the stub sends it to a K host now instead of on the host's next frame
    if ram.kick_magic == KICK_MAGIC && ram.kick != 0 {
        let kick: extern "C" fn() = unsafe { core::mem::transmute(ram.kick as usize) };
        kick();
    }
    0
}

// ----- figOS's flash partitions as files (boards/wp2/part.c): n bytes at off of the file at path, read into buf or
// written from it, in place; bytes done or < 0. Opened and closed per call, so FAT's sector cache is on the NAND when
// it returns (a power cut keeps what was answered). A write never seeks past the end: part.c sizes the file first,
// since FAT's grown area isn't 0xFF -----

#[unsafe(no_mangle)]
extern "C" fn wp2_file_io(path: *const core::ffi::c_char, off: u32, buf: *mut u8, n: u32, write: bool) -> i32 {
    if path.is_null() || (buf.is_null() && n > 0) {
        return -1;
    }
    BEAT.store(millis(), Ordering::Relaxed); // (making the 2 MB store at the first boot is a long run of these)
    let path = unsafe { core::ffi::CStr::from_ptr(path) }.to_bytes_with_nul();
    let mut file: fs::File = [0; 0x2C];
    if fs::open(&mut file, path, if write { fs::WRITE | fs::CREATE } else { fs::READ }) < 0 {
        return E_IO;
    }
    let mut done = 0usize;
    let n = n as usize;
    if fs::seek(&mut file, off) >= 0 {
        while done < n {
            let r = if write {
                fs::write(&mut file, unsafe { core::slice::from_raw_parts(buf.add(done), n - done) })
            } else {
                fs::read(&mut file, unsafe { core::slice::from_raw_parts_mut(buf.add(done), n - done) })
            };
            if r <= 0 {
                break;
            }
            done += r as usize;
        }
    }
    if fs::close(&mut file) < 0 && write {
        return E_IO;
    }
    done as i32
}

// the file at path gone: 0, < 0 an error (boards/wp2/board.c, a figOS app taken from W.pkg)
#[unsafe(no_mangle)]
extern "C" fn wp2_file_remove(path: *const core::ffi::c_char) -> i32 {
    if path.is_null() {
        return -1;
    }
    fs::unlink(unsafe { core::ffi::CStr::from_ptr(path) }.to_bytes_with_nul())
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    // a fault goes through the Zephyr fatal handler and reboots the watch
    unsafe { core::arch::asm!("udf #0", options(noreturn)) }
}
