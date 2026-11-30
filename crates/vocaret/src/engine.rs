//! The engine handle, model loading (blocking and async) and native logging.

use crate::config::{init, EngineConfig, LogHandler, LogLevel, ModelConfig, SessionConfig};
use crate::error::{check, Error, Result};
use crate::event::{EngineStats, ModelInfo};
use crate::ffi::{api_guard, contain_panic, cstr_lossy, cstring, in_callback, lock, CallbackGuard, CallbackKind};
use crate::session::{NotifyShared, Session};
use core::ffi::{c_char, c_void};
use core::fmt;
use core::future::Future;
use core::mem::{size_of, MaybeUninit};
use core::pin::Pin;
use core::ptr::NonNull;
use core::task::{Context as TaskContext, Poll, Waker};
use vocaret_sys as sys;
use std::sync::{Arc, Mutex, PoisonError, RwLock, Weak};

/// The native engine pointer.
struct RawEngine(NonNull<sys::vocaret_engine>);

// SAFETY: vocaret.h, "Threads": every function may be called from any
// thread, concurrently, on the same handle; the only exclusion is
// vocaret_engine_destroy, which must not race other calls on the handle or
// itself. `EngineInner` enforces that exclusion with an RwLock: every call
// holds the read lock, destroy takes the write lock and clears the pointer.
unsafe impl Send for RawEngine {}
// SAFETY: see the `Send` impl above; shared access only ever makes the
// concurrent calls the header allows.
unsafe impl Sync for RawEngine {}

/// Keeps the user's log closure alive for as long as the library may call it.
struct LogState {
    handler: LogHandler,
}

struct EngineInner {
    raw: RwLock<Option<RawEngine>>,
    /// Sessions' wake-up state. The header promises that engine destroy calls
    /// each live session's notify hook once; waking them here as well is
    /// belt and braces (and covers sessions whose hook was already removed).
    sessions: Mutex<Vec<Weak<NotifyShared>>>,
    /// Must outlive the native engine: dropped only after destroy returned.
    log: Option<Box<LogState>>,
}

impl EngineInner {
    fn shutdown(&self) -> bool {
        if in_callback() {
            // The header forbids destroy from a library callback (it would
            // join the thread we're on). Leave it to a later shutdown/drop.
            return false;
        }
        let taken = self.raw.write().unwrap_or_else(PoisonError::into_inner).take();
        if let Some(raw) = taken {
            // SAFETY: the pointer came from vocaret_engine_create and is
            // destroyed exactly once (it was just taken out of the Option).
            // Holding the write lock excluded every other call on it, and we
            // are not on a library callback thread (checked above).
            unsafe { sys::vocaret_engine_destroy(raw.0.as_ptr()) };
            self.wake_sessions();
        }
        true
    }

    fn wake_sessions(&self) {
        let sessions = core::mem::take(&mut *lock(&self.sessions));
        for s in sessions.iter().filter_map(Weak::upgrade) {
            s.wake_all();
        }
    }
}

impl Drop for EngineInner {
    fn drop(&mut self) {
        if !self.shutdown() {
            // Dropped on a library callback thread: we cannot destroy here.
            // Leak the engine and the log closure it may still call rather
            // than deadlock or free memory the library still uses.
            // (RawEngine has no Drop, so leaving it in place leaks the native
            // engine; only the log state needs an explicit leak.)
            if let Some(log) = self.log.take() {
                let _ = Box::leak(log);
            }
        }
    }
}

/// Worker threads plus loaded models. One per process is normal.
///
/// Cheap to clone (an `Arc` inside). The native engine is destroyed when the
/// last clone is dropped or when [`Engine::shutdown`] is called, whichever
/// comes first. Destroy is the one **bounded-blocking** operation: it aborts
/// in-flight decodes and joins the library's threads (and waits for any
/// blocking [`Engine::load_model`] running on another thread to return).
///
/// Sessions outlive the engine safely: their operations then fail with
/// [`Error::Shutdown`].
#[derive(Clone)]
pub struct Engine {
    inner: Arc<EngineInner>,
}

impl fmt::Debug for Engine {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Engine").field("alive", &self.is_alive()).finish()
    }
}

