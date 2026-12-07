// SM3DL-nx installer: the work behind the window (and the --cli mode). It sets up its own Python (pinned, checked),
// gets this release's source, and runs tools/make_sd.py on the player's dump, which does the rest: checks the dump,
// translates the game's code, downloads the pinned Switch tools, builds the shaders and sm3dl.nro, converts an HD
// texture pack. Then it copies the result to the SD card and reads every file back. Nothing of the game comes with
// the installer, and nothing of the player's leaves the computer.
// The approach follows SwitchWakerHD's installers (centollOS/SwitchWakerHD): pinned Python from python-build-standalone,
// packages by hash, the build on the player's computer.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net.Http;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace Sm3dlInstaller;

public sealed class InstallException : Exception
{
    public InstallException(string msg) : base(msg) { }
}

public sealed class Options
{
    public string Dump = "";
    public bool HdTextures;           // HenrikoMagnifico's pack, converted, from the release (make_sd.py --hd-textures)
    public string? Textures;          // or a pack as downloaded (.zip, .7z, .rar) or its folder, converted here
    public string? HdPak;             // tests, offline: the release's sm3dl_textures.pak given
    public string Work = Engine.DefaultWork();
    public string? Source;            // tests: a source folder or .zip instead of the release's
    public string? Libuam, Shaders;   // tests: the release's files given instead of downloaded
    public bool NoShaders;
}

public sealed class Engine
{
    public const string Repo = "Thorhax/sm3dl-nx";
    public const string TexturesPage = "https://www.henrikomagnifico.com/super-mario-3d-land-hd";
    public const string TexturesCredit = "Super Mario 3D Land 4K by HenrikoMagnifico, used with permission";
    // the steps the window lists; make_sd.py's "[n/6]" lines are steps 3 to 8
    public static readonly string[] Steps =
    {
        "Python for the installer", "The program's source", "Check your dump", "Translate the game's code",
        "Prepare the graphics (shaders)", "Build the game for the Switch", "HD textures", "Lay out the SD card files",
    };

    public event Action<string>? Log;              // a line for the details box
    public event Action<int, bool?>? StepChanged;  // step index, null = running, true = done, false = failed
    public event Action<double?>? Progress;        // 0..1 within a download, null = no measure

    readonly HttpClient http = new() { Timeout = TimeSpan.FromMinutes(10) };
    Process? running;
    int step = -1;

    public Engine() => http.DefaultRequestHeaders.UserAgent.ParseAdd("SM3DL-nx-installer/" + Version);

    public static string Version =>
        (typeof(Engine).Assembly.GetCustomAttributes<AssemblyMetadataAttribute>().FirstOrDefault(a => a.Key == "Sm3dlRelease")?.Value
         ?? typeof(Engine).Assembly.GetName().Version?.ToString(3) ?? "1.0.0").TrimStart('v');

    public static bool IsWindows => RuntimeInformation.IsOSPlatform(OSPlatform.Windows);
    public static bool IsMac => RuntimeInformation.IsOSPlatform(OSPlatform.OSX);

    public static string Platform()
    {
        var os = IsWindows ? "win" : IsMac ? "osx" : "linux";
        var arch = RuntimeInformation.OSArchitecture == Architecture.Arm64 ? "arm64" : "x64";
        return os + "-" + arch;
    }

