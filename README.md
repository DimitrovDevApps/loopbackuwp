# AppContainer Loopback Tool

A Windows app for managing localhost (loopback) exemptions for UWP and other AppContainer apps. It gives you a UI instead of running `CheckNetIsolation.exe LoopbackExempt` in an administrator prompt, and handles each direction separately:

- **Outbound** lets the app connect to services on localhost. Same as `CheckNetIsolation.exe LoopbackExempt -a -n=<PackageFamilyName>`.
- **Inbound** lets local programs connect to a server running inside the app, for both IPv4 and IPv6. It's a persistent version of `CheckNetIsolation.exe LoopbackExempt -is`.

The app is written in C++20 with WinUI 3 and calls the Windows APIs directly. It never launches CheckNetIsolation, PowerShell or netsh. It requires administrator rights because Windows only allows administrators to change these settings.

## Features

- Search installed and development packages by name, package family name or SID, and filter to apps with exemptions.
- **Add app…** accepts a package family name or SID that automatic discovery missed.
- Right-click an app to copy its SID.
- 17 interface languages, including right-to-left Arabic.
- Other packaged apps can request exemptions through an App Service; you approve each request (see [App Service API](#app-service-api)).

## Settings

| Setting | Default | Effect |
| --- | --- | --- |
| Language | Windows language | Interface language, applied immediately. |
| Allow other apps to request exemptions | On | When off, the App Service denies every add request. Status reads still work. |
| Approve app requests automatically | Off | Skips the approval dialog for App Service requests. |

Settings are stored per user under `HKCU\Software\LoopbackManager`.

## How it works

- **Outbound:** `NetworkIsolationGetAppContainerConfig` / `NetworkIsolationSetAppContainerConfig`. The current list is read right before each change, so other exemptions are kept.
- **Inbound:** persistent Windows Filtering Platform permit filters at `FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4` and `_V6`, in the AppContainer isolation sublayer. They match only loopback traffic for the exact package SID. Both filters are added or removed together in one transaction, and the app only removes filters it created.
- Turning a switch off removes the exemption; it doesn't add a block rule. Exemptions persist after the app closes and after it's uninstalled, so turn switches off first if you want them gone.
- This tool only manages loopback. It doesn't open internet or LAN access, and other firewall rules or policies can still block traffic.

## App Service API

The packaged app exposes the `LoopbackManager.Exemptions` App Service and the `loopback-manager:` protocol so other apps can read status and request exemptions. The tool must be open, and requests need approval unless automatic approval is on. See [AppService/README.md](AppService/README.md) for the request format and examples.

## Build

Requirements: Windows 10 version 2004 (build 19041) or later, and Visual Studio 2022 or later with **Desktop development with C++** and a Windows SDK. Install the ARM64 C++ tools to build for ARM64.

```powershell
.\build.ps1 -Platform x64
```

```powershell
.\build.ps1 -Platform ARM64
```

The output in `artifacts/<platform>/Release` is self-contained; keep the whole folder together. To build the MSIX, open `LoopbackManager.sln` and use the **LoopbackManager.Package** project, or run `release.ps1`. Visual Studio must run as administrator to debug the app.

## Tests

```powershell
.\test.ps1 -Platform x64
```

Add `-LocalizationOnly` for the translation tests. Run `-Integration` from an administrator prompt for policy tests; they use a temporary AppContainer profile and don't change installed apps.

## License

[MIT](LICENSE). See [PRIVACY.md](PRIVACY.md) for the privacy policy.
