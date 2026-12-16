//! The remote head's Rust: Ferrite's own code for what the radio pushes over the link, behind a small C API
//! (`main/head_core.h`).
//!
//! - Live View (LINK-47/48): `EVENT` kind 4's payloads applied with `ferrite_core::liveview::apply`, the UI readback's
//!   lines kept here (48 of them, `liveview::LINES`), read back by the C side line by line or token by token.
//! - The radio state (LINK-67): `EVENT` kind 6's parts merged into the fixed record (`ferrite_core::link::state`'s
//!   layout; the decoding as Console's `core/src/state.rs`), handed to C as a flat struct.
//!
//! All of it is used from one task (the panel's radio session), so the state is plain statics behind `unsafe`.

#![no_std]

use core::ptr::addr_of_mut;
use ferrite_core::link::state as m;
use ferrite_core::liveview::{self, Lines};

// ---- Live View ----

const LINE_MAX: usize = 240;

struct Held {
    n: usize,
    len: [u8; liveview::LINES],
    text: [[u8; LINE_MAX]; liveview::LINES],
}

impl Lines for Held {
    fn count(&self) -> usize {
        self.n
    }
    fn set_count(&mut self, n: usize) {
        let n = n.min(liveview::LINES);
        for i in self.n..n {
            self.len[i] = 0;
        }
        self.n = n;
    }
    fn line(&self, i: usize) -> &[u8] {
        if i < self.n { &self.text[i][..self.len[i] as usize] } else { &[] }
    }
    fn set_line(&mut self, i: usize, t: &[u8]) {
        if i >= liveview::LINES {
            return;
        }
        let k = t.len().min(LINE_MAX);
        self.text[i][..k].copy_from_slice(&t[..k]);
        self.len[i] = k as u8;
    }
}

struct Live {
    lines: Held,
    last: Option<u8>,
}

static mut LIVE: Live = Live {
    lines: Held { n: 0, len: [0; liveview::LINES], text: [[0; LINE_MAX]; liveview::LINES] },
    last: None,
};

fn live() -> &'static mut Live {
    // SAFETY: one task only (see the module's note).
    unsafe { &mut *addr_of_mut!(LIVE) }
}

/// Live View's dictionary version this build decodes (SUBSCRIBE's answer must say the same).
#[no_mangle]
pub extern "C" fn hc_lv_dict_version() -> u8 {
    liveview::DICT_VERSION
}

/// Starts over: only a whole state will do next (after a new subscription).
#[no_mangle]
pub extern "C" fn hc_lv_reset() {
    let l = live();
    l.last = None;
    l.lines.n = 0;
}

/// Applies one UI event's payload (after the kind byte). 0: whole and checked, show it; 1: part of an update,
/// more follows; 2: lost or damaged, ask for the whole state again (SUBSCRIBE without RENEW).
///
/// # Safety
/// `ev` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn hc_lv_apply(ev: *const u8, n: usize) -> i32 {
    let ev = core::slice::from_raw_parts(ev, n);
    let l = live();
    match liveview::apply(&mut l.lines, ev, l.last) {
        Ok(seq) => {
            l.last = Some(seq);
            if ev.get(1).is_some_and(|f| f & liveview::MORE != 0) { 1 } else { 0 }
        }
        Err(_) => {
            l.last = None;
            2
        }
    }
}

#[no_mangle]
pub extern "C" fn hc_lv_count() -> usize {
    live().lines.n
}

/// Line `i` (not NUL-terminated): its length in `*len`.
///
/// # Safety
/// `len` is writable.
#[no_mangle]
pub unsafe extern "C" fn hc_lv_line(i: usize, len: *mut usize) -> *const u8 {
    let t = live().lines.line(i);
    *len = t.len();
    t.as_ptr()
}

