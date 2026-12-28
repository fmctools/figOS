// SPDX-License-Identifier: MIT (moved from cmf-watch-sdk firmwares/figos/wp2-stub; see ../../README.md)
//! The figOS stub: the stock face's view (16) is figOS. The stub loads the figOS image (/NAND:/wp2apps/S.pkg, a
//! relocatable package, ../shell) into the RES heap and hands it the view's messages; the image is the view's proc and
//! runs figOS on a thread of its own. There is no App Loader in between. Everything else is the shared stub
//! (cmf-watch-sdk fw/wp2-stub): BLE install and INFO (Companion reads STUB_VERSION there), the face guard, OTA.
#![no_std]
#![no_main]

mod fx;
#[path = "../../motion.rs"]
mod motion;

use core::ffi::c_void;
use wp2_core::fs::{self, File};
use wp2_core::heap::{self, RES};
use wp2_core::layout::{slot_path, stub_ram, StubRam, DIR, E_NOMEM, SHELL_SLOT};
use wp2_core::load::load;
use wp2_core::pkg::HEADER_SIZE;
use wp2_stub::StubHeader;

const PRELOAD: u32 = 2;
const DELETE: u32 = 4;
const FOCUS: u32 = 7;
const DEFOCUS: u32 = 8;
const REFUSE: i32 = -2;
// the launcher's early-suspend and late-resume to the top view (cmf-watch-sdk docs/recon.md, "Screen-off and the app view")
const SUSPEND: u32 = 0x82;
const WAKE: u32 = 0x83;
// ux2sys property read, and the AOD setting's property (early-suspend reads it right after SUSPEND)
const PROP_READ: usize = 0x101A_D0E8;
const PROP_AOD: u32 = 0x6E;
// JX402 1.0.0.73 (docs/recon.md, "figOS firmware, stage 1"): the stock pull-downs' gesture lock, a counter
const GESTURE_LOCK: usize = 0x1018_EE14;
const GESTURE_UNLOCK: usize = 0x1018_EEA4;
// the stock's SDFS reader (Actions SDK sdfs.c), for res_e: sd_fopen(path) -> file or NULL, sd_fread(file, buf, len),
// sd_fclose(file) (docs/recon.md, "figOS firmware, one image")
const SD_FOPEN: usize = 0x100F_59A8;
const SD_FREAD: usize = 0x100F_5B90;
const SD_FCLOSE: usize = 0x101B_B9BC;
// early-suspend (docs/recon.md, "figOS firmware, AOD"): the top view of the stack; the panel's mode, 0 dark, 1 AOD;
// the launcher's state, whose +0x1D bit 0 makes late-resume run AOD exit
const TOP_VIEW: usize = 0x1018_94A8;
const PANEL_AOD: usize = 0x100F_0A80;
const LAUNCHER_AOD: usize = 0x3801_92C0 + 0x1D;
const FACE_VIEW: u32 = 16;
// the stock's own view table, left in app.bin as it was (the firmware's literals point at the stub's copy): its clock
// record {name, proc 0, presenter 0x1006E3F5, 0, u16 id, …} (cmf-watch-sdk docs/recon.md, "Clock record")
const STOCK_VIEWS: usize = 0x1000_04B8;
const STOCK_VIEWS_END: usize = 0x1000_13E8;
const VIEW_RECORD: usize = 0x18;
// The face's view cache (`view_cache_init2` 0x1018A4E0, its state at 0x3804398C): +0xB, signed, the index of the view
// it is loading, < 0 none. It loads one view at a time and clears it once that view is up; a view refused at PRELOAD
// (the pull-downs and side cards above) never comes up, so it stayed set and every later load was "serial load in
// progress" (0x1018A918).
const VIEW_CACHE_LOADING: usize = 0x3804_398C + 0xB;

type Proc = extern "C" fn(u32, u32, *mut c_void) -> i32;

// The shared stub's header, then what only this firmware's pack.py reads.
#[repr(C)]
struct Header {
    stub: StubHeader,
    message: extern "C" fn(*const u8, u32),
    post: extern "C" fn(*mut fx::Layer, u32, u32) -> i32,
    de: unsafe extern "C" fn(u32, u32, u32, *mut fx::Overlay, u32) -> i32,
}

#[unsafe(link_section = ".header")]
#[used]
static HEADER: Header = Header { stub: STUB, message, post: fx::post, de: fx::wp2_de };

