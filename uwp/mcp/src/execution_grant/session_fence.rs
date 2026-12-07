//! Stable process-session fence for UI-origin No AI/lifecycle closure. Closing
//! uses bounded atomic CAS, never registry/router/storage locks. Queued
//! tickets do not delay drain. Reopening is worker-only and never revives them.
use std::{
    sync::{
        atomic::{AtomicUsize, Ordering},
        Arc,
    },
    thread::{self, ThreadId},
    time::{Duration, Instant},
};
const COUNT_BITS: u32 = 8;
const COUNT_MASK: usize = (1 << COUNT_BITS) - 1;
const CLOSED: usize = 1 << (usize::BITS - 1);
const FAILED: usize = 1 << (usize::BITS - 2);
const EPOCH_BITS: u32 = (usize::BITS - 2 - COUNT_BITS) / 2;
const EPOCH_ONE: usize = 1 << COUNT_BITS;
const EPOCH_MASK: usize = ((1 << EPOCH_BITS) - 1) << COUNT_BITS;
const CLOSE_ONE: usize = 1 << (COUNT_BITS + EPOCH_BITS);
const CLOSE_MASK: usize = !(CLOSED | FAILED | EPOCH_MASK | COUNT_MASK);
const ATTEMPTS: usize = 8;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    Closed,
    Busy,
    Capacity,
    Contended,
    WrongThread,
    Exhausted,
    Stale,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DrainError {
    UiThread,
    TimedOut { running: usize },
}
struct Inner {
    state: AtomicUsize,
    ui: ThreadId,
}
#[derive(Clone)]
pub struct Fence(Arc<Inner>);
impl Fence {
    /// `ui` is captured by Rust invoked on the actual XAML UI thread. The native
    /// caller must verify dispatcher HasThreadAccess before registration.
    pub fn new(ui: ThreadId) -> Self {
        Self(Arc::new(Inner {
            state: AtomicUsize::new(CLOSED),
            ui,
        }))
    }
    pub fn ui_thread(&self) -> ThreadId {
        self.0.ui
    }
    pub fn is_closed(&self) -> bool {
        self.0.state.load(Ordering::Acquire) & CLOSED != 0
    }
    /// Capture BEFORE checking authoritative NoAI/lifecycle policy. Opening
    /// consumes this exact closed version once; a newer close invalidates it.
    pub fn prepare_reopen_on_worker(&self) -> Result<Reopen, Error> {
        if thread::current().id() == self.0.ui {
            return Err(Error::WrongThread);
        }
        let state = self.0.state.load(Ordering::Acquire);
        if state & FAILED != 0 || state & EPOCH_MASK == EPOCH_MASK {
            return Err(Error::Exhausted);
        }
        if state & CLOSED == 0 || state & COUNT_MASK != 0 {
            return Err(Error::Busy);
        }
        Ok(Reopen {
            fence: self.clone(),
            expected: state,
        })
    }
    /// Snapshot only: no running count is held while dispatcher work is queued.
    pub fn ticket(&self) -> Result<Ticket, Error> {
        let state = self.0.state.load(Ordering::Acquire);
        if state & CLOSED != 0 {
            return Err(Error::Closed);
        }
        Ok(Ticket {
            fence: self.clone(),
            epoch: state & EPOCH_MASK,
        })
    }
    /// Pin an admitted worker operation (including publication/storage) through
    /// its actual completion. A close can mark immediately; reopening waits.
    pub fn begin_operation_on_worker(&self) -> Result<Execution, Error> {
        if thread::current().id() == self.0.ui {
            return Err(Error::WrongThread);
        }
        self.ticket()?.start(false)
    }
    pub fn close(&self) -> Drain {
        let mut state = self.0.state.load(Ordering::Acquire);
        for _ in 0..ATTEMPTS {
            if state & FAILED != 0 || state & CLOSE_MASK == CLOSE_MASK {
                break;
            }
            let next = (state + CLOSE_ONE) | CLOSED;
            match self
                .0
                .state
                .compare_exchange(state, next, Ordering::AcqRel, Ordering::Acquire)
            {
                Ok(_) => {
                    return Drain {
                        fence: self.clone(),
                        epoch: next & EPOCH_MASK,
                    }
                }
                Err(found) => state = found,
            }
        }
        // Contention/exhaustion must not permit a stale worker to reopen. A
        // permanent failed/closed mark is one final RMW and requires restart.
        let state = self.0.state.fetch_or(CLOSED | FAILED, Ordering::AcqRel);
        Drain {
            fence: self.clone(),
            epoch: state & EPOCH_MASK,
        }
    }
}
pub struct Reopen {
    fence: Fence,
    expected: usize,
}
impl Reopen {
    /// Caller must have validated current policy after obtaining this ticket.
    /// Never retry using a newer state without a fresh policy check.
    pub fn open_on_worker(self) -> Result<(), Error> {
        if thread::current().id() == self.fence.0.ui {
            return Err(Error::WrongThread);
        }
        let next = (self.expected & !CLOSED) + EPOCH_ONE;
        self.fence
            .0
            .state
            .compare_exchange(self.expected, next, Ordering::AcqRel, Ordering::Acquire)
            .map(|_| ())
            .map_err(|_| Error::Stale)
    }
}
pub struct Ticket {
    fence: Fence,
    epoch: usize,
}
impl Ticket {
    pub fn try_start_on_ui(self) -> Result<Execution, Error> {
        self.start(true)
    }
    fn start(self, ui: bool) -> Result<Execution, Error> {
        if ui && thread::current().id() != self.fence.0.ui {
            return Err(Error::WrongThread);
        }
        let mut state = self.fence.0.state.load(Ordering::Acquire);
        for _ in 0..ATTEMPTS {
            if state & CLOSED != 0 || state & EPOCH_MASK != self.epoch {
                return Err(Error::Closed);
            }
            if state & COUNT_MASK == COUNT_MASK {
                return Err(Error::Capacity);
            }
            match self.fence.0.state.compare_exchange(
                state,
                state + 1,
                Ordering::AcqRel,
                Ordering::Acquire,
            ) {
                Ok(_) => {
                    return Ok(Execution {
                        fence: self.fence,
                        epoch: self.epoch,
                    })
                }
                Err(found) => state = found,
            }
        }
        Err(Error::Contended)
    }
}
/// Retain through UI effect, response flush/close or admitted worker I/O. Not
/// Clone. No new epoch can open until every execution in this epoch drops.
pub struct Execution {
    fence: Fence,
    epoch: usize,
}
impl Execution {
    pub fn is_cancelled(&self) -> bool {
        let state = self.fence.0.state.load(Ordering::Acquire);
        state & CLOSED != 0 || state & EPOCH_MASK != self.epoch
    }
}
impl Drop for Execution {
    fn drop(&mut self) {
        self.fence.0.state.fetch_sub(1, Ordering::AcqRel);
    }
}
#[derive(Clone)]
pub struct Drain {
    fence: Fence,
    epoch: usize,
}
impl Drain {
    pub fn wait_on_worker(&self, deadline: Instant) -> Result<(), DrainError> {
        if thread::current().id() == self.fence.0.ui {
            return Err(DrainError::UiThread);
        }
        loop {
            let state = self.fence.0.state.load(Ordering::Acquire);
            let running = state & COUNT_MASK;
            if state & EPOCH_MASK != self.epoch || running == 0 {
                return Ok(());
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(DrainError::TimedOut { running });
            }
            thread::sleep(remaining.min(Duration::from_millis(2)));
        }
    }
}

#[cfg(test)]
mod tests;
