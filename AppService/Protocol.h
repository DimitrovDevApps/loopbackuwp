#pragma once
#include <Windows.h>
#include <appmodel.h>
#include <sddl.h>
#include <array>
#include <string>
#include <string_view>
#include <stdexcept>
#include <algorithm>
#include <vector>
#include <cstdint>

namespace loopback::ipc
{
inline constexpr wchar_t ServiceName[] = L"LoopbackManager.Exemptions";
inline constexpr uint32_t Magic = 0x50424C4D;
enum class Operation : uint32_t { GetStatus = 1, AddExemption = 2, GetRequestStatus = 3 };
enum class Code : uint32_t { Ok, PendingApproval, Denied, InvalidRequest, TargetNotFound,
    ManagerNotRunning, Busy, Expired, AccessDenied, BackendError };
enum : uint32_t { Outbound = 1, Inbound = 2, OutboundKnown = 1, InboundKnown = 2,
    OutboundEnabled = 4, InboundV4 = 8, InboundV6 = 16, ManagerRunning = 32 };
#pragma pack(push, 1)
struct Request
{
    uint32_t magic{Magic}, version{1};
    Operation operation{Operation::GetStatus};
    uint32_t directions{};
    uint64_t requestId{};
    std::array<wchar_t, 256> package{}, caller{};
};
struct Response
{
    uint32_t magic{Magic}, version{1};
    Code code{Code::BackendError};
    uint32_t error{}, flags{};
    uint64_t requestId{};
    std::array<wchar_t, 256> family{}, sid{};
    std::array<wchar_t, 512> message{};
};
#pragma pack(pop)
template<size_t N> void Put(std::array<wchar_t, N>& dest, std::wstring_view value)
{
    if (value.size() >= N) throw std::invalid_argument("App service field is too long");
    dest.fill(0); std::copy(value.begin(), value.end(), dest.begin());
}
template<size_t N> std::wstring Text(std::array<wchar_t, N> const& value)
{
    auto end = std::find(value.begin(), value.end(), L'\0');
    if (end == value.end()) throw std::invalid_argument("Unterminated app service field");
    return {value.begin(), end};
}
inline Response Result(Code code, std::wstring_view message = {})
{
    Response value; value.code = code; Put(value.message, message.substr(0, value.message.size() - 1)); return value;
}
// While the packaged AppContainer Loopback Tool runs it keeps this file in its LocalState open
// without sharing. The App Service cannot see the elevated process, but it can see the
// lock: held means the manager is running (or starting) even before its pipe is ready,
// so callers must not launch it again. Windows releases the lock if the process dies.
inline std::wstring ManagerLockPath(std::wstring_view localFolder)
{
    return std::wstring(localFolder) + L"\\manager.lock";
}
inline HANDLE AcquireManagerLock(std::wstring_view localFolder)
{
    return CreateFileW(ManagerLockPath(localFolder).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}
inline bool IsManagerLockHeld(std::wstring_view localFolder)
{
    CREATEFILE2_EXTENDED_PARAMETERS options{sizeof(options)};
    options.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
    HANDLE handle = CreateFile2(ManagerLockPath(localFolder).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING, &options);
    if (handle != INVALID_HANDLE_VALUE) { CloseHandle(handle); return false; }
    return GetLastError() == ERROR_SHARING_VIOLATION;
}
inline std::wstring UserSid()
{
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) throw std::runtime_error("Open user token failed");
    DWORD size{}; GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> bytes(size);
    auto ok = GetTokenInformation(token, TokenUser, bytes.data(), size, &size);
    CloseHandle(token);
    if (!ok) throw std::runtime_error("Read user token failed");
    PWSTR text{};
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid, &text))
        throw std::runtime_error("Format user SID failed");
    std::wstring sid(text); LocalFree(text); return sid;
}
inline std::wstring PipeName(std::wstring_view family)
{
    // LOCAL is rewritten into the AppContainer namespace by the UWP host, but
    // not by the elevated desktop server. Use one explicit desktop pipe name;
    // its ACL admits only this user and this provider's package SID.
    return L"\\\\.\\pipe\\LoopbackManager." + UserSid() + L"." + std::wstring(family);
}
inline bool Same(std::wstring_view a, std::wstring_view b)
{
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}
}
