using System.Diagnostics;
using System.Formats.Tar;
using System.Runtime.InteropServices;
using System.Text;
using System.Xml.Linq;

namespace Horizon.Builder.Core;

public sealed record LocalBuildResult(string Workspace, string UnsignedPackage, string? SoundWarning,
    string? ResourceFrameworkPackage = null, SignedPackageOutput? SignedOutput = null);

/// <summary>Runs only the pinned local recipe in a fresh, builder-owned workspace.</summary>
public static class LocalBuildRunner
{
    public static int CargoJobCount(int processors, long memoryBytes, int requestedJobs = 0)
    {
        const long gib = 1024L * 1024 * 1024;
        var memoryJobs = Math.Max(1, (memoryBytes - Math.Min(memoryBytes, 2 * gib)) / (2 * gib));
        var automatic = (int)Math.Min(Math.Max(1, processors), memoryJobs);
        return requestedJobs <= 0 ? automatic : Math.Min(Math.Max(1, processors), Math.Max(1, requestedJobs));
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MemoryStatus
    {
        public uint Length, MemoryLoad;
        public ulong TotalPhysical, AvailablePhysical, TotalPageFile, AvailablePageFile, TotalVirtual, AvailableVirtual, AvailableExtendedVirtual;
    }
    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GlobalMemoryStatusEx(ref MemoryStatus status);
    private static long AvailableBuildMemory()
    {
        if (!OperatingSystem.IsWindows()) return GC.GetGCMemoryInfo().TotalAvailableMemoryBytes;
        var status = new MemoryStatus { Length = (uint)Marshal.SizeOf<MemoryStatus>() };
        if (!GlobalMemoryStatusEx(ref status)) return GC.GetGCMemoryInfo().TotalAvailableMemoryBytes;
        return (long)Math.Min(Math.Min(status.TotalPhysical, status.AvailablePageFile), (ulong)long.MaxValue);
    }
    internal static int CurrentCargoJobCount(int requestedJobs = 0) => CargoJobCount(Environment.ProcessorCount, AvailableBuildMemory(), requestedJobs);
    internal static string SignedOutputDirectoryName(string architecture) => architecture switch
    {
        "x64" => "x64",
        "x86" => "x86",
        "arm64" => "arm64",
        "arm" => "arm32",
        _ => throw new ArgumentOutOfRangeException(nameof(architecture), architecture, "Unsupported UWP package architecture."),
    };
    internal static string SharedCargoTargetDirectory => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "MCHorizonUWP", "Cache", "CargoTarget");

    public static async Task<LocalBuildResult> RunAsync(string source, string? resources, BuildSelection selection,
        IProbe probe, IProgress<string>? progress = null, string? minecraftDirectory = null)
        => await RunCoreAsync(source, resources, selection, probe, progress, minecraftDirectory, null, null);

