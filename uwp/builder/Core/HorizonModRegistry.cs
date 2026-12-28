using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace Horizon.Builder.Core;

public sealed record RevokedModEntry(string Id, string? Sha256, string Reason, string? Date);

public sealed record ModernModVersion(
    string Version,
    string Published,
    string Game,
    string File,
    string Sha256,
    string Changelog,
    string? Signature = null,
    string? Url = null);

public sealed record ModernModProject(
    string Id,
    string Kind,
    string Name,
    string Summary,
    string[] Authors,
    string? License,
    string? Source,
    IReadOnlyList<ModernModVersion> Versions);

public sealed record ModernNativeModCompatibility(
    bool IsCompatible,
    string Reason,
    string? ReferencedCommit = null);

public sealed record StagedModernNativeMod(
    string Id,
    string Version,
    string CrateName,
    string CrateDir,
    string HooksFactoryPath,
    string Sha256);

/// <summary>
/// Modern horizon-mod-api (.hmod) registry parser, compatibility matcher, preflight validator,
/// and compile-in static registration stager replacing retired .hnmod / native_hooks.rs / horizon-mixins-cli.
/// </summary>
public static class HorizonModRegistry
{
    public const string HorizonModApiManifest = "crates/horizon-mod-api/Cargo.toml";
    public const string NativeModEntryTemplate = "crates/horizon-client/src/native_mod_entry.rs.template";
    private const long MaxHmodBytes = 64L * 1024 * 1024;
    private static readonly Regex CommitShaPattern = new(@"\b([0-9a-f]{7,40})\b", RegexOptions.Compiled | RegexOptions.IgnoreCase);
    private static readonly Regex SafeIdPattern = new(@"^[a-z0-9_]{1,64}$", RegexOptions.Compiled);

    public static bool SupportsModernModApi(string sourceDirectory)
    {
        return File.Exists(Path.Combine(sourceDirectory, HorizonModApiManifest))
            && File.Exists(Path.Combine(sourceDirectory, NativeModEntryTemplate));
    }

    public static IReadOnlyList<RevokedModEntry> ParseRevokedToml(string content)
    {
        var results = new List<RevokedModEntry>();
        var blocks = SplitArrayTables(content, "revoked");
        foreach (var block in blocks)
        {
            var id = ReadTomlString(block, "id");
            if (string.IsNullOrWhiteSpace(id)) continue;
            var sha = ReadTomlString(block, "sha256");
            var reason = ReadTomlString(block, "reason") ?? "Revoked by registry.";
            var date = ReadTomlString(block, "date");
            results.Add(new RevokedModEntry(id, string.IsNullOrWhiteSpace(sha) ? null : sha, reason, date));
        }

        return results;
    }

