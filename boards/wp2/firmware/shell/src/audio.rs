// SPDX-License-Identifier: MIT (ported from cmf-watch-sdk fw/wp2-loader/src/audio.rs and mic.rs; see ../../README.md)
//! The speaker and the mic: 16 kHz 16-bit PCM through the stock audio_track and audio_record, as the factory tests use
//! them (wp2_core::stock, AUDIO_TRACK_*, REC_*). Every stock audio call runs on the UI tick; figOS's thread only copies
//! samples into OUT and out of the mic's PCM ring, so a DELETE that stops it anywhere can't leave a stock audio lock
//! held. The track and the recorder live while figOS wants them and no stock popup covers it (a call, an alarm takes
//! the speaker), each holding a wake lock: the UI tick that feeds them runs with the panel dark too.
use core::ptr::addr_of_mut;
use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU8, Ordering};
use wp2_core::lvcmd::audio_level;
use wp2_core::stock::*;

const E_NOMEM: i32 = -12;
const KHZ: u32 = 16;
const OUT_WAKE: u32 = 0xF1;
const MIC_WAKE: u32 = 0xF2;

// ----- the speaker -----
/// 190 ms at 16 kHz on top of the track's own 2 KiB; the UI tick runs every 10 ms.
const RING: usize = 6 * 1024;
static mut OUT: [u8; RING] = [0; RING];
// free-running byte counts: HEAD written by figOS's thread, TAIL by the UI thread
static HEAD: AtomicU32 = AtomicU32::new(0);
static TAIL: AtomicU32 = AtomicU32::new(0);
static WANT: AtomicBool = AtomicBool::new(false);
// a create failed: writes answer E_NOMEM until figOS closes (no new try every tick)
static FAILED: AtomicBool = AtomicBool::new(false);
static VOLUME: AtomicU8 = AtomicU8::new(75);
static VOLUME_DIRTY: AtomicBool = AtomicBool::new(true);
// UI thread only: (track, its stream)
static mut TRACK: (u32, u32) = (0, 0);

/// Bytes taken (whole samples; fewer when the ring is full), or E_NOMEM: no track could be made.
#[unsafe(no_mangle)]
extern "C" fn wp2_audio_write(p: *const u8, n: u32) -> i32 {
    if FAILED.load(Ordering::Acquire) {
        return E_NOMEM;
    }
    WANT.store(true, Ordering::Release);
    let head = HEAD.load(Ordering::Relaxed);
    let n = n.min(RING as u32 - head.wrapping_sub(TAIL.load(Ordering::Acquire))) & !1;
    let at = head as usize % RING;
    let first = (n as usize).min(RING - at);
    let (r, src) = unsafe { (&mut *addr_of_mut!(OUT), core::slice::from_raw_parts(p, n as usize)) };
    r[at..at + first].copy_from_slice(&src[..first]);
    r[..n as usize - first].copy_from_slice(&src[first..]);
    HEAD.store(head.wrapping_add(n), Ordering::Release);
    n as i32
}

/// Bytes waiting to go to the track.
#[unsafe(no_mangle)]
extern "C" fn wp2_audio_queued() -> u32 {
    HEAD.load(Ordering::Acquire).wrapping_sub(TAIL.load(Ordering::Acquire))
}

/// The track goes (what waits is dropped); the next write makes a new one.
#[unsafe(no_mangle)]
extern "C" fn wp2_audio_close() {
    WANT.store(false, Ordering::Release);
    FAILED.store(false, Ordering::Release);
}

#[unsafe(no_mangle)]
extern "C" fn wp2_audio_volume(percent: u8) {
    VOLUME.store(percent, Ordering::Relaxed);
    VOLUME_DIRTY.store(true, Ordering::Release);
}

fn max_level() -> u8 {
    let cfg = unsafe { (AUDIO_CFG as *const u32).read_volatile() };
    if cfg == 0 { 16 } else { unsafe { ((cfg + 2) as *const u8).read_volatile() } }
}

