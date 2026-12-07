param([string]$VcVars = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat')
$ErrorActionPreference = 'Stop'
$source = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\..\uwp\pregame\host\XamlShell.cpp') -Raw
$match = [regex]::Match($source, '(?s)bool mcp_valid_saved_world_name\(const std::wstring& name\) \{.*?\r?\n\}')
if (-not $match.Success) { throw 'Launcher world-name validator not found.' }
$dir = Join-Path ([IO.Path]::GetTempPath()) ('mcp-world-name-test-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
$test = @'
#include <string>
#include <cassert>
VALIDATOR
int main() {
    assert(mcp_valid_saved_world_name(L"World One"));
    assert(mcp_valid_saved_world_name(L"Fixture_123"));
    assert(!mcp_valid_saved_world_name(L""));
    assert(!mcp_valid_saved_world_name(L"."));
    assert(!mcp_valid_saved_world_name(L".."));
    assert(!mcp_valid_saved_world_name(L"a/../b"));
    assert(!mcp_valid_saved_world_name(L"a\\b"));
    assert(!mcp_valid_saved_world_name(L"C:world"));
    assert(!mcp_valid_saved_world_name(L"world*"));
    assert(!mcp_valid_saved_world_name(L"world?"));
    assert(!mcp_valid_saved_world_name(L"world."));
    assert(!mcp_valid_saved_world_name(L"world "));
    assert(!mcp_valid_saved_world_name(std::wstring(L"x\0y", 3)));
}
'@
[IO.File]::WriteAllText((Join-Path $dir 'test.cpp'), $test.Replace('VALIDATOR', $match.Value), [Text.UTF8Encoding]::new($false))
$command = 'call "{0}" x64 >nul && cl /nologo /std:c++17 /EHsc /Fo"{1}\test.obj" /Fe"{1}\test.exe" "{1}\test.cpp" && "{1}\test.exe"' -f $VcVars, $dir
& cmd.exe /d /c $command
$code = $LASTEXITCODE
Write-Output "World name test directory: $dir; exit: $code"
if ($code) { throw 'Launcher world-name validation failed.' }
