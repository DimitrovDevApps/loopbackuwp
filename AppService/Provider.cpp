#include "Protocol.h"
#include <winstring.h>
#include <utility>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.AppService.h>
#include <winrt/Windows.ApplicationModel.Background.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <atomic>

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Foundation::Collections;
using namespace Windows::ApplicationModel::AppService;
using namespace Windows::ApplicationModel::Background;
using namespace loopback::ipc;

namespace
{
    hstring String(ValueSet const& values, wchar_t const* key)
    {
        auto value = values.TryLookup(key);
        return value ? unbox_value<hstring>(value) : hstring{};
    }
    bool Boolean(ValueSet const& values, wchar_t const* key)
    {
        auto value = values.TryLookup(key);
        return value ? unbox_value<bool>(value) : false;
    }
    wchar_t const* CodeName(Code code)
    {
        switch (code)
        {
        case Code::Ok: return L"Ok";
        case Code::PendingApproval: return L"PendingApproval";
        case Code::Denied: return L"Denied";
        case Code::InvalidRequest: return L"InvalidRequest";
        case Code::TargetNotFound: return L"TargetNotFound";
        case Code::ManagerNotRunning: return L"ManagerNotRunning";
        case Code::Busy: return L"Busy";
        case Code::Expired: return L"Expired";
        case Code::AccessDenied: return L"AccessDenied";
        default: return L"BackendError";
        }
    }
    ValueSet Values(Response const& result, hstring const& provider)
    {
        ValueSet values;
        values.Insert(L"ProtocolVersion", box_value(int32_t{1}));
        values.Insert(L"Status", box_value(hstring(CodeName(result.code))));
        values.Insert(L"Success", box_value(result.code == Code::Ok));
        values.Insert(L"ErrorCode", box_value(result.error));
        values.Insert(L"Message", box_value(hstring(Text(result.message))));
        values.Insert(L"RequestId", box_value(result.requestId));
        values.Insert(L"PackageFamilyName", box_value(hstring(Text(result.family))));
        values.Insert(L"Sid", box_value(hstring(Text(result.sid))));
        values.Insert(L"OutboundKnown", box_value((result.flags & OutboundKnown) != 0));
        values.Insert(L"InboundKnown", box_value((result.flags & InboundKnown) != 0));
        values.Insert(L"OutboundEnabled", box_value((result.flags & OutboundEnabled) != 0));
        values.Insert(L"InboundIPv4Enabled", box_value((result.flags & InboundV4) != 0));
        values.Insert(L"InboundIPv6Enabled", box_value((result.flags & InboundV6) != 0));
        values.Insert(L"InboundEnabled", box_value((result.flags & (InboundV4 | InboundV6)) == (InboundV4 | InboundV6)));
        // True when the manager process runs, also while it starts and before its pipe is ready:
        // callers must then retry instead of launching it a second time.
        values.Insert(L"ManagerRunning", box_value((result.flags & ManagerRunning) != 0));
        values.Insert(L"LaunchUri", box_value(hstring(L"loopback-manager:")));
        values.Insert(L"ProviderPackageFamilyName", box_value(provider));
        return values;
    }
    Response Send(Request const& request, hstring const& provider)
    {
        auto pipe = PipeName(std::wstring(provider));
        std::wstring localFolder;
        try { localFolder = std::wstring(Windows::Storage::ApplicationData::Current().LocalFolder().Path()); } catch (...) {}
        auto failure = [&localFolder](DWORD error) {
            auto code = error == ERROR_ACCESS_DENIED ? Code::AccessDenied :
                error == ERROR_SEM_TIMEOUT || error == ERROR_PIPE_BUSY ? Code::Busy :
                error == ERROR_FILE_NOT_FOUND || error == ERROR_PIPE_NOT_CONNECTED ? Code::ManagerNotRunning : Code::BackendError;
            if (code == Code::ManagerNotRunning && !localFolder.empty() && IsManagerLockHeld(localFolder))
            {
                // Running but its pipe is not up yet (starting up): not a reason to launch it again.
                auto busy = Result(Code::Busy, L"AppContainer Loopback Tool is starting. Retry this request in a moment.");
                busy.error = error; busy.flags |= ManagerRunning; return busy;
            }
            auto result = Result(code, code == Code::ManagerNotRunning ?
                L"Open AppContainer Loopback Tool and accept Windows administrator consent, then retry this request." :
                L"The local manager connection failed. See ErrorCode and retry status before adding exemptions.");
            result.error = error; return result;
        };
        if (!WaitNamedPipeW(pipe.c_str(), 1500)) return failure(GetLastError());
        CREATEFILE2_EXTENDED_PARAMETERS options{sizeof(options)};
        options.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
        options.dwFileFlags = FILE_FLAG_OVERLAPPED;
        options.dwSecurityQosFlags = SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION;
        HANDLE handle = CreateFile2(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, OPEN_EXISTING, &options);
        if (handle == INVALID_HANDLE_VALUE) return failure(GetLastError());
        DWORD mode = PIPE_READMODE_MESSAGE;
        if (!SetNamedPipeHandleState(handle, &mode, nullptr, nullptr))
        {
            auto error = GetLastError(); CloseHandle(handle); return failure(error);
        }
        auto transfer = [handle](void* bytes, DWORD count, bool write) {
            OVERLAPPED io{}; io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!io.hEvent) return GetLastError();
            DWORD done{};
            BOOL ok = write ? WriteFile(handle, bytes, count, &done, &io) : ReadFile(handle, bytes, count, &done, &io);
            DWORD error = ok ? ERROR_SUCCESS : GetLastError();
            if (!ok && error == ERROR_IO_PENDING)
            {
                if (WaitForSingleObject(io.hEvent, 15000) == WAIT_OBJECT_0)
                { ok = GetOverlappedResult(handle, &io, &done, FALSE); error = ok ? ERROR_SUCCESS : GetLastError(); }
                else { CancelIoEx(handle, &io); GetOverlappedResult(handle, &io, &done, TRUE); error = ERROR_SEM_TIMEOUT; }
            }
            CloseHandle(io.hEvent);
            return error ? error : done == count ? ERROR_SUCCESS : ERROR_INVALID_DATA;
        };
        Response response;
        auto error = transfer(const_cast<Request*>(&request), sizeof(request), true);
        if (!error) error = transfer(&response, sizeof(response), false);
        if (!error) { BYTE ack{1}; transfer(&ack, 1, true); }
        CloseHandle(handle);
        if (error) return failure(error);
        if (response.magic != Magic || response.version != 1)
            return Result(Code::BackendError, L"Invalid response from AppContainer Loopback Tool.");
        response.flags |= ManagerRunning; // it answered through its pipe
        return response;
    }
    struct Provider : implements<Provider, IBackgroundTask>
    {
        BackgroundTaskDeferral m_deferral{nullptr};
        AppServiceConnection m_connection{nullptr};
        hstring m_caller;
        hstring m_provider;
        std::atomic<unsigned> m_active{};
        std::atomic<bool> m_closed{};
        hstring GetRuntimeClassName() const { return L"LoopbackManager.AppService.Provider"; }
        void Close()
        {
            if (!m_closed.exchange(true))
            {
                auto connection = std::exchange(m_connection, nullptr);
                if (connection) connection.Close();
                if (m_deferral) m_deferral.Complete();
            }
        }
        void Run(IBackgroundTaskInstance const& task)
        {
            m_deferral = task.GetDeferral();
            auto details = task.TriggerDetails().as<AppServiceTriggerDetails>();
            m_caller = details.CallerPackageFamilyName();
            m_provider = Windows::ApplicationModel::Package::Current().Id().FamilyName();
            m_connection = details.AppServiceConnection();
            auto weak = get_weak();
            task.Canceled([weak](auto&&, auto&&) { if (auto self = weak.get()) self->Close(); });
            m_connection.ServiceClosed([weak](auto&&, auto&&) { if (auto self = weak.get()) self->Close(); });
            m_connection.RequestReceived([self = get_strong()](auto&&, AppServiceRequestReceivedEventArgs const& args) { self->Receive(args); });
        }
        fire_and_forget Receive(AppServiceRequestReceivedEventArgs args)
        {
            auto lifetime = get_strong();
            auto deferral = args.GetDeferral();
            Response response;
            bool active = m_active.fetch_add(1) < 8;
            try
            {
                if (!active) response = Result(Code::Busy, L"Too many simultaneous requests.");
                else
                {
                    auto values = args.Request().Message();
                    auto version = values.TryLookup(L"ProtocolVersion");
                    if (version && unbox_value<int32_t>(version) != 1) throw hresult_invalid_argument(L"Unsupported protocol version.");
                    Request request;
                    Put(request.caller, std::wstring(m_caller));
                    if (m_caller.empty()) throw hresult_access_denied(L"The caller must have package identity.");
                    auto operation = String(values, L"Operation");
                    if (operation == L"GetStatus") request.operation = Operation::GetStatus;
                    else if (operation == L"AddExemption") request.operation = Operation::AddExemption;
                    else if (operation == L"GetRequestStatus") request.operation = Operation::GetRequestStatus;
                    else throw hresult_invalid_argument(L"Unknown operation.");
                    if (request.operation == Operation::GetRequestStatus)
                    {
                        request.requestId = unbox_value<uint64_t>(values.Lookup(L"RequestId"));
                        if (!request.requestId) throw hresult_invalid_argument(L"RequestId is required.");
                    }
                    else
                    {
                        auto family = String(values, L"PackageFamilyName");
                        auto name = String(values, L"PackageName");
                        if (family.empty() == name.empty()) throw hresult_invalid_argument(L"Supply exactly one PackageFamilyName or PackageName.");
                        Put(request.package, std::wstring(family.empty() ? name : family));
                        if (request.operation == Operation::AddExemption)
                        {
                            request.directions = (Boolean(values, L"Outbound") ? Outbound : 0) | (Boolean(values, L"Inbound") ? Inbound : 0);
                            if (!request.directions) throw hresult_invalid_argument(L"Select Inbound, Outbound, or both.");
                        }
                    }
                    co_await resume_background();
                    response = Send(request, m_provider);
                }
            }
            catch (hresult_access_denied const& e) { response = Result(Code::AccessDenied, e.message().c_str()); response.error = e.code().value; }
            catch (hresult_error const& e) { response = Result(Code::InvalidRequest, e.message().c_str()); response.error = e.code().value; }
            catch (...) { response = Result(Code::InvalidRequest, L"Invalid request fields or field types."); }
            --m_active;
            try { co_await args.Request().SendResponseAsync(Values(response, m_provider)); } catch (...) {}
            deferral.Complete();
        }
    };
    struct Factory : implements<Factory, IActivationFactory>
    {
        IInspectable ActivateInstance() const { return make<Provider>(); }
    };
}
extern "C" HRESULT __stdcall DllGetActivationFactory(HSTRING name, void** factory) noexcept
{
    try
    {
        *factory = nullptr;
        if (std::wstring_view(WindowsGetStringRawBuffer(name, nullptr)) != L"LoopbackManager.AppService.Provider") return CLASS_E_CLASSNOTAVAILABLE;
        *factory = detach_abi(make<Factory>()); return S_OK;
    }
    catch (...) { return to_hresult(); }
}
extern "C" HRESULT __stdcall DllCanUnloadNow() noexcept { return get_module_lock() ? S_FALSE : S_OK; }