/// Copies `src` to `out` (cap bytes, NUL-terminated), undoing the readback's quoting: the outer quotes go, `\x`
/// becomes `x`. Returns the length written.
fn unquote(src: &[u8], out: &mut [u8]) -> usize {
    if out.is_empty() {
        return 0;
    }
    let s = if src.len() >= 2 && src[0] == b'"' && src[src.len() - 1] == b'"' { &src[1..src.len() - 1] } else { src };
    let mut k = 0;
    let mut i = 0;
    while i < s.len() && k + 1 < out.len() {
        if s[i] == b'\\' && i + 1 < s.len() {
            i += 1;
        }
        out[k] = s[i];
        k += 1;
        i += 1;
    }
    out[k] = 0;
    k
}

/// Token `t` of line `i` (the line split at spaces outside quotes, as `liveview::tokens`), unquoted into
/// `out` (`cap` bytes, NUL-terminated). Returns its length, or -1 when there is no such token.
///
/// # Safety
/// `out` has `cap` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn hc_lv_token(i: usize, t: usize, out: *mut u8, cap: usize) -> i32 {
    let out = core::slice::from_raw_parts_mut(out, cap);
    match liveview::tokens(live().lines.line(i)).nth(t) {
        Some(tok) => unquote(tok, out) as i32,
        None => -1,
    }
}

/// The value of `key=` on line `i` (the first token whose key is `key`), unquoted into `out`. Returns its length,
/// or -1 when the line has no such key.
///
/// # Safety
/// `key` is a NUL-terminated string; `out` has `cap` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn hc_lv_value(i: usize, key: *const u8, out: *mut u8, cap: usize) -> i32 {
    let key = core::ffi::CStr::from_ptr(key as *const core::ffi::c_char).to_bytes();
    let out = core::slice::from_raw_parts_mut(out, cap);
    for tok in liveview::tokens(live().lines.line(i)) {
        if tok.len() > key.len() && tok.starts_with(key) && tok[key.len()] == b'=' {
            return unquote(&tok[key.len() + 1..], out) as i32;
        }
    }
    -1
}

/// The first line from `from` whose first token is `word` (NUL-terminated), or -1.
///
/// # Safety
/// `word` is a NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn hc_lv_find(word: *const u8, from: usize) -> i32 {
    let word = core::ffi::CStr::from_ptr(word as *const core::ffi::c_char).to_bytes();
    let l = live();
    (from..l.lines.n)
        .find(|&i| liveview::tokens(l.lines.line(i)).next() == Some(word))
        .map_or(-1, |i| i as i32)
}

// ---- the radio state record (LINK-67) ----

static mut REC: [u8; m::LEN] = [0; m::LEN];
static mut HAVE_REC: bool = false;

/// One slot, flat for C.
#[repr(C)]
pub struct HcSlot {
    pub flags: u8, // m::ON_CHANNEL, SCANNING, OPEN, TRANSMITTING, APRS, BROADCAST, MUTED, OFF
    pub mode: u8,  // 0 FM, 1 NFM, 2 AM, 6 WFM, 7 NAM
    pub power: u8, // 0 low, 1 mid, 2 high
    pub has_signal: u8,
    pub channel: i32, // 1-based, 0 none
    pub zone: i32,    // 0-based; -1 Local; -2 none
    pub hz: u32,
    pub dbm: i16,
    pub name: [u8; m::NAME_LEN + 1],
}

#[repr(C)]
pub struct HcState {
    pub active: u8,
    pub flags: u8, // m::TX, DRY, LOCKED, BATTERY_LOW
    pub battery_pct: u8,
    pub gps: u8, // 0 off, 1 searching, 2 fix
    pub battery_mv: u16,
    pub sats: u8,
    pub slots: [HcSlot; 3],
}

/// A state event's body (after the kind byte: the parts mask, then those parts) merged into the record kept so far.
/// 1: merged; 0: can't be (no record yet and not every part in it, or cut short): ask `STATE`.
///
/// # Safety
/// `b` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn hc_state_merge(b: *const u8, n: usize) -> i32 {
    let body = core::slice::from_raw_parts(b, n);
    let Some((&parts, mut rest)) = body.split_first() else { return 0 };
    let rec = &mut *addr_of_mut!(REC);
    let have = &mut *addr_of_mut!(HAVE_REC);
    if !*have && parts != m::PART_ALL {
        return 0;
    }
    let mut next = *rec;
    for i in 0..4 {
        if parts & (1 << i) == 0 {
            continue;
        }
        let (at, len) = if i == 0 { (0, m::RADIO_LEN) } else { (m::RADIO_LEN + (i - 1) * m::SLOT_LEN, m::SLOT_LEN) };
        let Some(part) = rest.get(..len) else { return 0 };
        next[at..at + len].copy_from_slice(part);
        rest = &rest[len..];
    }
    if !rest.is_empty() || next[0] != m::VERSION {
        return 0;
    }
    *rec = next;
    *have = true;
    1
}

