using System.Text;
using System.Text.RegularExpressions;

namespace Horizon.Builder.Core;

public enum EnginePackagingMode
{
    SingleVersion,
    UnifiedDualVersion,
    ModularFrameworkPackages,
    OptionalEnginePackages,
}

public sealed record EngineArtifact(
    string MinecraftVersion,
    string UpstreamCommit,
    string BridgeDllPath,
    string? PreparedResourcesDir = null);

public sealed record UnifiedPackagePlan(
    EnginePackagingMode Mode,
    string Architecture,
    string IdentityName,
    string Publisher,
    IReadOnlyList<EngineArtifact> Engines,
    IReadOnlyList<string> ResourceFrameworkNames,
    IReadOnlyList<string> EngineFrameworkNames);

/// <summary>
/// Builds CLI arguments and manifest metadata for Single-Version, Unified Dual-Version
/// (26.3 + 26.4.1 via LoadPackagedLibrary), and Modular Engine/Asset Framework packages.
/// </summary>
public static class MultiVersionEnginePackage
{
    private static readonly Regex SafeVersionPattern = new(@"^[0-9]+(\.[0-9]+){1,3}$", RegexOptions.Compiled);

    public static string ValidateMinecraftVersion(string version)
    {
        if (string.IsNullOrWhiteSpace(version) || !SafeVersionPattern.IsMatch(version.Trim()))
        {
            throw new ArgumentException($"Unsupported Minecraft version identifier: '{version}'.", nameof(version));
        }

        return version.Trim();
    }

    public static string EngineFrameworkIdentity(string minecraftVersion)
    {
        var clean = ValidateMinecraftVersion(minecraftVersion).Replace('.', '-');
        return $"Horizon.Engine.{clean}";
    }

    public static string BuildEnginesArgument(IEnumerable<EngineArtifact> engines)
    {
        var list = engines.ToList();
        if (list.Count == 0)
        {
            throw new ArgumentException("At least one Horizon engine artifact is required.", nameof(engines));
        }

        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var parts = new List<string>(list.Count);
        foreach (var engine in list)
        {
            var ver = ValidateMinecraftVersion(engine.MinecraftVersion);
            if (!seen.Add(ver))
            {
                throw new ArgumentException($"Duplicate engine version '{ver}' in unified package plan.", nameof(engines));
            }

            if (string.IsNullOrWhiteSpace(engine.BridgeDllPath))
            {
                throw new ArgumentException($"Missing bridge DLL path for engine '{ver}'.", nameof(engines));
            }

            parts.Add($"{ver}={engine.BridgeDllPath}");
        }

        return string.Join(";", parts);
    }

    public static string? BuildEngineResourcesArgument(IEnumerable<EngineArtifact> engines)
    {
        var parts = new List<string>();
        foreach (var engine in engines)
        {
            if (string.IsNullOrWhiteSpace(engine.PreparedResourcesDir))
            {
                continue;
            }

            var ver = ValidateMinecraftVersion(engine.MinecraftVersion);
            parts.Add($"{ver}={engine.PreparedResourcesDir}");
        }

        return parts.Count == 0 ? null : string.Join(";", parts);
    }

    public static IReadOnlyList<string> BuildPackageScriptArguments(UnifiedPackagePlan plan, string executablePath, string outputDirectory)
    {
        var args = new List<string>
        {
            "-Architecture", plan.Architecture,
            "-Game",
            "-Executable", executablePath,
            "-OutputDirectory", outputDirectory,
            "-IdentityName", plan.IdentityName,
            "-Publisher", plan.Publisher,
        };

        switch (plan.Mode)
        {
            case EnginePackagingMode.SingleVersion:
                if (plan.Engines.Count != 1)
                {
                    throw new ArgumentException("SingleVersion mode requires exactly one engine artifact.");
                }

                args.Add("-GameBridge");
                args.Add(plan.Engines[0].BridgeDllPath);
                if (!string.IsNullOrWhiteSpace(plan.Engines[0].PreparedResourcesDir))
                {
                    args.Add("-Resources");
                    args.Add(plan.Engines[0].PreparedResourcesDir!);
                }
                break;

            case EnginePackagingMode.UnifiedDualVersion:
                args.Add("-Engines");
                args.Add(BuildEnginesArgument(plan.Engines));
                var engineRes = BuildEngineResourcesArgument(plan.Engines);
                if (!string.IsNullOrWhiteSpace(engineRes))
                {
                    args.Add("-EngineResources");
                    args.Add(engineRes!);
                }
                break;

            case EnginePackagingMode.ModularFrameworkPackages:
                var frameworkNames = plan.EngineFrameworkNames.Count > 0
                    ? plan.EngineFrameworkNames
                    : plan.Engines.Select(e => EngineFrameworkIdentity(e.MinecraftVersion)).ToList();
                if (frameworkNames.Count == 0)
                {
                    throw new ArgumentException("ModularFrameworkPackages mode requires at least one engine framework identity.");
                }

                args.Add("-EngineFrameworkNames");
                args.Add(string.Join(",", frameworkNames));
                break;

            case EnginePackagingMode.OptionalEnginePackages:
                // Path 2 Main Shell: zero bundled engine DLLs, no static engine dependencies.
                args.Add("-ShellOnly");
                break;

            default:
                throw new ArgumentOutOfRangeException(nameof(plan.Mode), plan.Mode, null);
        }

        if (plan.ResourceFrameworkNames.Count == 1)
        {
            args.Add("-ResourceFrameworkName");
            args.Add(plan.ResourceFrameworkNames[0]);
        }
        else if (plan.ResourceFrameworkNames.Count > 1)
        {
            args.Add("-ResourceFrameworkNames");
            args.Add(string.Join(",", plan.ResourceFrameworkNames));
        }

        return args;
    }

