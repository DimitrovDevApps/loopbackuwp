#include "LoopbackService.h"
#include <netfw.h>
#include <fwpmu.h>
#include <sddl.h>
#include <shlwapi.h>
#include <algorithm>
#include <memory>
#include <system_error>
#include <limits>
#include <sstream>
#include <iomanip>
#include <userenv.h>
#include <bcrypt.h>
#include <array>
#include <roapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Management.Deployment.h>

namespace
{
    // Explicit ownership tags avoid a service-bound provider: providerless persistent
    // filters remain active after BFE restarts without installing a Windows service.
    constexpr char OwnershipData[] = "LoopbackManager/4f7a439d-bb2c-47f1-a518-9b22a4c83e16/v1";

    void Check(DWORD error, char const* operation)
    {
        if (error != ERROR_SUCCESS)
        {
            std::ostringstream context;
            context << operation << " (0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << error << ')';
            throw std::system_error(static_cast<int>(error), std::system_category(), context.str());
        }
    }

    struct Apartment
    {
        HRESULT result{RoInitialize(RO_INIT_MULTITHREADED)};
        Apartment() { if (FAILED(result) && result != RPC_E_CHANGED_MODE) winrt::throw_hresult(result); }
        ~Apartment() { if (SUCCEEDED(result)) RoUninitialize(); }
    };

    std::wstring FailureDescription()
    {
        try { throw; }
        catch (winrt::hresult_error const& error) { return std::wstring(error.message()); }
        catch (std::exception const& error) { return std::wstring(winrt::to_hstring(error.what())); }
    }

    struct IsolationApi
    {
        HMODULE module{};
        decltype(&NetworkIsolationEnumAppContainers) enumerate{};
        decltype(&NetworkIsolationFreeAppContainers) freeContainers{};
        decltype(&NetworkIsolationGetAppContainerConfig) get{};
        decltype(&NetworkIsolationSetAppContainerConfig) set{};
        IsolationApi()
        {
            module = LoadLibraryExW(L"FirewallAPI.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!module) Check(GetLastError(), "Load Windows network isolation API");
            enumerate = reinterpret_cast<decltype(enumerate)>(GetProcAddress(module, "NetworkIsolationEnumAppContainers"));
            freeContainers = reinterpret_cast<decltype(freeContainers)>(GetProcAddress(module, "NetworkIsolationFreeAppContainers"));
            get = reinterpret_cast<decltype(get)>(GetProcAddress(module, "NetworkIsolationGetAppContainerConfig"));
            set = reinterpret_cast<decltype(set)>(GetProcAddress(module, "NetworkIsolationSetAppContainerConfig"));
            if (!enumerate || !freeContainers || !get || !set)
            {
                FreeLibrary(module);
                module = nullptr;
                Check(ERROR_PROC_NOT_FOUND, "Windows network isolation API unavailable");
            }
        }
        ~IsolationApi() { if (module) FreeLibrary(module); }
    };
    IsolationApi& Isolation() { static IsolationApi api; return api; }

    struct LocalDeleter { void operator()(void* value) const noexcept { if (value) LocalFree(value); } };
    using LocalMemory = std::unique_ptr<void, LocalDeleter>;

    LocalMemory ParseSid(std::wstring const& text)
    {
        PSID sid{};
        if (!ConvertStringSidToSidW(text.c_str(), &sid)) Check(GetLastError(), "Parse application SID");
        LocalMemory owner{sid};
        SID_IDENTIFIER_AUTHORITY appAuthority = SECURITY_APP_PACKAGE_AUTHORITY;
        if (!IsValidSid(sid) || memcmp(GetSidIdentifierAuthority(sid), &appAuthority, sizeof(appAuthority)) != 0 ||
            (*GetSidSubAuthorityCount(sid) != SECURITY_APP_PACKAGE_RID_COUNT &&
             *GetSidSubAuthorityCount(sid) != SECURITY_CHILD_PACKAGE_RID_COUNT) ||
            *GetSidSubAuthority(sid, 0) != SECURITY_APP_PACKAGE_BASE_RID)
            Check(ERROR_INVALID_SID, "An AppContainer package SID (S-1-15-2-...) is required");
        return owner;
    }

    std::wstring SidText(PSID sid)
    {
        PWSTR text{};
        if (!ConvertSidToStringSidW(sid, &text)) Check(GetLastError(), "Format application SID");
        LocalMemory owner{text};
        return text;
    }

