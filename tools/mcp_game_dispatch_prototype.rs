//! Isolated game-thread admission prototype; no listener, FFI, or world access.
//! Convert an admitted Work into upstream control::Request only inside drain().
use std::sync::{Arc, Mutex, mpsc};
use std::time::Instant;

struct State { enabled: bool, generation: u64 }
pub struct Admission { state: Arc<Mutex<State>>, sender: mpsc::SyncSender<Work> }
pub struct GameInbox { state: Arc<Mutex<State>>, receiver: mpsc::Receiver<Work> }
pub struct Work { pub line: String, pub reply: mpsc::Sender<String>, generation: u64, deadline: Instant }
#[derive(Debug, PartialEq)]
pub enum Rejected { Disabled, Invalid, Busy, Closed }

pub fn channel(capacity: usize) -> (Admission, GameInbox) {
    assert!(capacity > 0);
    let state = Arc::new(Mutex::new(State { enabled: false, generation: 0 }));
    let (sender, receiver) = mpsc::sync_channel(capacity);
    (Admission { state: state.clone(), sender }, GameInbox { state, receiver })
}
impl Admission {
    /// A generation change invalidates queued work even after re-enabling.
    pub fn set_enabled(&self, enabled: bool) {
        let mut state = self.state.lock().unwrap();
        state.generation = state.generation.checked_add(1).expect("generation exhausted");
        state.enabled = enabled;
    }
    pub fn submit(&self, line: String, deadline: Instant) -> Result<mpsc::Receiver<String>, Rejected> {
        if line.is_empty() || line.len() > 65536 || line.contains(['\r', '\n', '\0']) || deadline <= Instant::now() {
            return Err(Rejected::Invalid);
        }
        let state = self.state.lock().unwrap();
        if !state.enabled { return Err(Rejected::Disabled); }
        let (reply, receiver) = mpsc::channel();
        self.sender.try_send(Work { line, reply, generation: state.generation, deadline })
            .map_err(|e| match e { mpsc::TrySendError::Full(_) => Rejected::Busy, mpsc::TrySendError::Disconnected(_) => Rejected::Closed })?;
        Ok(receiver)
    }
}
impl GameInbox {
    /// Call only on the existing window/game thread between frames.
    /// The closure must enqueue/dispatch without blocking; deferred upstream reply
    /// channels remain valid. Active actions need separate upstream cancellation.
    pub fn drain(&self, max_per_frame: usize, mut dispatch: impl FnMut(Work)) {
        for _ in 0..max_per_frame {
            let Ok(work) = self.receiver.try_recv() else { break };
            // Hold the lock through dispatch so revocation and dispatch serialize.
            // dispatch MUST NOT call set_enabled (it would deadlock).
            let state = self.state.lock().unwrap();
            if !state.enabled || work.generation != state.generation || work.deadline <= Instant::now() {
                let _ = work.reply.send("{\"error\":\"control request expired or revoked\"}".into());
                continue;
            }
            dispatch(work);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;
    fn until() -> Instant { Instant::now() + Duration::from_secs(5) }
    #[test] fn disabled_and_injection_fail_closed() {
        let (a, _) = channel(1);
        assert_eq!(a.submit("status".into(), until()).unwrap_err(), Rejected::Disabled);
        a.set_enabled(true);
        for s in ["status\nquit", "status\rquit", "status\0quit", ""] {
            assert_eq!(a.submit(s.into(), until()).unwrap_err(), Rejected::Invalid);
        }
    }
    #[test] fn bounded_admission_and_frame_budget() {
        let (a, game) = channel(2); a.set_enabled(true);
        let _one = a.submit("status".into(), until()).unwrap();
        let _two = a.submit("hello".into(), until()).unwrap();
        assert_eq!(a.submit("quit".into(), until()).unwrap_err(), Rejected::Busy);
        let mut lines = Vec::new(); game.drain(1, |w| lines.push(w.line));
        assert_eq!(lines, ["status"]);
        game.drain(1, |w| lines.push(w.line)); assert_eq!(lines, ["status", "hello"]);
    }
    #[test] fn revoke_then_reenable_does_not_reanimate_work() {
        let (a, game) = channel(1); a.set_enabled(true);
        let reply = a.submit("give diamond 64".into(), until()).unwrap();
        a.set_enabled(false); a.set_enabled(true);
        game.drain(8, |_| panic!("revoked request executed"));
        assert!(reply.recv().unwrap().contains("revoked"));
    }
    #[test] fn deferred_reply_stays_on_original_channel() {
        let (a, game) = channel(1); a.set_enabled(true);
        let reply = a.submit("wait 2".into(), until()).unwrap();
        let mut deferred = None; game.drain(1, |w| deferred = Some(w.reply));
        assert!(matches!(reply.try_recv(), Err(mpsc::TryRecvError::Empty)));
        deferred.unwrap().send("{\"ok\":true}".into()).unwrap();
        assert_eq!(reply.recv().unwrap(), "{\"ok\":true}");
    }
    #[test] fn expired_queued_work_never_dispatches() {
        let (a, game) = channel(1); a.set_enabled(true);
        let _reply = a.submit("quit".into(), until()).unwrap();
        let mut queued = game.receiver.recv().unwrap(); queued.deadline = Instant::now();
        a.sender.try_send(queued).unwrap();
        game.drain(1, |_| panic!("expired work executed"));
    }
}
