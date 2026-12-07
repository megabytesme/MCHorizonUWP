//! Unintegrated OAuth transaction prototype. A single authoritative protected
//! record replaces the separate policy/database/process-lifetime dirty flag.
//! Native durability and migration must be qualified before production use.
use horizon_uwp_mcp::oauth::Persistence;
use serde::{Deserialize, Serialize};
use std::{
    io,
    sync::{Arc, Mutex, MutexGuard},
};
use zeroize::{Zeroize, Zeroizing};

pub const MAX_DATABASE: usize = 64 * 1024;
pub const MAX_RECORD: usize = 320 * 1024;
pub type ProtectedBytes = Zeroizing<Vec<u8>>;

/// One fixed protected record. Implementations must never fall back to plaintext
/// or to an older snapshot on corruption. A successful replace must survive
/// process termination and read back as the complete supplied record. A failed
/// replace may leave either old/new/invalid bytes: reopen reconciles or blocks.
/// A journal has one authority owner; concurrent writers require a separate CAS
/// or exclusive cross-process lease and are not supported by this prototype.
pub trait RecordStore {
    fn read(&self) -> io::Result<Option<Zeroizing<Vec<u8>>>>;
    fn replace(&mut self, plaintext: &[u8]) -> io::Result<()>;
}

#[derive(Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Snapshot {
    pub enabled: bool,
    pub issuer: String,
    /// The exact opaque OAuth database, validated further by OAuth::open.
    pub database: Option<String>,
}
impl Drop for Snapshot {
    fn drop(&mut self) {
        if let Some(database) = self.database.as_mut() {
            database.zeroize();
        }
    }
}
#[derive(Clone, Copy, Debug, Serialize, Deserialize, Eq, PartialEq)]
pub enum Kind {
    Register,
    Token,
    Revoke,
    Policy,
    Reset,
}
#[derive(Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Committed {
    epoch: u64,
    snapshot: Snapshot,
}
#[derive(Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Intent {
    base_epoch: u64,
    next_epoch: u64,
    kind: Kind,
    next: Option<Snapshot>,
}
#[derive(Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Envelope {
    version: u8,
    committed: Committed,
    pending: Option<Intent>,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    Missing,
    Storage,
    Corrupt,
    WrongResource,
    Unresolved,
    Busy,
    Sequence,
    Failed,
}
fn io_error(_: Error) -> io::Error {
    io::Error::new(
        io::ErrorKind::Other,
        "protected authorization transaction unavailable",
    )
}
fn valid_snapshot(snapshot: &Snapshot, issuer: &str) -> Result<(), Error> {
    if snapshot.issuer != issuer {
        return Err(Error::WrongResource);
    }
    if !issuer.starts_with("https://") || issuer.len() > 128 {
        return Err(Error::WrongResource);
    }
    if let Some(database) = &snapshot.database {
        if database.is_empty() || database.len() > MAX_DATABASE {
            return Err(Error::Corrupt);
        }
        // Reject accidental non-JSON or foreign-resource data before recovery.
        // The OAuth engine still validates all private grant/client fields.
        let value: serde_json::Value =
            serde_json::from_str(database).map_err(|_| Error::Corrupt)?;
        if value["version"] != 1 || value["resource"] != format!("{issuer}/mcp") {
            return Err(Error::Corrupt);
        }
    }
    Ok(())
}
fn validate(envelope: &Envelope, issuer: &str) -> Result<(), Error> {
    if envelope.version != 1 || envelope.committed.epoch == 0 {
        return Err(Error::Corrupt);
    }
    valid_snapshot(&envelope.committed.snapshot, issuer)?;
    if let Some(intent) = &envelope.pending {
        if intent.base_epoch != envelope.committed.epoch
            || Some(intent.next_epoch) != intent.base_epoch.checked_add(1)
        {
            return Err(Error::Corrupt);
        }
        if let Some(next) = &intent.next {
            valid_snapshot(next, issuer)?;
        }
    }
    Ok(())
}
fn encode(envelope: &Envelope) -> Result<Zeroizing<Vec<u8>>, Error> {
    let data = Zeroizing::new(serde_json::to_vec(envelope).map_err(|_| Error::Corrupt)?);
    if data.len() > MAX_RECORD {
        return Err(Error::Corrupt);
    }
    Ok(data)
}
fn write_checked<B: RecordStore>(store: &mut B, envelope: &Envelope) -> Result<(), Error> {
    let bytes = encode(envelope)?;
    store.replace(&bytes).map_err(|_| Error::Storage)?;
    let found = store
        .read()
        .map_err(|_| Error::Storage)?
        .ok_or(Error::Storage)?;
    if found.as_slice() != bytes.as_slice() {
        return Err(Error::Storage);
    }
    Ok(())
}
struct Inner<B> {
    store: B,
    envelope: Envelope,
    owner: Option<u64>,
    failed: bool,
}
pub struct Journal<B>(Arc<Mutex<Inner<B>>>);
impl<B> Clone for Journal<B> {
    fn clone(&self) -> Self {
        Self(self.0.clone())
    }
}
impl<B> Journal<B> {
    fn lock(&self) -> MutexGuard<'_, Inner<B>> {
        match self.0.lock() {
            Ok(inner) => inner,
            Err(poisoned) => {
                let mut inner = poisoned.into_inner();
                inner.failed = true;
                inner
            }
        }
    }
}
impl<B: RecordStore> Journal<B> {
    /// Trusted local administration only: deliberately discard all prior trust,
    /// including corrupt/unresolved state. The complete disabled replacement is
    /// staged before finalizing, so interrupted recovery cannot revive old trust.
    /// The host must first quiesce prior authority writes, then invalidate its
    /// previous owner before reopening/acknowledging the completed replacement.
    pub fn reset_authorized(mut store: B, issuer: &str) -> Result<Self, Error> {
        let snapshot = Snapshot {
            enabled: false,
            issuer: issuer.to_owned(),
            database: None,
        };
        valid_snapshot(&snapshot, issuer)?;
        let mut envelope = Envelope {
            version: 1,
            committed: Committed {
                epoch: 1,
                snapshot: snapshot.clone(),
            },
            pending: Some(Intent {
                base_epoch: 1,
                next_epoch: 2,
                kind: Kind::Reset,
                next: Some(snapshot.clone()),
            }),
        };
        write_checked(&mut store, &envelope)?;
        envelope.committed = Committed { epoch: 2, snapshot };
        envelope.pending = None;
        write_checked(&mut store, &envelope)?;
        Ok(Self(Arc::new(Mutex::new(Inner {
            store,
            envelope,
            owner: None,
            failed: false,
        }))))
    }
    /// Explicit, locally authorized creation only. Existing records are never
    /// overwritten by initialization, including malformed/unresolved records.
    pub fn initialize(mut store: B, snapshot: Snapshot) -> Result<Self, Error> {
        valid_snapshot(&snapshot, &snapshot.issuer)?;
        if store.read().map_err(|_| Error::Storage)?.is_some() {
            return Err(Error::Sequence);
        }
        let envelope = Envelope {
            version: 1,
            committed: Committed { epoch: 1, snapshot },
            pending: None,
        };
        write_checked(&mut store, &envelope)?;
        Ok(Self(Arc::new(Mutex::new(Inner {
            store,
            envelope,
            owner: None,
            failed: false,
        }))))
    }
    /// Idle committed state resumes after an unclean process exit. A complete
    /// staged next state rolls forward; an intent without one remains blocked.
    pub fn open(mut store: B, issuer: &str) -> Result<Self, Error> {
        let bytes = store
            .read()
            .map_err(|_| Error::Storage)?
            .ok_or(Error::Missing)?;
        if bytes.is_empty() || bytes.len() > MAX_RECORD {
            return Err(Error::Corrupt);
        }
        let mut envelope: Envelope = serde_json::from_slice(&bytes).map_err(|_| Error::Corrupt)?;
        validate(&envelope, issuer)?;
        if let Some(intent) = envelope.pending.take() {
            let next = intent.next.ok_or(Error::Unresolved)?;
            envelope.committed = Committed {
                epoch: intent.next_epoch,
                snapshot: next,
            };
            write_checked(&mut store, &envelope)?;
        }
        Ok(Self(Arc::new(Mutex::new(Inner {
            store,
            envelope,
            owner: None,
            failed: false,
        }))))
    }
    pub fn snapshot(&self) -> Result<Snapshot, Error> {
        let inner = self.lock();
        if inner.failed {
            return Err(Error::Failed);
        }
        if inner.owner.is_some() || inner.envelope.pending.is_some() {
            return Err(Error::Busy);
        }
        Ok(inner.envelope.committed.snapshot.clone())
    }
    /// Admission gate for the owning host. On Failed it must invalidate its
    /// live OAuth principals before serving more protected requests. Busy is a
    /// short trust transaction and must not be mistaken for completed consent.
    pub fn check_ready(&self) -> Result<(), Error> {
        let inner = self.lock();
        if inner.failed {
            return Err(Error::Failed);
        }
        if inner.owner.is_some() || inner.envelope.pending.is_some() {
            return Err(Error::Busy);
        }
        Ok(())
    }
    pub fn begin(&self, kind: Kind) -> Result<Mutation<B>, Error> {
        let mut inner = self.lock();
        if inner.failed {
            return Err(Error::Failed);
        }
        if inner.owner.is_some() || inner.envelope.pending.is_some() {
            return Err(Error::Busy);
        }
        let epoch = inner
            .envelope
            .committed
            .epoch
            .checked_add(1)
            .ok_or(Error::Sequence)?;
        let mut envelope = inner.envelope.clone();
        envelope.pending = Some(Intent {
            base_epoch: epoch - 1,
            next_epoch: epoch,
            kind,
            next: None,
        });
        if let Err(error) = write_checked(&mut inner.store, &envelope) {
            inner.failed = true;
            return Err(error);
        }
        inner.envelope = envelope;
        inner.owner = Some(epoch);
        Ok(Mutation {
            journal: self.clone(),
            epoch,
            finished: false,
        })
    }
    fn commit(&self, epoch: u64, next: Snapshot) -> Result<(), Error> {
        let mut inner = self.lock();
        if inner.failed {
            return Err(Error::Failed);
        }
        if inner.owner != Some(epoch)
            || inner.envelope.pending.as_ref().map(|p| p.next_epoch) != Some(epoch)
        {
            return Err(Error::Sequence);
        }
        valid_snapshot(&next, &inner.envelope.committed.snapshot.issuer)?;
        let mut staged = inner.envelope.clone();
        staged.pending.as_mut().ok_or(Error::Sequence)?.next = Some(next.clone());
        if let Err(error) = write_checked(&mut inner.store, &staged) {
            inner.failed = true;
            return Err(error);
        }
        inner.envelope = staged;
        let committed = Envelope {
            version: 1,
            committed: Committed {
                epoch,
                snapshot: next,
            },
            pending: None,
        };
        if let Err(error) = write_checked(&mut inner.store, &committed) {
            inner.failed = true;
            return Err(error);
        }
        inner.envelope = committed;
        Ok(())
    }
    pub fn persistence(&self) -> TransactionalPersistence<B> {
        TransactionalPersistence {
            journal: self.clone(),
        }
    }
}

