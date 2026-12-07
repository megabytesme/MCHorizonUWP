# Direct MCP automation client

Import `HorizonMcpClient.psm1` in PowerShell 7 on the Windows user account that
created `client.dpapi`. The client unprotects the credential only in memory,
uses the stored private IPv4 address and exact certificate pin, disables proxy
and redirects, and connects directly to the app over TLS 1.2. Keep the DPAPI
file private. Do not put credentials or other secrets in tool arguments,
command lines, transcripts or logs.

```powershell
Import-Module C:\dev\personal\MCHorizonUWP\tools\mcp\HorizonMcpClient.psm1
$client = Connect-HorizonMcp -ProtectedClientFile C:\private\client.dpapi
try {
    Get-HorizonMcpTools -Client $client | Select-Object name
    $status = Invoke-HorizonMcpTool -Client $client -Name 'uwp_host_status'
    $state = ConvertFrom-HorizonMcpText -Result $status
    # Poll only a read-only status tool. Return exactly one Boolean.
    $ready = Wait-HorizonMcpTool -Client $client -Name 'uwp_host_status' `
        -TimeoutSeconds 60 -Until { param($result)
            $value = ConvertFrom-HorizonMcpText -Result $result
            return [bool]($value.phase -eq 'game_ready')
        }
    $shot = Invoke-HorizonMcpTool -Client $client -Name 'game_screenshot'
    Save-HorizonMcpImage -Result $shot -OutputPath C:\private\capture.png
} finally { Disconnect-HorizonMcp -Client $client }
```

Tool names and response schemas are server-version dependent; inspect the
advertised tools and use the actual state fields for the candidate being tested.
The illustrative phase above is not an acceptance criterion. Pass arguments as
a PowerShell dictionary to `-Arguments`; only advertised tools are callable.
`Invoke-HorizonMcpTool` returns the server's result including `isError` and
does not equate a queued or submitted action with completion. Poll a read-only
state tool to verify effects. Requests are capped at 32 KiB, responses at 8 MiB,
and images at 7 MiB base64; output files are created only if absent. Client
instances are intended for a single caller. Polling and every network request
have explicit deadlines. Do not use the polling function for a mutating tool.

`test-horizon-client.ps1` exercises the client against a desktop-only native TLS
listener and Rust fixture, not a packaged application or device.
