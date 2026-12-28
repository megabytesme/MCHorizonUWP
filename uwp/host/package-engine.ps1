param(
    [Parameter(Mandatory = $true)][ValidatePattern('^[A-Za-z0-9][A-Za-z0-9._-]{0,47}$')][string]$EngineId,
    [Parameter(Mandatory = $true)][string]$BridgeDll,
    [string]$Executable,
    [ValidateSet('x86', 'x64', 'arm64', 'arm')][string]$Architecture = 'x64',
    [string]$DisplayName,
    [ValidateSet('latest', 'legacy-mods', 'experimental', 'custom')][string]$Channel = 'latest',
    [string]$MinecraftVersion,
    [int]$ProtocolVersion = 779,
    [int]$DataVersion = 5141,
    [string]$HorizonCommit = '02ad9d395e',
    [string]$EngineVersion = '1.0.0',
    [string]$ReleaseTag = '',
    [string]$OraclesUrl = '',
    [string]$OraclesSha256 = '',
    [string[]]$Changelog = @(),
    [string]$WasmStandardLibrary,
    [switch]$SupportsWasmMods,
    [switch]$SupportsShaderPacks,
    [string[]]$BakedNativeMods = @(),
    [string]$MainPackageName = 'MCHorizonUWP',
    [string]$Publisher = 'CN=MegaBytesMe',
    [string]$PackageVersion = '',
    [string]$OutputDirectory,
    [switch]$Sign,
    [string]$CertThumbprint = '7CB2F569E085857BD3F080626BDA37EE7D23F245'
)
$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $BridgeDll -PathType Leaf)) {
    throw "Missing engine bridge DLL: $BridgeDll"
}
$BridgeDll = [IO.Path]::GetFullPath($BridgeDll)
if (-not $MinecraftVersion) { $MinecraftVersion = $EngineId }
if (-not $DisplayName) {
    $DisplayName = if ($EngineId -eq '26.3') { 'Minecraft 26.3 (Mod Ecosystem)' } else { "Minecraft $EngineId" }
}
$cleanId = $EngineId -replace '[^A-Za-z0-9]', '-'
$pkgIdentity = "MCHorizonUWP.Engine.$cleanId"
if (-not $ReleaseTag) {
    $ReleaseTag = "engine-$MinecraftVersion-v$EngineVersion"
}
if (-not $PackageVersion) {
    $vParts = @($EngineVersion -split '\.')
    while ($vParts.Count -lt 4) { $vParts += '0' }
    $PackageVersion = ($vParts[0..3]) -join '.'
}

