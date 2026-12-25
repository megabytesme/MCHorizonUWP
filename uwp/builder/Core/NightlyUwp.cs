namespace Horizon.Builder.Core;

public static class NightlyUwp
{
    public const string UpstreamCommit = "0b14f8acfd97fa2c750e42795249dcc981178ca4";
    public const string November20Commit = "0a875da91dbb0fdcb7ba8c42c11341aa229af51a";
    public const string November20SourceTag = "nightly-source/2026-11-20-0a875da";
    public const string December20Commit = "c666da0ce8ba97d5542e9d321d40f9df10455e29";
    public const string December20SourceTag = "nightly-source/2026-12-20-c666da0";
    public const string December20Patch = "0.1.20";
    public const string December20Client = "0.2.0";
    public const string December20MinecraftVersion = "26.3";
    internal const int December20PrepareOutputVersion = 5;
    public const string December23Commit = "02ad9d395efdaf57fb65793063ca027f51be1ee9";
    public const string December23SourceTag = "nightly-source/2026-12-23-02ad9d3";
    public const string December23Patch = "0.2.0";
    public const string December23Client = "0.2.0";
    public const string December23MinecraftVersion = "26.4.1";
    internal const int December23PrepareOutputVersion = 6;
    // Reproducible archive of third_party/wgpu-dx11 (31.0.1) with dx12-uwp-hdr-surface, dx12-uwp-hdr-recovery, and arm32-lumia-g1-g2-g3 baked in.
    internal const string December23WgpuArchiveHash = "fe29e51ac56d6017d7a97d3659deb87199c491f75ad2f1a687196ec8f2d54d1d";
    // Upstream commit fb1135c6020 switched Horizon from MIT to LGPL-3.0-or-later (2026-11-15).
    internal const string MitLastCommit = "59dff1a36bb3a2308f120480e57a2e01c4ba1aae";
    internal const string LgplStartCommit = "fb1135c6020b09ba8d4645bd70b0a94a405f8ad1";
    public const string Patch012Commit = "e797c725ad99ef311db216de7f41a2e6593353db";
    public const string November20Patch = "0.1.15";
    public const string HdrPatch = "0.1.16";
    public const string HdrClient = "0.1.18";
    public const string ClassicPackGuardPatch = "0.1.17";
    public const string GraphicsCompatibilityPatch = "0.1.18";
    public const string NarratorPatch = "0.1.19";
    public const string NarratorClient = "0.1.19";
    internal const string HdrWgpuPatchHash = "4c31f9349e28d294fa6d1663a6c4d3cacc134a9a4c8b1e2aea63688230e0c934";
    internal const string ArmLumiaWgpuPatchHash = "579e5ed7194d6855b1f5c78e6acd2231bf3bcea9ab05d737a9e097c2215811f9";
    internal const string ArmLumiaHorizonPatchHash = "8ae499e18e23ac6979d553633c64b9b2f1533910a0d5a62c095bf4901b974c4a";
    internal const string HdrBridgeFeaturePatchHash = "c449c46562fbc802cbe0341227921d1d93a27706e091a35cdd0a8c9ece1e3234";
    internal const string HdrBridgeManifestHash = "7ef2a0100cf799e1472187d0a4905065d575106c56dbdeda9ba54b072ecca516";
    internal const string HdrBridgeConfiguredManifestHash = "ebd774643d7fce532beaa169ddaac42e91dde4d5dadebdef93b2728e074566e5";
    // Git applies the embedded text addition with Windows line endings.
    internal const string HdrWgpuRecoveryPatchHash = "f2c0dd2ed62e2456eb2ca74aa7328225e92513b7d12a290090ce02516cc583be";
    public const string November20Client = "0.1.17";
    private const string November20InitialPatch = "0.1.13";
    private const string November20InitialClient = "0.1.14";
    private const string November20RuntimeClient = "0.1.15";
    private const string November20DrsPatch = "0.1.14";
    private const string November20DrsClient = "0.1.16";
    public const string PatchVersion = "0.1.5";
    public const string ClientVersion = "0.1.6";
    public const string CandidatePatchVersion = "0.1.12";
    public const string CandidateClientVersion = StreamingAudioClientVersion;
    private const string StreamingAudioClientVersion = "0.1.13";
    private const string FixedWgpuPatchVersion = "0.1.11";
    private const string FixedWgpuClientVersion = "0.1.12";
    private const string MobileControlsPatchVersion = "0.1.10";
    private const string MobileControlsClientVersion = "0.1.11";
    private const string ArmHudPatchVersion = "0.1.9";
    private const string ArmHudClientVersion = "0.1.10";
    private const string LegacyRendererPatchVersion = "0.1.8";
    private const string LegacyRendererClientVersion = "0.1.9";
    private const string CodeRuntimePatchVersion = "0.1.7";
    private const string CodeRuntimeClientVersion = "0.1.8";
    public const string EmbeddedPatchVersion = "0.1.6";
    public const string EmbeddedClientVersion = "0.1.7";
    internal const string WasmtimeConfig = ".cargo/wasmtime-uwp.toml";
    internal const string WasmtimeArchive = "uwp/wasm-abi-probe/wasmtime-50.0.2.crate";
    internal const string WasmStandardLibrary = "uwp/wasm-abi-probe/horizon-wasm-std.wasm";
    internal const int ResourceSchema = 7;
    internal const int PrepareOutputVersion = 5;
    public const string PublicNativeModsUnavailable =
        "Public native SDK mods are unavailable for this Nightly because the SDK build and mixin pipeline have not been validated for UWP.";

