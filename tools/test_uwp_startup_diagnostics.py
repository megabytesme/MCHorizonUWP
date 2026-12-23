"""Check startup diagnostics using source-extracted methods and dependency stubs.

Pass an assembled source root; these tests do not run GPU calls or a full game.
"""

import argparse
from pathlib import Path
import subprocess
import tempfile


def body(source, signature):
    start = source.index(signature)
    start = source.index("{", start)
    depth = 1
    end = start + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start + 1 : end - 1]


def replace_call(source, name, replacement):
    start = source.index(name + "(")
    end = start + len(name) + 1
    depth = 1
    while depth:
        depth += (source[end] == "(") - (source[end] == ")")
        end += 1
    return source[:start] + replacement + source[end:]


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source_root", type=Path)
parser.add_argument("--rustc", default="rustc")
args = parser.parse_args()
source = (args.source_root / "crates/horizon-client/src/game/runtime/loading_screen.rs").read_text(encoding="utf-8")
gfx = (args.source_root / "crates/horizon-client-render/src/gfx.rs").read_text(encoding="utf-8")

# Exercise the exact constructor control flow; replace only GPU factory calls.
start = source.index("        let boot_step =")
end = source.index("        drop(boot_step);", start) + len("        drop(boot_step);")
boot = replace_call(source[start:end], "loading_renderer", "construct(failed)")
start = source.index('        let _step = startup::step("renderer.title_artwork");')
end = source.index("        // The title frame's wait", start)
title = replace_call(source[start:end], "loading_renderer", "construct(failed)")
start = source.index('        startup::mark("renderer.world.begin");')
end = source.index("        log::info!(", start)
world = replace_call(source[start:end], "build_renderer", "construct(failed)")
release = body(gfx, "pub fn release_surface(")
resize = body(gfx, "pub fn resize(&mut self, width: u32, height: u32)")
needs_reconfigure_start = gfx.index("fn resize_needs_reconfigure(")
needs_reconfigure_end = gfx.index("}", needs_reconfigure_start) + 1
needs_reconfigure = gfx[needs_reconfigure_start:needs_reconfigure_end]
harness = r"""
#![allow(dead_code,unused_variables,dropping_copy_types)]
use std::{sync::{Mutex,Arc},cell::{Cell,RefCell}};
#[derive(Clone,Debug,PartialEq)] enum Event {Mark(&'static str),Counter(&'static str,Vec<(&'static str,usize)>)}
thread_local! {static RECORDS:RefCell<Vec<Event>>=const {RefCell::new(Vec::new())}; static ENABLED:Cell<bool>=const {Cell::new(false)};}
mod startup {
 pub fn mark(name:&'static str) {if super::ENABLED.with(|e|e.get()) {super::RECORDS.with(|r|r.borrow_mut().push(super::Event::Mark(name)));}}
 pub fn counters(name:&'static str,v:&[(&'static str,usize)]) {if super::ENABLED.with(|e|e.get()) {super::RECORDS.with(|r|r.borrow_mut().push(super::Event::Counter(name,v.to_vec())));}}
 pub fn step(_: &'static str) {}
 pub fn time<T>(_: &'static str,f:impl FnOnce()->T)->T {f()}
}
mod spans {pub mod startup {pub use crate::startup::{mark,counters};}}
fn reset(on:bool) {RECORDS.with(|r|r.borrow_mut().clear());ENABLED.with(|e|e.set(on));}
fn marks()->Vec<&'static str> {RECORDS.with(|r|r.borrow().iter().filter_map(|e|if let Event::Mark(n)=e {Some(*n)}else {None}).collect())}
fn construct(failed:bool)->Result<(),()> {if failed {Err(())}else {Ok(())}}
struct ActiveEventLoop {exited:Cell<bool>}
impl ActiveEventLoop {fn exit(&self) {self.exited.set(true);}}
struct Atlas; impl Atlas {fn pack_pixels(&mut self) {}}
struct Gui {atlas:Atlas}
struct Loading {renderer:Option<()>,error:Option<()>,gui:Option<Gui>}
impl Loading {
 fn boot(&mut self,event_loop:&ActiveEventLoop,failed:bool) {
"""+boot+r"""
 }
 fn title(&mut self,failed:bool) {
"""+title+r"""
 }
 fn world(&mut self,failed:bool)->Result<(),()> {
"""+world+r"""
 Ok(renderer)
 }
}
struct FrameGen { no_room: bool }
impl FrameGen {fn stop(&self) {}}
struct Oit { no_room: bool }
struct Queue {saw_begin:Cell<bool>}
impl Queue {fn wait(&self) {self.saw_begin.set(marks().last()==Some(&"renderer.release_surface.queue_wait.begin"));}}
struct Limits {max_texture_dimension_2d:u32}
struct Device;impl Device {fn limits(&self)->Limits {Limits {max_texture_dimension_2d:4096}}}
struct Config {width:u32,height:u32}
struct Caps {depth_format:(),fl91:bool}
struct External;impl External {fn resize(&mut self,_:[u32;2]) {}}
fn drawable_size(w:u32,h:u32,max:u32)->bool {w>0&&h>0&&w<=max&&h<=max}
"""+needs_reconfigure+r"""
struct Renderer {frame_export:Option<()>,frame_gen:FrameGen,oit:Option<Oit>,queue:Queue,spare_surface:Mutex<Option<()>>,surface:Option<Arc<()>>,device:Device,suspended:bool,config:Config,offscreen:Option<()>,depth:Option<()>,fl91_caps:Caps,external:Option<External>,surface_unconfigured:bool,configure_failed:bool}
impl Renderer {
 fn stop_display_reader(&self) {}
 fn configure_surface(&mut self) {self.surface_unconfigured=self.configure_failed;}
 fn offscreen_target(_: &Device,_:&Config) {}
 fn depth(_:&Device,_:&Config,_:(),_:bool) {}
 fn remake_depth(&mut self)->bool {self.depth=Some(());true}
 fn release_surface(&mut self) {
"""+release+r"""
 }
 fn resize(&mut self,width:u32,height:u32) {
"""+resize+r"""
 }
}
fn loading()->Loading {Loading {renderer:None,error:None,gui:None}}
fn renderer()->Renderer {Renderer {frame_export:None,frame_gen:FrameGen{no_room:false},oit:None,queue:Queue{saw_begin:Cell::new(false)},spare_surface:Mutex::new(None),surface:Some(Arc::new(())),device:Device,suspended:false,config:Config{width:1440,height:2560},offscreen:None,depth:Some(()),fl91_caps:Caps{depth_format:(),fl91:false},external:None,surface_unconfigured:false,configure_failed:false}}
#[test]fn constructors_record_success_and_error_without_payloads() {
 for fail in [false,true] {
  reset(true);let mut l=loading();let e=ActiveEventLoop{exited:Cell::new(false)};l.boot(&e,fail);
  assert_eq!(marks(),if fail {vec!["renderer.boot.begin","renderer.boot.error","renderer.boot.end"]}else {vec!["renderer.boot.begin","renderer.boot.end"]});assert_eq!(e.exited.get(),fail);
  reset(true);l.title(fail);
  assert_eq!(marks(),if fail {vec!["renderer.title_artwork.begin","renderer.title_artwork.error","renderer.title_artwork.end"]}else {vec!["renderer.title_artwork.begin","renderer.title_artwork.end"]});
  reset(true);assert_eq!(l.world(fail).is_err(),fail);
  assert_eq!(marks(),if fail {vec!["renderer.world.begin","renderer.world.error","renderer.world.end"]}else {vec!["renderer.world.begin","renderer.world.end"]});
 }
}
#[test]fn queue_wait_is_marked_before_wait_and_after_completion() {
 reset(true);let mut r=renderer();r.release_surface();assert!(r.queue.saw_begin.get());assert!(r.surface.is_none());
 assert_eq!(marks(),vec!["renderer.release_surface.begin","renderer.release_surface.queue_wait.begin","renderer.release_surface.queue_wait.end","renderer.release_surface.end"]);
}
#[test]fn resize_records_processing_and_configuration_status() {
 reset(true);let mut r=renderer();r.resize(2560,1440);
 let expected=Event::Counter("renderer.resize.processed",vec![("width",2560),("height",1440),("surface_unconfigured",0)]);
 assert!(RECORDS.with(|e|e.borrow().contains(&expected)));
 r.configure_failed=true;r.resize(1440,2560);
 assert!(RECORDS.with(|e|e.borrow().contains(&Event::Counter("renderer.resize.processed",vec![("width",1440),("height",2560),("surface_unconfigured",1)]))));
}
#[test]fn invalid_resize_marks_skip_and_keeps_last_dimensions() {
 reset(true);let mut r=renderer();r.resize(0,0);assert!(r.suspended);assert_eq!((r.config.width,r.config.height),(1440,2560));
 assert_eq!(marks(),vec!["renderer.resize.begin","renderer.resize.skipped","renderer.resize.end"]);
}
#[test]fn trace_off_emits_nothing_and_keeps_render_behavior() {
 reset(false);let mut l=loading();l.title(false);assert!(l.renderer.is_some());let mut r=renderer();r.resize(2560,1440);r.release_surface();assert_eq!((r.config.width,r.config.height),(2560,1440));assert!(RECORDS.with(|e|e.borrow().is_empty()));
}
"""
with tempfile.TemporaryDirectory(prefix="mchorizon-phase-tests-") as temporary:
    directory = Path(temporary)
    test = directory / "phases.rs"
    test.write_text(harness, encoding="utf-8")
    binary = directory / "phases.exe"
    subprocess.run([args.rustc, "--edition", "2024", "--test", "--cfg",
                    'target_vendor="uwp"', "-Aexplicit_builtin_cfgs_in_flags",
                    str(test), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
