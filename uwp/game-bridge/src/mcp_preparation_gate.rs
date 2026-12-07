//! Whole preparation/account-flow leases versus destructive native operations.
//! A read lease must be retained by every actual async/store/UI owner. Closing
//! invalidates old continuations immediately; destruction waits off UI until all
//! retained owners retire. Timeout leaves the gate closed and data untouched.
use std::{
    sync::{
        Arc,
        atomic::{AtomicBool, AtomicUsize, Ordering},
    },
    thread::{self, ThreadId},
    time::{Duration, Instant},
};
const COUNT_BITS: u32 = 8;
const COUNT_MASK: usize = (1 << COUNT_BITS) - 1;
const CLOSED: usize = 1 << (usize::BITS - 1);
const FAILED: usize = 1 << (usize::BITS - 2);
const EPOCH_ONE: usize = 1 << COUNT_BITS;
const EPOCH_MASK: usize = !(CLOSED | FAILED | COUNT_MASK);
pub struct Gate {
    state: AtomicUsize,
    writer: AtomicBool,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    Closed,
    Busy,
    Capacity,
    Contended,
    Exhausted,
    UiThread,
    Pending { owners: usize },
}
impl Gate {
    pub fn new() -> Arc<Self> {
        Arc::new(Self {
            state: AtomicUsize::new(0),
            writer: AtomicBool::new(false),
        })
    }
    pub fn try_read(self: &Arc<Self>) -> Result<Arc<ReadLease>, Error> {
        let mut state = self.state.load(Ordering::Acquire);
        for _ in 0..8 {
            if state & (CLOSED | FAILED) != 0 {
                return Err(Error::Closed);
            }
            if state & COUNT_MASK == COUNT_MASK {
                return Err(Error::Capacity);
            }
            match self
                .state
                .compare_exchange(state, state + 1, Ordering::AcqRel, Ordering::Acquire)
            {
                Ok(_) => {
                    return Ok(Arc::new(ReadLease {
                        gate: self.clone(),
                        epoch: state & EPOCH_MASK,
                    }));
                }
                Err(found) => state = found,
            }
        }
        Err(Error::Contended)
    }
    pub fn is_closed(&self) -> bool {
        self.state.load(Ordering::Acquire) & (CLOSED | FAILED) != 0
    }
    pub fn fail_closed(&self) {
        self.state.fetch_or(CLOSED | FAILED, Ordering::AcqRel);
    }
    /// One exclusive intent owner. Repeated attempts may resume an earlier
    /// timed-out closed intent, but cannot reopen stale read leases.
    pub fn close_for_write(self: &Arc<Self>) -> Result<Writer, Error> {
        self.writer
            .compare_exchange(false, true, Ordering::AcqRel, Ordering::Acquire)
            .map_err(|_| Error::Busy)?;
        let owner = Writer { gate: self.clone() };
        let mut state = self.state.load(Ordering::Acquire);
        for _ in 0..8 {
            if state & FAILED != 0 {
                return Err(Error::Closed);
            }
            if state & CLOSED != 0 {
                return Ok(owner);
            }
            if state & EPOCH_MASK == EPOCH_MASK {
                self.state.fetch_or(CLOSED | FAILED, Ordering::AcqRel);
                return Err(Error::Exhausted);
            }
            let next = (state + EPOCH_ONE) | CLOSED;
            match self
                .state
                .compare_exchange(state, next, Ordering::AcqRel, Ordering::Acquire)
            {
                Ok(_) => return Ok(owner),
                Err(found) => state = found,
            }
        }
        self.state.fetch_or(CLOSED | FAILED, Ordering::AcqRel);
        Err(Error::Contended)
    }
}
pub struct ReadLease {
    gate: Arc<Gate>,
    epoch: usize,
}
impl ReadLease {
    pub fn is_current(&self) -> bool {
        let state = self.gate.state.load(Ordering::Acquire);
        state & (CLOSED | FAILED) == 0 && state & EPOCH_MASK == self.epoch
    }
}
impl Drop for ReadLease {
    fn drop(&mut self) {
        self.gate.state.fetch_sub(1, Ordering::AcqRel);
    }
}
pub struct Writer {
    gate: Arc<Gate>,
}
impl Writer {
    pub fn ready(&self) -> bool {
        let state = self.gate.state.load(Ordering::Acquire);
        state & FAILED == 0 && state & COUNT_MASK == 0 && state & CLOSED != 0
    }
    pub fn wait_on_worker(&self, deadline: Instant, ui: ThreadId) -> Result<(), Error> {
        if thread::current().id() == ui {
            return Err(Error::UiThread);
        }
        loop {
            let state = self.gate.state.load(Ordering::Acquire);
            if state & FAILED != 0 {
                return Err(Error::Closed);
            }
            let owners = state & COUNT_MASK;
            if owners == 0 {
                return Ok(());
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(Error::Pending { owners });
            }
            thread::sleep(remaining.min(Duration::from_millis(2)));
        }
    }
    /// A failed or uncertain destructive write requires process restart. Never
    /// mark a timed-out/failed intent clean or restore access to stale data.
    pub fn fail_closed(&self) {
        self.gate.state.fetch_or(CLOSED | FAILED, Ordering::AcqRel);
    }
    /// Reserved for a fully reviewed non-exiting transition. Current native
    /// destructive integration keeps closed through restart instead.
    pub fn reopen(self) -> Result<(), Error> {
        let state = self.gate.state.load(Ordering::Acquire);
        if state & FAILED != 0 || state & COUNT_MASK != 0 {
            return Err(Error::Closed);
        }
        self.gate
            .state
            .compare_exchange(state, state & !CLOSED, Ordering::AcqRel, Ordering::Acquire)
            .map(|_| ())
            .map_err(|_| Error::Contended)
    }
}
impl Drop for Writer {
    fn drop(&mut self) {
        self.gate.writer.store(false, Ordering::Release);
    }
}
#[cfg(test)]
#[path = "mcp_preparation_gate/tests.rs"]
mod tests;