    // GitHub codeload ZIP for megabytesme/wgpu-dx11 commit 4c24e58de1ee12b9dd3a81cc4490662353011c30.
    internal const string WgpuArchiveHash = "4c8769b47eea565ca994d4699ff72e70f6647613b6205c8daa52f2b04a743eaa";
    internal const string WgpuPatchHash = "ee0a57e971221a3b705ca8434b67ea2f2909fb8b3b21444163e0bf5be44046e4";
    // Local git archive of aa7b65c43ef008d0a92d20fcdf9f10fa0883f157, including the upload-shadow commit.
    internal const string FixedWgpuArchiveHash = "8de8795116083533812728a855144a5f5e229d0562ef07990393bc5124c48c2e";

    public static bool IsDecember20(string? commit) => string.Equals(commit, December20Commit, StringComparison.OrdinalIgnoreCase);

    public static bool IsDecember23(string? commit) => string.Equals(commit, December23Commit, StringComparison.OrdinalIgnoreCase);

    private static bool IsNovember20(string? commit) => string.Equals(commit, November20Commit, StringComparison.OrdinalIgnoreCase);

    private static bool IsNovember20Client(string? client) =>
        client is November20InitialClient or November20RuntimeClient or November20DrsClient or November20Client or HdrClient or NarratorClient;

    private static bool IsDecember20Recipe(string patch, string client) =>
        (patch, client) is (December20Patch, December20Client);

    private static bool IsDecember23Recipe(string patch, string client) =>
        (patch, client) is (December23Patch, December23Client);

    private static bool IsNovember20Recipe(string patch, string client) =>
        (patch, client) is (November20InitialPatch, November20InitialClient or November20RuntimeClient)
            or (November20DrsPatch, November20DrsClient)
            or (November20Patch, November20Client)
            or (HdrPatch or ClassicPackGuardPatch or GraphicsCompatibilityPatch, HdrClient)
            or (NarratorPatch, NarratorClient);

    public static bool Matches(string? commit) =>
        IsDecember23(commit) || IsDecember20(commit) || IsNovember20(commit) || string.Equals(commit, UpstreamCommit, StringComparison.OrdinalIgnoreCase);

    public static string MinecraftVersionFor(string? upstreamCommit) =>
        IsDecember23(upstreamCommit) ? December23MinecraftVersion : IsDecember20(upstreamCommit) ? December20MinecraftVersion : LocalRecipe.MinecraftVersion;

    public static int PrepareOutputVersionFor(string? upstreamCommit) =>
        IsDecember23(upstreamCommit) ? December23PrepareOutputVersion : IsDecember20(upstreamCommit) ? December20PrepareOutputVersion : PrepareOutputVersion;

