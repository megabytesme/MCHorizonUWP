Set-StrictMode -Version Latest
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
if (-not ('HorizonMcpTransport' -as [type])) { Add-Type -Path (Join-Path $PSScriptRoot 'HorizonMcpTransport.cs') }

function Invoke-HorizonMcpRpc {
    param([Parameter(Mandatory)]$Client, [Parameter(Mandatory)][string]$Method,
          [Parameter(Mandatory)][System.Collections.IDictionary]$Parameters, [int]$TimeoutMilliseconds = 20000)
    $Client.NextId++
    $id = $Client.NextId
    $request = @{ jsonrpc = '2.0'; id = $id; method = $Method; params = $Parameters } | ConvertTo-Json -Depth 32 -Compress
    $body = $Client.Transport.Send($request, $TimeoutMilliseconds)
    try { $response = ConvertFrom-Json -InputObject $body -AsHashtable -Depth 64 }
    catch { throw 'MCP returned invalid JSON.' }
    if ($response.jsonrpc -cne '2.0' -or $response.id -ne $id -or $response.ContainsKey('error') -or -not $response.ContainsKey('result')) {
        throw 'MCP returned an error or mismatched response.'
    }
    return $response.result
}

function Connect-HorizonMcp {
    [CmdletBinding()]
    param([Parameter(Mandatory)][string]$ProtectedClientFile, [ValidateRange(1,120)][int]$TimeoutSeconds = 20)
    $path = (Resolve-Path -LiteralPath $ProtectedClientFile).ProviderPath
    if ((Get-Item -LiteralPath $path).Length -gt 1048576) { throw 'Protected client file is too large.' }
    $bytes = $null; $credentials = $null
    try {
        $bytes = [Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($path), $null, [Security.Cryptography.DataProtectionScope]::CurrentUser)
        $credentials = ConvertFrom-Json -InputObject ([Text.UTF8Encoding]::new($false,$true).GetString($bytes)) -AsHashtable
        $cert = [Convert]::FromBase64String([string]$credentials.certificate)
        $transport = [HorizonMcpTransport]::new([string]$credentials.address, [int]$credentials.port, [string]$credentials.bearer, $cert)
    } catch { throw 'Protected client configuration could not be opened or validated.' }
    finally { if ($bytes) { [Array]::Clear($bytes, 0, $bytes.Length) }; $credentials = $null }
    $client = [pscustomobject]@{ Transport = $transport; NextId = [long]0; Tools = @{}; RequestTimeoutMs = $TimeoutSeconds * 1000 }
    try {
        $init = Invoke-HorizonMcpRpc $client 'initialize' @{protocolVersion='2025-06-18';capabilities=@{};clientInfo=@{name='horizon-uwp-automation';version='1'}} $client.RequestTimeoutMs
        if ($init.protocolVersion -cne '2025-06-18') { throw 'MCP protocol negotiation failed.' }
        $list = Invoke-HorizonMcpRpc $client 'tools/list' @{} $client.RequestTimeoutMs
        if ($list.tools -isnot [array]) { throw 'MCP tool discovery returned invalid metadata.' }
        foreach ($tool in $list.tools) {
            if ($tool.name -isnot [string] -or -not $tool.name -or $client.Tools.ContainsKey($tool.name)) { throw 'MCP tool discovery returned invalid metadata.' }
            $client.Tools[$tool.name] = $tool
        }
        return $client
    } catch { $transport.Dispose(); throw }
}

function Disconnect-HorizonMcp {
    [CmdletBinding()] param([Parameter(Mandatory)]$Client)
    $Client.Transport.Dispose()
}

function Get-HorizonMcpTools {
    [CmdletBinding()] param([Parameter(Mandatory)]$Client)
    return @($Client.Tools.Values)
}

function Invoke-HorizonMcpTool {
    [CmdletBinding()]
    param([Parameter(Mandatory)]$Client, [Parameter(Mandatory)][string]$Name,
          [System.Collections.IDictionary]$Arguments = @{}, [ValidateRange(100,120000)][int]$TimeoutMilliseconds = 20000)
    if (-not $Client.Tools.ContainsKey($Name)) { throw 'The requested tool was not advertised by this server.' }
    return Invoke-HorizonMcpRpc $Client 'tools/call' @{ name=$Name; arguments=$Arguments } $TimeoutMilliseconds
}

