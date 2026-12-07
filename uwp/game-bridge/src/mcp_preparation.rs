//! UWP whole-flow ownership. Native posted callbacks and detached account/cache
//! workers retain the same Arc until their actual completion/destruction.
use super::{
    SCOPED_DESTRUCTIVE_READY, SCOPED_LAUNCHER_ENABLED, SCOPED_LAUNCHER_PLAY_ENABLED,
    SCOPED_UI_FENCE,
    preparation_gate::{Gate, ReadLease, Writer},
};
use horizon_uwp_mcp::execution_grant::{Admission, Authorization, Execution, session_fence};
use std::{
    cell::RefCell,
    ffi::c_void,
    sync::{
        Arc, OnceLock,
        atomic::{AtomicUsize, Ordering},
    },
    thread::{self, ThreadId},
    time::{Duration, Instant},
};

const MAX_CONTINUATION_OWNERS: usize = 16;

/// Owners crossing the native ABI can be finally destroyed on the UI thread.
/// # Safety
/// The entire reachable destruction graph must contain no explicit waits,
/// authority/registry/router/storage locks, I/O or callbacks into application
/// code, and must not panic. Validation retains Authorization's bounded
/// nonblocking contract.
/// Ordinary allocator latency is not a hard real-time guarantee. Do not add a
/// blanket implementation for Authorization, Arc<T>, or Principal wrappers.
pub(crate) unsafe trait NativeRetirementSafe: Authorization {}

// Principal::try_admit_execution returns Admission<Arc<AccessLease>>, not a
// Principal or OAuth owner. AccessLease contains String/scalars/AtomicBool only
// and has no Drop implementation, persistence or registry reference. Grant,
// session and preparation guards add atomic decrements and Arc deallocation;
// none owns the registry Session/State or OAuth database. Re-audit if these
// destruction graphs change (oauth.rs, execution_grant.rs/session_fence.rs,
// mcp_preparation_gate.rs).
unsafe impl NativeRetirementSafe for Arc<horizon_uwp_mcp::oauth::AccessLease> {}

struct ContinuationState<T> {
    access: Execution<T>,
    session: session_fence::Execution,
    preparation: Arc<ReadLease>,
    owners: AtomicUsize,
    ui: ThreadId,
    play_generation: OnceLock<u64>,
}

/// Dormant compound ownership for explicitly registered asynchronous work.
/// Every actual worker/callback must own a handle until it finishes or is
/// destroyed. Cancellation only invalidates handles; it never releases running
/// ownership early. No response, TLS scope or timeout owns this lifetime.
///
/// The opaque ABI and native compound helpers retain this owner independently
/// for each registration. The synchronous scoped queue's finish callback and
/// preparation-only Flow cannot substitute for actual terminal ownership.
/// No launcher action currently creates this owner; do not widen admission
/// without qualifying the complete operation and its cancellation paths.
pub(crate) struct Continuation<T> {
    state: Arc<ContinuationState<T>>,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum ContinuationError {
    Disabled,
    Cancelled,
    Admission,
    Capacity,
    Contended,
}

impl<T: Authorization> Continuation<T> {
    /// Consume the exact admission and session ticket on their registered UI
    /// thread, before issuing any effect. The retained preparation lease must
    /// already belong to this flow. Failure releases every consumed owner.
    pub(crate) fn start_on_ui(
        admission: Admission<T>,
        ticket: session_fence::Ticket,
        preparation: Arc<ReadLease>,
    ) -> Result<Self, ContinuationError> {
        if !SCOPED_LAUNCHER_ENABLED {
            return Err(ContinuationError::Disabled);
        }
        if !preparation.is_current() {
            return Err(ContinuationError::Cancelled);
        }
        let session = ticket
            .try_start_on_ui()
            .map_err(|_| ContinuationError::Admission)?;
        let access = admission
            .try_start_on_ui()
            .map_err(|_| ContinuationError::Admission)?;
        let owner = Self {
            state: Arc::new(ContinuationState {
                access,
                session,
                preparation,
                owners: AtomicUsize::new(1),
                ui: thread::current().id(),
                play_generation: OnceLock::new(),
            }),
        };
        if !owner.is_current() {
            return Err(ContinuationError::Cancelled);
        }
        Ok(owner)
    }