const STUB: StubHeader = StubHeader {
    face_proc: Some(face),
    // the face's neighbours the view cache would build behind figOS (~3.2 MiB): 1 and 22 are the pull-downs,
    // 208..211 the face's side cards
    refused: &[1, 22, 208, 209, 210, 211, 0, 0],
    refuse_proc: refuse,
    aod: Some(aod),
    ..wp2_stub::HEADER
};

// In place of the ANCS parser's store of a parsed notification (FUN_100C45A4(record, len) at 0x10052B18): the stock's
// own store, and for an app it doesn't know (type 0xFF) the bundle id, which it would drop, kept in the entry: its
// length in +3 (padding, 0 in every other entry), its bytes up to +0xFB, over the end of a text that long. figOS names
// the app from it (boards/wp2/board.c note_app).
const MESSAGE_STORE: usize = 0x100C_45A4;
const MESSAGES: usize = 0x3800_BFD4;
const MESSAGE_LEN: usize = 0xFC;
const APP_ID: usize = 0x3804_83F8; // the AppIdentifier attribute the parser read, NUL-terminated, <= 64 bytes
const APP_ID_MAX: usize = 48; // ponytail: a longer id keeps its end (its name's there), the text its 130 bytes
extern "C" fn message(record: *const u8, len: u32) {
    let store: extern "C" fn(*const u8, u32) = unsafe { core::mem::transmute(MESSAGE_STORE | 1) };
    store(record, len);
    let id = |k: usize| unsafe { ((APP_ID + k) as *const u8).read_volatile() };
    let Some(entry) = (0..10).map(|slot| (MESSAGES + slot * MESSAGE_LEN) as *mut u8).find(|&e| unsafe { e.read() } == 1)
    else {
        return;
    };
    if unsafe { entry.add(1).read() } != 0xFF {
        return;
    }
    let whole = (0..64).take_while(|&k| id(k) != 0).count();
    let n = whole.min(APP_ID_MAX);
    let at = 0xFB - n;
    unsafe {
        entry.add(at - 1).write_volatile(0);
        (0..n).for_each(|k| entry.add(at + k).write_volatile(id(whole - n + k)));
        entry.add(0xFB).write_volatile(0);
        entry.add(3).write_volatile(n as u8);
    }
}

// In place of the stock AOD enter (the AOD setting is on). figOS on top: the stock AOD without its overlay (msgbox
// 0x113, drawn through VG-Lite): the launcher's AOD bit and the panel's AOD mode; figOS draws its own always-on face
// (StubRam aod, set by `face` at SUSPEND already, cleared at late-resume). Any other view on top, or the stock clock in
// figOS's place: dark.
extern "C" fn aod() {
    let top: extern "C" fn() -> u32 = unsafe { core::mem::transmute(TOP_VIEW | 1) };
    let panel: extern "C" fn(u32) = unsafe { core::mem::transmute(PANEL_AOD | 1) };
    if top() == FACE_VIEW && stub_ram().loader_state == 1 {
        stub_ram().aod = 1;
        unsafe {
            let bits = LAUNCHER_AOD as *mut u8;
            bits.write_volatile(bits.read_volatile() | 1);
        }
        panel(1);
    } else {
        panel(0);
    }
}

// No usable figOS (no S.pkg, a bad one, no memory, its PRELOAD refused): view 16 becomes the stock clock. This
// instance's record (view + 4, the view manager reads proc, presenter and id from it at every message) is pointed at
// the stock table's clock record, so from now on the manager calls the clock's presenter itself; this PRELOAD is the
// one message the stub passes on, in the presenter's form (id, view + 0x1C, msg, arg). The next PRELOAD of view 16
// comes back to the stub (the copy's record) and tries figOS again.
fn stock_clock(view_id: u32, data: *mut c_void) -> i32 {
    let Some(rec) = (STOCK_VIEWS..STOCK_VIEWS_END)
        .step_by(VIEW_RECORD)
        .find(|&r| unsafe { ((r + 0x10) as *const u16).read() } == FACE_VIEW as u16)
    else {
        return REFUSE;
    };
    let presenter = unsafe { ((rec + 8) as *const usize).read() };
    if presenter == 0 {
        return REFUSE;
    }
    unsafe { ((data as usize - 0x1C + 4) as *mut usize).write_volatile(rec) };
    let presenter: extern "C" fn(u32, *mut c_void, u32, u32) -> i32 = unsafe { core::mem::transmute(presenter) };
    presenter(view_id, data, PRELOAD, 0)
}

