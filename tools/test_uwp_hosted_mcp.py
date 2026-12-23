"""Compile actual hosted MCP callbacks and frame drain with a small game stub.

This validates admission, revocation orchestration and deferred reply handling,
not networking, GPU behavior, the command catalog, full input mapping semantics
or platform runtime compatibility. Input helpers are test doubles; the actual
revocation method must call them for each owned input and preserve real holds.
"""

import argparse
from pathlib import Path
import subprocess
import tempfile


def item(text, signature):
    start = text.index(signature)
    opening = text.index("{", start)
    depth, end = 1, opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def harness(source):
    client = source / "crates/horizon-client/src"
    read = lambda path: (client / path).read_text(encoding="utf-8")
    control = read("control.rs")
    runtime = read("game/runtime/control.rs")
    agent = read("game/runtime/agent/mod.rs")
    ui = read("game/runtime/ui_control.rs")
    settings = read("game/runtime/agent_settings.rs")
    polling = item(runtime, "pub(super) fn poll_control(")
    assert polling.index("self.poll_hosted_control") < polling.index("self.pending_bench.take()")
    assert polling.index("self.poll_hosted_control") < polling.index("self.advance_agent()")
    assert settings.count("if self.agent_control_forbidden()") == 2
    callbacks = control[control.index("type HostedMcpPoll"):control.index("pub struct Server {")]
    callbacks = callbacks.replace('#[cfg(target_vendor = "uwp")]\n', "")
    drain = item(runtime, "fn poll_hosted_control(")
    revoke = item(agent, "pub(super) fn revoke_hosted_agent_work(")
    revoke = revoke.replace("pub(super) ", "")
    cancel = item(ui, "pub(super) fn cancel(").replace("pub(super) ", "")
    forbidden = item(settings, "fn agent_control_forbidden(")
    forbidden = forbidden.replace('#[cfg(target_vendor = "uwp")]\n', "")
    return r'''
#![allow(dead_code, unused_imports)]
extern crate self as horizon_client;
extern crate self as horizon_client_input;
use std::{collections::{VecDeque, HashSet}, sync::{Mutex, Once, atomic::{AtomicBool, Ordering}, mpsc}, time::{Duration, Instant}};
macro_rules! json {
    ({ "error": $message:expr, "cancelled": true }) => {format!("error:{},cancelled:true", $message)};
    ({ "error": $message:expr }) => {format!("error:{}", $message)};
}
pub mod control {
    use super::*;
    pub struct Request {pub line:String, pub reply:mpsc::Sender<String>}
''' + callbacks + r'''
}
use control::Request;
trait EventLoopCtl {}
struct Events; impl EventLoopCtl for Events {}
#[derive(Default)] struct Extras {no_ai:bool}
#[derive(Clone,Copy,Debug,PartialEq,Eq,Hash)] enum KeyCode {KeyA,KeyB,ShiftLeft,ControlLeft}
#[derive(Clone,Copy,Debug,PartialEq,Eq,Hash)] enum MouseButton {Left,Right,Middle}
#[derive(Default)] struct Bindings;
impl Bindings {fn translate_all(&self,key:KeyCode)->Vec<Result<KeyCode,MouseButton>>{vec![Ok(key)]}}
#[derive(Default)] struct Settings {extras:Extras,keys:Bindings,toggle_crouch:bool,toggle_sprint:bool}
pub mod keymapping {pub enum KeyAction {Release}}
pub mod debug_keys {pub enum KeyAction {Release}}
pub mod modifiers {
 use super::*;
 pub(super) fn release_agent_physical(physical:&mut HashSet<KeyCode>,real:&HashSet<KeyCode>,key:KeyCode) {
  if real.contains(&key){physical.insert(key);}else{physical.remove(&key);}
 }
}
#[derive(Default)] struct Toggles;
impl Toggles {fn key(&mut self,_:usize,_:keymapping::KeyAction,_:bool,_:bool){}}
#[derive(Default)] struct Agent {active:bool}
#[derive(Default)] struct UiWait {after:Option<(u64,Instant)>,waiting:Vec<Request>}
impl UiWait {
''' + cancel + r'''
}
enum Source {Agent}
#[derive(Default)] struct Keys;
impl Keys {fn release_source(&mut self,_:Source)->Vec<KeyCode>{vec![KeyCode::KeyA]}}
struct Renderer {screenshot:Option<()>}
struct ServerAgent {hold_server:bool}
struct ServerGame {agent:ServerAgent}
struct Server;
impl Server {fn post(&self, f:impl FnOnce(&mut ServerGame)){f(&mut ServerGame{agent:ServerAgent{hold_server:true}})}}
struct PendingBench { reply: mpsc::Sender<String> }
impl PendingBench { fn cancel(self, why: &str) { let _ = self.reply.send(json!({ "error": why, "cancelled": true }).to_string()); } }
struct PendingScreenshot { reply: mpsc::Sender<String> }
#[derive(Default)] struct Game<'a> {
 settings:Settings,pending_save:Option<()>,agent:Agent,ui_wait:UiWait,flight:Option<()>,
 pending_bench:Option<PendingBench>,pending_screenshot:Option<PendingScreenshot>,
 renderer:Option<Renderer>,keys:Keys,physical_keys:HashSet<KeyCode>,integrated:Option<Server>,
 pending_mcp_screenshot:bool,mcp_agent_raw_keys:HashSet<KeyCode>,mcp_real_raw_keys:HashSet<KeyCode>,
 mcp_agent_mouse_buttons:HashSet<MouseButton>,physical_buttons:HashSet<MouseButton>,
 modifiers:u8,toggles:Toggles,released_raw:Vec<KeyCode>,released_buttons:Vec<MouseButton>,
 answered:Vec<String>,cancelled:usize,released:usize,pad_released:usize,
 marker:std::marker::PhantomData<&'a ()>,
}
impl Game<'_> {
 fn note_socket_line(&mut self,_:&str){}
 fn agent_command_seen(&mut self){}
 fn answer(&mut self,request:Request,_:&dyn EventLoopCtl) {
  if request.line=="slow" {std::thread::sleep(Duration::from_millis(4));}
  if request.line=="save" {self.pending_save=Some(());}
  self.answered.push(request.line);
  request.reply.send("executed".into()).unwrap();
 }
 fn agent_cancel(&mut self,_:&str){self.cancelled+=1;}
 fn release_agent_keys(&mut self){self.released+=1;}
 fn input_holds(&self,_:&str)->bool{false}
 fn sync_toggle(&mut self,_:usize){}
 fn socket_key_input(&mut self,key:KeyCode,_:&str){self.released_raw.push(key);}
 fn socket_key_input_preserving_mapping(&mut self,key:KeyCode,_:&str){self.released_raw.push(key);}
 fn debug_key(&mut self,_:KeyCode,_:debug_keys::KeyAction){}
 fn mcp_combined_modifiers(&self)->u8{u8::from(self.mcp_real_raw_keys.contains(&KeyCode::ShiftLeft)||self.mcp_agent_raw_keys.contains(&KeyCode::ShiftLeft))}
 fn mcp_real_mouse_hold(&self,button:MouseButton)->bool{self.physical_buttons.contains(&button)}
 fn mod_mappings_button(&mut self,button:MouseButton,pressed:bool){if !pressed{self.released_buttons.push(button);}}
 fn extras_mouse(&mut self,_:MouseButton,_:bool){}
 fn mouse_mapping(&mut self,_:MouseButton,_:bool,_:Source)->Result<(),()>{Ok(())}
 fn pad_command(&mut self,_:&[&str])->Result<(),()> {self.pad_released+=1;Ok(())}
''' + drain + revoke + forbidden + r'''
}
static QUEUE:Mutex<VecDeque<(Option<Request>,bool)>>=Mutex::new(VecDeque::new());
static FLAGS:Mutex<Vec<(bool,bool)>>=Mutex::new(Vec::new());
static NO_AI:AtomicBool=AtomicBool::new(false);
fn callback(no_ai:bool,ready:bool)->(Option<Request>,bool) {
 FLAGS.lock().unwrap().push((no_ai,ready));
 QUEUE.lock().unwrap().pop_front().unwrap_or((None,false))
}
fn setup()->Game<'static> {
 static INSTALL:Once=Once::new();
 INSTALL.call_once(||control::install_hosted_mcp(callback,||NO_AI.load(Ordering::Acquire)));
 QUEUE.lock().unwrap().clear();FLAGS.lock().unwrap().clear();NO_AI.store(false,Ordering::Release);
 Game::default()
}
fn request(line:&str)->(Request,mpsc::Receiver<String>) {
 let (reply,rx)=mpsc::channel();(Request{line:line.into(),reply},rx)
}
fn enqueue(line:&str,revoked:bool)->mpsc::Receiver<String> {
 let (request,rx)=request(line);QUEUE.lock().unwrap().push_back((Some(request),revoked));rx
}
#[test] fn bounded_drain_replies_only_after_execution() {
 let mut game=setup();let replies:Vec<_>=(0..10).map(|_|enqueue("status",false)).collect();
 assert!(replies[0].try_recv().is_err());game.poll_hosted_control(&Events);
 assert_eq!(game.answered.len(),4);assert_eq!(QUEUE.lock().unwrap().len(),6);
 assert_eq!(replies[0].try_recv().unwrap(),"executed");assert!(replies[4].try_recv().is_err());
}
#[test] fn long_handler_stops_further_admission() {
 let mut game=setup();let _first=enqueue("slow",false);let second=enqueue("status",false);
 game.poll_hosted_control(&Events);assert_eq!(game.answered,["slow"]);assert!(second.try_recv().is_err());
}
#[test] fn saving_defends_against_a_misbehaving_callback() {
 let mut game=setup();game.pending_save=Some(());let reply=enqueue("status",false);
 game.poll_hosted_control(&Events);assert!(game.answered.is_empty());assert!(reply.recv().unwrap().contains("saving"));
 assert_eq!(FLAGS.lock().unwrap().as_slice(),[(false,false)]);
 game=setup();let first=enqueue("save",false);let second=enqueue("status",false);
 game.poll_hosted_control(&Events);assert_eq!(first.recv().unwrap(),"executed");assert!(second.try_recv().is_err());
}
#[test] fn no_ai_and_revocation_cancel_before_dispatch() {
 for hosted_no_ai in [false,true] {
  let mut game=setup();game.settings.extras.no_ai=!hosted_no_ai;NO_AI.store(hosted_no_ai,Ordering::Release);
  assert!(game.agent_control_forbidden());let reply=enqueue("status",false);
  game.poll_hosted_control(&Events);assert!(game.answered.is_empty());assert!(reply.recv().unwrap().contains("cancelled"));
  assert_eq!(FLAGS.lock().unwrap().as_slice(),[(true,true)]);
 }
 let mut game=setup();game.agent.active=true;game.flight=Some(());game.physical_keys.extend([KeyCode::KeyA,KeyCode::KeyB]);
 game.renderer=Some(Renderer{screenshot:Some(())});
 let (waiting,ui)=request("ui");game.ui_wait.waiting.push(waiting);
 let (reply,bench)=mpsc::channel();game.pending_bench=Some(PendingBench{reply});
 let (reply,screenshot)=mpsc::channel();game.pending_screenshot=Some(PendingScreenshot{reply});
 let request=enqueue("status",true);game.poll_hosted_control(&Events);
 assert!(game.answered.is_empty());assert!(!game.agent.active);assert!(game.flight.is_none());
 assert!(game.renderer.unwrap().screenshot.is_none());assert_eq!(game.physical_keys,HashSet::from([KeyCode::KeyB]));
 assert_eq!(game.cancelled,1);assert_eq!(game.pad_released,1);
 for reply in [request,ui,bench,screenshot] {assert!(reply.recv().unwrap().contains("cancelled"));}
}
#[test] fn revocation_drains_owned_raw_keys_and_all_mouse_buttons() {
 let mut game=setup();
 game.mcp_agent_raw_keys.extend([KeyCode::KeyA,KeyCode::ShiftLeft]);
 game.mcp_real_raw_keys.insert(KeyCode::ShiftLeft);
 game.physical_keys.extend([KeyCode::KeyA,KeyCode::ShiftLeft]);
 game.mcp_agent_mouse_buttons.extend([MouseButton::Left,MouseButton::Right,MouseButton::Middle]);
 game.physical_buttons.insert(MouseButton::Right);
 game.pending_mcp_screenshot=true;
 game.revoke_hosted_agent_work();
 assert!(game.mcp_agent_raw_keys.is_empty());assert!(game.mcp_agent_mouse_buttons.is_empty());
 assert_eq!(game.physical_keys,HashSet::from([KeyCode::ShiftLeft]));assert_eq!(game.modifiers,1);
 assert_eq!(game.released_raw.len(),2);
 assert!(game.released_buttons.contains(&MouseButton::Left));assert!(game.released_buttons.contains(&MouseButton::Middle));
 assert!(!game.released_buttons.contains(&MouseButton::Right));assert!(!game.pending_mcp_screenshot);
}
#[test] fn injected_or_empty_control_lines_never_execute() {
 let mut game=setup();let replies:Vec<_>=["", "status\nquit", "status\rquit", "status\0quit"].map(|line|enqueue(line,false)).into();
 game.poll_hosted_control(&Events);assert!(game.answered.is_empty());
 for reply in replies {assert!(reply.recv().unwrap().contains("invalid"));}
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--rustc", default="rustc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="mchorizon-hosted-mcp-tests-") as temp:
        root = Path(temp)
        source = root / "hosted.rs"
        source.write_text(harness(args.source), encoding="utf-8")
        binary = root / "hosted.exe"
        subprocess.run([args.rustc, "--edition", "2024", "--test", str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary), "--test-threads=1"], check=True)


if __name__ == "__main__":
    main()
