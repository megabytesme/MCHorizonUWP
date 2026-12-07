"""Exercise the bridge's actual diagnostic configuration in an isolated process."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rustc", default="rustc")
    args = parser.parse_args()
    source = (Path(__file__).resolve().parents[1] / "uwp/game-bridge/src/lib.rs").read_text(encoding="utf-8")
    start = source.index("fn configure_isolated_test(")
    end = source.index('\n#[cfg(', start)
    configuration = source[start:end]
    harness = r'''
use std::{path::PathBuf, sync::atomic::{AtomicBool, Ordering}};
static LOCAL_TEST: AtomicBool = AtomicBool::new(false);
unsafe fn horizon_uwp_is_local_test() -> i32 { i32::from(LOCAL_TEST.load(Ordering::Relaxed)) }
''' + configuration + r'''
fn case(name: &str) -> PathBuf {
    let dir = PathBuf::from(std::env::var_os("TRACE_TEST_ROOT").unwrap()).join(name);
    std::fs::create_dir_all(&dir).unwrap();
    unsafe { std::env::remove_var("HORIZON_STARTUP_TRACE"); }
    dir
}
#[test] fn startup_trace_requires_local_test_and_a_file_marker() {
    let regular=case("regular package");
    std::fs::write(regular.join("startup-trace.enabled"), b"").unwrap();
    LOCAL_TEST.store(false,Ordering::Relaxed);
    configure_isolated_test(&regular);
    assert!(std::env::var_os("HORIZON_STARTUP_TRACE").is_none());

    let absent=case("isolated without marker");
    LOCAL_TEST.store(true,Ordering::Relaxed);
    configure_isolated_test(&absent);
    assert!(std::env::var_os("HORIZON_STARTUP_TRACE").is_none());

    let directory=case("directory is not a marker");
    std::fs::create_dir(directory.join("startup-trace.enabled")).unwrap();
    configure_isolated_test(&directory);
    assert!(std::env::var_os("HORIZON_STARTUP_TRACE").is_none());

    let root_regular=case("regular root marker");
    std::fs::write(root_regular.join("startup-trace.enabled"),b"").unwrap();
    LOCAL_TEST.store(false,Ordering::Relaxed);
    configure_isolated_test(&root_regular.join("game"));
    assert!(std::env::var_os("HORIZON_STARTUP_TRACE").is_none());
    let root=case("fresh root marker");
    std::fs::write(root.join("startup-trace.enabled"),b"ignored").unwrap();
    LOCAL_TEST.store(true,Ordering::Relaxed);
    configure_isolated_test(&root.join("game"));
    assert_eq!(std::env::var_os("HORIZON_STARTUP_TRACE"),Some(root.join("startup-trace.jsonl").into_os_string()));
    assert!(!root.join("game").exists());
    std::fs::create_dir(root.join("game")).unwrap();
    std::fs::write(root.join("game/startup-trace.enabled"),b"").unwrap();
    configure_isolated_test(&root.join("game"));
    assert_eq!(std::env::var_os("HORIZON_STARTUP_TRACE"),Some(root.join("game").join("startup-trace.jsonl").into_os_string()));
    let enabled=case("isolated enabled");
    // Contents are not a destination or other input to the trace.
    std::fs::write(enabled.join("startup-trace.enabled"),b"ignored destination").unwrap();
    configure_isolated_test(&enabled);
    assert_eq!(std::env::var_os("HORIZON_STARTUP_TRACE"),Some(enabled.join("startup-trace.jsonl").into_os_string()));
    assert!(!enabled.join("startup-trace.jsonl").exists());
}
'''
    with tempfile.TemporaryDirectory(prefix="mchorizon-startup-trace-tests-") as temp:
        directory = Path(temp)
        test = directory / "configuration.rs"
        test.write_text(harness, encoding="utf-8")
        binary = directory / "configuration.exe"
        subprocess.run([args.rustc, "--edition", "2024", "--test", str(test),
                        "-o", str(binary)], check=True)
        # Test-side environment changes are confined to this short-lived child.
        environment = os.environ.copy()
        environment["TRACE_TEST_ROOT"] = str(directory / "app storage")
        subprocess.run([str(binary), "--test-threads=1"], env=environment, check=True)


if __name__ == "__main__":
    main()