    pub(crate) fn client_id(&self) -> &str {
        self.state.access.owner().client_id()
    }

    /// Cooperative check before a new continuation effect. An effect admitted
    /// before revocation may already be running; this is not preemption.
    pub(crate) fn is_current(&self) -> bool {
        self.state.preparation.is_current()
            && !self.state.session.is_cancelled()
            && !self.state.access.is_cancelled()
    }

    /// Bounded fan-out, with no fresh admission or owner lookup. Deliberately
    /// not Clone: capacity/revocation failure must prevent issuing child work.
    pub(crate) fn try_retain(&self) -> Result<Self, ContinuationError> {
        if !self.is_current() {
            return Err(ContinuationError::Cancelled);
        }
        let mut owners = self.state.owners.load(Ordering::Acquire);
        for _ in 0..8 {
            if owners >= MAX_CONTINUATION_OWNERS {
                return Err(ContinuationError::Capacity);
            }
            match self.state.owners.compare_exchange(
                owners,
                owners + 1,
                Ordering::AcqRel,
                Ordering::Acquire,
            ) {
                Ok(_) => {
                    let child = Self {
                        state: self.state.clone(),
                    };
                    if !child.is_current() {
                        return Err(ContinuationError::Cancelled);
                    }
                    return Ok(child);
                }
                Err(found) => owners = found,
            }
        }
        Err(ContinuationError::Contended)
    }
}

impl<T> Drop for Continuation<T> {
    fn drop(&mut self) {
        self.state.owners.fetch_sub(1, Ordering::AcqRel);
    }
}

trait ErasedContinuation: Send + Sync {
    fn current(&self, require_ui: bool) -> bool;
    fn retain(&self) -> Result<Box<dyn ErasedContinuation>, ContinuationError>;
    fn identity(&self) -> *const c_void;
    fn preparation_identity(&self) -> *const c_void;
    fn bind_play_generation(&self, generation: u64) -> bool;
    fn play_generation(&self) -> Option<u64>;
}
impl<T: NativeRetirementSafe + 'static> ErasedContinuation for Continuation<T> {
    fn current(&self, require_ui: bool) -> bool {
        (!require_ui || thread::current().id() == self.state.ui) && self.is_current()
    }
    fn retain(&self) -> Result<Box<dyn ErasedContinuation>, ContinuationError> {
        Ok(Box::new(self.try_retain()?))
    }
    fn identity(&self) -> *const c_void {
        Arc::as_ptr(&self.state).cast()
    }
    fn preparation_identity(&self) -> *const c_void {
        Arc::as_ptr(&self.state.preparation).cast()
    }
    fn bind_play_generation(&self, generation: u64) -> bool {
        self.state.play_generation.set(generation).is_ok()
    }
    fn play_generation(&self) -> Option<u64> {
        self.state.play_generation.get().copied()
    }
}

// A sized opaque allocation keeps Rust trait-object representation out of C.
// Each native registration owns a separate allocation/count. Native closure
// copies may share THAT registration until their actual last destruction.
struct NativeContinuation {
    owner: Box<dyn ErasedContinuation>,
}

