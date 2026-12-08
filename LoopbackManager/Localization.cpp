#include <Windows.h>
#include "Localization.h"
#include "LocalizationData.h"
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace
{
    std::atomic<size_t> selected{};
    std::mutex preferenceMutex;
    std::wstring preference;
    constexpr wchar_t SettingsKey[] = L"Software\\LoopbackManager";

    std::wstring Normalize(std::wstring_view value)
    {
        std::wstring result(value);
        for (auto& c : result) c = c == L'_' ? L'-' : static_cast<wchar_t>(towlower(c));
        return result;
    }

    std::optional<size_t> FindLanguage(std::wstring_view tag)
    {
        auto normalized = Normalize(tag);
        for (size_t i = 0; i < i18n::data::languages.size(); ++i)
            if (Normalize(i18n::data::languages[i].tag) == normalized) return i;
        auto base = normalized.substr(0, normalized.find(L'-'));
        if (base.empty()) return {};
        if (base == L"pt") return normalized.starts_with(L"pt-br") ? 4 : 16;
        if (base == L"zh")
        {
            if (normalized == L"zh" || normalized.starts_with(L"zh-hans") || normalized == L"zh-sg") return 2;
            return {}; // Do not label Traditional Chinese as Simplified Chinese.
        }
        for (size_t i = 0; i < i18n::data::languages.size(); ++i)
            if (Normalize(i18n::data::languages[i].tag).starts_with(base + L"-")) return i;
        return {};
    }

    size_t DetectWindowsLanguage()
    {
        ULONG count{}, length{};
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &length) && length)
        {
            std::vector<wchar_t> buffer(length);
            if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(), &length))
                for (auto p = buffer.data(); *p; p += wcslen(p) + 1)
                    if (auto found = FindLanguage(p)) return *found;
        }
        wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
        if (GetUserDefaultLocaleName(locale, ARRAYSIZE(locale)))
            if (auto found = FindLanguage(locale)) return *found;
        return 0;
    }

    struct RegistryKey
    {
        HKEY handle{};
        ~RegistryKey() { if (handle) RegCloseKey(handle); }
    };

    std::multiset<wchar_t> Placeholders(std::wstring_view text)
    {
        std::multiset<wchar_t> result;
        for (size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == L'{')
            {
                if (i + 2 >= text.size() || text[i + 1] < L'0' || text[i + 1] > L'9' || text[i + 2] != L'}')
                    throw std::invalid_argument("Malformed localization placeholder");
                result.insert(text[i + 1]);
                i += 2;
            }
            else if (text[i] == L'}') throw std::invalid_argument("Unmatched localization brace");
        }
        return result;
    }
}

namespace i18n
{
    std::array<Language, 17> const& Languages() { return data::languages; }
    size_t MatchLanguage(std::wstring_view tag) { return FindLanguage(tag).value_or(0); }
    size_t CurrentLanguage() { return selected.load(); }
    std::wstring_view Tag() { return Languages()[CurrentLanguage()].tag; }
    bool RightToLeft() { return Languages()[CurrentLanguage()].rightToLeft; }
    std::wstring Preference() { std::scoped_lock lock(preferenceMutex); return preference; }

