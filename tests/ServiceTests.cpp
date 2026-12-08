#include "../LoopbackManager/LoopbackService.h"
#include <sddl.h>
#include <userenv.h>
#include <rpc.h>
#include <iostream>
#include <set>
#include <stdexcept>
#include <algorithm>
#include <cstdio>
#include <io.h>

namespace
{
    void Require(bool value, char const* message) { if (!value) throw std::runtime_error(message); }
    std::set<std::wstring> Outbound(std::vector<loopback::AppEntry> const& apps)
    {
        std::set<std::wstring> result;
        for (auto const& a : apps) if (a.outbound) result.insert(a.sid);
        return result;
    }
    loopback::AppEntry Find(std::vector<loopback::AppEntry> const& apps, std::wstring const& sid)
    {
        for (auto const& app : apps) if (app.sid == sid) return app;
        throw std::runtime_error("Test AppContainer was not enumerated");
    }

    struct TestProfile
    {
        std::wstring name, sid;
        PSID value{};
        TestProfile()
        {
            UUID id{};
            Require(UuidCreate(&id) == RPC_S_OK, "UUID creation failed");
            wchar_t guid[40]{};
            StringFromGUID2(id, guid, ARRAYSIZE(guid));
            name = L"LoopbackManager.Test." + std::wstring(guid);
            auto hr = CreateAppContainerProfile(name.c_str(), L"AppContainer Loopback Tool test", L"Temporary integration test profile", nullptr, 0, &value);
            Require(SUCCEEDED(hr), "CreateAppContainerProfile failed");
            PWSTR text{};
            Require(ConvertSidToStringSidW(value, &text) != FALSE, "SID formatting failed");
            sid = text;
            LocalFree(text);
        }
        ~TestProfile()
        {
            if (!sid.empty())
            {
                try { loopback::Service{}.SetOutbound(sid, false); } catch (...) { std::cerr << "WARNING: outbound cleanup failed\n"; }
                try { loopback::Service{}.SetInbound(sid, false); } catch (...) { std::cerr << "WARNING: inbound cleanup failed\n"; }
            }
            if (value) FreeSid(value);
            if (!name.empty()) DeleteAppContainerProfile(name.c_str());
        }
    };
}

