param(
    [ValidateSet('x86', 'x64', 'arm64', 'arm')][string]$Architecture = 'x64',
    [string]$BridgeImportLibrary,
    [switch]$DynamicBridge
)

$ErrorActionPreference = 'Stop'
$machine = @{ x86 = 'X86'; x64 = 'X64'; arm64 = 'ARM64'; arm = 'ARM' }[$Architecture]
$objects = @('App.obj', 'Dx11Renderer.obj', 'CoreWindowEvents.obj', 'Srv.obj', 'Picker.obj')
$libraries = @('d3d11.lib', 'dxgi.lib')
if ($env:HORIZON_UWP_MCP) {
    $objects += @('McpListener.obj', 'McpEnrollment.obj', 'ProtectedTransaction.obj')
    $libraries += @($env:HORIZON_UWP_BEARSSL_LIB, 'ws2_32.lib', 'bcrypt.lib')
}
if ($env:HORIZON_UWP_DX12) { $libraries += 'd3d12.lib' }
if ($env:HORIZON_UWP_XAUDIO) { $objects += 'XAudioStream.obj'; $libraries += 'xaudio2.lib' }
if ($env:HORIZON_UWP_HTTP) { $objects += 'HttpBridge.obj' }
if ($env:HORIZON_UWP_ACCOUNT) {
    $objects += 'CredentialStore.obj'
    if ($env:HORIZON_UWP_XAML_SHELL) { $objects += 'XamlShell.obj' }
    else { $objects += 'NativeDialog.obj'; $libraries += @('d2d1.lib', 'dwrite.lib') }
}
if ($env:HORIZON_UWP_TOUCH_MOD) { $objects += 'Gyrometer.obj' }
if ($env:HORIZON_UWP_DEVICE_VIBRATION) { $objects += 'DeviceVibration.obj' }
if ($DynamicBridge) { $objects += 'BridgeLoader.obj' }
$objects += 'dead-import-sentinels.obj'
foreach ($object in $objects) {
    if (-not (Test-Path -LiteralPath $object -PathType Leaf)) { throw "Prebuilt host object is missing: $object" }
}
$bridge = $null
if (-not $DynamicBridge) {
    if (-not $BridgeImportLibrary) { throw 'Pass -BridgeImportLibrary or -DynamicBridge.' }
    $bridge = [IO.Path]::GetFullPath($BridgeImportLibrary)
    if (-not (Test-Path -LiteralPath $bridge -PathType Leaf)) { throw 'The Rust bridge import library is missing.' }
}
$hostDefinition = Join-Path $PSScriptRoot 'host-exports.def'
if ($env:HORIZON_UWP_MCP) {
    # The normal host does not compile the MCP-only entry points. Generate a
    # build-local definition so disabling MCP keeps the existing export set.
    $hostDefinition = Join-Path (Get-Location).Path 'host-exports-mcp.def'
    $definition = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'host-exports.def')
    $definition += "`r`nhorizon_uwp_mcp_launcher_submit`r`nhorizon_uwp_mcp_launcher_poll`r`nhorizon_uwp_mcp_launcher_cancel`r`nhorizon_uwp_mcp_launcher_invalidate`r`nhorizon_uwp_mcp_launcher_scoped_snapshot`r`nhorizon_uwp_mcp_launcher_scoped_action`r`nhorizon_uwp_mcp_launcher_scoped_poll`r`nhorizon_uwp_mcp_launcher_scoped_cancel`r`nhorizon_auth_state_read`r`nhorizon_auth_state_replace`r`nhorizon_auth_state_free`r`nhorizon_mcp_connection_attach_completion`r`n"
    $definition += "horizon_uwp_mcp_policy_changed`r`n"
    $definition += "horizon_uwp_preparation_context_push`r`nhorizon_uwp_preparation_context_pop`r`n"
    $definition += "horizon_uwp_continuation_context_borrow`r`nhorizon_uwp_continuation_context_push`r`nhorizon_uwp_continuation_context_pop`r`n"
    $definition += "horizon_uwp_preparation_context_borrow`r`nhorizon_uwp_dialog_choice_generation`r`nhorizon_uwp_dialog_choice_take`r`nhorizon_uwp_mcp_play_prompt_visit`r`nhorizon_uwp_mcp_play_choice_publish`r`n"
    $definition += "horizon_uwp_mcp_play_submit`r`nhorizon_uwp_mcp_play_poll`r`nhorizon_uwp_mcp_play_cancel`r`n"
    [IO.File]::WriteAllText($hostDefinition, $definition, [Text.Encoding]::ASCII)
}
$output = Join-Path (Get-Location).Path 'HorizonUWP.exe'
$map = "$output.map"
$importLibrary = Join-Path (Get-Location).Path 'HorizonUWPHost.lib'
$arguments = @('/NOLOGO', '/APPCONTAINER', '/SUBSYSTEM:WINDOWS', "/MACHINE:$machine", '/OPT:REF',
    '/NODEFAULTLIB:kernel32.lib', '/STACK:8388608', "/MAP:$map", "/OUT:$output",
    "/WINMD", '/WINMDFILE:HorizonUWP.winmd', "/DEF:$hostDefinition", "/IMPLIB:$importLibrary") + $objects + @('WindowsApp.lib', 'ntdll.lib') + $libraries
if ($bridge) { $arguments += @($bridge) }
if ($machine -eq 'X86') { $arguments += '/LARGEADDRESSAWARE' }
& link.exe @arguments
if ($LASTEXITCODE -ne 0) { throw "Prebuilt UWP host link failed (exit code $LASTEXITCODE)." }
if (-not (Test-Path -LiteralPath (Join-Path (Get-Location).Path 'HorizonUWP.winmd') -PathType Leaf)) {
    Remove-Item -LiteralPath $output -Force
    throw 'The prebuilt host did not emit its HorizonUWP activation metadata.'
}
if (Select-String -LiteralPath $map -Pattern 'dead-import-sentinels\.obj|forbidden_api' -Quiet) {
    Remove-Item -LiteralPath $output -Force
    throw 'The prebuilt UWP host uses a forbidden desktop API sentinel.'
}
$imports = (& dumpbin.exe /nologo /dependents $output) -join "`n"
if ($LASTEXITCODE -ne 0) {
    Remove-Item -LiteralPath $output -Force
    throw 'Failed to inspect prebuilt host DLL imports.'
}
if ($DynamicBridge) {
    if ($imports -match '(?i)horizon_uwp_game_bridge\.dll') {
        Remove-Item -LiteralPath $output -Force
        throw 'Dynamic-bridge host must not statically import horizon_uwp_game_bridge.dll.'
    }
} else {
    if ($imports -notmatch '(?i)horizon_uwp_game_bridge\.dll') {
        Remove-Item -LiteralPath $output -Force
        throw 'The prebuilt host does not import the versioned Rust game bridge.'
    }
}
Write-Host "Strict prebuilt UWP host link succeeded for $Architecture."
