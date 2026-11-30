//! Sessions: pushing audio, pulling events (blocking, iterator, `Stream`),
//! level metering, explicit close and one-shot transcription.

use crate::config::{init, Context, SessionConfig};
use crate::error::{check, Error, Result};
use crate::event::{ErrorEvent, Event, Join, Level, TranscribeRequest, TranscribeResponse, Transcript};
use crate::ffi::{api_guard, contain_panic, current_callback, lock, timeout_ms, CallbackGuard, CallbackKind};
use core::ffi::c_void;
use core::fmt;
use core::future::Future;
use core::mem::{size_of, MaybeUninit};
use core::pin::Pin;
use core::ptr::NonNull;
use core::sync::atomic::{AtomicU64, AtomicUsize, Ordering};
use core::task::{Context as TaskContext, Poll, Waker};
use core::time::Duration;
use futures_core::{FusedStream, Stream};
use vocaret_sys as sys;
use std::sync::{Arc, Mutex, Weak};
use std::time::Instant;

/// How long `transcribe_async` re-tries a rejected push by yielding before it
/// parks until the next event (see there).
const OVERRUN_SPIN: Duration = Duration::from_millis(20);

// ---------------------------------------------------------------------------
// Wake-up plumbing
// ---------------------------------------------------------------------------

/// Wakers of the session's pending [`Events`] streams. The native notify hook
/// points at this.
pub(crate) struct NotifyShared {
    wakers: Mutex<Vec<(u64, Waker)>>,
    next_id: AtomicU64,
}

impl NotifyShared {
    fn new() -> NotifyShared {
        NotifyShared { wakers: Mutex::new(Vec::new()), next_id: AtomicU64::new(1) }
    }

    fn new_id(&self) -> u64 {
        self.next_id.fetch_add(1, Ordering::Relaxed)
    }

    fn register(&self, id: u64, waker: &Waker) {
        let old = {
            let mut wakers = lock(&self.wakers);
            match wakers.iter_mut().find(|(i, _)| *i == id) {
                Some((_, w)) if w.will_wake(waker) => None,
                Some((_, w)) => Some(core::mem::replace(w, waker.clone())),
                None => {
                    wakers.push((id, waker.clone()));
                    None
                }
            }
        };
        drop(old); // outside the lock
    }

    fn unregister(&self, id: u64) {
        let removed: Vec<(u64, Waker)> = {
            let mut wakers = lock(&self.wakers);
            let (gone, keep): (Vec<_>, Vec<_>) = core::mem::take(&mut *wakers).into_iter().partition(|(i, _)| *i == id);
            *wakers = keep;
            gone
        };
        drop(removed); // outside the lock
    }

    /// Wakes every registered stream, using clones taken under the lock and
    /// woken after it is released (a waker may re-enter `register` /
    /// `unregister`).
    ///
    /// Waking or dropping a clone can release the last reference to its task
    /// (e.g. the stream was dropped meanwhile), which can drop the last
    /// [`Session`] handle right here, on the library's thread inside the
    /// notify hook. The header allows a hook to `set_notify(NULL)` and close
    /// its *own* session, which is what [`SessionInner`]'s drop then does; the
    /// trampoline holds its own `Arc` so this `NotifyShared` outlives the call.
    /// Dropping a *different* session or the last `Engine` handle in here is
    /// not allowed by the header: the session is closed by the next API call
    /// outside a callback ([`run_deferred`]), the engine is leaked.
    pub(crate) fn wake_all(&self) {
        let wakers: Vec<Waker> = lock(&self.wakers).iter().map(|(_, w)| w.clone()).collect();
        for w in wakers {
            w.wake();
        }
    }
}

unsafe extern "C" fn notify_trampoline(user: *mut c_void) {
    contain_panic(|| {
        if user.is_null() {
            return;
        }
        let ptr = user.cast_const().cast::<NotifyShared>();
        // SAFETY: `user` is Arc::as_ptr of the session's NotifyShared, and that
        // Arc is alive on entry: its owner (SessionInner) releases it only
        // after set_notify(NULL)/close returned, and from any other thread
        // those wait for a running invocation (header). From this thread they
        // can only run inside wake_all below, after we took our own strong
        // reference here, which keeps the allocation alive until we return.
        let shared = unsafe {
            Arc::increment_strong_count(ptr);
            Arc::from_raw(ptr)
        };
        let guard = CallbackGuard::enter(CallbackKind::Notify, ptr as usize);
        shared.wake_all();
        drop(guard);
        drop(shared);
    });
}

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

/// `gate` bits: CLOSED (close requested), DONE (native handle closed), and
/// the number of native calls in flight in the low bits.
const CLOSED: u64 = 1 << 63;
const DONE: u64 = 1 << 62;
const COUNT: u64 = DONE - 1;

/// Owns the native session.
///
/// The header's shutdown recipe is: `vocaret_session_wake` (non-freeing,
/// sticky: parked and later polls return CANCELLED), join the pollers, then
/// `close`, which must not run concurrently with any other call. This type
/// implements it without joining anything:
/// - every native call is counted in `gate`;
/// - closing (explicit [`Session::close`], or the last [`Session`] handle
///   dropped) marks CLOSED, so new calls fail with [`Error::Closed`] before
///   touching the handle, and calls `vocaret_session_wake` *as a counted
///   call*, so the handle is alive for it; a thread parked in a blocking poll
///   returns at once;
/// - whichever side brings the count to zero with CLOSED set closes the native
///   handle, exactly once (claimed via DONE).
///
/// So no native call ever runs on or after a freed handle, and blocking polls
/// can wait with no time slicing.
pub(crate) struct SessionInner {
    raw: NonNull<sys::vocaret_session>,
    gate: AtomicU64,
    /// Live user-facing [`Session`] handles. Internal upgrades (streams and
    /// iterators polling) do not count, so they never keep the session open.
    handles: AtomicUsize,
    notify: Arc<NotifyShared>,
    sample_rate: u32,
}