    std::wstring RootPackageSid(std::wstring const& family)
    {
        // DeriveAppContainerSidFromAppContainerName is caller-context dependent:
        // inside an MSIX process it can return a child SID under our own package.
        // Root package SIDs use the first seven DWORDs of SHA-256(lowercase UTF-16 PFN).
        auto length = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, family.data(),
            static_cast<int>(family.size()), nullptr, 0, nullptr, nullptr, 0);
        if (!length) Check(GetLastError(), "Normalize package family");
        std::wstring normalized(static_cast<size_t>(length), L'\0');
        if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, family.data(),
            static_cast<int>(family.size()), normalized.data(), length, nullptr, nullptr, 0))
            Check(GetLastError(), "Normalize package family");
        std::array<UCHAR, 32> digest{};
        Check(static_cast<DWORD>(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            reinterpret_cast<PUCHAR>(normalized.data()), static_cast<ULONG>(normalized.size() * sizeof(wchar_t)),
            digest.data(), static_cast<ULONG>(digest.size()))), "Hash root package identity");
        alignas(DWORD) std::array<BYTE, SECURITY_MAX_SID_SIZE> storage{};
        PSID sid = storage.data();
        SID_IDENTIFIER_AUTHORITY authority = SECURITY_APP_PACKAGE_AUTHORITY;
        if (!InitializeSid(sid, &authority, SECURITY_APP_PACKAGE_RID_COUNT)) Check(GetLastError(), "Initialize package SID");
        *GetSidSubAuthority(sid, 0) = SECURITY_APP_PACKAGE_BASE_RID;
        for (DWORD i = 1; i < SECURITY_APP_PACKAGE_RID_COUNT; ++i)
            memcpy(GetSidSubAuthority(sid, i), digest.data() + (i - 1) * sizeof(DWORD), sizeof(DWORD));
        return SidText(sid);
    }

    struct Containers
    {
        DWORD count{};
        PINET_FIREWALL_APP_CONTAINER data{};
        ~Containers() { if (data) Isolation().freeContainers(data); }
    };

    struct OutboundConfig
    {
        DWORD count{};
        PSID_AND_ATTRIBUTES data{};
        OutboundConfig() { Check(Isolation().get(&count, &data), "Read outbound exemptions"); }
        ~OutboundConfig()
        {
            for (DWORD i = 0; i < count; ++i) HeapFree(GetProcessHeap(), 0, data[i].Sid);
            if (data) HeapFree(GetProcessHeap(), 0, data);
        }
    };

    struct Engine
    {
        HANDLE handle{};
        Engine() { Check(FwpmEngineOpen0(nullptr, RPC_C_AUTHN_WINNT, nullptr, nullptr, &handle), "Open Windows Filtering Platform (administrator required)"); }
        ~Engine() { if (handle) FwpmEngineClose0(handle); }
    };

    struct Transaction
    {
        HANDLE engine;
        bool committed{};
        explicit Transaction(HANDLE value) : engine(value) { Check(FwpmTransactionBegin0(engine, 0), "Begin filter transaction"); }
        void Commit() { Check(FwpmTransactionCommit0(engine), "Commit filter transaction"); committed = true; }
        ~Transaction() { if (!committed) FwpmTransactionAbort0(engine); }
    };

    struct FilterInfo { UINT64 id; std::wstring sid; unsigned layer; };

    std::vector<FilterInfo> OwnedFilters(HANDLE engine)
    {
        std::vector<FilterInfo> result;
        // A non-null enum template must name a real layer: GUID_NULL fails with
        // FWP_E_LAYER_NOT_FOUND. Query only the two receive/accept layers we manage.
        for (GUID const& layerKey : {FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4, FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V6})
        {
        FWPM_FILTER_ENUM_TEMPLATE0 query{};
        query.layerKey = layerKey;
        query.enumType = FWP_FILTER_ENUM_FULLY_CONTAINED;
        query.actionMask = 0xffffffff;
        HANDLE enumerator{};
        Check(FwpmFilterCreateEnumHandle0(engine, &query, &enumerator), "Enumerate inbound exemptions");
        struct EnumGuard { HANDLE engine; HANDLE value; ~EnumGuard() { FwpmFilterDestroyEnumHandle0(engine, value); } } guard{engine, enumerator};
        for (;;)
        {
            FWPM_FILTER0** filters{};
            UINT32 count{};
            Check(FwpmFilterEnum0(engine, enumerator, 128, &filters, &count), "Read inbound filters");
            struct PageGuard { FWPM_FILTER0** data; ~PageGuard() { if (data) FwpmFreeMemory0(reinterpret_cast<void**>(&data)); } } page{filters};
            for (UINT32 i = 0; i < count; ++i)
            {
                auto const& f = *filters[i];
                if (f.providerKey ||
                    f.providerData.size != sizeof(OwnershipData) || !f.providerData.data ||
                    memcmp(f.providerData.data, OwnershipData, sizeof(OwnershipData)) != 0) continue;
                unsigned layer = f.layerKey == FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4 ? 1u :
                    f.layerKey == FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V6 ? 2u : 0u;
                if (!layer) continue;
                for (UINT32 j = 0; j < f.numFilterConditions; ++j)
                {
                    auto const& c = f.filterCondition[j];
                    if (c.fieldKey == FWPM_CONDITION_ALE_PACKAGE_ID && c.conditionValue.type == FWP_SID)
                        result.push_back({f.filterId, SidText(c.conditionValue.sid), layer});
                }
            }
            if (count < 128) break;
        }
        }
        return result;
    }

    std::wstring Resolve(PCWSTR value)
    {
        if (!value) return {};
        if (*value == L'@')
        {
            wchar_t resolved[2048]{};
            if (SUCCEEDED(SHLoadIndirectString(value, resolved, ARRAYSIZE(resolved), nullptr)) && *resolved != L'@' &&
                std::wstring_view(resolved).find(L"ms-resource:") != 0) return resolved;
            // An unresolvable resource reference is not a display name; the caller falls back
            // to the container name.
            return {};
        }
        if (std::wstring_view(value).find(L"ms-resource:") == 0) return {};
        return value;
    }

    void AddInbound(HANDLE engine, PSID sid, GUID const& layer)
    {
        FWPM_FILTER_CONDITION0 conditions[2]{};
        conditions[0].fieldKey = FWPM_CONDITION_ALE_PACKAGE_ID;
        conditions[0].matchType = FWP_MATCH_EQUAL;
        conditions[0].conditionValue.type = FWP_SID;
        conditions[0].conditionValue.sid = static_cast<SID*>(sid);
        conditions[1].fieldKey = FWPM_CONDITION_FLAGS;
        conditions[1].matchType = FWP_MATCH_FLAGS_ALL_SET;
        conditions[1].conditionValue.type = FWP_UINT32;
        conditions[1].conditionValue.uint32 = FWP_CONDITION_FLAG_IS_LOOPBACK;

        UINT64 weight = (std::numeric_limits<UINT64>::max)();
        FWPM_FILTER0 filter{};
        auto uuidResult = UuidCreate(&filter.filterKey);
        if (uuidResult != RPC_S_OK && uuidResult != RPC_S_UUID_LOCAL_ONLY) Check(uuidResult, "Create filter identifier");
        filter.displayData.name = const_cast<PWSTR>(L"AppContainer Loopback Tool: inbound localhost access");
        filter.displayData.description = const_cast<PWSTR>(L"Package-scoped loopback exemption. Managed by AppContainer Loopback Tool.");
        filter.flags = FWPM_FILTER_FLAG_PERSISTENT;
        // ALE authorization layers reject nonzero rawContext for permit filters
        // (FWP_E_CONTEXT_INCOMPATIBLE_WITH_LAYER). Keep ownership in providerData.
        filter.providerData.size = sizeof(OwnershipData);
        filter.providerData.data = reinterpret_cast<UINT8*>(const_cast<char*>(OwnershipData));
        filter.layerKey = layer;
        // The exemption must participate in AppContainer isolation arbitration.
        // A permit in a separate custom sublayer cannot override isolation blocks.
        filter.subLayerKey = FWPM_SUBLAYER_MPSSVC_APP_ISOLATION;
        filter.weight.type = FWP_UINT64;
        filter.weight.uint64 = &weight;
        filter.numFilterConditions = ARRAYSIZE(conditions);
        filter.filterCondition = conditions;
        filter.action.type = FWP_ACTION_PERMIT;
        Check(FwpmFilterAdd0(engine, &filter, nullptr, nullptr), "Enable inbound loopback");
    }
}