    // ~/SM3DL-nx-Build; on Windows C:\SM3DL-nx-Build when the user folder's path has a space or a letter outside ASCII
    // (some of the Switch tools' programs read such paths wrongly)
    public static string DefaultWork()
    {
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        if (IsWindows && (home.Contains(' ') || home.Any(c => c > 127)))
            return Path.Combine(Path.GetPathRoot(Environment.SystemDirectory) ?? @"C:\", "SM3DL-nx-Build");
        return Path.Combine(home, "SM3DL-nx-Build");
    }

    void Say(string line) => Log?.Invoke(line);

    void Step(int i)
    {
        if (i == step) return;
        if (step >= 0 && step != i) StepChanged?.Invoke(step, true);
        step = i;
        StepChanged?.Invoke(i, null);
        Progress?.Invoke(null);
    }

    public void Cancel()
    {
        try { running?.Kill(true); } catch { }
    }

    // ---- the install -----------------------------------------------------------------------------------------------

    public async Task<string> RunAsync(Options o, CancellationToken ct)
    {
        step = -1;
        try
        {
            if (!File.Exists(o.Dump)) throw new InstallException("The dump was not found: " + o.Dump);
            if (o.Textures != null && !File.Exists(o.Textures) && !Directory.Exists(o.Textures))
                throw new InstallException("The HD texture pack was not found: " + o.Textures);
            if (o.Work.Any(c => c > 127) || (IsWindows && o.Work.Contains(' ')))
                throw new InstallException("The work folder's path must have no spaces or accented letters: " + o.Work);
            Directory.CreateDirectory(o.Work);
            CheckSpace(o.Work, 4L << 30);
            Say($"SM3DL-nx installer {Version} on {Platform()}; work folder {o.Work}");

            Step(0);
            var py = await PinnedPython(o.Work, o.Textures != null, ct);
            Step(1);
            NextToInstaller(o);
            var src = await SourceFolder(o, ct);
            var sd = Path.Combine(o.Work, "sd");
            var args = new List<string> { "-u", "-I", Path.Combine(src, "tools", "make_sd.py"), "--dump", o.Dump,
                                          "--work", Path.Combine(o.Work, "build"), "--out", sd };
            if (o.Textures != null) { args.Add("--textures"); args.Add(o.Textures); }
            else if (o.HdTextures) { args.Add("--hd-textures"); if (o.HdPak != null) args.Add(o.HdPak); }
            if (o.Libuam != null) { args.Add("--libuam"); args.Add(o.Libuam); }
            if (o.Shaders != null) { args.Add("--shaders"); args.Add(o.Shaders); }
            if (o.NoShaders) args.Add("--no-shaders");
            Step(2);
            var stepLine = new Regex(@"^\[(\d)/6\]");
            var code = await Run(py, args, src, line =>
            {
                var m = stepLine.Match(line);
                if (m.Success) Step(1 + int.Parse(m.Groups[1].Value));
                Say(line);
            }, ct);
            if (code != 0)
                throw new InstallException(LastError ?? "The build stopped (exit code " + code + ")" +
                                            (LastLine != null ? ": " + LastLine : "") + ". See the details.");
            StepChanged?.Invoke(step, true);
            var nro = Path.Combine(sd, "switch", "sm3dl", "sm3dl.nro");
            if (!File.Exists(nro)) throw new InstallException("The build made no sm3dl.nro: see the details.");
            return sd;
        }
        catch (Exception e) when (e is not OperationCanceledException)
        {
            if (step >= 0) StepChanged?.Invoke(step, false);
            if (e is InstallException) throw;
            throw new InstallException(e.Message);
        }
    }

    string? LastError, LastLine;

    static void CheckSpace(string dir, long need)
    {
        try
        {
            var free = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(dir))!).AvailableFreeSpace;
            if (free < need)
                throw new InstallException($"Not enough free space for the work folder: {free >> 20} MB free, about {need >> 20} MB needed ({dir}).");
        }
        catch (ArgumentException) { }
    }

    // ---- Python ----------------------------------------------------------------------------------------------------

    sealed class PyBuild { public string url = "", sha256 = ""; }

    static JsonElement LockFile()
    {
        using var s = typeof(Engine).Assembly.GetManifestResourceStream("python_lock.json")
                      ?? throw new InstallException("python_lock.json is missing from the installer");
        return JsonDocument.Parse(s).RootElement.Clone();
    }

    async Task<string> PinnedPython(string work, bool textures, CancellationToken ct)
    {
        var lk = LockFile();
        var plat = Platform();
        if (!lk.GetProperty("python").TryGetProperty(plat, out var build))
            throw new InstallException("There is no installer Python for " + plat + ".");
        var dir = Path.Combine(work, "python");
        var exe = IsWindows ? Path.Combine(dir, "python.exe") : Path.Combine(dir, "bin", "python3");
        if (!await PythonWorks(exe, ct))
        {
            var url = build.GetProperty("url").GetString()!;
            var tgz = Path.Combine(work, Uri.UnescapeDataString(url[(url.LastIndexOf('/') + 1)..]));
            if (!File.Exists(tgz) || Sha256(tgz) != build.GetProperty("sha256").GetString())
            {
                Say("Downloading Python " + lk.GetProperty("python_version").GetString());
                await Download(url, tgz, build.GetProperty("sha256").GetString()!, ct);
            }
            if (Directory.Exists(dir)) Directory.Delete(dir, true);
            Say("Unpacking Python");
            await Untar(tgz, work, ct);   // the archive holds python/
            if (!await PythonWorks(exe, ct)) throw new InstallException("The installer's Python does not start (" + dir + ").");
        }
        Say("Python " + lk.GetProperty("python_version").GetString() + ": " + exe);
        var want = new List<string> { "capstone" };
        if (textures) { want.Add("numpy"); want.Add("pillow"); }
        var req = Path.Combine(work, "python-requirements.txt");
        var pk = lk.GetProperty("packages");
        File.WriteAllLines(req, want.Select(p => p + "==" + pk.GetProperty(p).GetProperty("version").GetString() + " " +
            string.Join(" ", pk.GetProperty(p).GetProperty("sha256").EnumerateArray().Select(h => "--hash=sha256:" + h.GetString()))));
        Say("Python packages: " + string.Join(", ", want));
        // exactly those files: pinned versions, their wheels' hashes, no compiler, pip's isolated mode
        var code = await Run(exe, new[] { "-I", "-m", "pip", "--isolated", "install", "--disable-pip-version-check", "--root-user-action=ignore",
            "--no-warn-script-location", "--require-hashes", "--only-binary", ":all:", "--no-deps", "-r", req }, work, Say, ct);
        if (code != 0) throw new InstallException("The Python packages could not be installed (" + string.Join(" ", want) + "): see the details.");
        return exe;
    }

    async Task<bool> PythonWorks(string exe, CancellationToken ct)
    {
        if (!File.Exists(exe)) return false;
        var ok = false;
        await Run(exe, new[] { "-I", "-c", "import compression.zstd, ssl, lzma; print('PYOK')" }, null,
                  l => ok |= l.Contains("PYOK"), ct, quiet: true);
        return ok;
    }

    async Task Untar(string archive, string into, CancellationToken ct)
    {
        // the system's own tar (on Windows System32's bsdtar, by its full path: a Git or MSYS2 tar on PATH reads C:\ paths
        // differently)
        var tar = IsWindows ? Path.Combine(Environment.SystemDirectory, "tar.exe") : File.Exists("/usr/bin/tar") ? "/usr/bin/tar" : "tar";
        var code = await Run(tar, new[] { "-xzf", archive, "-C", into }, into, Say, ct);
        if (code != 0) throw new InstallException("Could not unpack " + Path.GetFileName(archive) + ".");
    }

    // The release's files placed next to the installer are used instead of downloads (offline, or a private
    // repository): GitHub's source zip (sm3dl-nx-<version>.zip, "Source code (zip)" on the release page), libuam.a,
    // shader-template.sealed. make_sd.py checks the two files' SHA-256 (tools/release_files.json).
    void NextToInstaller(Options o)
    {
        var dir = AppContext.BaseDirectory;
        string? Here(string name) => File.Exists(Path.Combine(dir, name)) ? Path.Combine(dir, name) : null;
        if (o.Source == null && Here($"sm3dl-nx-{Version}.zip") is string zip) { o.Source = zip; Say("Using the source next to the installer: " + zip); }
        if (o.Libuam == null && Here("libuam.a") is string lib) { o.Libuam = lib; Say("Using " + lib); }
        if (o.Shaders == null && !o.NoShaders && Here("shader-template.sealed") is string t) { o.Shaders = t; Say("Using " + t); }
        if (o.HdPak == null && o.HdTextures && o.Textures == null && Here("sm3dl_textures.pak") is string pak) { o.HdPak = pak; Say("Using " + pak); }
    }

    // ---- the source ------------------------------------------------------------------------------------------------

    async Task<string> SourceFolder(Options o, CancellationToken ct)
    {
        if (o.Source != null && Directory.Exists(o.Source))
        {
            Say("Source: " + o.Source);
            return o.Source;
        }
        var dest = Path.Combine(o.Work, "src", "sm3dl-nx-" + Version);
        if (File.Exists(Path.Combine(dest, "tools", "make_sd.py")) && o.Source == null)
        {
            Say("Source: " + dest);
            return dest;
        }
        var zip = o.Source ?? Path.Combine(o.Work, "src", "sm3dl-nx-" + Version + ".zip");
        if (o.Source == null)
        {
            Say("Downloading the source of SM3DL-nx " + Version);
            Directory.CreateDirectory(Path.GetDirectoryName(zip)!);
            await Download($"https://github.com/{Repo}/archive/refs/tags/v{Version}.zip", zip, null, ct);
        }
        var tmp = dest + ".part";
        if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
        ZipFile.ExtractToDirectory(zip, tmp);
        var top = Directory.GetDirectories(tmp);   // GitHub's archive has one folder, sm3dl-nx-<version>
        var root = top.Length == 1 && !File.Exists(Path.Combine(tmp, "tools", "make_sd.py")) ? top[0] : tmp;
        if (!File.Exists(Path.Combine(root, "tools", "make_sd.py")))
            throw new InstallException("The source has no tools/make_sd.py: " + zip);
        if (Directory.Exists(dest)) Directory.Delete(dest, true);
        Directory.Move(root, dest);
        if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
        Say("Source: " + dest);
        return dest;
    }

    // ---- copying to the SD card ------------------------------------------------------------------------------------

    public sealed record Card(string Root, string Label);

    // removable drives and mounted cards; a card that already has a switch/ folder (homebrew) is listed first
    public static List<Card> Cards()
    {
        var list = new List<Card>();
        foreach (var d in DriveInfo.GetDrives())
        {
            try
            {
                if (!d.IsReady) continue;
                var root = d.RootDirectory.FullName;
                bool removable = d.DriveType == DriveType.Removable ||
                                 (IsMac && root.StartsWith("/Volumes/") && !root.StartsWith("/Volumes/Macintosh")) ||
                                 (!IsWindows && !IsMac && (root.StartsWith("/media/") || root.StartsWith("/run/media/")));
                if (!removable) continue;
                var label = string.IsNullOrEmpty(d.VolumeLabel) ? root : $"{d.VolumeLabel} ({root})";
                label += $", {d.TotalSize / 1e9:0.#} GB, {d.AvailableFreeSpace / 1e9:0.#} GB free";
                if (Directory.Exists(Path.Combine(root, "switch")) || Directory.Exists(Path.Combine(root, "atmosphere")))
                    label += ", Switch card";
                list.Add(new Card(root, label));
            }
            catch { }
        }
        return list.OrderByDescending(c => c.Label.EndsWith("Switch card")).ToList();
    }

    // copies <sd>/... to the card's root and reads every file back; a file that differs is copied once more
    public async Task CopyToCard(string sd, string root, CancellationToken ct)
    {
        var files = Directory.GetFiles(sd, "*", SearchOption.AllDirectories);
        long total = files.Sum(f => new FileInfo(f).Length), done = 0;
        long have = 0;
        try { have = new DriveInfo(root).AvailableFreeSpace; } catch { }
        long replaced = files.Sum(f => { var t = Path.Combine(root, Path.GetRelativePath(sd, f)); return File.Exists(t) ? new FileInfo(t).Length : 0; });
        if (have > 0 && have + replaced < total + (16 << 20))
            throw new InstallException($"Not enough room on the card: {total >> 20} MB needed, {have >> 20} MB free.");
        foreach (var f in files)
        {
            var rel = Path.GetRelativePath(sd, f);
            var t = Path.Combine(root, rel);
            Directory.CreateDirectory(Path.GetDirectoryName(t)!);
            var want = Sha256(f);
            for (int attempt = 0; ; attempt++)
            {
                Say("Copying " + rel.Replace('\\', '/'));
                await Task.Run(() =>
                {
                    using var src = File.OpenRead(f);
                    using var dst = File.Create(t);
                    var buf = new byte[1 << 20];
                    int n;
                    long start = done;
                    while ((n = src.Read(buf, 0, buf.Length)) > 0)
                    {
                        ct.ThrowIfCancellationRequested();
                        dst.Write(buf, 0, n);
                        start += n;
                        Progress?.Invoke((double)start / total);
                    }
                    dst.Flush(true);
                }, ct);
                if (Sha256(t) == want) break;
                if (attempt == 1) throw new InstallException(rel + " reads back differently from the card twice: the card may be failing.");
                Say(rel + " read back differently: copying again");
            }
            done += new FileInfo(f).Length;
        }
        Say($"{files.Length} files copied to {root} and read back.");
    }

    // ---- helpers ---------------------------------------------------------------------------------------------------

    public static string Sha256(string path)
    {
        using var s = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(s)).ToLowerInvariant();
    }

    async Task Download(string url, string dest, string? sha256, CancellationToken ct)
    {
        var part = dest + ".part";
        using (var r = await http.GetAsync(url, HttpCompletionOption.ResponseHeadersRead, ct))
        {
            if (!r.IsSuccessStatusCode)
                throw new InstallException($"Download failed ({(int)r.StatusCode} {r.ReasonPhrase}): {url}" +
                    (url.Contains("github.com/" + Repo) ? " - download it from the release page and put it next to the installer." : ""));
            var len = r.Content.Headers.ContentLength;
            await using var src = await r.Content.ReadAsStreamAsync(ct);
            await using var dst = File.Create(part);
            var buf = new byte[1 << 16];
            long got = 0;
            int n;
            while ((n = await src.ReadAsync(buf, ct)) > 0)
            {
                await dst.WriteAsync(buf.AsMemory(0, n), ct);
                got += n;
                if (len > 0) Progress?.Invoke((double)got / len.Value);
            }
        }
        if (sha256 != null && Sha256(part) != sha256)
        {
            File.Delete(part);
            throw new InstallException("The download is not the expected file (SHA-256 differs): " + url);
        }
        File.Move(part, dest, true);
    }

    // runs a program; each output line goes to onLine; the last "make_sd: ..." line is kept as the error to show
    async Task<int> Run(string exe, IEnumerable<string> args, string? cwd, Action<string> onLine, CancellationToken ct, bool quiet = false)
    {
        var psi = new ProcessStartInfo(exe) { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false,
                                              CreateNoWindow = true, WorkingDirectory = cwd ?? Environment.CurrentDirectory,
                                              StandardOutputEncoding = System.Text.Encoding.UTF8, StandardErrorEncoding = System.Text.Encoding.UTF8 };
        foreach (var a in args) psi.ArgumentList.Add(a);
        psi.Environment["PYTHONIOENCODING"] = "utf-8";
        psi.Environment["PYTHONUNBUFFERED"] = "1";
        psi.Environment.Remove("PYTHONPATH");
        psi.Environment.Remove("PYTHONHOME");
        psi.Environment.Remove("DEVKITPRO");
        psi.Environment["SM3DL_RELEASE"] = "v" + Version;   // make_sd.py: the release whose files it downloads
        Process p;
        try { p = Process.Start(psi)!; }
        catch (Exception e) { if (quiet) return -1; throw new InstallException("Could not start " + exe + ": " + e.Message); }
        running = p;
        void Line(string? l)
        {
            if (l == null) return;
            if (l.Trim().Length > 0) LastLine = l.Trim();
            if (l.StartsWith("make_sd: ") || l.StartsWith("fetch: ") || l.StartsWith("template: ")) LastError = l[(l.IndexOf(' ') + 1)..];
            onLine(l);
        }
        p.OutputDataReceived += (_, e) => Line(e.Data);
        p.ErrorDataReceived += (_, e) => Line(e.Data);
        p.BeginOutputReadLine();
        p.BeginErrorReadLine();
        using (ct.Register(() => { try { p.Kill(true); } catch { } }))
            await p.WaitForExitAsync(ct).ContinueWith(_ => { }, CancellationToken.None);
        ct.ThrowIfCancellationRequested();
        p.WaitForExit();
        running = null;
        return p.ExitCode;
    }
}
