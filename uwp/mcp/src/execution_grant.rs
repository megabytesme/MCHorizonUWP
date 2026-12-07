//! Optional per-client execution gate. No production tool uses it; opt-in
//! OAuth::open_with_execution connects owner invalidation to this lifecycle.
//!
//! Admission, UI execution start and revocation linearize at atomic RMWs on
//! the same state word. Marking revocation forbids every later promotion from
//! queued to running. A running effect may finish; only a successful worker-side
//! drain permits acknowledging that all admitted effects have stopped.
//!
//! This ordering does NOT make an independently changing owner flag or clock
//! atomic with the execution CAS. Every external revocation path must mark all
//! affected grants before invalidating their owners. Expiry is sampled check-time
//! admission, not a hard real-time cutoff or preemption guarantee. See the
//! integration contract beside this module before wiring privileged UI actions.
//!
//! Queued permits are logically cancelled at the mark and excluded from drain.
//! Their retained safe owner handle remains until the native job drops it; a UI
//! callback which never runs cannot prevent drain. Native queues/captures must
//! remain bounded and be cancelled/dropped separately to reclaim that memory.
use std::{
    sync::{
        atomic::{AtomicUsize, Ordering},
        Arc,
    },
    thread::{self, ThreadId},
    time::{Duration, Instant},
};

/// Worker-side publication fencing and retained revocation batches. This does
/// not enable any application tool or native dispatcher integration.
pub mod lifecycle;
pub mod session_fence;
pub mod ui_handoff;

const PART_BITS: u32 = (usize::BITS - 1) / 2;
const COUNT_MASK: usize = (1usize << PART_BITS) - 1;
const RUNNING_ONE: usize = 1usize << PART_BITS;
const REVOKED: usize = 1usize << (usize::BITS - 1);
const ATTEMPTS: usize = 8;