pub struct Mutation<B> {
    journal: Journal<B>,
    epoch: u64,
    finished: bool,
}
impl<B: RecordStore> Mutation<B> {
    /// An OAuth call can return InvalidGrant after successfully persisting
    /// replay-family revocation. Finish that committed transaction normally;
    /// never confuse a protocol error with an unchanged authorization state.
    pub fn is_committed(&self) -> Result<bool, Error> {
        let inner = self.journal.lock();
        if inner.failed {
            return Err(Error::Failed);
        }
        if inner.owner != Some(self.epoch) {
            return Err(Error::Sequence);
        }
        Ok(inner.envelope.pending.is_none() && inner.envelope.committed.epoch == self.epoch)
    }
    pub fn current(&self) -> Result<Snapshot, Error> {
        let inner = self.journal.lock();
        if inner.failed || inner.owner != Some(self.epoch) {
            return Err(Error::Failed);
        }
        Ok(inner.envelope.committed.snapshot.clone())
    }
    pub fn commit_snapshot(&self, snapshot: Snapshot) -> Result<(), Error> {
        self.journal.commit(self.epoch, snapshot)
    }
    /// Explicitly certify that validation made no persistent state change.
    /// Do not use this after a failed/ambiguous save; the poisoned journal rejects it.
    pub fn finish_without_change(self) -> Result<(), Error> {
        self.commit_snapshot(self.current()?)?;
        self.finish()
    }
    pub fn finish(mut self) -> Result<(), Error> {
        {
            let mut inner = self.journal.lock();
            if inner.failed {
                return Err(Error::Failed);
            }
            if inner.owner != Some(self.epoch)
                || inner.envelope.pending.is_some()
                || inner.envelope.committed.epoch != self.epoch
            {
                return Err(Error::Sequence);
            }
            inner.owner = None;
        }
        self.finished = true;
        Ok(())
    }
}
impl<B> Drop for Mutation<B> {
    fn drop(&mut self) {
        if !self.finished {
            let mut inner = self.journal.lock();
            inner.failed = true;
            inner.owner = None;
            // Preserve durable intent/staged/committed bytes exactly. Restart
            // resolves from the record, never from potentially partial memory.
        }
    }
}
pub struct TransactionalPersistence<B> {
    journal: Journal<B>,
}
impl<B: RecordStore> Persistence for TransactionalPersistence<B> {
    fn load(&self) -> io::Result<Option<Zeroizing<Vec<u8>>>> {
        self.journal.snapshot().map_err(io_error).map(|snapshot| {
            snapshot
                .database
                .as_ref()
                .map(|data| Zeroizing::new(data.as_bytes().to_vec()))
        })
    }
    fn save(&mut self, data: &[u8]) -> io::Result<()> {
        let result = (|| {
            if data.is_empty() || data.len() > MAX_DATABASE {
                return Err(io_error(Error::Corrupt));
            }
            let database = std::str::from_utf8(data).map_err(|_| io_error(Error::Corrupt))?;
            let (epoch, mut next) = {
                let inner = self.journal.lock();
                if inner.failed {
                    return Err(io_error(Error::Failed));
                }
                (
                    inner.owner.ok_or_else(|| io_error(Error::Sequence))?,
                    inner.envelope.committed.snapshot.clone(),
                )
            };
            if let Some(previous) = next.database.as_mut() {
                previous.zeroize();
            }
            next.database = Some(database.to_owned());
            self.journal.commit(epoch, next).map_err(io_error)
        })();
        if result.is_err() {
            self.journal.lock().failed = true;
        }
        result
    }
}

#[cfg(target_vendor = "uwp")]
pub mod native;

#[cfg(test)]
mod tests;