/// A whole record (the answer to `STATE`). 1 when it is one this build reads.
///
/// # Safety
/// `b` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn hc_state_set(b: *const u8, n: usize) -> i32 {
    let r = core::slice::from_raw_parts(b, n);
    if r.len() != m::LEN || r[0] != m::VERSION {
        return 0;
    }
    (*addr_of_mut!(REC)).copy_from_slice(r);
    *addr_of_mut!(HAVE_REC) = true;
    1
}

#[no_mangle]
pub extern "C" fn hc_state_forget() {
    unsafe { *addr_of_mut!(HAVE_REC) = false };
}

fn u16_at(b: &[u8], i: usize) -> u16 {
    u16::from_le_bytes([b[i], b[i + 1]])
}

/// The record decoded into `*out`. 0 when there is none yet.
///
/// # Safety
/// `out` is writable.
#[no_mangle]
pub unsafe extern "C" fn hc_state_get(out: *mut HcState) -> i32 {
    if !*addr_of_mut!(HAVE_REC) {
        return 0;
    }
    let rec = &*addr_of_mut!(REC);
    let r = &rec[..m::RADIO_LEN];
    let o = &mut *out;
    o.active = r[1];
    o.flags = r[2];
    o.battery_pct = r[3];
    o.battery_mv = u16_at(r, 4);
    o.gps = r[6];
    o.sats = r[7];
    for s in 0..3 {
        let at = m::RADIO_LEN + s * m::SLOT_LEN;
        let b = &rec[at..at + m::SLOT_LEN];
        let d = &mut o.slots[s];
        d.flags = b[0];
        let ch = u16_at(b, 1);
        d.channel = if ch == m::NONE { 0 } else { ch as i32 + 1 };
        d.zone = match u16_at(b, 3) {
            m::NONE => -2,
            m::LOCAL => -1,
            z => z as i32,
        };
        d.hz = u32::from_le_bytes([b[5], b[6], b[7], b[8]]).saturating_mul(10);
        d.mode = b[9];
        d.power = b[10];
        let dbm = i16::from_le_bytes([b[11], b[12]]);
        d.has_signal = (dbm != m::NO_SIGNAL) as u8;
        d.dbm = if dbm == m::NO_SIGNAL { 0 } else { dbm };
        let name = &b[13..13 + m::NAME_LEN];
        let k = name.iter().position(|&c| c == 0).unwrap_or(m::NAME_LEN);
        d.name = [0; m::NAME_LEN + 1];
        d.name[..k].copy_from_slice(&name[..k]);
    }
    1
}

// ---- the link's own constants, so the C side uses Ferrite's numbers ----

#[no_mangle]
pub extern "C" fn hc_msg_subscribe() -> u8 {
    ferrite_core::link::msg::SUBSCRIBE
}
#[no_mangle]
pub extern "C" fn hc_msg_event() -> u8 {
    ferrite_core::link::msg::EVENT
}
#[no_mangle]
pub extern "C" fn hc_msg_state() -> u8 {
    ferrite_core::link::msg::STATE
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    extern "C" {
        fn abort() -> !;
    }
    unsafe { abort() }
}

/// Sets the lines as they are (tools/host renders Ferrite's golden readback without the radio).
///
/// # Safety
/// `t` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn hc_lv_test_set(i: usize, t: *const u8, n: usize) {
    let l = live();
    if i >= l.lines.n {
        l.lines.set_count(i + 1);
    }
    l.lines.set_line(i, core::slice::from_raw_parts(t, n));
}