int wmain(int argc, wchar_t** argv)
{
    for (int i = 1; i + 1 < argc; ++i)
    {
        if (std::wstring(argv[i]) == L"--report")
        {
            FILE* stream{};
            if (_wfreopen_s(&stream, argv[i + 1], L"w", stdout) != 0) return 2;
            _dup2(_fileno(stdout), _fileno(stderr));
            std::cout << std::unitbuf;
            break;
        }
    }
    try
    {
        loopback::Service service;
        for (auto sid : {L"", L"not-a-sid", L"S-1-5-18", L"S-1-15-3-1", L"S-1-15-2-1", L"S-1-15-2-2", L"S-1-15-2-42"})
        {
            for (bool inbound : {false, true})
            {
                bool rejected{};
                try { if (inbound) service.SetInbound(sid, true); else service.SetOutbound(sid, true); }
                catch (std::system_error const&) { rejected = true; }
                Require(rejected, "Non-AppContainer SID was accepted");
            }
        }
        std::cout << "PASS: invalid and non-package SIDs rejected before policy mutation\n";
        auto energy = service.ResolveIdentity(L"6615IvanDimitrov89.EnergyPlayer_1gdjqnh0agk8c");
        Require(energy.sid == L"S-1-15-2-2729556698-1671046421-2237243268-804281331-2714327935-890666204-4174534942", "Energy Player root SID mismatch");
        auto office = service.ResolveIdentity(L"Microsoft.MicrosoftOfficeHub_8wekyb3d8bbwe");
        Require(office.sid == L"S-1-15-2-930279079-3258969966-1203931420-3379063298-1496040207-3203565093-3038441310", "Office Hub root SID mismatch");
        Require(service.ResolveIdentity(L"microsoft.microsoftofficehub_8WEKYB3D8BBWE").sid == office.sid, "Package family matching is not case insensitive");
        unsigned rootComparisons{};
        std::vector<std::wstring> queryWarnings;
        auto inventory = service.Enumerate(&queryWarnings);
        for (auto const& entry : inventory)
        {
            if (entry.containerName.find(L'_') == std::wstring::npos) continue;
            PSID expected{};
            if (FAILED(DeriveAppContainerSidFromAppContainerName(entry.containerName.c_str(), &expected)) || !expected) continue;
            if (*GetSidSubAuthorityCount(expected) == SECURITY_APP_PACKAGE_RID_COUNT)
            {
                PWSTR text{};
                Require(ConvertSidToStringSidW(expected, &text) != FALSE, "Reference SID formatting failed");
                auto matches = service.ResolveIdentity(entry.containerName).sid == text;
                LocalFree(text);
                FreeSid(expected);
                Require(matches, "Root SID differs from Windows' unpackaged derivation");
                ++rootComparisons;
            }
            else FreeSid(expected);
        }
        std::cout << "PASS: root SID matches Windows for " << rootComparisons << " installed/container identities\n";
        Require(energy.sid.starts_with(L"S-1-15-2-"), "Package-family SID derivation failed");
        Require(service.ResolveIdentity(energy.sid).sid == energy.sid, "SID identity round trip failed");
        std::cout << "PASS: Energy Player package family resolves to an exact AppContainer SID\n";
        if (argc > 1 && std::wstring(argv[1]) == L"--validation-only") return 0;
        if (argc > 1 && std::wstring(argv[1]) == L"--inventory")
        {
            std::vector<std::wstring> warnings;
            auto apps = service.Enumerate(&warnings);
            for (auto const& warning : warnings) std::wcout << L"WARNING: " << warning << L'\n';
            auto found = Find(apps, energy.sid);
            for (auto const& app : apps)
                std::wcout << L"APP: " << app.name << L" | " << app.containerName << L" | " << app.sid << L'\n';
            std::wcout << L"PASS: Energy Player discovered: " << found.name << L" | " << found.containerName << L" | " << found.sid << L'\n';
            std::cout << "PASS: inventory contains " << apps.size() << " apps even if status queries fail\n";
            return 0;
        }
        auto initial = service.Enumerate();
        std::set<std::wstring> sids;
        for (auto const& app : initial)
        {
            Require(!app.sid.empty() && !app.name.empty(), "Missing app identity");
            Require(sids.insert(app.sid).second, "Duplicate app SID");
        }
        std::cout << "PASS: enumerated " << initial.size() << " unique app containers\n";
        if (argc <= 1 || std::wstring(argv[1]) != L"--integration")
        {
            std::cout << "Policy was not changed. Use --integration as administrator for reversible policy tests.\n";
            return 0;
        }
        Require(service.IsAdministrator(), "Integration tests require administrator elevation");
        TestProfile profile;
        auto expected = Outbound(service.Enumerate());
        expected.insert(profile.sid);
        service.SetOutbound(profile.sid, true);
        Require(Outbound(service.Enumerate()) == expected, "Outbound add changed unrelated exemptions");
        service.SetOutbound(profile.sid, true);
        Require(Outbound(service.Enumerate()) == expected, "Repeated outbound enable is not idempotent");
        service.SetInbound(profile.sid, true);
        auto current = Find(service.Enumerate(), profile.sid);
        Require(current.inboundLayers == 3 && current.outbound, "Both directions were not enabled independently");
        service.SetInbound(profile.sid, true);
        Require(Find(service.Enumerate(), profile.sid).inboundLayers == 3, "Repeated inbound enable failed");
        service.SetOutbound(profile.sid, false);
        expected.erase(profile.sid);
        Require(Outbound(service.Enumerate()) == expected, "Outbound remove changed unrelated exemptions");
        Require(Find(service.Enumerate(), profile.sid).inboundLayers == 3, "Outbound remove affected inbound");
        service.SetInbound(profile.sid, false);
        auto end = Find(service.Enumerate(), profile.sid);
        Require(end.inboundLayers == 0 && !end.outbound, "Exemptions were not removed");
        service.SetInbound(profile.sid, false);
        std::cout << "PASS: independent enable/disable, IPv4+IPv6 filters, idempotence, persistence across API sessions, unrelated outbound preservation\n";
        for (int i = 1; i < argc; ++i)
        {
            if (std::wstring(argv[i]) != L"--energy") continue;
            auto before = service.Enumerate();
            auto player = Find(before, energy.sid); // Must be installed/discovered, not a fabricated entry.
            service.SetInbound(player.sid, true);
            auto after = service.Enumerate();
            Require(Find(after, player.sid).inboundLayers == 3, "Energy Player inbound IPv4+IPv6 enable failed");
            Require(Outbound(before) == Outbound(after), "Energy Player inbound change affected outbound policy");
            std::cout << "PASS: Energy Player inbound IPv4+IPv6 exemption enabled and read back; outbound policy unchanged\n";
        }
        for (int i = 1; i + 1 < argc; ++i)
        {
            if (std::wstring(argv[i]) != L"--ui") continue;
            std::wstring command = L"\"" + std::wstring(argv[i + 1]) + L"\" --smoke-test";
            STARTUPINFOW startup{sizeof(startup)};
            PROCESS_INFORMATION process{};
            Require(CreateProcessW(argv[i + 1], command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != FALSE,
                "Could not start WinUI smoke test");
            CloseHandle(process.hThread);
            auto wait = WaitForSingleObject(process.hProcess, 30000);
            DWORD code{};
            GetExitCodeProcess(process.hProcess, &code);
            CloseHandle(process.hProcess);
            Require(wait == WAIT_OBJECT_0 && code == 0, "WinUI smoke test failed; inspect ui-smoke.txt in the application directory");
            std::cout << "PASS: actual WinUI window loaded the app list and Energy Player inbound status without errors\n";
        }
        std::cout << "Temporary profile and exemptions will be removed.\n";
        return 0;
    }
    catch (std::exception const& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
