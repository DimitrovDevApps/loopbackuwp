#pragma once
#include <array>
#include <initializer_list>
#include <string>
#include <string_view>

namespace i18n
{
    struct Language { std::wstring_view tag; std::wstring_view name; bool rightToLeft; };
    struct Resource { std::string_view key; std::array<std::wstring_view, 17> values; };
    std::array<Language, 17> const& Languages();
    void Initialize();
    void SetLanguage(std::wstring_view preference, bool persist = true);
    std::wstring Preference(); // Empty means follow Windows.
    size_t MatchLanguage(std::wstring_view tag);
    size_t CurrentLanguage();
    std::wstring_view Text(std::string_view key);
    std::wstring Format(std::string_view key, std::initializer_list<std::wstring_view> arguments);
    std::wstring Number(size_t value);
    std::wstring Diagnostic(std::wstring_view text);
    std::wstring_view Tag();
    bool RightToLeft();
    std::wstring ValidateCatalog();
}
