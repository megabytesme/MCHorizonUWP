param(
    [Parameter(Mandatory)][string]$HostExecutable,
    [Parameter(Mandatory)][string]$Dumpbin,
    [switch]$Mcp
)
$ErrorActionPreference = 'Stop'
$imports = @(& $Dumpbin /nologo /imports:horizon_uwp_game_bridge.dll $HostExecutable)
if ($LASTEXITCODE -ne 0) { throw "Unable to inspect host bridge imports (dumpbin exit $LASTEXITCODE)." }
if (-not ($imports -match '^\s*horizon_uwp_game_bridge\.dll\s*$')) {
    throw 'Host does not import the expected game bridge DLL.'
}
$commonNames = @('connection', 'oauth_ready', 'revoke')
$commonPresent = @($commonNames | Where-Object { $name = $_; $imports -match "\s_?horizon_uwp_mcp_${name}\s*$" })
# Older hosts use activate; current hosts consume an activation ticket through activate_checked.
$activationPresent = [bool]($imports -match '\s_?horizon_uwp_mcp_activate(?:_checked)?\s*$')
$mcpImports = @($imports | Where-Object { $_ -match '\s_?horizon_uwp_mcp_\S+\s*$' })
if (($Mcp -and ($commonPresent.Count -ne $commonNames.Count -or -not $activationPresent)) -or
    (-not $Mcp -and $mcpImports.Count -ne 0)) {
    throw "Host MCP imports do not match the selected bridge features. Rebuild the matching host kit (found $($commonPresent.Count) of $($commonNames.Count) common MCP imports; activation import present: $activationPresent; total MCP imports: $($mcpImports.Count))."
}