// Never expose this guard: independently owned nested guards permit safe
// out-of-order drops to restore a stale native previous pointer.
struct ContinuationScope {
    previous: *mut c_void,
}
impl<T: NativeRetirementSafe + 'static> Continuation<T> {
    pub(crate) fn into_native_context(self) -> Result<*const c_void, ContinuationError> {
        if !self.is_current() {
            return Err(ContinuationError::Cancelled);
        }
        Ok(Box::into_raw(Box::new(NativeContinuation {
            owner: Box::new(self),
        }))
        .cast())
    }

    /// Run synchronously under an already-started exact native context. The
    /// guard stays private to this call, enforcing same-thread LIFO restoration
    /// on return and unwind; the closure cannot receive, leak or reorder it.
    /// Native push consumes the opaque owner on EVERY result, including error.
    pub(crate) fn with_native_context<R>(
        self,
        action: impl FnOnce() -> R,
    ) -> Result<R, ContinuationError> {
        let owned = self.into_native_context()?;
        let mut previous = std::ptr::null_mut();
        if unsafe { horizon_uwp_continuation_context_push(owned, &mut previous) } != 1 {
            return Err(ContinuationError::Admission);
        }
        let _context = ContinuationScope { previous };
        Ok(action())
    }
}
impl Drop for ContinuationScope {
    fn drop(&mut self) {
        unsafe { horizon_uwp_continuation_context_pop(self.previous) };
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_play_handoff_enabled() -> i32 {
    i32::from(SCOPED_LAUNCHER_ENABLED && SCOPED_LAUNCHER_PLAY_ENABLED)
}

/// A consumed one-shot MENU choice, with the exact strong compound identity
/// and preparation group pinned across account work and prepared publication.
pub(crate) struct PlayOwner {
    native: Box<NativeContinuation>,
    flow: Arc<ReadLease>,
    generation: u64,
}
impl PlayOwner {
    /// Native transfers one live opaque allocation on status Compound only.
    unsafe fn from_choice(
        owned: *const c_void,
        generation: u64,
        flow: Arc<ReadLease>,
    ) -> Result<Self, ()> {
        if owned.is_null() {
            return Err(());
        }
        let native = unsafe { Box::from_raw(owned.cast_mut().cast::<NativeContinuation>()) };
        let owner = Self {
            native,
            flow,
            generation,
        };
        if generation == 0
            || !owner.flow.is_current()
            || !owner.native.owner.current(false)
            || owner.native.owner.preparation_identity() != Arc::as_ptr(&owner.flow).cast()
            || !owner.native.owner.bind_play_generation(generation)
        {
            return Err(());
        }
        Ok(owner)
    }
    pub(crate) fn is_current(&self) -> bool {
        self.generation != 0
            && self.native.owner.play_generation() == Some(self.generation)
            && self.flow.is_current()
            && self.native.owner.current(false)
            && self.native.owner.preparation_identity() == Arc::as_ptr(&self.flow).cast()
    }
    pub(crate) fn with_native_context<R>(&self, action: impl FnOnce() -> R) -> Result<R, ()> {
        if !self.is_current() {
            return Err(());
        }
        let owner = self.native.owner.retain().map_err(|_| ())?;
        let owned = Box::into_raw(Box::new(NativeContinuation { owner })).cast();
        let mut previous = std::ptr::null_mut();
        if unsafe { horizon_uwp_continuation_context_push(owned, &mut previous) } != 1 {
            return Err(());
        }
        let _context = ContinuationScope { previous };
        if !self.is_current() {
            return Err(());
        }
        Ok(action())
    }
    // The caller keeps the borrowed opaque handle alive for this entire check.
    unsafe fn matches_context(&self, current: *const c_void) -> bool {
        self.is_current() && unsafe { self.same_context(current) }
    }
    // Cleanup identity only: revocation cannot prevent retiring this same
    // already-owned generation, but never authorizes another effect.
    unsafe fn same_context(&self, current: *const c_void) -> bool {
        !current.is_null()
            && self.generation != 0
            && self.native.owner.play_generation() == Some(self.generation)
            && unsafe { &*current.cast::<NativeContinuation>() }
                .owner
                .identity()
                == self.native.owner.identity()
    }
}

/// Original ownership remains pinned even after the single native transfer.
/// This prevents identity reuse and holds the grant through actual run return.
pub(crate) struct PreparedPlay {
    owner: PlayOwner,
    transferred: bool,
}
impl PreparedPlay {
    pub(crate) fn new(owner: PlayOwner) -> Self {
        Self {
            owner,
            transferred: false,
        }
    }
    pub(crate) fn is_current(&self) -> bool {
        self.owner.is_current()
    }
    pub(crate) fn retain_once(
        &mut self,
        expected_preparation: *const c_void,
    ) -> Result<*const c_void, ()> {
        if self.transferred
            || !self.owner.is_current()
            || expected_preparation != Arc::as_ptr(&self.owner.flow).cast()
        {
            return Err(());
        }
        let owner = self.owner.native.owner.retain().map_err(|_| ())?;
        let owned = Box::into_raw(Box::new(NativeContinuation { owner })).cast();
        self.transferred = true;
        Ok(owned)
    }
    pub(crate) fn authorize_run(&self) -> bool {
        self.transferred
            && unsafe {
                self.owner
                    .matches_context(horizon_uwp_continuation_context_borrow())
            }
    }
    /// # Safety
    /// borrowed is null or one live opaque native handle, retained by caller.
    unsafe fn authorize_launch(&self, borrowed: *const c_void) -> bool {
        self.transferred
            && unsafe { self.owner.matches_context(borrowed) }
            && unsafe {
                self.owner
                    .matches_context(horizon_uwp_continuation_context_borrow())
            }
            && self.owner.native.owner.current(true)
    }
    /// # Safety
    /// borrowed is live for this call. This is cleanup identity, not authority.
    pub(crate) unsafe fn can_discard(
        &self,
        expected_preparation: *const c_void,
        borrowed: *const c_void,
    ) -> bool {
        self.transferred
            && expected_preparation == Arc::as_ptr(&self.owner.flow).cast()
            && unsafe { self.owner.same_context(borrowed) }
            && unsafe {
                self.owner
                    .same_context(horizon_uwp_continuation_context_borrow())
            }
    }
}

/// Read-only launch preflight; no admission, transfer, retain, wait or fallback.
/// The slot keeps the original identity/generation strongly pinned. A newer
/// prepared slot, another compound group, revocation or session close denies.
/// # Safety
/// borrowed_owner is null or a live owned opaque handle borrowed for this call.
pub(crate) unsafe fn prepared_context_current(
    flow: &Option<Arc<ReadLease>>,
    play: Option<&PreparedPlay>,
    expected_preparation: *const c_void,
    borrowed_owner: *const c_void,
) -> bool {
    if horizon_uwp_mcp_play_handoff_enabled() != 1
        || !flow.as_ref().is_some_and(|flow| {
            flow.is_current() && Arc::as_ptr(flow).cast() == expected_preparation
        })
    {
        return false;
    }
    match play {
        None => {
            borrowed_owner.is_null()
                && unsafe { horizon_uwp_continuation_context_borrow() }.is_null()
        }
        Some(play) => unsafe { play.authorize_launch(borrowed_owner) },
    }
}

pub(crate) fn menu_generation() -> Result<u64, ()> {
    if horizon_uwp_mcp_play_handoff_enabled() != 1 {
        return Err(());
    }
    let flow = Scope::capture()
        .filter(|flow| flow.is_current())
        .ok_or(())?;
    let generation = unsafe { horizon_uwp_dialog_choice_generation(Arc::as_ptr(&flow).cast()) };
    if generation == 0 {
        Err(())
    } else {
        Ok(generation)
    }
}
pub(crate) fn take_menu_choice(generation: u64) -> Result<Option<(i32, Option<PlayOwner>)>, ()> {
    if horizon_uwp_mcp_play_handoff_enabled() != 1 || generation == 0 {
        return Err(());
    }
    let flow = Scope::capture()
        .filter(|flow| flow.is_current())
        .ok_or(())?;
    let mut choice = 0;
    let mut owned = std::ptr::null();
    let status = unsafe {
        horizon_uwp_dialog_choice_take(
            Arc::as_ptr(&flow).cast(),
            generation,
            &mut choice,
            &mut owned,
        )
    };
    match (status, choice, owned.is_null()) {
        (0, 0, true) => Ok(None),
        (1, choice, true) if choice != 0 => Ok(Some((choice, None))),
        (2, 1, false) => Ok(Some((
            1,
            Some(unsafe { PlayOwner::from_choice(owned, generation, flow) }?),
        ))),
        _ => {
            unsafe {
                horizon_uwp_mcp_continuation_release(owned);
            }
            Err(())
        }
    }
}

/// Capture only the explicit compound context installed on THIS native thread.
/// No current owner means denial, even when preparation-only TLS is present.
/// The returned allocation is owned and must be released exactly once.
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_continuation_capture() -> *const c_void {
    if !SCOPED_LAUNCHER_ENABLED {
        return std::ptr::null();
    }
    std::panic::catch_unwind(|| unsafe {
        // Native borrow is synchronous/nonthrowing. Its context stays live
        // throughout this same-thread bounded retain; no borrowed pointer escapes.
        horizon_uwp_mcp_continuation_retain(horizon_uwp_continuation_context_borrow())
    })
    .unwrap_or(std::ptr::null())
}

/// # Safety
/// Borrow one live opaque owner from capture/retain/into_native_context. Its
/// owner must remain alive throughout this call. Null is accepted as denial.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_continuation_retain(
    borrowed: *const c_void,
) -> *const c_void {
    if !SCOPED_LAUNCHER_ENABLED || borrowed.is_null() {
        return std::ptr::null();
    }
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let source = unsafe { &*borrowed.cast::<NativeContinuation>() };
        source
            .owner
            .retain()
            .ok()
            .map_or(std::ptr::null(), |owner| {
                Box::into_raw(Box::new(NativeContinuation { owner })).cast()
            })
    }))
    .unwrap_or(std::ptr::null())
}

