param(
    [Parameter(Mandatory)][string]$ProtectedClientFile,
    [ValidateRange(1,120)][int]$TimeoutSeconds = 20
)
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'Use PowerShell 7 on the authorized desktop.' }

# Only the user's DPAPI-protected credential file is read. No token is placed
# on a command line, in a temporary file, or in the output.
$plaintext = [Security.Cryptography.ProtectedData]::Unprotect(
    [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $ProtectedClientFile)),
    $null, [Security.Cryptography.DataProtectionScope]::CurrentUser)
try { $client = [Text.Encoding]::UTF8.GetString($plaintext) | ConvertFrom-Json }
finally { [Array]::Clear($plaintext, 0, $plaintext.Length) }
if ($client.address -notmatch '^\d{1,3}(\.\d{1,3}){3}$' -or
    $client.port -lt 1 -or $client.port -gt 65535 -or
    $client.bearer -cnotmatch '^[a-f0-9]{64}$') { throw 'Invalid protected client configuration.' }

Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Net.Http;
using System.Net.Security;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
public sealed class HorizonPinnedClient : IDisposable {
    readonly HttpClient client;
    readonly string token;
    readonly int timeoutSeconds;
    public HorizonPinnedClient(string endpoint, string token, byte[] expected, int timeout) {
        this.token = token;
        timeoutSeconds = timeout;
        var handler = new HttpClientHandler();
        handler.AllowAutoRedirect = false;
        handler.ServerCertificateCustomValidationCallback = (message, certificate, chain, errors) =>
            certificate != null && (errors & (SslPolicyErrors.RemoteCertificateNameMismatch | SslPolicyErrors.RemoteCertificateNotAvailable)) == 0 &&
            certificate.NotBefore.ToUniversalTime() <= DateTime.UtcNow && certificate.NotAfter.ToUniversalTime() >= DateTime.UtcNow &&
            CryptographicOperations.FixedTimeEquals(certificate.RawData, expected);
        client = new HttpClient(handler) { BaseAddress = new Uri(endpoint), Timeout = TimeSpan.FromSeconds(timeout) };
    }
    public string Send(string body, bool authorized) {
        using var request = new HttpRequestMessage(HttpMethod.Post, "/mcp");
        request.Headers.ConnectionClose = true;
        request.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("application/json"));
        if (authorized) request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", token);
        request.Content = new StringContent(body, Encoding.UTF8, "application/json");
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(timeoutSeconds));
        using var response = client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, timeout.Token).GetAwaiter().GetResult();
        if (!authorized) return ((int)response.StatusCode).ToString();
        response.EnsureSuccessStatusCode();
        if (response.Content.Headers.ContentLength > 1048576) throw new Exception("Response too large");
        using var stream = response.Content.ReadAsStream();
        using var output = new MemoryStream();
        var buffer = new byte[8192];
        int count;
        while ((count = stream.ReadAsync(buffer.AsMemory(), timeout.Token).AsTask().GetAwaiter().GetResult()) != 0) {
            if (output.Length + count > 1048576) throw new Exception("Response too large");
            output.Write(buffer, 0, count);
        }
        return Encoding.UTF8.GetString(output.ToArray());
    }
    public void Dispose() { client.Dispose(); }
}
'@
$endpoint = 'https://{0}:{1}' -f $client.address, $client.port
$connection = [HorizonPinnedClient]::new($endpoint, $client.bearer, [Convert]::FromBase64String($client.certificate), $TimeoutSeconds)
try {
    $probe = '{"jsonrpc":"2.0","id":1,"method":"ping"}'
    if ($connection.Send($probe, $false) -notin @('401', '403')) { throw 'Unauthorized request was not rejected.' }
    $initial = '{"jsonrpc":"2.0","id":2,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"uwp-direct-smoke","version":"1"}}}'
    $response = $connection.Send($initial, $true) | ConvertFrom-Json
    if ($response.error -or $response.result.protocolVersion -ne '2025-06-18') { throw 'MCP initialization failed.' }
    $response = $connection.Send('{"jsonrpc":"2.0","id":3,"method":"tools/list","params":{}}', $true) | ConvertFrom-Json
    if ($response.error -or -not $response.result.tools) { throw 'MCP tool discovery failed.' }
    $names = @($response.result.tools | ForEach-Object { $_.name })
    if ('uwp_host_status' -notin $names) { throw 'Host status tool was not advertised.' }
    $response = $connection.Send('{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"uwp_host_status","arguments":{}}}', $true) | ConvertFrom-Json
    if ($response.error -or $response.result.isError -eq $true -or -not $response.result.content) { throw 'Host status call failed.' }
    Write-Output ('PASS: direct pinned TLS, unauthorized rejection, initialize, discovery ({0} tools), host status.' -f $names.Count)
} finally { $connection.Dispose(); $client = $null }
