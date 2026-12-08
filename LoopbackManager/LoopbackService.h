#pragma once
#include <Windows.h>
#include <string>
#include <vector>
#include <map>

namespace loopback
{
    struct AppEntry
    {
        std::wstring sid;
        std::wstring name;
        std::wstring containerName;
        std::wstring description;
        bool outbound{};
        unsigned inboundLayers{}; // bit 0: IPv4, bit 1: IPv6, owned by this application
        bool outboundKnown{true};
        bool inboundKnown{true};
    };

    class Service
    {
    public:
        std::vector<AppEntry> Enumerate(std::vector<std::wstring>* warnings = nullptr) const;
        static AppEntry ResolveIdentity(std::wstring const& packageFamilyOrSid);
        void SetOutbound(std::wstring const& sid, bool enabled) const;
        void SetInbound(std::wstring const& sid, bool enabled) const;
        static bool IsAdministrator();
    };
}