    public static ModernModProject? ParseModToml(
        string content,
        IReadOnlyList<RevokedModEntry>? revoked = null,
        string? targetGameVersion = null)
    {
        var headerEnd = content.IndexOf("[[versions]]", StringComparison.Ordinal);
        var header = headerEnd >= 0 ? content[..headerEnd] : content;

        var id = ReadTomlString(header, "id");
        var kind = ReadTomlString(header, "kind");
        var name = ReadTomlString(header, "name");
        if (string.IsNullOrWhiteSpace(id) || !SafeIdPattern.IsMatch(id)
            || string.IsNullOrWhiteSpace(kind) || string.IsNullOrWhiteSpace(name))
        {
            return null;
        }

        if (revoked is not null && revoked.Any(r => r.Id == id && string.IsNullOrEmpty(r.Sha256)))
        {
            return null;
        }

        var summary = ReadTomlString(header, "summary") ?? "";
        var license = ReadTomlString(header, "license");
        var source = ReadTomlString(header, "source");
        var authors = ReadTomlStringArray(header, "authors");

        var versions = new List<ModernModVersion>();
        foreach (var block in SplitArrayTables(content, "versions"))
        {
            var ver = ReadTomlString(block, "version");
            var published = ReadTomlString(block, "published") ?? "";
            var game = ReadTomlString(block, "game") ?? "";
            var file = ReadTomlString(block, "file") ?? "";
            var sha = ReadTomlString(block, "sha256") ?? "";
            var changelog = ReadTomlString(block, "changelog") ?? "";
            var signature = ReadTomlString(block, "signature");
            var url = ReadTomlString(block, "url");

            if (string.IsNullOrWhiteSpace(ver) || string.IsNullOrWhiteSpace(game)
                || string.IsNullOrWhiteSpace(file) || sha.Length != 64 || !sha.All(char.IsAsciiHexDigit))
            {
                continue;
            }

            if (!string.IsNullOrWhiteSpace(targetGameVersion)
                && !string.Equals(game, targetGameVersion, StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            if (revoked is not null && revoked.Any(r =>
                    r.Id == id && (string.IsNullOrEmpty(r.Sha256) || r.Sha256.Equals(sha, StringComparison.OrdinalIgnoreCase))))
            {
                continue;
            }

            versions.Add(new ModernModVersion(ver, published, game, file, sha.ToLowerInvariant(), changelog, signature, url));
        }

        if (versions.Count == 0) return null;
        return new ModernModProject(id, kind, name, summary, authors, license, source, versions);
    }

    public static IReadOnlyList<ModernModProject> LoadRegistryDirectory(
        string registryDirectory,
        string? targetGameVersion = null,
        string? kindFilter = null)
    {
        var revokedPath = Path.Combine(registryDirectory, "revoked.toml");
        var revoked = File.Exists(revokedPath)
            ? ParseRevokedToml(File.ReadAllText(revokedPath))
            : Array.Empty<RevokedModEntry>();

        var modsDir = Path.Combine(registryDirectory, "mods");
        if (!Directory.Exists(modsDir))
        {
            throw new DirectoryNotFoundException($"Horizon mods registry directory not found: {modsDir}");
        }

        var projects = new List<ModernModProject>();
        foreach (var file in Directory.EnumerateFiles(modsDir, "*.toml").OrderBy(p => p, StringComparer.OrdinalIgnoreCase))
        {
            var project = ParseModToml(File.ReadAllText(file), revoked, targetGameVersion);
            if (project is null) continue;
            if (!string.IsNullOrWhiteSpace(kindFilter)
                && !string.Equals(project.Kind, kindFilter, StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            projects.Add(project);
        }

        return projects;
    }

    public static ModernNativeModCompatibility MatchHorizonRevision(
        ModernModVersion version,
        string targetHorizonCommit,
        string targetGameVersion)
    {
        if (!string.Equals(version.Game, targetGameVersion, StringComparison.OrdinalIgnoreCase))
        {
            return new(false, $"Targets Minecraft {version.Game}, not {targetGameVersion}.");
        }

        if (!version.File.EndsWith(".hmod", StringComparison.OrdinalIgnoreCase))
        {
            return new(false, $"Archive '{version.File}' is not a modern .hmod package.");
        }

        var shortTarget = targetHorizonCommit.Length >= 7 ? targetHorizonCommit[..7] : targetHorizonCommit;

        // 1. Direct commit mention in changelog or version tag (e.g. c666da0 or 02ad9d3)
        if (!string.IsNullOrWhiteSpace(version.Changelog)
            && version.Changelog.Contains(shortTarget, StringComparison.OrdinalIgnoreCase))
        {
            return new(true, $"Explicitly targets Horizon {shortTarget}.", shortTarget);
        }

        // 2. For 26.3 final SDK (c666da0), releases published on or after 2026-12-20 were built against c666da0.
        if (NightlyUwp.IsDecember20(targetHorizonCommit)
            && DateOnly.TryParse(version.Published, out var publishedDate)
            && publishedDate >= new DateOnly(2026, 12, 20))
        {
            return new(true, $"Published {version.Published} against the active 26.3 c666da0 SDK.", shortTarget);
        }

        // 3. For 26.4.1 (02ad9d395), any 26.4.1 release published on or after 2026-12-23 matches.
        if (NightlyUwp.IsDecember23(targetHorizonCommit)
            && DateOnly.TryParse(version.Published, out var pub264)
            && pub264 >= new DateOnly(2026, 12, 23))
        {
            return new(true, $"Published {version.Published} against the 26.4.1 {shortTarget} SDK.", shortTarget);
        }

        var foundCommit = ExtractMentionedCommit(version.Changelog);
        if (foundCommit is not null && !foundCommit.StartsWith(shortTarget, StringComparison.OrdinalIgnoreCase))
        {
            return new(false, $"Changelog references older Horizon commit {foundCommit} (need {shortTarget}).", foundCommit);
        }

        return new(false, $"Published {version.Published} before Horizon {shortTarget} SDK freeze.");
    }

    public static void PreflightHmodArchive(string hmodPath, string expectedSha256, string expectedId, bool requireNativeCargo = true)
    {
        if (!File.Exists(hmodPath)) throw new FileNotFoundException("Missing .hmod archive.", hmodPath);
        var info = new FileInfo(hmodPath);
        if (info.Length <= 0 || info.Length > MaxHmodBytes)
        {
            throw new InvalidDataException($"Archive {Path.GetFileName(hmodPath)} exceeds the 64 MiB safety limit.");
        }

        using (var fs = File.OpenRead(hmodPath))
        {
            var actual = Convert.ToHexString(SHA256.HashData(fs));
            if (!string.IsNullOrWhiteSpace(expectedSha256)
                && !actual.Equals(expectedSha256, StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidDataException($"SHA-256 mismatch for {expectedId}: expected {expectedSha256}, got {actual}.");
            }
        }

        using var zip = ZipFile.OpenRead(hmodPath);
        var hasManifest = false;
        var hasCargo = false;
        long totalUncompressed = 0;
        foreach (var entry in zip.Entries)
        {
            var full = entry.FullName.Replace('\\', '/');
            if (full.StartsWith('/') || full.Split('/').Any(seg => seg == ".."))
            {
                throw new InvalidDataException($"Unsafe archive path in {expectedId}: {entry.FullName}");
            }

            totalUncompressed += Math.Max(0, entry.Length);
            if (totalUncompressed > MaxHmodBytes * 4)
            {
                throw new InvalidDataException($"Uncompressed .hmod payload too large for {expectedId}.");
            }

            if (full.Equals("horizon-mod.toml", StringComparison.OrdinalIgnoreCase))
            {
                hasManifest = true;
                using var reader = new StreamReader(entry.Open());
                var manifestText = reader.ReadToEnd();
                var manifestId = ReadTomlString(manifestText, "id");
                if (!string.IsNullOrWhiteSpace(manifestId) && manifestId != expectedId)
                {
                    throw new InvalidDataException($"Archive manifest id '{manifestId}' does not match expected '{expectedId}'.");
                }
            }
            else if (full.EndsWith("Cargo.toml", StringComparison.OrdinalIgnoreCase))
            {
                hasCargo = true;
            }
        }

        if (!hasManifest) throw new InvalidDataException($"{expectedId} .hmod is missing horizon-mod.toml.");
        if (requireNativeCargo && !hasCargo) throw new InvalidDataException($"{expectedId} native .hmod is missing Cargo.toml.");
    }

    /// <summary>
    /// Extracts verified kind = "native-mod" .hmod archives into stagedWorkspace/native-mods/<id>,
    /// rewrites their horizon-mod-api path dependency to the target Horizon source tree, and returns
    /// metadata ready for GenerateEmbeddedNativeModsRust().
    /// </summary>
    public static IReadOnlyList<StagedModernNativeMod> StageNativeHmodCrates(
        string sourceDirectory,
        string stagedWorkspace,
        IReadOnlyList<(string Id, string Version, string HmodPath, string Sha256)> mods)
    {
        if (!SupportsModernModApi(sourceDirectory))
        {
            throw new InvalidDataException("Target Horizon source does not contain crates/horizon-mod-api.");
        }

        var apiPath = Path.GetFullPath(Path.Combine(sourceDirectory, "crates", "horizon-mod-api")).Replace('\\', '/');
        var staged = new List<StagedModernNativeMod>(mods.Count);
        foreach (var (id, version, hmodPath, sha256) in mods)
        {
            PreflightHmodArchive(hmodPath, sha256, id, requireNativeCargo: true);
            var modDir = Path.Combine(stagedWorkspace, "native-mods", id);
            if (Directory.Exists(modDir)) Directory.Delete(modDir, recursive: true);
            Directory.CreateDirectory(modDir);

            using (var zip = ZipFile.OpenRead(hmodPath))
            {
                foreach (var entry in zip.Entries)
                {
                    if (entry.FullName.EndsWith('/')) continue;
                    var dest = Path.GetFullPath(Path.Combine(modDir, entry.FullName.Replace('/', Path.DirectorySeparatorChar)));
                    if (!dest.StartsWith(Path.GetFullPath(modDir) + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))
                    {
                        throw new InvalidDataException($"Unsafe .hmod entry path: {entry.FullName}");
                    }

                    Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                    entry.ExtractToFile(dest, overwrite: true);
                }
            }

            var cargoTomlPath = Path.Combine(modDir, "Cargo.toml");
            var cargoText = File.ReadAllText(cargoTomlPath);
            var crateName = ReadTomlString(cargoText, "name") ?? $"mod-{id}";
            var rewritten = Regex.Replace(
                cargoText,
                @"(?m)^(\s*horizon-mod-api\s*=\s*\{[^}]*path\s*=\s*"")[^""]*(""[^}]*\})",
                $"$1{apiPath}$2");
            File.WriteAllText(cargoTomlPath, rewritten, new UTF8Encoding(false));

            var rustIdent = crateName.Replace('-', '_');
            staged.Add(new StagedModernNativeMod(
                id,
                version,
                crateName,
                modDir,
                $"{rustIdent}::hooks",
                sha256));
        }

        return staged;
    }

    /// <summary>
    /// Generates static Rust registration code for compile-in native mods inside uwp/game-bridge
    /// using horizon_mod_host::start_with_native (replacing retired native_hooks.rs / horizon-mixins-cli).
    /// </summary>
    public static string GenerateEmbeddedNativeModsRust(IReadOnlyList<StagedModernNativeMod> stagedMods)
    {
        var sb = new StringBuilder();
        sb.AppendLine("// Auto-generated by Horizon.Builder (horizon-mod-api static native registration).");
        sb.AppendLine("use horizon_mod_host::HookFactory;");
        sb.AppendLine("use mod_api::__private::native::BuiltMod;");
        sb.AppendLine();
        sb.AppendLine("pub static BUILT_NATIVE_MODS: &[BuiltMod] = &[");
        foreach (var mod in stagedMods)
        {
            sb.AppendLine($"    BuiltMod {{ id: \"{mod.Id}\", version: \"{mod.Version}\", side: mod_api::Side::Client }},");
        }
        sb.AppendLine("];");
        sb.AppendLine();
        sb.AppendLine("pub static NATIVE_MOD_FACTORIES: &[HookFactory] = &[");
        foreach (var mod in stagedMods)
        {
            sb.AppendLine($"    {mod.HooksFactoryPath},");
        }
        sb.AppendLine("];");
        return sb.ToString();
    }

    private static string? ExtractMentionedCommit(string text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        foreach (Match match in CommitShaPattern.Matches(text))
        {
            var token = match.Groups[1].Value;
            if (token.Length is 7 or 8 or 40 && token.Any(char.IsLetter) && token.Any(char.IsDigit))
            {
                return token;
            }
        }

        return null;
    }

    private static List<string> SplitArrayTables(string content, string tableName)
    {
        var marker = $"[[{tableName}]]";
        var blocks = new List<string>();
        var idx = content.IndexOf(marker, StringComparison.Ordinal);
        while (idx >= 0)
        {
            var start = idx + marker.Length;
            var next = content.IndexOf(marker, start, StringComparison.Ordinal);
            blocks.Add(next >= 0 ? content[start..next] : content[start..]);
            idx = next;
        }

        return blocks;
    }

    private static string? ReadTomlString(string block, string key)
    {
        var triple = Regex.Match(block, $@"(?m)^\s*{Regex.Escape(key)}\s*=\s*""""""([\s\S]*?)""""""");
        if (triple.Success) return triple.Groups[1].Value.Trim();
        var single = Regex.Match(block, $@"(?m)^\s*{Regex.Escape(key)}\s*=\s*""((?:[^""\\]|\\.)*)""");
        if (single.Success) return Regex.Unescape(single.Groups[1].Value);
        return null;
    }

    private static string[] ReadTomlStringArray(string block, string key)
    {
        var match = Regex.Match(block, $@"(?m)^\s*{Regex.Escape(key)}\s*=\s*\[([^\]]*)\]");
        if (!match.Success) return Array.Empty<string>();
        return Regex.Matches(match.Groups[1].Value, @"""((?:[^""\\]|\\.)*)""")
            .Select(m => Regex.Unescape(m.Groups[1].Value))
            .ToArray();
    }
}
