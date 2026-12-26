param(
    [Parameter(Mandatory)][string]$PackageName,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet('enroll','revoke')][string]$Operation = 'enroll',
    [Parameter(Mandatory)][string]$Address,
    [ValidateRange(1,65535)][int]$Port = 8443,
    [ValidateRange(10,300)][int]$TimeoutSeconds = 90
)
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'Use PowerShell 7 on the desktop running the package.' }
$packages = @(Get-AppxPackage -Name $PackageName | Where-Object { $_.Name -ceq $PackageName })
if ($packages.Count -ne 1) { throw 'Expected exactly one installed package with that identity.' }
$localState = Join-Path $env:LOCALAPPDATA (Join-Path 'Packages' (Join-Path $packages[0].PackageFamilyName 'LocalState'))
if ($Address -match '^127\.') {
    try {
        & CheckNetIsolation.exe LoopbackExempt -a "-n=$($packages[0].PackageFamilyName)" | Out-Null
    } catch {
        Write-Warning "Could not add UWP loopback exemption automatically: $($_.Exception.Message)"
    }
}
$publicFile = Join-Path $localState 'mcp-enrollment-public.json'
if (-not (Test-Path -LiteralPath $publicFile -PathType Leaf)) { throw 'Start the MCP-enabled application and wait for its enrollment public key.' }
& (Join-Path $PSScriptRoot 'create-enrollment.ps1') -PublicFile $publicFile -OutputDirectory $OutputDirectory -Operation $Operation -Address $Address -Port $Port
$id = (Get-Content -LiteralPath (Join-Path $OutputDirectory 'request-id.txt') -Raw).Trim()
# The commit marker is copied last; the app ignores incomplete envelopes.
Copy-Item -LiteralPath (Join-Path $OutputDirectory 'mcp-enrollment.json') -Destination $localState -Force
Copy-Item -LiteralPath (Join-Path $OutputDirectory 'mcp-enrollment.commit') -Destination $localState -Force
$deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
do {
    Start-Sleep -Seconds 2
    $receipt = Join-Path $localState 'mcp-enrollment-result.json'
    if (-not (Test-Path -LiteralPath $receipt -PathType Leaf)) { continue }
    try { $result = Get-Content -LiteralPath $receipt -Raw | ConvertFrom-Json }
    catch { continue }
    if ($result.id -cne $id) { continue }
    if (($Operation -eq 'enroll' -and $result.status -ceq 'enrolled') -or ($Operation -eq 'revoke' -and $result.status -ceq 'revoked')) {
        if ($Operation -eq 'revoke') {
            Write-Output 'Application confirmed legacy desktop bearer revoked; separately authorized OAuth clients may remain active.'
        } else {
            Write-Output 'Application confirmed legacy desktop authorization enrolled; direct connectivity is not yet verified.'
        }
        return
    }
    throw "Application rejected enrollment: $($result.status)"
} while ([DateTime]::UtcNow -lt $deadline)
throw 'Timed out waiting for the application to confirm the encrypted enrollment request.'