    /// <summary>Build the exact split-source recipe and sign its output. Other catalog versions need their own recipe.</summary>
    public static async Task<LocalBuildResult> RunPreparedAsync(PreparedRelease release, string? resources, BuildSelection selection,
        IProbe probe, IProgress<string>? progress = null, string? minecraftDirectory = null, Func<int>? requestedCargoJobs = null)
    {
        ValidatePreparedRelease(release, selection);
        var workspaceBase = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".huwp", "b");
        Directory.CreateDirectory(workspaceBase);
        var root = Path.Combine(workspaceBase, "r" + Guid.NewGuid().ToString("N")[..15]);
        var snapshot = Path.Combine(root, "source");
        CopyPreparedSource(release.SourceDirectory, snapshot);
        var isolatedRelease = release.WithSourceDirectory(snapshot);
        return await RunCoreAsync(snapshot, resources, selection, probe, progress, minecraftDirectory, isolatedRelease, requestedCargoJobs);
    }

    internal static void ValidatePreparedRelease(PreparedRelease release, BuildSelection selection)
    {
        ArgumentNullException.ThrowIfNull(release);
        var arch = selection.Target switch { TargetProfile.DesktopX64 => "x64", TargetProfile.DesktopX86 => "x86",
            TargetProfile.SurfaceProX => "arm64", TargetProfile.WindowsMobile => "arm", _ => "" };
        if (!release.Compatibility.Allowed)
            throw new InvalidOperationException(release.Compatibility.Reason);
        if (arch.Length == 0 || release.Architecture != arch || release.BuilderVersion != CatalogTrust.BuilderVersion)
            throw new InvalidOperationException("The prepared release does not match this Builder version and target architecture.");
        if (RecipeBlocker(release.Patch, release.Client) is { } blocker)
            throw new InvalidOperationException(blocker);
        if (NightlyUwp.Matches(release.Patch.UpstreamCommit))
        {
            if (selection.RegistryNativeMods is { Count: > 0 })
                throw new InvalidOperationException(NightlyUwp.PublicNativeModsUnavailable);
        }
        if (selection.EmbedsNativeSources && (!NightlyUwp.Matches(release.Patch.UpstreamCommit)
            || !NightlyUwp.SupportsNativeSource(release.Patch.Version, release.Client.Version)))
            throw new InvalidOperationException("Native source builds require a compatible Horizon UWP Nightly patch and client.");
    }

    /// <summary>Explains why a catalog pair cannot run through this Builder's local recipe.</summary>
    public static string? RecipeBlocker(CatalogPatch patch, CatalogClient client)
    {
        if (patch.Bridge != client.Bridge)
            return "The Horizon patch and UWP client require different bridge interfaces.";
        if (patch.UpstreamCommit.Length != 40 || patch.UpstreamCommit.Any(character => !Uri.IsHexDigit(character)))
            return "The Horizon patch does not pin a valid source revision.";
        if (NightlyUwp.Matches(patch.UpstreamCommit))
            return NightlyUwp.MatchesRecipe(patch.UpstreamCommit, patch.Version, client.Version)
                ? null : "This UWP Nightly requires its matching patch and client.";
        if (NightlyUwp.IsClient(client.Version))
            return "This client requires the matching UWP Nightly.";
        return client.Version is "0.1.3" or "0.1.4" or LocalRecipe.ClientVersion
            ? null : $"This Builder has no recipe for UWP client {client.Version}.";
    }

    private static async Task<LocalBuildResult> RunCoreAsync(string source, string? resources, BuildSelection selection,
        IProbe probe, IProgress<string>? progress, string? minecraftDirectory, PreparedRelease? release, Func<int>? requestedCargoJobs)
    {
        int CaptureCargoJobs(string step)
        {
            var requested = requestedCargoJobs?.Invoke() ?? 0;
            var jobs = CurrentCargoJobCount(requested);
            progress?.Report($"Starting Cargo compile for {step} with {jobs} parallel jobs{(requested <= 0 ? " (automatic, memory-aware)" : " (selected limit)")}. The build-speed setting is now locked for this run.");
            return jobs;
        }

        var secureArm32 = selection.Target == TargetProfile.WindowsMobile && release is not null
            && NightlyUwp.Matches(release.Patch.UpstreamCommit)
            && File.Exists(Path.Combine(source, "uwp", "arm32-deps", "Cargo.nightly-native-tls.lock"));
        var plan = LocalRecipe.Plan(selection, release?.Patch, release?.Client.Version, secureArm32);
        var sourceMods = selection.TrustedNativeSourceFolders?.Select(Path.GetFullPath).ToArray() ?? [];
        if (sourceMods.Length != 0 && release is null)
            throw new InvalidOperationException("Native source builds require an authenticated release.");
        if (release is null) await LocalRecipe.ValidateSourceAsync(source, probe);
        else if (!Directory.Exists(source)) throw new DirectoryNotFoundException("The prepared release source is missing.");
        var existingFramework = selection.ValidatedExistingResourceFramework;
        LocalRecipe.ValidateResourceSelection(selection, resources, minecraftDirectory, release?.Patch.UpstreamCommit);
        var workspaceBase = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".huwp", "b");
        if (existingFramework is null)
        {
            if (ResourcesContainWorkspace(resources!, workspaceBase))
                throw new InvalidOperationException("Choose a resource directory that does not contain the builder workspace.");
            if (release is not null && ResourcesContainWorkspace(resources!, Path.GetDirectoryName(Path.GetFullPath(source))!))
                throw new InvalidOperationException("Choose a resource directory that does not contain the release workspace.");
            ValidateResourceTree(resources!);
        }
        var targetArchitecture = selection.Target switch { TargetProfile.DesktopX64 => "x64", TargetProfile.DesktopX86 => "x86",
            TargetProfile.SurfaceProX => "arm64", TargetProfile.WindowsMobile => "arm", _ => throw new ArgumentOutOfRangeException(nameof(selection)) };
        var compactSdk = release is null ? null : PrivateWindowsSdk.FindReady(probe, [targetArchitecture, "x64"]);
        var msvcToolset = release is null ? null : VisualCppInstallation.FindLinkToolset(probe, targetArchitecture)?.Toolset;
        var signTool = release is null ? Path.Combine(probe.EnvironmentValue("ProgramFiles(x86)") ?? @"C:\Program Files (x86)",
            "Windows Kits", "10", "bin", "10.0.26100.0", "x64", "signtool.exe")
            : Path.Combine(compactSdk ?? throw new InvalidOperationException("The compact Windows SDK is missing."), "bin", PrivateWindowsSdk.Version, "x64", "signtool.exe");
        if (release is not null && !probe.FileExists(signTool))
            throw new FileNotFoundException("The signing tool for this recipe is missing.", signTool);
        string? angleBin = null;
        {
            var triplet = selection.Target switch { TargetProfile.WindowsMobile => "arm-uwp-local", TargetProfile.SurfaceProX => "arm64-uwp-local", TargetProfile.DesktopX86 => "x86-uwp-local", _ => "x64-uwp-local" };
            var vcpkgRoot = selection.Target switch { TargetProfile.WindowsMobile => "vcpkg-arm32", TargetProfile.SurfaceProX => "vcpkg", TargetProfile.DesktopX86 => "vcpkg-x86", _ => "vcpkg-x64" };
            var candidate = Path.Combine(Path.GetFullPath(source), ".local", vcpkgRoot, "installed", triplet, "bin");
            if (new[] { "libEGL.dll", "libGLESv2.dll" }.All(name => File.Exists(Path.Combine(candidate, name))))
                angleBin = candidate;
        }
        var unifiedToolchain = release is not null;
        string? toolchainRoot = null;
        var blockers = LocalRecipe.ToolchainBlockers(selection, probe, await LocalRecipe.InspectRustAsync(probe),
            splitRelease: release is not null, unifiedToolchain: unifiedToolchain, compactToolchain: release is not null);
        if (blockers.Count != 0) throw new InvalidOperationException(string.Join(" ", blockers));
        var hostExecutable = release is null ? null : RequirePrebuiltHost(source, targetArchitecture);
        progress?.Report(release is null ? "Creating an isolated snapshot of the pinned source revision." : "Using the authenticated release source workspace.");
        var root = release is null ? await CreateSnapshotAsync(source, probe)
            : Directory.GetParent(Path.GetFullPath(source))?.FullName ?? throw new InvalidOperationException("Invalid release workspace.");
        var targetCache = release is null ? Path.Combine(root, "cargo-target")
            : Path.Combine(SharedCargoTargetDirectory, release.BuildCacheKey, targetArchitecture);
        Directory.CreateDirectory(targetCache);
        await using var targetLease = await PinnedDownload.AcquireLeaseAsync(Path.Combine(targetCache, ".builder.lock"));
        var snapshot = release is null ? Path.Combine(root, "source") : Path.GetFullPath(source);
        if (release is not null && release.Client.Version is "0.1.0" or "0.1.1")
            ClientToolchainBackport.Apply(snapshot, release.Client.Version);
        if (release is not null)
            ClientTlsBackport.Apply(snapshot, release.Client.Version);
        if (release is not null)
            ClientUwpSourceBackport.Apply(snapshot, release.Client.Version, release.Patch.UpstreamCommit);
        var cargo = probe.FindOnPath("cargo.exe")!;
        var python = probe.FindOnPath("python.exe")!;
        var system = Environment.GetFolderPath(Environment.SpecialFolder.System);
        var cmd = Path.Combine(system, "cmd.exe");
        var powershell = Path.Combine(system, "WindowsPowerShell", "v1.0", "powershell.exe");
        var jobs = CurrentCargoJobCount();

        CompactEnvironment? compact = null;
        if (release is not null)
        {
            var clang = ClangFinder.Find(probe) ?? throw new InvalidOperationException("The compact LLVM C compiler is missing. Check setup again.");
            var rustLld = await LocalRecipe.FindRustLinkerAsync(probe);
            progress?.Report($"Preparing the {targetArchitecture} UWP C runtime shim with compact Clang.");
            compact = PrebuiltToolchain.Create(snapshot, compactSdk!, targetArchitecture, clang, rustLld, msvcToolset!,
                Path.Combine(root, "prebuilt-linker"), probe);
        }
        IReadOnlyList<string>? dependencies = null;
        if (release is not null)
        {
            await WinUiBootstrap.EnsureAsync(WinUiBootstrap.PrivateProfile, root, targetArchitecture, progress);
            progress?.Report("Checking the Microsoft frameworks needed to install on the target.");
            dependencies = await FrameworkDependencies.FindAsync(targetArchitecture,
                probe.EnvironmentValue("ProgramFiles(x86)") ?? @"C:\Program Files (x86)",
                WinUiBootstrap.PrivateProfile, signTool, root);
        }

        if (selection.RegistryNativeMods is { Count: > 0 } selectedMods)
        {
            if (release is null) throw new InvalidOperationException("Native registry mods require an authenticated source release.");
            var hostEnvironment = new Dictionary<string, string>(compact!.Cargo, StringComparer.OrdinalIgnoreCase);
            hostEnvironment["CARGO_TARGET_DIR"] = targetCache;
            jobs = CaptureCargoJobs("the native-mod tool");
            hostEnvironment["CARGO_BUILD_JOBS"] = jobs.ToString(System.Globalization.CultureInfo.InvariantCulture);
            snapshot = await NativeModBuild.ApplyAsync(snapshot, root, selectedMods, cargo, hostEnvironment,
                release.Patch.UpstreamCommit, selection.RegistryNativeModVersions, progress);
        }

        var rustSource = Path.Combine(snapshot, ".local", "builder-rust-std");
        var rustLibrary = Path.Combine(rustSource, "library");
        var rustPatches = new[] { "stdio", "file-open", "module", "runtime" }
            .Select(name => Path.Combine(rustSource, "horizon-" + name + "-uwp.patch"));
        if (Directory.Exists(rustSource))
        {
            if (!Directory.Exists(rustLibrary) || rustPatches.Any(path => !File.Exists(path)))
                throw new InvalidDataException("The existing private Rust source copy is incomplete. Preserve it and choose a new prepared release workspace.");
            progress?.Report("Reusing the prepared private Rust standard-library source.");
        }
        else
        {
            progress?.Report("Preparing a private copy of the Rust standard library.");
            await RunProcess(powershell, snapshot, ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "uwp/rust-std/prepare-source.ps1", "-Destination", ".local/builder-rust-std", "-Toolchain", LocalRecipe.RustToolchain]);
        }

        var arm = selection.Target == TargetProfile.WindowsMobile;
        if (arm)
        {
            progress?.Report(secureArm32 ? "Preparing ARM32 online TLS dependencies." : "Preparing the ARM32 offline dependency overrides.");
            await RunProcess(python, snapshot, secureArm32 ? ["uwp/arm32-deps/prepare-native-tls.py"] : ["uwp/arm32-deps/prepare.py", "--offline-arm32"],
                new Dictionary<string, string> { ["RUSTUP_TOOLCHAIN"] = LocalRecipe.RustToolchain });
            if (NightlyUwp.Matches(release?.Patch.UpstreamCommit))
                File.Copy(Path.Combine(snapshot, "uwp", "arm32-deps", secureArm32 ? "Cargo.nightly-native-tls.lock" : "Cargo.nightly-offline.lock"),
                    Path.Combine(snapshot, "uwp", "game-bridge", "Cargo.lock"), overwrite: true);
        }

        var packagedCode = NightlyUwp.UsesPackagedCodeRuntime(release?.Client.Version, selection.Target);
        var wasmRuntime = NightlyUwp.UsesWasmRuntime(release?.Client.Version, selection.Target);
        if (wasmRuntime)
        {
            var git = probe.FindOnPath("git.exe") ?? throw new InvalidOperationException("Git is required to stage Wasmtime.");
            progress?.Report("Staging the pinned Wasmtime runtime for the Horizon mod host.");
            var stageWasm = new List<string> { "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                "uwp/wasm-abi-probe/stage-runtime.ps1", "-Workspace", snapshot,
                "-WasmtimeArchive", Path.Combine(snapshot, NightlyUwp.WasmtimeArchive), "-VendorOnly", "-Git", git };
            if (NightlyUwp.UsesLegacyArm32Wasm(release?.Client.Version, selection.Target))
                stageWasm.Add("-LegacyArm32");
            await RunProcess(powershell, snapshot, stageWasm, progress: progress, captureFailureOutput: true);
        }

        string? embeddedNative = null;
        PackagedNativeBuild? nativeModpack = null;
        if (sourceMods.Length != 0)
        {
            var buildId = NightlyUwp.GameBuildId(targetArchitecture, release!.Patch.Version, release.Client.Version);
            progress?.Report($"Preparing {sourceMods.Length} trusted native source project(s).");
            var nativePython = await PrivatePython.EnsureAsync(python, PrivatePython.Root, Path.Combine(root, "downloads"), requireToml: true);
            if (packagedCode)
            {
                nativeModpack = await PackagedNativeBuild.StageAsync(snapshot, nativePython, targetArchitecture, buildId, sourceMods, progress);
            }
            else
            {
                const string stager = "uwp/native-mod-probe/stage-source.py";
                if (!File.Exists(Path.Combine(snapshot, stager)))
                    throw new InvalidOperationException("The selected client bundle predates embedded native source support.");
                var stageArgs = new List<string> { "-I", stager, "--workspace", snapshot, "--architecture", targetArchitecture, "--game-build-id", buildId, "--trust-native-source" };
                foreach (var folder in sourceMods)
                {
                    stageArgs.Add("--source");
                    stageArgs.Add(folder);
                }
                await RunProcess(nativePython, snapshot, stageArgs, progress: progress, captureFailureOutput: true);
                embeddedNative = Path.Combine(snapshot, "uwp", "game-bridge", "embedded-native", "horizon-native-mods");
            }
        }

        progress?.Report(release is null ? "Preparing the Visual C++ environment." : "Preparing the compact Rust and Clang environment.");
        var vcEnvironment = compact is null ? await VisualCppEnvironment(cmd, selection.Target, probe, splitRelease: false, unifiedRoot: null)
            : new Dictionary<string, string>(compact.Cargo, StringComparer.OrdinalIgnoreCase);
        vcEnvironment["CARGO_TARGET_DIR"] = targetCache;
        if (release is not null)
            vcEnvironment["HORIZON_UWP_RUST_LLD"] = await LocalRecipe.FindRustLinkerAsync(probe);
        // Never inherit an unrelated client ID from the parent environment.
        vcEnvironment["HORIZON_MSA_CLIENT_ID"] = selection.ValidatedMicrosoftClientId ?? "";
        var upstreamCommit = release?.Patch.UpstreamCommit ?? LocalRecipe.UpstreamNightlyCommit;
        var upstreamShortCommit = upstreamCommit[..7];
        vcEnvironment["HORIZON_VERSION"] = release is null ? LocalRecipe.UpstreamReleaseVersion : "source-" + upstreamShortCommit;
        vcEnvironment["HORIZON_NIGHTLY"] = release is null ? LocalRecipe.UpstreamNightly : "source " + upstreamShortCommit;
        vcEnvironment["HORIZON_UPSTREAM_COMMIT"] = upstreamCommit;
        if (NightlyUwp.Matches(upstreamCommit))
        {
            var date = NightlyUwp.Date(upstreamCommit);
            vcEnvironment["HORIZON_VERSION"] = $"nightly-{date}-{upstreamShortCommit}";
            vcEnvironment["HORIZON_NIGHTLY"] = $"{date} {upstreamShortCommit}";
            vcEnvironment["HORIZON_GAME_BUILD_ID"] = NightlyUwp.GameBuildId(targetArchitecture, release!.Patch.Version, release.Client.Version);
        }
        vcEnvironment["HORIZON_UWP_PORT_REF"] = release is null ? LocalRecipe.SourceCommit : "client-v" + release.Client.Version;
        vcEnvironment["HORIZON_UWP_XAML_SHELL"] = "1";
        vcEnvironment["RUSTC_BOOTSTRAP"] = "1";
        vcEnvironment["__CARGO_TEST_CHANNEL_OVERRIDE_DO_NOT_USE_THIS"] = "nightly";
        vcEnvironment["__CARGO_TESTS_ONLY_SRC_ROOT"] = Path.Combine(snapshot, ".local", "builder-rust-std", "library");
        vcEnvironment["CARGO_BUILD_JOBS"] = CurrentCargoJobCount().ToString(System.Globalization.CultureInfo.InvariantCulture);
        if (selection.Target == TargetProfile.SurfaceProX)
        {
            vcEnvironment["CC_aarch64_uwp_windows_msvc"] = ClangFinder.Find(probe) ?? throw new InvalidOperationException("Clang is missing.");
        }
        if (arm)
        {
            vcEnvironment["CC_thumbv7a_uwp_windows_msvc"] = ClangFinder.Find(probe) ?? throw new InvalidOperationException("Clang is missing.");
            vcEnvironment["CFLAGS_thumbv7a_uwp_windows_msvc"] = "-DWINAPI_FAMILY=WINAPI_FAMILY_APP";
            vcEnvironment["HORIZON_DX11_FL91_WAIT_GETDATA_FLUSH"] = "1";
        }
        progress?.Report("Fetching missing Cargo dependencies from configured registries.");
        try
        {
            await RunProcess(cargo, snapshot, plan.Steps.Single(step => step.Name == "Fetch Cargo dependencies").Arguments, vcEnvironment, progress: progress);
        }
        catch (InvalidOperationException error)
        {
            throw new InvalidOperationException("Cargo could not fetch dependencies. Check the internet connection and configured Cargo registries. " + error.Message, error);
        }

        var packageResources = existingFramework is not null ? null : selection.PrepareSounds
            ? await PrepareSoundResourcesAsync(snapshot, resources!, minecraftDirectory!, probe, progress, toolchainRoot, compact?.Cargo, requestedCargoJobs, targetCache)
            : Path.GetFullPath(resources!);

        progress?.Report("Building the game bridge. This may take several minutes.");
        try
        {
            jobs = CaptureCargoJobs("the Horizon game bridge");
            vcEnvironment["CARGO_BUILD_JOBS"] = jobs.ToString(System.Globalization.CultureInfo.InvariantCulture);
            var bridgeArguments = plan.Steps.Single(step => step.Name == "Build game bridge").Arguments
                .Select(argument => argument == ".local/builder-target" ? targetCache : argument).ToArray();
            await RunProcess(cargo, snapshot, bridgeArguments, vcEnvironment, progress: progress, captureFailureOutput: true);
        }
        catch (InvalidOperationException error)
        {
            throw new InvalidOperationException("The offline Cargo build failed. Check that the required toolchain and dependencies are available. " + error.Message, error);
        }

        var arch = selection.Target switch
        {
            TargetProfile.DesktopX64 => "x64",
            TargetProfile.DesktopX86 => "x86",
            TargetProfile.SurfaceProX => "arm64",
            TargetProfile.WindowsMobile => "arm",
            _ => throw new ArgumentOutOfRangeException(nameof(selection)),
        };
        var cachedGameLibrary = Path.Combine(targetCache, selection.RustTarget, "release", "horizon_uwp_game_bridge.lib");
        if (!File.Exists(cachedGameLibrary)) throw new FileNotFoundException("Cargo did not produce the Horizon game bridge library.", cachedGameLibrary);
        var workspaceGameLibrary = Path.Combine(snapshot, ".local", "builder-target", selection.RustTarget, "release", "horizon_uwp_game_bridge.lib");
        Directory.CreateDirectory(Path.GetDirectoryName(workspaceGameLibrary)!);
        File.Copy(cachedGameLibrary, workspaceGameLibrary, overwrite: true);
        vcEnvironment["HORIZON_UWP_XAUDIO"] = "1";
        vcEnvironment["HORIZON_UWP_HTTP"] = "1";
        vcEnvironment["HORIZON_UWP_ACCOUNT"] = "1";
        vcEnvironment["HORIZON_UWP_XAML_SHELL"] = "1";
        var legacyNativeD3d11 = release?.Client.Version is "0.1.3" or "0.1.4";
        vcEnvironment["HORIZON_UWP_NATIVE_D3D11"] = legacyNativeD3d11 ? "1" : "";
        vcEnvironment["HORIZON_UWP_WGPU_D3D11"] = legacyNativeD3d11 ? "" : "1";
        vcEnvironment["HORIZON_UWP_TOUCH_MOD"] = selection.IncludesNativeTouchMod ? "1" : "";
        vcEnvironment["HORIZON_UWP_DX12"] = "1";
        vcEnvironment["HORIZON_UWP_ANGLE"] = angleBin is null ? "" : "1";
        // The UWP client probes available renderers and chooses on the target device.
        vcEnvironment["HORIZON_UWP_DEFAULT_RENDERER"] = "";
        vcEnvironment["HORIZON_UWP_DEVICE_VIBRATION"] = selection.NativeDeviceVibration ? "1" : "";
        vcEnvironment["HORIZON_UWP_GAME_LIB"] = workspaceGameLibrary;
        var hostOutput = Path.Combine(root, "native-host", "game-" + arch);
        vcEnvironment["HORIZON_UWP_BUILD_DIR"] = hostOutput;
        var hostBuildEnvironment = new Dictionary<string, string>(vcEnvironment, StringComparer.OrdinalIgnoreCase);
        if (compact is not null) foreach (var (key, value) in compact.Host) hostBuildEnvironment[key] = value;
        if (release is not null) hostBuildEnvironment["USERPROFILE"] = WinUiBootstrap.PrivateProfile;
        if (nativeModpack is not null)
            await nativeModpack.BuildAsync(cargo, powershell, compactSdk!, msvcToolset!, selection.RustTarget,
                vcEnvironment, hostBuildEnvironment, progress);
        string executable;
        string? gameBridge = null;
        if (release is null)
        {
            progress?.Report("Strict-linking the UWP host.");
            // cmd.exe is required for the checked-in .cmd file. Its command is fixed;
            // selected paths are passed in the working directory or environment only.
            await RunProcess(cmd, snapshot, ["/d", "/c", "uwp\\host\\build-game.cmd", arch], hostBuildEnvironment);
            executable = Path.Combine(hostOutput, "HorizonUWP.exe");
        }
        else
        {
            gameBridge = Path.Combine(hostOutput, "horizon_uwp_game_bridge.dll");
            progress?.Report("Linking the selected Horizon game bridge with Rust's bundled linker.");
            await RunProcess(powershell, snapshot, ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "uwp/host/strict-bridge-link.ps1",
                "-Architecture", arch,
                "-RustLibrary", workspaceGameLibrary,
                "-HostKit", Path.Combine(snapshot, "uwp", "host", "prebuilt", arch),
                "-MsvcToolsetRoot", msvcToolset!,
                "-SdkRoot", compactSdk!,
                "-RustLld", vcEnvironment["HORIZON_UWP_RUST_LLD"],
                "-SentinelObject", Path.Combine(snapshot, "uwp", "host", "prebuilt", arch, "dead-import-sentinels.obj"),
                "-Output", gameBridge], hostBuildEnvironment);
            executable = hostExecutable!;
        }
        var packageDir = Path.Combine(root, "package");
        var manifestPath = Path.Combine(snapshot, "uwp", "host", "AppxManifest.xml");
        var manifest = XDocument.Load(manifestPath);
        var identity = release is null ? null : PackageSigning.GetOrCreateIdentity();
        LocalRecipe.ConfigureManifest(manifest, selection, identity);
        manifest.Save(manifestPath);
        ResourceFramework? framework = null;
        if (selection.UseResourceFramework)
        {
            progress?.Report("Packaging a reusable resource framework from a private snapshot.");
            framework = await ResourceFrameworkPacker.PackAsync(packageResources!, Path.Combine(root, "resource-framework"), progress, identity?.Publisher, compactSdk);
        }
        string? releaseNotes = null;
        var notesCommit = release?.Patch.UpstreamCommit ?? LocalRecipe.UpstreamNightlyCommit;
        if (notesCommit.Equals(LocalRecipe.UpstreamNightlyCommit, StringComparison.OrdinalIgnoreCase))
        {
            try { releaseNotes = await NightlyRelease.FetchPinnedNotesAsync(LocalRecipe.UpstreamNightlyDate, notesCommit); }
            catch (HttpRequestException) { /* Use the checked-in notes for this exact source pin below. */ }
            if (string.IsNullOrWhiteSpace(releaseNotes))
            {
                var pinnedNotes = Path.Combine(snapshot, "uwp", "host", "Assets",
                    $"horizon-release-notes-{LocalRecipe.UpstreamNightlyDate}-{LocalRecipe.UpstreamNightlyShortCommit}.txt");
                if (!File.Exists(pinnedNotes))
                    throw new FileNotFoundException("The release notes for the pinned Horizon nightly are unavailable.", pinnedNotes);
                var fallbackNotes = await File.ReadAllTextAsync(pinnedNotes);
                if (fallbackNotes.Length > 1024 * 1024 || !fallbackNotes.Contains(notesCommit, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException("The checked-in Horizon release notes do not match the pinned nightly.");
                releaseNotes = fallbackNotes;
            }
        }
        else
        {
            releaseNotes = $"<h1>Horizon source {notesCommit[..7]}</h1>" +
                $"<p>This UWP build uses the Horizon upstream source commit <code>{notesCommit}</code>. " +
                "This commit is not associated with a published Horizon nightly release.</p>" +
                $"<p><a href=\"https://github.com/horizon-rust/horizon/commit/{notesCommit}\">View this Horizon commit</a></p>";
        }
        var releaseNotesPath = Path.Combine(root, "horizon-release-notes.txt");
        await File.WriteAllTextAsync(releaseNotesPath, releaseNotes, new System.Text.UTF8Encoding(false));
        progress?.Report("Packaging the unsigned client.");
        var packageArguments = new List<string> { "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "uwp/host/package.ps1", "-Architecture", arch,
            "-Executable", executable, "-OutputDirectory", packageDir,
            "-IdentityName", sourceMods.Length != 0 ? LocalPackageInstaller.NativeTestPackageName
                : identity is null ? "HorizonUWPPrototype" : LocalPackageInstaller.ClientPackageName, "-WinUIFramework", "2.7" };
        if (embeddedNative is not null) { packageArguments.Add("-EmbeddedNativeMods"); packageArguments.Add(embeddedNative); }
        if (gameBridge is not null) { packageArguments.Add("-GameBridge"); packageArguments.Add(gameBridge); }
        if (wasmRuntime)
        {
            packageArguments.Add("-WasmStandardLibrary");
            packageArguments.Add(Path.Combine(snapshot, NightlyUwp.WasmStandardLibrary));
            if (NightlyUwp.UsesLegacyArm32Wasm(release?.Client.Version, selection.Target))
                packageArguments.Add("-LegacyArm32Wasm");
        }
        packageArguments.AddRange(LocalRecipe.ResourceArguments(selection, packageResources, framework?.Name));
        if (angleBin is not null) { packageArguments.Add("-AngleBin"); packageArguments.Add(angleBin); packageArguments.Add("-RequireAngle"); }
        packageArguments.Add("-ReleaseNotes"); packageArguments.Add(releaseNotesPath);
        if (release is not null)
        {
            var metadataPath = Path.Combine(root, "HorizonRelease.json");
            await File.WriteAllBytesAsync(metadataPath, ReleaseMetadata.Serialize(release.Patch, release.Client));
            packageArguments.Add("-ReleaseMetadataPath");
            packageArguments.Add(metadataPath);
        }
        await RunProcess(powershell, snapshot, packageArguments, compact is null ? null : hostBuildEnvironment,
            captureFailureOutput: compact is not null);
        var package = Path.Combine(packageDir, $"HorizonUWP-{arch}.appx");
        if (!File.Exists(package)) throw new InvalidOperationException("The package script did not produce the expected APPX.");
        SignedPackageOutput? signed = null;
        if (identity is not null)
        {
            progress?.Report("Signing the package and exporting its public certificate.");
            var signedOutputRoot = Path.Combine(root, "signed-output");
            Directory.CreateDirectory(signedOutputRoot);
            signed = await PackageOutput.CreateAsync(package, framework?.Package, identity, signTool,
                Path.Combine(signedOutputRoot, SignedOutputDirectoryName(arch)), dependencies);
            if (nativeModpack is not null)
                signed = signed with { NativeModpack = await nativeModpack.PackageAsync(powershell, compactSdk!, signed, identity,
                    new Version(selection.ValidatedPackageVersion), progress) };
        }
        return new(root, package, packageResources is null ? null : LocalRecipe.SoundWarning(packageResources), framework?.Package, signed);
    }

    private static string RequirePrebuiltHost(string source, string architecture)
    {
        var hostRoot = Path.Combine(Path.GetFullPath(source), "uwp", "host", "prebuilt", architecture);
        var executable = Path.Combine(hostRoot, "HorizonUWP.exe");
        foreach (var path in new[] { executable, Path.Combine(hostRoot, "HorizonUWP.winmd"), Path.Combine(hostRoot, "HorizonUWPHost.lib"),
                     Path.Combine(hostRoot, "dead-import-sentinels.obj") })
            if (!File.Exists(path)) throw new FileNotFoundException($"The authenticated client release is missing its prebuilt {architecture} host kit.", path);
        var expected = architecture switch { "x86" => (ushort)0x014c, "x64" => (ushort)0x8664,
            "arm" => (ushort)0x01c4, "arm64" => (ushort)0xaa64, _ => (ushort)0 };
        using var stream = File.OpenRead(executable);
        using var reader = new BinaryReader(stream);
        if (reader.ReadUInt16() != 0x5a4d) throw new InvalidDataException("The prebuilt host is not a PE executable.");
        stream.Position = 0x3c;
        var peOffset = reader.ReadInt32();
        if (peOffset < 0 || peOffset + 6 > stream.Length) throw new InvalidDataException("The prebuilt host has an invalid PE header.");
        stream.Position = peOffset;
        if (reader.ReadUInt32() != 0x4550 || reader.ReadUInt16() != expected)
            throw new InvalidDataException($"The prebuilt host does not match the selected {architecture} architecture.");
        return executable;
    }

    public static async Task<string> CreateSnapshotAsync(string source, IProbe probe)
    {
        await LocalRecipe.ValidateSourceAsync(source, probe);
        // The ARM32 generated bindings contain very long paths. A short
        // user-owned root also avoids packaged-host LocalAppData redirection.
        var root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),
            ".huwp", "b", Guid.NewGuid().ToString("N")[..16]);
        if (Directory.Exists(root) || File.Exists(root)) throw new IOException("The new workspace already exists.");
        var snapshot = Path.Combine(root, "source");
        var archive = Path.Combine(root, "source.tar");
        Directory.CreateDirectory(snapshot);
        var git = probe.FindOnPath("git.exe") ?? throw new InvalidOperationException("Git is required to snapshot the source.");
        var environment = new Dictionary<string, string> { ["GIT_CONFIG_NOSYSTEM"] = "1", ["GIT_CONFIG_GLOBAL"] = "NUL", ["GIT_TERMINAL_PROMPT"] = "0", ["GIT_OPTIONAL_LOCKS"] = "0" };
        await RunProcess(git, source, ["-c", "core.fsmonitor=false", "archive", "--format=tar", "--output", archive, LocalRecipe.SourceCommit], environment);
        ExtractSnapshot(archive, snapshot);
        return root;
    }

    internal static async Task<Dictionary<string, string>> VisualCppEnvironment(string cmd, TargetProfile profile, IProbe probe, bool splitRelease, string? unifiedRoot = null)
    {
        var arm = profile == TargetProfile.WindowsMobile;
        var arm64 = profile == TargetProfile.SurfaceProX;
        var x86 = profile == TargetProfile.DesktopX86;
        var root = arm ? probe.EnvironmentValue("ProgramFiles(x86)") ?? @"C:\Program Files (x86)" : probe.EnvironmentValue("ProgramFiles") ?? @"C:\Program Files";
        var vcvars = unifiedRoot is not null ? Path.Combine(unifiedRoot, "VC", "Auxiliary", "Build", "vcvarsall.bat") : arm
            ? Path.Combine(root, "Microsoft Visual Studio", splitRelease ? "2022" : "2017", splitRelease ? "BuildTools" : "Community", "VC", "Auxiliary", "Build", "vcvarsall.bat")
            : Path.Combine(root, "Microsoft Visual Studio", "18", "Community", "VC", "Auxiliary", "Build", "vcvarsall.bat");
        IReadOnlyList<string> args = arm
            ? ["/d", "/c", "call", vcvars, "x64_arm", "store", unifiedRoot is not null ? "10.0.19041.0" : splitRelease ? "10.0.17763.0" : "10.0.15063.0", "&&", "set"]
            : arm64
                ? ["/d", "/c", "call", vcvars, "x64_arm64", "store", "10.0.26100.0", "&&", "set"]
                : x86
                    ? ["/d", "/c", "call", vcvars, "x64_x86", "store", "10.0.26100.0", "&&", "set"]
                : ["/d", "/c", "call", vcvars, "x64", "&&", "set"];
        var output = await RunProcess(cmd, Path.GetDirectoryName(vcvars)!, args, captureOutput: true);
        var result = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var line in output.Split('\n'))
        {
            var separator = line.IndexOf('=');
            if (separator > 0) result[line[..separator].Trim()] = line[(separator + 1)..].TrimEnd('\r');
        }
        if (!result.ContainsKey("PATH")) throw new InvalidOperationException("Visual C++ did not provide a build environment.");
        return result;
    }

    internal static async Task<string> RunProcess(string executable, string directory, IReadOnlyList<string> args,
        IReadOnlyDictionary<string, string>? environment = null, bool captureOutput = false, IProgress<string>? progress = null,
        bool captureFailureOutput = false)
    {
        var start = new ProcessStartInfo(executable) { WorkingDirectory = Path.GetFullPath(directory), UseShellExecute = false,
            CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
        foreach (var arg in args) start.ArgumentList.Add(arg);
        if (environment is not null) foreach (var (key, value) in environment) start.Environment[key] = value;
        using var process = Process.Start(start) ?? throw new InvalidOperationException("Could not start a required build tool.");
        var output = ReadProcessStreamAsync(process.StandardOutput, captureOutput, progress, captureFailureOutput);
        var error = ReadProcessStreamAsync(process.StandardError, captureOutput: false, progress: progress, captureFailureOutput: captureFailureOutput);
        await process.WaitForExitAsync();
        await Task.WhenAll(output, error); // Tool output is streamed only through the safe progress filter; credentials are never persisted.
        if (process.ExitCode != 0)
        {
            var diagnostics = captureFailureOutput ? FormatFailureOutput(await output, await error) : "";
            throw new InvalidOperationException($"{Path.GetFileName(executable)} failed (exit code {process.ExitCode}); working directory: {directory}. The workspace was retained.{diagnostics}");
        }
        return captureOutput ? await output : "";
    }

    private static async Task<string> ReadProcessStreamAsync(StreamReader reader, bool captureOutput, IProgress<string>? progress, bool captureFailureOutput = false)
    {
        var captured = captureOutput ? new StringBuilder() : null;
        Queue<string>? failureTail = captureFailureOutput ? new Queue<string>() : null;
        while (await reader.ReadLineAsync() is { } line)
        {
            if (captured is not null) captured.AppendLine(line);
            if (failureTail is not null)
            {
                failureTail.Enqueue(line);
                while (failureTail.Count > 40) failureTail.Dequeue();
            }
            if (progress is not null && IsSafeCargoProgressLine(line)) progress.Report("Cargo: " + line.Trim());
        }
        if (captured is not null) return captured.ToString();
        if (failureTail is null) return "";
        var tail = string.Join(Environment.NewLine, failureTail);
        return tail.Length <= 8_000 ? tail : tail[^8_000..];
    }

    private static string FormatFailureOutput(string standardOutput, string standardError)
    {
        var sections = new List<string>();
        if (!string.IsNullOrWhiteSpace(standardOutput)) sections.Add("Standard output:\n" + standardOutput.Trim());
        if (!string.IsNullOrWhiteSpace(standardError)) sections.Add("Standard error:\n" + standardError.Trim());
        return sections.Count == 0 ? "" : "\n\nTool details:\n" + string.Join("\n", sections);
    }

    private static bool IsSafeCargoProgressLine(string line)
    {
        var value = line.TrimStart();
        return value.StartsWith("Compiling ", StringComparison.Ordinal)
            || value.StartsWith("Checking ", StringComparison.Ordinal)
            || value.StartsWith("Building ", StringComparison.Ordinal)
            || value.StartsWith("Downloading ", StringComparison.Ordinal)
            || value.StartsWith("Updating ", StringComparison.Ordinal)
            || value.StartsWith("Locking ", StringComparison.Ordinal)
            || value.StartsWith("Installing ", StringComparison.Ordinal)
            || value.StartsWith("Finished ", StringComparison.Ordinal);
    }

    private static void ExtractSnapshot(string archive, string destination)
    {
        using var input = File.OpenRead(archive);
        using var tar = new TarReader(input);
        var root = Path.GetFullPath(destination) + Path.DirectorySeparatorChar;
        TarEntry? entry;
        while ((entry = tar.GetNextEntry()) is not null)
        {
            if (entry.EntryType == TarEntryType.GlobalExtendedAttributes) continue;
            if (entry.EntryType == TarEntryType.SymbolicLink && entry.Name == "CLAUDE.md" && entry.LinkName == "AGENTS.md") continue;
            if (entry.EntryType != TarEntryType.Directory && entry.EntryType != TarEntryType.RegularFile && entry.EntryType != TarEntryType.V7RegularFile)
                throw new InvalidDataException($"The pinned source archive contains an unsupported entry ({entry.EntryType}, {entry.Name}).");
            var target = Path.GetFullPath(Path.Combine(root, entry.Name));
            if (!target.StartsWith(root, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("Source archive entry leaves its workspace.");
            if (entry.EntryType == TarEntryType.Directory) { Directory.CreateDirectory(target); continue; }
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            using var file = new FileStream(target, FileMode.CreateNew);
            entry.DataStream?.CopyTo(file);
        }
    }

    /// Prepares sounds only in a new resource tree under the selected build snapshot.
    internal static async Task<string> PrepareSoundResourcesAsync(string snapshot, string resources, string minecraftDirectory,
        IProbe probe, IProgress<string>? progress = null, string? unifiedRoot = null, IReadOnlyDictionary<string, string>? compactEnvironment = null,
        Func<int>? requestedCargoJobs = null, string? cacheTarget = null)
    {
        LocalRecipe.ValidateResources(resources);
        LocalRecipe.ValidateSoundPreparation(resources, minecraftDirectory);
        var root = Path.GetFullPath(snapshot);
        var destination = Path.Combine(root, ".local", "horizon-client", LocalRecipe.MinecraftVersion);
        progress?.Report("Copying the selected resources into the build workspace.");
        await Task.Run(() => StageResources(resources, destination));
        var cargo = probe.FindOnPath("cargo.exe") ?? throw new InvalidOperationException("Cargo is required to prepare sounds.");
        var cmd = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "cmd.exe");
        var hostEnvironment = compactEnvironment is null
            ? await VisualCppEnvironment(cmd, TargetProfile.DesktopX64, probe, splitRelease: false, unifiedRoot: unifiedRoot)
            : new Dictionary<string, string>(compactEnvironment, StringComparer.OrdinalIgnoreCase);
        var requested = requestedCargoJobs?.Invoke() ?? 0;
        var jobs = CurrentCargoJobCount(requested);
        hostEnvironment["CARGO_BUILD_JOBS"] = jobs.ToString(System.Globalization.CultureInfo.InvariantCulture);
        cacheTarget ??= Path.Combine(root, ".local", "sound-target");
        hostEnvironment["CARGO_TARGET_DIR"] = cacheTarget;
        progress?.Report($"Starting Cargo compile for Horizon's resource preparer with {jobs} parallel jobs{(requested <= 0 ? " (automatic, memory-aware)" : " (selected limit)")}. The build-speed setting is now locked for this run.");
        var plan = LocalRecipe.Plan(new BuildSelection(TargetProfile.DesktopX64, false, PrepareSounds: true));
        progress?.Report("Building Horizon's resource preparation tool.");
        var prepareArguments = plan.Steps.Single(step => step.Name == "Build resource preparer").Arguments
            .Select(argument => argument == ".local/builder-prepare-target" ? cacheTarget : argument).ToArray();
        await RunProcess(cargo, root, prepareArguments, hostEnvironment, progress: progress);
        var preparer = Path.Combine(cacheTarget, "x86_64-pc-windows-msvc", "debug", "horizon-prepare.exe");
        progress?.Report("Preparing verified sound assets from the selected Minecraft installation.");
        try
        {
            await RunProcess(preparer, root, ["sounds", "--root", root, "--minecraft-dir", Path.GetFullPath(minecraftDirectory)]);
        }
        catch (InvalidOperationException error)
        {
            throw new InvalidOperationException("Sound preparation failed. Select a Minecraft installation where version 26.3 has been played and its assets are complete. " + error.Message, error);
        }
        if (LocalRecipe.SoundWarning(destination) is not null)
            throw new InvalidDataException("Sound preparation did not produce the expected files.");
        return destination;
    }

    /// Copies a selected tree to a new workspace directory without following links or overwriting files.
    internal static void StageResources(string source, string destination)
    {
        var input = Path.GetFullPath(source);
        var output = Path.GetFullPath(destination);
        if (!Directory.Exists(input)) throw new DirectoryNotFoundException("Resource directory is missing.");
        if (Directory.Exists(output) || File.Exists(output)) throw new IOException("Resource staging already exists.");
        if (ResourcesContainWorkspace(input, output)) throw new InvalidDataException("Resource staging cannot be inside the selected resources.");
        ValidateResourceTree(input);
        var pending = new Stack<(string Input, string Output)>();
        pending.Push((input, output));
        while (pending.TryPop(out var current))
        {
            if ((File.GetAttributes(current.Input) & FileAttributes.ReparsePoint) != 0)
                throw new InvalidDataException("Prepared resources contain a link.");
            Directory.CreateDirectory(current.Output);
            foreach (var entry in Directory.EnumerateFileSystemEntries(current.Input))
            {
                var attributes = File.GetAttributes(entry);
                if ((attributes & FileAttributes.ReparsePoint) != 0)
                    throw new InvalidDataException("Prepared resources contain a link.");
                var target = Path.Combine(current.Output, Path.GetFileName(entry));
                if ((attributes & FileAttributes.Directory) != 0) pending.Push((entry, target));
                else File.Copy(entry, target, overwrite: false);
            }
        }
    }

    internal static void CopyPreparedSource(string source, string destination)
    {
        var input = Path.GetFullPath(source);
        var output = Path.GetFullPath(destination);
        if (!Directory.Exists(input)) throw new DirectoryNotFoundException("Prepared release source is missing.");
        if (Directory.Exists(output) || File.Exists(output)) throw new IOException("The isolated build source already exists.");
        if (ResourcesContainWorkspace(input, output)) throw new InvalidDataException("The isolated build source cannot be inside the prepared release source.");
        var pending = new Stack<(string Input, string Output)>();
        pending.Push((input, output));
        while (pending.TryPop(out var current))
        {
            if ((File.GetAttributes(current.Input) & FileAttributes.ReparsePoint) != 0)
                throw new InvalidDataException("Prepared release source contains a link.");
            Directory.CreateDirectory(current.Output);
            foreach (var entry in Directory.EnumerateFileSystemEntries(current.Input))
            {
                var attributes = File.GetAttributes(entry);
                if ((attributes & FileAttributes.ReparsePoint) != 0)
                    throw new InvalidDataException("Prepared release source contains a link.");
                var target = Path.Combine(current.Output, Path.GetFileName(entry));
                if ((attributes & FileAttributes.Directory) != 0) pending.Push((entry, target));
                else File.Copy(entry, target, overwrite: false);
            }
        }
    }

    private static void ValidateResourceTree(string path)
    {
        var pending = new Stack<string>();
        pending.Push(Path.GetFullPath(path));
        while (pending.TryPop(out var directory))
        {
            if ((File.GetAttributes(directory) & FileAttributes.ReparsePoint) != 0)
                throw new InvalidDataException("Prepared resources contain a link; use a self-contained resource directory.");
            foreach (var entry in Directory.EnumerateFileSystemEntries(directory))
            {
                var attributes = File.GetAttributes(entry);
                if ((attributes & FileAttributes.ReparsePoint) != 0)
                    throw new InvalidDataException("Prepared resources contain a link; use a self-contained resource directory.");
                if ((attributes & FileAttributes.Directory) != 0) pending.Push(entry);
            }
        }
    }

    public static bool ResourcesContainWorkspace(string parent, string child)
    {
        var normalizedParent = Path.GetFullPath(parent).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar) + Path.DirectorySeparatorChar;
        var normalizedChild = Path.GetFullPath(child).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar) + Path.DirectorySeparatorChar;
        return normalizedChild.StartsWith(normalizedParent, StringComparison.OrdinalIgnoreCase);
    }
}
