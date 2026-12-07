// Desktop transport qualification; this does not certify packaged UWP behavior.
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
using System.Threading.Tasks;
using System.Threading;

public static class ListenerRuntimeTest {
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Read(IntPtr ctx, IntPtr data, UIntPtr size);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Write(IntPtr ctx, IntPtr data, UIntPtr size);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void Handler(IntPtr app, IntPtr connection, Read read, Write write);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Start([MarshalAs(UnmanagedType.LPStr)] string address, ushort port,
        byte[] cert, UIntPtr certLen, byte[] key, UIntPtr keyLen, Handler handler, IntPtr app);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void Stop();
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void Completion(IntPtr owned);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int AttachCompletion(IntPtr connection, IntPtr owned, Completion release);
    static string token;
    static bool handlerFailed;
    static readonly Handler handler = Handle;
    static readonly Completion completion = Complete;
    static AttachCompletion attach;
    static int attached, completed;
    static void Complete(IntPtr owned) {
        try { GCHandle.FromIntPtr(owned).Free(); Interlocked.Increment(ref completed); }
        catch { handlerFailed = true; }
    }
    static void Handle(IntPtr app, IntPtr ctx, Read read, Write write) {
        IntPtr buffer = Marshal.AllocHGlobal(8192);
        try {
            if (attach != null) {
                var owner = GCHandle.Alloc(new object());
                if (attach(ctx, GCHandle.ToIntPtr(owner), completion) != 0) { owner.Free(); handlerFailed = true; return; }
                Interlocked.Increment(ref attached);
                var rejected = GCHandle.Alloc(new object());
                if (attach(ctx, GCHandle.ToIntPtr(rejected), completion) >= 0) { handlerFailed = true; return; }
                rejected.Free(); // rejection retains caller ownership
            }
            var request = new StringBuilder();
            while (request.Length < 8192 && !request.ToString().EndsWith("\r\n\r\n", StringComparison.Ordinal)) {
                if (read(ctx, buffer, (UIntPtr)1) != 1) return;
                request.Append((char)Marshal.ReadByte(buffer));
            }
            bool authorized = request.ToString().Contains("\r\nAuthorization: Bearer " + token + "\r\n", StringComparison.Ordinal);
            string body = authorized ? "{\"transport_fixture\":true}" : "";
            var response = Encoding.ASCII.GetBytes("HTTP/1.1 " + (authorized ? "200 OK" : "401 Unauthorized") +
                "\r\nConnection: close\r\nContent-Length: " + body.Length + "\r\n\r\n" + body);
            Marshal.Copy(response, 0, buffer, response.Length);
            int sent = 0;
            while (sent < response.Length) {
                int n = write(ctx, IntPtr.Add(buffer, sent), (UIntPtr)(response.Length - sent));
                if (n <= 0) return;
                sent += n;
            }
        } catch { handlerFailed = true; } finally { Marshal.FreeHGlobal(buffer); }
    }
    static string Request(string address, ushort port, X509Certificate2 certificate, string auth, string name = null, bool trust = true) {
        using var tcp = new TcpClient();
        tcp.Connect(address, port);
        tcp.ReceiveTimeout = 15000; tcp.SendTimeout = 15000;
        using var ssl = new SslStream(tcp.GetStream());
        var options = new SslClientAuthenticationOptions { TargetHost = name ?? address, EnabledSslProtocols = SslProtocols.Tls12 };
        if (trust) {
            options.CertificateChainPolicy = new X509ChainPolicy { TrustMode = X509ChainTrustMode.CustomRootTrust,
                RevocationMode = X509RevocationMode.NoCheck };
            options.CertificateChainPolicy.CustomTrustStore.Add(certificate);
        }
        ssl.AuthenticateAsClient(options);
        if (ssl.SslProtocol != SslProtocols.Tls12) throw new Exception("Expected TLS1.2");
        byte[] request = Encoding.ASCII.GetBytes("GET /fixture HTTP/1.1\r\nHost: " + address + "\r\nAuthorization: Bearer " + auth + "\r\n\r\n");
        ssl.Write(request);
        using var result = new MemoryStream(); ssl.CopyTo(result);
        return Encoding.ASCII.GetString(result.ToArray());
    }
    static void Check(bool success, string message) { if (!success) throw new Exception(message); }
    public static string Run(string libraryPath, string address, ushort port) {
        return RunInternal(libraryPath, address, port, false);
    }
    public static string RunCompletion(string libraryPath, string address, ushort port) {
        return RunInternal(libraryPath, address, port, true);
    }
    static string RunInternal(string libraryPath, string address, ushort port, bool requireCompletion) {
        IntPtr library = NativeLibrary.Load(libraryPath);
        var start = Marshal.GetDelegateForFunctionPointer<Start>(NativeLibrary.GetExport(library, "horizon_mcp_listener_start"));
        var stop = Marshal.GetDelegateForFunctionPointer<Stop>(NativeLibrary.GetExport(library, "horizon_mcp_listener_stop"));
        attach = NativeLibrary.TryGetExport(library, "horizon_mcp_connection_attach_completion", out var completionAddress)
            ? Marshal.GetDelegateForFunctionPointer<AttachCompletion>(completionAddress) : null;
        if (requireCompletion && attach == null) { NativeLibrary.Free(library); throw new Exception("Completion export missing"); }
        attached = 0; completed = 0; handlerFailed = false;
        using var key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        var request = new CertificateRequest("CN=Horizon transport fixture", key, HashAlgorithmName.SHA256);
        var san = new SubjectAlternativeNameBuilder(); san.AddIpAddress(IPAddress.Parse(address));
        request.CertificateExtensions.Add(san.Build());
        request.CertificateExtensions.Add(new X509KeyUsageExtension(X509KeyUsageFlags.DigitalSignature, true));
        request.CertificateExtensions.Add(new X509EnhancedKeyUsageExtension(new OidCollection { new Oid("1.3.6.1.5.5.7.3.1") }, true));
        using var certificate = request.CreateSelfSigned(DateTimeOffset.UtcNow.AddMinutes(-5), DateTimeOffset.UtcNow.AddHours(1));
        byte[] certDer = certificate.Export(X509ContentType.Cert), keyDer = key.ExportPkcs8PrivateKey();
        byte[] random = RandomNumberGenerator.GetBytes(32);
        token = Convert.ToHexString(random).ToLowerInvariant(); CryptographicOperations.ZeroMemory(random);
        try {
            Check(start("0.0.0.0", port, certDer, (UIntPtr)certDer.Length, keyDer, (UIntPtr)keyDer.Length, handler, IntPtr.Zero) < 0, "Wildcard accepted");
            Check(start("8.8.8.8", port, certDer, (UIntPtr)certDer.Length, keyDer, (UIntPtr)keyDer.Length, handler, IntPtr.Zero) < 0, "Public address accepted");
            Check(start(address, port, certDer, (UIntPtr)certDer.Length, keyDer, (UIntPtr)keyDer.Length, handler, IntPtr.Zero) == 0, "Listener startup failed");
            Check(Request(address, port, certificate, token).StartsWith("HTTP/1.1 200", StringComparison.Ordinal), "Authorized request failed");
            Check(Request(address, port, certificate, "wrong").StartsWith("HTTP/1.1 401", StringComparison.Ordinal), "Unauthorized request accepted");
            bool untrustedRejected = false;
            try { Request(address, port, certificate, token, trust: false); } catch (AuthenticationException) { untrustedRejected = true; }
            Check(untrustedRejected, "Untrusted certificate accepted");
            bool wrongNameRejected = false;
            try { Request(address, port, certificate, token, name: "invalid.example"); } catch (AuthenticationException) { wrongNameRejected = true; }
            Check(wrongNameRejected, "Wrong hostname accepted");
            using (var plaintext = new TcpClient(address, port)) {
                plaintext.ReceiveTimeout = 7000;
                byte[] message = Encoding.ASCII.GetBytes("GET / HTTP/1.1\r\nHost: fixture\r\n\r\n");
                plaintext.GetStream().Write(message);
                byte[] result = new byte[256]; int count = 0;
                try { count = plaintext.GetStream().Read(result); } catch (IOException) { }
                Check(!Encoding.ASCII.GetString(result, 0, count).StartsWith("HTTP/", StringComparison.Ordinal), "Plaintext HTTP response exposed");
            }
            var stalled = new TcpClient[4];
            for (int i = 0; i < stalled.Length; i++) stalled[i] = new TcpClient(address, port);
            Task.Delay(5500).Wait();
            Check(Request(address, port, certificate, token).StartsWith("HTTP/1.1 200", StringComparison.Ordinal), "Slow connection exhaustion persisted beyond deadline");
            foreach (var tcp in stalled) tcp.Dispose();
            for (int i = 0; i < 8; i++) Check(Request(address, port, certificate, token).Contains("transport_fixture", StringComparison.Ordinal), "Repeated TLS failed");
            for (int i = 0; i < stalled.Length; i++) stalled[i] = new TcpClient(address, port);
            Task.Delay(150).Wait();
            var watch = System.Diagnostics.Stopwatch.StartNew(); stop();
            Check(watch.ElapsedMilliseconds < 2000, "Stop exceeded bounded socket cancellation");
            foreach (var tcp in stalled) tcp.Dispose();
            Check(start(address, port, certDer, (UIntPtr)certDer.Length, keyDer, (UIntPtr)keyDer.Length, handler, IntPtr.Zero) == 0, "Listener restart failed");
            Check(Request(address, port, certificate, token).StartsWith("HTTP/1.1 200", StringComparison.Ordinal), "Restarted listener failed");
            Check(!handlerFailed, "Native callback failed");
            stop();
            Check(attach == null || (attached > 0 && attached == completed), "Completion owner leaked or released more than once");
            return "PASS: native TLS1.2, trusted IP identity, untrusted/wrong-name rejection, unauthorized fixture request, plaintext rejection, four-client deadline recovery, repeated connections, stop/restart; completion owners " + completed;
        } finally { stop(); CryptographicOperations.ZeroMemory(keyDer); token = null; attach = null; NativeLibrary.Free(library); }
    }
}
