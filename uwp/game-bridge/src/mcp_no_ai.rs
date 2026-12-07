//! Worker-only authoritative settings-directory binding. No UI caller may read
//! settings here. Only a missing extras file means the canonical default off;
//! inaccessible, oversized, invalid UTF-8 or ambiguous NoAI lines fail closed.
use std::{
    fs::{File, OpenOptions},
    io::{self, Read},
    path::{Path, PathBuf},
    sync::{
        OnceLock,
        atomic::{AtomicBool, Ordering},
    },
};
const MAX_SETTINGS: u64 = 256 * 1024;

/// A sample belongs to one active game, never to a later game/launcher session.
/// An unknown sample leaves the independently validated settings file as the
/// authority, preserving diagnostics while graphics startup has no frame poll.
/// Exhaustion denies AI permanently; any active span blocks destructive work.
pub struct GameSample(std::sync::atomic::AtomicUsize);
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct GameToken(usize);
/// Prototype reservation: all actual startup/continuation consumers MUST honor
/// failed begin before touching game/account state. Not connected to native
/// destructive actions until that early consumer gate is independently reviewed.
pub struct DestructiveLease<'a> {
    sample: &'a GameSample,
    before: usize,
}
impl Drop for DestructiveLease<'_> {
    fn drop(&mut self) {
        let _ = self.sample.0.compare_exchange(
            self.before | GameSample::RESERVED,
            self.before,
            Ordering::AcqRel,
            Ordering::Acquire,
        );
    }
}
impl GameSample {
    const FAILED: usize = 1 << (usize::BITS - 1);
    const RESERVED: usize = 1 << (usize::BITS - 2);
    pub const fn new() -> Self {
        Self(std::sync::atomic::AtomicUsize::new(0))
    }
    pub fn begin(&self) -> Option<GameToken> {
        let mut state = self.0.load(Ordering::Acquire);
        for _ in 0..8 {
            if state & Self::RESERVED != 0 {
                return None;
            }
            if state & Self::FAILED != 0 || state & 3 != 0 || state > Self::RESERVED - 8 {
                self.fail();
                return None;
            }
            let next = (state & !3) + 4 + 1;
            match self
                .0
                .compare_exchange(state, next, Ordering::AcqRel, Ordering::Acquire)
            {
                Ok(_) => return Some(GameToken(next & !3)),
                Err(found) => state = found,
            }
        }
        self.fail();
        None
    }
    /// Some(changed) only for the exact current active generation. A stale game
    /// callback must not mutate the next game's policy or close its authority.
    pub fn record(&self, token: GameToken, on: bool) -> Option<bool> {
        let mut state = self.0.load(Ordering::Acquire);
        for _ in 0..8 {
            if state & Self::FAILED != 0 || state & !3 != token.0 || state & 3 == 0 {
                return None;
            }
            let next = token.0 + if on { 3 } else { 2 };
            match self
                .0
                .compare_exchange(state, next, Ordering::AcqRel, Ordering::Acquire)
            {
                Ok(_) => return Some(state != next),
                Err(found) => state = found,
            }
        }
        self.fail();
        None
    }
    pub fn end(&self, token: GameToken) -> bool {
        let mut state = self.0.load(Ordering::Acquire);
        for _ in 0..8 {
            if state & Self::FAILED != 0 || state & !3 != token.0 || state & 3 == 0 {
                return false;
            }
            match self
                .0
                .compare_exchange(state, token.0, Ordering::AcqRel, Ordering::Acquire)
            {
                Ok(_) => return true,
                Err(found) => state = found,
            }
        }
        self.fail();
        false
    }
    pub fn denies_ai(&self) -> bool {
        let state = self.0.load(Ordering::Acquire);
        state & (Self::FAILED | Self::RESERVED) != 0 || state & 3 == 3
    }
    pub fn is_inactive(&self) -> bool {
        let state = self.0.load(Ordering::Acquire);
        state & (Self::FAILED | Self::RESERVED) == 0 && state & 3 == 0
    }
    pub fn try_destructive(&self) -> Option<DestructiveLease<'_>> {
        let state = self.0.load(Ordering::Acquire);
        if state & (Self::FAILED | Self::RESERVED | 3) != 0 {
            return None;
        }
        self.0
            .compare_exchange(
                state,
                state | Self::RESERVED,
                Ordering::AcqRel,
                Ordering::Acquire,
            )
            .ok()?;
        Some(DestructiveLease {
            sample: self,
            before: state,
        })
    }
    fn fail(&self) {
        self.0.fetch_or(Self::FAILED, Ordering::AcqRel);
    }
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    InvalidRoot,
    Mismatch,
    Io,
    Malformed,
    TooLarge,
}
pub struct Policy {
    root: OnceLock<PathBuf>,
    mismatch: AtomicBool,
}
impl Policy {
    pub const fn new() -> Self {
        Self {
            root: OnceLock::new(),
            mismatch: AtomicBool::new(false),
        }
    }
    pub fn prepare(&self, root: &Path, parse: impl FnOnce(&str) -> bool) -> Result<bool, Error> {
        if !root.is_absolute() {
            return Err(Error::InvalidRoot);
        }
        let _ = self.root.set(root.to_path_buf());
        if self.root.get().is_none_or(|saved| saved != root) {
            self.mismatch.store(true, Ordering::Release);
        }
        if self.mismatch.load(Ordering::Acquire) {
            return Err(Error::Mismatch);
        }
        // A missing extras file has a defined game default, but a missing or
        // inaccessible settings directory is not evidence of that default.
        if !std::fs::metadata(root).map_err(|_| Error::Io)?.is_dir() {
            return Err(Error::InvalidRoot);
        }
        let file = match open(root.join("horizon-extras.txt")) {
            Ok(file) => file,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(false),
            Err(_) => return Err(Error::Io),
        };
        let metadata = file.metadata().map_err(|_| Error::Io)?;
        if !metadata.is_file() {
            return Err(Error::Malformed);
        }
        if metadata.len() > MAX_SETTINGS {
            return Err(Error::TooLarge);
        }
        let mut bytes = Vec::new();
        file.take(MAX_SETTINGS + 1)
            .read_to_end(&mut bytes)
            .map_err(|_| Error::Io)?;
        if bytes.len() as u64 > MAX_SETTINGS {
            return Err(Error::TooLarge);
        }
        let text = std::str::from_utf8(&bytes).map_err(|_| Error::Malformed)?;
        if text.starts_with('\u{feff}') {
            return Err(Error::Malformed);
        }
        let mut declared = None;
        for line in text.lines() {
            let Some((key, value)) = line.split_once(':') else {
                if line.trim() == "noAi" {
                    return Err(Error::Malformed);
                }
                continue;
            };
            if key.trim() != "noAi" {
                continue;
            }
            if declared.is_some() {
                return Err(Error::Malformed);
            }
            declared = Some(match value.trim() {
                "true" => true,
                "false" => false,
                _ => return Err(Error::Malformed),
            });
        }
        let parsed = parse(text);
        if parsed != declared.unwrap_or(false) {
            return Err(Error::Malformed);
        }
        Ok(parsed)
    }
}
fn open(path: PathBuf) -> io::Result<File> {
    let mut options = OpenOptions::new();
    options.read(true);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        // Deny concurrent truncating writers while this bounded read is open.
        // A writer already holding the file makes this read fail closed.
        options.share_mode(1); // FILE_SHARE_READ
    }
    options.open(path)
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn game_samples_expire_with_their_generation_and_stale_callbacks_cannot_change_a_new_game() {
        let sample = GameSample::new();
        assert!(!sample.denies_ai());
        let first = sample.begin().unwrap();
        assert!(
            !sample.denies_ai(),
            "unknown game sample must not hide diagnostics after settings worker validated off"
        );
        assert!(!sample.is_inactive());
        assert_eq!(sample.record(first, true), Some(true));
        assert!(sample.denies_ai());
        assert!(sample.end(first));
        assert!(sample.is_inactive());
        assert!(
            !sample.denies_ai(),
            "old on must not block launcher settings after game ends"
        );
        assert_eq!(sample.record(first, true), None);
        let second = sample.begin().unwrap();
        assert!(!sample.denies_ai());
        assert_eq!(sample.record(second, false), Some(true));
        assert!(!sample.denies_ai());
        assert!(
            !sample.is_inactive(),
            "off sample is not proof that game execution stopped"
        );
        assert!(!sample.end(first));
        assert_eq!(sample.record(first, true), None);
        assert!(!sample.denies_ai());
        assert_eq!(sample.record(second, true), Some(true));
        assert!(sample.denies_ai());
        assert!(sample.end(second));
        assert!(!sample.denies_ai());
    }
    #[test]
    fn overlapping_or_exhausted_game_lifetimes_fail_permanently_closed() {
        let sample = GameSample::new();
        let first = sample.begin().unwrap();
        assert!(sample.begin().is_none());
        assert!(!sample.end(first));
        assert!(sample.denies_ai());
        let exhausted = GameSample(std::sync::atomic::AtomicUsize::new(
            GameSample::RESERVED - 4,
        ));
        assert!(exhausted.begin().is_none());
        assert!(exhausted.denies_ai());
    }
    #[test]
    fn exclusive_destructive_reservation_and_local_play_have_one_atomic_winner() {
        let sample = GameSample::new();
        std::thread::scope(|scope| {
            let lease = sample.try_destructive().unwrap();
            let play = scope.spawn(|| sample.begin());
            assert!(
                play.join().unwrap().is_none(),
                "a Play racing already-admitted destruction must abort before any I/O"
            );
            assert!(!sample.is_inactive());
            assert!(sample.try_destructive().is_none());
            assert!(sample.denies_ai());
            drop(lease);
        });
        let game = sample.begin().unwrap();
        std::thread::scope(|scope| {
            assert!(
                scope
                    .spawn(|| sample.try_destructive().is_some())
                    .join()
                    .unwrap()
                    == false,
                "destruction cannot pass an admitted game"
            )
        });
        assert!(sample.end(game));
        let lease = sample.try_destructive().unwrap();
        assert_eq!(sample.record(game, true), None);
        assert!(!sample.end(game));
        drop(lease);
        assert!(sample.begin().is_some());
    }
    struct Directory(PathBuf);
    impl Directory {
        fn new() -> Self {
            static NEXT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
            let root = std::env::temp_dir().join(format!(
                "mcp-noai-policy-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            std::fs::create_dir_all(&root).unwrap();
            Self(root)
        }
    }
    impl Drop for Directory {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }
    #[test]
    fn exact_game_directory_binding_rejects_different_home_permanently() {
        let first = Directory::new();
        let second = Directory::new();
        let policy = Policy::new();
        assert_eq!(policy.prepare(&first.0, |_| false), Ok(false));
        assert_eq!(policy.prepare(&first.0, |_| false), Ok(false));
        assert_eq!(policy.prepare(&second.0, |_| false), Err(Error::Mismatch));
        assert_eq!(policy.prepare(&first.0, |_| false), Err(Error::Mismatch));
        assert_eq!(
            Policy::new().prepare(Path::new("relative"), |_| false),
            Err(Error::InvalidRoot)
        );
    }
    #[test]
    fn noai_true_false_and_absent_use_validated_canonical_parser_result() {
        let dir = Directory::new();
        let file = dir.0.join("horizon-extras.txt");
        let policy = Policy::new();
        assert_eq!(
            policy.prepare(&dir.0, |_| panic!("missing file must not parse")),
            Ok(false)
        );
        std::fs::write(&file, "other:value\nnoAi: true\n").unwrap();
        assert_eq!(
            policy.prepare(&dir.0, |text| {
                assert!(text.contains("noAi: true"));
                true
            }),
            Ok(true)
        );
        std::fs::write(&file, "noAi:false\n").unwrap();
        assert_eq!(policy.prepare(&dir.0, |_| false), Ok(false));
        assert_eq!(policy.prepare(&dir.0, |_| true), Err(Error::Malformed));
    }
    #[test]
    fn malformed_utf8_ambiguous_values_and_nonfiles_never_default_off() {
        let dir = Directory::new();
        let file = dir.0.join("horizon-extras.txt");
        let policy = Policy::new();
        for text in [
            "noAi:tru",
            "noAi",
            "noAi:false\nnoAi:true",
            "\u{feff}noAi:true",
        ] {
            std::fs::write(&file, text).unwrap();
            assert_eq!(policy.prepare(&dir.0, |_| false), Err(Error::Malformed));
        }
        std::fs::write(&file, [0xff, 0xfe]).unwrap();
        assert_eq!(policy.prepare(&dir.0, |_| false), Err(Error::Malformed));
        std::fs::write(&file, vec![b' '; MAX_SETTINGS as usize + 1]).unwrap();
        assert_eq!(policy.prepare(&dir.0, |_| false), Err(Error::TooLarge));
        std::fs::remove_file(&file).unwrap();
        std::fs::create_dir(&file).unwrap();
        assert!(policy.prepare(&dir.0, |_| false).is_err());
    }
    #[test]
    fn missing_settings_root_is_not_a_missing_extras_default() {
        let dir = Directory::new();
        let missing = dir.0.join("missing");
        assert_eq!(Policy::new().prepare(&missing, |_| false), Err(Error::Io));
        let file = dir.0.join("not-a-directory");
        std::fs::write(&file, "").unwrap();
        assert_eq!(
            Policy::new().prepare(&file, |_| false),
            Err(Error::InvalidRoot)
        );
    }
    #[cfg(windows)]
    #[test]
    fn concurrent_truncating_writer_causes_fail_closed_instead_of_empty_off() {
        use std::os::windows::fs::OpenOptionsExt;
        let dir = Directory::new();
        let file = dir.0.join("horizon-extras.txt");
        let writer = OpenOptions::new()
            .write(true)
            .create(true)
            .truncate(true)
            .share_mode(7)
            .open(&file)
            .unwrap();
        assert_eq!(Policy::new().prepare(&dir.0, |_| false), Err(Error::Io));
        drop(writer);
    }
}
