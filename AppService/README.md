# AppContainer Loopback Tool App Service (protocol version 1)

The packaged native provider is named **`LoopbackManager.Exemptions`**. Set `AppServiceConnection.PackageFamilyName` to the installed **AppContainer Loopback Tool provider's** package family name. The Microsoft Store package uses `DimitrovDevApps.AppContainerLoopbackTool_ckt6pv0vfr1y2`; `release.ps1 -Development` builds use `LoopbackManager.Development_jj71tpba9m2cm`.

The service component runs separately from the WinUI window. Protected Windows policy operations are performed by the elevated AppContainer Loopback Tool process through a package-authenticated local named pipe. All code is native C++ and shipped in the same MSIX. No PowerShell, CheckNetIsolation, netsh, Windows service or external policy utility is invoked.

Open the packaged AppContainer Loopback Tool and accept its normal administrator consent before using the API. If it is closed, the endpoint still opens and returns `ManagerNotRunning`, `Success=false`, and `LaunchUri="loopback-manager:"`. A foreground UWP caller can offer an **Open AppContainer Loopback Tool** button that calls `Launcher.LaunchUriAsync(new Uri("loopback-manager:"))`, then retry after the user opens it. A background service request does not silently launch an elevated process. If the user turns off **Allow other apps to request exemptions** in Settings, `AddExemption` returns `Denied` without showing a prompt; `GetStatus` keeps working.

## Request ValueSet

| Key | Type | Meaning |
|---|---|---|
| `ProtocolVersion` | Int32 | Optional; defaults to 1. Other versions are rejected. |
| `Operation` | String | `GetStatus`, `AddExemption`, or `GetRequestStatus`. |
| `PackageFamilyName` | String | Full target PFN, e.g. `Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe`. Supply this **or** `PackageName`. |
| `PackageName` | String | Installed package identity name, e.g. `Microsoft.MicrosoftOfficeHub`. Ambiguous names require a PFN. |
| `Outbound` | Boolean | For `AddExemption`: add localhost client access. Defaults to false (unchanged). |
| `Inbound` | Boolean | For `AddExemption`: add localhost server access for both IPv4 and IPv6. Defaults to false (unchanged). |
| `RequestId` | UInt64 | For `GetRequestStatus`: the ID returned by `AddExemption`. No package fields are needed for polling. |

At least one direction must be true for `AddExemption`. The API adds exemptions; false does not remove one. Removal remains available in the application. Targets must be packages installed for the current Windows user; arbitrary SIDs, paths and executable commands are not accepted.

## Response ValueSet

Every valid transport response includes:

- `ProtocolVersion` (Int32), `Status` (String), `Success` (Boolean), `ErrorCode` (UInt32), `Message` (String).
- `PackageFamilyName` and `Sid` (String), canonical target identity when available.
- `OutboundKnown`, `InboundKnown`, `OutboundEnabled`, `InboundIPv4Enabled`, `InboundIPv6Enabled`, `InboundEnabled` (Boolean). A false *Known* flag means unavailable, not disabled. Inbound state represents this utility's owned exemption filters.
- `RequestId` (UInt64), `LaunchUri` (String), and `ProviderPackageFamilyName` (String).
- `ManagerRunning` (Boolean): the manager process is running. While it starts, before its pipe is ready, requests return `Busy` with `ManagerRunning=true`: retry instead of launching `loopback-manager:` again. The service detects the manager through a lock file the running packaged manager keeps in its LocalState.

`Status` is one of `Ok`, `PendingApproval`, `Denied`, `InvalidRequest`, `TargetNotFound`, `ManagerNotRunning`, `Busy`, `Expired`, `AccessDenied`, `BackendError`. `Success` is true only for `Ok`. Error messages are diagnostic text; use the stable status and flags for client decisions.

An add that is already fully enabled returns `Ok` without changing policy. Otherwise it returns `PendingApproval` immediately and presents a localized approval dialog showing the Windows-authenticated caller PFN, canonical target PFN and requested directions. The default button is Cancel. Poll `GetRequestStatus` with the returned ID every 1–2 seconds. Requests expire after five minutes, and only the same caller package can poll its request. Closing the connection does not revoke an already queued approval; reconnect with the same caller identity and request ID. Closing AppContainer Loopback Tool discards outstanding requests.