$hostDir = $PSScriptRoot
if (-not $OutputDirectory) {
    $OutputDirectory = Join-Path (Join-Path $hostDir 'build') "engine-$cleanId-$Architecture"
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
$stage = Join-Path $OutputDirectory 'package'
if (Test-Path -LiteralPath $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}

$dllFileName = 'horizon_uwp_game_bridge.dll'
New-Item -ItemType Directory -Force -Path $stage, (Join-Path $stage 'Assets') | Out-Null

# Stage HorizonUWP.exe + HorizonUWP.winmd alongside the version's bridge DLL so this
# Activatable Optional Engine Package runs natively via protocol activation on Desktop & Mobile.
if ($Executable) {
    $exeFull = [IO.Path]::GetFullPath($Executable)
    if (-not (Test-Path -LiteralPath $exeFull -PathType Leaf)) { throw "Missing host executable: $exeFull" }
    $winmd = Join-Path (Split-Path -Parent $exeFull) 'HorizonUWP.winmd'
    if (-not (Test-Path -LiteralPath $winmd -PathType Leaf)) { throw "Missing host metadata: $winmd" }
    Copy-Item -LiteralPath $exeFull -Destination (Join-Path $stage 'HorizonUWP.exe') -Force
    Copy-Item -LiteralPath $winmd -Destination (Join-Path $stage 'HorizonUWP.winmd') -Force
}

$bridgeDest = Join-Path $stage $dllFileName
Copy-Item -LiteralPath $BridgeDll -Destination $bridgeDest -Force
$bridgeHash = (Get-FileHash -LiteralPath $bridgeDest -Algorithm SHA256).Hash.ToLowerInvariant()

$hasWasm = $SupportsWasmMods.IsPresent
if ($WasmStandardLibrary) {
    if (-not (Test-Path -LiteralPath $WasmStandardLibrary -PathType Leaf)) {
        throw "Missing Wasm standard library: $WasmStandardLibrary"
    }
    Copy-Item -LiteralPath $WasmStandardLibrary -Destination (Join-Path $stage 'horizon-wasm-std.wasm') -Force
    $hasWasm = $true
}

$shaderPacks = if ($PSBoundParameters.ContainsKey('SupportsShaderPacks')) {
    $SupportsShaderPacks.IsPresent
} else {
    $Architecture -in @('x64', 'arm64')
}

$manifestObj = [ordered]@{
    contract_version  = 1
    launcher_abi_min  = 1
    launcher_abi_max  = 1
    id                = $EngineId
    engine_version    = $EngineVersion
    release_tag       = $ReleaseTag
    display_name      = $DisplayName
    channel           = $Channel
    minecraft_version = $MinecraftVersion
    protocol_version  = $ProtocolVersion
    data_version      = $DataVersion
    horizon_commit    = $HorizonCommit
    resource_schema   = 7
    archive_format    = 'hzdata-v2'
    entrypoint        = $dllFileName
    sha256            = $bridgeHash
    oracles_url       = $OraclesUrl
    oracles_sha256    = $OraclesSha256
    changelog         = @($Changelog)
    capabilities      = [ordered]@{
        content_mods      = $true
        wasm_mods         = $hasWasm
        shader_packs      = $shaderPacks
        baked_native_mods = @($BakedNativeMods)
    }
}
$engineJson = $manifestObj | ConvertTo-Json -Depth 5
[IO.File]::WriteAllText((Join-Path $stage 'engine.json'), $engineJson, [Text.UTF8Encoding]::new($false))

$brandAssets = Join-Path $hostDir 'Assets'
foreach ($a in @('StoreLogo.png', 'Square150x150Logo.png', 'Square44x44Logo.png', 'Wide310x150Logo.png', 'Square310x310Logo.png', 'WorldPlaceholder.png', 'ServerPlaceholder.png')) {
    $srcA = Join-Path $brandAssets $a
    if (Test-Path -LiteralPath $srcA -PathType Leaf) {
        Copy-Item -LiteralPath $srcA -Destination (Join-Path $stage "Assets\$a") -Force
    }
}

$protoName = ('mchorizon-engine-' + $cleanId).ToLowerInvariant()
$appElement = if ($Executable) {
@"
  <Applications>
    <Application Id="App" Executable="HorizonUWP.exe" EntryPoint="HorizonUWP.App">
      <uap:VisualElements DisplayName="Horizon Engine $EngineId" Description="Horizon Engine $EngineId"
                          BackgroundColor="#14243A"
                          Square150x150Logo="Assets\Square150x150Logo.png"
                          Square44x44Logo="Assets\Square44x44Logo.png"
                          AppListEntry="none">
        <uap:DefaultTile Wide310x150Logo="Assets\Wide310x150Logo.png" Square310x310Logo="Assets\Square310x310Logo.png" />
      </uap:VisualElements>
      <Extensions>
        <uap:Extension Category="windows.protocol">
          <uap:Protocol Name="$protoName" />
        </uap:Extension>
      </Extensions>
    </Application>
  </Applications>
  <Extensions>
    <Extension Category="windows.publisherCacheFolders">
      <PublisherCacheFolders>
        <Folder Name="MCHorizon" />
      </PublisherCacheFolders>
    </Extension>
  </Extensions>
  <Capabilities>
    <Capability Name="internetClient" />
    <Capability Name="privateNetworkClientServer" />
    <Capability Name="internetClientServer" />
    <DeviceCapability Name="humaninterfacedevice">
      <Device Id="any">
        <Function Type="usage:0001 0004" />
        <Function Type="usage:0001 0005" />
      </Device>
    </DeviceCapability>
  </Capabilities>
"@
} else {
    ""
}
$depsXml = if ($Executable) {
@"
    <PackageDependency Name="Microsoft.VCLibs.140.00" Publisher="CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US" MinVersion="14.0.0.0" />
    <PackageDependency Name="Microsoft.UI.Xaml.2.7" Publisher="CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US" MinVersion="7.2208.15002.0" />
"@
} else {
@"
    <uap3:MainPackageDependency Name="$MainPackageName" />
"@
}

$appxManifest = @"
<?xml version="1.0" encoding="utf-8"?>
<Package
  xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
  xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10"
  xmlns:uap3="http://schemas.microsoft.com/appx/manifest/uap/windows10/3"
  IgnorableNamespaces="uap uap3">
  <Identity Name="$pkgIdentity" Publisher="$Publisher" Version="$PackageVersion" ProcessorArchitecture="$Architecture" />
  <Properties>
    <DisplayName>Horizon Engine $EngineId</DisplayName>
    <PublisherDisplayName>MegaBytesMe</PublisherDisplayName>
    <Logo>Assets\StoreLogo.png</Logo>
  </Properties>
  <Dependencies>
    <TargetDeviceFamily Name="Windows.Universal" MinVersion="10.0.15063.0" MaxVersionTested="10.0.26100.0" />
$depsXml  </Dependencies>
  <Resources>
    <Resource Language="en-us" />
  </Resources>
$appElement</Package>
"@
[IO.File]::WriteAllText((Join-Path $stage 'AppxManifest.xml'), $appxManifest, [Text.UTF8Encoding]::new($false))

$sdkBin = if ($env:HORIZON_UWP_PREPARED_ENV -and $env:WindowsSdkDir -and $env:WindowsSDKVersion) {
    Join-Path $env:WindowsSdkDir "bin\$($env:WindowsSDKVersion.TrimEnd('\','/'))\x64"
} else {
    [Environment]::ExpandEnvironmentVariables('%ProgramFiles(x86)%\Windows Kits\10\bin\10.0.26100.0\x64')
}
$makeAppx = Join-Path $sdkBin 'makeappx.exe'
$signTool = Join-Path $sdkBin 'signtool.exe'

$outAppx = Join-Path $OutputDirectory "${pkgIdentity}_${Architecture}.appx"
$makeLog = Join-Path $OutputDirectory "makeappx-${pkgIdentity}-${Architecture}.log"
& $makeAppx pack /d $stage /p $outAppx /o *> $makeLog
if ($LASTEXITCODE -ne 0) { throw "MakeAppx failed ($LASTEXITCODE); see $makeLog" }

if ($Sign) {
    & $signTool sign /fd SHA256 /sha1 $CertThumbprint $outAppx | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "SignTool failed ($LASTEXITCODE) for $outAppx" }
}

$appxHash = (Get-FileHash -LiteralPath $outAppx -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host "Optional Engine Package: $outAppx (SHA256=$appxHash, BridgeSHA256=$bridgeHash)"