function ConvertFrom-HorizonMcpText {
    [CmdletBinding()] param([Parameter(Mandatory)]$Result)
    if ($Result -isnot [System.Collections.IDictionary] -or ($Result.Contains('isError') -and $Result['isError'] -eq $true)) { throw 'MCP tool reported an error or invalid result.' }
    $text = @($Result.content | Where-Object { $_.type -ceq 'text' } | Select-Object -First 1)
    if ($text.Count -ne 1 -or $text[0].text -isnot [string]) { throw 'MCP tool returned no text result.' }
    try { return ConvertFrom-Json -InputObject $text[0].text -AsHashtable -Depth 64 }
    catch { throw 'MCP text result is not JSON.' }
}

function Wait-HorizonMcpTool {
    [CmdletBinding()]
    param([Parameter(Mandatory)]$Client, [Parameter(Mandatory)][string]$Name,
          [System.Collections.IDictionary]$Arguments = @{}, [Parameter(Mandatory)][scriptblock]$Until,
          [ValidateRange(1,600)][int]$TimeoutSeconds = 60, [ValidateRange(100,30000)][int]$IntervalMilliseconds = 1000)
    $clock = [Diagnostics.Stopwatch]::StartNew(); $limit = [long]$TimeoutSeconds * 1000
    while ($clock.ElapsedMilliseconds -lt $limit) {
        $remaining = $limit - $clock.ElapsedMilliseconds
        if ($remaining -lt 100) { break }
        $requestTimeout = [int][Math]::Min($remaining, $Client.RequestTimeoutMs)
        $result = Invoke-HorizonMcpTool -Client $Client -Name $Name -Arguments $Arguments -TimeoutMilliseconds $requestTimeout
        if ($result -isnot [System.Collections.IDictionary] -or ($result.Contains('isError') -and $result['isError'] -eq $true)) { throw 'MCP polling tool reported an error or invalid result.' }
        $matched = @(& $Until $result)
        if ($matched.Count -ne 1 -or $matched[0] -isnot [bool]) { throw 'The polling predicate must return one Boolean.' }
        if ($matched[0]) { return $result }
        $sleep = [int][Math]::Min($IntervalMilliseconds, $limit - $clock.ElapsedMilliseconds)
        if ($sleep -gt 0) { Start-Sleep -Milliseconds $sleep }
    }
    throw 'Timed out waiting for the requested MCP state.'
}

function Save-HorizonMcpImage {
    [CmdletBinding()]
    param([Parameter(Mandatory)]$Result, [Parameter(Mandatory)][string]$OutputPath)
    if ($Result -isnot [System.Collections.IDictionary] -or ($Result.Contains('isError') -and $Result['isError'] -eq $true)) { throw 'MCP screenshot tool reported an error or invalid result.' }
    $images = @($Result.content | Where-Object { $_.type -ceq 'image' -and $_.mimeType -ceq 'image/png' })
    if ($images.Count -ne 1 -or $images[0].data -isnot [string] -or $images[0].data.Length -gt 7 * 1024 * 1024) { throw 'MCP returned no valid bounded PNG image.' }
    try { $image = [Convert]::FromBase64String($images[0].data) } catch { throw 'MCP returned invalid image encoding.' }
    $signature = [byte[]](137,80,78,71,13,10,26,10)
    if ($image.Length -lt $signature.Length) { throw 'MCP image is not a PNG.' }
    for ($i=0; $i -lt $signature.Length; $i++) { if ($image[$i] -ne $signature[$i]) { throw 'MCP image is not a PNG.' } }
    $path = [IO.Path]::GetFullPath($OutputPath)
    $file = [IO.File]::Open($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try { $file.Write($image, 0, $image.Length) } finally { $file.Dispose() }
    return $path
}

Export-ModuleMember -Function Connect-HorizonMcp, Disconnect-HorizonMcp, Get-HorizonMcpTools, Invoke-HorizonMcpTool, ConvertFrom-HorizonMcpText, Wait-HorizonMcpTool, Save-HorizonMcpImage
