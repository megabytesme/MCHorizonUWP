param(
    [Parameter(Mandatory)][string]$PatchedSource,
    [string]$Rustc = 'C:\dev\tools\mchorizon-rust\rustup\toolchains\1.99.1-x86_64-pc-windows-msvc\bin\rustc.exe',
    [string]$VcVars = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat'
)
$ErrorActionPreference = 'Stop'
$mods = Get-Content -LiteralPath (Join-Path $PatchedSource 'crates\horizon-client-input\src\modifiers.rs') -Raw
$native = Get-Content -LiteralPath (Join-Path $PatchedSource 'crates\horizon-client\src\game\modding\native_key_mappings.rs') -Raw
$play = Get-Content -LiteralPath (Join-Path $PatchedSource 'crates\horizon-client\src\game\interface\play_input.rs') -Raw
$control = Get-Content -LiteralPath (Join-Path $PatchedSource 'crates\horizon-client\src\game\runtime\control.rs') -Raw
function Extract([string]$Text, [string]$Pattern) {
    $m = [regex]::Match($Text, $Pattern)
    if (-not $m.Success) { throw 'Required production input helper not found.' }
    return $m.Value
}
$table = Extract $mods '(?s)const MODIFIERS:.*?\r?\n\];'
$combine = Extract $mods '(?s)pub fn with_agent_keys\(.*?\r?\n\}'
$release = Extract $mods '(?s)pub fn release_agent_physical\(.*?\r?\n\}'
$reconcile = Extract $mods '(?s)pub fn reconcile_real_modifiers\(.*?\r?\n\}'
$method = Extract $native '(?s)    fn socket_key_input_inner\(.*?\r?\n    \}'
$mouse = Extract $play '(?s)    pub\(super\) fn mouse_mapping\(.*?\r?\n    \}'
$realMouse = Extract $play '(?s)    pub\(super\) fn mcp_real_mouse_hold\(.*?\r?\n    \}'
$keyUp = Extract $control '(?s)    fn control_key_up\(.*?\r?\n    \}'
$mouse = $mouse.Replace('pub(super) fn', 'fn'); $realMouse = $realMouse.Replace('pub(super) fn', 'fn')
$prefix = @'
use std::collections::HashSet;
#[derive(Clone,Copy,PartialEq,Eq,Hash,Debug)]
enum KeyCode { ShiftLeft,ShiftRight,ControlLeft,ControlRight,AltLeft,AltRight,SuperLeft,SuperRight,
    Backquote,Minus,Equal,BracketLeft,BracketRight,Backslash,IntlBackslash,Semicolon,Quote,Comma,Period,Slash,KeyA,KeyB }