Only a user-approved request reaches the native write APIs. Results are read back before returning `Ok`. Inbound IPv4/IPv6 changes are transactional. Adding both directions uses two independent Windows policy APIs; on an error retrieve current status, as one direction may have completed. Unrelated exemptions are preserved.

## UWP C# example

```csharp
using System;
using System.Threading.Tasks;
using Windows.ApplicationModel.AppService;
using Windows.Foundation.Collections;

public static async Task<ValueSet> AddLoopbackAsync(string providerPfn, string targetPfn)
{
    using (var connection = new AppServiceConnection())
    {
        connection.AppServiceName = "LoopbackManager.Exemptions";
        connection.PackageFamilyName = providerPfn;
        if (await connection.OpenAsync() != AppServiceConnectionStatus.Success)
            throw new InvalidOperationException("Install the packaged AppContainer Loopback Tool provider.");

        var reply = await connection.SendMessageAsync(new ValueSet
        {
            ["ProtocolVersion"] = 1,
            ["Operation"] = "AddExemption",
            ["PackageFamilyName"] = targetPfn,
            ["Inbound"] = true,
            ["Outbound"] = true
        });
        if (reply.Status != AppServiceResponseStatus.Success)
            throw new InvalidOperationException("App Service transport failed.");

        var result = reply.Message;
        for (int i = 0; (string)result["Status"] == "PendingApproval" && i < 150; ++i)
        {
            await Task.Delay(2000);
            reply = await connection.SendMessageAsync(new ValueSet
            {
                ["Operation"] = "GetRequestStatus",
                ["RequestId"] = (ulong)result["RequestId"]
            });
            if (reply.Status != AppServiceResponseStatus.Success)
                throw new InvalidOperationException("App Service disconnected; query status before retrying.");
            result = reply.Message;
        }
        return result; // Inspect Status/Success, not only the transport result.
    }
}
```

To retrieve state, send `Operation="GetStatus"` and either package field. To request access for the calling UWP app itself, pass `Windows.ApplicationModel.Package.Current.Id.FamilyName` as `targetPfn`.

## C++/WinRT status request

```cpp
winrt::Windows::ApplicationModel::AppService::AppServiceConnection connection;
connection.AppServiceName(L"LoopbackManager.Exemptions");
connection.PackageFamilyName(providerPfn); // AppContainer Loopback Tool's PFN, not the client's.
auto opened = co_await connection.OpenAsync();
if (opened != winrt::Windows::ApplicationModel::AppService::AppServiceConnectionStatus::Success)
    throw winrt::hresult_error(E_FAIL, L"App Service could not be opened");
winrt::Windows::Foundation::Collections::ValueSet request;
request.Insert(L"Operation", winrt::box_value(winrt::hstring(L"GetStatus")));
request.Insert(L"PackageFamilyName", winrt::box_value(targetPfn));
auto response = co_await connection.SendMessageAsync(request);
// Check response.Status(), then response.Message()["Status"] and the Known flags.
```

The `tests/AppServiceClient.vcxproj` desktop client and `tests/UwpAppServiceClient.vcxproj` CoreApplication/AppContainer client use separate development packages to exercise the real endpoint. Test payloads are not included in the production package.

Run `tests/Test-AppService.ps1 -Platform ARM64 -Uwp -Mode verify` with the manager already open to check status by package family and short name, the Office Hub root SID, both direction flags, and request validation. Use `-Mode offline` with the manager closed, or `-Mode contract` to check invalid requests without accessing policy. `-Mode add -TargetPackageFamilyName <installed-target>` asks the manager to add both directions and waits for the user's approval; it changes real policy only when approved.

For example, `tests/Test-AppService.ps1 -Platform ARM64 -Uwp -Mode add -TargetPackageName 6615IvanDimitrov89.EnergyPlayer` sends a `PackageName` request for Energy Player. Already-enabled directions return `Ok` without an approval or policy change.