// SAFETY: vocaret.h, "Threads": every session function may be called from
// any thread, concurrently, on the same handle; the only exclusion is
// vocaret_session_close, which must not race other calls nor be followed by
// any. SessionInner counts every native call in `gate` and closes the handle
// only when the count is zero with CLOSED set (claimed once via DONE), or in
// Drop, where `&mut self` proves no other call can exist. Sessions stay valid
// after the engine is destroyed (calls then return VOCARET_ERR_SHUTDOWN), so
// SessionInner needs nothing from the Engine.
unsafe impl Send for SessionInner {}
// SAFETY: see the `Send` impl above; `&SessionInner` only makes the
// concurrent calls the header allows.
unsafe impl Sync for SessionInner {}

/// What a thread wanted to do with a session while it was inside a library
/// callback that may not do it (vocaret.h: a log callback calls nothing, a
/// notify hook only closes its own session). The next API call made outside a
/// callback, on whichever thread, does it; see [`run_deferred`].
enum Deferred {
    /// Release a parked poll of a session that was closed.
    Wake(Weak<SessionInner>),
    /// Close a native session whose owner is gone. `notify` is what the
    /// session's hook points at; it lives until the session is closed.
    Close { raw: NonNull<sys::vocaret_session>, notify: Arc<NotifyShared> },
}

// SAFETY: a session handle may be used from any thread (vocaret.h,
// "Threads"); `Close` holds the only reference to its handle.
unsafe impl Send for Deferred {}

static DEFERRED: Mutex<Vec<Deferred>> = Mutex::new(Vec::new());
/// Length of `DEFERRED`, so that the usual case costs one atomic load.
static DEFERRED_PENDING: AtomicUsize = AtomicUsize::new(0);

fn defer(work: Deferred) {
    let mut list = lock(&DEFERRED);
    list.push(work);
    DEFERRED_PENDING.store(list.len(), Ordering::SeqCst);
}

/// Does what callbacks had to leave undone. Called at every API entry point,
/// which is never inside a callback.
pub(crate) fn run_deferred() {
    if DEFERRED_PENDING.load(Ordering::SeqCst) == 0 {
        return;
    }
    let work = {
        let mut list = lock(&DEFERRED);
        DEFERRED_PENDING.store(0, Ordering::SeqCst);
        core::mem::take(&mut *list)
    };
    for item in work {
        match item {
            Deferred::Wake(session) => {
                if let Some(inner) = session.upgrade() {
                    inner.wake_counted();
                }
            }
            Deferred::Close { raw, notify } => {
                // SAFETY: the SessionInner that owned `raw` is gone, so no
                // call is in flight and none follows; see `close_native`.
                unsafe {
                    let _ = sys::vocaret_session_set_notify(raw.as_ptr(), None, core::ptr::null_mut());
                    sys::vocaret_session_close(raw.as_ptr());
                }
                drop(notify); // the hook can no longer run
            }
        }
    }
}

/// A counted native call; leaving may close the handle.
struct InFlight<'a>(&'a SessionInner);

impl Drop for InFlight<'_> {
    fn drop(&mut self) {
        let prev = self.0.gate.fetch_sub(1, Ordering::SeqCst);
        if prev & CLOSED != 0 && prev & COUNT == 1 {
            self.0.try_close_native();
        }
    }
}

impl SessionInner {
    fn enter(&self) -> Result<InFlight<'_>> {
        let prev = self.gate.fetch_add(1, Ordering::SeqCst);
        let call = InFlight(self);
        if prev & CLOSED != 0 {
            return Err(Error::Closed); // `call` drops and un-counts
        }
        Ok(call)
    }

    fn is_closed(&self) -> bool {
        self.gate.load(Ordering::SeqCst) & CLOSED != 0
    }

    fn request_close(this: &Arc<SessionInner>) {
        // Count ourselves as a call so the handle stays alive for the wake.
        let prev = this.gate.fetch_add(1, Ordering::SeqCst);
        let call = InFlight(this);
        if prev & DONE != 0 {
            return; // already closed natively
        }
        let was = this.gate.fetch_or(CLOSED, Ordering::SeqCst);
        if was & CLOSED == 0 {
            match current_callback() {
                // A load callback may call anything but engine_destroy.
                None | Some((CallbackKind::Load, _)) => {
                    // SAFETY: the handle is live (we are a counted call, and
                    // DONE can only be claimed with zero calls); wake never
                    // frees and may run concurrently with any call, including
                    // a parked poll.
                    let _ = unsafe { sys::vocaret_session_wake(this.raw.as_ptr()) };
                }
                // A log callback and a notify hook may not wake. A poll that
                // is parked now is released by the next API call made outside
                // a callback, on any thread.
                Some(_) => defer(Deferred::Wake(Arc::downgrade(this))),
            }
            // Pending streams must observe the close.
            this.notify.wake_all();
        }
        drop(call); // the last call out closes the native handle
    }

    /// Releases a parked poll, as a counted call so that the handle is alive
    /// for it; leaving may close the native handle.
    fn wake_counted(&self) {
        let prev = self.gate.fetch_add(1, Ordering::SeqCst);
        let call = InFlight(self);
        if prev & DONE == 0 {
            // SAFETY: the handle is live (we are a counted call, and DONE can
            // only be claimed with zero calls); wake never frees and may run
            // concurrently with any call, including a parked poll.
            let _ = unsafe { sys::vocaret_session_wake(self.raw.as_ptr()) };
        }
        drop(call);
    }

    /// Whether this thread may call set_notify/close on this handle now.
    fn may_close_here(&self) -> bool {
        match current_callback() {
            // A load callback may call anything but engine_destroy.
            None | Some((CallbackKind::Load, _)) => true,
            // Only the session's own notify hook may close it.
            Some((CallbackKind::Notify, tag)) => tag == Arc::as_ptr(&self.notify) as usize,
            Some((CallbackKind::Log, _)) => false,
        }
    }

    fn try_close_native(&self) {
        if !self.may_close_here() {
            return; // left to the next leaving call or to Drop
        }
        if self.gate.compare_exchange(CLOSED, CLOSED | DONE, Ordering::SeqCst, Ordering::SeqCst).is_ok() {
            // SAFETY: CLOSED with zero calls in flight, claimed exactly once
            // via DONE; new calls fail before touching the handle.
            unsafe { self.close_native() };
        }
    }

    /// # Safety
    /// No other call on the handle may be in flight or follow.
    unsafe fn close_native(&self) {
        let raw = self.raw.as_ptr();
        // SAFETY: per this function's contract nothing races these calls.
        // set_notify(NULL) guarantees on return that the hook never runs
        // again (from inside the own hook it does not wait for the running
        // invocation, which is the last one); close is non-blocking and
        // repeats that guarantee even if set_notify failed (e.g. SHUTDOWN).
        unsafe {
            let _ = sys::vocaret_session_set_notify(raw, None, core::ptr::null_mut());
            sys::vocaret_session_close(raw);
        }
    }
}