/// Validation must be nonblocking, bounded and free of UI/network/storage work.
/// A client ID identifies the authorization owner, never an access-token secret.
/// A sampled true result is not a revocation barrier. Owner invalidation must
/// be paired with mark_revoked; this trait alone cannot close that race.
pub trait Authorization: Send + Sync {
    fn client_id(&self) -> &str;
    fn is_authorized(&self) -> bool;
}
impl Authorization for crate::oauth::Principal {
    fn client_id(&self) -> &str {
        &self.client_id
    }
    fn is_authorized(&self) -> bool {
        self.is_active()
    }
}
impl<T: Authorization> Authorization for Arc<T> {
    fn client_id(&self) -> &str {
        self.as_ref().client_id()
    }
    fn is_authorized(&self) -> bool {
        self.as_ref().is_authorized()
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum CreateError {
    InvalidClient,
    InvalidCapacity,
    Expired,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Denied {
    Revoked,
    Expired,
    OwnerInactive,
    Capacity,
    Contended,
    WrongThread,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DrainError {
    UiThread,
    TimedOut { running: usize },
    PersistenceTimedOut { writers: usize },
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Counts {
    pub running: usize,
    /// Zero after revocation: these jobs can no longer start an effect.
    pub queued: usize,
    /// Retained cancelled ticket objects, not active reservations or effects.
    pub cancelled_queued: usize,
}

struct Inner<T> {
    owner: T,
    expires: Instant,
    ui: ThreadId,
    capacity: usize,
    state: AtomicUsize,
}
fn queued(state: usize) -> usize {
    state & COUNT_MASK
}
fn running(state: usize) -> usize {
    (state >> PART_BITS) & COUNT_MASK
}
impl<T: Authorization> Inner<T> {
    fn mark(&self) {
        self.state.fetch_or(REVOKED, Ordering::AcqRel);
    }
    fn validate(&self, now: Instant) -> Result<(), Denied> {
        if now >= self.expires {
            self.mark();
            return Err(Denied::Expired);
        }
        if self.state.load(Ordering::Acquire) & REVOKED != 0 {
            return Err(Denied::Revoked);
        }
        if !self.owner.is_authorized() {
            self.mark();
            return Err(Denied::OwnerInactive);
        }
        Ok(())
    }
}

pub struct Grant<T> {
    inner: Arc<Inner<T>>,
}
impl<T> Clone for Grant<T> {
    fn clone(&self) -> Self {
        Self {
            inner: self.inner.clone(),
        }
    }
}
impl<T: Authorization> Grant<T> {
    /// `ui` must be captured on the actual UI thread. Expiration is monotonic;
    /// owner validation may impose an earlier credential/policy expiration.
    pub fn new(
        owner: T,
        expires: Instant,
        ui: ThreadId,
        capacity: usize,
    ) -> Result<Self, CreateError> {
        if owner.client_id().is_empty()
            || owner.client_id().len() > 128
            || owner.client_id().chars().any(char::is_control)
        {
            return Err(CreateError::InvalidClient);
        }
        if capacity == 0 || capacity > COUNT_MASK {
            return Err(CreateError::InvalidCapacity);
        }
        if expires <= Instant::now() {
            return Err(CreateError::Expired);
        }
        Ok(Self {
            inner: Arc::new(Inner {
                owner,
                expires,
                ui,
                capacity,
                state: AtomicUsize::new(0),
            }),
        })
    }
    pub fn client_id(&self) -> &str {
        self.inner.owner.client_id()
    }
    pub fn same_instance(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.inner, &other.inner)
    }
    /// Bounded CAS attempts; no mutex, sleep, drain or dispatcher wait.
    pub fn try_admit(&self) -> Result<Admission<T>, Denied> {
        self.admit_at(Instant::now())
    }
    fn admit_at(&self, now: Instant) -> Result<Admission<T>, Denied> {
        self.inner.validate(now)?;
        let mut state = self.inner.state.load(Ordering::Acquire);
        for _ in 0..ATTEMPTS {
            if state & REVOKED != 0 {
                return Err(Denied::Revoked);
            }
            if queued(state) + running(state) >= self.inner.capacity {
                return Err(Denied::Capacity);
            }
            match self.inner.state.compare_exchange(
                state,
                state + 1,
                Ordering::AcqRel,
                Ordering::Acquire,
            ) {
                Ok(_) => {
                    return Ok(Admission {
                        inner: self.inner.clone(),
                        phase: Phase::Queued,
                    })
                }
                Err(found) => state = found,
            }
        }
        Err(Denied::Contended)
    }
    /// Mark FIRST, without waiting. Later UI start CASs observe the revoked bit.
    /// Queued tickets cannot run and do not hold up the returned drain handle.
    pub fn mark_revoked(&self) -> Revocation<T> {
        self.inner.mark();
        Revocation {
            inner: self.inner.clone(),
        }
    }
    pub fn is_revoked(&self) -> bool {
        self.inner.state.load(Ordering::Acquire) & REVOKED != 0
    }
    pub fn counts(&self) -> Counts {
        counts(self.inner.state.load(Ordering::Acquire))
    }
    // One snapshot: separately sampling counts before observing revocation can
    // otherwise retire a grant which promoted to Running between those reads.
    pub(crate) fn is_retired(&self) -> bool {
        self.retired_after_snapshot(|| {})
    }
    fn retired_after_snapshot(&self, observed: impl FnOnce()) -> bool {
        let state = self.inner.state.load(Ordering::Acquire);
        observed();
        state & REVOKED != 0 && queued(state) == 0 && running(state) == 0
    }
}
fn counts(state: usize) -> Counts {
    let revoked = state & REVOKED != 0;
    Counts {
        running: running(state),
        queued: if revoked { 0 } else { queued(state) },
        cancelled_queued: if revoked { queued(state) } else { 0 },
    }
}

enum Phase {
    Queued,
    Running,
}
/// Move this object into the native queued job. It is deliberately not Clone.
pub struct Admission<T> {
    inner: Arc<Inner<T>>,
    phase: Phase,
}
impl<T: Authorization> Admission<T> {
    /// The actual effect must not occur until this transition succeeds on UI.
    /// Retain the returned guard through async effect completion, not just until
    /// a dispatcher enqueue returns. Failure consumes/releases this admission.
    pub fn try_start_on_ui(mut self) -> Result<Execution<T>, Denied> {
        if thread::current().id() != self.inner.ui {
            return Err(Denied::WrongThread);
        }
        let mut state = self.inner.state.load(Ordering::Acquire);
        for _ in 0..ATTEMPTS {
            self.inner.validate(Instant::now())?;
            if state & REVOKED != 0 {
                return Err(Denied::Revoked);
            }
            // This permit owns exactly one queued count; no other path clears
            // it. Revocation keeps raw cancelled counts for wait-free Drop.
            let next = state - 1 + RUNNING_ONE;
            match self.inner.state.compare_exchange(
                state,
                next,
                Ordering::AcqRel,
                Ordering::Acquire,
            ) {
                Ok(_) => {
                    self.phase = Phase::Running;
                    return Ok(Execution { permit: self });
                }
                Err(found) => state = found,
            }
        }
        Err(Denied::Contended)
    }
    /// Convenience only for a fully synchronous UI effect. Async effects must
    /// retain Execution until their actual completion/cancellation callback.
    pub fn execute_on_ui<R>(self, effect: impl FnOnce(&T) -> R) -> Result<R, Denied> {
        let execution = self.try_start_on_ui()?;
        Ok(effect(execution.owner()))
    }
}
impl<T> Drop for Admission<T> {
    fn drop(&mut self) {
        let amount = match self.phase {
            Phase::Queued => 1,
            Phase::Running => RUNNING_ONE,
        };
        self.inner.state.fetch_sub(amount, Ordering::AcqRel);
    }
}
/// Safe retained ownership for a started effect. State release is one atomic
/// decrement; owner/allocator destructors must also remain safe on their thread.
pub struct Execution<T> {
    permit: Admission<T>,
}
impl<T: Authorization> Execution<T> {
    pub fn owner(&self) -> &T {
        &self.permit.inner.owner
    }
    /// Cooperative cancellation only; this cannot roll back an existing effect.
    pub fn is_cancelled(&self) -> bool {
        self.permit.inner.validate(Instant::now()).is_err()
    }
}

pub struct Revocation<T> {
    inner: Arc<Inner<T>>,
}
impl<T> Revocation<T> {
    pub fn counts(&self) -> Counts {
        counts(self.inner.state.load(Ordering::Acquire))
    }
    /// Worker-only bounded drain. Never hold an OAuth/router/UI lock while
    /// waiting: an in-flight effect may need that lock to complete. Queued jobs
    /// do not need to execute a callback for this wait to finish. A timed-out
    /// running effect is not quiesced and must never be reported as drained.
    /// Polling is confined to the worker and capped at two-millisecond sleeps;
    /// UI release remains one atomic instruction without a lock/wakeup race.
    pub fn wait_drained(&self, deadline: Instant) -> Result<Counts, DrainError> {
        if thread::current().id() == self.inner.ui {
            return Err(DrainError::UiThread);
        }
        loop {
            let counts = self.counts();
            if counts.running == 0 {
                return Ok(counts);
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(DrainError::TimedOut {
                    running: counts.running,
                });
            }
            thread::sleep(remaining.min(Duration::from_millis(2)));
        }
    }
}

#[cfg(test)]
mod tests;
