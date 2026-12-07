[CmdletBinding()]
param([string]$SdkRoot = 'C:\Program Files (x86)\Windows Kits\10')
$ErrorActionPreference = 'Stop'
$version = '10.0.15063.0'
$headers = @{
    'windows.storage.h' = @('OpenTransactedWriteAsync', 'IStorageStreamTransaction', 'CommitAsync', 'CreateFileAsync')
    'windows.storage.streams.h' = @('IDataReader', 'IDataWriter', 'StoreAsync', 'LoadAsync')
    'windows.security.cryptography.h' = @('CreateFromByteArray', 'CopyToByteArray')
    'windows.security.cryptography.dataprotection.h' = @('IDataProtectionProvider', 'ProtectAsync', 'UnprotectAsync')
}
$evidence = foreach ($name in $headers.Keys) {
    $path = Join-Path $SdkRoot "Include\$version\winrt\$name"
    $source = [IO.File]::ReadAllText($path)
    foreach ($api in $headers[$name]) {
        if (-not $source.Contains($api)) { throw "$api is absent from $path" }
    }
    [pscustomobject]@{ Path=$path; Sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant(); APIs=$headers[$name] }
}
[pscustomobject]@{ SDK=$version; HeaderCheck='passed'; RuntimeCheck='not performed'; Headers=@($evidence) } | ConvertTo-Json -Depth 6