impl Drop for SessionInner {
    fn drop(&mut self) {
        // Pending `Events` streams hold only a weak reference: wake them so
        // they observe that the session is gone (after the close below).
        let notify = Arc::clone(&self.notify);
        let _wake = WakeOnDrop(notify);
        if *self.gate.get_mut() & DONE != 0 {
            return;
        }
        if self.may_close_here() {
            // SAFETY: `&mut self`: no other reference, so no call in flight.
            unsafe { self.close_native() };
        } else {
            // Dropped inside a log callback or another session's notify hook,
            // where the header forbids the calls that close a session. The
            // next API call outside a callback closes it.
            defer(Deferred::Close { raw: self.raw, notify: Arc::clone(&self.notify) });
        }
    }
}

/// Wakes every registered stream when dropped.
struct WakeOnDrop(Arc<NotifyShared>);

impl Drop for WakeOnDrop {
    fn drop(&mut self) {
        self.0.wake_all();
    }
}

/// Frees a polled event on every path.
struct OwnedEvent(*mut sys::vocaret_event);

impl Drop for OwnedEvent {
    fn drop(&mut self) {
        // SAFETY: NULL or an event returned by vocaret_session_poll, freed
        // once; event_free is safe from any thread, with or without a live
        // session/engine.
        unsafe { sys::vocaret_event_free(self.0) }
    }
}

impl SessionInner {
    fn poll_raw(&self, timeout: u32) -> Result<Option<Event>> {
        let call = self.enter()?;
        let mut out: *mut sys::vocaret_event = core::ptr::null_mut();
        // SAFETY: the handle is live while `call` is counted; `out` is a valid
        // out-pointer.
        let status = unsafe { sys::vocaret_session_poll(self.raw.as_ptr(), timeout, &mut out) };
        let owned = OwnedEvent(out); // freed on every path below
        // The status becomes an error before `call` is released: leaving the
        // last call can run set_notify/close, which reset this thread's
        // last-error message (the detail of a SHUTDOWN or INTERNAL).
        let result = if status == sys::VOCARET_ERR_CANCELLED && owned.0.is_null() {
            // vocaret_session_wake took effect (we only call it on close).
            Err(Error::Closed)
        } else {
            check(status)
        };
        drop(call);
        result?;
        if owned.0.is_null() {
            return Ok(None);
        }
        // The library allocates `struct_size` bytes, and a library older than
        // these bindings makes that less than the struct they describe. A
        // reference to the whole struct would then reach past the allocation,
        // so the part that exists is copied into a zeroed struct instead. The
        // pointers in the copy still point into the event.
        // SAFETY: `owned.0` is a live event we own until `owned` drops. Its
        // first field is `struct_size`, and that many bytes are readable; no
        // more than the size of the destination is copied. All-zero bytes are
        // a valid `vocaret_event` (integers, floats and nullable pointers).
        let ev = unsafe {
            let have = core::ptr::addr_of!((*owned.0).struct_size).read() as usize;
            let mut ev = core::mem::MaybeUninit::<sys::vocaret_event>::zeroed();
            core::ptr::copy_nonoverlapping(
                owned.0.cast::<u8>().cast_const(),
                ev.as_mut_ptr().cast::<u8>(),
                have.min(core::mem::size_of::<sys::vocaret_event>()),
            );
            ev.assume_init()
        };
        // SAFETY: the strings and arrays `ev` points at are live until `owned`
        // is dropped, which is after the conversion copied them.
        Ok(Some(unsafe { Event::from_raw(&ev) }))
    }

    /// One native poll waiting up to `timeout` (None = forever). A close from
    /// another thread wakes it (see [`SessionInner`]).
    fn wait_event(&self, timeout: Option<Duration>) -> Result<Option<Event>> {
        self.poll_raw(timeout_ms(timeout))
    }
}

/// One dictation stream.
///
/// Cheap to clone (an `Arc` inside); clones and [`Events`] streams share the
/// same native session. It is closed when the last of them is dropped, or
/// explicitly by [`close`](Self::close) from any clone. Closing is
/// non-blocking: it aborts any in-flight decode and discards pending events.
///
/// All methods take `&self` and may be called from any thread concurrently.
/// None of them waits on inference except [`next_event`](Self::next_event)
/// with a non-zero timeout, [`blocking_events`](Self::blocking_events) and
/// [`transcribe`](Self::transcribe), which say so.
///
/// If several consumers pull events from one session (streams, iterators,
/// `next_event` on several threads), each event goes to exactly one of them.
///
/// Calling any method from inside a library callback (a [`LogHandler`](crate::LogHandler)
/// or a waker that runs inline when woken) fails with [`Error::CallbackReentry`].
pub struct Session {
    inner: Arc<SessionInner>,
}

impl Session {
    /// A new user-facing handle (counted in `handles`).
    fn from_inner(inner: Arc<SessionInner>) -> Session {
        inner.handles.fetch_add(1, Ordering::SeqCst);
        Session { inner }
    }
}

impl Clone for Session {
    fn clone(&self) -> Session {
        Session::from_inner(Arc::clone(&self.inner))
    }
}

impl Drop for Session {
    fn drop(&mut self) {
        if self.inner.handles.fetch_sub(1, Ordering::SeqCst) == 1 {
            // The last user handle: close (wakes parked pollers; the native
            // close happens once no call is in flight).
            SessionInner::request_close(&self.inner);
        }
    }
}

impl fmt::Debug for Session {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Session")
            .field("sample_rate", &self.inner.sample_rate)
            .field("closed", &self.inner.is_closed())
            .finish()
    }
}

