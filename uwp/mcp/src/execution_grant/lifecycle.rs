//! Optional worker-side grant ownership. Never call registry/session methods
//! while holding a UI completion lock or from the UI execution callback.
//! Global close and publication serialize on one mutex; UI admission still uses
//! only the grant's atomic state. Drain batches clone, never remove, entries.
use super::{Authorization, CreateError, DrainError, Grant, Revocation};
use std::sync::{
    atomic::{AtomicUsize, Ordering},
    Arc, Mutex, MutexGuard, Weak,
};
use std::thread::{self, ThreadId};
use std::time::{Duration, Instant};

const MAX_GRANTS: usize = 128;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    InvalidCapacity,
    Closed,
    Capacity,
    Busy,
    Exhausted,
    Poisoned,
    InvalidOwner,
    Expired,
}

struct Entry<T: Authorization> {
    generation: u64,
    grant: Grant<T>,
}
struct State<T: Authorization> {
    closed: bool,
    generation: u64,
    entries: Vec<Entry<T>>,
    writers: Arc<AtomicUsize>,
}
impl<T: Authorization> State<T> {
    fn mark_all(&mut self) {
        self.closed = true;
        for entry in &self.entries {
            entry.grant.mark_revoked();
        }
    }
    fn reap(&mut self) {
        self.entries.retain(|entry| !entry.grant.is_retired());
    }
}
impl<T: Authorization> Drop for State<T> {
    fn drop(&mut self) {
        self.mark_all();
    }
}
struct Inner<T: Authorization> {
    state: Mutex<State<T>>,
    ui: ThreadId,
    maximum: usize,
    per_grant: usize,
}
impl<T: Authorization> Inner<T> {
    fn lock(&self) -> Result<MutexGuard<'_, State<T>>, Error> {
        match self.state.lock() {
            Ok(state) => Ok(state),
            Err(poisoned) => {
                poisoned.into_inner().mark_all();
                Err(Error::Poisoned)
            }
        }
    }
}

pub struct Registry<T: Authorization>(Arc<Inner<T>>);
impl<T: Authorization> Clone for Registry<T> {
    fn clone(&self) -> Self {
        Self(self.0.clone())
    }
}
impl<T: Authorization> Registry<T> {
    /// Starts closed. Capture `ui` on the real UI thread. At most 128 retained
    /// grant instances; capacity is never recovered by dropping a drain batch.
    pub fn new(ui: ThreadId, maximum: usize, per_grant: usize) -> Result<Self, Error> {
        if maximum == 0 || maximum > MAX_GRANTS || per_grant == 0 || per_grant > super::COUNT_MASK {
            return Err(Error::InvalidCapacity);
        }
        Ok(Self(Arc::new(Inner {
            state: Mutex::new(State {
                closed: true,
                generation: 0,
                entries: Vec::new(),
                writers: Arc::new(AtomicUsize::new(0)),
            }),
            ui,
            maximum,
            per_grant,
        })))
    }
    /// Explicitly opens a fresh generation only after all earlier running
    /// effects drain. Cancelled queued tickets may remain but cannot execute.
    pub fn open_generation(&self) -> Result<Session<T>, Error> {
        let mut state = self.0.lock()?;
        if !state.closed
            || state.writers.load(Ordering::Acquire) != 0
            || state
                .entries
                .iter()
                .any(|entry| entry.grant.counts().running != 0)
        {
            return Err(Error::Busy);
        }
        state.reap();
        state.generation = state.generation.checked_add(1).ok_or(Error::Exhausted)?;
        // Old batches retain only their own generation's write counter.
        state.writers = Arc::new(AtomicUsize::new(0));
        state.closed = false;
        Ok(Session {
            registry: self.clone(),
            generation: state.generation,
        })
    }
    /// Phase one only. All publication and global close use the same mutex.
    /// Release application/authority locks before waiting on this batch.
    pub fn close(&self) -> Result<Batch<T>, Error> {
        let mut state = self.0.lock()?;
        state.mark_all();
        Ok(batch(&state, |_| true).with_writers(state.writers.clone(), self.0.ui))
    }
    /// Named-client revoke covers all retained instances, including entries
    /// removed from the OAuth access map and a previous timed-out batch.
    pub fn revoke_client(&self, id: &str) -> Result<Batch<T>, Error> {
        let state = self.0.lock()?;
        for entry in &state.entries {
            if entry.grant.client_id() == id {
                entry.grant.mark_revoked();
            }
        }
        Ok(batch(&state, |entry| entry.grant.client_id() == id))
    }
    /// Exact access-token instance; never revoke another token of the client.
    pub fn revoke_instance(&self, grant: &Grant<T>) -> Result<Batch<T>, Error> {
        let state = self.0.lock()?;
        let selected = batch(&state, |entry| entry.grant.same_instance(grant));
        for grant in &selected.grants {
            grant.mark_revoked();
        }
        Ok(selected)
    }
    /// Snapshot/clone, not take/remove. Dropping or timing out a batch leaves
    /// registry ownership intact so the next retry still finds running work.
    pub fn revoked(&self) -> Result<Batch<T>, Error> {
        let state = self.0.lock()?;
        let result = batch(&state, |entry| entry.grant.is_revoked());
        Ok(if state.closed {
            result.with_writers(state.writers.clone(), self.0.ui)
        } else {
            result
        })
    }
    pub fn reap(&self) -> Result<usize, Error> {
        let mut state = self.0.lock()?;
        state.reap();
        Ok(state.entries.len())
    }
}

