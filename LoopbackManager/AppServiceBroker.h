#pragma once
#include "../AppService/Protocol.h"
#include "LoopbackService.h"
#include <functional>
#include <mutex>
#include <map>
#include <thread>
#include <memory>

namespace loopback
{
// Settings > Allow other apps to request exemptions (HKCU\Software\LoopbackManager, on by default).
bool AllowExternalRequests();
void SetAllowExternalRequests(bool allowed);

class AppServiceBroker
{
public:
    using Approval = std::function<void(uint64_t, std::wstring, std::wstring, uint32_t)>;
    explicit AppServiceBroker(Approval approval);
    ~AppServiceBroker();
    void Complete(uint64_t id, bool approved);
    AppServiceBroker(AppServiceBroker const&) = delete;
    AppServiceBroker& operator=(AppServiceBroker const&) = delete;
private:
    struct Pending { ipc::Request request; ipc::Response response; ULONGLONG created; bool applying{}; };
    void Listen();
    ipc::Response Handle(ipc::Request const& request);
    ipc::Response Status(std::wstring const& name);
    std::wstring ResolvePackage(std::wstring const& name);
    bool Transfer(HANDLE pipe, void* bytes, DWORD count, bool write, DWORD timeout = 5000);
    bool TrustedClient(HANDLE pipe);
    Approval m_approval;
    std::wstring m_family, m_pipe;
    HANDLE m_stop{};
    std::thread m_thread;
    std::mutex m_mutex;
    std::map<uint64_t, Pending> m_pending;
};
}