#[derive(Clone,Copy,Debug,PartialEq,Eq)] struct ModifiersState(u8);
impl ModifiersState {
    const SHIFT:Self=Self(1); const CONTROL:Self=Self(2); const ALT:Self=Self(4); const SUPER:Self=Self(8);
    fn insert(&mut self,other:Self){self.0|=other.0;}
    fn contains(self,other:Self)->bool{self.0&other.0==other.0}
}
mod winit { pub mod keyboard { pub enum PhysicalKey { Code(crate::KeyCode) } } }
mod horizon_client { pub mod keybinds {
    pub fn key_name(_:crate::KeyCode)->Option<&'static str>{Some("key.keyboard.fixture")}
    pub fn raw_key_code(_:crate::winit::keyboard::PhysicalKey)->u32{0}
} }
mod mod_api { #[derive(Clone,Copy,Debug,PartialEq,Eq)] pub enum KeyAction { Press,Release,Repeat } }
fn glfw_modifiers(_:ModifiersState)->u32{0}
type Result<T> = std::result::Result<T,()>;
#[derive(Clone,Copy,Debug,PartialEq,Eq,Hash)] enum MouseButton { Left, Right, Middle }
#[derive(Clone,Copy,Debug,PartialEq,Eq)] enum Source { Agent, Keyboard }
struct Binds;
impl Binds { fn translate_all(&self, k:KeyCode)->Vec<std::result::Result<KeyCode,MouseButton>> {
    if k == KeyCode::KeyA { vec![Err(MouseButton::Middle)] } else if k == KeyCode::KeyB { vec![Ok(KeyCode::ShiftLeft)] } else { vec![Ok(k)] }
} fn translate_mouse_all(&self, b:MouseButton)->Vec<std::result::Result<KeyCode,MouseButton>> {
    if b == MouseButton::Right { vec![Err(MouseButton::Right),Err(MouseButton::Middle)] } else { vec![Err(b)] }
} }
struct Settings { keys:Binds }
struct Held { released:Vec<Source> }
impl Held { fn release(&mut self,_:&KeyCode,s:Source){self.released.push(s);} }
struct Game { modifiers:ModifiersState, mapping_down:bool, hooks:Vec<mod_api::KeyAction>,
    physical_buttons:HashSet<MouseButton>, mcp_agent_mouse_buttons:HashSet<MouseButton>,
    mcp_agent_raw_keys:HashSet<KeyCode>, mcp_real_raw_keys:HashSet<KeyCode>, settings:Settings, mouse_down:bool, keys:Held }
impl Game {
    fn key_input(&mut self,_:Option<&str>,_:Option<&str>,_:u32,a:mod_api::KeyAction,_:u32){
        self.mapping_down = a != mod_api::KeyAction::Release; self.hooks.push(a);
    }
    fn native_input_key(&mut self,_:&str,_:Option<&str>,_:u32,a:mod_api::KeyAction,_:u32){ self.hooks.push(a); }
    fn mouse_mapping_held_elsewhere(&self,_:MouseButton,_:Source)->bool{false}
    fn play_mouse(&mut self,_:MouseButton,down:bool)->Result<()>{self.mouse_down=down;Ok(())}
'@
$suffix = @'
}
#[test] fn physical_and_agent_modifiers_reconcile() {
    let mut agent=HashSet::from([KeyCode::ShiftLeft]);
    let real=HashSet::from([KeyCode::ShiftLeft]);
    assert!(with_agent_keys(ModifiersState(0),&agent).contains(ModifiersState::SHIFT));
    let mut physical=agent.clone(); agent.clear();
    release_agent_physical(&mut physical,&real,KeyCode::ShiftLeft);
    assert!(physical.contains(&KeyCode::ShiftLeft));
    assert!(with_agent_keys(ModifiersState::SHIFT,&agent).contains(ModifiersState::SHIFT));
    release_agent_physical(&mut physical,&HashSet::new(),KeyCode::ShiftLeft);
    assert!(physical.is_empty()); assert!(!with_agent_keys(ModifiersState(0),&agent).contains(ModifiersState::SHIFT));
    let other=HashSet::from([KeyCode::ShiftRight]);
    assert!(with_agent_keys(ModifiersState::SHIFT,&other).contains(ModifiersState::SHIFT));
    assert!(with_agent_keys(ModifiersState::CONTROL,&agent).contains(ModifiersState::CONTROL));
    let mut stale=HashSet::from([KeyCode::ShiftLeft,KeyCode::ControlRight,KeyCode::KeyA]);
    reconcile_real_modifiers(ModifiersState::CONTROL,&mut stale);
    assert!(!stale.contains(&KeyCode::ShiftLeft)); assert!(stale.contains(&KeyCode::ControlRight));
    assert!(stale.contains(&KeyCode::KeyA));
}
#[test] fn same_key_tap_and_up_preserve_native_mapping_and_emit_release() {
    use mod_api::KeyAction;
    let mut game=Game::test_game(); game.mapping_down=true;
    game.socket_key_input_inner(KeyCode::ShiftLeft,"tap",true);
    assert!(game.mapping_down); assert_eq!(game.hooks,vec![KeyAction::Press,KeyAction::Release]);
    game.socket_key_input_inner(KeyCode::ShiftLeft,"up",true);
    assert!(game.mapping_down); assert_eq!(game.hooks.last(),Some(&KeyAction::Release));
    game.socket_key_input_inner(KeyCode::ShiftLeft,"up",false);
    assert!(!game.mapping_down);
}
impl Game { fn test_game()->Self { Self { modifiers:ModifiersState(0),mapping_down:false,hooks:Vec::new(),
    physical_buttons:HashSet::new(),mcp_agent_mouse_buttons:HashSet::new(),mcp_agent_raw_keys:HashSet::new(),
    mcp_real_raw_keys:HashSet::new(),settings:Settings{keys:Binds},mouse_down:true,keys:Held{released:Vec::new()} } } }