pub struct Session<T: Authorization> {
    registry: Registry<T>,
    generation: u64,
}
impl<T: Authorization> Clone for Session<T> {
    fn clone(&self) -> Self {
        Self {
            registry: self.registry.clone(),
            generation: self.generation,
        }
    }
}
impl<T: Authorization> Session<T> {
    pub fn generation(&self) -> u64 {
        self.generation
    }
    pub fn check_open(&self) -> Result<(), Error> {
        let state = self.registry.0.lock()?;
        if state.closed || state.generation != self.generation {
            Err(Error::Closed)
        } else {
            Ok(())
        }
    }
    /// Pins this generation across storage I/O. Close marks immediately but a
    /// new generation cannot open until this admitted write has completed.
    pub(crate) fn begin_write(&self) -> Result<Write, Error> {
        let state = self.registry.0.lock()?;
        if state.closed || state.generation != self.generation {
            return Err(Error::Closed);
        }
        if state.writers.load(Ordering::Acquire) >= MAX_GRANTS {
            return Err(Error::Capacity);
        }
        state.writers.fetch_add(1, Ordering::AcqRel);
        Ok(Write {
            writers: state.writers.clone(),
        })
    }
    pub fn revoke_client(&self, id: &str) -> Result<Batch<T>, Error> {
        self.revoke_matching(|owner| owner.client_id() == id)
    }
    pub fn revoke_instance(&self, grant: &Grant<T>) -> Result<Batch<T>, Error> {
        let state = self.registry.0.lock()?;
        if state.closed || state.generation != self.generation {
            return Err(Error::Closed);
        }
        let selected = batch(&state, |entry| {
            entry.generation == self.generation && entry.grant.same_instance(grant)
        });
        for grant in &selected.grants {
            grant.mark_revoked();
        }
        Ok(selected)
    }
    pub fn revoked(&self) -> Result<Batch<T>, Error> {
        self.snapshot_revoked(|_| true, true)
    }
    pub(crate) fn revoked_matching(&self, select: impl Fn(&T) -> bool) -> Result<Batch<T>, Error> {
        self.snapshot_revoked(select, false)
    }
    fn snapshot_revoked(
        &self,
        select: impl Fn(&T) -> bool,
        include_writes: bool,
    ) -> Result<Batch<T>, Error> {
        let state = self.registry.0.lock()?;
        let result = batch(&state, |entry| {
            entry.generation == self.generation
                && entry.grant.is_revoked()
                && select(&entry.grant.inner.owner)
        });
        Ok(
            if include_writes && state.closed && state.generation == self.generation {
                result.with_writers(state.writers.clone(), self.registry.0.ui)
            } else {
                result
            },
        )
    }
    pub(crate) fn revoke_matching(&self, select: impl Fn(&T) -> bool) -> Result<Batch<T>, Error> {
        let state = self.registry.0.lock()?;
        if state.closed || state.generation != self.generation {
            return Err(Error::Closed);
        }
        let selected = batch(&state, |entry| {
            entry.generation == self.generation && select(&entry.grant.inner.owner)
        });
        for grant in &selected.grants {
            grant.mark_revoked();
        }
        Ok(selected)
    }
    /// Reserve/register BEFORE durable token commit. Dropping an unpublished
    /// reservation marks it revoked; no Principal may escape through failure.
    pub fn reserve(&self, owner: T, expires: Instant) -> Result<Reservation<T>, Error> {
        let mut state = self.registry.0.lock()?;
        if state.closed || state.generation != self.generation {
            return Err(Error::Closed);
        }
        state.reap();
        if state.entries.len() >= self.registry.0.maximum {
            return Err(Error::Capacity);
        }
        let grant = Grant::new(
            owner,
            expires,
            self.registry.0.ui,
            self.registry.0.per_grant,
        )
        .map_err(|error| match error {
            CreateError::InvalidClient => Error::InvalidOwner,
            CreateError::InvalidCapacity => Error::InvalidCapacity,
            CreateError::Expired => Error::Expired,
        })?;
        state.entries.push(Entry {
            generation: self.generation,
            grant: grant.clone(),
        });
        Ok(Reservation {
            inner: Arc::downgrade(&self.registry.0),
            generation: self.generation,
            grant: Some(grant),
        })
    }
    /// An old authority cannot close a newly opened generation. It still marks
    /// every grant it owned and returns clones for its own drain retry.
    pub fn close(&self) -> Result<Batch<T>, Error> {
        let mut state = self.registry.0.lock()?;
        if state.generation == self.generation {
            state.closed = true;
        }
        for entry in &state.entries {
            if entry.generation == self.generation {
                entry.grant.mark_revoked();
            }
        }
        let result = batch(&state, |entry| entry.generation == self.generation);
        Ok(if state.generation == self.generation {
            result.with_writers(state.writers.clone(), self.registry.0.ui)
        } else {
            result
        })
    }
}