// The refused views' proc: no PRELOAD, and the face's view cache free to load the next view (VIEW_CACHE_LOADING).
extern "C" fn refuse(_view_id: u32, msg: u32, _data: *mut c_void) -> i32 {
    if msg != PRELOAD {
        return 0;
    }
    unsafe { (VIEW_CACHE_LOADING as *mut i8).write_volatile(-1) };
    REFUSE
}

// ----- the watch awake at a time figOS asks for (an alarm), out of deep sleep too: one entry of the stock's own scheduler
// for work in deep sleep (cmf-watch-sdk docs/recon.md, "Period tasks", stub 45), whose hardware alarm it sets. Here and
// not in the image: the stock may delete the face's view while the watch sleeps, and the image with it; the panel's
// wake then brings the view, and figOS, back. The image gets the table at PRELOAD (WAKER_MSG) and registers it with the
// time in the entry's first word (ms on the stock's clock, bit 0 clear; 0: none): the stub has no writable statics.
// Due: the panel's full wake lock for LIGHT_MS (the time then has bit 0 set), or until figOS lets it go.
const WAKER_MSG: u32 = 0xF160;
const LIGHT_LOCK: u32 = 0xF3; // free: the stock's locks are view ids and 0x113, 0x11F…; the App Loader isn't here
const LIGHT_MS: u32 = 10_000;
const WAKE_LOCK: usize = 0x101B_59A8;
const WAKE_UNLOCK: usize = 0x100C_1858;

#[repr(C)]
struct Waker {
    process: extern "C" fn(u32, u32, *mut u32),
    check: extern "C" fn(u32, u32, *mut u32) -> bool,
    timeout: extern "C" fn(u32, u32, *mut u32) -> i32,
}
static WAKER: Waker = Waker { process: waker_run, check: waker_due, timeout: waker_next };

extern "C" fn waker_due(now: u32, _: u32, at: *mut u32) -> bool {
    let at = unsafe { at.read_volatile() };
    at != 0 && now.wrapping_sub(at) as i32 >= 0
}

extern "C" fn waker_next(now: u32, _: u32, at: *mut u32) -> i32 {
    match unsafe { at.read_volatile() } {
        0 => -1,
        at => (at.wrapping_sub(now) as i32).max(0),
    }
}

// the stock's work queue; it also runs right after the registration
extern "C" fn waker_run(now: u32, hi: u32, at: *mut u32) {
    if !waker_due(now, hi, at) {
        return;
    }
    let on = unsafe { at.read_volatile() } & 1 == 0;
    unsafe { at.write_volatile(if on { now.wrapping_add(LIGHT_MS) | 1 } else { 0 }) };
    let f: extern "C" fn(u32) = unsafe { core::mem::transmute((if on { WAKE_LOCK } else { WAKE_UNLOCK }) | 1) };
    f(LIGHT_LOCK);
}

fn lock(on: bool) {
    let f: extern "C" fn() = unsafe { core::mem::transmute((if on { GESTURE_LOCK } else { GESTURE_UNLOCK }) | 1) };
    f();
}

