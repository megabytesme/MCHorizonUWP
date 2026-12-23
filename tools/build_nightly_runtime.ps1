param(
    [Parameter(Mandatory)][string]$Source,
    [Parameter(Mandatory)][string]$Output,
    [Parameter(Mandatory)][string]$TargetDirectory,
    [ValidateSet('x64', 'x86', 'arm64', 'arm')][string]$Architecture = 'x64',
    [ValidatePattern('^[0-9]+\.[0-9]+\.[0-9]+$')][string]$PatchVersion = '0.1.7',
    [ValidatePattern('^[0-9]+\.[0-9]+\.[0-9]+$')][string]$ClientVersion = '0.1.8',
    [ValidatePattern('^[0-9a-f]{40}$')][string]$UpstreamCommit = '0b14f8acfd97fa2c750e42795249dcc981178ca4',
    [string[]]$AdditionalFeatures = @(),
    [ValidateRange(1, 256)][int]$Jobs = [Environment]::ProcessorCount,
    [string]$PreparedRustSource,
    [string]$ToolchainDirectory,
    [string]$BridgeArchiveDirectory,
    [switch]$Check,
    [switch]$NativeMods,
    [switch]$WithBridge,
    [string]$VcRootOverride,
    [string]$LlvmBinOverride
)

$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath $Source).Path
$output = [IO.Path]::GetFullPath($Output)
$targetDirectory = [IO.Path]::GetFullPath($TargetDirectory)
$kit = Join-Path $source "uwp/host/prebuilt/$Architecture"
$targets = @{
    x64 = 'x86_64-uwp-windows-msvc'
    x86 = 'i686-uwp-windows-msvc'
    arm64 = 'aarch64-uwp-windows-msvc'
    arm = 'thumbv7a-uwp-windows-msvc'
}
$target = $targets[$Architecture]
$targetKey = $target.Replace('-', '_')
$buildId = "mchorizonuwp-$ClientVersion-patch-$PatchVersion-$Architecture-$UpstreamCommit"
$toolchain = '1.99.1-x86_64-pc-windows-msvc'
$programX86 = [Environment]::GetFolderPath('ProgramFilesX86')
$vcRoot = if ($VcRootOverride) { (Resolve-Path -LiteralPath $VcRootOverride).Path } else { Join-Path $programX86 'Microsoft Visual Studio/2022/BuildTools/VC' }
$vc = Join-Path $vcRoot 'Tools/MSVC/14.44.35207'
$sdk = Join-Path $programX86 'Windows Kits/10'
$sdkVersion = '10.0.19041.0'
$llvm = if ($LlvmBinOverride) { (Resolve-Path -LiteralPath $LlvmBinOverride).Path } else { Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'LLVM/bin' }
$sysroot = (& rustup run $toolchain rustc --print sysroot)
if ($LASTEXITCODE) { throw "Rust $toolchain is unavailable." }
$lld = Join-Path $sysroot 'lib/rustlib/x86_64-pc-windows-msvc/bin/rust-lld.exe'