unsafe extern "C" fn log_trampoline(user: *mut c_void, level: sys::vocaret_log_level, message: *const c_char) {
    contain_panic(|| {
        let _guard = CallbackGuard::enter(CallbackKind::Log, 0);
        if user.is_null() {
            return;
        }
        // SAFETY: `user` is the address of the engine's boxed LogState, which
        // is freed only after vocaret_engine_destroy returned (or leaked);
        // the header guarantees no log call after destroy returns.
        let state = unsafe { &*(user as *const LogState) };
        // SAFETY: the message is a NUL-terminated string valid for this call.
        let text = unsafe { cstr_lossy(message) };
        state.handler.call(LogLevel::from_c(level as i32), &text);
    });
}

impl Engine {
    /// Starts the library's worker threads. Does not load any model.
    ///
    /// The engine creates no async runtime; the threads it starts are the
    /// native core's own (decode workers, one ingest thread, and a loader per
    /// in-flight async load), bounded by the config.
    pub fn new(config: EngineConfig) -> Result<Engine> {
        api_guard("Engine::new")?;
        // The header: compare the library's ABI version with the one these
        // bindings were generated from, and call nothing else if they differ.
        // SAFETY: no arguments and no preconditions.
        let abi = unsafe { sys::vocaret_abi_version() };
        if abi != sys::VOCARET_ABI_VERSION {
            return Err(Error::Unsupported {
                message: format!(
                    "the linked native library has ABI version {abi}; this crate was built for ABI version {}. \
                     Use the library release with the same version as the crate (VOCARET_LIB_DIR, or the copy \
                     next to the executable)",
                    sys::VOCARET_ABI_VERSION
                ),
            });
        }
        let mut raw_config = config.to_raw(init::engine_config())?;
        let log = config.log.clone().map(|handler| Box::new(LogState { handler }));
        if let Some(state) = &log {
            raw_config.raw.log_fn = Some(log_trampoline);
            raw_config.raw.log_user = (&**state as *const LogState).cast_mut().cast::<c_void>();
        }
        let mut out: *mut sys::vocaret_engine = core::ptr::null_mut();
        // SAFETY: raw_config (and the strings/log state it points at) is valid
        // for the call; the library copies what it needs. `out` is a valid
        // out-pointer.
        let status = unsafe { sys::vocaret_engine_create(&raw_config.raw, &mut out) };
        check(status)?;
        let raw = NonNull::new(out)
            .ok_or_else(|| Error::Internal { message: "vocaret_engine_create returned a NULL engine".into() })?;
        Ok(Engine {
            inner: Arc::new(EngineInner {
                raw: RwLock::new(Some(RawEngine(raw))),
                sessions: Mutex::new(Vec::new()),
                log,
            }),
        })
    }

    /// Runs `f` with the live engine pointer, holding the read lock so that
    /// destroy cannot race the call.
    fn with_raw<T>(&self, api: &str, f: impl FnOnce(*mut sys::vocaret_engine) -> Result<T>) -> Result<T> {
        // From a log callback (possibly on this very thread, inside a blocking
        // load_model that holds the read lock) or a notify/load callback, the
        // header forbids vocaret calls: fail before touching any lock.
        api_guard(api)?;
        let guard = self.inner.raw.read().unwrap_or_else(PoisonError::into_inner);
        match guard.as_ref() {
            Some(raw) => f(raw.0.as_ptr()),
            None => Err(Error::shutdown_rust()),
        }
    }

    /// Destroys the native engine now (bounded-blocking, see the type docs).
    /// Idempotent. Other clones and sessions stay safe to use; their calls
    /// return [`Error::Shutdown`], and pending event streams are woken so they
    /// can observe it.
    ///
    /// Calling this from a library callback (a log closure or a waker that
    /// runs inline) is refused and does nothing; the header forbids destroy
    /// there.
    pub fn shutdown(&self) {
        let _ = self.inner.shutdown();
    }

    /// `true` until [`shutdown`](Self::shutdown) ran.
    ///
    /// Never blocks: while a shutdown is in progress on another thread (it
    /// holds the handle while it joins the library's threads) this already
    /// answers `false`. A log or load callback may therefore call it, or
    /// format the engine with `{:?}`, without deadlocking that shutdown.
    pub fn is_alive(&self) -> bool {
        self.inner.raw.try_read().map(|g| g.is_some()).unwrap_or(false)
    }

