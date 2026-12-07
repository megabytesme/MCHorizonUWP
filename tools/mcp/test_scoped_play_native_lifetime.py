"""Run source-derived native Play callbacks with real PPL and a controlled dispatcher.

This is a headless x64 host contract test, not a WinRT or packaged UWP run.
The receipt records the exact source, extracted bodies, and explicit adaptations.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def block(source: str, marker: str) -> str:
    start = source.index(marker)
    if marker.startswith("static "):
        signature = re.search(r"\)\s*(?:noexcept\s*)?\{", source[start:])
        if not signature:
            raise ValueError(f"Native function signature not found: {marker}")
        opening = start + signature.end() - 1
    else:
        opening = source.index("{", start)
    depth, state, escaped, index = 0, "code", False, opening
    while index < len(source):
        char, following = source[index], source[index:index + 2]
        if state == "line":
            if char == "\n":
                state = "code"
        elif state == "comment":
            if following == "*/":
                state, index = "code", index + 1
        elif state in ("'", '"'):
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif char == state:
                state = "code"
        elif following in ("//", "/*"):
            state, index = ("line" if following == "//" else "comment"), index + 1
        elif char in ("'", '"'):
            state = char
        elif char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return source[start:index + 1]
        index += 1
    raise ValueError(f"Unbalanced native source: {marker}")


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--vsdevcmd", type=Path, default=Path(
        r"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat"))
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    output = args.output.resolve() if args.output else Path(tempfile.mkdtemp(prefix="horizon-play-native-source-"))
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        raise ValueError("Use an empty output directory to preserve previous test evidence")
    inputs = output / "inputs"
    inputs.mkdir()
    source_files = ["uwp/host/App.cpp", "uwp/pregame/host/XamlShell.cpp",
                    "uwp/pregame/host/McpPreparationFlow.h", "uwp/pregame/host/McpPlayHandoff.h",
                    "uwp/pregame/host/McpPreparationFlowTest.cpp", "uwp/pregame/host/McpPreparationFlowPeerTest.cpp",
                    "uwp/pregame/host/McpPlayNativeSourceTest.cpp", "uwp/pregame/host/McpScopedPlayJobs.h"]
    for name in source_files:
        shutil.copyfile(root / name, inputs / Path(name).name)
    baseline = (inputs / "McpPreparationFlowTest.cpp").read_text(encoding="utf-8-sig")
    if baseline.count("int main() {") != 1:
        raise ValueError("Baseline test entry changed; review the test composition")
    (inputs / "McpPreparationFlowBaseline.inc").write_text(
        baseline.replace("int main() {", "static void preparation_flow_regression_main() {"), encoding="utf-8")
    app = (inputs / "App.cpp").read_text(encoding="utf-8-sig")
    shell = (inputs / "XamlShell.cpp").read_text(encoding="utf-8-sig")
    lifetime = block(app, "struct ScopedPlayLifetime") + ";"
    report = block(app, "static void report_play_failure(")
    close = block(app, "static void close_game_process(")
    close_signature = close[:re.search(r"\)\s*\{", close).end() - 1]
    scoped_close = close_signature + "{\n" + block(close, "if(play)") + '\nthrow std::logic_error("Local close branch is outside this fixture");\n}'
    finish = block(app, "static void finish_game_in_primary_view(")
    dispatch = block(app, "static void finish_scoped_game(")
    launch = 'static void source_dispatch_play(horizon_mcp_preparation::Flow preparation,horizon_mcp_preparation::compound::Owner play) {\nint handoff=1;\n' + block(shell, "if(handoff==1)") + "\n}"
    prompt_visit = block(shell, 'extern "C" int __cdecl horizon_uwp_mcp_play_prompt_visit(')
    prompt_publish = block(shell, 'extern "C" int __cdecl horizon_uwp_mcp_play_choice_publish(')
    queue = block(shell, 'McpScopedPlayJobs& mcp_scoped_play_jobs()')
    submit = block(shell, 'extern "C" uint64_t __cdecl horizon_uwp_mcp_play_submit(')
    poll = block(shell, 'extern "C" int32_t __cdecl horizon_uwp_mcp_play_poll(')
    cancel = block(shell, 'extern "C" int32_t __cdecl horizon_uwp_mcp_play_cancel(')
    extracted = "\n\n".join([lifetime, report, scoped_close, finish, dispatch, launch, prompt_visit, prompt_publish, queue, submit, poll, cancel])
    expected_refs = 4  # finish fallback, terminal/prepared dispatcher, submit dispatcher
    if extracted.count("ref new ") != expected_refs or extracted.count("Platform::Exception^") != 1 or extracted.count("IAsyncAction^") != 1:
        raise ValueError("Source adaptation counts changed; review the actual callback bodies")
    adapted = extracted.replace("ref new ", "new ").replace("Platform::Exception^", "const FakePlatformException&").replace("IAsyncAction^", "Concurrency::task_completion_event<void>")
    (inputs / "AppScopedPlaySource.raw.inc").write_text(extracted, encoding="utf-8")
    (inputs / "AppScopedPlaySource.inc").write_text(adapted, encoding="utf-8")
    executable = output / "McpPlayNativeSourceTest.exe"
    object_directory = str(output) + os.sep * 2  # Preserve the closing quote through cl's argv parser.
    batch = output / "test.cmd"
    batch.write_text("\n".join([
        "@echo off", f'call "{args.vsdevcmd}" -host_arch=x64 -arch=x64 >nul',
        f'cl.exe /nologo /MP /std:c++17 /EHsc /MD /Od /Fe"{executable}" /Fo"{object_directory}" "{inputs / "McpPlayNativeSourceTest.cpp"}" "{inputs / "McpPreparationFlowPeerTest.cpp"}"',
        "if errorlevel 1 exit /b %errorlevel%", f'"{executable}"', "exit /b %errorlevel%", ""
    ]), encoding="ascii")
    result = subprocess.run([os.environ.get("COMSPEC", "cmd.exe"), "/d", "/c", str(batch)], cwd=output,
                            capture_output=True, text=True, timeout=120)
    (output / "test.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    receipt = {
        "kind": "source-derived native callback / real PPL contract", "exit_code": result.returncode,
        "adaptations": ["WinRT ref-new delegates use native fake-dispatcher ownership (4 replacements)",
                        "WinRT exception handle uses a native fixture exception type (1 replacement)",
                        "WinRT IAsyncAction handle uses the fake dispatcher's real PPL completion event (1 replacement)",
                        "Local close-game branch omitted; scoped branch is extracted verbatim",
                        "Existing baseline test main becomes a named void entry for composition"],
        "limits": ["No real CoreDispatcher, WinRT operation, XAML window, renderer or engine",
                   "Authority ABI is the existing native test mock, not a linked Rust bridge",
                   "No scope flag or production source is changed by this test",
                   "PPL terminal .then allocation failure is not deterministically injected"],
        "hashes": {str(path.relative_to(output)): sha(path) for path in sorted(output.rglob("*")) if path.is_file()},
    }
    (output / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"fixture": str(output), "exit_code": result.returncode, "receipt_sha256": sha(output / "receipt.json")}))
    if result.returncode:
        print(result.stdout + result.stderr)
        raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
