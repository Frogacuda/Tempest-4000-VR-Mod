# Tempest 4000 VR

An unofficial OpenXR mod for the Windows Steam edition of **Tempest 4000**. It implements full native headset and controller support through OpenXR. It adds a second entry called **Tempest 4000 VR** to your Steam library.
Use the original **Tempest 4000** entry for desktop play.

## Install and play

1. Install Tempest 4000 and SteamVR through Steam. The mod supports the game's **Win10** executable from Steam build **3286015**.
2. Download **Tempest 4000 VR Setup.exe** from the release. Exit Steam completely, run the installer, and confirm the installation. Setup finds the game in your Steam libraries and creates a VR copy under `%LOCALAPPDATA%\Tempest 4000 VR`.
3. Connect your headset and launch **Tempest 4000 VR** from desktop Steam or your SteamVR library. You can start it from desktop Steam with SteamVR closed. Sit where you want to play and face forward as the game starts.

The game uses the eye resolution, field of view, and timing supplied by OpenXR. To change the render resolution in SteamVR, adjust the resolution setting and relaunch the game. The VR entry skips the desktop resolution picker.

## Controls

Use an Xbox-compatible controller, VR controllers, or both together. The Xbox controller keeps the game's usual bindings. Press **View/Select** to center the camera on your current position and heading. You can still look up, down, or tilt your head.

| Action | Quest Touch | Valve Index | Vive wands |
| --- | --- | --- | --- |
| Steer or navigate | Left stick | Left stick | Left trackpad |
| Move the pause camera | Right stick | Right stick | Right trackpad |
| Fire or confirm | Right A | Right A | Right trackpad click |
| Back or SuperZapper | Right B | Right B | Left trackpad click |
| Jump | Right trigger | Right trigger | Right trigger |
| Open menu | Left X | Left A | Right grip |
| Quit from pause | Left Y | Left B | Left menu button |
| Pause or resume | Right stick click | Right stick click | Right menu button |
| Recenter | Left stick click | Left stick click | Left grip |

## Update or remove

To update, exit Steam and run the new setup executable. It reuses the VR library entry.

To uninstall, remove **Tempest 4000 VR** from your Steam library using **Manage → Remove non-Steam game from your library**. After the game exits, you can delete `%LOCALAPPDATA%\Tempest 4000 VR`. Copy any local saves or settings you want to keep before deleting that folder.

## Troubleshooting

- **Setup cannot find the game.** Check that the Steam installation includes `Tempest 4000\Win10\Tempest4000.exe`. If setup reports a different executable, verify the game's installed files in Steam.
- **The headset stays on the SteamVR dashboard.** Launch the **Tempest 4000 VR** entry. For Quest Link, connect to the PC before starting the game.
- **SteamVR says the game is already running (106).** Close any remaining copy of Tempest 4000. If the game has exited and the message persists, restart SteamVR.
- **Reporting a startup issue.** Open `%LOCALAPPDATA%\Tempest 4000 VR\current.txt` to find the active build folder. Include its `t4k-steamvr-launch.log` and `t4k-openxr.log`, along with your headset model and the time of the failed launch.

## Build the installer

Use 64-bit Windows with Visual Studio C++ Build Tools and a Windows SDK, CMake 3.21 or newer, Git, Python 3, and the .NET Framework 4.x compiler. The game loads a **32-bit** bridge. CMake fetches a pinned Khronos OpenXR SDK when configuring the build.

From the repository root, run the following in PowerShell. Set `$game` to the Win10 folder in your Steam library.

```powershell
$game = 'C:\Program Files (x86)\Steam\steamapps\common\Tempest 4000\Win10'
cmake -S . -B build -A Win32
cmake --build build --config Release --target t4k_xr_preflight
py -3 tools/package.py "$game" build/Release/t4k_openxr.dll "dist/Tempest 4000 VR Setup.exe"
```

To check the installer against your Steam installation, run the following command and read the report. The check verifies the game patch, loading artwork, shortcut update, and SteamVR manifest.

```powershell
& ".\dist\Tempest 4000 VR Setup.exe" --check "$PWD\dist\package-check.txt" | Out-Null
Get-Content .\dist\package-check.txt
```

The installer contains the bridge, a runtime check, and a patch for the supported executable. It reads the game and artwork from the player's own Steam installation. Third-party component notices are included in the repository and installed alongside the mod. [Third-party notices](ThirdPartyNotices.txt)

GitHub Actions builds the installer on a hosted Windows runner. Omitting the game folder from the packaging command generates the same patch from the published layout of Steam build 3286015. The packaging tool checks its SHA-256 against the patch verified with the retail executable.

## License

The mod's original source code and documentation are available under the [MIT License](LICENSE). Tempest 4000 and its game assets retain their respective owners' rights. The bundled OpenXR loader retains its [third-party license](ThirdPartyNotices.txt).

## Code signing policy

[Frogacuda](https://github.com/Frogacuda) maintains the repository, reviews contributions and approves production signing requests. The signing workflow builds the installer from source on GitHub-hosted Windows runners. Production signing requires approval of the specific build. After signing, the release job verifies the Windows publisher, timestamp and installer contents before updating the download and its checksum.

The mod writes diagnostics locally. It relies on the player's installed Steam client and OpenXR runtime for their respective services. Steam's online services are covered by the [Steam privacy policy](https://store.steampowered.com/privacy_agreement/).

The free signing provider selected for this project is [SignPath.io](https://about.signpath.io/), with a certificate from [SignPath Foundation](https://signpath.org/). Enrollment and a valid Windows signature are required before a build can be published as signed. [Signing setup](.github/signpath/README.md)
