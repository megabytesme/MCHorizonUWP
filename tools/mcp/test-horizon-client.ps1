param(
    [Parameter(Mandatory)][string]$Address,
    [ValidateRange(1,65535)][int]$Port = 48448,
    [string]$ListenerLibrary = 'C:\dev\personal\MCHorizonUWP-ops\bearssl-build-x64\McpListener.dll',
    [string]$RustFixture = 'C:\dev\personal\MCHorizonUWP-ops\mcp-host-test-target\debug\mcp_tls_rust_fixture.dll'
)
$ErrorActionPreference = 'Stop'
$framework = Get-AppxPackage Microsoft.VCLibs.140.00 | Where-Object Architecture -eq X64 | Select-Object -First 1
if ($framework) { $env:PATH = $framework.InstallLocation + ';' + $env:PATH }
Add-Type -Path (Join-Path $PSScriptRoot 'HorizonMcpClientFixture.cs')
Import-Module (Join-Path $PSScriptRoot 'HorizonMcpClient.psm1') -Force
$dir = Join-Path ([IO.Path]::GetTempPath()) ('horizon-mcp-client-test-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
$fixture = [HorizonMcpClientFixture]::new($ListenerLibrary, $RustFixture, $Address, [uint16]$Port)
$client = $null
try {
    $config = @{address=$Address;port=$Port;bearer=('a'*64);certificate=$fixture.CertificateBase64} | ConvertTo-Json -Compress
    $plain = [Text.Encoding]::UTF8.GetBytes($config)
    try { $sealed = [Security.Cryptography.ProtectedData]::Protect($plain, $null, [Security.Cryptography.DataProtectionScope]::CurrentUser) }
    finally { [Array]::Clear($plain,0,$plain.Length); $config=$null }
    $path = Join-Path $dir 'client.dpapi'; [IO.File]::WriteAllBytes($path, $sealed)
    $client = Connect-HorizonMcp -ProtectedClientFile $path -TimeoutSeconds 10
    if (-not @(Get-HorizonMcpTools $client | Where-Object name -CEQ 'fixture_count')) { throw 'Tool discovery failed.' }
    $result = Invoke-HorizonMcpTool -Client $client -Name 'fixture_count'
    if ($result.content[0].text -cne 'fixture action completed') { throw 'Fixture tool call failed.' }
    $poll = Wait-HorizonMcpTool -Client $client -Name 'fixture_count' -TimeoutSeconds 3 -IntervalMilliseconds 100 -Until { param($r) return [bool]($r.content[0].text -ceq 'fixture action completed') }
    if (-not $poll) { throw 'Polling did not observe completed tool result.' }
    try { Invoke-HorizonMcpTool -Client $client -Name 'not_advertised' | Out-Null; throw 'Unknown tool was accepted.' }
    catch { if ($_.Exception.Message -notmatch 'not advertised') { throw } }
    $sample = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+a2l8AAAAASUVORK5CYII='
    $image = @{isError=$false;content=@(@{type='image';mimeType='image/png';data=$sample})}
    $output = Join-Path $dir 'capture.png'
    Save-HorizonMcpImage -Result $image -OutputPath $output | Out-Null
    if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($output)) -cne $sample) { throw 'Saved image mismatch.' }
    try { Save-HorizonMcpImage -Result $image -OutputPath $output | Out-Null; throw 'Existing image was overwritten.' }
    catch { if ($_.Exception.Message -eq 'Existing image was overwritten.' -or $_.Exception.Message -notmatch 'exist') { throw } }
    try {
        Wait-HorizonMcpTool -Client $client -Name 'fixture_count' -TimeoutSeconds 1 -IntervalMilliseconds 100 -Until { param($r) return $false } | Out-Null
        throw 'Polling timeout was not enforced.'
    } catch { if ($_.Exception.Message -ne 'Timed out waiting for the requested MCP state.') { throw } }
    $wrong = @{address=$Address;port=$Port;bearer=('a'*64);certificate=[Convert]::ToBase64String([byte[]](1,2,3))} | ConvertTo-Json -Compress
    $raw = [Text.Encoding]::UTF8.GetBytes($wrong)
    try { [IO.File]::WriteAllBytes((Join-Path $dir 'wrong-pin.dpapi'), [Security.Cryptography.ProtectedData]::Protect($raw,$null,[Security.Cryptography.DataProtectionScope]::CurrentUser)) }
    finally { [Array]::Clear($raw,0,$raw.Length); $wrong=$null }
    $rejected = $false
    try { $bad = Connect-HorizonMcp -ProtectedClientFile (Join-Path $dir 'wrong-pin.dpapi') -TimeoutSeconds 3; Disconnect-HorizonMcp $bad }
    catch { $rejected = $true }
    if (-not $rejected) { throw 'A wrong certificate pin was accepted.' }
    Write-Output 'PASS: protected configuration, direct TLS, initialize/discovery, tool execution, polling, timeout, unknown-tool rejection and PNG save/no-overwrite.'
    Write-Output "Fixture output directory: $dir"
} finally {
    if ($client) { Disconnect-HorizonMcp -Client $client }
    $fixture.Dispose()
}
