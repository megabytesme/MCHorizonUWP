// Desktop integration fixture: native TLS + production Rust transport/auth,
// with a dummy in-memory credential and an isolated test tool.
using System;
using System.IO;
using System.Net;
using System.Net.Security;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Security.Authentication;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Text.Json;

public static class TlsRustFixtureTest {
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Start(string address, ushort port, byte[] cert, UIntPtr certLen, byte[] key, UIntPtr keyLen, IntPtr handler, IntPtr app);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void Stop();
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate UIntPtr Calls();
    const string Token = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    static void Check(bool condition, string message) { if (!condition) throw new Exception(message); }
    static (int, string) Request(string ip, ushort port, X509Certificate2 certificate, string body, string auth = null, string origin = null) {
        using var tcp = new TcpClient(); tcp.Connect(ip, port); tcp.ReceiveTimeout = 12000; tcp.SendTimeout = 12000;
        using var tls = new SslStream(tcp.GetStream());
        var policy = new X509ChainPolicy { TrustMode = X509ChainTrustMode.CustomRootTrust, RevocationMode = X509RevocationMode.NoCheck };
        policy.CustomTrustStore.Add(certificate);
        tls.AuthenticateAsClient(new SslClientAuthenticationOptions { TargetHost = ip, EnabledSslProtocols = SslProtocols.Tls12, CertificateChainPolicy = policy });
        Check(tls.SslProtocol == SslProtocols.Tls12, "TLS protocol mismatch");
        var bytes = Encoding.UTF8.GetBytes(body);
        var head = $"POST /mcp HTTP/1.1\r\nHost: {ip}:{port}\r\nContent-Type: application/json\r\nAccept: application/json\r\nContent-Length: {bytes.Length}\r\nConnection: close\r\n";
        if (auth != null) head += $"Authorization: Bearer {auth}\r\n";
        if (origin != null) head += $"Origin: {origin}\r\n";
        var header = Encoding.ASCII.GetBytes(head + "\r\n"); tls.Write(header); tls.Write(bytes); tls.Flush();
        using var output = new MemoryStream(); tls.CopyTo(output);
        var text = Encoding.UTF8.GetString(output.ToArray()); int end = text.IndexOf("\r\n\r\n", StringComparison.Ordinal);
        Check(end >= 0, "Invalid HTTP response");
        return (int.Parse(text.Substring(9, 3)), text.Substring(end + 4));
    }
    public static string Run(string listenerPath, string rustPath, string ip, ushort port) {
        IntPtr listener = NativeLibrary.Load(listenerPath), rust = NativeLibrary.Load(rustPath);
        var start = Marshal.GetDelegateForFunctionPointer<Start>(NativeLibrary.GetExport(listener, "horizon_mcp_listener_start"));
        var stop = Marshal.GetDelegateForFunctionPointer<Stop>(NativeLibrary.GetExport(listener, "horizon_mcp_listener_stop"));
        var revoke = Marshal.GetDelegateForFunctionPointer<Stop>(NativeLibrary.GetExport(rust, "fixture_revoke"));
        var calls = Marshal.GetDelegateForFunctionPointer<Calls>(NativeLibrary.GetExport(rust, "fixture_calls"));
        var handler = NativeLibrary.GetExport(rust, "fixture_handler");
        using var key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        var request = new CertificateRequest("CN=Horizon local integration fixture", key, HashAlgorithmName.SHA256);
        var san = new SubjectAlternativeNameBuilder(); san.AddIpAddress(IPAddress.Parse(ip)); request.CertificateExtensions.Add(san.Build());
        request.CertificateExtensions.Add(new X509KeyUsageExtension(X509KeyUsageFlags.DigitalSignature, true));
        request.CertificateExtensions.Add(new X509EnhancedKeyUsageExtension(new OidCollection { new Oid("1.3.6.1.5.5.7.3.1") }, true));
        using var certificate = request.CreateSelfSigned(DateTimeOffset.UtcNow.AddMinutes(-5), DateTimeOffset.UtcNow.AddHours(1));
        var cert = certificate.Export(X509ContentType.Cert); var privateKey = key.ExportPkcs8PrivateKey();
        try {
            Check(start(ip, port, cert, (UIntPtr)cert.Length, privateKey, (UIntPtr)privateKey.Length, handler, IntPtr.Zero) == 0, "Native listener did not start");
            const string call = "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"fixture_count\",\"arguments\":{}}}";
            Check(Request(ip, port, certificate, call).Item1 == 401, "Anonymous request accepted");
            Check(Request(ip, port, certificate, call, new string('b', 64)).Item1 == 401, "Wrong credential accepted");
            Check(Request(ip, port, certificate, call, Token, "https://untrusted.example").Item1 == 403, "Origin accepted");
            Check(calls().ToUInt64() == 0, "Unauthorized request executed action");
            const string init = "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"clientInfo\":{\"name\":\"fixture\",\"version\":\"1\"}}}";
            var initialized = Request(ip, port, certificate, init, Token); Check(initialized.Item1 == 200, "Initialize HTTP failed");
            using (var json = JsonDocument.Parse(initialized.Item2)) Check(json.RootElement.GetProperty("result").GetProperty("protocolVersion").GetString() == "2025-06-18", "Initialize version mismatch");
            var list = Request(ip, port, certificate, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/list\",\"params\":{}}", Token);
            Check(list.Item1 == 200, "Discovery HTTP failed");
            using (var json = JsonDocument.Parse(list.Item2)) Check(json.RootElement.GetProperty("result").GetProperty("tools")[0].GetProperty("name").GetString() == "fixture_count", "Discovery mismatch");
            var result = Request(ip, port, certificate, call, Token); Check(result.Item1 == 200, "Tool HTTP failed");
            using (var json = JsonDocument.Parse(result.Item2)) Check(json.RootElement.GetProperty("result").GetProperty("content")[0].GetProperty("text").GetString() == "fixture action completed", "Action result mismatch");
            Check(calls().ToUInt64() == 1, "Action count mismatch");
            revoke();
            Check(Request(ip, port, certificate, call, Token).Item1 == 401, "Revoked credential accepted");
            Check(calls().ToUInt64() == 1, "Revoked credential executed action");
            return "PASS: native TLS1.2, Rust HTTP/legacy auth, anonymous/wrong/origin rejection, MCP initialize, discovery, completed fixture action and in-memory revocation";
        } finally { stop(); CryptographicOperations.ZeroMemory(privateKey); NativeLibrary.Free(rust); NativeLibrary.Free(listener); }
    }
}
