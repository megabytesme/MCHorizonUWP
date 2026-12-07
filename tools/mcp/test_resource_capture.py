"""Bounded read-only native resolver/capture tests; no host link or device use."""
from pathlib import Path
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import tempfile


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def main():
    root = Path(__file__).resolve().parents[2]
    out = Path(tempfile.mkdtemp(prefix="horizon-resource-capture-"))
    spec = importlib.util.spec_from_file_location("source_blocks", root / "tools/mcp/test_scoped_play_native_lifetime.py")
    parser = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(parser)
    app = (root / "uwp/host/App.cpp").read_text(encoding="utf-8-sig")
    baseline = root.parent / "MCHorizonUWP-ops/launcher-read-parity-20261205/source-App.cpp"
    legacy = parser.block(baseline.read_text(encoding="utf-8-sig"), "static Platform::String^ resolve_resources(")
    current = parser.block(app, "static Platform::String^ resolve_resources(")
    capture = parser.block(app, "static horizon_uwp::resource_capture::Result capture_resource_roots(")
    assert app.count("resolve_resources(local_path);") == 2, "Actual launch callers must share the same resolver"
    combined = legacy.replace("resolve_resources(", "legacy_resolve_resources(", 1) + "\n" + current + "\n" + capture
    (out / "ResourceCaptureSource.raw.inc").write_text(combined)
    adapted = combined.replace("Platform::String^", "Text").replace("throw ref new Platform::FailureException();", "throw Platform::FailureException();")
    adapted, allocations = re.subn(r'ref new Platform::String\((L"(?:\\.|[^"\\])*")\)', r'std::make_shared<Platform::String>(\1)', adapted)
    assert allocations == 9 and "ref new" not in adapted, "Review C++/CX adaptations"
    (out / "ResourceCaptureSource.inc").write_text(adapted)
    for name in ["McpResourceCapture.h", "McpResourceCaptureTest.cpp"]:
        shutil.copyfile(root / "uwp/host" / name, out / name)
    batch = out / "test.cmd"
    batch.write_text("\n".join([
        "@echo off",
        'call "C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\Common7\\Tools\\VsDevCmd.bat" -host_arch=x64 -arch=x64 >nul',
        f'cl.exe /nologo /std:c++17 /EHsc /MD /O1 /Fe"{out / "test.exe"}" /Fo"{out / "test.obj"}" "{out / "McpResourceCaptureTest.cpp"}"',
        "if errorlevel 1 exit /b %errorlevel%",
        f'"{out / "test.exe"}"', "exit /b %errorlevel%", ""
    ]), encoding="ascii")
    result = subprocess.run([os.environ.get("COMSPEC", "cmd.exe"), "/d", "/c", str(batch)], cwd=out, capture_output=True, text=True, timeout=60)
    (out / "test.log").write_text(result.stdout + result.stderr)
    receipt = {"exit_code": result.returncode, "kind": "Actual resolver/capture body host tests with controlled read-only providers",
               "production_inputs": {str(path.relative_to(root)): sha(path) for path in [root / "uwp/host/App.cpp", root / "uwp/host/McpResourceCapture.h", root / "uwp/host/McpResourceCaptureTest.cpp", Path(__file__)]},
               "legacy_resolver_input": {"path": str(baseline), "sha256": sha(baseline)},
               "adaptations": ["Platform::String^ -> owned shared fake string", "9 literal string allocations -> make_shared", "2 Platform failure exceptions -> C++ fake"],
               "limits": ["Controlled package/file providers, not actual WinRT storage", "No full target link or runtime", "No readiness/version/pin/revision verdict or public ABI; accessor stays private/unwired"],
               "hashes": {str(p.relative_to(out)): sha(p) for p in out.rglob("*") if p.is_file()}}
    (out / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(out)
    print(result.stdout + result.stderr)
    print("receipt SHA256 " + sha(out / "receipt.json"))
    if result.returncode:
        raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
