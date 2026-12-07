"""Build a one-job offline actual Rust backend/adapter + frozen C++ queue fixture.

The controlled dispatcher and prompt publisher are memory-only. This does not
link the production UWP host or enable a route/flag. All outputs stay in temp.
"""
from __future__ import annotations
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def main() -> None:
    root=Path(__file__).resolve().parents[2]
    output=Path(tempfile.mkdtemp(prefix="horizon-play-native-backend-"))
    source=output/"src"
    (source/"mcp_scoped_play").mkdir(parents=True)
    (source/"mcp_scoped_play_native").mkdir()
    (source/"mcp_preparation_gate").mkdir()
    native=output/"native"
    native.mkdir()
    checkpoint=root.parent/(root.name+"-ops")/"scoped-play-native-submit-20261205/receipt.json"
    receipt=json.loads(checkpoint.read_text(encoding="utf-8-sig"))
    frozen=next(item["sha256"] for item in receipt["source_hashes"] if item["path"]=="uwp/pregame/host/McpScopedPlayJobs.h")
    header=root/"uwp/pregame/host/McpScopedPlayJobs.h"
    if sha(header)!=frozen:
        raise ValueError("Native queue differs from the frozen reviewed checkpoint")
    shutil.copyfile(header,native/header.name)
    shutil.copyfile(root/"tools/mcp/scoped_play_native_backend_fixture.cpp",native/"fixture.cpp")
    inputs=["mcp_preparation.rs","mcp_preparation_gate.rs","mcp_launcher.rs","mcp_scoped_play.rs","mcp_scoped_play_native.rs",
            "mcp_preparation_gate/tests.rs","mcp_scoped_play/tests.rs","mcp_scoped_play_native/tests.rs"]
    for name in inputs:
        shutil.copyfile(root/"uwp/game-bridge/src"/name,source/name)
    fixture=(root/"uwp/game-bridge/tests/contracts/preparation_runtime.rs").read_text(encoding="utf-8-sig")
    fixture+='''
static GAME_NO_AI: std::sync::atomic::AtomicBool=std::sync::atomic::AtomicBool::new(false);
struct GameCallSlot;
impl GameCallSlot {fn acquire()->Option<Self>{Some(Self)}}
fn control_enabled()->bool{true}
#[path="mcp_launcher.rs"] mod launcher;
#[path="mcp_scoped_play.rs"] mod scoped_play;
#[path="mcp_scoped_play_native.rs"] mod scoped_play_native;
#[cfg(test)] #[path="mcp_scoped_play/tests.rs"] mod scoped_play_tests;
#[cfg(test)] #[path="mcp_scoped_play_native/tests.rs"] mod scoped_play_native_tests;
'''
    (source/"lib.rs").write_text(fixture,encoding="utf-8")
    (output/"Cargo.toml").write_text(f'''[package]
name="scoped-play-native-backend-contract"
version="0.0.0"
edition="2024"
[workspace]
[dependencies]
horizon-uwp-mcp={{path="{(root/'uwp/mcp').as_posix()}"}}
serde_json="1.0.151"
[features]
uwp-account=[]
''',encoding="utf-8")
    lock=(checkpoint.parent.parent/"scoped-play-adapter-20261205/Cargo.lock").read_text(encoding="utf-8-sig")
    (output/"Cargo.lock").write_text(lock.replace('name = "scoped-play-adapter-contract"','name = "scoped-play-native-backend-contract"'),encoding="utf-8")
    (output/"build.rs").write_text(f'''fn main() {{
println!("cargo:rustc-link-search=native={native.as_posix()}");
println!("cargo:rustc-link-lib=static=scoped_play_native_fixture");
println!("cargo:rerun-if-changed={native.as_posix()}/scoped_play_native_fixture.lib");
}}
''',encoding="utf-8")
    target=Path(tempfile.gettempdir())/"mchorizon-uwp-oauth-20261205/uwp/mcp/target"
    batch=output/"test.cmd"
    batch.write_text("\n".join([
        "@echo off",
        'call "C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\Common7\\Tools\\VsDevCmd.bat" -host_arch=x64 -arch=x64 >nul',
        f'cl.exe /nologo /std:c++17 /EHsc /MD /O1 /c /I"{native}" /Fo"{native / "fixture.obj"}" "{native / "fixture.cpp"}"',
        "if errorlevel 1 exit /b %errorlevel%",
        f'lib.exe /nologo /out:"{native / "scoped_play_native_fixture.lib"}" "{native / "fixture.obj"}"',
        "if errorlevel 1 exit /b %errorlevel%",
        'set "CARGO_HOME=C:\\dev\\tools\\mchorizon-rust\\cargo"',
        'set "RUSTUP_HOME=C:\\dev\\tools\\mchorizon-rust\\rustup"',
        f'set "CARGO_TARGET_DIR={target}"',
        f'"C:\\dev\\tools\\mchorizon-rust\\cargo\\bin\\cargo.exe" +1.99.1-x86_64-pc-windows-msvc test --features uwp-account --manifest-path "{output / "Cargo.toml"}" --offline --locked --jobs 1 -- --test-threads=1',
        "exit /b %errorlevel%",""
    ]),encoding="ascii")
    result=subprocess.run([os.environ.get("COMSPEC","cmd.exe"),"/d","/c",str(batch)],cwd=output,capture_output=True,text=True,timeout=60)
    (output/"runtime-tests.log").write_text(result.stdout+result.stderr,encoding="utf-8")
    report={"kind":"actual isolated Rust backend + adapter/preparation + frozen C++ queue host fixture","exit_code":result.returncode,
            "native_checkpoint":str(checkpoint),"native_queue_sha256":frozen,"one_job":True,"offline_locked":True,
            "source_hashes":{name:sha(root/"uwp/game-bridge/src"/name) for name in inputs},
            "limits":["Controlled dispatcher and memory-only prompt/publisher; no real WinRT/XAML/engine",
                      "Native C ABI shim uses the exact frozen queue but does not execute production XamlShell wrappers",
                      "No production module declaration, route, flag, host import replacement or deployment",
                      "Fixture-qualified static-string authorization owner; production retirement qualification is separate"],
            "hashes":{str(path.relative_to(output)):sha(path) for path in output.rglob("*") if path.is_file()}}
    (output/"receipt.json").write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")
    print(json.dumps({"fixture":str(output),"exit_code":result.returncode,"receipt_sha256":sha(output/"receipt.json")}))
    if result.returncode:
        print(result.stdout+result.stderr)
        raise SystemExit(result.returncode)


if __name__=="__main__":
    main()
