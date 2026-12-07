//! Request-local retained execution ownership. Native completion must seal and
//! release this only after final TLS flush/error and socket close. Retention and
//! completion run on workers, never inside a UI callback or authority lock.
use std::{
    ffi::c_void,
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc, Mutex,
    },
};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    Sealed,
    Capacity,
    Poisoned,
}
pub struct ResponseLifetime {
    sealed: AtomicBool,
    retained: Mutex<Vec<Box<dyn Send>>>,
}
impl ResponseLifetime {
    pub fn new() -> Arc<Self> {
        Arc::new(Self {
            sealed: AtomicBool::new(false),
            retained: Mutex::new(Vec::new()),
        })
    }
    /// Only nonpanicking execution guards belong here. A failure consumes/drops
    /// this guard and must prevent publishing its protected result.
    pub fn retain(&self, execution: impl Send + 'static) -> Result<(), Error> {
        let mut retained = self.retained.lock().map_err(|_| Error::Poisoned)?;
        if self.sealed.load(Ordering::Acquire) {
            return Err(Error::Sealed);
        }
        if retained.len() >= 8 {
            return Err(Error::Capacity);
        }
        retained.push(Box::new(execution));
        Ok(())
    }
    pub fn is_sealed(&self) -> bool {
        self.sealed.load(Ordering::Acquire)
    }
    /// Worker-only native completion; no router/UI/storage lock may be held.
    pub fn seal_and_release(&self) {
        self.sealed.store(true, Ordering::Release);
        self.retained
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .clear();
    }
    /// Transfer one Arc into an opaque completion owner. The native attach API
    /// consumes it only on success; on rejection the caller invokes release.
    pub fn into_native_context(self: Arc<Self>) -> *mut c_void {
        Box::into_raw(Box::new(self)).cast()
    }
}
/// # Safety
/// `context` must be one live pointer returned by into_native_context, invoked
/// exactly once after accepted native completion or rejected attachment. Native
/// must never race this with a second release or use it after release.
pub unsafe extern "C" fn release_native_context(context: *mut c_void) {
    if context.is_null() {
        return;
    }
    let owner = unsafe { Box::from_raw(context.cast::<Arc<ResponseLifetime>>()) };
    // Retained execution guards are required not to panic. This additionally
    // prevents an unwinding build from crossing the C ABI if that contract fails.
    let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| owner.seal_and_release()));
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicUsize;
    struct Guard(Arc<AtomicUsize>);
    impl Drop for Guard {
        fn drop(&mut self) {
            self.0.fetch_add(1, Ordering::AcqRel);
        }
    }
    #[test]
    fn retained_guards_outlive_response_builder_until_native_completion() {
        let count = Arc::new(AtomicUsize::new(0));
        let lifetime = ResponseLifetime::new();
        lifetime.retain(Guard(count.clone())).unwrap();
        let native = lifetime.clone().into_native_context();
        drop(lifetime);
        assert_eq!(count.load(Ordering::Acquire), 0);
        unsafe {
            release_native_context(native);
        }
        assert_eq!(count.load(Ordering::Acquire), 1);
    }
    #[test]
    fn completion_seals_even_if_another_context_reference_survives() {
        let count = Arc::new(AtomicUsize::new(0));
        let lifetime = ResponseLifetime::new();
        lifetime.retain(Guard(count.clone())).unwrap();
        unsafe {
            release_native_context(lifetime.clone().into_native_context());
        }
        assert!(lifetime.is_sealed());
        assert_eq!(lifetime.retain(Guard(count.clone())), Err(Error::Sealed));
        assert_eq!(count.load(Ordering::Acquire), 2);
        lifetime.seal_and_release();
        assert_eq!(count.load(Ordering::Acquire), 2);
    }
    #[test]
    fn bounded_retention_and_rejected_native_attachment_release_all_guards() {
        let count = Arc::new(AtomicUsize::new(0));
        let lifetime = ResponseLifetime::new();
        for _ in 0..8 {
            lifetime.retain(Guard(count.clone())).unwrap();
        }
        assert_eq!(lifetime.retain(Guard(count.clone())), Err(Error::Capacity));
        assert_eq!(count.load(Ordering::Acquire), 1);
        // Same ownership rule when attach rejects: caller releases the context.
        unsafe {
            release_native_context(lifetime.clone().into_native_context());
        }
        assert_eq!(count.load(Ordering::Acquire), 9);
    }
    #[test]
    fn concurrent_completion_and_retention_never_leave_a_guard_after_seal() {
        for _ in 0..32 {
            let count = Arc::new(AtomicUsize::new(0));
            let lifetime = ResponseLifetime::new();
            let barrier = Arc::new(std::sync::Barrier::new(2));
            let actor = lifetime.clone();
            let release = barrier.clone();
            let retired = count.clone();
            let worker = std::thread::spawn(move || {
                release.wait();
                actor.retain(Guard(retired))
            });
            barrier.wait();
            lifetime.seal_and_release();
            assert!(matches!(
                worker.join().unwrap(),
                Ok(()) | Err(Error::Sealed)
            ));
            assert_eq!(count.load(Ordering::Acquire), 1);
            assert!(lifetime.is_sealed());
        }
    }
}
