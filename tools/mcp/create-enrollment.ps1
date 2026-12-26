param(
    [Parameter(Mandatory)][string]$PublicFile,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet('enroll','revoke')][string]$Operation = 'enroll',
    [string]$Address,
    [ValidateRange(1,65535)][int]$Port = 8443
)
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'Run this generator in PowerShell 7 on Windows.' }
if ($Operation -eq 'enroll') {
    $ip = $null
    if (-not [Net.IPAddress]::TryParse($Address, [ref]$ip) -or $ip.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetwork) { throw 'Supply the device private IPv4 address.' }
    $octets = $ip.GetAddressBytes()
    if (-not ($octets[0] -eq 10 -or $octets[0] -eq 127 -or ($octets[0] -eq 172 -and $octets[1] -ge 16 -and $octets[1] -le 31) -or ($octets[0] -eq 192 -and $octets[1] -eq 168))) { throw 'Address must be RFC1918 private or loopback IPv4.' }
}
$public = Get-Content -LiteralPath $PublicFile -Raw | ConvertFrom-Json
if ($public.version -ne 1 -or -not $public.public_key) { throw 'Invalid device enrollment public key.' }
$output = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $output) { throw 'Choose a new output directory.' }
New-Item -ItemType Directory -Path $output | Out-Null
$rsa = [Security.Cryptography.RSA]::Create()
$identity = $null; $aes = $null; $hmac = $null
$secretArrays = [Collections.Generic.List[byte[]]]::new()
try {
    $read = 0
    $rsa.ImportSubjectPublicKeyInfo([Convert]::FromBase64String($public.public_key), [ref]$read)
    if ($rsa.KeySize -ne 2048) { throw 'Unexpected enrollment key size.' }
    $requestId = [guid]::NewGuid().ToString('N')
    $payload = @{ operation = $Operation; id = $requestId }
    if ($Operation -eq 'enroll') {
        $identity = [Security.Cryptography.RSA]::Create(2048)
        $request = [Security.Cryptography.X509Certificates.CertificateRequest]::new(
            'CN=MCHorizonUWP MCP', $identity, [Security.Cryptography.HashAlgorithmName]::SHA256,
            [Security.Cryptography.RSASignaturePadding]::Pkcs1)
        $san = [Security.Cryptography.X509Certificates.SubjectAlternativeNameBuilder]::new()
        $san.AddIpAddress($ip)
        $request.CertificateExtensions.Add($san.Build())
        $request.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new($false,$false,0,$true))
        $certificate = $request.CreateSelfSigned([DateTimeOffset]::UtcNow.AddMinutes(-10), [DateTimeOffset]::UtcNow.AddYears(2))
        $certBytes = $certificate.Export([Security.Cryptography.X509Certificates.X509ContentType]::Cert)
        $privateBytes = $identity.ExportPkcs8PrivateKey(); $secretArrays.Add($privateBytes)
        $tokenBytes = [Security.Cryptography.RandomNumberGenerator]::GetBytes(32); $secretArrays.Add($tokenBytes)
        $token = [Convert]::ToHexString($tokenBytes).ToLowerInvariant()
        $payload.address = $Address; $payload.port = [string]$Port
        $payload.certificate = [Convert]::ToBase64String($certBytes)
        $payload.private_key = [Convert]::ToBase64String($privateBytes)
        $payload.bearer = $token
        $client = @{ address=$Address; port=$Port; bearer=$token; certificate=$payload.certificate } | ConvertTo-Json -Compress
        $clientBytes = [Text.Encoding]::UTF8.GetBytes($client); $secretArrays.Add($clientBytes)
        $protected = [Security.Cryptography.ProtectedData]::Protect($clientBytes, $null, [Security.Cryptography.DataProtectionScope]::CurrentUser)
        [IO.File]::WriteAllBytes((Join-Path $output 'client.dpapi'), $protected)
        [IO.File]::WriteAllBytes((Join-Path $output 'server.cer'), $certBytes)
    }
    $plain = [Text.Encoding]::UTF8.GetBytes(($payload | ConvertTo-Json -Compress)); $secretArrays.Add($plain)
    $keys = [Security.Cryptography.RandomNumberGenerator]::GetBytes(64); $secretArrays.Add($keys)
    $iv = [Security.Cryptography.RandomNumberGenerator]::GetBytes(16)
    $aes = [Security.Cryptography.Aes]::Create(); $aes.Mode = 'CBC'; $aes.Padding = 'PKCS7'
    $aes.Key = $keys[0..31]; $aes.IV = $iv
    $encryptor = $aes.CreateEncryptor()
    try { $cipher = $encryptor.TransformFinalBlock($plain, 0, $plain.Length) } finally { $encryptor.Dispose() }
    $hmac = [Security.Cryptography.HMACSHA256]::new([byte[]]$keys[32..63])
    $authenticated = [byte[]]::new($iv.Length + $cipher.Length)
    [Array]::Copy($iv, 0, $authenticated, 0, $iv.Length); [Array]::Copy($cipher, 0, $authenticated, $iv.Length, $cipher.Length)
    $mac = $hmac.ComputeHash($authenticated)
    $wrapped = $rsa.Encrypt($keys, [Security.Cryptography.RSAEncryptionPadding]::OaepSHA256)
    $envelope = @{version=1;wrapped=[Convert]::ToBase64String($wrapped);iv=[Convert]::ToBase64String($iv);ciphertext=[Convert]::ToBase64String($cipher);mac=[Convert]::ToBase64String($mac)} | ConvertTo-Json -Compress
    [IO.File]::WriteAllText((Join-Path $output 'mcp-enrollment.json'), $envelope, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $output 'mcp-enrollment.commit'), '1', [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $output 'request-id.txt'), $requestId, [Text.UTF8Encoding]::new($false))
    Write-Output "Encrypted enrollment prepared in $output"
} finally {
    foreach ($bytes in $secretArrays) { [Array]::Clear($bytes, 0, $bytes.Length) }
    if ($hmac) { $hmac.Dispose() }; if ($aes) { $aes.Dispose() }
    if ($identity) { $identity.Dispose() }; $rsa.Dispose()
}