foreach ($inputPath in @(
    "$source/uwp/game-bridge/Cargo.lock", "$kit/HorizonUWP.exe", "$kit/HorizonUWPHost.lib",
    "$kit/dead-import-sentinels.obj", "$kit/link/libcmt.lib", "$kit/link/tls_index.obj",
    "$vc/lib/$Architecture/store/vcruntime.lib", "$sdk/Lib/$sdkVersion/um/$Architecture/WindowsApp.lib",
    "$llvm/clang.exe", "$llvm/llvm-lib.exe", $lld
)) {
    if (-not (Test-Path -LiteralPath $inputPath -PathType Leaf)) { throw "Missing build input: $inputPath" }
}
$features = @(
    'uwp-dx11-renderer', 'uwp-dx12-renderer', 'native-touch-mod', 'native-device-vibration-mod',
    'uwp-audio', 'uwp-https', 'uwp-controller', 'xaml-shell'
) + $AdditionalFeatures
if ($features.Where({ $_ -cnotmatch '^[a-z][a-z0-9-]+$' })) { throw 'A Cargo feature name is invalid.' }
$nativeModsRecord = $null
$buildBridge = -not $NativeMods -or $WithBridge
if ($WithBridge -and -not $NativeMods) { throw 'Use -WithBridge with -NativeMods.' }
if ($buildBridge) {
    $mcpEnabled = ($features -ccontains 'mcp') -or ($features -ccontains 'mcp-input-test')
    & "$source/uwp/host/check-bridge-imports.ps1" -HostExecutable "$kit/HorizonUWP.exe" `
        -Dumpbin "$vc/bin/Hostx64/x64/dumpbin.exe" -Mcp:$mcpEnabled
}
if ($BridgeArchiveDirectory -and ($Check -or $NativeMods)) {
    throw 'An alternate archive directory requires a bridge-only release build.'
}
if ($NativeMods) {
    if ($Architecture -eq 'arm' -or ($AdditionalFeatures.Count -and -not $buildBridge)) {
        throw 'Optional native mods require x64, x86 or ARM64. Bridge features require -WithBridge.'
    }
    $nativeRecordPath = "$source/uwp/game-bridge/packaged-native/build-record.json"
    $nativeModsRecord = Get-Content -Raw -LiteralPath $nativeRecordPath | ConvertFrom-Json
    $lockHash = (Get-FileHash -LiteralPath "$source/uwp/game-bridge/Cargo.lock").Hash.ToLowerInvariant()
    if ($nativeModsRecord.game_build_id -cne $buildId -or $nativeModsRecord.rust_target -cne $target -or
        $nativeModsRecord.cargo_lock_sha256 -cne $lockHash -or -not $nativeModsRecord.mods.Count) {
        throw 'Stage native mod projects for this precise build and architecture before compiling.'
    }
    foreach ($mod in $nativeModsRecord.mods) {
        $id = $mod.id
        if ($id -cnotmatch '^[a-z0-9_]{1,64}$' -or $mod.cargo_package -cne ('horizon-uwp-native-' + $id.Replace('_', '-')) -or
            $mod.static_library -cne "horizon_uwp_mod_$id.lib" -or $mod.dll -cne "horizon_uwp_mod_$id.dll") {
            throw 'Unexpected staged native mod build output.'
        }
    }
}
$arguments = @("+$toolchain")
$wasmConfig = '.cargo/wasmtime-uwp.toml'
if (Test-Path -LiteralPath (Join-Path $source $wasmConfig) -PathType Leaf) {
    $arguments += @('--config', $wasmConfig)
} elseif ($features -contains 'uwp-wasm') {
    throw 'Stage the pinned Wasmtime source and bridge lockfile before building with uwp-wasm.'
}
if ($Architecture -eq 'arm') {
    if (-not $env:HORIZON_DX11_FL91_WAIT_GETDATA_FLUSH) {
        $env:HORIZON_DX11_FL91_WAIT_GETDATA_FLUSH = '1'
    }
    $armConfig = if (Test-Path -LiteralPath (Join-Path $source 'uwp/arm32-deps/Cargo.nightly-native-tls.lock')) {
        '.local/arm32-windows-sys/patches-native-tls.toml'
    } else { '.local/arm32-windows-sys/patches-offline-arm32.toml' }
    if (-not (Test-Path -LiteralPath (Join-Path $source $armConfig) -PathType Leaf)) {
        throw 'Prepare the ARM32 overrides and matching bridge Cargo.lock in a private ARM32 source snapshot first.'
    }
    $arguments += @('--config', $armConfig)
}
$command = if ($Check) { 'check' } elseif ($BridgeArchiveDirectory) { 'rustc' } else { 'build' }
$arguments += @($command, '--locked', '--offline', '--manifest-path', 'uwp/game-bridge/Cargo.toml',
    '-Z', 'build-std=std,panic_abort', '--target', $target,
    '--release', '--target-dir', $targetDirectory)
if ($NativeMods) {
    foreach ($mod in $nativeModsRecord.mods) { $arguments += @('-p', $mod.cargo_package) }
}
if ($buildBridge) {
    if ($NativeMods) { $arguments += @('-p', 'horizon-uwp-game-bridge') }
    $bridgeFeatures = if ($NativeMods) { $features.ForEach({ "horizon-uwp-game-bridge/$_" }) } else { $features }
    $arguments += @('--features', ($bridgeFeatures -join ','))
}

$null = New-Item -ItemType Directory -Force -Path $output, "$output/temp"
$stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss')
$archiveOutput = $null
if ($BridgeArchiveDirectory) {
    $archiveOutput = Join-Path ([IO.Path]::GetFullPath($BridgeArchiveDirectory)) "bridge-$Architecture-$stamp"
    $null = New-Item -ItemType Directory -Path $archiveOutput
    $arguments += @('--', '-o', (Join-Path $archiveOutput 'bridge.lib'))
}
$log = Join-Path $output "cargo-$command-$stamp.log"
$rustSource = if ($PreparedRustSource) { (Resolve-Path -LiteralPath $PreparedRustSource).Path } else { Join-Path $output 'rust-src' }
if (-not (Test-Path -LiteralPath "$rustSource/library/Cargo.toml" -PathType Leaf)) {
    & "$source/uwp/rust-std/prepare-source.ps1" -Destination $rustSource -Toolchain $toolchain
}
# An installed, unpatched rust-src also contains library/Cargo.toml. Reject it
# before an expensive build: it can compile but imports forbidden desktop APIs.
$uwpSourceChecks = @(
    @{ Path = 'library/std/src/sys/stdio/mod.rs'; Pattern = 'target_vendor = "uwp"' },
    @{ Path = 'library/std/src/sys/fs/windows.rs'; Pattern = 'fn open_uwp' },
    @{ Path = 'library/std/src/sys/pal/windows/compat.rs'; Pattern = 'UWP cannot query arbitrary loaded modules' },
    @{ Path = 'library/std/src/sys/env/uwp.rs'; Pattern = 'Process-local environment' }
)
foreach ($sourceCheck in $uwpSourceChecks) {
    $path = Join-Path $rustSource $sourceCheck.Path
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or
        -not (Select-String -LiteralPath $path -SimpleMatch $sourceCheck.Pattern -Quiet)) {
        throw "Prepared Rust source is missing the UWP patch marker in $($sourceCheck.Path); use uwp/rust-std/prepare-source.ps1."
    }
}
$env:TEMP = "$output/temp"
$env:TMP = $env:TEMP
$env:PATH = "$llvm;$sdk/bin/$sdkVersion/x64;$env:PATH"
$headers = @('ucrt', 'um', 'shared', 'winrt', 'cppwinrt') | ForEach-Object { "$sdk/Include/$sdkVersion/$_" }
$env:INCLUDE = (@("$vc/include") + $headers) -join ';'
$env:LIB = "$vc/lib/x64;$sdk/Lib/$sdkVersion/ucrt/x64;$sdk/Lib/$sdkVersion/um/x64"
$env:VCINSTALLDIR = "$vcRoot\"
$env:VCToolsInstallDir = "$vc\"
$env:WindowsSdkDir = "$sdk\"
$env:WindowsSDKVersion = "$sdkVersion\"
$env:UniversalCRTSdkDir = "$sdk\"
$env:UCRTVersion = $sdkVersion
$env:CC_x86_64_pc_windows_msvc = "$llvm/clang.exe"
$env:AR_x86_64_pc_windows_msvc = "$llvm/llvm-lib.exe"
$env:CFLAGS_x86_64_pc_windows_msvc = '-DWINAPI_FAMILY=WINAPI_FAMILY_DESKTOP_APP'
[Environment]::SetEnvironmentVariable("CC_${targetKey}", "$llvm/clang.exe")
[Environment]::SetEnvironmentVariable("AR_${targetKey}", "$llvm/llvm-lib.exe")
[Environment]::SetEnvironmentVariable("CFLAGS_${targetKey}", '-DWINAPI_FAMILY=WINAPI_FAMILY_APP')
$linkerDirectory = if ($ToolchainDirectory) { (Resolve-Path -LiteralPath $ToolchainDirectory).Path } else { $output }
$hostLink = Join-Path $linkerDirectory 'lld-host.cmd'
$uwpLink = Join-Path $linkerDirectory 'lld-uwp.cmd'
$hostFlags = "`"/LIBPATH:$vc/lib/x64`" `"/LIBPATH:$sdk/Lib/$sdkVersion/ucrt/x64`" `"/LIBPATH:$sdk/Lib/$sdkVersion/um/x64`""
$uwpFlags = "/APPCONTAINER /NODEFAULTLIB:kernel32.lib `"/LIBPATH:$kit/link`" `"/LIBPATH:$vc/lib/$Architecture/store`" `"/LIBPATH:$vc/lib/$Architecture`" `"/LIBPATH:$sdk/Lib/$sdkVersion/ucrt/$Architecture`" `"/LIBPATH:$sdk/Lib/$sdkVersion/um/$Architecture`""
$hostScript = @('@echo off', 'setlocal DisableDelayedExpansion', "`"$lld`" -flavor link /NOLOGO $hostFlags %*", 'exit /b %ERRORLEVEL%')
$uwpScript = @('@echo off', 'setlocal DisableDelayedExpansion', "`"$lld`" -flavor link /NOLOGO $uwpFlags %*", 'exit /b %ERRORLEVEL%')
if ($ToolchainDirectory) {
    if ((Get-Content -LiteralPath $hostLink) -join "`n" -ne ($hostScript -join "`n") -or
        (Get-Content -LiteralPath $uwpLink) -join "`n" -ne ($uwpScript -join "`n")) {
        throw 'The existing linker commands do not match this source and target.'
    }
} else {
    $hostScript | Set-Content -Encoding ascii -LiteralPath $hostLink
    $uwpScript | Set-Content -Encoding ascii -LiteralPath $uwpLink
}
$env:CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_LINKER = $hostLink
[Environment]::SetEnvironmentVariable("CARGO_TARGET_$($targetKey.ToUpperInvariant())_LINKER", $uwpLink)
$env:CARGO_BUILD_JOBS = [string]$Jobs
$env:RUSTC_BOOTSTRAP = '1'
$env:__CARGO_TEST_CHANNEL_OVERRIDE_DO_NOT_USE_THIS = 'nightly'
$env:__CARGO_TESTS_ONLY_SRC_ROOT = Join-Path $rustSource 'library'
$date = switch ($UpstreamCommit) {
    '0b14f8acfd97fa2c750e42795249dcc981178ca4' { '2026-11-18' }
    '0a875da91dbb0fdcb7ba8c42c11341aa229af51a' { '2026-11-20' }
    'c666da0ce8ba97d5542e9d321d40f9df10455e29' { '2026-12-20' }
    '02ad9d395efdaf57fb65793063ca027f51be1ee9' { '2026-12-23' }
    default { throw 'Choose an upstream commit pinned by this development script.' }
}
$shortCommit = $UpstreamCommit.Substring(0, 7)
$env:HORIZON_VERSION = "nightly-$date-$shortCommit"
$env:HORIZON_NIGHTLY = "$date $shortCommit"
$env:HORIZON_UPSTREAM_COMMIT = $UpstreamCommit
$env:HORIZON_UWP_PORT_REF = "client-v$ClientVersion"
$env:HORIZON_GAME_BUILD_ID = $buildId
$env:HORIZON_UWP_XAML_SHELL = '1'

$record = [ordered]@{
    source = $source
    target = $target
    build_id = $env:HORIZON_GAME_BUILD_ID
    cargo_arguments = $arguments
    cargo_log = $log
}
$recordPath = Join-Path $output "build-$command-$stamp.json"
$record | ConvertTo-Json | Set-Content -LiteralPath $recordPath -Encoding utf8
Push-Location -LiteralPath $source
try {
    $ErrorActionPreference = 'Continue'
    try { & cargo @arguments *> $log; $code = $LASTEXITCODE } finally { $ErrorActionPreference = 'Stop' }
    if ($code) {
        Get-Content -LiteralPath $log -Tail 80 | Write-Host
        throw "Cargo exited with $code. See $log"
    }
    if (-not $Check -and $buildBridge) {
        $bridge = Join-Path $output 'horizon_uwp_game_bridge.dll'
        $library = Join-Path $targetDirectory "$target/release/horizon_uwp_game_bridge.lib"
        if ($archiveOutput) {
            $archives = @(Get-ChildItem -LiteralPath $archiveOutput -Filter 'horizon_uwp_game_bridge-*.lib' -File)
            if ($archives.Count -ne 1) { throw "Expected one game bridge archive in $archiveOutput." }
            $library = $archives[0].FullName
        }
        & "$source/uwp/host/strict-bridge-link.ps1" -Architecture $Architecture -RustLibrary $library -HostKit $kit `
            -MsvcToolsetRoot $vc -SdkRoot $sdk -RustLld $lld -SentinelObject "$kit/dead-import-sentinels.obj" -Output $bridge -Mcp:$mcpEnabled
        $record.bridge_archive = $library
        $record.bridge_sha256 = (Get-FileHash -LiteralPath $bridge).Hash.ToLowerInvariant()
    }
    if (-not $Check -and $NativeMods) {
        $hashes = [ordered]@{}
        foreach ($mod in $nativeModsRecord.mods) {
            $library = Join-Path $targetDirectory "$target/release/$($mod.static_library)"
            $dll = Join-Path $output $mod.dll
            & "$source/uwp/host/strict-bridge-link.ps1" -Architecture $Architecture -RustLibrary $library -HostKit $kit `
                -MsvcToolsetRoot $vc -SdkRoot $sdk -RustLld $lld -SentinelObject "$kit/dead-import-sentinels.obj" -Output $dll -NativeMod
            $hashes[$mod.dll] = (Get-FileHash -LiteralPath $dll).Hash.ToLowerInvariant()
        }
        $record.native_dlls_sha256 = $hashes
    }
    $record.result = 'passed'
} finally {
    Pop-Location
    $record | ConvertTo-Json | Set-Content -LiteralPath $recordPath -Encoding utf8
}
$record | ConvertTo-Json