impl Session {
    /// # Safety
    /// `engine` must be a live engine pointer that is not destroyed during
    /// this call.
    pub(crate) unsafe fn open(engine: *mut sys::vocaret_engine, config: &SessionConfig) -> Result<Session> {
        let raw_config = config.to_raw(init::session_config())?;
        let mut out: *mut sys::vocaret_session = core::ptr::null_mut();
        // SAFETY: engine is live per this function's contract; raw_config and
        // everything it points at are valid for the call; `out` is valid.
        check(unsafe { sys::vocaret_session_open(engine, &raw_config.raw, &mut out) })?;
        let raw = NonNull::new(out)
            .ok_or_else(|| Error::Internal { message: "vocaret_session_open returned a NULL session".into() })?;
        // From here on, dropping `inner` closes the session.
        let inner = SessionInner {
            raw,
            gate: AtomicU64::new(0),
            handles: AtomicUsize::new(0),
            notify: Arc::new(NotifyShared::new()),
            sample_rate: config.sample_rate(),
        };
        let user = Arc::as_ptr(&inner.notify).cast_mut().cast::<c_void>();
        // SAFETY: the session is live; `user` stays valid until after close
        // (see notify_trampoline). The hook may run immediately on this
        // thread if events are queued; it takes no lock we hold.
        check(unsafe { sys::vocaret_session_set_notify(raw.as_ptr(), Some(notify_trampoline), user) })?;
        Ok(Session::from_inner(Arc::new(inner)))
    }

    pub(crate) fn notify_weak(&self) -> Weak<NotifyShared> {
        Arc::downgrade(&self.inner.notify)
    }

    /// Runs one native call on the live handle.
    fn call(&self, api: &str, f: impl FnOnce(*mut sys::vocaret_session) -> sys::vocaret_status) -> Result<()> {
        api_guard(api)?;
        let in_flight = self.inner.enter()?;
        let status = f(self.inner.raw.as_ptr());
        let result = check(status); // copies the message before anything else
        drop(in_flight);
        result
    }

    /// The input sample rate this session expects, in Hz.
    pub fn sample_rate(&self) -> u32 {
        self.inner.sample_rate
    }

    /// Closes the native session now, for every clone (**non-blocking**).
    ///
    /// In-flight decodes are aborted and pending events discarded. Later calls
    /// on any clone fail with [`Error::Closed`]; [`Events`] streams and
    /// [`BlockingEvents`] iterators end, and a thread waiting in
    /// [`next_event`](Self::next_event) returns `Err(Closed)` at once (the
    /// library's `vocaret_session_wake`). This is how to end an infinite
    /// wait from another thread. Dropping the last `Session` handle does the
    /// same.
    /// Idempotent. Allowed from this session's own notify hook (e.g. a waker
    /// dropping it); from any other library callback the native close is
    /// deferred until the last handle is dropped.
    pub fn close(&self) {
        SessionInner::request_close(&self.inner);
    }

    /// `true` once [`close`](Self::close) was called on any clone.
    pub fn is_closed(&self) -> bool {
        self.inner.is_closed()
    }

    /// Appends mono PCM (in [-1, 1]) at the session's sample rate.
    /// **Non-blocking**: copies and returns, never waits on inference.
    ///
    /// With [`OverrunPolicy::Reject`](crate::OverrunPolicy::Reject), a full
    /// buffer returns [`Error::Overrun`] and nothing is taken: back off
    /// (drain events, wait a frame) and push the same samples again.
    pub fn push_audio(&self, samples: &[f32]) -> Result<()> {
        self.call("Session::push_audio", |raw| {
            // SAFETY: the handle is live during the counted call; pointer and
            // length describe a valid slice (dangling-but-aligned when empty,
            // with count 0), which the library copies before returning.
            unsafe { sys::vocaret_session_push_audio(raw, samples.as_ptr(), samples.len()) }
        })
    }

    /// [`push_audio`](Self::push_audio) for 16-bit PCM. **Non-blocking**.
    pub fn push_audio_i16(&self, samples: &[i16]) -> Result<()> {
        self.call("Session::push_audio_i16", |raw| {
            // SAFETY: as in push_audio.
            unsafe { sys::vocaret_session_push_audio_i16(raw, samples.as_ptr(), samples.len()) }
        })
    }

    /// No more audio is coming: what was pushed is transcribed, the remaining
    /// finals are queued, then one [`Event::Finished`]. **Non-blocking**.
    /// Afterwards `push_audio` fails with [`Error::InvalidState`] until
    /// [`reset`](Self::reset).
    pub fn finish(&self) -> Result<()> {
        // SAFETY: the handle is live during the counted call.
        self.call("Session::finish", |raw| unsafe { sys::vocaret_session_finish(raw) })
    }

    /// "Final now": what has been pushed so far is all there is to the
    /// utterance in progress. For a push-to-talk key release or a send
    /// button, where waiting for the endpoint silence only adds delay.
    ///
    /// The audio pushed before the call is processed to its end and an
    /// utterance in progress there ends at that point: [`Event::SpeechEnd`],
    /// then its [`Event::Final`], without the endpoint wait. Every call is
    /// answered by one [`Event::Flushed`], queued after the final of every
    /// utterance in that audio; it also comes when nothing was being said.
    ///
    /// The session keeps listening: audio pushed afterwards starts a new
    /// utterance in the same generation (transcript, utterance ids, language
    /// and carried context continue), unlike `finish` + `reset`.
    ///
    /// **Non-blocking**. [`Error::InvalidState`] after `finish` or `cancel`;
    /// [`Error::Overrun`] while 16 earlier calls are unanswered. `reset` and
    /// `cancel` discard pending flushes.
    pub fn flush(&self) -> Result<()> {
        // SAFETY: the handle is live during the counted call.
        self.call("Session::flush", |raw| unsafe { sys::vocaret_session_flush(raw) })
    }

    /// Starts over on the same session and config: buffered audio, in-flight
    /// work and queued events are discarded, `generation` increments, state
    /// returns to listening. Valid in every state. **Non-blocking**.
    pub fn reset(&self) -> Result<()> {
        // SAFETY: the handle is live during the counted call.
        self.call("Session::reset", |raw| unsafe { sys::vocaret_session_reset(raw) })
    }