fn continuation_current(borrowed: *const c_void, require_ui: bool) -> i32 {
    if !SCOPED_LAUNCHER_ENABLED || borrowed.is_null() {
        return 0;
    }
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        i32::from(
            unsafe { &*borrowed.cast::<NativeContinuation>() }
                .owner
                .current(require_ui),
        )
    }))
    .unwrap_or(0)
}
/// # Safety
/// Borrow one live opaque owner; no release may race this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_continuation_current(borrowed: *const c_void) -> i32 {
    continuation_current(borrowed, false)
}
/// # Safety
/// Same borrowed-owner contract as current. Additionally requires the UI thread
/// captured by the successful exact client/session admission.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_continuation_current_on_ui(
    borrowed: *const c_void,
) -> i32 {
    continuation_current(borrowed, true)
}
/// # Safety
/// Both pointers are borrowed from live owned compound/preparation handles.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_continuation_preparation_matches(
    owner: *const c_void,
    preparation: *const c_void,
) -> i32 {
    if owner.is_null() || preparation.is_null() || !SCOPED_LAUNCHER_ENABLED {
        return 0;
    }
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let owner = unsafe { &*owner.cast::<NativeContinuation>() };
        i32::from(owner.owner.current(false) && owner.owner.preparation_identity() == preparation)
    }))
    .unwrap_or(0)
}
/// # Safety
/// Consume one live allocation exactly once, only after its actual registration
/// has completed or all callback copies have been destroyed. Cancellation,
/// timeout and failed-registration uncertainty do not by themselves retire it.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_continuation_release(owned: *const c_void) {
    if !owned.is_null() {
        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            drop(unsafe { Box::from_raw(owned.cast_mut().cast::<NativeContinuation>()) });
        }));
    }
}

