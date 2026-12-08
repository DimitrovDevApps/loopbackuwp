#include "../LoopbackManager/Localization.h"
#include <Windows.h>
#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace
{
    void Require(bool value, char const* message) { if (!value) throw std::runtime_error(message); }
}

int main()
{
    try
    {
        Require(i18n::ValidateCatalog().empty(), "Catalog has missing translations, invalid locale metadata or mismatched placeholders");
        Require(i18n::Languages().size() == 17, "Expected all 17 requested languages");
        Require(i18n::MatchLanguage(L"pt-BR") == 4, "Brazilian Portuguese must remain distinct");
        Require(i18n::MatchLanguage(L"pt-PT") == 16 && i18n::MatchLanguage(L"pt-AO") == 16, "European Portuguese matching failed");
        Require(i18n::MatchLanguage(L"zh-Hans-SG") == 2, "Simplified Chinese matching failed");
        Require(i18n::MatchLanguage(L"zh-Hant-TW") == 0, "Traditional Chinese must not be mislabeled Simplified Chinese");
        Require(i18n::MatchLanguage(L"en-GB") == 0 && i18n::MatchLanguage(L"unsupported") == 0, "English fallback failed");
        Require(i18n::MatchLanguage(L"BG_bg") == 6 && i18n::MatchLanguage(L"ar-EG") == 9, "Locale normalization failed");
        for (size_t index = 0; index < i18n::Languages().size(); ++index)
        {
            auto const& language = i18n::Languages()[index];
            i18n::SetLanguage(language.tag, false);
            Require(i18n::CurrentLanguage() == index && i18n::Tag() == language.tag, "Language switch failed");
            Require(i18n::RightToLeft() == (index == 9), "Only Arabic should use RTL layout");
            auto status = i18n::Format("ListStatus", {L"12", L"133"});
            Require(status.find(L"12") != std::wstring::npos && status.find(L"133") != std::wstring::npos && status.find(L'{') == std::wstring::npos,
                "Reordered count placeholders were not formatted correctly");
            Require(!i18n::Number(1234567).empty(), "Locale number formatting failed");
            auto error = i18n::Diagnostic(L"Inbound status unavailable: NativeOperation (0x8032002E)");
            Require(error.find(L"0x8032002E") != std::wstring::npos && error.find(L"NativeOperation") != std::wstring::npos,
                "Native diagnostic details must survive translation");
            if (index != 0) Require(error.find(L"Inbound status unavailable") == std::wstring::npos, "Warning prefix was not translated");
        }
        bool rejected{};
        try { i18n::Format("ListStatus", {L"12"}); } catch (std::invalid_argument const&) { rejected = true; }
        Require(rejected, "Missing format arguments must be reported");
        i18n::SetLanguage(L"ar-SA", false);
        auto bidi = i18n::Format("ListStatus", {L"12", L"133"});
        Require(std::count(bidi.begin(), bidi.end(), L'\u2068') == 2 && std::count(bidi.begin(), bidi.end(), L'\u2069') == 2,
            "Arabic dynamic values must be isolated for bidi safety");
        i18n::SetLanguage(L"", false);
        Require(i18n::Preference().empty(), "Windows language preference did not reset");
        // Redirect HKCU only inside this test process to a disposable test key.
        // Preference round trips must never overwrite the user's actual language.
        auto path = L"Software\\LoopbackManager.LocalizationTests." + std::to_wstring(GetCurrentProcessId());
        HKEY sandbox{};
        Require(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_ALL_ACCESS, nullptr, &sandbox, nullptr) == ERROR_SUCCESS, "Create isolated preference storage failed");
        struct RegistrySandbox
        {
            HKEY key; std::wstring path;
            ~RegistrySandbox() { RegOverridePredefKey(HKEY_CURRENT_USER, nullptr); RegCloseKey(key); RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str()); }
        } registry{sandbox, path};
        Require(RegOverridePredefKey(HKEY_CURRENT_USER, sandbox) == ERROR_SUCCESS, "Isolate preference storage failed");
        i18n::SetLanguage(L"pt-BR");
        i18n::SetLanguage(L"en-US", false);
        i18n::Initialize();
        Require(i18n::Preference() == L"pt-BR" && i18n::CurrentLanguage() == 4, "Saved language did not survive initialization");
        i18n::SetLanguage(L"");
        i18n::Initialize();
        Require(i18n::Preference().empty(), "Saved Windows-language choice did not survive initialization");
        std::cout << "PASS: 17 languages, complete catalog, placeholders, locale matching, Portuguese variants, fallback, number formatting, Arabic RTL/bidi, diagnostic preservation and isolated preference persistence\n";
        return 0;
    }
    catch (std::exception const& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