    /// <summary>
    /// Generates an AppxManifest.xml for a standalone modular Engine Framework package
    /// (<Framework>true</Framework>) that bypasses Windows 10 Mobile's 20-app developer sideload cap.
    /// </summary>
    public static string BuildEngineFrameworkManifest(
        string minecraftVersion,
        string architecture,
        string publisher,
        string packageVersion = "1.0.0.0")
    {
        var cleanVer = ValidateMinecraftVersion(minecraftVersion);
        var identity = EngineFrameworkIdentity(cleanVer);
        var sb = new StringBuilder();
        sb.AppendLine(@"<?xml version=""1.0"" encoding=""utf-8""?>");
        sb.AppendLine(@"<Package xmlns=""http://schemas.microsoft.com/appx/manifest/foundation/windows10"">");
        sb.AppendLine($@"  <Identity Name=""{identity}"" Publisher=""{publisher}"" Version=""{packageVersion}"" ProcessorArchitecture=""{architecture}"" />");
        sb.AppendLine(@"  <Properties>");
        sb.AppendLine($@"    <DisplayName>Horizon Engine {cleanVer}</DisplayName>");
        sb.AppendLine(@"    <PublisherDisplayName>Horizon</PublisherDisplayName>");
        sb.AppendLine(@"    <Logo>Assets\StoreLogo.png</Logo>");
        sb.AppendLine(@"    <Framework>true</Framework>");
        sb.AppendLine(@"  </Properties>");
        sb.AppendLine(@"  <Dependencies>");
        sb.AppendLine(@"    <TargetDeviceFamily Name=""Windows.Universal"" MinVersion=""10.0.15063.0"" MaxVersionTested=""10.0.26100.0"" />");
        sb.AppendLine(@"  </Dependencies>");
        sb.AppendLine(@"  <Resources><Resource Language=""en-us"" /></Resources>");
        sb.AppendLine(@"</Package>");
        return sb.ToString();
    }

    /// <summary>
    /// Generates an AppxManifest.xml for a Path 2 UWP Optional Package
    /// (<uap3:MainPackageDependency />) that attaches dynamically to MCHorizonUWP.
    /// </summary>
    public static string BuildOptionalEngineManifest(
        string minecraftVersion,
        string architecture,
        string mainPackageName = "MCHorizonUWP",
        string publisher = "CN=MegaBytesMe",
        string packageVersion = "1.0.0.0")
    {
        var cleanVer = ValidateMinecraftVersion(minecraftVersion);
        var identity = EngineFrameworkIdentity(cleanVer);
        var sb = new StringBuilder();
        sb.AppendLine(@"<?xml version=""1.0"" encoding=""utf-8""?>");
        sb.AppendLine(@"<Package xmlns=""http://schemas.microsoft.com/appx/manifest/foundation/windows10"" xmlns:uap=""http://schemas.microsoft.com/appx/manifest/uap/windows10"" xmlns:uap3=""http://schemas.microsoft.com/appx/manifest/uap/windows10/3"" IgnorableNamespaces=""uap uap3"">");
        sb.AppendLine($@"  <Identity Name=""{identity}"" Publisher=""{publisher}"" Version=""{packageVersion}"" ProcessorArchitecture=""{architecture}"" />");
        sb.AppendLine(@"  <Properties>");
        sb.AppendLine($@"    <DisplayName>Horizon Engine {cleanVer}</DisplayName>");
        sb.AppendLine(@"    <PublisherDisplayName>MegaBytesMe</PublisherDisplayName>");
        sb.AppendLine(@"    <Logo>Assets\StoreLogo.png</Logo>");
        sb.AppendLine(@"  </Properties>");
        sb.AppendLine(@"  <Dependencies>");
        sb.AppendLine(@"    <TargetDeviceFamily Name=""Windows.Universal"" MinVersion=""10.0.15063.0"" MaxVersionTested=""10.0.26100.0"" />");
        sb.AppendLine($@"    <uap3:MainPackageDependency Name=""{mainPackageName}"" />");
        sb.AppendLine(@"  </Dependencies>");
        sb.AppendLine(@"  <Resources><Resource Language=""en-us"" /></Resources>");
        sb.AppendLine(@"  <Applications>");
        sb.AppendLine(@"    <Application Id=""Engine"">");
        sb.AppendLine($@"      <uap:VisualElements DisplayName=""Horizon Engine {cleanVer}"" Description=""Horizon Engine {cleanVer}"" BackgroundColor=""transparent"" Square150x150Logo=""Assets\Square150x150Logo.png"" Square44x44Logo=""Assets\Square44x44Logo.png"" AppListEntry=""none"" />");
        sb.AppendLine(@"    </Application>");
        sb.AppendLine(@"  </Applications>");
        sb.AppendLine(@"</Package>");
        return sb.ToString();
    }
}
