using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using Microsoft.Win32.SafeHandles;

internal static class SteamVrHandoff
{
    private const int UtilityApplication = 4;
    private const int BackgroundApplication = 3;
    private const uint LoadWithDependencies = 0x00001100;
    private const string ApplicationsInterface = "FnTable:IVRApplications_008";
    private const int RegisterManifest = 0;
    private const int ReadProcessKey = 5;
    private const int LaunchRegisteredApplication = 6;
    private const int AssignProcessKey = 11;
    private const int ReadApplicationProcessId = 12;
    private const int ApplicationAlreadyRunning = 106;
    private const int ApplicationAlreadyStarting = 110;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr LoadLibraryEx(string path, IntPtr reserved, uint flags);

    [DllImport("kernel32.dll", CharSet = CharSet.Ansi, ExactSpelling = true)]
    private static extern IntPtr GetProcAddress(IntPtr module, string name);

    [DllImport("kernel32.dll")]
    private static extern bool FreeLibrary(IntPtr module);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern SafeProcessHandle OpenProcess(uint access, bool inheritHandle, uint pid);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool QueryFullProcessImageName(SafeProcessHandle process, uint flags, StringBuilder name, ref uint length);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate uint Initialize(out int error, int applicationType, IntPtr startupInfo);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate IntPtr GetInterface([MarshalAs(UnmanagedType.LPStr)] string name, out int error);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void Shutdown();

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate int GetProcessKey(uint pid, StringBuilder key, uint capacity);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate int IdentifyProcess(uint pid, [MarshalAs(UnmanagedType.LPStr)] string key);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate int AddManifest([MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        [MarshalAs(UnmanagedType.I1)] bool temporary);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate int Launch([MarshalAs(UnmanagedType.LPStr)] string key);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate uint GetApplicationProcessId([MarshalAs(UnmanagedType.LPStr)] string key);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate int FindOverlay([MarshalAs(UnmanagedType.LPStr)] string key, out ulong handle);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    [return: MarshalAs(UnmanagedType.I1)]
    private delegate bool GetBool([MarshalAs(UnmanagedType.LPStr)] string section,
        [MarshalAs(UnmanagedType.LPStr)] string key, out int error);

    internal static string LaunchOpenXr(string runtime, string manifest, string key, Action<string> log)
    {
        return WithApplications(runtime, BackgroundApplication, (applications, getInterface) =>
        {
            WaitForSteamClient(getInterface, log);
            if (manifest != null)
            {
                var register = (AddManifest)Marshal.GetDelegateForFunctionPointer(
                    Marshal.ReadIntPtr(applications, RegisterManifest * IntPtr.Size), typeof(AddManifest));
                int registration = register(manifest, true);
                if (registration != 0) return "SteamVR manifest registration returned " + registration + ".";
            }
            var launch = (Launch)Marshal.GetDelegateForFunctionPointer(
                Marshal.ReadIntPtr(applications, LaunchRegisteredApplication * IntPtr.Size), typeof(Launch));
            int error = launch(key);
            if (error == ApplicationAlreadyRunning)
            {
                var processId = (GetApplicationProcessId)Marshal.GetDelegateForFunctionPointer(
                    Marshal.ReadIntPtr(applications, ReadApplicationProcessId * IntPtr.Size), typeof(GetApplicationProcessId));
                uint owner = processId(key);
                log("SteamVR reported the app already running under PID " + owner + ".");
                if (owner == 0 || RestoreDashboardIdentity(applications, runtime, key, processId, owner, log))
                    error = launch(key);
                if (error == ApplicationAlreadyRunning)
                    return "SteamVR still has Tempest 4000 VR marked as running. Close any open copy of the game. " +
                        "If it is already closed, restart SteamVR and try again (106).";
            }
            if (error == ApplicationAlreadyStarting)
            {
                log("SteamVR reports the registered scene is already starting.");
                return null;
            }
            if (error != 0) return "SteamVR application launch returned " + error + ".";
            log("SteamVR accepted the VR launch for " + key + ".");
            return null;
        });
    }

    private static void WaitForSteamClient(GetInterface getInterface, Action<string> log)
    {
        // On a cold start the Steam client connects to the compositor and publishes
        // its library overlay before the game creates a window. The system dashboard
        // and the game's desktop frame may only appear after the scene starts.
        int error;
        IntPtr overlays = getInterface("FnTable:IVROverlay_027", out error);
        if (error != 0 || overlays == IntPtr.Zero) return;
        var find = (FindOverlay)Marshal.GetDelegateForFunctionPointer(Marshal.ReadIntPtr(overlays), typeof(FindOverlay));
        const string libraryOverlay = "valve.steam.gamepadui.main";
        ulong handle;
        if (find(libraryOverlay, out handle) == 0) return;

        IntPtr settings = getInterface("FnTable:IVRSettings_003", out error);
        if (error == 0 && settings != IntPtr.Zero)
        {
            const int readBool = 5;
            var read = (GetBool)Marshal.GetDelegateForFunctionPointer(
                Marshal.ReadIntPtr(settings, readBool * IntPtr.Size), typeof(GetBool));
            if ((!read("steamvr", "startDashboardFromAppLaunch", out error) && error == 0) ||
                (!read("dashboard", "enableDashboard", out error) && error == 0) ||
                (!read("dashboard", "autoShowGameTheater", out error) && error == 0)) return;
        }

        var clock = Stopwatch.StartNew();
        while (clock.ElapsedMilliseconds < 15000)
        {
            if (find(libraryOverlay, out handle) == 0)
            {
                log("Steam's VR library connected after " + clock.ElapsedMilliseconds + " ms.");
                return;
            }
            Thread.Sleep(100);
        }
        log("Steam's VR library was unavailable after 15 seconds. Continuing the registered VR launch.");
    }

    private static bool RestoreDashboardIdentity(IntPtr applications, string runtime, string key,
        GetApplicationProcessId processId, uint owner, Action<string> log)
    {
        string expected = Path.GetFullPath(Path.Combine(Path.GetDirectoryName(runtime), "bin", "win64", "vrdashboard.exe"));
        const uint queryLimitedInformation = 0x1000;
        using (var process = OpenProcess(queryLimitedInformation, false, owner))
        {
            if (process.IsInvalid)
            {
                int error = Marshal.GetLastWin32Error();
                log("Could not open the reported SteamVR owner, Windows result " + error + ".");
                return error == 87; // The reported PID has already exited.
            }
            var path = new StringBuilder(32768);
            uint length = (uint)path.Capacity;
            if (!QueryFullProcessImageName(process, 0, path, ref length))
            {
                log("Could not read the SteamVR owner's executable, Windows result " + Marshal.GetLastWin32Error() + ".");
                return false;
            }
            if (!string.Equals(path.ToString(), expected, StringComparison.OrdinalIgnoreCase)) return false;
            // A transition may have completed while Windows was resolving the executable.
            uint current = processId(key);
            if (current != owner) return current == 0;
            var identify = (IdentifyProcess)Marshal.GetDelegateForFunctionPointer(
                Marshal.ReadIntPtr(applications, AssignProcessKey * IntPtr.Size), typeof(IdentifyProcess));
            int result = identify(owner, "openvr.component.vrdashboard");
            log("SteamVR dashboard identity request returned " + result + ".");
            return result == 0;
        }
    }

    internal static string Identify(string runtime, Process game, string stockKey, string shortcutKey)
    {
        return WithApplications(runtime, UtilityApplication, (applications, getInterface) =>
        {
            var getKey = (GetProcessKey)Marshal.GetDelegateForFunctionPointer(
                Marshal.ReadIntPtr(applications, ReadProcessKey * IntPtr.Size), typeof(GetProcessKey));
            var identify = (IdentifyProcess)Marshal.GetDelegateForFunctionPointer(
                Marshal.ReadIntPtr(applications, AssignProcessKey * IntPtr.Size), typeof(IdentifyProcess));
            var clock = Stopwatch.StartNew();
            var key = new StringBuilder(128);
            uint pid = (uint)game.Id;
            while (!game.HasExited && clock.ElapsedMilliseconds < 10000)
            {
                if (getKey(pid, key, (uint)key.Capacity) == 0)
                {
                    string current = key.ToString();
                    if (current == shortcutKey) return "SteamVR already associated the game with " + shortcutKey + ".";
                    if (current == stockKey)
                    {
                        int error = identify(pid, shortcutKey);
                        if (error == 0 && getKey(pid, key, (uint)key.Capacity) == 0 && key.ToString() == shortcutKey)
                            return "SteamVR associated the game with " + shortcutKey + ".";
                        return "SteamVR application handoff could not be verified (result " + error + ").";
                    }
                }
                Thread.Sleep(15);
            }
            return "The game’s SteamVR connection did not become available for identification.";
        });
    }

    private static string WithApplications(string runtime, int applicationType, Func<IntPtr, GetInterface, string> action)
    {
        string architecture = IntPtr.Size == 8 ? "win64" : "win32";
        string library = Path.Combine(Path.GetDirectoryName(runtime), "bin", architecture, "openvr_api.dll");
        IntPtr module = LoadLibraryEx(library, IntPtr.Zero, LoadWithDependencies);
        if (module == IntPtr.Zero) return "OpenVR library unavailable.";
        Shutdown shutdown = null;
        bool initialized = false;
        try
        {
            IntPtr initAddress = GetProcAddress(module, "VR_InitInternal2");
            IntPtr interfaceAddress = GetProcAddress(module, "VR_GetGenericInterface");
            IntPtr shutdownAddress = GetProcAddress(module, "VR_ShutdownInternal");
            if (initAddress == IntPtr.Zero || interfaceAddress == IntPtr.Zero || shutdownAddress == IntPtr.Zero)
                return "OpenVR application functions unavailable.";

            var initialize = (Initialize)Marshal.GetDelegateForFunctionPointer(initAddress, typeof(Initialize));
            var getInterface = (GetInterface)Marshal.GetDelegateForFunctionPointer(interfaceAddress, typeof(GetInterface));
            shutdown = (Shutdown)Marshal.GetDelegateForFunctionPointer(shutdownAddress, typeof(Shutdown));
            int error;
            initialize(out error, applicationType, IntPtr.Zero);
            if (error != 0) return "OpenVR initialization returned " + error + ".";
            initialized = true;
            IntPtr applications = getInterface(ApplicationsInterface, out error);
            if (error != 0 || applications == IntPtr.Zero) return "OpenVR applications interface unavailable.";

            return action(applications, getInterface);
        }
        finally
        {
            if (initialized) shutdown();
            FreeLibrary(module);
        }
    }
}
