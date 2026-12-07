param(
    [Parameter(Mandatory)][string]$ListenerLibrary,
    [Parameter(Mandatory)][string]$Address,
    [ValidateRange(1,65535)][int]$Port = 48447,
    [string]$TargetDirectory = 'C:\dev\personal\MCHorizonUWP-ops\mcp-host-test-target',
    [string]$CargoHome = 'C:\dev\tools\mchorizon-rust\cargo',
    [string]$RustHome = 'C:\dev\tools\mchorizon-rust\rustup',
    [string]$VcVars = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat'
)
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'Run this fixture in PowerShell 7.' }
$cargo = Join-Path $RustHome 'toolchains\1.99.1-x86_64-pc-windows-msvc\bin\cargo.exe'
$fixture = Join-Path $PSScriptRoot 'tls-rust-fixture\Cargo.toml'
foreach ($path in @($cargo, $fixture, $VcVars, $ListenerLibrary)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Required fixture input missing: $path" }
}
if (@($cargo,$fixture,$VcVars,$TargetDirectory,$CargoHome,$RustHome) | Where-Object { $_ -match '[%"\r\n]' }) { throw 'Unsupported build path characters.' }
$env:CARGO_HOME = $CargoHome; $env:RUSTUP_HOME = $RustHome; $env:CARGO_TARGET_DIR = $TargetDirectory
$cmd = 'call "{0}" x64 >nul && "{1}" build --locked --offline --manifest-path "{2}" -j 1' -f $VcVars, $cargo, $fixture
& cmd.exe /d /c $cmd
if ($LASTEXITCODE -ne 0) { throw "Rust fixture build failed: $LASTEXITCODE" }
$framework = Get-AppxPackage Microsoft.VCLibs.140.00 | Where-Object Architecture -eq X64 | Select-Object -First 1
if ($framework) { $env:PATH = $framework.InstallLocation + ';' + $env:PATH }
Add-Type -Path (Join-Path $PSScriptRoot 'TlsRustFixtureTest.cs')
[TlsRustFixtureTest]::Run([IO.Path]::GetFullPath($ListenerLibrary),
    [IO.Path]::GetFullPath((Join-Path $TargetDirectory 'debug\mcp_tls_rust_fixture.dll')), $Address, [uint16]$Port)