fn speaker(run: bool) {
    let t = unsafe { &mut *addr_of_mut!(TRACK) };
    if !run || !WANT.load(Ordering::Acquire) {
        if t.0 != 0 {
            stock!(AUDIO_TRACK_STOP, fn(u32) -> i32)(t.0);
            stock!(AUDIO_TRACK_DESTROY, fn(u32) -> i32)(t.0);
            stock!(WAKE_UNLOCK, fn(u32))(OUT_WAKE);
            *t = (0, 0);
        }
        TAIL.store(HEAD.load(Ordering::Acquire), Ordering::Release); // late after a pause or a close: dropped
        return;
    }
    if t.0 == 0 {
        if FAILED.load(Ordering::Acquire) {
            return;
        }
        // (stream type, rate in kHz, 16-bit, mono, no outer stream, no event callback, no user data)
        let h = stock!(AUDIO_TRACK_CREATE, fn(u32, u32, u32, u32, u32, u32, u32) -> u32)(AUDIO_STREAM_TYPE, KHZ, 1, 1, 0, 0, 0);
        let s = if h == 0 { 0 } else { stock!(AUDIO_TRACK_GET_STREAM, fn(u32) -> u32)(h) };
        if s == 0 {
            if h != 0 {
                stock!(AUDIO_TRACK_DESTROY, fn(u32) -> i32)(h);
            }
            FAILED.store(true, Ordering::Release);
            return;
        }
        stock!(AUDIO_TRACK_START, fn(u32) -> i32)(h);
        stock!(WAKE_LOCK, fn(u32))(OUT_WAKE);
        *t = (h, s);
        VOLUME_DIRTY.store(true, Ordering::Release);
    }
    if VOLUME_DIRTY.swap(false, Ordering::AcqRel) {
        let level = audio_level(VOLUME.load(Ordering::Relaxed), max_level());
        stock!(AUDIO_TRACK_SET_VOLUME, fn(u32, u32) -> i32)(t.0, level.into());
    }
    let space = stock!(STREAM_GET_SPACE, fn(u32) -> i32)(t.1);
    let tail = TAIL.load(Ordering::Relaxed);
    let mut n = (HEAD.load(Ordering::Acquire).wrapping_sub(tail).min(space.max(0) as u32) & !1) as usize;
    let mut at = tail as usize % RING;
    let r = unsafe { &*addr_of_mut!(OUT) };
    while n > 0 {
        let chunk = n.min(RING - at);
        let wrote = stock!(AUDIO_TRACK_WRITE, fn(u32, *const u8, u32) -> i32)(t.0, r[at..].as_ptr(), chunk as u32);
        if wrote <= 0 {
            break;
        }
        TAIL.fetch_add(wrote as u32, Ordering::AcqRel);
        if wrote as usize != chunk {
            break;
        }
        n -= chunk;
        at = (at + chunk) % RING;
    }
}

// ----- the mic -----
/// The stock's ring and ours, one buffer from the media heap (as the factory test's): 256 ms of mono, 128 of stereo.
const STREAM_SIZE: u32 = 4096;
const PCM_SIZE: u32 = 8192;
static MIC_WANT: AtomicBool = AtomicBool::new(false);
static MIC_FAILED: AtomicBool = AtomicBool::new(false);
// [stream ring | PCM], 0 none; kept till DELETE so a read never meets a freed buffer
static MEM: AtomicU32 = AtomicU32::new(0);
// free-running byte counts of PCM: MHEAD written by the UI thread, MTAIL by figOS's
static MHEAD: AtomicU32 = AtomicU32::new(0);
static MTAIL: AtomicU32 = AtomicU32::new(0);
// UI thread only: (recorder, its stream)
static mut REC: (u32, u32) = (0, 0);

/// Recording on or off (a failure shows in wp2_mic_read).
#[unsafe(no_mangle)]
extern "C" fn wp2_mic(on: bool) {
    if on {
        MIC_FAILED.store(false, Ordering::Release);
        MTAIL.store(MHEAD.load(Ordering::Acquire), Ordering::Release); // a new recording: nothing old
    }
    MIC_WANT.store(on, Ordering::Release);
}

