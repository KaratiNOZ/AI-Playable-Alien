using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Runtime.Serialization;
using System.Runtime.Serialization.Json;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using System.Threading;

internal static class Updater
{
    private const string Repository = "KaratiNOZ/AI-Playable-Alien";
    private const string Prefix = "AlienPlayableMod-";
    private const string Verified = ".release-verified";
    internal static string PendingGameUpdate { get { return Path.Combine(Worker.Root, ".update-game-pending"); } }
    internal static string AppliedGameUpdate { get { return Path.Combine(Worker.Root, ".update-game-applied"); } }
    private const long MaximumArchiveBytes = 512L * 1024 * 1024;
    private const long MaximumUnpackedBytes = 1024L * 1024 * 1024;
    private static readonly string Cache = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "AlienMod", "updates");
    private static readonly string[] RequiredFiles =
    {
        "AlienModSetup.exe", "AlienModSetupWorker.exe", "AlienInjectorUI.exe", "AlienModUI.dll",
        "data/setup-version.txt", "data/BINARY_BEHAVIOR/_DIRECTORY_CONTENTS.BML"
    };

    [DataContract]
    private sealed class Release
    {
        [DataMember(Name = "tag_name")] public string Tag;
        [DataMember(Name = "draft")] public bool Draft;
        [DataMember(Name = "prerelease")] public bool Preview;
        [DataMember(Name = "assets")] public Asset[] Assets;
    }

    [DataContract]
    private sealed class Asset
    {
        [DataMember(Name = "name")] public string Name;
        [DataMember(Name = "size")] public long Size;
        [DataMember(Name = "digest")] public string Digest;
        [DataMember(Name = "state")] public string State;
    }

    internal static Version ParseVersion(string value)
    {
        var match = Regex.Match(value ?? "", @"^v?(\d{1,5})\.(\d{1,5})(?:\.(\d{1,5}))?(?:-beta)?$",
            RegexOptions.CultureInvariant);
        if (!match.Success) return null;
        return new Version(int.Parse(match.Groups[1].Value), int.Parse(match.Groups[2].Value),
            match.Groups[3].Success ? int.Parse(match.Groups[3].Value) : 0,
            value.EndsWith("-beta", StringComparison.Ordinal) ? 0 : 1);
    }

    private static HttpWebResponse Open(string url)
    {
        ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
        var request = (HttpWebRequest)WebRequest.Create(url);
        request.UserAgent = "GagensPlayableAlien/Updater";
        request.Timeout = 10000;
        request.ReadWriteTimeout = 15000;
        var response = (HttpWebResponse)request.GetResponse();
        if (response.ResponseUri.Scheme == Uri.UriSchemeHttps) return response;
        response.Dispose();
        throw new IOException("The update endpoint redirected outside HTTPS.");
    }

    private static string CurrentPackage(string folder)
    {
        foreach (var file in RequiredFiles)
            if (!File.Exists(Path.Combine(folder, file))) return "";
        return File.ReadAllText(Path.Combine(folder, "data", "setup-version.txt")).Trim();
    }

    private static bool IsVerifiedPackage(string folder, string version)
    {
        string marker = Path.Combine(folder, Verified);
        return File.Exists(marker) && File.ReadAllText(marker).Trim() == version &&
            CurrentPackage(folder) == version;
    }

    private static string FindCached(Version current, bool allowPreview)
    {
        string candidate = null;
        if (!Directory.Exists(Cache)) return candidate;
        foreach (var folder in Directory.EnumerateDirectories(Cache, Prefix + "*"))
        {
            string package = Path.GetFileName(folder).Substring(Prefix.Length);
            Version number = ParseVersion(package);
            if (number == null || number <= current || (!allowPreview && number.Revision == 0) ||
                !IsVerifiedPackage(folder, package)) continue;
            current = number;
            candidate = folder;
        }
        return candidate;
    }

    internal static string Prepare(string installed, Action<int> progress)
    {
        Version current = ParseVersion(installed);
        if (current == null) return null;
        bool allowPreview = current.Revision == 0;
        using (var mutex = new Mutex(false, @"Local\GagensPlayableAlienReleaseUpdate"))
        {
            try { if (!mutex.WaitOne(0)) return null; }
            catch (AbandonedMutexException) { }
            try
            {
                string cached = FindCached(current, allowPreview);
                Version best = cached == null ? current : ParseVersion(CurrentPackage(cached));
                Release[] releases;
                try
                {
                    using (var feed = Open("https://api.github.com/repos/" + Repository + "/releases?per_page=12"))
                    using (var stream = feed.GetResponseStream())
                        releases = (Release[])new DataContractJsonSerializer(typeof(Release[])).ReadObject(stream);
                }
                catch (WebException) { if (cached != null) return cached; throw; }
                Release next = null;
                Asset packageAsset = null;
                foreach (var release in releases)
                {
                    var number = ParseVersion(release.Tag);
                    if (release.Draft || number == null || number <= best || release.Assets == null ||
                        (!allowPreview && (release.Preview || number.Revision == 0))) continue;
                    string packageName = Prefix + release.Tag.TrimStart('v');
                    var asset = Array.Find(release.Assets, item => item.Name == packageName + ".zip" &&
                        item.State == "uploaded" && item.Size > 0 && item.Size <= MaximumArchiveBytes &&
                        Regex.IsMatch(item.Digest ?? "", @"^sha256:[0-9a-fA-F]{64}$", RegexOptions.CultureInvariant));
                    if (asset == null) continue;
                    best = number;
                    next = release;
                    packageAsset = asset;
                }
                if (next == null) return cached;
                progress(0);
                return Download(next.Tag, packageAsset, progress);
            }
            finally { mutex.ReleaseMutex(); }
        }
    }

    private static string Download(string tag, Asset asset, Action<int> progress)
    {
        var version = tag.TrimStart('v');
        var packageName = Prefix + version;
        Directory.CreateDirectory(Cache);
        string staging = Path.Combine(Cache, Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(staging);
        try
        {
            string zip = Path.Combine(staging, "package.zip");
            string url = "https://github.com/" + Repository + "/releases/download/" +
                Uri.EscapeDataString(tag) + "/" + Uri.EscapeDataString(asset.Name);
            using (var response = Open(url))
            using (var input = response.GetResponseStream())
            using (var output = File.Create(zip))
            {
                var buffer = new byte[65536];
                int count;
                long length = 0;
                int lastPercent = 0;
                while ((count = input.Read(buffer, 0, buffer.Length)) != 0)
                {
                    length += count;
                    if (length > asset.Size) throw new IOException("The update exceeded its advertised size.");
                    output.Write(buffer, 0, count);
                    int percent = (int)(length * 100 / asset.Size);
                    if (percent == lastPercent) continue;
                    lastPercent = percent;
                    progress(percent);
                }
                if (length != asset.Size) throw new IOException("The update download is incomplete.");
            }
            using (var hashing = SHA256.Create())
            using (var file = File.OpenRead(zip))
            {
                var digest = "sha256:" + BitConverter.ToString(hashing.ComputeHash(file)).Replace("-", "");
                if (!asset.Digest.Equals(digest, StringComparison.OrdinalIgnoreCase))
                    throw new IOException("The update ZIP does not match GitHub's SHA-256 digest.");
            }

            var unpacked = Path.Combine(staging, packageName);
            Unpack(zip, unpacked, packageName);
            if (CurrentPackage(unpacked) != version) throw new IOException("The update ZIP is missing required files or has the wrong version.");
            File.WriteAllText(Path.Combine(unpacked, Verified), version);
            var destination = Path.Combine(Cache, packageName);
            return CommitUpdate(unpacked, destination, version);
        }
        finally { Directory.Delete(staging, true); }
    }

    internal static string CommitUpdate(string unpacked, string destination, string version)
    {
        if (IsVerifiedPackage(destination, version)) return destination;

        // Keep the old contents alongside the cache in case they include user settings.
        string displaced = destination + ".incomplete-" + Guid.NewGuid().ToString("N");
        bool wasDirectory = Directory.Exists(destination);
        bool wasFile = !wasDirectory && File.Exists(destination);
        if (wasDirectory) Directory.Move(destination, displaced);
        if (wasFile) File.Move(destination, displaced);
        try
        {
            Directory.Move(unpacked, destination);
        }
        catch (IOException)
        {
            if (IsVerifiedPackage(destination, version)) return destination;
            if (!Directory.Exists(destination) && !File.Exists(destination))
            {
                if (wasDirectory) Directory.Move(displaced, destination);
                if (wasFile) File.Move(displaced, destination);
            }
            throw;
        }
        return destination;
    }

    internal static void Unpack(string zip, string folder, string packageName)
    {
        Directory.CreateDirectory(folder);
        using (var archive = ZipFile.OpenRead(zip))
        {
            long total = 0;
            foreach (var entry in archive.Entries)
            {
                string path = entry.FullName;
                if (path == packageName + "/") continue;
                if (!path.StartsWith(packageName + "/", StringComparison.Ordinal))
                    throw new IOException("An update file is outside the package.");
                var parts = path.Substring(packageName.Length + 1).TrimEnd('/').Split('/');
                foreach (var part in parts)
                    if (part.Length == 0 || part.EndsWith(".") || part.EndsWith(" ") ||
                        part.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 ||
                        Regex.IsMatch(part, @"^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$)", RegexOptions.IgnoreCase))
                        throw new IOException("Invalid update path: " + path);
                string target = Path.Combine(folder, Path.Combine(parts));
                if (path.EndsWith("/")) { Directory.CreateDirectory(target); continue; }
                total += entry.Length;
                if (total > MaximumUnpackedBytes) throw new IOException("The update has too much uncompressed data.");
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                entry.ExtractToFile(target, false);
            }
        }
    }

    internal static void Launch(string package, bool updateInstalledGame)
    {
        var settings = Path.Combine(Worker.Root, "AlienModUI.ini");
        var destination = Path.Combine(package, "AlienModUI.ini");
        if (File.Exists(settings) && !File.Exists(destination)) File.Copy(settings, destination);
        if (updateInstalledGame && !File.Exists(Path.Combine(package, Path.GetFileName(AppliedGameUpdate))))
            File.WriteAllText(Path.Combine(package, Path.GetFileName(PendingGameUpdate)), "");
        using (Process.Start(new ProcessStartInfo(Path.Combine(package, "AlienModSetup.exe"))
            { WorkingDirectory = package, UseShellExecute = false })) { }
    }
}
