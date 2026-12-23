"""Test the assembled UWP loading lifecycle without creating a GPU/device.

Runs the actual post-renderer resumed tail, retry policy, draw and about_to_wait
bodies with a queued menu bundle. GPU rendering and resource loading are stubs; this tests ordering,
not GPU presentation. Pass the assembled source root and a host rustc binary.
"""

import argparse
from pathlib import Path
import subprocess
import tempfile


def method(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[opening + 1 : end - 1]


def harness(source):
    resumed = method(source, "pub(super) fn resumed(")
    # Only GPU/window construction is excluded. Keep the exact lifecycle tail.
    resumed = resumed[resumed.index("        self.window = Some(window);") :]
    wait = method(source, "pub(super) fn about_to_wait(").replace("super::graphics_tuning::", "graphics_tuning::")
    retry = method(source, "fn waiting_for_boot_frame(")
    draw = method(source, "pub(super) fn draw(")
    return r'''
#![allow(dead_code, unused_variables)]
extern crate self as log;
#[macro_export] macro_rules! warn { ($($t:tt)*) => {{}} }
#[macro_export] macro_rules! info { ($($t:tt)*) => {{}} }
use std::{cell::{Cell, RefCell}, rc::Rc, time::{Duration,Instant}, collections::VecDeque};
thread_local! { static REVEALS: Cell<usize> = const { Cell::new(0) }; }
mod horizon_native_window { pub fn game_menu_shown() { super::REVEALS.with(|c|c.set(c.get()+1)); } }
mod startup { pub fn mark(_: &str) {} }
struct Config { width:u32, height:u32 }
struct Renderer { config:Config, outcomes:VecDeque<Result<bool,&'static str>> }
impl Renderer { fn render(&mut self,_:&Frame)->Result<bool,&'static str> { self.outcomes.pop_front().unwrap_or(Ok(true)) } }
struct Settings { file:File }
impl Settings { fn gui_scale_inputs(&self) {} }
struct File;
impl File { fn double(&self,_:&str)->f64 { 1.0 } }
struct HudBatch { width:f32,height:f32 }
impl HudBatch { fn new(size:[u32;2],_:())->Self { Self {width:size[0] as f32,height:size[1] as f32} } }
struct Frame { yaw:f32 }
fn loading_frame(_:&HudBatch)->Frame { Frame {yaw:0.0} }
struct Rotation;
impl Rotation { fn update(&self,_:f32,_:f32)->f32 {0.0} }
struct Menu { pending:Option<()> }
impl Menu { fn frame_drawn(&self,_:(f32,f32)) {} }
mod horizon_threads { pub fn stop_requests() -> usize { 0 } }
mod graphics_tuning {
    use super::*;
    pub fn ready_at_title(_: &(), _: &Settings) {}
    pub fn title_redraw() -> Option<(bool, Instant)> { None }
}
enum ControlFlow { Poll, WaitUntil(Instant) }
struct ActiveEventLoop;
impl ActiveEventLoop { fn exit(&self) {} fn set_control_flow(&self, _: ControlFlow) {} }
struct Window { redraw: Cell<bool> }
impl Window { fn request_redraw(&self) { self.redraw.set(true); } }
struct Options { offscreen: bool, benchmark: Option<()> }
struct Loading {
    window: Option<Rc<Window>>, error: Option<()>, options: Option<Options>,
    queued_ui: bool, queued_done: bool, gui:Option<()>, ready: bool,
    shown:bool, boot_frame_started:Option<Instant>, renderer:Option<Renderer>,
    settings:Settings, menu:Menu, started:Instant, panorama_rotation:Rotation,
    title_drawn:bool, vanilla_root:(),
    events: RefCell<Vec<&'static str>>,
}
impl Loading {
    fn complete_resumed(&mut self, window: Rc<Window>) {
''' + resumed + r'''
    }
    fn about_to_wait(&mut self, event_loop: &ActiveEventLoop) {
''' + wait + r'''
    }
    fn waiting_for_boot_frame(&mut self) -> bool {
''' + retry + r'''
    }
    fn draw(&mut self) {
''' + draw + r'''
    }
    fn draw_menu(&mut self, _: &mut HudBatch) {
        self.events.borrow_mut().push(if self.gui.is_some() { "title" } else { "boot" });
    }
    fn poll_menu_resources(&mut self) -> Result<(), ()> {
        if self.queued_ui {
            self.queued_ui = false;
            self.events.borrow_mut().push("replace boot renderer");
            self.gui = Some(());
        }
        if self.queued_done { self.ready = true; }
        Ok(())
    }
    fn poll_menu_realms(&mut self, _: &ActiveEventLoop) {}
}
fn loading(ui: bool, done: bool) -> Loading {
    REVEALS.with(|c|c.set(0));
    Loading { window: None, error: None, options: Some(Options { offscreen:false, benchmark:None }),
        queued_ui:ui, queued_done:done, gui:None, ready:false, shown:false,
        boot_frame_started:None, renderer:Some(Renderer {config:Config {width:1280,height:720},outcomes:VecDeque::new()}),
        settings:Settings {file:File}, menu:Menu {pending:None}, started:Instant::now(),
        panorama_rotation:Rotation, title_drawn:false, vanilla_root:(), events:RefCell::new(Vec::new()) }
}
fn resume_and_wait(l: &mut Loading) {
    let window=Rc::new(Window { redraw:Cell::new(false) });
    l.complete_resumed(window);
    l.about_to_wait(&ActiveEventLoop);
}
#[test] fn queued_ui_cannot_replace_boot_before_first_draw() {
    let mut l=loading(true,false); resume_and_wait(&mut l);
    assert_eq!(&*l.events.borrow(), &["boot", "replace boot renderer"]);
    assert!(l.window.as_ref().unwrap().redraw.get());
}
#[test] fn queued_ui_and_done_still_show_boot_before_handoff_is_ready() {
    let mut l=loading(true,true); resume_and_wait(&mut l);
    assert_eq!(&*l.events.borrow(), &["boot", "replace boot renderer"]);
    assert!(l.ready);
}
#[test] fn absent_bundle_shows_boot_and_schedules_the_next_frame() {
    let mut l=loading(false,false); resume_and_wait(&mut l);
    assert_eq!(&*l.events.borrow(), &["boot"]);
    assert!(l.window.as_ref().unwrap().redraw.get());
}
#[test] fn skipped_and_failed_boots_retry_without_consuming_queued_ui() {
    let mut l=loading(true,true);
    l.renderer.as_mut().unwrap().outcomes=VecDeque::from([Ok(false),Err("lost"),Ok(true)]);
    resume_and_wait(&mut l);
    assert!(!l.shown); assert!(l.queued_ui); assert!(!l.ready);
    assert_eq!(REVEALS.with(|c|c.get()),0);
    l.about_to_wait(&ActiveEventLoop);
    assert!(l.shown); assert!(!l.queued_ui); assert!(l.ready);
    assert_eq!(&*l.events.borrow(), &["boot","boot","boot","replace boot renderer"]);
    assert_eq!(REVEALS.with(|c|c.get()),1);
}
#[test] fn deadline_allows_title_fallback_without_claiming_a_visible_frame() {
    let mut l=loading(true,true);
    l.renderer.as_mut().unwrap().outcomes=VecDeque::from([Err("lost"),Ok(false)]);
    resume_and_wait(&mut l);
    assert!(l.queued_ui); assert!(!l.shown);
    l.boot_frame_started=Some(Instant::now()-Duration::from_secs(2));
    l.about_to_wait(&ActiveEventLoop);
    assert!(!l.queued_ui); assert!(l.ready); assert!(!l.shown);
    assert!(l.boot_frame_started.is_none()); assert_eq!(REVEALS.with(|c|c.get()),0);
    l.draw();
    assert!(l.shown); assert_eq!(REVEALS.with(|c|c.get()),1);
    assert!(l.title_drawn);
}

'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source_root", type=Path)
    parser.add_argument("--rustc", default="rustc")
    args = parser.parse_args()
    source = (args.source_root / "crates/horizon-client/src/game/runtime/loading_screen.rs").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="mchorizon-boot-order-tests-") as temp:
        directory = Path(temp)
        test = directory / "lifecycle.rs"
        test.write_text(harness(source), encoding="utf-8")
        binary = directory / "lifecycle.exe"
        subprocess.run([args.rustc, "--edition", "2024", "--test", "--cfg",
                        'target_vendor="uwp"', "-Aexplicit_builtin_cfgs_in_flags",
                        str(test), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
