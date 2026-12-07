// Desktop-only direct TLS timeout fixture; contains no real credentials.
using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Security;
using System.Net.Sockets;
using System.Security.Authentication;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

public static class HorizonMcpTimeoutFixture {
    public static string Run(string address) {
        using var persisted = CngKey.Create(CngAlgorithm.Rsa, "horizon-mcp-timeout-" + Guid.NewGuid().ToString("N"),
            new CngKeyCreationParameters { Provider = CngProvider.MicrosoftSoftwareKeyStorageProvider, KeyUsage = CngKeyUsages.Signing | CngKeyUsages.Decryption });
        try {
        using var key = new RSACng(persisted);
        var request = new CertificateRequest("CN=Horizon timeout fixture", key, HashAlgorithmName.SHA256, RSASignaturePadding.Pkcs1);
        var san = new SubjectAlternativeNameBuilder(); san.AddIpAddress(IPAddress.Parse(address)); request.CertificateExtensions.Add(san.Build());
        request.CertificateExtensions.Add(new X509KeyUsageExtension(X509KeyUsageFlags.DigitalSignature, true));
        request.CertificateExtensions.Add(new X509EnhancedKeyUsageExtension(new OidCollection { new Oid("1.3.6.1.5.5.7.3.1") }, true));
        using var cert = request.CreateSelfSigned(DateTimeOffset.UtcNow.AddMinutes(-5), DateTimeOffset.UtcNow.AddHours(1));
        foreach (var mode in new[] { "handshake", "headers", "body" }) {
            var server = new TcpListener(IPAddress.Parse(address), 0); server.Start(1);
            int port = ((IPEndPoint)server.LocalEndpoint).Port;
            using var done = new CancellationTokenSource();
            using var phaseReached = new ManualResetEventSlim(false);
            Exception serverError = null;
            Task worker = Task.Run(() => {
                try {
                    using var tcp = server.AcceptTcpClient();
                    if (mode == "handshake") { phaseReached.Set(); done.Token.WaitHandle.WaitOne(3000); return; }
                    using var tls = new SslStream(tcp.GetStream());
                    tls.AuthenticateAsServer(cert, false, SslProtocols.Tls12, false);
                    tcp.ReceiveTimeout = 3000;
                    var data = new byte[1024]; using var input = new MemoryStream();
                    while (input.Length < 8192) {
                        int count = tls.Read(data, 0, data.Length);
                        if (count <= 0) return;
                        input.Write(data, 0, count);
                        if (Encoding.ASCII.GetString(input.ToArray()).Contains("\r\n\r\n{}", StringComparison.Ordinal)) break;
                    }
                    if (!Encoding.ASCII.GetString(input.ToArray()).Contains("\r\n\r\n{}", StringComparison.Ordinal)) return;
                    if (mode == "headers") phaseReached.Set();
                    if (mode == "body") {
                        var partial = Encoding.ASCII.GetBytes("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 16\r\nConnection: close\r\n\r\n{}");
                        tls.Write(partial); tls.Flush();
                        phaseReached.Set();
                    }
                    done.Token.WaitHandle.WaitOne(3000);
                } catch (Exception e) { serverError = e; }
            });
            try {
                using var client = new HorizonMcpTransport(address, port, new string('a',64), cert.Export(X509ContentType.Cert));
                var clock = Stopwatch.StartNew(); bool timedOut = false;
                try { client.Send("{}", 500); }
                catch (OperationCanceledException) { timedOut = true; }
                catch (Exception e) { throw new Exception($"{mode} fixture failed: {e.GetType().Name}; server: {serverError?.GetType().Name}: {serverError?.Message}", e); }
                clock.Stop();
                if (!timedOut || !phaseReached.IsSet || clock.ElapsedMilliseconds > 3000)
                    throw new Exception($"{mode} deadline or intended phase was not established.");
            } finally {
                done.Cancel(); server.Stop();
                if (!worker.Wait(TimeSpan.FromSeconds(4))) throw new Exception("Timeout fixture worker did not stop.");
            }
        }
        return "PASS: bounded stalled TLS handshake, response headers and response body";
        } finally { persisted.Delete(); }
    }
}