    /// **Blocking**: reads the model file and builds the weights (seconds for
    /// large models). Use [`load_model_async`](Self::load_model_async) from
    /// async code or a UI thread.
    ///
    /// While it runs it holds off [`Engine::shutdown`] and the last drop of the
    /// engine: destroy waits until the load has finished, because the load
    /// call itself must not race destroy. Apps should prefer
    /// [`load_model_async`](Self::load_model_async), which the engine aborts
    /// on shutdown (the future then resolves to [`Error::Shutdown`]).
    pub fn load_model(&self, config: &ModelConfig) -> Result<Model> {
        let raw = config.to_raw(init::model_config())?;
        self.with_raw("Engine::load_model", |engine| {
            // SAFETY: engine is live (read lock held); raw.raw and its strings
            // are valid for the call.
            check(unsafe { sys::vocaret_engine_load_model(engine, &raw.raw) })
        })?;
        Ok(Model { id: config.id.clone() })
    }

    /// Non-blocking model load. The load starts immediately on a short-lived
    /// library thread; the returned future resolves when it settles and needs
    /// no particular runtime (it is woken from the library's callback).
    ///
    /// Dropping the future does not cancel the load: the model still ends up
    /// loaded under its id (unload it if unwanted). If the engine is shut
    /// down first, the future resolves to [`Error::Shutdown`].
    pub fn load_model_async(&self, config: ModelConfig) -> LoadModel {
        let raw = match config.to_raw(init::model_config()) {
            Ok(r) => r,
            Err(e) => return LoadModel::ready(Err(e)),
        };
        let shared = Arc::new(LoadShared { state: Mutex::new(LoadState { result: None, waker: None }) });
        let user = Arc::into_raw(Arc::clone(&shared)).cast_mut().cast::<c_void>();
        let started = self.with_raw("Engine::load_model_async", |engine| {
            // SAFETY: engine is live (read lock held); raw.raw and its strings
            // are valid for the call. On VOCARET_OK the library takes the
            // `user` reference and passes it to `load_done` exactly once.
            check(unsafe { sys::vocaret_engine_load_model_async(engine, &raw.raw, Some(load_done), user) })
        });
        match started {
            Ok(()) => LoadModel { state: LoadModelState::Pending { shared, id: config.id } },
            Err(e) => {
                // SAFETY: on an error return (or when the engine was already
                // shut down and C was never called) `done` will never run, so
                // the reference handed out with Arc::into_raw is still ours.
                drop(unsafe { Arc::from_raw(user.cast_const().cast::<LoadShared>()) });
                LoadModel::ready(Err(e))
            }
        }
    }

    /// Unloads a model. Fails with [`Error::ModelInUse`] while sessions use it.
    pub fn unload_model(&self, model: impl AsRef<str>) -> Result<()> {
        let id = cstring("id", model.as_ref())?;
        self.with_raw("Engine::unload_model", |engine| {
            // SAFETY: engine is live; id is a valid C string for the call.
            check(unsafe { sys::vocaret_engine_unload_model(engine, id.as_ptr()) })
        })
    }

    /// Facts about a loaded model.
    pub fn model_info(&self, model: impl AsRef<str>) -> Result<ModelInfo> {
        let id = cstring("id", model.as_ref())?;
        self.with_raw("Engine::model_info", |engine| {
            // SAFETY: all-zero is a valid vocaret_model_info.
            let mut info: sys::vocaret_model_info = unsafe { MaybeUninit::zeroed().assume_init() };
            info.struct_size = size_of::<sys::vocaret_model_info>() as u32;
            // SAFETY: engine is live; id and the out-pointer are valid.
            check(unsafe { sys::vocaret_engine_get_model_info(engine, id.as_ptr(), &mut info) })?;
            Ok(ModelInfo::from_raw(&info))
        })
    }

    /// Engine counters.
    pub fn stats(&self) -> Result<EngineStats> {
        self.with_raw("Engine::stats", |engine| {
            // SAFETY: all-zero is a valid vocaret_engine_stats.
            let mut stats: sys::vocaret_engine_stats = unsafe { MaybeUninit::zeroed().assume_init() };
            stats.struct_size = size_of::<sys::vocaret_engine_stats>() as u32;
            // SAFETY: engine is live; the out-pointer is valid.
            check(unsafe { sys::vocaret_engine_get_stats(engine, &mut stats) })?;
            Ok(EngineStats::from_raw(&stats))
        })
    }