namespace loopback
{
    bool Service::IsAdministrator()
    {
        SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
        PSID administrators{};
        if (!AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
            0, 0, 0, 0, 0, 0, &administrators)) return false;
        BOOL member{};
        CheckTokenMembership(nullptr, administrators, &member);
        FreeSid(administrators);
        return member != FALSE;
    }

    AppEntry Service::ResolveIdentity(std::wstring const& identity)
    {
        AppEntry app;
        if (identity.starts_with(L"S-") || identity.starts_with(L"s-"))
        {
            auto sid = ParseSid(identity);
            app.sid = SidText(sid.get());
            app.name = L"App container added by SID";
        }
        else
        {
            if (identity.empty() || identity.find(L'_') == std::wstring::npos ||
                identity.find_first_of(L" \\ /\t\r\n\"") != std::wstring::npos)
                Check(ERROR_INVALID_PARAMETER, "Enter a package family name or an AppContainer SID");
            app.sid = RootPackageSid(identity);
            app.containerName = identity;
            app.name = identity;
        }
        return app;
    }

    std::vector<AppEntry> Service::Enumerate(std::vector<std::wstring>* warnings) const
    {
        Apartment apartment;
        std::map<std::wstring, AppEntry> apps;
        // Package registration is independent of the firewall AppContainer cache.
        // This includes development/sideloaded packages such as Energy Player.
        try
        {
            winrt::Windows::Management::Deployment::PackageManager manager;
            for (auto const& package : manager.FindPackagesForUser(L""))
            {
                if (package.IsFramework() || package.IsResourcePackage()) continue;
                try
                {
                    auto app = ResolveIdentity(std::wstring(package.Id().FamilyName()));
                    try { app.name = Resolve(package.DisplayName().c_str()); } catch (...) {}
                    if (app.name.empty()) app.name = package.Id().Name();
                    apps[app.sid] = std::move(app);
                }
                catch (...) { /* A removed/incomplete package must not hide other apps. */ }
            }
        }
        catch (...) { if (warnings) warnings->push_back(L"Installed package discovery: " + FailureDescription()); }
        try
        {
        Containers containers;
        Check(Isolation().enumerate(0, &containers.count, &containers.data), "Enumerate app containers");
        for (DWORD i = 0; i < containers.count; ++i)
        {
            auto const& c = containers.data[i];
            auto sid = SidText(c.appContainerSid);
            auto& app = apps[sid];
            app.sid = sid;
            app.containerName = c.appContainerName ? c.appContainerName : L"";
            if (app.name.empty()) app.name = Resolve(c.displayName);
            if (app.name.empty()) app.name = app.containerName;
            app.description = Resolve(c.description);
        }
        }
        catch (...)
        {
            if (!warnings && apps.empty()) throw;
            if (warnings) warnings->push_back(L"AppContainer discovery: " + FailureDescription());
        }
        bool outboundKnown = true, inboundKnown = true;
        try
        {
        OutboundConfig outbound;
        for (DWORD i = 0; i < outbound.count; ++i)
        {
            auto sid = SidText(outbound.data[i].Sid);
            apps[sid].sid = sid;
            apps[sid].outbound = true;
        }
        }
        catch (...)
        {
            if (!warnings) throw;
            outboundKnown = false;
            warnings->push_back(L"Outbound status unavailable: " + FailureDescription());
        }
        try
        {
        Engine engine;
        for (auto const& filter : OwnedFilters(engine.handle))
        {
            apps[filter.sid].sid = filter.sid;
            apps[filter.sid].inboundLayers |= filter.layer;
        }
        }
        catch (...)
        {
            if (!warnings) throw;
            inboundKnown = false;
            warnings->push_back(L"Inbound status unavailable: " + FailureDescription());
        }
        std::vector<AppEntry> result;
        for (auto& [sid, app] : apps)
        {
            if (app.name.empty()) app.name = L"Unregistered app container";
            app.outboundKnown = outboundKnown;
            app.inboundKnown = inboundKnown;
            result.push_back(std::move(app));
        }
        std::sort(result.begin(), result.end(), [](auto const& a, auto const& b) {
            return CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE) == CSTR_LESS_THAN;
        });
        return result;
    }

    void Service::SetOutbound(std::wstring const& text, bool enabled) const
    {
        auto sid = ParseSid(text);
        // Always read immediately before writing; preserve every unrelated SID and its attributes.
        OutboundConfig current;
        std::vector<SID_AND_ATTRIBUTES> next;
        bool found{};
        for (DWORD i = 0; i < current.count; ++i)
        {
            if (EqualSid(current.data[i].Sid, sid.get()))
            {
                found = true;
                if (!enabled) continue;
            }
            next.push_back(current.data[i]);
        }
        if (enabled && !found) next.push_back({sid.get(), 0});
        if (found == enabled) return;
        Check(Isolation().set(static_cast<DWORD>(next.size()), next.empty() ? nullptr : next.data()), "Update outbound loopback exemption");
        OutboundConfig verify;
        bool actual{};
        for (DWORD i = 0; i < verify.count; ++i) actual |= EqualSid(verify.data[i].Sid, sid.get()) != FALSE;
        if (actual != enabled) Check(ERROR_RETRY, "Outbound policy changed concurrently; refresh and retry");
    }

    void Service::SetInbound(std::wstring const& text, bool enabled) const
    {
        auto sid = ParseSid(text);
        Engine engine;
        Transaction transaction{engine.handle};
        for (auto const& filter : OwnedFilters(engine.handle))
            if (filter.sid == text) Check(FwpmFilterDeleteById0(engine.handle, filter.id), "Remove previous inbound exemption");
        if (enabled)
        {
            AddInbound(engine.handle, sid.get(), FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4);
            AddInbound(engine.handle, sid.get(), FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V6);
        }
        transaction.Commit();
    }
}