static GATE: OnceLock<Arc<Gate>> = OnceLock::new();
fn gate() -> &'static Arc<Gate> {
    GATE.get_or_init(Gate::new)
}
thread_local! { static CURRENT:RefCell<Option<Arc<ReadLease>>>=const {RefCell::new(None)}; }
unsafe extern "C" {
    fn horizon_uwp_preparation_context_borrow() -> *const c_void;
    fn horizon_uwp_dialog_choice_generation(preparation: *const c_void) -> u64;
    fn horizon_uwp_dialog_choice_take(
        preparation: *const c_void,
        generation: u64,
        choice: *mut i32,
        owned: *mut *const c_void,
    ) -> i32;
    fn horizon_uwp_continuation_context_borrow() -> *const c_void;
    fn horizon_uwp_continuation_context_push(
        owned: *const c_void,
        previous: *mut *mut c_void,
    ) -> i32;
    fn horizon_uwp_continuation_context_pop(previous: *mut c_void);
    fn horizon_uwp_preparation_context_push(
        owned: *const c_void,
        previous: *mut *mut c_void,
    ) -> i32;
    fn horizon_uwp_preparation_context_pop(previous: *mut c_void);
}
pub(crate) struct Scope {
    lease: Option<Arc<ReadLease>>,
    previous: Option<Arc<ReadLease>>,
    native_previous: *mut c_void,
    native: bool,
}
impl Scope {
    pub(crate) fn enter() -> Result<Self, ()> {
        if !SCOPED_LAUNCHER_ENABLED {
            return Self::enter_captured(None);
        }
        let lease = CURRENT.with(|current| current.borrow().clone());
        let lease = match lease {
            Some(lease) => lease,
            None => {
                let borrowed = unsafe { horizon_uwp_preparation_context_borrow() };
                if borrowed.is_null() {
                    gate().try_read().map_err(|_| ())?
                } else {
                    // Native holds this Arc through the synchronous borrow.
                    unsafe {
                        Arc::increment_strong_count(borrowed.cast::<ReadLease>());
                    }
                    unsafe { Arc::from_raw(borrowed.cast::<ReadLease>()) }
                }
            }
        };
        Self::enter_captured(Some(lease))
    }
    pub(crate) fn capture() -> Option<Arc<ReadLease>> {
        CURRENT.with(|current| current.borrow().clone())
    }
    pub(crate) fn retained_current(lease: &Option<Arc<ReadLease>>) -> bool {
        !SCOPED_LAUNCHER_ENABLED || lease.as_ref().is_some_and(|lease| lease.is_current())
    }
    pub(crate) fn enter_captured(lease: Option<Arc<ReadLease>>) -> Result<Self, ()> {
        if !SCOPED_LAUNCHER_ENABLED {
            return Ok(Self {
                lease: None,
                previous: None,
                native_previous: std::ptr::null_mut(),
                native: false,
            });
        }
        let lease = lease.filter(|lease| lease.is_current()).ok_or(())?;
        let raw = Arc::into_raw(lease.clone()).cast();
        let mut native_previous = std::ptr::null_mut();
        // Native consumes raw on every outcome. Its posted UI owners retain
        // that shared Arc independently of this worker's scope.
        if unsafe { horizon_uwp_preparation_context_push(raw, &mut native_previous) } != 1 {
            return Err(());
        }
        let previous = CURRENT.with(|current| current.replace(Some(lease.clone())));
        Ok(Self {
            lease: Some(lease),
            previous,
            native_previous,
            native: true,
        })
    }
    pub(crate) fn is_current(&self) -> bool {
        !SCOPED_LAUNCHER_ENABLED || self.lease.as_ref().is_some_and(|lease| lease.is_current())
    }
    /// Caller holds the same publication-slot mutex used by destructive discard.
    /// A close after this check is followed by discard acquiring that mutex;
    /// a close before it prevents stale retained ownership from publishing.
    pub(crate) fn publish<T>(&self, slot: &mut Option<T>, value: T) -> Result<(), T> {
        if !self.is_current() || slot.is_some() {
            return Err(value);
        }
        *slot = Some(value);
        Ok(())
    }
}
impl Drop for Scope {
    fn drop(&mut self) {
        if self.native {
            CURRENT.with(|current| {
                current.replace(self.previous.take());
            });
            unsafe {
                horizon_uwp_preparation_context_pop(self.native_previous);
            }
        }
    }
}
pub(crate) fn cancelled() -> bool {
    SCOPED_LAUNCHER_ENABLED
        && (CURRENT.with(|current| {
            current
                .borrow()
                .as_ref()
                .is_none_or(|lease| !lease.is_current())
        }) || {
            let borrowed = unsafe { horizon_uwp_continuation_context_borrow() };
            !borrowed.is_null() && unsafe { horizon_uwp_mcp_continuation_current(borrowed) } != 1
        })
}

