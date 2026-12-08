#include "AppServiceBroker.h"
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Management.Deployment.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <bcrypt.h>
#include <system_error>
#include <winrt/Windows.Storage.h>
#include <filesystem>
#include <fstream>

namespace loopback
{
using namespace ipc;

bool AllowExternalRequests()
{
    DWORD value{}, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\LoopbackManager", L"AllowExternalRequests",
        RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS || value != 0;
}

void SetAllowExternalRequests(bool allowed)
{
    DWORD value = allowed ? 1 : 0;
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\LoopbackManager", L"AllowExternalRequests", REG_DWORD, &value, sizeof(value));
}
namespace
{
void Trace(std::wstring const& message) noexcept
{
    try
    {
        static std::mutex mutex;
        std::lock_guard lock(mutex);
        auto folder = std::filesystem::path(std::wstring(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path())) / L"Diagnostics";
        std::filesystem::create_directories(folder);
        auto path = folder / L"appservice-broker.txt";
        auto mode = std::ios::app;
        if (std::filesystem::exists(path) && std::filesystem::file_size(path) > 65536) mode = std::ios::trunc;
        std::ofstream file(path, mode);
        file << GetTickCount64() << ": " << winrt::to_string(winrt::hstring(message)) << '\n';
    }
    catch (...) {}
}
}
AppServiceBroker::AppServiceBroker(Approval approval) : m_approval(std::move(approval))
{
    m_family = winrt::Windows::ApplicationModel::Package::Current().Id().FamilyName();
    m_pipe = PipeName(m_family);
    m_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stop) winrt::throw_last_error();
    m_thread = std::thread([this] { try { Listen(); } catch (...) { OutputDebugStringW(L"AppContainer Loopback Tool App Service listener stopped.\n"); } });
}
AppServiceBroker::~AppServiceBroker()
{
    SetEvent(m_stop);
    if (m_thread.joinable()) m_thread.join();
    CloseHandle(m_stop);
}
bool AppServiceBroker::Transfer(HANDLE pipe, void* bytes, DWORD count, bool write, DWORD timeout)
{
    OVERLAPPED io{}; io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!io.hEvent) return false;
    DWORD done{};
    BOOL ok = write ? WriteFile(pipe, bytes, count, &done, &io) : ReadFile(pipe, bytes, count, &done, &io);
    if (!ok && GetLastError() == ERROR_IO_PENDING)
    {
        HANDLE events[]{m_stop, io.hEvent};
        if (WaitForMultipleObjects(2, events, FALSE, timeout) != WAIT_OBJECT_0 + 1)
        { CancelIoEx(pipe, &io); GetOverlappedResult(pipe, &io, &done, TRUE); ok = FALSE; }
        else ok = GetOverlappedResult(pipe, &io, &done, FALSE);
    }
    CloseHandle(io.hEvent);
    return ok && done == count;
}
bool AppServiceBroker::TrustedClient(HANDLE pipe)
{
    ULONG id{};
    if (!GetNamedPipeClientProcessId(pipe, &id)) { Trace(L"Client PID query failed"); return false; }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!process) { Trace(L"Client process query failed: " + std::to_wstring(GetLastError())); return false; }
    wchar_t family[256]{}; UINT32 size = ARRAYSIZE(family);
    auto result = GetPackageFamilyName(process, &size, family);
    CloseHandle(process);
    auto trusted = result == ERROR_SUCCESS && Same(m_family, family);
    Trace(trusted ? L"Authenticated provider" : L"Provider identity rejected: " + std::to_wstring(result));
    return trusted;
}
void AppServiceBroker::Listen()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    auto packageSid = Service::ResolveIdentity(m_family).sid;
    auto acl = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;" + UserSid() +
        L")(A;;GRGW;;;" + packageSid + L")S:(ML;;NW;;;LW)";
    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) { Trace(L"Pipe descriptor failed"); return; }
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    while (WaitForSingleObject(m_stop, 0) != WAIT_OBJECT_0)
    {
        HANDLE pipe = CreateNamedPipeW(m_pipe.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
            sizeof(Response), sizeof(Request), 5000, &security);
        if (pipe == INVALID_HANDLE_VALUE) { Trace(L"Pipe creation failed: " + std::to_wstring(GetLastError())); break; }
        Trace(L"Listening");
        OVERLAPPED connect{}; connect.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool connected = connect.hEvent && ConnectNamedPipe(pipe, &connect);
        if (!connected && connect.hEvent)
        {
            auto error = GetLastError();
            if (error == ERROR_PIPE_CONNECTED) connected = true;
            else if (error == ERROR_IO_PENDING)
            {
                HANDLE events[]{m_stop, connect.hEvent};
                if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
                { DWORD done{}; connected = GetOverlappedResult(pipe, &connect, &done, FALSE) != FALSE; }
                else { DWORD done{}; CancelIoEx(pipe, &connect); GetOverlappedResult(pipe, &connect, &done, TRUE); }
            }
        }
        if (connect.hEvent) CloseHandle(connect.hEvent);
        if (connected && TrustedClient(pipe))
        {
            Request request;
            if (Transfer(pipe, &request, sizeof(request), false))
            {
                Trace(L"Request: " + std::to_wstring(static_cast<uint32_t>(request.operation)));
                Response response;
                try { response = Handle(request); }
                catch (std::invalid_argument const& e) { response = Result(Code::InvalidRequest, winrt::to_hstring(e.what()).c_str()); }
                catch (std::system_error const& e) { response = Result(Code::BackendError, winrt::to_hstring(e.what()).c_str()); response.error = e.code().value(); }
                catch (winrt::hresult_error const& e) { response = Result(Code::BackendError, e.message().c_str()); response.error = e.code().value; }
                catch (...) { response = Result(Code::InvalidRequest, L"Invalid app service request."); }
                Trace(L"Response: " + std::to_wstring(static_cast<uint32_t>(response.code)));
                if (Transfer(pipe, &response, sizeof(response), true))
                { BYTE ack{}; Transfer(pipe, &ack, 1, false, 1000); }
            }
        }
        DisconnectNamedPipe(pipe); CloseHandle(pipe);
    }
    LocalFree(descriptor);
}
std::wstring AppServiceBroker::ResolvePackage(std::wstring const& name)
{
    Trace(L"Package lookup started");
    if (name.empty() || name.size() >= 256 || name.find_first_of(L"\\/\r\n\t ") != std::wstring::npos)
        throw std::invalid_argument("An installed package name or family name is required");
    winrt::Windows::Management::Deployment::PackageManager manager;
    std::wstring found;
    for (auto const& package : manager.FindPackagesForUser(L""))
    {
        try
        {
        if (package.IsFramework() || package.IsResourcePackage()) continue;
        auto id = package.Id();
        std::wstring family(id.FamilyName());
        if (Same(name, family) || Same(name, std::wstring(id.Name())))
        {
            if (!found.empty() && !Same(found, family)) throw std::invalid_argument("Ambiguous package name; use its package family name");
            found = std::move(family);
        }
        }
        catch (winrt::hresult_error const&) { /* An incomplete package must not hide other installed targets. */ }
    }
    Trace(L"Package lookup completed");
    return found;
}
Response AppServiceBroker::Status(std::wstring const& name)
{
    auto family = ResolvePackage(name);
    if (family.empty()) return Result(Code::TargetNotFound, L"The package is not installed for this Windows user.");
    Service service;
    auto identity = service.ResolveIdentity(family);
    std::vector<std::wstring> warnings;
    Trace(L"Policy inventory started");
    auto entries = service.Enumerate(&warnings);
    Trace(L"Policy inventory completed");
    auto response = Result(Code::Ok);
    Put(response.family, family); Put(response.sid, identity.sid);
    auto app = std::find_if(entries.begin(), entries.end(), [&](auto const& entry) { return entry.sid == identity.sid; });
    if (app == entries.end()) return Result(Code::BackendError, L"Package policy inventory is unavailable.");
    response.flags = (app->outboundKnown ? OutboundKnown : 0) | (app->inboundKnown ? InboundKnown : 0) |
        (app->outbound ? OutboundEnabled : 0) | ((app->inboundLayers & 1) ? InboundV4 : 0) | ((app->inboundLayers & 2) ? InboundV6 : 0);
    if (!warnings.empty()) Put(response.message, warnings.front().substr(0, 511));
    return response;
}
Response AppServiceBroker::Handle(Request const& request)
{
    if (request.magic != Magic || request.version != 1 || Text(request.caller).empty())
        return Result(Code::InvalidRequest, L"Invalid protocol version or caller identity.");
    if (request.operation == Operation::GetRequestStatus)
    {
        std::lock_guard lock(m_mutex);
        auto found = m_pending.find(request.requestId);
        if (found == m_pending.end() || !Same(Text(found->second.request.caller), Text(request.caller)))
            return Result(Code::AccessDenied, L"Unknown request or caller mismatch.");
        if (!found->second.applying && GetTickCount64() - found->second.created > 300000)
            found->second.response = Result(Code::Expired, L"The approval request expired.");
        return found->second.response;
    }
    if (request.operation != Operation::GetStatus && request.operation != Operation::AddExemption)
        return Result(Code::InvalidRequest, L"Unsupported operation.");
    auto response = Status(Text(request.package));
    if (request.operation == Operation::GetStatus || response.code != Code::Ok) return response;
    if (!request.directions || (request.directions & ~(Outbound | Inbound)))
        return Result(Code::InvalidRequest, L"Select inbound, outbound, or both.");
    if ((!(request.directions & Outbound) || (response.flags & OutboundEnabled)) &&
        (!(request.directions & Inbound) || (response.flags & (InboundV4 | InboundV6)) == (InboundV4 | InboundV6))) return response;
    if (!AllowExternalRequests())
        return Result(Code::Denied, L"Requests from other apps are turned off in AppContainer Loopback Tool settings.");
    uint64_t id{};
    {
        std::lock_guard lock(m_mutex);
        for (auto it = m_pending.begin(); it != m_pending.end();)
            if (!it->second.applying && GetTickCount64() - it->second.created > 300000) it = m_pending.erase(it); else ++it;
        for (auto const& [key, value] : m_pending)
            if (value.response.code == Code::PendingApproval && Same(Text(value.request.caller), Text(request.caller)) &&
                Same(Text(value.response.family), Text(response.family)) && value.request.directions == request.directions) return value.response;
        if (m_pending.size() >= 64) return Result(Code::Busy, L"Too many outstanding approval requests.");
        do { winrt::check_hresult(HRESULT_FROM_NT(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&id), sizeof(id), BCRYPT_USE_SYSTEM_PREFERRED_RNG))); }
        while (!id || m_pending.contains(id));
        response.code = Code::PendingApproval; response.requestId = id;
        Put(response.message, L"Approve this request in AppContainer Loopback Tool, then poll GetRequestStatus.");
        m_pending.emplace(id, Pending{request, response, GetTickCount64(), false});
    }
    m_approval(id, Text(request.caller), Text(response.family), request.directions);
    return response;
}
void AppServiceBroker::Complete(uint64_t id, bool approved)
{
    Pending pending;
    {
        std::lock_guard lock(m_mutex);
        auto found = m_pending.find(id);
        if (found == m_pending.end() || found->second.response.code != Code::PendingApproval || found->second.applying) return;
        if (GetTickCount64() - found->second.created > 300000) { found->second.response = Result(Code::Expired); return; }
        if (!approved) { found->second.response.code = Code::Denied; Put(found->second.response.message, L"The request was not approved."); return; }
        found->second.applying = true; pending = found->second;
    }
    auto result = pending.response;
    try
    {
        Service service;
        auto family = ResolvePackage(Text(result.family));
        if (family.empty()) result = Result(Code::TargetNotFound);
        else
        {
            auto sid = service.ResolveIdentity(family).sid;
            if (pending.request.directions & Inbound) service.SetInbound(sid, true);
            if (pending.request.directions & Outbound) service.SetOutbound(sid, true);
            result = Status(family);
            auto expected = ((pending.request.directions & Outbound) ? OutboundKnown | OutboundEnabled : 0) |
                ((pending.request.directions & Inbound) ? InboundKnown | InboundV4 | InboundV6 : 0);
            if (result.code == Code::Ok && (result.flags & expected) != expected)
                result = Result(Code::BackendError, L"Policy write could not be verified; retrieve status before retrying.");
        }
    }
    catch (std::system_error const& e) { result = Result(Code::BackendError, winrt::to_hstring(e.what()).c_str()); result.error = e.code().value(); }
    catch (winrt::hresult_error const& e) { result = Result(Code::BackendError, e.message().c_str()); result.error = e.code().value; }
    catch (...) { result = Result(Code::BackendError, L"Policy update failed; retrieve status before retrying."); }
    result.requestId = id;
    std::lock_guard lock(m_mutex); m_pending.at(id).response = result; m_pending.at(id).applying = false;
}
}