#[test] fn all_supported_mouse_buttons_preserve_independent_holds() {
    for button in [MouseButton::Left, MouseButton::Right, MouseButton::Middle] {
        let mut game=Game::test_game(); game.physical_buttons.insert(button);
        game.mouse_mapping(button,false,Source::Agent).unwrap(); assert!(game.mouse_down);
        game.physical_buttons.clear(); game.mcp_agent_mouse_buttons.insert(button);
        game.mouse_mapping(button,false,Source::Keyboard).unwrap(); assert!(game.mouse_down);
        game.mcp_agent_mouse_buttons.clear(); game.mouse_mapping(button,false,Source::Agent).unwrap(); assert!(!game.mouse_down);
    }
    let mut game=Game::test_game(); game.mcp_real_raw_keys.insert(KeyCode::KeyA);
    game.mouse_mapping(MouseButton::Middle,false,Source::Agent).unwrap(); assert!(game.mouse_down);
    let mut remapped=Game::test_game(); remapped.physical_buttons.insert(MouseButton::Right);
    remapped.mouse_mapping(MouseButton::Middle,false,Source::Agent).unwrap(); assert!(remapped.mouse_down);
    let mut overlap=Game::test_game(); overlap.mcp_agent_raw_keys.insert(KeyCode::KeyA);
    overlap.mouse_mapping(MouseButton::Middle,false,Source::Agent).unwrap(); assert!(overlap.mouse_down);
    overlap.mcp_agent_raw_keys.clear(); overlap.mcp_agent_mouse_buttons.insert(MouseButton::Middle);
    overlap.mouse_mapping(MouseButton::Middle,false,Source::Agent).unwrap(); assert!(overlap.mouse_down);
    overlap.mcp_agent_mouse_buttons.clear(); overlap.mouse_mapping(MouseButton::Middle,false,Source::Agent).unwrap(); assert!(!overlap.mouse_down);
}
#[test] fn remapped_agent_key_release_preserves_other_agent_and_keyboard() {
    let mut game=Game::test_game(); game.mcp_agent_raw_keys.insert(KeyCode::KeyB);
    game.control_key_up(KeyCode::ShiftLeft); assert!(game.keys.released.is_empty());
    game.mcp_agent_raw_keys.clear(); game.control_key_up(KeyCode::ShiftLeft);
    assert_eq!(game.keys.released,vec![Source::Agent]);
}
'@
$dir = Join-Path ([IO.Path]::GetTempPath()) ('mcp-modifier-test-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
$src = "#![allow(dead_code)]`n$table`n$combine`n$release`n$reconcile`n$prefix`n$method`n$mouse`n$realMouse`n$keyUp`n$suffix"
# Declarations must precede their uses only syntactically, not textually, in Rust.
[IO.File]::WriteAllText((Join-Path $dir 'test.rs'), $src, [Text.UTF8Encoding]::new($false))
$cmd = 'call "{0}" x64 >nul && "{1}" --edition=2024 --cfg "target_vendor=\"uwp\"" -Aexplicit_builtin_cfgs_in_flags --test "{2}\test.rs" -o "{2}\test.exe" && "{2}\test.exe"' -f $VcVars, $Rustc, $dir
& cmd.exe /d /c $cmd
$code = $LASTEXITCODE
Write-Output "Modifier test directory: $dir; exit: $code"
if ($code) { throw 'Source-derived modifier ownership tests failed.' }