    /// Stops now and keeps nothing: in-flight work is aborted, buffered audio
    /// and queued events are discarded, one [`Event::Cancelled`] is queued.
    /// Audio is refused until [`reset`](Self::reset). **Non-blocking**,
    /// idempotent.
    pub fn cancel(&self) -> Result<()> {
        // SAFETY: the handle is live during the counted call.
        self.call("Session::cancel", |raw| unsafe { sys::vocaret_session_cancel(raw) })
    }

    /// Replaces the context; takes effect from the next decode. **Non-blocking**.
    pub fn set_context(&self, context: &Context) -> Result<()> {
        api_guard("Session::set_context")?;
        let ctx = context.to_raw(init::context())?;
        self.call("Session::set_context", |raw| {
            // SAFETY: the handle is live; ctx.raw and its strings are valid
            // for the call and copied by the library.
            unsafe { sys::vocaret_session_set_context(raw, &ctx.raw) }
        })
    }

    /// Wait-free snapshot of the input level, computed on push, so it stays
    /// live while a decode runs. Meant to be read once per animation frame: it
    /// decays to zero within ~100 ms when no audio arrives and is cleared on
    /// `finish`/`cancel`, so a UI needs no timeout of its own.
    pub fn level(&self) -> Result<Level> {
        // SAFETY: all-zero is a valid vocaret_level.
        let mut level: sys::vocaret_level = unsafe { MaybeUninit::zeroed().assume_init() };
        level.struct_size = size_of::<sys::vocaret_level>() as u32;
        self.call("Session::level", |raw| {
            // SAFETY: the handle is live; the out-pointer is valid.
            unsafe { sys::vocaret_session_get_level(raw, &mut level) }
        })?;
        Ok(Level::from_raw(&level))
    }

    /// Takes the next event if one is queued. **Non-blocking**.
    ///
    /// After the engine was destroyed, events already queued are still
    /// returned; then it fails with [`Error::Shutdown`].
    pub fn try_next_event(&self) -> Result<Option<Event>> {
        api_guard("Session::try_next_event")?;
        self.inner.poll_raw(0)
    }

    /// Takes the next event, waiting up to `timeout` (`None` = until an event
    /// arrives). **BLOCKING** for any timeout other than zero; don't call it
    /// on an async executor thread, use [`events`](Self::events) there.
    /// `Ok(None)` means nothing arrived in time.
    ///
    /// An infinite wait ends with an event, with `Err(Shutdown)` once the
    /// engine is gone and its queued events are drained, or with
    /// `Err(Closed)` when another thread calls [`close`](Self::close).
    pub fn next_event(&self, timeout: Option<Duration>) -> Result<Option<Event>> {
        api_guard("Session::next_event")?;
        if timeout == Some(Duration::ZERO) {
            return self.inner.poll_raw(0);
        }
        self.inner.wait_event(timeout)
    }

    /// **Blocking** iterator over one dictation run's events.
    ///
    /// Each `next()` waits until an event arrives. It ends after yielding
    /// [`Event::Finished`] or [`Event::Cancelled`], and without an item when
    /// the session is closed (by [`close`](Self::close) or by dropping every
    /// other handle: the iterator does not keep the session open) or the
    /// engine shut down and the queue is drained. Other polling errors are
    /// yielded once as [`Event::Error`] before it ends. See
    /// [`BlockingEvents::ended_by`].
    pub fn blocking_events(&self) -> BlockingEvents {
        BlockingEvents { session: Arc::downgrade(&self.inner), done: false, ended_by: None }
    }

    /// Runtime-agnostic async stream of events.
    ///
    /// Driven by the library's notify hook waking the task, then draining with
    /// a zero-timeout poll; it never blocks, creates no runtime and spawns no
    /// thread, so it works under tokio, async-std, smol, a UI executor or a
    /// hand-rolled `block_on`. It does not end on `Finished` (the session can
    /// be reset and reused); it ends when the session is closed, or when the
    /// engine is gone and every queued event was delivered. Other polling
    /// errors are yielded once as [`Event::Error`] before it ends.
    ///
    /// The stream does **not** keep the session open: when the last
    /// [`Session`] handle is dropped the native session closes and the stream
    /// ends with [`Events::ended_by`] = [`Error::Closed`].
    pub fn events(&self) -> Events {
        Events {
            id: self.inner.notify.new_id(),
            session: Arc::downgrade(&self.inner),
            notify: Arc::clone(&self.inner.notify),
            done: false,
            ended_by: None,
        }
    }

    fn validate(&self, req: &TranscribeRequest) -> Result<u64> {
        if !req.samples.is_empty() && !req.samples_i16.is_empty() {
            return Err(Error::InvalidRequest { message: "set either `samples` or `samples_i16`, not both".into() });
        }
        let rate = self.sample_rate();
        if req.sample_rate != 0 && req.sample_rate != rate {
            return Err(Error::InvalidRequest {
                message: format!(
                    "request is {} Hz but the session expects {} Hz: resample, open the session with that rate \
                     (`with_sample_rate`), or leave `sample_rate` at 0 to use the session's",
                    req.sample_rate, rate
                ),
            });
        }
        Ok((req.sample_count() as u64).saturating_mul(1000) / u64::from(rate.max(1)))
    }

    fn chunk_len(&self) -> usize {
        (self.sample_rate() / 10).max(1) as usize // 100 ms
    }

    fn push_chunk(&self, req: &TranscribeRequest, start: usize, len: usize) -> Result<()> {
        if req.samples.is_empty() {
            let chunk = req.samples_i16.get(start..start.saturating_add(len).min(req.samples_i16.len())).unwrap_or(&[]);
            self.push_audio_i16(chunk)
        } else {
            let chunk = req.samples.get(start..start.saturating_add(len).min(req.samples.len())).unwrap_or(&[]);
            self.push_audio(chunk)
        }
    }