    /// Opens a dictation session (non-blocking). The model named by
    /// `config.model_id` must be loaded.
    pub fn open_session(&self, config: &SessionConfig) -> Result<Session> {
        let session = self.with_raw("Engine::open_session", |engine| {
            // SAFETY: engine is live for the duration of the call (read lock).
            unsafe { Session::open(engine, config) }
        })?;
        let mut sessions = lock(&self.inner.sessions);
        sessions.retain(|w| w.strong_count() > 0);
        sessions.push(session.notify_weak());
        Ok(session)
    }
}

// ---------------------------------------------------------------------------
// Async load: a std-only oneshot completed by the C callback.
// ---------------------------------------------------------------------------

struct LoadState {
    result: Option<Result<()>>,
    waker: Option<Waker>,
}

struct LoadShared {
    state: Mutex<LoadState>,
}

unsafe extern "C" fn load_done(
    user: *mut c_void,
    _model_id: *const c_char,
    status: sys::vocaret_status,
    message: *const c_char,
) {
    contain_panic(|| {
        let _guard = CallbackGuard::enter(CallbackKind::Load, 0);
        if user.is_null() {
            return;
        }
        // SAFETY: `user` is the Arc::into_raw reference handed to
        // vocaret_engine_load_model_async, which returned OK; the library
        // calls this exactly once, so we take that reference back exactly once.
        let shared = unsafe { Arc::from_raw(user.cast_const().cast::<LoadShared>()) };
        let result = if status == sys::VOCARET_OK {
            Ok(())
        } else {
            // SAFETY: message is NULL or a NUL-terminated string valid for this call.
            Err(Error::from_status(status as i32, unsafe { cstr_lossy(message) }))
        };
        // Wake a clone and keep the registered waker in the state, so it is
        // dropped later by the future's own thread, not here.
        let waker = {
            let mut st = lock(&shared.state);
            st.result = Some(result);
            st.waker.clone()
        };
        if let Some(w) = waker {
            w.wake();
        }
    });
}

enum LoadModelState {
    Ready(Option<Result<Model>>),
    Pending { shared: Arc<LoadShared>, id: String },
}

/// Future returned by [`Engine::load_model_async`].
#[must_use = "the load runs anyway; await this to learn whether it succeeded"]
pub struct LoadModel {
    state: LoadModelState,
}

impl LoadModel {
    fn ready(result: Result<Model>) -> LoadModel {
        LoadModel { state: LoadModelState::Ready(Some(result)) }
    }
}

impl fmt::Debug for LoadModel {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("LoadModel")
    }
}

impl Future for LoadModel {
    type Output = Result<Model>;

    fn poll(self: Pin<&mut Self>, cx: &mut TaskContext<'_>) -> Poll<Self::Output> {
        let this = self.get_mut();
        match &mut this.state {
            LoadModelState::Ready(result) => {
                Poll::Ready(result.take().unwrap_or_else(|| {
                    Err(Error::InvalidRequest { message: "LoadModel polled after completion".into() })
                }))
            }
            LoadModelState::Pending { shared, id } => {
                let settled = {
                    let mut st = lock(&shared.state);
                    let settled = st.result.take();
                    if settled.is_none() {
                        match &st.waker {
                            Some(w) if w.will_wake(cx.waker()) => {}
                            _ => st.waker = Some(cx.waker().clone()),
                        }
                    }
                    settled
                };
                match settled {
                    None => Poll::Pending,
                    Some(result) => {
                        let id = core::mem::take(id);
                        this.state = LoadModelState::Ready(None);
                        Poll::Ready(result.map(|()| Model { id }))
                    }
                }
            }
        }
    }
}

/// A loaded model, by id. Pass [`Model::id`] as `SessionConfig::model_id`.
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub struct Model {
    id: String,
}

impl Model {
    /// A handle for a model that is (or will be) loaded under `id`.
    pub fn from_id(id: impl Into<String>) -> Model {
        Model { id: id.into() }
    }

    pub fn id(&self) -> &str {
        &self.id
    }
}

impl AsRef<str> for Model {
    fn as_ref(&self) -> &str {
        &self.id
    }
}
