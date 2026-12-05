using Microsoft.Win32;
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;

[assembly: AssemblyTitle("Tempest 4000 VR Setup")]
[assembly: AssemblyProduct("Tempest 4000 VR")]
[assembly: AssemblyVersion("1.0.1.0")]
[assembly: AssemblyFileVersion("1.0.1.0")]

internal static class Program
{
    private const string Name = "Tempest 4000 VR";
    private const string AppId = "688140";
    private const string GameExe = "Tempest4000.exe";
    private const string Bridge = "t4k_openxr.dll";
    private const string Preflight = "t4k_xr_preflight.exe";
    private const string LoadingCard = "Tempest 4000 VR Loading.png";
    private const string NativeLauncher = "Tempest 4000 VR Runtime.exe";
    private const string NativeManifest = "tempest4000-openxr.vrmanifest";
    private const string NativeKey = "local.tempest4000.openxr";
    private const string GameMutex = @"Local\Tempest4000OpenXRInstaller";
    private const string RegisteredLauncherReady = @"Local\Tempest4000OpenXRShortcutReady";
    private static readonly string InstallRoot = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), Name);

    [STAThread]
    private static int Main(string[] args)
    {
        bool check = args.Length == 2 && args[0] == "--check";
        try
        {
            // SteamVR starts a separate launcher that acquires the game mutex.
            bool launchVr = args.SequenceEqual(new[] { "--launch-vr" });
            string selectedRuntime = null;
            uint? libraryShortcut = null;
            if (launchVr)
            {
                libraryShortcut = InstalledShortcutId(InstalledBuild());
                bool fromSteamVr = libraryShortcut.HasValue && string.Equals(
                    Environment.GetEnvironmentVariable("STEAMVR_APPKEY"), ShortcutKey(libraryShortcut.Value), StringComparison.Ordinal);
                bool isSteamVr;
                selectedRuntime = SelectRuntime(true, out isSteamVr, fromSteamVr);
                if (isSteamVr)
                {
                    // A desktop launch asks SteamVR to start the same entry used by its VR library.
                    // SteamVR supplies that entry's key when it calls us back.
                    if (!fromSteamVr)
                        return LaunchThroughSteamVr(selectedRuntime, libraryShortcut) ? 0 : 1;
                }
                else libraryShortcut = null;
            }
            using (var guard = new Mutex(false, GameMutex))
            {
                if (!Acquire(guard, 0)) throw new InvalidOperationException("Tempest 4000 VR is already running or updating.");
                try
                {
                    if (launchVr)
                    {
                        if (libraryShortcut.HasValue) AcknowledgeRegisteredLaunch();
                        return Play(selectedRuntime, false, libraryShortcut);
                    }
                    bool steamVr;
                    if (args.SequenceEqual(new[] { "--play" }))
                    {
                        string runtime = SelectRuntime(false, out steamVr);
                        return Play(runtime, steamVr);
                    }
                    if ((args.Length == 2 || args.Length == 3) && args[0] == "--play" && args[1] == "--registered-steamvr")
                    {
                        AcknowledgeRegisteredLaunch();
                        var installed = SteamVrRuntimes(SteamPath());
                        string runtime = args.Length == 2 ? installed.FirstOrDefault() :
                            installed.FirstOrDefault(path => string.Equals(path, args[2], StringComparison.OrdinalIgnoreCase));
                        if (runtime == null) throw new InvalidOperationException("SteamVR is unavailable.");
                        return Play(runtime);
                    }
                    if (check)
                    {
                        VerifyPackage(args[1]);
                        return 0;
                    }
                    if (args.Length != 0) throw new ArgumentException("Unrecognized launch options.");
                    Install();
                    return 0;
                }
                finally { guard.ReleaseMutex(); }
            }
        }
        catch (Exception error)
        {
            if (check) File.WriteAllText(args[1], error.ToString());
            else MessageBox.Show(error.Message, Name, MessageBoxButtons.OK, MessageBoxIcon.Error);
            return 1;
        }
    }

    private static void Install()
    {
        string steam = SteamPath();
        string game = FindGame(steam);
        string shortcuts = ShortcutPath(steam);
        RequireSteamClosed();
        if (Process.GetProcessesByName("Tempest4000").Length != 0)
            throw new InvalidOperationException("Please close Tempest 4000 before updating the VR mod.");

        if (MessageBox.Show("Install or update the Tempest 4000 VR entry in your Steam library?",
            Name, MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;

        var payload = ReadPayload(game);
        Directory.CreateDirectory(InstallRoot);
        string launcher = Path.Combine(InstallRoot, Name + ".exe");
        string folder = Path.Combine(InstallRoot, payload.Version);
        string cardPath = Path.Combine(InstallRoot, LoadingCard);
        byte[] card = ReadBootCard(game);
        byte[] original = File.Exists(shortcuts) ? File.ReadAllBytes(shortcuts) : null;
        byte[] updated = ShortcutFile.Update(original, Name, launcher, cardPath);
        if (!Directory.Exists(folder))
        {
            string stage = folder + ".staging-" + Guid.NewGuid().ToString("N");
            Directory.CreateDirectory(stage);
            CopyDirectory(Path.Combine(game, "Assets"), Path.Combine(stage, "Assets"));
            CopyDirectory(Path.Combine(game, "Graphics"), Path.Combine(stage, "Graphics"));
            foreach (var source in Directory.EnumerateFiles(game, "*.wav"))
                File.Copy(source, Path.Combine(stage, Path.GetFileName(source)));
            foreach (string file in new[] { "steam_api.dll", "steam_appid.txt" })
                File.Copy(Path.Combine(game, file), Path.Combine(stage, file));
            File.WriteAllBytes(Path.Combine(stage, GameExe), payload.Executable);
            File.WriteAllBytes(Path.Combine(stage, Bridge), payload.Bridge);
            File.WriteAllBytes(Path.Combine(stage, Preflight), payload.Preflight);
            Directory.Move(stage, folder);
        }
        if (!string.Equals(Assembly.GetExecutingAssembly().Location, launcher, StringComparison.OrdinalIgnoreCase))
            ReplaceFile(launcher, File.ReadAllBytes(Assembly.GetExecutingAssembly().Location), false);
        ReplaceFile(Path.Combine(InstallRoot, NativeLauncher), File.ReadAllBytes(launcher), false);
        ReplaceFile(Path.Combine(InstallRoot, "ThirdPartyNotices.txt"), Resource("ThirdPartyNotices.txt"), false);
        ReplaceFile(Path.Combine(InstallRoot, NativeManifest), MakeNativeManifest(), false);
        RequireSteamClosed();
        byte[] latest = File.Exists(shortcuts) ? File.ReadAllBytes(shortcuts) : null;
        if (!(original ?? new byte[0]).SequenceEqual(latest ?? new byte[0]))
            throw new IOException("Steam's shortcut list changed during installation. Close Steam and rerun setup.");
        if (!File.Exists(cardPath) || !File.ReadAllBytes(cardPath).SequenceEqual(card))
            ReplaceFile(cardPath, card, false);
        if (!(original ?? new byte[0]).SequenceEqual(updated)) ReplaceFile(shortcuts, updated, true);
        ReplaceFile(Path.Combine(InstallRoot, "current.txt"), Encoding.ASCII.GetBytes(payload.Version), false);
        MessageBox.Show("Open Steam and select Tempest 4000 VR in your library.", Name,
            MessageBoxButtons.OK, MessageBoxIcon.Information);
    }

    private static byte[] MakeNativeManifest(string runtime = null)
    {
        var manifest = new
        {
            source = "Tempest 4000 VR",
            applications = new[]
            {
                new
                {
                    app_key = NativeKey,
                    launch_type = "binary",
                    is_openxr = 1,
                    binary_path_windows = Path.Combine(InstallRoot, NativeLauncher),
                    working_directory = InstallRoot,
                    arguments = runtime == null ? "--play --registered-steamvr" : "--play --registered-steamvr \"" + runtime + "\"",
                    image_path = Path.Combine(InstallRoot, LoadingCard),
                    strings = new { en_us = new { name = Name } }
                }
            }
        };
        return Encoding.UTF8.GetBytes(new JavaScriptSerializer().Serialize(manifest));
    }

    private static IEnumerable<string> SteamVrRuntimes(string steam)
    {
        return Libraries(steam).Select(library =>
            Path.GetFullPath(Path.Combine(library, "steamapps", "common", "SteamVR", "steamxr_win32.json"))).Where(File.Exists);
    }

    private static string SelectRuntime(bool registeredLaunch, out bool isSteamVr, bool steamVrOnly = false)
    {
        if (Process.GetProcessesByName("steam").Length == 0)
            throw new InvalidOperationException("Open Steam, then select Tempest 4000 VR in your library.");
        string folder = InstalledBuild();
        var installed = SteamVrRuntimes(SteamPath()).ToList();
        var candidates = new List<string>();
        string custom = Environment.GetEnvironmentVariable("XR_RUNTIME_JSON");
        if (!string.IsNullOrWhiteSpace(custom)) candidates.Add(Path.GetFullPath(custom));
        candidates.AddRange(installed);
        // Resolve the system fallback so a SteamVR default follows its registered launch path too.
        string systemRuntime;
        using (var registry = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry32))
        using (var xr = registry.OpenSubKey(@"SOFTWARE\Khronos\OpenXR\1"))
            systemRuntime = xr == null ? null : xr.GetValue("ActiveRuntime") as string;
        candidates.Add(systemRuntime);
        foreach (string runtime in candidates.Distinct(StringComparer.OrdinalIgnoreCase))
        {
            isSteamVr = runtime != null && installed.Contains(runtime, StringComparer.OrdinalIgnoreCase);
            if (steamVrOnly && !isSteamVr) continue;
            if ((registeredLaunch && isSteamVr && Process.GetProcessesByName("vrserver").Length != 0) ||
                VerifyRuntime(folder, runtime, isSteamVr)) return runtime;
        }
        throw new InvalidOperationException("A 32-bit OpenXR runtime could not start. Check that your headset and SteamVR are ready.");
    }

    private static string ShortcutKey(uint id)
    {
        return "steam.app." + id.ToString(CultureInfo.InvariantCulture);
    }

    private static bool LaunchThroughSteamVr(string runtime, uint? shortcut)
    {
        if (Process.GetProcessesByName("Tempest4000").Length != 0)
            throw new InvalidOperationException("Tempest 4000 is already running.");
        string folder = InstalledBuild();
        Action<string> log = message => WriteSteamVrLaunchLog(folder, message);
        return FollowRegisteredLaunch(() =>
        {
            string manifest = null;
            if (!shortcut.HasValue)
            {
                manifest = Path.Combine(InstallRoot, NativeManifest);
                byte[] configured = MakeNativeManifest(runtime);
                if (!File.Exists(manifest) || !File.ReadAllBytes(manifest).SequenceEqual(configured))
                    ReplaceFile(manifest, configured, false);
            }
            string key = shortcut.HasValue ? ShortcutKey(shortcut.Value) : NativeKey;
            string error = SteamVrHandoff.LaunchOpenXr(runtime, manifest, key, log);
            if (error != null)
            {
                log(error);
                throw new InvalidOperationException(error);
            }
        }, log, 60000);
    }

    // Steam tracks the non-Steam shortcut by this process. SteamVR starts the
    // registered launcher separately, and that launcher owns GameMutex until Play returns.
    private static bool FollowRegisteredLaunch(Action launch, Action<string> log, int startupTimeoutMs)
    {
        bool first;
        using (var started = new EventWaitHandle(false, EventResetMode.ManualReset, RegisteredLauncherReady, out first))
        using (var game = new Mutex(false, GameMutex))
        {
            if (!first) throw new InvalidOperationException("Tempest 4000 VR is already launching or running.");
            launch();
            if (!started.WaitOne(startupTimeoutMs))
            {
                log("The registered launcher did not acknowledge the shortcut before the startup timeout.");
                return false;
            }
            log("Keeping the Steam library shortcut active for the registered game.");
            Acquire(game, Timeout.Infinite);
            game.ReleaseMutex();
            log("The registered launcher finished. Closing the Steam library shortcut.");
            return true;
        }
    }

    private static bool Acquire(Mutex mutex, int timeoutMs)
    {
        try { return mutex.WaitOne(timeoutMs); }
        catch (AbandonedMutexException) { return true; } // Windows transferred ownership after the previous owner exited.
    }

    private static void AcknowledgeRegisteredLaunch()
    {
        EventWaitHandle started;
        if (EventWaitHandle.TryOpenExisting(RegisteredLauncherReady, out started))
        {
            using (started) started.Set();
        }
    }

    private static string InstalledBuild()
    {
        string version = File.ReadAllText(Path.Combine(InstallRoot, "current.txt")).Trim();
        if (!Regex.IsMatch(version, @"^build-[0-9a-f]{64}$")) throw new InvalidDataException("The installed mod version is invalid.");
        return Path.Combine(InstallRoot, version);
    }

    private static bool VerifyRuntime(string folder, string runtime, bool isSteamVr)
    {
        var probe = StartInfo(folder, Preflight, runtime);
        if (isSteamVr) probe.Arguments = "--steamvr-system-only";
        probe.CreateNoWindow = true;
        using (var process = Process.Start(probe))
        {
            if (process.WaitForExit(15000)) return process.ExitCode == 0;
            process.Kill();
            process.WaitForExit();
            return false;
        }
    }

    private static int Play(string runtime, bool identifyShortcut = false, uint? libraryShortcut = null)
    {
        string folder = InstalledBuild();
        if (Process.GetProcessesByName("steam").Length == 0)
            throw new InvalidOperationException("Open Steam, then select Tempest 4000 VR in your library.");
        var game = StartInfo(folder, GameExe, runtime);
        game.EnvironmentVariables["T4K_XR_PREFLIGHT_PASSED"] = "1";
        game.EnvironmentVariables["SteamAppId"] = AppId;
        game.EnvironmentVariables["SteamGameId"] = AppId;
        uint? shortcut = libraryShortcut ?? (identifyShortcut ? InstalledShortcutId(folder) : null);
        if (libraryShortcut.HasValue)
        {
            // Steamworks uses the retail app ID. The library tracks a non-Steam
            // shortcut by its 64-bit game ID, including the shortcut type field.
            ulong gameId = ((ulong)libraryShortcut.Value << 32) | 0x02000000UL;
            game.EnvironmentVariables["SteamGameId"] = gameId.ToString(CultureInfo.InvariantCulture);
            game.EnvironmentVariables["STEAMVR_APPKEY"] = ShortcutKey(libraryShortcut.Value);
        }
        using (var process = Process.Start(game))
        {
            WriteSteamVrLaunchLog(folder, "Started game PID " + process.Id + " with " + (runtime ?? "the system OpenXR runtime") + ".");
            if (shortcut.HasValue && identifyShortcut)
            {
                string key = ShortcutKey(shortcut.Value);
                try { WriteSteamVrLaunchLog(folder, SteamVrHandoff.Identify(runtime, process, "steam.app." + AppId, key)); }
                catch (Exception error) { WriteSteamVrLaunchLog(folder, "SteamVR application handoff unavailable. " + error.Message); }
            }
            process.WaitForExit();
            WriteSteamVrLaunchLog(folder, "Game PID " + process.Id + " exited with code " + process.ExitCode + ".");
            return process.ExitCode;
        }
    }

    private static uint? InstalledShortcutId(string folder)
    {
        try
        {
            string manifest = Path.Combine(SteamPath(), "config", "steamapps.vrmanifest");
            string launcher = Path.Combine(InstallRoot, Name + ".exe");
            uint? shortcut = ReadSteamVrShortcut(File.ReadAllText(manifest), launcher);
            if (!shortcut.HasValue) WriteSteamVrLaunchLog(folder, "Steam has not registered the VR library shortcut.");
            return shortcut;
        }
        catch (Exception error)
        {
            WriteSteamVrLaunchLog(folder, "Could not read Steam's VR shortcut identity. " + error.Message);
        }
        return null;
    }

    private sealed class VrLibrary
    {
        public VrEntry[] applications { get; set; }
    }

    private sealed class VrEntry
    {
        public string app_key { get; set; }
        public string launch_type { get; set; }
        public string binary_path_windows { get; set; }
        public string arguments { get; set; }
    }

    private static uint? ReadSteamVrShortcut(string json, string launcher)
    {
        var library = new JavaScriptSerializer { MaxJsonLength = int.MaxValue }.Deserialize<VrLibrary>(json);
        if (library == null || library.applications == null) return null;
        const string prefix = "steam.app.";
        foreach (var entry in library.applications)
        {
            if (entry == null || entry.launch_type != "binary" || entry.arguments != "--launch-vr" ||
                !string.Equals(entry.binary_path_windows, launcher, StringComparison.OrdinalIgnoreCase) ||
                entry.app_key == null || !entry.app_key.StartsWith(prefix, StringComparison.Ordinal)) continue;
            uint id;
            if (uint.TryParse(entry.app_key.Substring(prefix.Length), NumberStyles.None, CultureInfo.InvariantCulture,
                out id) && (id & 0x80000000u) != 0) return id;
        }
        return null;
    }

    private static void WriteSteamVrLaunchLog(string folder, string message)
    {
        try { File.AppendAllText(Path.Combine(folder, "t4k-steamvr-launch.log"), DateTimeOffset.Now.ToString("o") + " " + message + Environment.NewLine); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    private static ProcessStartInfo StartInfo(string folder, string executable, string runtime)
    {
        var info = new ProcessStartInfo(Path.Combine(folder, executable));
        info.WorkingDirectory = folder;
        info.UseShellExecute = false;
        if (runtime == null) info.EnvironmentVariables.Remove("XR_RUNTIME_JSON");
        else info.EnvironmentVariables["XR_RUNTIME_JSON"] = runtime;
        return info;
    }

    private static string SteamPath()
    {
        try
        {
            using (var key = Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam"))
            {
                var location = key == null ? null : key.GetValue("SteamPath") as string;
                if (location != null && File.Exists(Path.Combine(location, "steam.exe")))
                    return Path.GetFullPath(location);
            }
        }
        catch (System.Security.SecurityException) { }
        catch (UnauthorizedAccessException) { }
        string standard = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "Steam");
        if (File.Exists(Path.Combine(standard, "steam.exe"))) return standard;
        throw new DirectoryNotFoundException("Steam was not found.");
    }

    private static IEnumerable<string> Libraries(string steam)
    {
        yield return steam;
        string libraries = Path.Combine(steam, "steamapps", "libraryfolders.vdf");
        if (!File.Exists(libraries)) yield break;
        foreach (Match match in Regex.Matches(File.ReadAllText(libraries), @"""path""\s+""((?:\\.|[^""\\])*)"""))
            yield return match.Groups[1].Value.Replace(@"\\", @"\");
    }

    private static string FindGame(string steam)
    {
        foreach (string library in Libraries(steam).Distinct(StringComparer.OrdinalIgnoreCase))
        {
            string apps = Path.Combine(library, "steamapps");
            string manifest = Path.Combine(apps, "appmanifest_" + AppId + ".acf");
            if (!File.Exists(manifest)) continue;
            var name = Regex.Match(File.ReadAllText(manifest), @"""installdir""\s+""([^""]+)""").Groups[1].Value;
            if (name.Length == 0 || name != Path.GetFileName(name) || name == ".." || name == ".") continue;
            string game = Path.Combine(apps, "common", name, "Win10");
            if (File.Exists(Path.Combine(game, GameExe))) return game;
        }
        throw new DirectoryNotFoundException("Install Tempest 4000 from Steam before applying the VR mod.");
    }

    private static string ShortcutPath(string steam)
    {
        string path = Path.Combine(steam, "config", "loginusers.vdf");
        if (!File.Exists(path)) throw new IOException("Sign in to Steam once before running setup.");
        var users = Regex.Matches(File.ReadAllText(path), @"""(\d{17})""\s*\{([^{}]*)\}")
            .Cast<Match>().ToArray();
        var active = users.Where(user => Regex.IsMatch(user.Groups[2].Value, @"""MostRecent""\s+""1""")).ToArray();
        if (active.Length != 1 && users.Length != 1)
            throw new IOException("Open Steam with the account that should receive the shortcut, then exit Steam and rerun setup.");
        ulong id = ulong.Parse((active.Length == 1 ? active[0] : users[0]).Groups[1].Value, CultureInfo.InvariantCulture);
        string config = Path.Combine(steam, "userdata", unchecked((uint)id).ToString(CultureInfo.InvariantCulture), "config");
        if (!Directory.Exists(config)) throw new DirectoryNotFoundException("Steam's account configuration folder was not found.");
        return Path.Combine(config, "shortcuts.vdf");
    }

    private static void RequireSteamClosed()
    {
        if (Process.GetProcessesByName("steam").Length != 0)
            throw new InvalidOperationException("Exit Steam from its menu, then run setup again so Steam can load the new shortcut.");
    }

    private static void CopyDirectory(string source, string target)
    {
        Directory.CreateDirectory(target);
        foreach (string file in Directory.EnumerateFiles(source))
            File.Copy(file, Path.Combine(target, Path.GetFileName(file)));
        foreach (string directory in Directory.EnumerateDirectories(source))
            CopyDirectory(directory, Path.Combine(target, Path.GetFileName(directory)));
    }

    private static byte[] ReadBootCard(string game)
    {
        // The shipped DDS stores one tightly packed RGBX level.
        const int headerSize = 128, width = 1920, height = 1080, rowSize = width * 4;
        byte[] dds = File.ReadAllBytes(Path.Combine(game, "Assets", "BootScreen.dds"));
        if (dds.Length != headerSize + height * rowSize || BitConverter.ToUInt32(dds, 0) != 0x20534444 ||
            BitConverter.ToInt32(dds, 4) != 124 || BitConverter.ToInt32(dds, 12) != height ||
            BitConverter.ToInt32(dds, 16) != width || BitConverter.ToInt32(dds, 76) != 32 ||
            BitConverter.ToUInt32(dds, 80) != 0x40 || BitConverter.ToInt32(dds, 88) != 32 ||
            BitConverter.ToUInt32(dds, 92) != 0xff || BitConverter.ToUInt32(dds, 96) != 0xff00 ||
            BitConverter.ToUInt32(dds, 100) != 0xff0000 || BitConverter.ToUInt32(dds, 104) != 0)
            throw new InvalidDataException("The installed Tempest 4000 boot card is not in the expected format.");
        using (var bitmap = new Bitmap(width, height, PixelFormat.Format32bppRgb))
        using (var output = new MemoryStream())
        {
            var image = bitmap.LockBits(new Rectangle(0, 0, width, height),
                ImageLockMode.WriteOnly, PixelFormat.Format32bppRgb);
            try
            {
                var row = new byte[rowSize];
                for (int y = 0; y < height; y++)
                {
                    int input = headerSize + y * rowSize;
                    for (int x = 0; x < rowSize; x += 4)
                    {
                        row[x] = dds[input + x + 2];
                        row[x + 1] = dds[input + x + 1];
                        row[x + 2] = dds[input + x];
                    }
                    Marshal.Copy(row, 0, IntPtr.Add(image.Scan0, y * image.Stride), rowSize);
                }
            }
            finally { bitmap.UnlockBits(image); }
            bitmap.Save(output, ImageFormat.Png);
            return output.ToArray();
        }
    }

    private static void ReplaceFile(string path, byte[] bytes, bool backup)
    {
        string staging = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllBytes(staging, bytes);
            if (File.Exists(path))
            {
                string previous = backup ? path + ".t4k-" + Guid.NewGuid().ToString("N") + ".bak" : null;
                File.Replace(staging, path, previous);
            }
            else File.Move(staging, path);
        }
        finally { if (File.Exists(staging)) File.Delete(staging); }
    }

    private sealed class Payload
    {
        internal byte[] Executable, Bridge, Preflight;
        internal string Version;
    }

    private static Payload ReadPayload(string game)
    {
        byte[] patch = Resource("t4k.patch");
        var payload = new Payload
        {
            Executable = ApplyPatch(File.ReadAllBytes(Path.Combine(game, GameExe)), patch),
            Bridge = Resource(Bridge),
            Preflight = Resource(Preflight)
        };
        using (var hash = SHA256.Create())
            payload.Version = "build-" + BitConverter.ToString(
                hash.ComputeHash(patch.Concat(payload.Bridge).Concat(payload.Preflight).ToArray()))
                .Replace("-", "").ToLowerInvariant();
        return payload;
    }

    private static byte[] Resource(string key)
    {
        using (var resource = Assembly.GetExecutingAssembly().GetManifestResourceStream(key))
        using (var output = new MemoryStream())
        {
            if (resource == null) throw new InvalidDataException("The setup package is missing " + key);
            resource.CopyTo(output);
            return output.ToArray();
        }
    }

    private static byte[] ApplyPatch(byte[] source, byte[] patch)
    {
        using (var hash = SHA256.Create())
        using (var input = new MemoryStream(patch))
        using (var reader = new BinaryReader(input))
        using (var output = new MemoryStream())
        {
            int size = reader.ReadInt32();
            if (!hash.ComputeHash(source).SequenceEqual(reader.ReadBytes(32)))
                throw new InvalidDataException("This mod supports the verified Windows 10 build of Tempest 4000 on Steam.");
            byte[] expected = reader.ReadBytes(32);
            int offset = 0;
            while (input.Position < input.Length)
            {
                int start = reader.ReadInt32(), remove = reader.ReadInt32(), add = reader.ReadInt32();
                if (start < offset || start > source.Length || remove < 0 || remove > source.Length - start ||
                    add < 0 || add > input.Length - input.Position)
                    throw new InvalidDataException("The game patch contains invalid edits.");
                output.Write(source, offset, start - offset);
                output.Write(reader.ReadBytes(add), 0, add);
                offset = start + remove;
            }
            output.Write(source, offset, source.Length - offset);
            byte[] patched = output.ToArray();
            if (patched.Length != size || !hash.ComputeHash(patched).SequenceEqual(expected))
                throw new InvalidDataException("The patched game executable failed verification.");
            return patched;
        }
    }

    private static void VerifyPackage(string report)
    {
        string steam = SteamPath();
        string game = FindGame(steam);
        var payload = ReadPayload(game);
        byte[] card = ReadBootCard(game);
        using (var stream = new MemoryStream(card))
        using (var image = Image.FromStream(stream, false, true))
        {
            if (image.Width != 1920 || image.Height != 1080 || !image.RawFormat.Equals(ImageFormat.Png))
                throw new InvalidDataException("The converted boot card did not verify.");
        }
        string path = ShortcutPath(steam);
        byte[] data = File.Exists(path) ? File.ReadAllBytes(path) : null;
        var entries = ShortcutFile.Read(data);
        if (data != null && !data.SequenceEqual(ShortcutFile.Write(entries)))
            throw new InvalidDataException("Steam shortcut data did not round-trip byte for byte.");
        string target = Path.Combine(InstallRoot, Name + ".exe");
        string cardPath = Path.Combine(InstallRoot, LoadingCard);
        var updated = ShortcutFile.Update(data, Name, target, cardPath);
        var repeated = ShortcutFile.Update(updated, Name, target, cardPath);
        var entry = ShortcutFile.Read(updated).Select(field => (List<ShortcutField>)field.Value)
            .Single(fields => Equals(ShortcutFile.Get(fields, "Exe"), "\"" + target + "\""));
        if (!updated.SequenceEqual(repeated) || !Equals(ShortcutFile.Get(entry, "openvr"), 1) ||
            !Equals(ShortcutFile.Get(entry, "LaunchOptions"), "--launch-vr") ||
            !Equals(ShortcutFile.Get(entry, "icon"), cardPath))
            throw new InvalidDataException("Steam VR shortcut update did not verify.");
        string chosen = Path.Combine(steam, "steamapps", "common", "SteamVR", "steamxr_win32.json");
        var manifest = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(
            Encoding.UTF8.GetString(MakeNativeManifest(chosen)));
        var app = (Dictionary<string, object>)((System.Collections.ArrayList)manifest["applications"])[0];
        if (!Equals(app["app_key"], NativeKey) || !Equals(app["launch_type"], "binary") ||
            !Equals(app["is_openxr"], 1) || !Equals(app["image_path"], cardPath) ||
            !Equals(app["binary_path_windows"], Path.Combine(InstallRoot, NativeLauncher)) ||
            !Equals(app["arguments"], "--play --registered-steamvr \"" + chosen + "\""))
            throw new InvalidDataException("The SteamVR application manifest did not verify.");
        File.WriteAllLines(report, new[] { "Verified installed app and patched executable.",
            "Verified boot card conversion and the Steam shortcut image path.",
            "Verified shortcut round-trip, VR flag, repeat install, and registered OpenXR launch entry.", payload.Version });
    }
}
