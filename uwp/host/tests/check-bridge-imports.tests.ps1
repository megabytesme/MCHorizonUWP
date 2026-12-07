param(
    [string]$Checker = (Join-Path $PSScriptRoot '..\check-bridge-imports.ps1')
)
$ErrorActionPreference = 'Stop'
$temporary = Join-Path ([IO.Path]::GetTempPath()) ('MCHorizonImportCheckerTests-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temporary | Out-Null
$fakeDumpbin = Join-Path $temporary 'dumpbin.ps1'
$fixture = Join-Path $temporary 'imports.txt'
$previousFixture = $env:MCHORIZON_IMPORT_CHECKER_FIXTURE
$previousExit = $env:MCHORIZON_IMPORT_CHECKER_EXIT
$previousLastExit = $global:LASTEXITCODE
@'
Get-Content -LiteralPath $env:MCHORIZON_IMPORT_CHECKER_FIXTURE
$global:LASTEXITCODE = [int]$env:MCHORIZON_IMPORT_CHECKER_EXIT
'@ | Set-Content -LiteralPath $fakeDumpbin -Encoding ASCII
$env:MCHORIZON_IMPORT_CHECKER_FIXTURE = $fixture
$script:passed = 0
function Check-Case([string]$Name, [string[]]$Names, [bool]$Mcp, [bool]$Accept, [bool]$Dll = $true, [int]$Exit = 0) {
    $lines = @('Dump of file fixture.exe')
    if ($Dll) { $lines += '    horizon_uwp_game_bridge.dll' }
    $lines += @($Names | ForEach-Object { '                 1 ' + $_ })
    $lines | Set-Content -LiteralPath $fixture -Encoding ASCII
    $env:MCHORIZON_IMPORT_CHECKER_EXIT = [string]$Exit
    $failure = $null
    try { & $Checker -HostExecutable 'fixture.exe' -Dumpbin $fakeDumpbin -Mcp:$Mcp }
    catch { $failure = $_ }
    if (($null -eq $failure) -ne $Accept) {
        throw "Case '$Name' expected accept=$Accept; actual failure: $failure"
    }
    if ($failure) {
        $expectedMessage = if ($Exit -ne 0) { 'Unable to inspect host bridge imports' }
            elseif (-not $Dll) { 'Host does not import the expected game bridge DLL' }
            else { 'Host MCP imports do not match the selected bridge features' }
        if (-not $failure.Exception.Message.StartsWith($expectedMessage)) {
            throw "Case '$Name' failed for an unexpected reason: $failure"
        }
    }
    $script:passed++
    Write-Output "PASS $Name"
}
try {
    $common = @('horizon_uwp_mcp_connection', 'horizon_uwp_mcp_oauth_ready', 'horizon_uwp_mcp_revoke')
    $legacy = 'horizon_uwp_mcp_activate'
    $checked = 'horizon_uwp_mcp_activate_checked'
    Check-Case 'legacy activation' ($common + $legacy) $true $true
    Check-Case 'checked activation' ($common + $checked) $true $true
    Check-Case 'both activation versions' ($common + $legacy + $checked) $true $true
    Check-Case 'x86 legacy names' (@($common + $legacy | ForEach-Object { '_' + $_ })) $true $true
    Check-Case 'x86 checked names' (@($common + $checked | ForEach-Object { '_' + $_ })) $true $true
    Check-Case 'missing activation' $common $true $false
    foreach ($missing in $common) {
        Check-Case "missing $missing" (@($common | Where-Object { $_ -ne $missing }) + $checked) $true $false
    }
    Check-Case 'duplicate common cannot replace missing common' (@($common[0], $common[0], $common[1]) + $checked) $true $false
    Check-Case 'activation suffix cannot satisfy activation' ($common + ($checked + '_extra')) $true $false
    Check-Case 'common suffix cannot satisfy common' (@(($common[0] + '_extra'), $common[1], $common[2]) + $checked) $true $false
    Check-Case 'unknown MCP imports cannot satisfy MCP requirements' @('horizon_uwp_mcp_future') $true $false
    Check-Case 'non MCP ordinary bridge' @('horizon_uwp_prepare', 'horizon_uwp_run_prepared') $false $true
    Check-Case 'non MCP legacy imports rejected' ($common + $legacy) $false $false
    Check-Case 'non MCP checked imports rejected' ($common + $checked) $false $false
    Check-Case 'non MCP partial common rejected' @($common[0]) $false $false
    Check-Case 'non MCP unknown import rejected' @('horizon_uwp_mcp_future') $false $false
    Check-Case 'non MCP x86 continuation rejected' @('_horizon_uwp_mcp_continuation_capture') $false $false
    Check-Case 'missing bridge DLL rejected' ($common + $checked) $true $false $false
    Check-Case 'dumpbin error rejected' ($common + $checked) $true $false $true 7
    Write-Output "PASS $script:passed checker cases"
}
finally {
    $env:MCHORIZON_IMPORT_CHECKER_FIXTURE = $previousFixture
    $env:MCHORIZON_IMPORT_CHECKER_EXIT = $previousExit
    $global:LASTEXITCODE = $previousLastExit
    $resolved = [IO.Path]::GetFullPath($temporary)
    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    if (-not $resolved.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Refusing cleanup outside the system temp directory.'
    }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
