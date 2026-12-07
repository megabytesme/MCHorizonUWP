using System;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Net.Security;
using System.Security.Authentication;
using System.Security.Cryptography;
using System.Text;
using System.Threading;

// Direct HTTPS transport; credentials are held only in this process.
public sealed class HorizonMcpTransport : IDisposable {
    const int MaxRequest = 32768, MaxResponse = 8 * 1024 * 1024;
    readonly HttpClient client;
    readonly string token;
    public HorizonMcpTransport(string address, int port, string token, byte[] certificate) {
        if (!IPAddress.TryParse(address, out var ip) || ip.AddressFamily != System.Net.Sockets.AddressFamily.InterNetwork || port < 1 || port > 65535)
            throw new ArgumentException("Invalid device endpoint.");
        var a = ip.GetAddressBytes();
        if (!(a[0] == 10 || (a[0] == 172 && a[1] >= 16 && a[1] <= 31) || (a[0] == 192 && a[1] == 168)))
            throw new ArgumentException("Device endpoint must be a private IPv4 address.");
        if (token == null || token.Length != 64) throw new ArgumentException("Invalid protected credential.");
        foreach (var c in token) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) throw new ArgumentException("Invalid protected credential.");
        if (certificate == null || certificate.Length == 0 || certificate.Length > 16384) throw new ArgumentException("Invalid pinned certificate.");
        this.token = token;
        var pinned = (byte[])certificate.Clone();
        var handler = new HttpClientHandler { UseProxy = false, AllowAutoRedirect = false, SslProtocols = SslProtocols.Tls12 };
        handler.ServerCertificateCustomValidationCallback = (message, cert, chain, errors) =>
            cert != null && (errors & (SslPolicyErrors.RemoteCertificateNameMismatch | SslPolicyErrors.RemoteCertificateNotAvailable)) == 0 &&
            cert.NotBefore.ToUniversalTime() <= DateTime.UtcNow && cert.NotAfter.ToUniversalTime() >= DateTime.UtcNow &&
            CryptographicOperations.FixedTimeEquals(cert.RawData, pinned);
        client = new HttpClient(handler) { BaseAddress = new Uri($"https://{address}:{port}"), Timeout = Timeout.InfiniteTimeSpan };
    }
    public string Send(string json, int timeoutMilliseconds) {
        if (timeoutMilliseconds < 100 || timeoutMilliseconds > 120000) throw new ArgumentOutOfRangeException(nameof(timeoutMilliseconds));
        if (json == null || Encoding.UTF8.GetByteCount(json) > MaxRequest) throw new ArgumentException("MCP request is too large.");
        using var cancellation = new CancellationTokenSource(timeoutMilliseconds);
        using var request = new HttpRequestMessage(HttpMethod.Post, "/mcp") { Version = new Version(1,1) };
        request.Headers.ConnectionClose = true;
        request.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("application/json"));
        request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", token);
        request.Content = new StringContent(json, Encoding.UTF8, "application/json");
        using var response = client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancellation.Token).GetAwaiter().GetResult();
        if (!response.IsSuccessStatusCode) throw new InvalidOperationException($"MCP HTTP status {(int)response.StatusCode}.");
        if (response.Content.Headers.ContentLength > MaxResponse) throw new InvalidOperationException("MCP response exceeds the limit.");
        using var stream = response.Content.ReadAsStream(cancellation.Token);
        using var output = new MemoryStream();
        var buffer = new byte[8192]; int n;
        while ((n = stream.ReadAsync(buffer.AsMemory(), cancellation.Token).AsTask().GetAwaiter().GetResult()) != 0) {
            if (output.Length + n > MaxResponse) throw new InvalidOperationException("MCP response exceeds the limit.");
            output.Write(buffer, 0, n);
        }
        return new UTF8Encoding(false, true).GetString(output.ToArray());
    }
    public void Dispose() { client.Dispose(); }
}
