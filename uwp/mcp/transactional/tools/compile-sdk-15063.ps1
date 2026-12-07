[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet('x64','arm')][string]$Architecture='x64'
)
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\host\ProtectedTransaction.cpp')).Path
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath
$vcarch='x64'
if ($Architecture -eq 'arm') {
    $vs="${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools"
    $vcarch='x64_arm'
}
if (-not $vs) { throw 'MSVC installation not found.' }
$output = [IO.Directory]::CreateDirectory($OutputDirectory).FullName
if ($output -match '(?i)\\OneDrive(?:\\|$)') { throw 'Build output must not be in OneDrive.' }
$batch = Join-Path $output 'compile.cmd'
$lines = @(
    '@echo off',
    "call `"$vs\VC\Auxiliary\Build\vcvarsall.bat`" $vcarch store 10.0.15063.0",
    'if errorlevel 1 exit /b 1',
    "cl.exe /nologo /c /EHsc /ZW /std:c++17 /O2 /MD /DWINAPI_FAMILY=WINAPI_FAMILY_APP /D_WIN32_WINNT=0x0A00 /AI`"%WindowsSdkDir%UnionMetadata\10.0.15063.0`" /Fo`"$output\ProtectedTransaction.obj`" `"$source`"",
    'exit /b %errorlevel%'
)
[IO.File]::WriteAllLines($batch, $lines, [Text.Encoding]::ASCII)
& $env:ComSpec /d /c $batch
if ($LASTEXITCODE -ne 0) { throw "Native transaction compile failed: $LASTEXITCODE" }
[pscustomobject]@{
    Source=$source; SDK='10.0.15063.0'; Architecture=$Architecture; Output=$output
    ObjectSha256=(Get-FileHash -LiteralPath (Join-Path $output 'ProtectedTransaction.obj')).Hash.ToLowerInvariant()
    RuntimeCheck='not performed'
} | ConvertTo-Json
