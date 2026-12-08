#include <Windows.h>
#include <shellapi.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.ApplicationModel.AppService.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#ifdef LOOPBACK_UWP_CLIENT
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.UI.Core.h>
#endif
#include "../AppService/Protocol.h"

using namespace winrt;
using namespace Windows::ApplicationModel::AppService;
using namespace Windows::Foundation::Collections;
namespace
{
    std::ofstream report;
    void Require(bool value, char const* message) { if (!value) throw std::runtime_error(message); report << "PASS: " << message << '\n' << std::flush; }
    ValueSet Request(std::wstring const& operation, std::wstring const& package = {})
    {
        ValueSet values; values.Insert(L"ProtocolVersion", box_value(int32_t{1}));
        values.Insert(L"Operation", box_value(hstring(operation)));
        if (!package.empty()) values.Insert(L"PackageFamilyName", box_value(hstring(package)));
        return values;
    }
    ValueSet Send(AppServiceConnection const& connection, ValueSet const& request)
    {
        auto reply = connection.SendMessageAsync(request).get();
        if (reply.Status() != AppServiceResponseStatus::Success) throw std::runtime_error("App Service transport failed");
        auto values = reply.Message();
        if (values.HasKey(L"ProviderPackageFamilyName")) report << "Provider: " << to_string(unbox_value<hstring>(values.Lookup(L"ProviderPackageFamilyName"))) << '\n';
        report << "Response: " << to_string(unbox_value<hstring>(values.Lookup(L"Status"))) << " | "
            << to_string(unbox_value<hstring>(values.Lookup(L"Message"))) << " | Win32/HRESULT=0x" << std::hex
            << unbox_value<uint32_t>(values.Lookup(L"ErrorCode")) << std::dec << '\n' << std::flush;
        return values;
    }
    bool Is(ValueSet const& values, wchar_t const* status) { return unbox_value<hstring>(values.Lookup(L"Status")) == status; }
}
int RunClient(std::wstring arguments)
{
    auto folder = std::filesystem::path(std::wstring(Windows::Storage::ApplicationData::Current().LocalFolder().Path()));
    report.open(folder / L"appservice-client.txt");
    try
    {
#ifndef LOOPBACK_UWP_CLIENT
        auto activation = Windows::ApplicationModel::AppInstance::GetActivatedEventArgs();
        if (auto launch = activation.try_as<Windows::ApplicationModel::Activation::LaunchActivatedEventArgs>())
            if (!launch.Arguments().empty()) arguments = launch.Arguments();
#endif
        int count{}; auto argv = CommandLineToArgvW((L"client " + arguments).c_str(), &count);
        std::vector<std::wstring> args;
        for (int i = 1; i < count; ++i) args.emplace_back(argv[i]);
        LocalFree(argv);
        if (args.empty()) throw std::runtime_error("Provider package family name is required");
        auto mode = args.size() > 1 ? args[1] : L"verify";
        AppServiceConnection connection;
        connection.AppServiceName(loopback::ipc::ServiceName);
        connection.PackageFamilyName(hstring(args[0]));
        auto open = connection.OpenAsync().get();
        report << "Open status: " << static_cast<int>(open) << '\n' << std::flush;
        Require(open == AppServiceConnectionStatus::Success, "packaged AppServiceConnection opens");
        if (mode == L"contract")
        {
            Require(Is(Send(connection, Request(L"Unknown")), L"InvalidRequest"), "unknown operation is rejected");
            Require(Is(Send(connection, Request(L"GetStatus")), L"InvalidRequest"), "missing package is rejected");
            Require(Is(Send(connection, Request(L"AddExemption", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe")), L"InvalidRequest"), "adding without a direction is rejected");
            auto malformed = Request(L"AddExemption", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe"); malformed.Insert(L"Inbound", box_value(hstring(L"true")));
            Require(Is(Send(connection, malformed), L"InvalidRequest"), "incorrect field types are rejected");
            auto version = Request(L"GetStatus", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe"); version.Insert(L"ProtocolVersion", box_value(int32_t{2}));
            Require(Is(Send(connection, version), L"InvalidRequest"), "unsupported protocol version is rejected");
            auto both = Request(L"GetStatus", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe"); both.Insert(L"PackageName", box_value(hstring(L"Microsoft.MicrosoftOfficeHub")));
            Require(Is(Send(connection, both), L"InvalidRequest"), "ambiguous package fields are rejected");
        }
        else if (mode == L"verify")
        {
            auto values = Send(connection, Request(L"GetStatus", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe"));
            Require(Is(values, L"Ok"), "GetStatus reaches the elevated native broker");
            Require(unbox_value<hstring>(values.Lookup(L"Sid")) == L"S-1-15-2-930279079-3258969966-1203931420-3379063298-1496040207-3203565093-3038441310", "App Service uses the root Office Hub SID");
            Require(unbox_value<bool>(values.Lookup(L"OutboundKnown")) && unbox_value<bool>(values.Lookup(L"InboundKnown")), "both policy directions are readable");
            auto byName = Request(L"GetStatus"); byName.Insert(L"PackageName", box_value(hstring(L"Microsoft.MicrosoftOfficeHub")));
            Require(Is(Send(connection, byName), L"Ok"), "installed package name resolves without publisher suffix");
            Require(Is(Send(connection, Request(L"GetStatus", L"LoopbackManager.NoSuchPackage_abc")), L"TargetNotFound"), "uninstalled package is rejected");
            Require(Is(Send(connection, Request(L"Unknown")), L"InvalidRequest"), "unknown operation is rejected");
            Require(Is(Send(connection, Request(L"AddExemption", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe")), L"InvalidRequest"), "adding without a direction is rejected");
            auto malformed = Request(L"AddExemption", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe"); malformed.Insert(L"Inbound", box_value(hstring(L"true")));
            Require(Is(Send(connection, malformed), L"InvalidRequest"), "incorrect ValueSet field types are rejected");
            auto poll = Request(L"GetRequestStatus"); poll.Insert(L"RequestId", box_value(uint64_t{1234}));
            Require(Is(Send(connection, poll), L"AccessDenied"), "unknown approval IDs cannot be polled");
            auto version = Request(L"GetStatus", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe"); version.Insert(L"ProtocolVersion", box_value(int32_t{2}));
            Require(Is(Send(connection, version), L"InvalidRequest"), "unsupported protocol version is rejected");
        }
        else if (mode == L"add")
        {
            auto target = args.size() > 2 ? args[2] : std::wstring(Windows::ApplicationModel::Package::Current().Id().FamilyName());
            auto request = Request(L"AddExemption");
            request.Insert(target.find(L'_') == std::wstring::npos ? L"PackageName" : L"PackageFamilyName", box_value(hstring(target)));
            request.Insert(L"Inbound", box_value(true)); request.Insert(L"Outbound", box_value(true));
            auto values = Send(connection, request);
            Require(Is(values, L"PendingApproval") || Is(values, L"Ok"), "add request is queued for approval or already enabled");
            auto neededApproval = Is(values, L"PendingApproval");
            if (neededApproval)
            {
                auto id = unbox_value<uint64_t>(values.Lookup(L"RequestId"));
                report << "Approval request ID: " << id << '\n' << std::flush;
                for (unsigned i = 0; i < 150; ++i)
                {
                    std::this_thread::sleep_for(std::chrono::seconds(2));
                    auto poll = Request(L"GetRequestStatus"); poll.Insert(L"RequestId", box_value(id)); values = Send(connection, poll);
                    if (!Is(values, L"PendingApproval")) break;
                }
            }
            Require(Is(values, L"Ok"), neededApproval ? "user-approved request completed" : "already-enabled request completed without a policy change");
            Require(unbox_value<bool>(values.Lookup(L"OutboundEnabled")) && unbox_value<bool>(values.Lookup(L"InboundIPv4Enabled")) &&
                unbox_value<bool>(values.Lookup(L"InboundIPv6Enabled")), "outbound and inbound IPv4/IPv6 additions read back enabled");
        }
        else if (mode == L"offline") Require(Is(Send(connection, Request(L"GetStatus", L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe")), L"ManagerNotRunning"), "closed manager returns actionable status");
        else throw std::runtime_error("Unknown test mode");
        connection.Close(); report << "PASS: completed\n"; report.close(); return 0;
    }
    catch (hresult_error const& e) { report << "FAIL: HRESULT 0x" << std::hex << static_cast<uint32_t>(e.code().value) << ' ' << to_string(e.message()) << '\n'; }
    catch (std::exception const& e) { report << "FAIL: " << e.what() << '\n'; }
    report.close();
    return 1;
}
#ifdef LOOPBACK_UWP_CLIENT
struct ClientView : implements<ClientView, Windows::ApplicationModel::Core::IFrameworkView>
{
    Windows::UI::Core::CoreWindow window{nullptr};
    std::wstring arguments;
    void Initialize(Windows::ApplicationModel::Core::CoreApplicationView const& view)
    {
        view.Activated([this](auto&&, Windows::ApplicationModel::Activation::IActivatedEventArgs const& event) {
            if (auto launch = event.try_as<Windows::ApplicationModel::Activation::LaunchActivatedEventArgs>()) arguments = launch.Arguments();
            window.Activate();
            Work();
        });
    }
    void SetWindow(Windows::UI::Core::CoreWindow const& value) { window = value; }
    void Load(hstring const&) {}
    void Uninitialize() {}
    fire_and_forget Work()
    {
        auto lifetime = get_strong();
        co_await resume_background();
        RunClient(arguments);
        Windows::ApplicationModel::Core::CoreApplication::Exit();
    }
    void Run()
    {
        window.Dispatcher().ProcessEvents(Windows::UI::Core::CoreProcessEventsOption::ProcessUntilQuit);
    }
};
struct ClientFactory : implements<ClientFactory, Windows::ApplicationModel::Core::IFrameworkViewSource>
{
    Windows::ApplicationModel::Core::IFrameworkView CreateView() { return make<ClientView>(); }
};
#endif
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR commandLine, int)
{
    init_apartment(apartment_type::multi_threaded);
#ifdef LOOPBACK_UWP_CLIENT
    (void)commandLine;
    Windows::ApplicationModel::Core::CoreApplication::Run(make<ClientFactory>());
    return 0;
#else
    return RunClient(commandLine);
#endif
}