// The firmware image carries figOS in res_e (/NAND:E/S.pkg): a package there whose header (with its body CRC) differs
// from the installed one is copied over it, once after each flash. The copy goes to the slot's .tmp file first, then
// replaces the package, as a BLE install does.
fn install(sd_path: &[u8], slot: u8) {
    let open: extern "C" fn(*const u8) -> *mut c_void = unsafe { core::mem::transmute(SD_FOPEN | 1) };
    let read: extern "C" fn(*mut c_void, *mut u8, i32) -> i32 = unsafe { core::mem::transmute(SD_FREAD | 1) };
    let close: extern "C" fn(*mut c_void) = unsafe { core::mem::transmute(SD_FCLOSE | 1) };
    let sd = open(sd_path.as_ptr());
    if sd.is_null() {
        return;
    }
    let mut buf = [0u8; 1024];
    let mut have = [0u8; HEADER_SIZE];
    let mut file: File = [0; 0x2C];
    let same = fs::open(&mut file, &slot_path(slot, false), fs::READ) >= 0 && {
        let ok = fs::read_exact(&mut file, &mut have);
        fs::close(&mut file);
        ok
    };
    let head = read(sd, buf.as_mut_ptr(), HEADER_SIZE as i32) == HEADER_SIZE as i32;
    if head && !(same && have == buf[..HEADER_SIZE]) {
        let tmp = slot_path(slot, true);
        fs::mkdir(DIR);
        fs::unlink(&tmp);
        if fs::open(&mut file, &tmp, fs::WRITE | fs::CREATE) >= 0 {
            let mut ok = fs::write(&mut file, &buf[..HEADER_SIZE]) == HEADER_SIZE as i32;
            while ok {
                let n = read(sd, buf.as_mut_ptr(), buf.len() as i32);
                if n <= 0 {
                    break;
                }
                ok = fs::write(&mut file, &buf[..n as usize]) == n;
            }
            ok &= fs::close(&mut file) >= 0;
            let pkg = slot_path(slot, false);
            if ok {
                fs::unlink(&pkg);
                ok = fs::rename(&tmp, &pkg) >= 0;
            }
            if !ok {
                fs::unlink(&tmp); // ponytail: a full disk keeps the old package (or none: the boot splash stays)
            }
        }
    }
    close(sd);
}

// The figOS image's view proc, loaded at PRELOAD. StubRam's loader_* fields hold it (the shared stub's view.rs uses
// them for the App Loader, which this firmware does not run); loader_active stays 0, so the loader slot is free.
fn shell(ram: &StubRam) -> Proc {
    unsafe { core::mem::transmute(((ram.loader_block + ram.loader_entry) | 1) as usize) }
}

fn release(ram: &mut StubRam) {
    unsafe { heap::free(RES, ram.loader_block as *mut u8) };
    ram.loader_block = 0;
    ram.loader_state = 0;
}

// view 16
extern "C" fn face(view_id: u32, msg: u32, data: *mut c_void) -> i32 {
    let ram = stub_ram();
    if msg == PRELOAD {
        install(b"/NAND:E/S.pkg\0", SHELL_SLOT);
        if ram.loader_state == 1 {
            // a second PRELOAD without DELETE: the old instance lets go of its view first
            shell(ram)(u32::from(ram.loader_view), DELETE, core::ptr::null_mut());
            release(ram);
        }
        ram.loader_view = view_id as u16;
        match load(SHELL_SLOT, &mut ram.load_file, &mut ram.load_scratch) {
            Ok((block, h)) => {
                ram.loader_block = block as u32;
                ram.loader_size = h.image_size;
                ram.loader_entry = h.entry;
                ram.loader_state = 1;
            }
            Err(e) => ram.loader_state = if e == E_NOMEM { 3 } else { 2 },
        }
    }
    if ram.loader_state != 1 {
        return if msg == PRELOAD { stock_clock(view_id, data) } else { REFUSE };
    }
    if u32::from(ram.loader_view) != view_id {
        return 0; // a view whose instance another view took over
    }
    // the screen sleeps with the AOD setting on: figOS draws the always-on face, so the image must not pause its
    // display (it would at SUSPEND); WAKE ends it (and the shared stub's wp2_wake clears it too)
    if msg == SUSPEND {
        let read: extern "C" fn(u32) -> u32 = unsafe { core::mem::transmute(PROP_READ | 1) };
        if read(PROP_AOD) as u8 != 0 {
            ram.aod = 1;
            return 0;
        }
    }
    if msg == WAKE {
        ram.aod = 0;
    }
    // the stub has no writable statics: loader_focus keeps the stock gesture-lock counter balanced
    match msg {
        FOCUS if ram.loader_focus == 0 => {
            ram.loader_focus = 1;
            lock(true)
        }
        DEFOCUS | DELETE if ram.loader_focus != 0 => {
            ram.loader_focus = 0;
            lock(false)
        }
        _ => {}
    }
    let rc = shell(ram)(view_id, msg, data);
    if msg == PRELOAD && rc < 0 {
        release(ram);
        ram.loader_state = 3;
        return stock_clock(view_id, data);
    }
    if msg == PRELOAD {
        shell(ram)(view_id, WAKER_MSG, &raw const WAKER as *mut c_void);
    }
    if msg == DELETE {
        release(ram);
    }
    rc
}