    void Initialize()
    {
        wchar_t saved[LOCALE_NAME_MAX_LENGTH]{};
        DWORD size = sizeof(saved);
        auto result = RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"Language", RRF_RT_REG_SZ, nullptr, saved, &size);
        SetLanguage(result == ERROR_SUCCESS && FindLanguage(saved) ? saved : L"", false);
    }

    void SetLanguage(std::wstring_view value, bool persist)
    {
        auto language = value.empty() ? DetectWindowsLanguage() : MatchLanguage(value);
        if (!value.empty() && !FindLanguage(value)) throw std::invalid_argument("Unsupported language");
        std::wstring canonical = value.empty() ? L"" : std::wstring(Languages()[language].tag);
        if (persist)
        {
            RegistryKey key;
            auto result = RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key.handle, nullptr);
            if (result == ERROR_SUCCESS)
                result = RegSetValueExW(key.handle, L"Language", 0, REG_SZ, reinterpret_cast<BYTE const*>(canonical.c_str()),
                    static_cast<DWORD>((canonical.size() + 1) * sizeof(wchar_t)));
            if (result != ERROR_SUCCESS) throw std::system_error(result, std::system_category(), "Save language preference");
        }
        { std::scoped_lock lock(preferenceMutex); preference = std::move(canonical); }
        selected.store(language);
    }

    std::wstring_view Text(std::string_view key)
    {
        for (auto const& resource : data::resources)
            if (resource.key == key)
            {
                auto value = resource.values[CurrentLanguage()];
                return value.empty() ? resource.values[0] : value;
            }
        throw std::invalid_argument("Unknown localization key: " + std::string(key));
    }

    std::wstring Format(std::string_view key, std::initializer_list<std::wstring_view> arguments)
    {
        auto text = Text(key);
        std::wstring result;
        for (size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == L'{' && i + 2 < text.size() && text[i + 2] == L'}' && text[i + 1] >= L'0' && text[i + 1] <= L'9')
            {
                auto index = static_cast<size_t>(text[i + 1] - L'0');
                if (index >= arguments.size()) throw std::invalid_argument("Missing localization format argument");
                if (RightToLeft()) result += L'\u2068'; // Isolate numbers/names from surrounding Arabic.
                result += *(arguments.begin() + index);
                if (RightToLeft()) result += L'\u2069';
                i += 2;
            }
            else result += text[i];
        }
        return result;
    }

    std::wstring Number(size_t value)
    {
        auto input = std::to_wstring(value);
        wchar_t decimal[8]{}, separator[8]{}, grouping[16]{}, output[128]{};
        auto locale = std::wstring(Tag());
        if (!GetLocaleInfoEx(locale.c_str(), LOCALE_SDECIMAL, decimal, ARRAYSIZE(decimal)) ||
            !GetLocaleInfoEx(locale.c_str(), LOCALE_STHOUSAND, separator, ARRAYSIZE(separator)) ||
            !GetLocaleInfoEx(locale.c_str(), LOCALE_SGROUPING, grouping, ARRAYSIZE(grouping))) return input;
        UINT groups{};
        for (auto c : grouping) if (c >= L'1' && c <= L'9') groups = groups * 10 + (c - L'0');
        NUMBERFMTW format{0, 1, groups, decimal, separator, 1};
        if (GetNumberFormatEx(locale.c_str(), 0, input.c_str(), &format, output, ARRAYSIZE(output))) return output;
        return input;
    }

    std::wstring Diagnostic(std::wstring_view value)
    {
        // Translate user-facing wrappers/validation while retaining native operation
        // names, hexadecimal error codes and Windows-provided diagnostic details.
        std::wstring result(value);
        for (auto key : {"PackageDiscovery", "ContainerDiscovery", "OutboundUnavailable", "InboundUnavailable", "InvalidIdentity", "InvalidSid", "Unregistered", "AddedBySid"})
        {
            for (auto const& resource : data::resources)
            {
                if (resource.key != key) continue;
                auto source = resource.values[0];
                if (auto position = result.find(source); position != std::wstring::npos)
                    result.replace(position, source.size(), Text(key));
            }
        }
        return result;
    }

    std::wstring ValidateCatalog()
    {
        std::set<std::string_view> keys;
        for (auto const& resource : data::resources)
        {
            if (!keys.insert(resource.key).second) return L"Duplicate resource key";
            try
            {
                auto expected = Placeholders(resource.values[0]);
                for (auto value : resource.values)
                    if (value.empty() || Placeholders(value) != expected) return L"Missing translation or mismatched placeholders: " + std::wstring(resource.key.begin(), resource.key.end());
            }
            catch (...) { return L"Malformed placeholder in catalog"; }
        }
        for (auto const& language : Languages())
            if (language.name.empty() || language.tag.empty() || !IsValidLocaleName(std::wstring(language.tag).c_str())) return L"Invalid language metadata";
        return {};
    }
}