pub(crate) struct Write {
    writers: Arc<AtomicUsize>,
}
impl Drop for Write {
    fn drop(&mut self) {
        self.writers.fetch_sub(1, Ordering::AcqRel);
    }
}

pub struct Reservation<T: Authorization> {
    inner: Weak<Inner<T>>,
    generation: u64,
    grant: Option<Grant<T>>,
}
impl<T: Authorization> Reservation<T> {
    /// Publication is fenced with close on the registry mutex. Closing and
    /// reopening while storage is committing makes this reservation stale.
    pub fn publish(mut self) -> Result<Grant<T>, Error> {
        let inner = self.inner.upgrade().ok_or(Error::Closed)?;
        let state = inner.lock()?;
        if state.closed
            || state.generation != self.generation
            || self.grant.as_ref().is_none_or(|grant| grant.is_revoked())
        {
            return Err(Error::Closed);
        }
        Ok(self.grant.take().unwrap())
    }
}
impl<T: Authorization> Drop for Reservation<T> {
    fn drop(&mut self) {
        if let Some(grant) = &self.grant {
            grant.mark_revoked();
        }
    }
}

pub struct Batch<T: Authorization> {
    grants: Vec<Grant<T>>,
    writers: Option<(Arc<AtomicUsize>, ThreadId)>,
}
impl<T: Authorization> Clone for Batch<T> {
    fn clone(&self) -> Self {
        Self {
            grants: self.grants.clone(),
            writers: self.writers.clone(),
        }
    }
}
fn batch<T: Authorization>(state: &State<T>, select: impl Fn(&Entry<T>) -> bool) -> Batch<T> {
    Batch {
        grants: state
            .entries
            .iter()
            .filter(|entry| select(entry))
            .map(|entry| entry.grant.clone())
            .collect(),
        writers: None,
    }
}
impl<T: Authorization> Batch<T> {
    pub(crate) fn newly_revoked(grants: Vec<Grant<T>>) -> Self {
        Self {
            grants: grants
                .into_iter()
                .filter(|grant| grant.is_revoked())
                .collect(),
            writers: None,
        }
    }
    fn with_writers(mut self, writers: Arc<AtomicUsize>, ui: ThreadId) -> Self {
        self.writers = Some((writers, ui));
        self
    }
    pub fn len(&self) -> usize {
        self.grants.len()
    }
    pub fn is_empty(&self) -> bool {
        self.grants.is_empty() && self.pending_writes() == 0
    }
    pub fn pending_writes(&self) -> usize {
        self.writers
            .as_ref()
            .map_or(0, |(writers, _)| writers.load(Ordering::Acquire))
    }
    /// Phase two: no registry/application locks are acquired. Uses one absolute
    /// deadline across all grants. Retained cancelled tickets never block drain.
    pub fn wait_drained(&self, deadline: Instant) -> Result<(), DrainError> {
        if let Some((writers, ui)) = &self.writers {
            if thread::current().id() == *ui {
                return Err(DrainError::UiThread);
            }
            loop {
                let count = writers.load(Ordering::Acquire);
                if count == 0 {
                    break;
                }
                let remaining = deadline.saturating_duration_since(Instant::now());
                if remaining.is_zero() {
                    return Err(DrainError::PersistenceTimedOut { writers: count });
                }
                thread::sleep(remaining.min(Duration::from_millis(2)));
            }
        }
        for grant in &self.grants {
            let revocation: Revocation<T> = grant.mark_revoked();
            revocation.wait_drained(deadline)?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests;
