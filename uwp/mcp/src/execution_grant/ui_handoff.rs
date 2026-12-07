//! Single UI producer / single worker consumer for a synchronous snapshot's
//! compound execution guard. Native must own the producer until its last posted
//! closure is destroyed, call start/finish at most once on the registered UI
//! thread, and never publish Done before finish. No UI lock or channel wait.
use super::{session_fence, Admission, Authorization, Execution};
use std::{
    cell::{Cell, UnsafeCell},
    marker::PhantomData,
    sync::{
        atomic::{AtomicU8, Ordering},
        Arc,
    },
    thread::{self, ThreadId},
};

pub struct Completed<T> {
    access: Execution<T>,
    session: session_fence::Execution,
}
impl<T: Authorization> Completed<T> {
    pub fn is_cancelled(&self) -> bool {
        self.session.is_cancelled() || self.access.is_cancelled()
    }
}
struct Slot<T> {
    // Publishing owns the value on UI. Ready transfers ownership to receiver.
    // Abandoning Publishing never reads value: the publisher must release it.
    state: AtomicU8,
    value: UnsafeCell<Option<Completed<T>>>,
}
const EMPTY: u8 = 0;
const PUBLISHING: u8 = 1;
const READY: u8 = 2;
const TAKEN: u8 = 3;
const ABANDONED: u8 = 4;
// Both endpoints require mutable access for their only value operations. A
// receiver drop claims Ready before reading, or marks publication abandoned
// without touching the producer-owned value. Neither path races its write.
// The final Arc drop has exclusive ownership and releases any unconsumed value.
unsafe impl<T: Send + Sync> Sync for Slot<T> {}
unsafe impl<T: Send + Sync> Send for Slot<T> {}
pub struct Handoff<T> {
    admission: Option<Admission<T>>,
    ticket: Option<session_fence::Ticket>,
    running: Option<Completed<T>>,
    started_on: Option<ThreadId>,
    slot: Arc<Slot<T>>,
    _not_sync: PhantomData<Cell<()>>,
}
pub struct Receiver<T> {
    slot: Arc<Slot<T>>,
    _not_sync: PhantomData<Cell<()>>,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    Cancelled,
    AlreadyStarted,
    Admission,
    WrongThread,
    NotRunning,
}
pub fn new<T: Authorization>(
    admission: Admission<T>,
    ticket: session_fence::Ticket,
) -> (Handoff<T>, Receiver<T>) {
    let slot = Arc::new(Slot {
        state: AtomicU8::new(EMPTY),
        value: UnsafeCell::new(None),
    });
    (
        Handoff {
            admission: Some(admission),
            ticket: Some(ticket),
            running: None,
            started_on: None,
            slot: slot.clone(),
            _not_sync: PhantomData,
        },
        Receiver {
            slot,
            _not_sync: PhantomData,
        },
    )
}
impl<T: Authorization> Handoff<T> {
    /// Native must not read protected UI state unless this succeeds. Expiration
    /// is sampled at admission; revocations must mark the grant/session first.
    pub fn start_on_ui(&mut self) -> Result<(), Error> {
        if self.slot.state.load(Ordering::Acquire) == ABANDONED {
            return Err(Error::Cancelled);
        }
        let ticket = self.ticket.take().ok_or(Error::AlreadyStarted)?;
        let admission = self.admission.take().ok_or(Error::AlreadyStarted)?;
        let session = ticket.try_start_on_ui().map_err(|_| Error::Admission)?;
        let access = admission.try_start_on_ui().map_err(|_| Error::Admission)?;
        let completed = Completed { access, session };
        if self.slot.state.load(Ordering::Acquire) == ABANDONED || completed.is_cancelled() {
            return Err(Error::Cancelled);
        }
        self.started_on = Some(thread::current().id());
        self.running = Some(completed);
        Ok(())
    }
    /// Called after the synchronous read, including exceptions, BEFORE native
    /// publishes Done. The guard moves to the worker without releasing either
    /// running count. An abandoned worker releases it here after the actual UI
    /// effect finishes, even if native retains this producer forever.
    pub fn finish_on_ui(&mut self) -> Result<(), Error> {
        self.finish_recording(|| {})
    }
    fn finish_recording(&mut self, publishing: impl FnOnce()) -> Result<(), Error> {
        if self.started_on != Some(thread::current().id()) {
            return Err(Error::WrongThread);
        }
        let completed = self.running.take().ok_or(Error::NotRunning)?;
        if self
            .slot
            .state
            .compare_exchange(EMPTY, PUBLISHING, Ordering::AcqRel, Ordering::Acquire)
            .is_err()
        {
            // Only abandonment can precede this first, unique publication.
            drop(completed);
            return Ok(());
        }
        publishing();
        // SAFETY: this non-Sync producer exclusively owns the only write; its
        // running Option makes publication single-shot. Receiver may read only
        // after winning ownership of Ready, never while Publishing.
        unsafe {
            *self.slot.value.get() = Some(completed);
        }
        if self
            .slot
            .state
            .compare_exchange(PUBLISHING, READY, Ordering::AcqRel, Ordering::Acquire)
            .is_err()
        {
            // Receiver abandoned Publishing; UI still exclusively owns value.
            drop(unsafe { (*self.slot.value.get()).take() });
        }
        Ok(())
    }
}
impl<T> Receiver<T> {
    /// Worker-only use by contract. No blocking, allocation or authority lock.
    pub fn try_take(&mut self) -> Option<Completed<T>> {
        if self
            .slot
            .state
            .compare_exchange(READY, TAKEN, Ordering::Acquire, Ordering::Relaxed)
            .is_err()
        {
            return None;
        }
        // SAFETY: unique receiver, successful Acquire observes producer write,
        // Taken prevents a second read and producer never writes again.
        unsafe { (*self.slot.value.get()).take() }
    }
}
impl<T> Drop for Receiver<T> {
    fn drop(&mut self) {
        let mut state = self.slot.state.load(Ordering::Acquire);
        loop {
            let next = match state {
                EMPTY | PUBLISHING => ABANDONED,
                READY => TAKEN,
                _ => return,
            };
            match self
                .slot
                .state
                .compare_exchange(state, next, Ordering::AcqRel, Ordering::Acquire)
            {
                Ok(_) => {
                    if state == READY {
                        // Successful claim acquires the producer's complete
                        // value. UI has transferred ownership and won't read it.
                        drop(unsafe { (*self.slot.value.get()).take() });
                    }
                    return;
                }
                Err(found) => state = found,
            }
        }
    }
}

#[cfg(test)]
mod tests;
