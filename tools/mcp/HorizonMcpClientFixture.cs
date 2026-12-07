// Desktop-only harness; serves the real native listener and Rust fixture tool.
using System;
using System.Net;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
public sealed class HorizonMcpClientFixture : IDisposable {
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Start(string address, ushort port, byte[] cert, UIntPtr certLen, byte[] key, UIntPtr keyLen, IntPtr handler, IntPtr context);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void Stop();
    readonly IntPtr listener, rust;
    readonly Stop stop;
    public string CertificateBase64 { get; }
    public HorizonMcpClientFixture(string nativePath, string rustPath, string address, ushort port) {
        listener = NativeLibrary.Load(nativePath); rust = NativeLibrary.Load(rustPath);
        stop = Marshal.GetDelegateForFunctionPointer<Stop>(NativeLibrary.GetExport(listener, "horizon_mcp_listener_stop"));
        var start = Marshal.GetDelegateForFunctionPointer<Start>(NativeLibrary.GetExport(listener, "horizon_mcp_listener_start"));
        using var key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        var request = new CertificateRequest("CN=Horizon client fixture", key, HashAlgorithmName.SHA256);
        var san = new SubjectAlternativeNameBuilder(); san.AddIpAddress(IPAddress.Parse(address)); request.CertificateExtensions.Add(san.Build());
        request.CertificateExtensions.Add(new X509KeyUsageExtension(X509KeyUsageFlags.DigitalSignature, true));
        request.CertificateExtensions.Add(new X509EnhancedKeyUsageExtension(new OidCollection { new Oid("1.3.6.1.5.5.7.3.1") }, true));
        using var cert = request.CreateSelfSigned(DateTimeOffset.UtcNow.AddMinutes(-5), DateTimeOffset.UtcNow.AddHours(1));
        var der = cert.Export(X509ContentType.Cert); var secret = key.ExportPkcs8PrivateKey();
        try {
            CertificateBase64 = Convert.ToBase64String(der);
            if (start(address, port, der, (UIntPtr)der.Length, secret, (UIntPtr)secret.Length, NativeLibrary.GetExport(rust, "fixture_handler"), IntPtr.Zero) != 0)
                throw new InvalidOperationException("Fixture listener failed to start.");
        } finally { CryptographicOperations.ZeroMemory(secret); }
    }
    public void Dispose() { stop(); NativeLibrary.Free(rust); NativeLibrary.Free(listener); }
}