/// Bytes of 16-bit PCM copied to `p` as the recorder makes it (mono or two channels interleaved: tell them apart by
/// the rate), or E_NOMEM: the recorder could not be made.
#[unsafe(no_mangle)]
extern "C" fn wp2_mic_read(p: *mut u8, cap: u32) -> i32 {
    let mem = MEM.load(Ordering::Acquire);
    if MIC_FAILED.load(Ordering::Acquire) {
        return E_NOMEM;
    }
    if mem == 0 {
        return 0;
    }
    let tail = MTAIL.load(Ordering::Relaxed);
    let n = MHEAD.load(Ordering::Acquire).wrapping_sub(tail).min(cap) & !1;
    let pcm = (mem + STREAM_SIZE) as *const u8;
    for i in 0..n {
        unsafe { *p.add(i as usize) = *pcm.add(((tail + i) % PCM_SIZE) as usize) };
    }
    MTAIL.store(tail.wrapping_add(n), Ordering::Release);
    n as i32
}

fn mic_close() {
    let r = unsafe { &mut *addr_of_mut!(REC) };
    if r.0 != 0 {
        stock!(REC_STOP, fn(u32) -> i32)(r.0);
        stock!(REC_DESTROY, fn(u32) -> i32)(r.0);
        stock!(STREAM_FREE, fn(u32))(r.1);
        stock!(WAKE_UNLOCK, fn(u32))(MIC_WAKE);
        *r = (0, 0);
    }
}

fn mic(run: bool) {
    if !run || !MIC_WANT.load(Ordering::Acquire) {
        return mic_close();
    }
    let r = unsafe { &mut *addr_of_mut!(REC) };
    if r.0 == 0 {
        if MIC_FAILED.load(Ordering::Acquire) {
            return;
        }
        let mut mem = MEM.load(Ordering::Relaxed);
        if mem == 0 {
            mem = stock!(PS_ALLOC, fn(u32) -> u32)(STREAM_SIZE + PCM_SIZE);
            MEM.store(mem, Ordering::Release);
        }
        let s = if mem == 0 { 0 } else { stock!(RING_STREAM, fn(u32, u32) -> u32)(mem, STREAM_SIZE) };
        // (stream type 5, 16 kHz in, 16 kHz out, 16-bit, mono, the stream)
        let h = if s == 0 { 0 } else { stock!(REC_CREATE, fn(u32, u32, u32, u32, u32, u32) -> u32)(5, KHZ, KHZ, 1, 1, s) };
        if h == 0 {
            if s != 0 {
                stock!(STREAM_FREE, fn(u32))(s);
            }
            MIC_FAILED.store(true, Ordering::Release);
            return;
        }
        stock!(REC_START, fn(u32) -> i32)(h);
        stock!(WAKE_LOCK, fn(u32))(MIC_WAKE);
        *r = (h, s);
    }
    // what the recorder made; when figOS hasn't taken PCM, the newest is dropped
    let pcm = (MEM.load(Ordering::Relaxed) + STREAM_SIZE) as *mut u8;
    loop {
        let head = MHEAD.load(Ordering::Relaxed);
        let room = PCM_SIZE - head.wrapping_sub(MTAIL.load(Ordering::Acquire));
        let at = head % PCM_SIZE;
        let want = room.min(PCM_SIZE - at) & !3;
        let have = stock!(STREAM_LENGTH, fn(u32) -> i32)(stock!(REC_STREAM, fn(u32) -> u32)(r.0));
        if have < 4 || want == 0 {
            break;
        }
        let got = stock!(REC_READ, fn(u32, *mut u8, u32) -> i32)(r.0, unsafe { pcm.add(at as usize) }, (have as u32).min(want) & !3);
        if got <= 0 {
            break;
        }
        MHEAD.store(head.wrapping_add(got as u32), Ordering::Release);
    }
}

// ----- the UI thread -----
/// UI tick: `run` false (a stock popup over figOS, figOS stopped) closes both.
pub fn tick(run: bool) {
    speaker(run);
    mic(run);
}

/// DELETE, figOS's thread stopped: everything closed and given back.
pub fn stop() {
    WANT.store(false, Ordering::Release);
    MIC_WANT.store(false, Ordering::Release);
    tick(false);
    FAILED.store(false, Ordering::Release);
    MIC_FAILED.store(false, Ordering::Release);
    let mem = MEM.swap(0, Ordering::AcqRel);
    if mem != 0 {
        stock!(PS_FREE, fn(u32))(mem);
    }
}
