param([Parameter(Mandatory=$true)][string]$SourceDirectory,
      [Parameter(Mandatory=$true)][string]$OutputDirectory)
$ErrorActionPreference = 'Stop'
$revision = (& git -C $SourceDirectory rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $revision -ne '7bea48e5e850ab4cafbe68d3765cdaba13a86d6f') { throw 'Unexpected BearSSL source checkpoint.' }
if (& git -C $SourceDirectory status --porcelain --untracked-files=no) { throw 'Modified BearSSL source.' }
if ($LASTEXITCODE) { throw 'Could not inspect BearSSL tracked source.' }
# Compiler includes may resolve both C files and headers. Reject all extra files
# (including ignored files) in those trees before recursively enumerating them.
$extraInputs = @(& git -C $SourceDirectory ls-files --others -- src inc)
if ($LASTEXITCODE -or $extraInputs.Count) { throw 'Untracked BearSSL compiler input.' }
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$sources = @(Get-ChildItem -LiteralPath (Join-Path $SourceDirectory 'src') -Recurse -Filter '*.c' | Sort-Object FullName)
# CL /MP uses all logical cores. Disable auto-seeding through desktop CryptoAPI;
# the listener always injects BCryptGenRandom entropy before handshake.
$arguments = @('/nologo','/c','/TC','/O2','/MD','/MP','/DWINAPI_FAMILY=WINAPI_FAMILY_APP',
    '/DBR_USE_WIN32_RAND=0','/DBR_USE_URANDOM=0','/DBR_USE_GETENTROPY=0','/DBR_RDRAND=0',
    ('/I' + (Join-Path $SourceDirectory 'inc')),('/I' + (Join-Path $SourceDirectory 'src')),
    ('/Fo' + $OutputDirectory.TrimEnd('\') + '\'))
$response = Join-Path $OutputDirectory 'compile.rsp'
@($arguments + ($sources | ForEach-Object { '"' + $_.FullName + '"' })) | Set-Content -LiteralPath $response -Encoding ascii
& cl.exe ('@' + $response)
if ($LASTEXITCODE) { throw 'BearSSL compile failed.' }
$objects = @($sources | ForEach-Object { '"' + (Join-Path $OutputDirectory ($_.BaseName + '.obj')) + '"' })
$libResponse = Join-Path $OutputDirectory 'library.rsp'
@('/nologo', ('/OUT:"' + (Join-Path $OutputDirectory 'bearssl.lib') + '"')) + $objects | Set-Content -LiteralPath $libResponse -Encoding ascii
& lib.exe ('@' + $libResponse)
if ($LASTEXITCODE) { throw 'BearSSL library creation failed.' }