#[cfg(feature = "uwp-account")]
struct AccountFlowStore {
    flow: Option<Arc<ReadLease>>,
    authority: Result<Option<Box<NativeContinuation>>, ()>,
}
#[cfg(feature = "uwp-account")]
impl AccountFlowStore {
    fn current(&self) -> bool {
        Scope::retained_current(&self.flow)
            && match &self.authority {
                Ok(Some(owner)) => owner.owner.current(false),
                Ok(None) => true,
                Err(()) => false,
            }
    }
}
#[cfg(feature = "uwp-account")]
impl horizon_account_core::vault::SecretStore for AccountFlowStore {
    fn get(&self, key: &str) -> Result<Option<String>, horizon_account_core::vault::StoreError> {
        use horizon_account_core::vault::SecretStore;
        if !self.current() {
            return Err(horizon_account_core::vault::StoreError);
        }
        horizon_account_core::vault::CredentialLocker.get(key)
    }
    fn set(&self, key: &str, value: &str) -> Result<(), horizon_account_core::vault::StoreError> {
        use horizon_account_core::vault::SecretStore;
        if !self.current() {
            return Err(horizon_account_core::vault::StoreError);
        }
        horizon_account_core::vault::CredentialLocker.set(key, value)
    }
    fn remove(&self, key: &str) -> Result<bool, horizon_account_core::vault::StoreError> {
        use horizon_account_core::vault::SecretStore;
        if !self.current() {
            return Err(horizon_account_core::vault::StoreError);
        }
        horizon_account_core::vault::CredentialLocker.remove(key)
    }
}
#[cfg(feature = "uwp-account")]
pub(crate) fn account_store() -> Arc<dyn horizon_account_core::vault::SecretStore> {
    let flow = Scope::capture();
    let borrowed = if SCOPED_LAUNCHER_ENABLED {
        unsafe { horizon_uwp_continuation_context_borrow() }
    } else {
        std::ptr::null()
    };
    let authority = if borrowed.is_null() {
        Ok(None)
    } else {
        let owned = unsafe { horizon_uwp_mcp_continuation_retain(borrowed) };
        if owned.is_null() {
            Err(())
        } else {
            let owner = unsafe { Box::from_raw(owned.cast_mut().cast::<NativeContinuation>()) };
            if flow
                .as_ref()
                .is_some_and(|flow| owner.owner.preparation_identity() == Arc::as_ptr(flow).cast())
            {
                Ok(Some(owner))
            } else {
                Err(())
            }
        }
    };
    Arc::new(AccountFlowStore { flow, authority })
}