    /// One-shot transcription. **BLOCKING** until the whole request is
    /// transcribed.
    ///
    /// Resets the session (discarding anything queued), applies
    /// `req.context` if given, pushes the audio in 100 ms chunks, backing off
    /// on [`Error::Overrun`] by waiting for events, then finishes and collects
    /// finals until [`Event::Finished`]. The session is left finished; call
    /// [`reset`](Self::reset) (or `transcribe` again) to reuse it. Don't
    /// consume this session's events elsewhere meanwhile.
    pub fn transcribe(&self, req: &TranscribeRequest) -> Result<TranscribeResponse> {
        api_guard("Session::transcribe")?;
        let started = Instant::now();
        let audio_ms = self.validate(req)?;
        self.reset()?;
        if let Some(context) = &req.context {
            self.set_context(context)?;
        }
        let mut collector = Collector::default();
        let (total, step) = (req.sample_count(), self.chunk_len());
        let mut pos = 0;
        while pos < total {
            match self.push_chunk(req, pos, step) {
                Ok(()) => pos = pos.saturating_add(step),
                Err(e) if e.is_overrun() => {
                    if let Some(ev) = self.next_event(Some(Duration::from_millis(10)))? {
                        collector.handle(ev, false)?;
                    }
                    continue;
                }
                Err(e) => return Err(e),
            }
            while let Some(ev) = self.try_next_event()? {
                collector.handle(ev, false)?;
            }
        }
        self.finish()?;
        loop {
            if let Some(ev) = self.next_event(None)? {
                if collector.handle(ev, true)? {
                    return Ok(collector.into_response(audio_ms, started));
                }
            }
        }
    }

    /// Async [`transcribe`](Self::transcribe): the same steps on the
    /// [`Events`] stream. Needs no runtime and never blocks the executor.
    ///
    /// Backpressure without a timer: when a push is rejected with
    /// [`Error::Overrun`], a ready event is consumed if there is one;
    /// otherwise the push is retried after yielding to the executor, for at
    /// most ~20 ms since the last event (input that is only waiting for the
    /// ingest thread drains in microseconds), and after that the task parks
    /// until the library's notify hook reports the next event (a backlog
    /// waiting for decodes drains as decodes complete, and each completion
    /// queues an event). So it never busy-spins for longer than that budget
    /// per event.
    pub fn transcribe_async(
        &self,
        req: TranscribeRequest,
    ) -> impl Future<Output = Result<TranscribeResponse>> + Send + 'static {
        let session = self.clone();
        async move {
            api_guard("Session::transcribe_async")?;
            let started = Instant::now();
            let audio_ms = session.validate(&req)?;
            session.reset()?;
            if let Some(context) = &req.context {
                session.set_context(context)?;
            }
            let mut events = session.events();
            let mut collector = Collector::default();
            let (total, step) = (req.sample_count(), session.chunk_len());
            let mut pos = 0;
            let mut spin_since: Option<Instant> = None;
            while pos < total {
                match session.push_chunk(&req, pos, step) {
                    Ok(()) => {
                        pos = pos.saturating_add(step);
                        spin_since = None;
                    }
                    Err(e) if e.is_overrun() => {
                        if let Some(ev) = session.try_next_event()? {
                            collector.handle(ev, false)?;
                            spin_since = None;
                            continue;
                        }
                        let since = *spin_since.get_or_insert_with(Instant::now);
                        if since.elapsed() < OVERRUN_SPIN {
                            YieldNow(false).await;
                        } else {
                            // Park until the next event.
                            match events.next().await {
                                Some(ev) => {
                                    collector.handle(ev, false)?;
                                }
                                None => return Err(events.ended_by().cloned().unwrap_or(Error::Closed)),
                            }
                            spin_since = None;
                        }
                        continue;
                    }
                    Err(e) => return Err(e),
                }
                while let Some(ev) = session.try_next_event()? {
                    collector.handle(ev, false)?;
                }
            }
            session.finish()?;
            while let Some(ev) = events.next().await {
                if collector.handle(ev, true)? {
                    return Ok(collector.into_response(audio_ms, started));
                }
            }
            Err(events.ended_by().cloned().unwrap_or(Error::Closed))
        }
    }
}

#[derive(Default)]
struct Collector {
    utterances: Vec<Transcript>,
    transcript: String,
    errors: Vec<ErrorEvent>,
    dropped_ms: u64,
}

impl Collector {
    /// `Ok(true)` once the transcription is complete.
    fn handle(&mut self, ev: Event, finishing: bool) -> Result<bool> {
        match ev {
            Event::Final(t) => {
                if !t.text.is_empty() {
                    // The running transcript only changes with non-empty finals.
                    self.transcript.clone_from(&t.transcript);
                    // A correction spoken as its own utterance carries the
                    // corrected whole: it takes the place of the final before it.
                    if t.join == Join::Replace {
                        self.utterances.pop();
                    }
                    self.utterances.push(t);
                }
                Ok(false)
            }
            Event::Finished { .. } => Ok(finishing),
            Event::Cancelled { .. } => Err(Error::Cancelled { message: "the session was cancelled".into() }),
            // The session stays usable after an ERROR unless it is SHUTDOWN
            // (header): keep the other utterances and report it.
            Event::Error(e) if e.error.is_shutdown() || e.error == Error::Closed => Err(e.error),
            Event::Error(e) => {
                self.errors.push(e);
                Ok(false)
            }
            Event::Overrun { dropped_ms, .. } => {
                self.dropped_ms = self.dropped_ms.saturating_add(u64::from(dropped_ms));
                Ok(false)
            }
            _ => Ok(false),
        }
    }

    fn into_response(self, audio_ms: u64, started: Instant) -> TranscribeResponse {
        let text = self.utterances.iter().map(|t| t.text.as_str()).collect::<Vec<_>>().join(" ");
        let wall_ms = u64::try_from(started.elapsed().as_millis()).unwrap_or(u64::MAX);
        TranscribeResponse {
            transcript: self.transcript,
            text,
            utterances: self.utterances,
            errors: self.errors,
            dropped_ms: self.dropped_ms,
            audio_ms,
            wall_ms,
        }
    }
}

/// Yields to the executor once.
struct YieldNow(bool);

impl Future for YieldNow {
    type Output = ();
    fn poll(mut self: Pin<&mut Self>, cx: &mut TaskContext<'_>) -> Poll<()> {
        if self.0 {
            Poll::Ready(())
        } else {
            self.0 = true;
            cx.waker().wake_by_ref();
            Poll::Pending
        }
    }
}

// ---------------------------------------------------------------------------
// Consumers
// ---------------------------------------------------------------------------

