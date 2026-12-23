"""Check that startup keeps its event loop active while world resources load.

Pass an assembled source root and optionally --rustc. Uses real blocked worker
threads and source-extracted readiness/App dispatch methods. GPU rendering and
menu event handlers are stubs; physical resize/input still need runtime tests.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def body(source, signature):
    start = source.index(signature)
    start = source.index("{", start) + 1
    end, depth = start, 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end - 1]


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source_root", type=Path)
parser.add_argument("--rustc", default="rustc")
args = parser.parse_args()
source = (args.source_root / "crates/horizon-client/src/game/runtime/loading_screen.rs").read_text(encoding="utf-8")
menu = (args.source_root / "crates/horizon-client/src/game/interface/startup_menu.rs").read_text(encoding="utf-8")
new = body(source, "pub(super) fn ready_for_handoff(")
app_source = source[source.index("impl ApplicationHandler for App {"):]
wait = body(app_source, "fn about_to_wait(")
window = body(app_source, "fn window_event(")
# Poll and redraw continue without a new worker-completion notification.
loading_wait = body(source, "pub(super) fn about_to_wait(")
assert "event_loop.set_control_flow(ControlFlow::Poll)" in loading_wait
assert "w.request_redraw()" in loading_wait
assert "WindowEvent::Resized(size)" in menu
assert "horizon_client::presentation::PresentationBackend::resize(" in menu
harness = r'''#![allow(dead_code, unused_variables)]
use std::{
    cell::Cell,
    sync::mpsc,
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
const TITLE_FRAME_WAIT: Duration = Duration::from_secs(1);
struct WorldRestLoader {
    handle: JoinHandle<std::result::Result<(), String>>,
}
struct Loaded {
    rest_loader: Option<WorldRestLoader>,
}
struct Menu {
    pending: Option<()>,
    reload_packs: bool,
}
struct Loading {
    title_drawn: bool,
    ui_at: Option<Instant>,
    loaded: Option<std::result::Result<Loaded, String>>,
    menu: Menu,
    error: Option<Box<dyn std::error::Error>>,
    polls: usize,
    draws: usize,
    resizes: usize,
    controls: usize,
    retired: bool,
    finishes: usize,
}
struct ActiveEventLoop {
    exited: Cell<bool>,
}
impl ActiveEventLoop {
    fn exit(&self) {
        self.exited.set(true)
    }
}
type WindowId = u32;
enum WindowEvent {
    Resize,
    Control,
    Draw,
}
trait GameApp<'a> {
    fn about_to_wait(&mut self, _: &ActiveEventLoop);
    fn window_event(&mut self, _: &ActiveEventLoop, _: WindowId, _: WindowEvent);
}
mod split {
    pub struct Split<'a>(pub std::marker::PhantomData<&'a ()>);
    impl<'a> super::GameApp<'a> for Split<'a> {
        fn about_to_wait(&mut self, _: &super::ActiveEventLoop) {}
        fn window_event(
            &mut self,
            _: &super::ActiveEventLoop,
            _: super::WindowId,
            _: super::WindowEvent,
        ) {
        }
    }
}
enum App {
    Loading(Box<Loading>),
    Ready(Box<dyn GameApp<'static>>),
}
impl Loading {
    fn ready_for_handoff(&self) -> bool {
        __READY_BODY__
    }
    fn world_resources_done(&self) -> bool {
        self.loaded
            .as_ref()
            .and_then(|r| r.as_ref().ok())
            .and_then(|l| l.rest_loader.as_ref())
            .is_none_or(|rest| rest.handle.is_finished())
    }
    fn about_to_wait(&mut self, _: &ActiveEventLoop) {
        self.polls += 1;
        self.draws += 1;
    }
    fn window_event(&mut self, _: &ActiveEventLoop, _: WindowId, event: WindowEvent) {
        match event {
            WindowEvent::Resize => self.resizes += 1,
            WindowEvent::Control => self.controls += 1,
            WindowEvent::Draw => self.draws += 1,
        }
    }
    fn finish(&mut self, loaded: Loaded) -> Result<Option<Box<dyn GameApp<'static>>>> {
        self.finishes += 1;
        self.retired = true;
        if let Some(rest) = loaded.rest_loader {
            rest.handle
                .join()
                .map_err(|_| "world resource loader panicked")?
                .map_err(|s| -> Box<dyn std::error::Error> { s.into() })?;
        }
        Ok(Some(Box::new(split::Split(std::marker::PhantomData))))
    }
}
impl App {
    fn about_to_wait(&mut self, event_loop: &ActiveEventLoop) {
        __WAIT_BODY__
    }
    fn window_event(&mut self, event_loop: &ActiveEventLoop, id: WindowId, event: WindowEvent) {
        __WINDOW_BODY__
    }
}
fn loading(rest: Option<WorldRestLoader>) -> Loading {
    Loading {
        title_drawn: true,
        ui_at: Some(Instant::now()),
        loaded: Some(Ok(Loaded { rest_loader: rest })),
        menu: Menu {
            pending: None,
            reload_packs: false,
        },
        error: None,
        polls: 0,
        draws: 0,
        resizes: 0,
        controls: 0,
        retired: false,
        finishes: 0,
    }
}
fn blocked() -> (
    WorldRestLoader,
    mpsc::Sender<std::result::Result<(), String>>,
) {
    let (tx, rx) = mpsc::channel();
    let (ready_tx, ready_rx) = mpsc::channel();
    let handle = thread::spawn(move || {
        ready_tx.send(()).unwrap();
        rx.recv().unwrap()
    });
    ready_rx.recv().unwrap();
    (WorldRestLoader { handle }, tx)
}
fn settled(l: &Loading) {
    while !l
        .loaded
        .as_ref()
        .unwrap()
        .as_ref()
        .unwrap()
        .rest_loader
        .as_ref()
        .unwrap()
        .handle
        .is_finished()
    {
        thread::yield_now();
    }
}
fn event_loop() -> ActiveEventLoop {
    ActiveEventLoop {
        exited: Cell::new(false),
    }
}
#[test]
fn blocked_worker_keeps_title_events_and_resources_then_hands_off_once() {
    let (rest, release) = blocked();
    let mut app = App::Loading(Box::new(loading(Some(rest))));
    let ev = event_loop();
    for _ in 0..32 {
        app.about_to_wait(&ev);
        app.window_event(&ev, 1, WindowEvent::Resize);
        app.window_event(&ev, 1, WindowEvent::Control);
        app.window_event(&ev, 1, WindowEvent::Draw);
    }
    if let App::Loading(l) = &app {
        assert_eq!(l.polls, 32);
        assert_eq!(l.resizes, 32);
        assert_eq!(l.controls, 32);
        assert_eq!(l.draws, 64);
        assert!(!l.retired);
        assert!(l.loaded.is_some());
    } else {
        panic!("early handoff")
    };
    release.send(Ok(())).unwrap();
    if let App::Loading(l) = &app {
        settled(l)
    }
    app.about_to_wait(&ev);
    assert!(matches!(app, App::Ready(_)));
    assert!(!ev.exited.get());
    app.about_to_wait(&ev);
}
#[test]
fn pending_world_and_expired_title_wait_do_not_bypass_rest_gate() {
    let (rest, release) = blocked();
    let mut l = loading(Some(rest));
    l.menu.pending = Some(());
    l.title_drawn = false;
    l.ui_at = Some(Instant::now() - Duration::from_secs(2));
    assert!(!l.ready_for_handoff());
    release.send(Ok(())).unwrap();
    settled(&l);
    assert!(l.ready_for_handoff());
}
#[test]
fn finished_error_is_reported_not_stranded() {
    let (rest, release) = blocked();
    let l = loading(Some(rest));
    release.send(Err("fixture failure".into())).unwrap();
    settled(&l);
    let mut app = App::Loading(Box::new(l));
    let ev = event_loop();
    app.about_to_wait(&ev);
    assert!(ev.exited.get());
    if let App::Loading(l) = &app {
        assert_eq!(l.error.as_ref().unwrap().to_string(), "fixture failure");
        assert_eq!(l.finishes, 1)
    } else {
        panic!()
    }
}
#[test]
fn finished_panic_is_reported_not_stranded() {
    let handle =
        thread::spawn(|| -> std::result::Result<(), String> { panic!("fixture worker panic") });
    while !handle.is_finished() {
        thread::yield_now()
    }
    let mut app = App::Loading(Box::new(loading(Some(WorldRestLoader { handle }))));
    let ev = event_loop();
    app.about_to_wait(&ev);
    assert!(ev.exited.get());
    if let App::Loading(l) = app {
        assert_eq!(
            l.error.unwrap().to_string(),
            "world resource loader panicked"
        )
    } else {
        panic!()
    }
}
#[test]
fn absent_rest_worker_and_core_error_keep_existing_behavior() {
    let mut app = App::Loading(Box::new(loading(None)));
    let ev = event_loop();
    app.about_to_wait(&ev);
    assert!(matches!(app, App::Ready(_)));
    let mut l = loading(None);
    l.loaded = Some(Err("core failure".into()));
    let mut app = App::Loading(Box::new(l));
    let ev = event_loop();
    app.about_to_wait(&ev);
    assert!(ev.exited.get());
}
#[test]
fn title_frame_and_pack_reload_gates_still_apply() {
    let mut l = loading(None);
    l.title_drawn = false;
    assert!(!l.ready_for_handoff());
    l.title_drawn = true;
    l.menu.reload_packs = true;
    let mut app = App::Loading(Box::new(l));
    let ev = event_loop();
    app.about_to_wait(&ev);
    assert!(matches!(app, App::Loading(_)));
    if let App::Loading(l) = &mut app {
        l.menu.reload_packs = false
    }
    app.about_to_wait(&ev);
    assert!(matches!(app, App::Ready(_)));
}
'''.replace("__READY_BODY__", new).replace("__WAIT_BODY__", wait).replace("__WINDOW_BODY__", window)

with tempfile.TemporaryDirectory(prefix="mchorizon-handoff-test-") as scratch:
    scratch = Path(scratch)
    test_source = scratch / "startup_handoff.rs"
    executable = scratch / ("startup_handoff.exe" if os.name == "nt" else "startup_handoff")
    test_source.write_text(harness, encoding="utf-8")
    subprocess.run([args.rustc, "--edition=2021", "--test", str(test_source), "-o", str(executable)], check=True, timeout=60)
    subprocess.run([str(executable)], check=True, timeout=30)