    /// <summary>Returns the upstream Horizon license SPDX identifier for the pinned commit.</summary>
    public static string LicenseForCommit(string? upstreamCommit)
    {
        if (string.Equals(upstreamCommit, LocalRecipe.UpstreamNightlyCommit, StringComparison.OrdinalIgnoreCase)
            || string.Equals(upstreamCommit, Patch012Commit, StringComparison.OrdinalIgnoreCase)
            || string.Equals(upstreamCommit, MitLastCommit, StringComparison.OrdinalIgnoreCase))
            return "MIT";
        return "LGPL-3.0-or-later";
    }

    internal static string Date(string commit) =>
        IsDecember23(commit) ? "2026-12-23" : IsDecember20(commit) ? "2026-12-20" : IsNovember20(commit) ? "2026-11-20" : "2026-11-18";

    internal static bool IsClient(string? version) =>
        version is ClientVersion or EmbeddedClientVersion or CodeRuntimeClientVersion
            or LegacyRendererClientVersion or ArmHudClientVersion or MobileControlsClientVersion
            or FixedWgpuClientVersion or CandidateClientVersion or December23Client || IsNovember20Client(version);

    public static bool SupportsNativeSource(string patch, string client) =>
        (patch, client) is (EmbeddedPatchVersion, EmbeddedClientVersion)
            or (CodeRuntimePatchVersion, CodeRuntimeClientVersion)
            or (LegacyRendererPatchVersion, LegacyRendererClientVersion)
            or (ArmHudPatchVersion, ArmHudClientVersion)
            or (MobileControlsPatchVersion, MobileControlsClientVersion)
            or (FixedWgpuPatchVersion, FixedWgpuClientVersion)
            or (CandidatePatchVersion, CandidateClientVersion)
            || IsNovember20Recipe(patch, client)
            || IsDecember20Recipe(patch, client)
            || IsDecember23Recipe(patch, client);

    internal static bool UsesPackagedCodeRuntime(string? client, TargetProfile target) =>
        (client is CodeRuntimeClientVersion or LegacyRendererClientVersion or ArmHudClientVersion
            or MobileControlsClientVersion or FixedWgpuClientVersion or CandidateClientVersion or December23Client
            || IsNovember20Client(client))
            && target is TargetProfile.DesktopX64 or TargetProfile.DesktopX86 or TargetProfile.SurfaceProX;

    internal static bool UsesLegacyArm32Wasm(string? client, TargetProfile target) =>
        (IsNovember20Client(client) || client == December23Client) && target == TargetProfile.WindowsMobile;

    internal static bool UsesWasmRuntime(string? client, TargetProfile target) =>
        UsesPackagedCodeRuntime(client, target) || UsesLegacyArm32Wasm(client, target);

    internal static bool UsesBakedWgpu31(string? client) => client == December23Client;

    internal static bool UsesHdrWgpu(string? client) => client is HdrClient or NarratorClient;

    internal static bool UsesFixedWgpu(string? client) =>
        client is FixedWgpuClientVersion or StreamingAudioClientVersion || IsNovember20Client(client);

    internal static bool MatchesRecipe(string commit, string patch, string client) =>
        IsDecember23(commit)
            ? IsDecember23Recipe(patch, client)
            : IsDecember20(commit)
                ? IsDecember20Recipe(patch, client)
                : IsNovember20(commit)
                    ? IsNovember20Recipe(patch, client)
                    : string.Equals(commit, UpstreamCommit, StringComparison.OrdinalIgnoreCase)
                        && ((patch, client) is (PatchVersion, ClientVersion)
                            || (!IsNovember20Client(client) && client != December23Client && SupportsNativeSource(patch, client)));

    internal static string GameBuildId(string architecture, string patch = PatchVersion, string client = ClientVersion)
    {
        var commit = patch == December20Patch ? December20Commit : client == December23Client ? December23Commit : IsNovember20Client(client) ? November20Commit : UpstreamCommit;
        return $"mchorizonuwp-{client}-patch-{patch}-{architecture}-{commit}";
    }
}