#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_preparation_acquire() -> *const c_void {
    if !SCOPED_LAUNCHER_ENABLED {
        return std::ptr::null();
    }
    std::panic::catch_unwind(|| {
        gate()
            .try_read()
            .ok()
            .map_or(std::ptr::null(), |lease| Arc::into_raw(lease).cast())
    })
    .unwrap_or(std::ptr::null())
}
/// # Safety
/// Pointer is one live owned Arc from acquire/capture, released exactly once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_preparation_release(owned: *const c_void) {
    if !owned.is_null() {
        drop(unsafe { Arc::from_raw(owned.cast::<ReadLease>()) });
    }
}
/// # Safety
/// Pointer is borrowed while its native shared owner remains live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_preparation_current(owned: *const c_void) -> i32 {
    i32::from(!owned.is_null() && unsafe { &*owned.cast::<ReadLease>() }.is_current())
}
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_preparation_closed() -> i32 {
    i32::from(SCOPED_LAUNCHER_ENABLED && gate().is_closed())
}
#[unsafe(no_mangle)]
pub extern "C" fn horizon_uwp_mcp_preparation_fail() {
    if SCOPED_LAUNCHER_ENABLED {
        gate().fail_closed();
        super::horizon_uwp_mcp_close_fast();
    }
}

/// Worker-only. 1 transfers an exclusive intent; native must cancel old UI,
/// poll ready with deadline, perform mutation only after ready, then end once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_destructive_begin(out: *mut *mut c_void) -> i32 {
    if out.is_null() {
        return -1;
    }
    unsafe {
        *out = std::ptr::null_mut();
    }
    if !SCOPED_LAUNCHER_ENABLED {
        return 1;
    }
    if !SCOPED_DESTRUCTIVE_READY {
        return -4;
    }
    if SCOPED_UI_FENCE
        .get()
        .is_none_or(|fence| fence.ui_thread() == std::thread::current().id())
    {
        return -3;
    }
    if CURRENT.with(|current| current.borrow().is_some()) {
        return -3;
    }
    let writer = match gate().close_for_write() {
        Ok(writer) => writer,
        Err(_) => return -1,
    };
    super::horizon_uwp_mcp_close_fast();
    if !crate::discard_prepared_for_mcp(Instant::now() + Duration::from_secs(2)) {
        return -1;
    }
    unsafe {
        *out = Box::into_raw(Box::new(writer)).cast();
    }
    1
}
/// # Safety
/// intent is the unique live result of destructive_begin, used on its worker.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_destructive_ready(intent: *const c_void) -> i32 {
    if intent.is_null() {
        return i32::from(!SCOPED_LAUNCHER_ENABLED);
    }
    i32::from(unsafe { &*intent.cast::<Writer>() }.ready())
}
/// # Safety
/// Consume intent once. Negative result poisons uncertain/failed writes; zero
/// means pending with no write; positive means success. All keep startup closed
/// through restart. No drop path reopens or acknowledges an unfinished intent.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn horizon_uwp_mcp_destructive_end(intent: *mut c_void, result: i32) {
    if intent.is_null() {
        return;
    }
    let writer = unsafe { Box::from_raw(intent.cast::<Writer>()) };
    if result < 0 {
        writer.fail_closed();
    }
}