/// What a poll failure means for a consumer: `true` = the stream simply ends
/// (closed, or engine gone and drained), `false` = yield it as an error.
fn ends_quietly(e: &Error) -> bool {
    matches!(e, Error::Closed | Error::Shutdown { .. })
}

/// Async stream of a session's events; see [`Session::events`].
///
/// Implements [`futures_core::Stream`]; [`Events::next`] is a dependency-free
/// shortcut for `StreamExt::next`. It holds only a weak reference: it does not
/// keep the session open, and ends once every [`Session`] handle is gone.
#[must_use = "a stream does nothing unless it is polled"]
pub struct Events {
    session: Weak<SessionInner>,
    /// Kept so the waker registration can be removed after the session is gone.
    notify: Arc<NotifyShared>,
    id: u64,
    done: bool,
    ended_by: Option<Error>,
}

impl fmt::Debug for Events {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Events").field("id", &self.id).field("done", &self.done).finish()
    }
}

impl Events {
    /// Waits for the next event without needing `futures::StreamExt`.
    #[allow(clippy::should_implement_trait)] // async, like StreamExt::next
    pub fn next(&mut self) -> impl Future<Output = Option<Event>> + '_ {
        core::future::poll_fn(move |cx| Pin::new(&mut *self).poll_next(cx))
    }

    /// A handle to the session this stream reads from, while it is still
    /// open (`None` once it was closed or every `Session` handle was dropped).
    /// Holding the returned handle keeps the session open.
    pub fn session(&self) -> Option<Session> {
        let inner = self.session.upgrade().filter(|inner| !inner.is_closed())?;
        // Count the new handle only while another one exists: once the last
        // handle is being dropped the session is closing, and a handle
        // revived at that moment would fail every call.
        let mut n = inner.handles.load(Ordering::SeqCst);
        loop {
            if n == 0 {
                return None;
            }
            match inner.handles.compare_exchange_weak(n, n.saturating_add(1), Ordering::SeqCst, Ordering::SeqCst) {
                Ok(_) => break,
                Err(now) => n = now,
            }
        }
        Some(Session { inner })
    }

    /// Why the stream ended, once it has: [`Error::Closed`],
    /// [`Error::Shutdown`] (engine gone, queue drained), or the polling error
    /// it yielded last.
    pub fn ended_by(&self) -> Option<&Error> {
        self.ended_by.as_ref()
    }

    fn take_ready(&mut self) -> Option<Option<Event>> {
        let polled = match api_guard("Events::poll_next") {
            Ok(()) => match self.session.upgrade() {
                // Dropping `inner` here may close the session if every other
                // handle went away meanwhile; the next call then ends.
                Some(inner) => inner.poll_raw(0),
                None => Err(Error::Closed),
            },
            Err(e) => Err(e),
        };
        match polled {
            Ok(Some(ev)) => Some(Some(ev)),
            Ok(None) => None,
            Err(e) => {
                self.done = true;
                let quiet = ends_quietly(&e);
                self.ended_by = Some(e.clone());
                Some(if quiet { None } else { Some(Event::from_poll_error(e)) })
            }
        }
    }
}

impl Stream for Events {
    type Item = Event;

    fn poll_next(self: Pin<&mut Self>, cx: &mut TaskContext<'_>) -> Poll<Option<Event>> {
        let this = self.get_mut();
        if this.done {
            return Poll::Ready(None);
        }
        if let Some(item) = this.take_ready() {
            return Poll::Ready(item);
        }
        // Register, then poll again: an event that arrived between the first
        // poll and the registration fired the notify hook with no (or an old)
        // waker, so it would otherwise be missed until the next event.
        this.notify.register(this.id, cx.waker());
        if let Some(item) = this.take_ready() {
            return Poll::Ready(item);
        }
        Poll::Pending
    }

    fn size_hint(&self) -> (usize, Option<usize>) {
        (0, if self.done { Some(0) } else { None })
    }
}

/// Once the stream has ended it stays ended, so it can go into `select!`
/// without `.fuse()`.
impl FusedStream for Events {
    fn is_terminated(&self) -> bool {
        self.done
    }
}

impl Drop for Events {
    fn drop(&mut self) {
        self.notify.unregister(self.id);
    }
}

/// Blocking iterator of a session's events; see [`Session::blocking_events`].
///
/// Holds only a weak reference: it does not keep the session open.
#[derive(Debug)]
#[must_use = "an iterator does nothing unless it is advanced"]
pub struct BlockingEvents {
    session: Weak<SessionInner>,
    done: bool,
    ended_by: Option<Error>,
}

impl fmt::Debug for SessionInner {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("SessionInner").field("closed", &self.is_closed()).finish()
    }
}

impl BlockingEvents {
    /// Why the iterator ended without a terminal event, once it has:
    /// [`Error::Closed`] (also when every session handle was dropped),
    /// [`Error::Shutdown`], or the polling error it yielded last. `None` if it
    /// ended after `Finished`/`Cancelled` (or has not ended).
    pub fn ended_by(&self) -> Option<&Error> {
        self.ended_by.as_ref()
    }

    fn end(&mut self, e: Error) -> Option<Event> {
        self.done = true;
        let quiet = ends_quietly(&e);
        self.ended_by = Some(e.clone());
        if quiet {
            None
        } else {
            Some(Event::from_poll_error(e))
        }
    }
}

impl Iterator for BlockingEvents {
    type Item = Event;

