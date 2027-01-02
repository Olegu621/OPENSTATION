//! The NDK shim validates direct buffers. No JNI reference or native address
//! survives an invocation.
#![allow(non_snake_case)]
use crate::navigation as nav;
use core::ffi::c_void;

type Opaque = *mut c_void;

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_version(
    _: Opaque,
    _: Opaque,
) -> i32 {
    12
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_sleepPoseChanged(
    _: Opaque,
    _: Opaque,
    drawn: f32,
    next: f32,
    unit: f32,
) -> u8 {
    crate::sleep::needs_pose(drawn, next, unit) as u8
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_remotePairing(
    _: Opaque,
    _: Opaque,
    current: i32,
    event: i32,
) -> i32 {
    crate::pairing::transition(current, event)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_remoteTimeout(
    _: Opaque,
    _: Opaque,
    state: i32,
) -> i32 {
    crate::pairing::timeout_ms(state)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_refreshRate(
    _: Opaque,
    _: Opaque,
    current_width: i32,
    current_height: i32,
    width: i32,
    height: i32,
    hz: f32,
) -> i32 {
    crate::display::refresh_rate(current_width, current_height, width, height, hz)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_tvMargin(
    _: Opaque,
    _: Opaque,
    margin: i32,
    direction: i32,
) -> i32 {
    crate::display::next_margin(margin, direction)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_previewScale(
    _: Opaque,
    _: Opaque,
    current: i32,
    desired: i32,
) -> f32 {
    crate::display::preview_scale(current, desired)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_transport(
    _: Opaque,
    _: Opaque,
    action: i32,
    requested: i32,
    owner: i32,
    pinned: i32,
    local: i32,
) -> i32 {
    crate::transport::route(action, requested, owner, pinned, local)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_otherPlayers(
    _: Opaque,
    _: Opaque,
    selection: i32,
) -> i32 {
    crate::transport::others(selection)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_seek(
    _: Opaque,
    _: Opaque,
    relative: u8,
    pos: i64,
    seconds: i64,
    current: i64,
) -> i64 {
    crate::transport::seek(relative != 0, pos, seconds, current)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_remoteSource(
    _: Opaque,
    _: Opaque,
    spotify: i32,
    other: i32,
    spotify_ms: i64,
    other_ms: i64,
) -> i32 {
    crate::playback::remote(spotify, other, spotify_ms, other_ms)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_displaySource(
    _: Opaque,
    _: Opaque,
    local: i32,
    daemon: i32,
) -> i32 {
    crate::playback::display(local, daemon)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_musicConnection(
    _: Opaque,
    _: Opaque,
    ticket: i64,
    committed: i64,
    now: i64,
    since: i64,
    failed: u8,
) -> i32 {
    crate::playback::connection(ticket, committed, now, since, failed != 0)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_position(
    _: Opaque,
    _: Opaque,
    page: i32,
) -> i32 {
    nav::position(page)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_step(
    _: Opaque,
    _: Opaque,
    page: i32,
    direction: i32,
    wrap: u8,
) -> i32 {
    nav::page_step(page, direction, wrap != 0)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_dockTarget(
    _: Opaque,
    _: Opaque,
    page: i32,
    button: u8,
    right: u8,
) -> i32 {
    nav::dock_target(page, button != 0, right != 0)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_scene(
    _: Opaque,
    _: Opaque,
    current: i32,
    delta: i32,
    count: i32,
) -> i32 {
    nav::scene_step(current, delta, count)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_delayMillis(
    _: Opaque,
    _: Opaque,
    minutes: i32,
) -> i32 {
    nav::idle_ms(minutes)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_nextMinutes(
    _: Opaque,
    _: Opaque,
    minutes: i32,
) -> i32 {
    nav::next_minutes(minutes)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_feet(
    _: Opaque,
    _: Opaque,
    x: f32,
    y: f32,
    half_width: f32,
    inset: f32,
    caption: f32,
) -> f32 {
    nav::feet(x, y, half_width, inset, caption)
}

extern "C" {
    fn os_saver_buffer(env: Opaque, buf: Opaque, bytes: i64) -> Opaque;
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_songMatch(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    bytes: i32,
) -> i32 {
    if !(1..=131072).contains(&bytes) {
        return 0;
    }
    // SAFETY: NDK requires an exact capacity. Java owns this immutable packet
    // until the call returns. No pointer to it survives the call.
    let data = unsafe { os_saver_buffer(env, buf, bytes as i64) }.cast::<u8>();
    if data.is_null() {
        return 0;
    }
    crate::song::select(unsafe { core::slice::from_raw_parts(data, bytes as usize) })
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_equalizerProfile(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    count: i32,
) -> u8 {
    use crate::dsp::Profile;
    // SAFETY: private thread-local direct storage of 22 native-endian floats.
    // The NDK shim rejects non-direct buffers and mismatched byte lengths.
    let profile =
        unsafe { os_saver_buffer(env, buf, size_of::<Profile>() as i64) }.cast::<Profile>();
    if profile.is_null() || !profile.is_aligned() {
        return 0;
    }
    unsafe { &mut *profile }.resolve(count) as u8
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_loudnessStep(
    _: Opaque,
    _: Opaque,
    previous: f32,
    elapsed_ms: i64,
    age_ms: i64,
    rms_mb: i32,
    bidirectional: u8,
    new_track: u8,
) -> f32 {
    crate::dsp::loudness(
        previous,
        elapsed_ms,
        age_ms,
        rms_mb,
        bidirectional != 0,
        new_track != 0,
    )
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_equalizerStep(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    input: f32,
    post: i32,
    mbc: i32,
    advance: u8,
) -> f32 {
    use crate::equalizer::Frame;
    // SAFETY: private direct buffer, locked by StationDSP for this call.
    let frame =
        unsafe { os_saver_buffer(env, buf, core::mem::size_of::<Frame>() as i64) }.cast::<Frame>();
    if frame.is_null()
        || !frame.is_aligned()
        || !(0..=16).contains(&post)
        || !(0..=3).contains(&mbc)
    {
        return f32::NAN;
    }
    unsafe { &mut *frame }.plan(input, post as usize, mbc as usize, advance != 0)
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_overlayDeadline(
    _: Opaque,
    _: Opaque,
    mode: i32,
    active: i64,
    reply: i64,
    text: u8,
) -> i64 {
    crate::caption::deadline(mode, active, reply, text != 0)
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_caption(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    now: i64,
    length: i32,
    flags: i32,
) -> u8 {
    use crate::caption::Caption;
    // SAFETY: private and zero-initialized, no JVM object lives in the buffer.
    let dest = unsafe { os_saver_buffer(env, buf, core::mem::size_of::<Caption>() as i64) }
        .cast::<Caption>();
    if dest.is_null() || !dest.is_aligned() {
        return 0;
    }
    u8::from(unsafe { &mut *dest }.advance(now, length, flags))
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_sprite(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    role: i32,
    pose: i32,
    step: i32,
    blink: u8,
    voice: i32,
) -> u8 {
    use crate::sprites;
    type Argb = [u32; sprites::COUNT];
    // SAFETY: private, aligned direct storage. Android copies the complete frame
    // before handing the borrowed buffer back for the next cache miss.
    let dest =
        unsafe { os_saver_buffer(env, buf, core::mem::size_of::<Argb>() as i64) }.cast::<Argb>();
    if dest.is_null() || !dest.is_aligned() {
        return 0;
    }
    u8::from(sprites::render(
        unsafe { &mut *dest },
        role as usize,
        pose as usize,
        step as usize,
        blink != 0,
        voice,
    ))
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_agentFrame(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    id: i64,
    began: i64,
    start: i64,
    end: i64,
    now: i64,
    expires: i64,
    target_x: f32,
    target_y: f32,
    dock_x: f32,
    alice_x: f32,
    flags: i32,
) -> u8 {
    use crate::choreography::{Cue, Motion};
    // SAFETY: AgentMotion owns a zero-initialized direct buffer of scalar fields.
    let dest = unsafe { os_saver_buffer(env, buf, core::mem::size_of::<Motion>() as i64) }
        .cast::<Motion>();
    if dest.is_null() || !dest.is_aligned() {
        return 0;
    }
    unsafe { &mut *dest }.tick(Cue {
        id,
        began,
        start,
        end,
        now,
        expires,
        target_x,
        target_y,
        dock_x,
        alice_x,
        flags: flags as u32,
    });
    1
}

#[no_mangle]
pub extern "system" fn Java_com_openstation_launcher_NativeNavigation_expiry(
    _: Opaque,
    _: Opaque,
    start: i64,
    end: i64,
    pending: i64,
    flags: i32,
) -> i64 {
    crate::agents::expiry(start, end, pending, flags as u32)
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_actions(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    op: i32,
    id: i64,
    now: i64,
    pending: i64,
    flags: i32,
) -> i32 {
    use crate::agents::Ledger;
    // SAFETY: integer-only layout, initialized with op=0 on the UI thread.
    let dest = unsafe { os_saver_buffer(env, buf, core::mem::size_of::<Ledger>() as i64) }
        .cast::<Ledger>();
    if dest.is_null() || !dest.is_aligned() {
        return -3;
    }
    unsafe { &mut *dest }.apply(op, id, now, pending, flags as u32)
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_project(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    progress: f32,
    width: i32,
    height: i32,
    bar_height: i32,
    dock_top: i32,
    hint_top: i32,
    left_edge: i32,
    right_edge: i32,
    clock_top: i32,
    clock_w: i32,
    clock_h: i32,
    compact: u8,
    weather_inset: i32,
    player_inset: i32,
    x: f32,
    y: f32,
    start: f32,
) -> u8 {
    use crate::layout::{self, Drift, Placement, Viewport};
    // SAFETY: owned by SaverPhases, not read by Java until this call returns.
    let dest = unsafe { os_saver_buffer(env, buf, core::mem::size_of::<Placement>() as i64) }
        .cast::<Placement>();
    if dest.is_null() || !dest.is_aligned() {
        return 0;
    }
    let viewport = Viewport {
        width,
        height,
        bar_height,
        dock_top,
        hint_top,
        left_edge,
        right_edge,
        clock_top,
        clock_w,
        clock_h,
        compact: compact != 0,
        weather_inset,
        player_inset,
    };
    let placement = layout::place(
        progress,
        viewport,
        Drift {
            x,
            y,
            progress: start,
        },
    );
    unsafe { dest.write(placement) };
    1
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_path(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    op: i32,
    now: i64,
    flags: i32,
    x: f32,
    y: f32,
) -> u8 {
    use crate::path::Path;
    // SAFETY: private, direct, zero-initialized scratch buffer with one owner on
    // the UI thread. All Path fields are primitive, without invalid bit patterns.
    let p =
        unsafe { os_saver_buffer(env, buf, core::mem::size_of::<Path>() as i64) }.cast::<Path>();
    if p.is_null() || !p.is_aligned() {
        return 0;
    }
    u8::from(unsafe { &mut *p }.update(op, now, flags, x, y))
}

#[no_mangle]
pub unsafe extern "system" fn Java_com_openstation_launcher_NativeNavigation_route(
    env: Opaque,
    _: Opaque,
    buf: Opaque,
    open: u8,
    device: i32,
    key: i32,
    action: i32,
    repeat: i32,
) -> i32 {
    use crate::keys::Keys;
    // SAFETY: same ownership as Path. Keys is entirely integer data.
    let p =
        unsafe { os_saver_buffer(env, buf, core::mem::size_of::<Keys>() as i64) }.cast::<Keys>();
    if p.is_null() || !p.is_aligned() {
        return -1;
    }
    let state = unsafe { &mut *p };
    let route = state.route(open != 0, device, key, action, repeat);
    (route | ((state.pending() as u32) << 8)) as i32
}