    fn next(&mut self) -> Option<Event> {
        if self.done {
            return None;
        }
        if let Err(e) = api_guard("BlockingEvents::next") {
            return self.end(e);
        }
        while !self.done {
            // Upgrade per call: the session may have been closed by dropping
            // every user handle (the iterator holds none).
            let Some(inner) = self.session.upgrade() else {
                return self.end(Error::Closed);
            };
            // One blocking poll: a close (explicit, or the last Session handle
            // dropped) wakes it via vocaret_session_wake.
            let polled = inner.poll_raw(sys::VOCARET_WAIT_FOREVER);
            drop(inner); // may close the session if it was the last handle
            match polled {
                Ok(Some(ev)) => {
                    if matches!(ev, Event::Finished { .. } | Event::Cancelled { .. }) {
                        self.done = true;
                    }
                    return Some(ev);
                }
                Ok(None) => continue,
                Err(e) => return self.end(e),
            }
        }
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::task::Wake;

    fn final_event(text: &str, transcript: &str, join: Join) -> Event {
        Event::Final(Transcript { text: text.into(), transcript: transcript.into(), join, ..Transcript::default() })
    }

    #[test]
    fn transcribe_drops_the_final_a_correction_replaced() {
        let mut c = Collector::default();
        c.handle(final_event("Store the sessions in Redis.", "Store the sessions in Redis.", Join::First), true).unwrap();
        // "No wait, Postgres." after a pause: the corrected whole, in place of the final before it.
        let fixed = "Store the sessions in Postgres.";
        c.handle(final_event(fixed, fixed, Join::Replace), true).unwrap();
        c.handle(final_event("Then deploy.", "Store the sessions in Postgres. Then deploy.", Join::Sentence), true).unwrap();
        let r = c.into_response(0, Instant::now());
        assert_eq!(r.text, "Store the sessions in Postgres. Then deploy.");
        assert_eq!(r.transcript, r.text);
        assert_eq!(r.utterances.len(), 2);
    }

    struct CountingWaker(AtomicUsize);
    impl Wake for CountingWaker {
        fn wake(self: Arc<Self>) {
            self.0.fetch_add(1, Ordering::SeqCst);
        }
        fn wake_by_ref(self: &Arc<Self>) {
            self.0.fetch_add(1, Ordering::SeqCst);
        }
    }

    #[test]
    fn notify_registry_wakes_and_unregisters() {
        let n = NotifyShared::new();
        let a = Arc::new(CountingWaker(AtomicUsize::new(0)));
        let b = Arc::new(CountingWaker(AtomicUsize::new(0)));
        let (wa, wb) = (Waker::from(a.clone()), Waker::from(b.clone()));
        let (ia, ib) = (n.new_id(), n.new_id());
        n.register(ia, &wa);
        n.register(ia, &wa); // same waker: no duplicate
        n.register(ib, &wb);
        n.wake_all();
        assert_eq!(a.0.load(Ordering::SeqCst), 1);
        assert_eq!(b.0.load(Ordering::SeqCst), 1);
        n.unregister(ia);
        n.wake_all();
        assert_eq!(a.0.load(Ordering::SeqCst), 1);
        assert_eq!(b.0.load(Ordering::SeqCst), 2);
        assert_eq!(lock(&n.wakers).len(), 1);
    }

    #[test]
    fn notify_trampoline_tolerates_null_and_panicking_waker() {
        struct Panicky;
        impl Wake for Panicky {
            fn wake(self: Arc<Self>) {
                panic!("waker panicked");
            }
        }
        // SAFETY: NULL user is handled.
        unsafe { notify_trampoline(core::ptr::null_mut()) };
        let n = Arc::new(NotifyShared::new());
        n.register(n.new_id(), &Waker::from(Arc::new(Panicky)));
        // SAFETY: points at a live NotifyShared owned by an Arc.
        unsafe { notify_trampoline(Arc::as_ptr(&n).cast_mut().cast()) };
        // The registry is still usable after the caught panic, and the
        // trampoline's temporary strong reference was released.
        n.unregister(1);
        assert_eq!(Arc::strong_count(&n), 1);
    }

    #[test]
    fn waker_sees_callback_guard() {
        struct Probe(Mutex<Option<crate::error::Result<()>>>);
        impl Wake for Probe {
            fn wake(self: Arc<Self>) {
                *lock(&self.0) = Some(api_guard("Session::level"));
            }
        }
        let n = Arc::new(NotifyShared::new());
        let probe = Arc::new(Probe(Mutex::new(None)));
        n.register(n.new_id(), &Waker::from(probe.clone()));
        // SAFETY: points at a live NotifyShared owned by an Arc.
        unsafe { notify_trampoline(Arc::as_ptr(&n).cast_mut().cast()) };
        assert!(matches!(lock(&probe.0).take(), Some(Err(Error::CallbackReentry { .. }))));
    }

    #[test]
    fn collector_rules() {
        use crate::event::{ErrorEvent, EventMeta};
        let mut c = Collector::default();
        let t = |s: &str| Event::Final(Transcript { text: s.into(), ..Transcript::default() });
        assert!(!c.handle(t("one"), false).unwrap());
        assert!(!c.handle(t(""), false).unwrap());
        assert!(!c.handle(Event::Finished { meta: EventMeta::default() }, false).unwrap());
        assert!(!c.handle(t("two"), true).unwrap());
        assert!(c.handle(Event::Finished { meta: EventMeta::default() }, true).unwrap());
        assert!(matches!(
            c.handle(Event::Cancelled { meta: EventMeta::default() }, true),
            Err(Error::Cancelled { .. })
        ));
        let err = Event::Error(ErrorEvent { meta: EventMeta::default(), error: Error::from_status(40, "b") });
        assert!(!c.handle(err, true).unwrap(), "a backend error is recorded, not fatal");
        let down = Event::Error(ErrorEvent { meta: EventMeta::default(), error: Error::from_status(31, "") });
        assert!(matches!(c.handle(down, true), Err(Error::Shutdown { .. })));
        assert!(!c.handle(Event::Overrun { meta: EventMeta::default(), dropped_ms: 250 }, false).unwrap());
        assert!(!c.handle(Event::Overrun { meta: EventMeta::default(), dropped_ms: 100 }, false).unwrap());
        let r = c.into_response(1000, Instant::now());
        assert_eq!(r.errors.len(), 1);
        assert!(matches!(r.errors[0].error, Error::Backend { .. }));
        assert_eq!(r.dropped_ms, 350);
        assert_eq!(r.text, "one two");
        assert_eq!(r.utterances.len(), 2);
        assert_eq!(r.audio_ms, 1000);
    }

    #[test]
    fn gate_bits() {
        assert_eq!(CLOSED & DONE, 0);
        assert_eq!(COUNT & (CLOSED | DONE), 0);
        assert!(ends_quietly(&Error::Closed));
        assert!(ends_quietly(&Error::from_status(31, "")));
        assert!(!ends_quietly(&Error::from_status(41, "")));
    }
}
