#include <Windows.h>
#undef GetCurrentTime
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Microsoft.UI.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.XamlTypeInfo.h>
#include <microsoft.ui.xaml.window.h>
#include <dwmapi.h>
#include <appmodel.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.ApplicationModel.h>
#pragma comment(lib, "version.lib")
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#include "LoopbackService.h"
#include "AppServiceBroker.h"
#include "Localization.h"
#include <algorithm>
#include <cwctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <set>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
using namespace Microsoft::UI::Xaml::Markup;
using namespace Microsoft::UI::Xaml::XamlTypeInfo;
using namespace Windows::Foundation;
using namespace Windows::UI::Xaml::Interop;

namespace
{
    hstring T(std::string_view key) { return hstring(i18n::Text(key)); }
    hstring D(std::wstring_view text) { return hstring(i18n::Diagnostic(text)); }
    hstring F(std::string_view key, std::initializer_list<std::wstring_view> args) { return hstring(i18n::Format(key, args)); }
    bool SmokeTest{};
    bool LocalizationSmokeTest{};
    bool ReleaseSmokeTest{};
    bool EnergySmokeTest{};
    // --store-screenshots: renders the Microsoft Store screenshots for every language and exits.
    bool StoreScreenshots{};
    bool SmokeSucceeded{};
    constexpr wchar_t StorePackageFamilyName[] = L"DimitrovDevApps.AppContainerLoopbackTool_ckt6pv0vfr1y2";
    std::filesystem::path ApplicationDirectory()
    {
        wchar_t executable[32768]{};
        GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
        return std::filesystem::path(executable).parent_path();
    }
    std::filesystem::path DiagnosticDirectory()
    {
        UINT32 length{};
        if (GetCurrentPackageFullName(&length, nullptr) == APPMODEL_ERROR_NO_PACKAGE) return ApplicationDirectory();
        auto folder = std::filesystem::path(std::wstring(Windows::Storage::ApplicationData::Current().LocalFolder().Path())) / L"Diagnostics";
        std::filesystem::create_directories(folder);
        return folder;
    }
    void WriteSmokeReport(std::wstring const& text)
    {
        std::ofstream report(DiagnosticDirectory() / (ReleaseSmokeTest ? L"release-smoke.txt" : LocalizationSmokeTest ? L"localization-ui-smoke.txt" : L"ui-smoke.txt"));
        report << to_string(hstring(text));
    }
    SolidColorBrush ColorBrush(uint8_t r, uint8_t g, uint8_t b) { return SolidColorBrush(Windows::UI::Color{255, r, g, b}); }
    TextBlock Label(std::wstring_view text, double size = 14)
    {
        TextBlock value;
        value.Text(hstring(text));
        value.FontSize(size);
        value.VerticalAlignment(VerticalAlignment::Center);
        return value;
    }
    void Column(Grid const& grid, double width, GridUnitType unit)
    {
        ColumnDefinition definition;
        definition.Width(GridLength{width, unit});
        grid.ColumnDefinitions().Append(definition);
    }
    void Row(Grid const& grid, double height, GridUnitType unit)
    {
        RowDefinition definition;
        definition.Height(GridLength{height, unit});
        grid.RowDefinitions().Append(definition);
    }
    void Place(Grid const& grid, FrameworkElement const& child, int row, int column = 0)
    {
        Grid::SetRow(child, row);
        Grid::SetColumn(child, column);
        grid.Children().Append(child);
    }
    std::wstring Lower(std::wstring text)
    {
        auto length = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.c_str(),
            static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr, 0);
        if (length <= 0) return text;
        std::wstring mapped(static_cast<size_t>(length), L'\0');
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.c_str(), static_cast<int>(text.size()),
            mapped.data(), length, nullptr, nullptr, 0);
        return mapped;
    }
    // Settings key shared with the language preference (Localization.cpp).
    constexpr wchar_t SettingsKey[] = L"Software\\LoopbackManager";
    // On: App Service requests are added without the approval dialog.
    bool AutoApproveRequests()
    {
        DWORD value{}, size = sizeof(value);
        return RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"ApproveRequestsAutomatically", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS && value != 0;
    }
    void SetAutoApproveRequests(bool enabled)
    {
        DWORD value = enabled ? 1 : 0;
        RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"ApproveRequestsAutomatically", REG_DWORD, &value, sizeof(value));
    }
    // A second launch (for example another app opening loopback-manager:) brings the
    // running window forward instead of starting again.
    bool ActivateRunningInstance()
    {
        wchar_t own[MAX_PATH]{};
        GetModuleFileNameW(nullptr, own, MAX_PATH);
        struct Search { std::wstring path; HWND found{}; } search{own};
        EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
            auto& state = *reinterpret_cast<Search*>(parameter);
            if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
            DWORD id{}; GetWindowThreadProcessId(window, &id);
            if (id == GetCurrentProcessId()) return TRUE;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
            if (!process) return TRUE;
            wchar_t path[MAX_PATH]{}; DWORD length = MAX_PATH;
            bool same = QueryFullProcessImageNameW(process, 0, path, &length) && CompareStringOrdinal(path, -1, state.path.c_str(), -1, TRUE) == CSTR_EQUAL;
            CloseHandle(process);
            if (!same) return TRUE;
            state.found = window; return FALSE;
        }, reinterpret_cast<LPARAM>(&search));
        if (!search.found) return false;
        if (IsIconic(search.found)) ShowWindow(search.found, SW_RESTORE);
        SetForegroundWindow(search.found);
        return true;
    }
    hstring ErrorText()
    {
        try { throw; }
        catch (hresult_error const& e) { return D(e.message()); }
        catch (std::exception const& e) { return D(to_hstring(e.what())); }
        catch (...) { return T("Unexpected"); }
    }
}

struct App : ApplicationT<App, IXamlMetadataProvider>
{
    IXamlType GetXamlType(TypeName const& type) { return m_provider.GetXamlType(type); }
    IXamlType GetXamlType(hstring const& name) { return m_provider.GetXamlType(name); }
    com_array<XmlnsDefinition> GetXmlnsDefinitions() { return m_provider.GetXmlnsDefinitions(); }

    void OnLaunched(LaunchActivatedEventArgs const&)
    {
        // Package activation carries arguments in the activation payload, not lpCmdLine.
        UINT32 packageLength{};
        if (GetCurrentPackageFullName(&packageLength, nullptr) != APPMODEL_ERROR_NO_PACKAGE)
        {
            auto activation = Windows::ApplicationModel::AppInstance::GetActivatedEventArgs();
            if (auto launch = activation.try_as<Windows::ApplicationModel::Activation::LaunchActivatedEventArgs>())
            {
                auto arguments = launch.Arguments();
                LocalizationSmokeTest = arguments == L"--smoke-test-localization";
                ReleaseSmokeTest = arguments == L"--smoke-test-release";
                EnergySmokeTest = arguments == L"--smoke-test-energy";
                StoreScreenshots = arguments == L"--store-screenshots";
                SmokeTest = ReleaseSmokeTest || LocalizationSmokeTest || EnergySmokeTest || StoreScreenshots || arguments == L"--smoke-test";
            }
        }
        Resources().MergedDictionaries().Append(XamlControlsResources());
        m_window = Window();
        m_window.Title(T("Title"));
        ApplyDarkTitleBar();
        m_window.Activated([this](auto&&, auto&&) { if (!m_closed) ApplyDarkTitleBar(); });
        auto icon = ApplicationDirectory() / L"Assets" / L"App.ico";
        if (std::filesystem::exists(icon)) m_window.AppWindow().SetIcon(icon.c_str());
        // AppWindow sizes are physical pixels; keep the intended logical size on high-DPI displays.
        HWND windowHandle{};
        check_hresult(m_window.as<IWindowNative>()->get_WindowHandle(&windowHandle));
        auto dpi = GetDpiForWindow(windowHandle);
        m_window.AppWindow().Resize(Windows::Graphics::SizeInt32{
            MulDiv(1180, dpi ? dpi : 96, 96), MulDiv(820, dpi ? dpi : 96, 96)});
        m_window.Closed([this](auto&&, auto&&) { m_closed = true; m_broker.reset(); });
        BuildUI();
        m_window.Activate();
        ApplyDarkTitleBar();
        if (StoreScreenshots) SizeForStoreScreenshots(windowHandle);
        if (GetCurrentPackageFullName(&packageLength, nullptr) != APPMODEL_ERROR_NO_PACKAGE && !SmokeTest)
        {
            auto weak = get_weak();
            auto queue = m_window.DispatcherQueue();
            m_broker = std::make_shared<loopback::AppServiceBroker>([weak, queue](uint64_t id, std::wstring caller, std::wstring family, uint32_t directions) {
                queue.TryEnqueue([weak, id, caller = std::move(caller), family = std::move(family), directions] {
                    if (auto self = weak.get()) self->ApproveServiceRequest(id, caller, family, directions);
                });
            });
        }
        Load();
    }

private:
    fire_and_forget ApproveServiceRequest(uint64_t id, std::wstring caller, std::wstring family, uint32_t directions)
    {
        auto lifetime = get_strong();
        auto broker = m_broker;
        if (!broker) co_return;
        if (m_closed || m_busy || m_serviceApprovalActive) { broker->Complete(id, false); co_return; }
        m_serviceApprovalActive = true;
        struct Guard { bool& value; ~Guard() { value = false; } } guard{m_serviceApprovalActive};
        try
        {
            if (!loopback::AllowExternalRequests()) { broker->Complete(id, false); co_return; }
            if (AutoApproveRequests())
            {
                // The user chose not to be asked: apply as if Add was pressed.
                Busy(true, T("Applying"));
                apartment_context ui;
                co_await resume_background();
                broker->Complete(id, true);
                co_await ui;
                if (!m_closed) { Busy(false); Load(); }
                co_return;
            }
            ContentDialog dialog;
            dialog.XamlRoot(m_window.Content().as<FrameworkElement>().XamlRoot());
            dialog.RequestedTheme(ElementTheme::Dark);
            dialog.FlowDirection(i18n::RightToLeft() ? FlowDirection::RightToLeft : FlowDirection::LeftToRight);
            dialog.Title(box_value(T("ServiceRequestTitle")));
            dialog.PrimaryButtonText(T("Add"));
            dialog.CloseButtonText(T("Cancel"));
            dialog.DefaultButton(ContentDialogButton::Close);
            auto detail = std::wstring(F("ServiceRequestBody", {caller, family}));
            detail += L"\n\n";
            if (directions & loopback::ipc::Outbound) detail += std::wstring(T("OutboundDetail")) + L"\n";
            if (directions & loopback::ipc::Inbound) detail += std::wstring(T("InboundDetail")) + L" (IPv4 + IPv6)\n";
            auto text = Label(detail); text.TextWrapping(TextWrapping::Wrap); dialog.Content(text);
            auto approved = co_await dialog.ShowAsync() == ContentDialogResult::Primary;
            if (m_closed || !approved) { broker->Complete(id, false); co_return; }
            Busy(true, T("Applying"));
            apartment_context ui;
            co_await resume_background();
            broker->Complete(id, true);
            co_await ui;
            if (!m_closed) { Busy(false); Load(); }
        }
        catch (...) { broker->Complete(id, false); if (!m_closed) { Busy(false); Failure(ErrorText()); } }
    }
    void ApplyDarkTitleBar()
    {
        // WinUI may reset DWM attributes as the window is shown or activated.
        // Apply native caption attributes last, after WinUI's button colours.
        if (Microsoft::UI::Windowing::AppWindowTitleBar::IsCustomizationSupported())
        {
            auto titleBar = m_window.AppWindow().TitleBar();
            auto background = Windows::UI::Color{255, 20, 24, 31};
            auto foreground = Windows::UI::Color{255, 240, 244, 250};
            titleBar.BackgroundColor(background);
            titleBar.ForegroundColor(foreground);
            titleBar.InactiveBackgroundColor(background);
            titleBar.InactiveForegroundColor(Windows::UI::Color{255, 160, 173, 190});
            titleBar.ButtonBackgroundColor(background);
            titleBar.ButtonForegroundColor(foreground);
            titleBar.ButtonInactiveBackgroundColor(background);
            titleBar.ButtonInactiveForegroundColor(Windows::UI::Color{255, 160, 173, 190});
            titleBar.ButtonHoverBackgroundColor(Windows::UI::Color{255, 45, 55, 69});
            titleBar.ButtonHoverForegroundColor(foreground);
            titleBar.ButtonPressedBackgroundColor(Windows::UI::Color{255, 61, 76, 94});
            titleBar.ButtonPressedForegroundColor(foreground);
        }
        HWND hwnd{};
        check_hresult(m_window.as<IWindowNative>()->get_WindowHandle(&hwnd));
        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark))))
            DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
        COLORREF caption = RGB(20, 24, 31), captionText = RGB(240, 244, 250);
        DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
        DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &captionText, sizeof(captionText));
    }

    void BuildUI()
    {
        m_rebuilding = true;
        struct RebuildGuard { bool& flag; ~RebuildGuard() { flag = false; } } guard{m_rebuilding};
        auto searchText = m_search ? m_search.Text() : hstring{};
        auto filterIndex = m_filter ? m_filter.SelectedIndex() : 0;
        m_window.Title(T("Title"));

        Grid root;
        root.Language(hstring(i18n::Tag()));
        root.FlowDirection(i18n::RightToLeft() ? FlowDirection::RightToLeft : FlowDirection::LeftToRight);
        root.RequestedTheme(ElementTheme::Dark);
        root.Background(ColorBrush(20, 24, 31));
        root.Padding(Thickness{32, 24, 32, 20});
        root.RowSpacing(18);
        for (int i = 0; i < 5; ++i) Row(root, 1, GridUnitType::Auto);
        Row(root, 1, GridUnitType::Star);
        Row(root, 1, GridUnitType::Auto);

        StackPanel heading;
        heading.Spacing(6);
        auto eyebrow = Label(T("Eyebrow"), 11);
        // Extra character spacing breaks cursive scripts such as Arabic.
        eyebrow.CharacterSpacing(0);
        eyebrow.TextWrapping(TextWrapping::Wrap);
        eyebrow.Foreground(ColorBrush(121, 183, 255));
        heading.Children().Append(eyebrow);
        auto title = Label(T("Title"), 32);
        title.TextWrapping(TextWrapping::Wrap);
        title.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        heading.Children().Append(title);
        auto subtitle = Label(T("Subtitle"));
        subtitle.TextWrapping(TextWrapping::Wrap);
        subtitle.Foreground(ColorBrush(169, 181, 199));
        heading.Children().Append(subtitle);
        Place(root, heading, 0);

        Grid summaries;
        summaries.ColumnSpacing(12);
        Column(summaries, 1, GridUnitType::Star);
        Column(summaries, 1, GridUnitType::Star);
        m_outboundSummary = Label(L"—", 26);
        m_inboundSummary = Label(L"—", 26);
        Place(summaries, SummaryCard(T("Outbound"), T("OutboundDetail"), m_outboundSummary), 0);
        Place(summaries, SummaryCard(T("Inbound") + L" · IPv4 + IPv6", T("InboundDetail"), m_inboundSummary), 0, 1);
        Place(root, summaries, 1);

        m_message = InfoBar();
        m_message.IsOpen(true);
        m_message.IsClosable(true);
        m_message.Severity(InfoBarSeverity::Informational);
        m_message.Title(T("InfoTitle"));
        m_message.Message(T("InfoBody"));
        Place(root, m_message, 2);

        m_toolbar = Grid();
        m_toolbar.ColumnSpacing(12);
        m_toolbar.RowSpacing(10);
        Row(m_toolbar, 1, GridUnitType::Auto);
        Row(m_toolbar, 1, GridUnitType::Auto);
        Column(m_toolbar, 1, GridUnitType::Star);
        Column(m_toolbar, 190, GridUnitType::Pixel);
        Column(m_toolbar, 1, GridUnitType::Auto);
        Column(m_toolbar, 1, GridUnitType::Auto);
        m_search = TextBox();
        m_search.PlaceholderText(T("Search"));
        Automation::AutomationProperties::SetName(m_search, T("Search"));
        m_search.TextChanged([this](auto&&, auto&&) { Render(); });
        Place(m_toolbar, m_search, 0);
        Grid::SetColumnSpan(m_search, 4);
        m_filter = ComboBox();
        m_filter.HorizontalAlignment(HorizontalAlignment::Stretch);
        for (auto text : {T("AllApps"), T("AnyEnabled"), T("OutboundEnabled"), T("InboundEnabled")}) m_filter.Items().Append(box_value(text));
        m_filter.SelectedIndex(0);
        Automation::AutomationProperties::SetName(m_filter, T("Filter"));
        m_filter.SelectionChanged([this](auto&&, auto&&) { Render(); });
        Place(m_toolbar, m_filter, 1);
        Grid::SetColumnSpan(m_filter, 2);
        m_refresh = Button();
        m_refresh.Content(box_value(T("Refresh")));
        m_refresh.Click([this](auto&&, auto&&) { Load(); });
        Place(m_toolbar, m_refresh, 1, 2);
        m_add = Button();
        m_add.Content(box_value(T("AddApp")));
        m_add.Click([this](auto&&, auto&&) { AddIdentity(); });
        Place(m_toolbar, m_add, 1, 3);
        Place(root, m_toolbar, 3);

        Grid headers;
        Column(headers, 1, GridUnitType::Star);
        Column(headers, 150, GridUnitType::Pixel);
        Column(headers, 150, GridUnitType::Pixel);
        headers.Padding(Thickness{16, 0, 16, 0});
        Place(headers, Label(T("Application"), 11), 0);
        Place(headers, Label(T("Outbound"), 11), 0, 1);
        Place(headers, Label(T("Inbound"), 11), 0, 2);
        Place(root, headers, 4);

        Grid body;
        m_list = ListView();
        m_list.SelectionMode(ListViewSelectionMode::None);
        m_list.ItemContainerTransitions(nullptr);
        m_list.MinHeight(110);
        m_list.HorizontalContentAlignment(HorizontalAlignment::Stretch);
        ScrollViewer::SetHorizontalScrollBarVisibility(m_list, ScrollBarVisibility::Disabled);
        body.Children().Append(m_list);
        m_empty = Label(T("Loading"), 16);
        m_empty.HorizontalAlignment(HorizontalAlignment::Center);
        m_empty.TextWrapping(TextWrapping::Wrap);
        body.Children().Append(m_empty);
        Place(root, body, 5);

        StackPanel footer;
        footer.Spacing(8);
        m_progress = ProgressBar();
        m_progress.IsIndeterminate(true);
        m_progress.Visibility(Visibility::Collapsed);
        footer.Children().Append(m_progress);
        m_status = Label(T("Loading"), 12);
        m_status.Foreground(ColorBrush(169, 181, 199));
        footer.Children().Append(m_status);
        auto scope = Label(T("Scope"), 11);
        scope.TextWrapping(TextWrapping::Wrap);
        scope.Foreground(ColorBrush(121, 139, 159));
        footer.Children().Append(scope);
        Place(root, footer, 6);
        root.SizeChanged([this, eyebrow, title, subtitle, summaries](auto const& sender, SizeChangedEventArgs const& args) {
            auto grid = sender.template as<Grid>();
            auto xamlRoot = grid.XamlRoot();
            auto height = xamlRoot ? m_window.AppWindow().Size().Height / xamlRoot.RasterizationScale() : args.NewSize().Height;
            m_compact = height < 660;
            grid.RowSpacing(m_compact ? 8 : 18);
            grid.Padding(m_compact ? Thickness{24, 16, 24, 12} : Thickness{32, 24, 32, 20});
            eyebrow.Visibility(m_compact ? Visibility::Collapsed : Visibility::Visible);
            subtitle.Visibility(m_compact ? Visibility::Collapsed : Visibility::Visible);
            summaries.Visibility(m_compact ? Visibility::Collapsed : Visibility::Visible);
            title.FontSize(m_compact ? 24 : 32);
            UpdateMessageVisibility();
        });
        // Sidebar: Home holds the app list, Settings everything else.
        NavigationView nav;
        nav.Language(hstring(i18n::Tag()));
        nav.FlowDirection(root.FlowDirection());
        nav.RequestedTheme(ElementTheme::Dark);
        nav.PaneDisplayMode(NavigationViewPaneDisplayMode::Left);
        nav.IsBackButtonVisible(NavigationViewBackButtonVisible::Collapsed);
        nav.IsSettingsVisible(false);
        nav.OpenPaneLength(220);
        nav.Background(ColorBrush(16, 19, 25));
        m_homeItem = NavigationViewItem();
        m_homeItem.Content(box_value(T("Home")));
        m_homeItem.Icon(SymbolIcon(Symbol::Home));
        m_settingsItem = NavigationViewItem();
        m_settingsItem.Content(box_value(T("Settings")));
        m_settingsItem.Icon(SymbolIcon(Symbol::Setting));
        nav.MenuItems().Append(m_homeItem);
        nav.FooterMenuItems().Append(m_settingsItem);
        auto settings = BuildSettings();
        nav.Content(m_settingsPage ? settings : FrameworkElement(root));
        nav.SelectedItem(m_settingsPage ? m_settingsItem : m_homeItem);
        nav.SelectionChanged([this, root, settings](NavigationView const& sender, NavigationViewSelectionChangedEventArgs const&) {
            m_settingsPage = sender.SelectedItem() == m_settingsItem;
            sender.Content(m_settingsPage ? settings : FrameworkElement(root));
        });
        m_nav = nav;
        m_window.Content(nav);
        m_search.Text(searchText);
        m_filter.SelectedIndex(filterIndex);
        Render();
        ShowWarnings(m_warnings);
    }

    Border SummaryCard(hstring const& title, hstring const& detail, TextBlock const& count)
    {
        Border card;
        card.Background(ColorBrush(29, 36, 46));
        card.CornerRadius(CornerRadius{10});
        card.Padding(Thickness{20, 16, 20, 16});
        Grid layout;
        Column(layout, 1, GridUnitType::Star);
        Column(layout, 1, GridUnitType::Auto);
        StackPanel text;
        text.Spacing(6);
        auto caption = Label(title, 11);
        caption.TextWrapping(TextWrapping::Wrap);
        caption.Foreground(ColorBrush(121, 183, 255));
        text.Children().Append(caption);
        auto description = Label(detail, 14);
        description.TextWrapping(TextWrapping::Wrap);
        text.Children().Append(description);
        Place(layout, text, 0);
        Place(layout, count, 0, 1);
        card.Child(layout);
        return card;
    }

    void Busy(bool value, hstring const& status = L"")
    {
        m_busy = value;
        m_search.IsEnabled(!value);
        m_filter.IsEnabled(!value);
        m_refresh.IsEnabled(!value);
        m_add.IsEnabled(!value);
        m_language.IsEnabled(!value);
        m_list.IsEnabled(!value);
        m_progress.Visibility(value ? Visibility::Visible : Visibility::Collapsed);
        if (!status.empty()) m_status.Text(status);
    }

    void Failure(hstring const& error)
    {
        m_message.Severity(InfoBarSeverity::Error);
        m_message.Title(T("FailureTitle"));
        m_message.Message(error);
        m_message.IsOpen(true);
        UpdateMessageVisibility();
    }

    void UpdateMessageVisibility()
    {
        m_message.Visibility(m_compact && m_message.Severity() == InfoBarSeverity::Informational ? Visibility::Collapsed : Visibility::Visible);
    }

    void ShowWarnings(std::vector<std::wstring> const& warnings)
    {
        m_warnings = warnings;
        if (warnings.empty()) return;
        std::wstring details;
        for (auto const& warning : warnings) details += i18n::Diagnostic(warning) + L"\n";
        m_message.Severity(InfoBarSeverity::Warning);
        m_message.Title(m_entries.empty() ? T("Incomplete") : T("PartialStatus"));
        m_message.Message(details);
        m_message.IsOpen(true);
        UpdateMessageVisibility();
    }

    void MergeManual()
    {
        for (auto entry : m_manual)
        {
            auto found = std::find_if(m_entries.begin(), m_entries.end(), [&](auto const& app) { return app.sid == entry.sid; });
            if (found != m_entries.end()) continue;
            entry.outboundKnown = std::none_of(m_warnings.begin(), m_warnings.end(), [](auto const& text) { return text.starts_with(L"Outbound status unavailable:"); });
            entry.inboundKnown = std::none_of(m_warnings.begin(), m_warnings.end(), [](auto const& text) { return text.starts_with(L"Inbound status unavailable:"); });
            m_entries.push_back(std::move(entry));
        }
    }

    // How other apps open AppContainer Loopback Tool and use its App Service (AppService/README.md).
    static std::wstring PackageFamily()
    {
        UINT32 length{};
        if (GetCurrentPackageFamilyName(&length, nullptr) == ERROR_INSUFFICIENT_BUFFER)
        {
            std::wstring buffer(length, L'\0');
            if (GetCurrentPackageFamilyName(&length, buffer.data()) == ERROR_SUCCESS) return buffer.c_str();
        }
        // Unpackaged builds document the Microsoft Store identity that other apps use.
        return StorePackageFamilyName;
    }

    static std::wstring AppVersion()
    {
        try
        {
            auto version = Windows::ApplicationModel::Package::Current().Id().Version();
            return std::to_wstring(version.Major) + L"." + std::to_wstring(version.Minor) + L"." +
                std::to_wstring(version.Build) + L"." + std::to_wstring(version.Revision);
        }
        catch (...) {}
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        DWORD ignored{};
        auto size = GetFileVersionInfoSizeW(path, &ignored);
        std::vector<uint8_t> data(size);
        VS_FIXEDFILEINFO* info{};
        UINT length{};
        if (!size || !GetFileVersionInfoW(path, 0, size, data.data()) ||
            !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info) return L"-";
        return std::to_wstring(HIWORD(info->dwFileVersionMS)) + L"." + std::to_wstring(LOWORD(info->dwFileVersionMS)) + L"." +
            std::to_wstring(HIWORD(info->dwFileVersionLS)) + L"." + std::to_wstring(LOWORD(info->dwFileVersionLS));
    }

    FrameworkElement BuildSettings()
    {
        StackPanel page;
        page.Spacing(16);
        page.Padding(Thickness{32, 24, 32, 32});
        page.MaxWidth(1000);
        page.HorizontalAlignment(HorizontalAlignment::Left);
        auto heading = Label(T("Settings"), 32);
        heading.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        page.Children().Append(heading);
        auto section = [&](hstring const& title, UIElement const& content) {
            Border card;
            card.Background(ColorBrush(29, 36, 46));
            card.CornerRadius(CornerRadius{10});
            card.Padding(Thickness{20, 16, 20, 18});
            StackPanel stack;
            stack.Spacing(10);
            auto caption = Label(title, 16);
            caption.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            caption.TextWrapping(TextWrapping::Wrap);
            stack.Children().Append(caption);
            stack.Children().Append(content);
            card.Child(stack);
            page.Children().Append(card);
        };
        auto note = [](hstring const& text) {
            auto block = Label(text, 13);
            block.TextWrapping(TextWrapping::Wrap);
            block.Foreground(ColorBrush(169, 181, 199));
            return block;
        };

        m_language = ComboBox();
        m_language.FlowDirection(FlowDirection::LeftToRight);
        m_language.MinWidth(320);
        m_language.VerticalAlignment(VerticalAlignment::Top);
        Automation::AutomationProperties::SetName(m_language, T("Language"));
        m_language.Items().Append(box_value(T("FollowWindows")));
        for (auto const& language : i18n::Languages()) m_language.Items().Append(box_value(hstring(language.name)));
        m_language.SelectedIndex(i18n::Preference().empty() ? 0 : static_cast<int>(i18n::CurrentLanguage() + 1));
        m_language.SelectionChanged([this](auto&&, auto&&) {
            auto index = m_language.SelectedIndex();
            if (m_rebuilding || m_busy || index < 0) return;
            auto preference = index == 0 ? std::wstring{} : std::wstring(i18n::Languages()[index - 1].tag);
            if (preference == i18n::Preference()) return;
            try { i18n::SetLanguage(preference); BuildUI(); }
            catch (...) { m_rebuilding = false; Failure(ErrorText()); }
        });
        section(T("Language"), m_language);

        StackPanel external;
        external.Spacing(6);
        m_allowExternal = ToggleSwitch();
        m_allowExternal.Header(box_value(T("AllowExternal")));
        m_allowExternal.OnContent(box_value(T("On")));
        m_allowExternal.OffContent(box_value(T("Off")));
        m_allowExternal.IsOn(loopback::AllowExternalRequests());
        Automation::AutomationProperties::SetName(m_allowExternal, T("AllowExternal"));
        Automation::AutomationProperties::SetHelpText(m_allowExternal, T("AllowExternalDetail"));
        external.Children().Append(m_allowExternal);
        external.Children().Append(note(T("AllowExternalDetail")));
        m_autoApprove = ToggleSwitch();
        m_autoApprove.Header(box_value(T("AutoApprove")));
        m_autoApprove.OnContent(box_value(T("On")));
        m_autoApprove.OffContent(box_value(T("Off")));
        m_autoApprove.IsOn(AutoApproveRequests());
        Automation::AutomationProperties::SetName(m_autoApprove, T("AutoApprove"));
        Automation::AutomationProperties::SetHelpText(m_autoApprove, T("AutoApproveDetail"));
        m_autoApprove.Toggled([this](auto&&, auto&&) { if (!m_rebuilding) SetAutoApproveRequests(m_autoApprove.IsOn()); });
        m_autoApprove.Margin(Thickness{0, 12, 0, 0});
        m_autoApprove.IsEnabled(m_allowExternal.IsOn());
        m_allowExternal.Toggled([this](auto&&, auto&&) {
            if (m_rebuilding) return;
            loopback::SetAllowExternalRequests(m_allowExternal.IsOn());
            m_autoApprove.IsEnabled(m_allowExternal.IsOn());
        });
        external.Children().Append(m_autoApprove);
        external.Children().Append(note(T("AutoApproveDetail")));
        section(T("ExternalAppsSection"), external);

        section(T("InvocationTitle"), InvocationPanel());

        StackPanel about;
        about.Spacing(6);
        auto product = Label(T("Title"), 14);
        product.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        about.Children().Append(product);
        about.Children().Append(note(F("VersionLabel", {AppVersion()})));
        auto family = note(hstring(PackageFamily()));
        family.FlowDirection(FlowDirection::LeftToRight);
        family.IsTextSelectionEnabled(true);
        about.Children().Append(family);
        section(T("AboutSection"), about);

        ScrollViewer scroll;
        scroll.Content(page);
        return scroll;
    }

    // How other apps open AppContainer Loopback Tool and use its App Service (AppService/README.md).
    StackPanel InvocationPanel()
    {
        std::wstring family = PackageFamily();
        StackPanel panel;
        panel.Spacing(8);
        auto text = [&](std::string_view key, bool heading = false) {
            auto block = Label(T(key), heading ? 16 : 14);
            block.TextWrapping(TextWrapping::Wrap);
            block.IsTextSelectionEnabled(true);
            if (heading)
            {
                block.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                block.Margin(Thickness{0, 8, 0, 0});
            }
            panel.Children().Append(block);
        };
        auto code = [&](std::wstring const& value) {
            // Identifiers and links stay left to right in every language.
            Border box;
            box.Background(ColorBrush(29, 36, 46));
            box.CornerRadius(CornerRadius{6});
            box.Padding(Thickness{10, 8, 10, 8});
            TextBlock block;
            block.Text(hstring(value));
            block.FontFamily(FontFamily(L"Consolas"));
            block.FontSize(13);
            block.TextWrapping(TextWrapping::Wrap);
            block.IsTextSelectionEnabled(true);
            block.FlowDirection(FlowDirection::LeftToRight);
            box.Child(block);
            panel.Children().Append(box);
        };
        text("InvocationIntro");
        text("InvocationProtocolTitle", true);
        text("InvocationProtocolBody");
        code(L"loopback-manager:");
        text("InvocationServiceTitle", true);
        text("InvocationServiceBody");
        code(L"AppServiceName = LoopbackManager.Exemptions\nPackageFamilyName = " + family +
            L"\nOperation = GetStatus | AddExemption | GetRequestStatus\n"
            L"PackageFamilyName | PackageName, Inbound, Outbound, RequestId");
        text("InvocationEnergyTitle", true);
        text("InvocationEnergyBody");
        return panel;
    }

    fire_and_forget AddIdentity()
    {
        auto lifetime = get_strong();
        if (m_busy || SmokeTest) co_return;
        ContentDialog dialog;
        dialog.XamlRoot(m_window.Content().XamlRoot());
        dialog.RequestedTheme(ElementTheme::Dark);
        dialog.Language(hstring(i18n::Tag()));
        dialog.FlowDirection(i18n::RightToLeft() ? FlowDirection::RightToLeft : FlowDirection::LeftToRight);
        dialog.Title(box_value(T("AddTitle")));
        dialog.PrimaryButtonText(T("Add"));
        dialog.CloseButtonText(T("Cancel"));
        StackPanel panel;
        panel.Spacing(12);
        auto explanation = Label(T("AddExplanation"));
        explanation.TextWrapping(TextWrapping::Wrap);
        panel.Children().Append(explanation);
        TextBox identity;
        identity.FlowDirection(FlowDirection::LeftToRight);
        identity.PlaceholderText(T("Identity"));
        Automation::AutomationProperties::SetName(identity, T("Identity"));
        panel.Children().Append(identity);
        dialog.Content(panel);
        if (co_await dialog.ShowAsync() != ContentDialogResult::Primary || m_closed) co_return;
        try
        {
            auto text = std::wstring(identity.Text());
            auto first = text.find_first_not_of(L" \r\n\t");
            auto last = text.find_last_not_of(L" \r\n\t");
            if (first != std::wstring::npos) text = text.substr(first, last - first + 1);
            auto entry = m_service.ResolveIdentity(text);
            auto sid = entry.sid;
            m_manual.push_back(std::move(entry));
            MergeManual();
            m_search.Text(sid);
            m_filter.SelectedIndex(0);
            Render();
        }
        catch (...) { Failure(ErrorText()); }
    }

    fire_and_forget Load()
    {
        if (m_busy) co_return;
        auto lifetime = get_strong();
        Busy(true, T("Loading"));
        apartment_context ui;
        std::vector<loopback::AppEntry> entries;
        std::vector<std::wstring> warnings;
        hstring error;
        co_await resume_background();
        try
        {
            // Explicit opt-in integration mode exercises the same native operation as the switch.
            if (EnergySmokeTest) m_service.SetInbound(m_service.ResolveIdentity(L"6615IvanDimitrov89.EnergyPlayer_1gdjqnh0agk8c").sid, true);
            entries = m_service.Enumerate(&warnings);
        }
        catch (...) { error = ErrorText(); }
        co_await ui;
        if (m_closed) co_return;
        Busy(false);
        if (!error.empty())
        {
            Failure(error);
            m_status.Text(T("RefreshFailed"));
            m_empty.Text(m_entries.empty() ? T("LoadFailed") : hstring{});
            if (SmokeTest) { WriteSmokeReport(L"FAIL: " + std::wstring(error)); m_window.Close(); }
            co_return;
        }
        m_entries = std::move(entries);
        m_warnings = warnings;
        MergeManual();
        Render();
        if (warnings.empty())
        {
            m_message.Severity(InfoBarSeverity::Informational);
            m_message.Title(T("InfoTitle"));
            m_message.Message(T("InfoBody"));
            UpdateMessageVisibility();
        }
        ShowWarnings(warnings);
        if (StoreScreenshots) { CaptureStoreScreenshots(); co_return; }
        if (ReleaseSmokeTest)
        {
            HWND hwnd{};
            check_hresult(m_window.as<IWindowNative>()->get_WindowHandle(&hwnd));
            COLORREF color{};
            auto captionResult = DwmGetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &color, sizeof(color));
            BOOL darkFrame{};
            auto frameResult = DwmGetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkFrame, sizeof(darkFrame));
            auto darkCaption = SUCCEEDED(captionResult) ? color == RGB(20,24,31) : SUCCEEDED(frameResult) && darkFrame;
            UINT32 length{};
            auto packaged = GetCurrentPackageFullName(&length, nullptr) == ERROR_INSUFFICIENT_BUFFER;
            std::set<std::wstring> identities;
            for (auto const& entry : m_entries) identities.insert(entry.sid);
            size_t officeRows{};
            bool officeRoot = true;
            for (auto const& entry : m_entries)
                if (Lower(entry.containerName) == L"microsoft.microsoftofficehub_8wekyb3d8bbwe")
                {
                    ++officeRows;
                    officeRoot = officeRoot && entry.sid == L"S-1-15-2-930279079-3258969966-1203931420-3379063298-1496040207-3203565093-3038441310";
                }
            bool completeRows = m_list.Items().Size() == m_entries.size();
            for (auto const& value : m_list.Items())
            {
                auto grid = value.as<ListViewItem>().Content().as<Grid>();
                completeRows = completeRows && grid.Children().Size() == 3 &&
                    grid.Children().GetAt(1).try_as<ToggleSwitch>() != nullptr &&
                    grid.Children().GetAt(2).as<StackPanel>().Children().GetAt(0).try_as<ToggleSwitch>() != nullptr;
            }
            SmokeSucceeded = warnings.empty() && !m_entries.empty() && darkCaption && completeRows &&
                identities.size() == m_entries.size() && officeRows <= 1 && officeRoot;
            std::wstring report = SmokeSucceeded ? L"PASS: " : L"FAIL: ";
            report += L"dark native caption, native policy inventory, " + std::to_wstring(m_entries.size()) + L" app rows\n";
            report += packaged ? L"Package identity: present\n" : L"Package identity: absent (unpackaged build)\n";
            report += L"Native caption COLORREF: " + std::to_wstring(color) + L"; dark frame: " + std::to_wstring(darkFrame) + L"\n";
            report += L"Unique package SIDs: " + std::to_wstring(identities.size()) +
                L"; every row has both toggles: " + std::to_wstring(completeRows) + L"\n";
            report += L"Office Hub family rows: " + std::to_wstring(officeRows) +
                L"; root SID correct: " + std::to_wstring(officeRoot) + L"\n";
            for (auto const& entry : m_entries)
                report += L"APP: " + entry.name + L" | " + entry.containerName + L" | " + entry.sid + L"\n";
            for (auto const& warning : warnings) report += warning + L"\n";
            WriteSmokeReport(report);
            m_window.Close();
            co_return;
        }
        if (LocalizationSmokeTest) { VerifyLocalization(); co_return; }
        if (SmokeTest)
        {
            auto playerSid = m_service.ResolveIdentity(L"6615IvanDimitrov89.EnergyPlayer_1gdjqnh0agk8c").sid;
            auto player = std::find_if(m_entries.begin(), m_entries.end(), [&](auto const& app) {
                return app.sid == playerSid;
            });
            SmokeSucceeded = warnings.empty() && m_list.Items().Size() > 0 && player != m_entries.end() &&
                player->inboundKnown && player->inboundLayers == 3;
            std::wstring report = SmokeSucceeded ? L"PASS: " : L"FAIL: ";
            report += L"WinUI rendered " + std::to_wstring(m_list.Items().Size()) + L" app rows.\n";
            report += L"Energy Player discovered: " + std::to_wstring(player != m_entries.end()) + L"\n";
            if (player != m_entries.end()) report += L"Inbound known: " + std::to_wstring(player->inboundKnown) +
                L"; IPv4/IPv6 layer mask: " + std::to_wstring(player->inboundLayers) + L"\n";
            for (auto const& warning : warnings) report += warning + L"\n";
            WriteSmokeReport(report);
            m_window.Close();
        }
    }

    // Store screenshots: the visible window (caption included) is exactly 2560 x 1440 physical
    // pixels, a size Partner Center accepts, with square corners so nothing is cut off.
    static constexpr int ScreenshotWidth = 2560, ScreenshotHeight = 1440;
    void SizeForStoreScreenshots(HWND hwnd)
    {
        DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DONOTROUND;
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
        m_window.AppWindow().MoveAndResize(Windows::Graphics::RectInt32{0, 0, ScreenshotWidth, ScreenshotHeight});
        RECT window{}, frame{};
        GetWindowRect(hwnd, &window);
        if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) return;
        // Grow the outer bounds by the invisible resize borders so the visible frame has the exact size.
        auto left = frame.left - window.left, top = frame.top - window.top;
        auto right = window.right - frame.right, bottom = window.bottom - frame.bottom;
        m_window.AppWindow().MoveAndResize(Windows::Graphics::RectInt32{
            -left, -top, ScreenshotWidth + left + right, ScreenshotHeight + top + bottom});
    }

    IAsyncAction SaveWindowPng(std::filesystem::path path)
    {
        auto lifetime = get_strong();
        HWND hwnd{};
        check_hresult(m_window.as<IWindowNative>()->get_WindowHandle(&hwnd));
        RECT window{}, frame{};
        GetWindowRect(hwnd, &window);
        check_hresult(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)));
        int fullWidth = window.right - window.left, fullHeight = window.bottom - window.top;
        int width = frame.right - frame.left, height = frame.bottom - frame.top;
        int offsetX = frame.left - window.left, offsetY = frame.top - window.top;
        // PrintWindow waits for this window's UI thread to render: call it from another thread.
        apartment_context ui;
        co_await resume_background();
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = fullWidth;
        info.bmiHeader.biHeight = -fullHeight; // top-down rows
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits{};
        HDC screen = GetDC(nullptr);
        HDC memory = CreateCompatibleDC(screen);
        HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        auto previous = SelectObject(memory, bitmap);
        // PW_RENDERFULLCONTENT captures the DirectComposition content, dialogs included.
        bool printed = bitmap && PrintWindow(hwnd, memory, 0x00000002);
        std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
        if (printed)
            for (int y = 0; y < height; ++y)
                memcpy(pixels.data() + static_cast<size_t>(y) * width * 4,
                    static_cast<uint8_t const*>(bits) + (static_cast<size_t>(y + offsetY) * fullWidth + offsetX) * 4,
                    static_cast<size_t>(width) * 4);
        SelectObject(memory, previous);
        if (bitmap) DeleteObject(bitmap);
        DeleteDC(memory);
        ReleaseDC(nullptr, screen);
        co_await ui;
        if (!printed) throw std::runtime_error("PrintWindow failed");
        for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
        Windows::Storage::Streams::InMemoryRandomAccessStream stream;
        auto encoder = co_await Windows::Graphics::Imaging::BitmapEncoder::CreateAsync(
            Windows::Graphics::Imaging::BitmapEncoder::PngEncoderId(), stream);
        encoder.SetPixelData(Windows::Graphics::Imaging::BitmapPixelFormat::Bgra8,
            Windows::Graphics::Imaging::BitmapAlphaMode::Ignore, width, height, 96, 96, pixels);
        co_await encoder.FlushAsync();
        Windows::Storage::Streams::DataReader reader(stream.GetInputStreamAt(0));
        co_await reader.LoadAsync(static_cast<uint32_t>(stream.Size()));
        std::vector<uint8_t> png(static_cast<size_t>(stream.Size()));
        reader.ReadBytes(png);
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<char const*>(png.data()), static_cast<std::streamsize>(png.size()));
        if (!file) throw std::runtime_error("Could not write screenshot");
    }

    fire_and_forget CaptureStoreScreenshots()
    {
        auto lifetime = get_strong();
        auto previousPreference = i18n::Preference();
        std::wstring report;
        auto output = DiagnosticDirectory() / L"StoreScreenshots";
        auto log = [&](std::wstring const& line) {
            report += line + L"\n";
            std::ofstream(DiagnosticDirectory() / L"store-screenshots.txt") << to_string(hstring(report));
        };
        log(L"START");
        try
        {
            apartment_context ui;
            auto settle = [&](int ms) -> IAsyncAction { co_await resume_after(std::chrono::milliseconds(ms)); co_await ui; };
            for (auto const& language : i18n::Languages())
            {
                i18n::SetLanguage(language.tag, false); // Never change the user's saved preference.
                auto folder = output / std::wstring(language.tag);
                m_settingsPage = false;
                BuildUI();
                // Neutral views only: built-in Windows apps, Energy Media Player, and Settings.
                m_filter.SelectedIndex(0);
                m_search.Text(L"Microsoft.Windows"); Render();
                co_await settle(900);
                co_await SaveWindowPng(folder / L"01-windows-apps.png");
                m_search.Text(L"Energy"); Render();
                co_await settle(600);
                co_await SaveWindowPng(folder / L"02-energy-player.png");
                m_search.Text(L"");
                m_nav.SelectedItem(m_settingsItem);
                co_await settle(900);
                co_await SaveWindowPng(folder / L"03-settings.png");
                log(L"PASS: " + std::wstring(language.tag));
            }
            SmokeSucceeded = true;
        }
        catch (...) { log(L"FAIL: " + std::wstring(ErrorText())); }
        i18n::SetLanguage(previousPreference, false);
        m_settingsPage = false;
        log(L"Output: " + output.wstring());
        m_window.Close();
    }

    fire_and_forget VerifyLocalization()
    {
        auto lifetime = get_strong();
        auto previousPreference = i18n::Preference();
        std::wstring report;
        try
        {
            apartment_context ui;
            if (!m_warnings.empty()) throw std::runtime_error("Windows policy warnings during localization UI test");
            auto expectedRows = m_list.Items().Size();
            for (auto const& language : i18n::Languages())
            {
                i18n::SetLanguage(language.tag, false); // Never change the user's saved preference during tests.
                BuildUI();
                // Let WinUI realize virtualized rows and finish their entrance
                // transitions before checking or capturing the translated view.
                co_await resume_after(std::chrono::milliseconds(500));
                co_await ui;
                auto root = m_window.Content().as<FrameworkElement>();
                root.UpdateLayout();
                auto direction = language.rightToLeft ? FlowDirection::RightToLeft : FlowDirection::LeftToRight;
                if (root.FlowDirection() != direction || root.Language() != language.tag || m_window.Title() != T("Title") ||
                    unbox_value<hstring>(m_refresh.Content()) != T("Refresh") || m_list.Items().Size() != expectedRows)
                    throw std::runtime_error("Localized UI content or direction did not match the selected language");
                if (m_list.ActualHeight() < 100) throw std::runtime_error("Translated header squeezed the app list out of view");
                if (expectedRows && m_list.Items().GetAt(0).as<ListViewItem>().ActualHeight() <= 0)
                    throw std::runtime_error("App list rows were not realized in the localized view");

                if (language.tag == L"en-US" || language.tag == L"ar-SA" || language.tag == L"de-DE" ||
                    language.tag == L"hi-IN" || language.tag == L"zh-CN" || language.tag == L"ko-KR" ||
                    language.tag == L"ja-JP" || language.tag == L"bg-BG")
                {
                    Microsoft::UI::Xaml::Media::Imaging::RenderTargetBitmap bitmap;
                    co_await bitmap.RenderAsync(root);
                    auto pixels = co_await bitmap.GetPixelsAsync();
                    std::vector<uint8_t> bytes(pixels.Length());
                    Windows::Storage::Streams::DataReader::FromBuffer(pixels).ReadBytes(bytes);
                    Windows::Storage::Streams::InMemoryRandomAccessStream stream;
                    auto encoder = co_await Windows::Graphics::Imaging::BitmapEncoder::CreateAsync(
                        Windows::Graphics::Imaging::BitmapEncoder::PngEncoderId(), stream);
                    encoder.SetPixelData(Windows::Graphics::Imaging::BitmapPixelFormat::Bgra8,
                        Windows::Graphics::Imaging::BitmapAlphaMode::Premultiplied, bitmap.PixelWidth(), bitmap.PixelHeight(), 96, 96, bytes);
                    co_await encoder.FlushAsync();
                    Windows::Storage::Streams::DataReader reader(stream.GetInputStreamAt(0));
                    co_await reader.LoadAsync(static_cast<uint32_t>(stream.Size()));
                    std::vector<uint8_t> png(static_cast<size_t>(stream.Size()));
                    reader.ReadBytes(png);
                    std::ofstream file(DiagnosticDirectory() / (L"locale-" + std::wstring(language.tag) + L".png"), std::ios::binary);
                    file.write(reinterpret_cast<char const*>(png.data()), static_cast<std::streamsize>(png.size()));
                    if (!file || !bitmap.PixelWidth() || !bitmap.PixelHeight()) throw std::runtime_error("Localized UI capture failed");
                }
                report += L"PASS: " + std::wstring(language.tag) + L" translated UI, app rows, locale and layout direction\n";
            }
            SmokeSucceeded = true;
        }
        catch (...) { report += L"FAIL: " + std::wstring(ErrorText()) + L"\n"; }
        i18n::SetLanguage(previousPreference, false);
        WriteSmokeReport(report);
        m_window.Close();
    }

    fire_and_forget Change(loopback::AppEntry entry, bool inbound, bool enabled)
    {
        if (m_busy || SmokeTest) co_return;
        auto lifetime = get_strong();
        Busy(true, T("Applying"));
        apartment_context ui;
        hstring error;
        std::vector<loopback::AppEntry> entries;
        std::vector<std::wstring> warnings;
        bool applied{};
        co_await resume_background();
        try
        {
            if (inbound) m_service.SetInbound(entry.sid, enabled);
            else m_service.SetOutbound(entry.sid, enabled);
            applied = true;
            entries = m_service.Enumerate(&warnings);
        }
        catch (...) { error = ErrorText(); }
        co_await ui;
        if (m_closed) co_return;
        Busy(false);
        if (error.empty())
        {
            m_entries = std::move(entries);
            m_warnings = warnings;
            MergeManual();
            Render();
            m_message.Severity(InfoBarSeverity::Success);
            m_message.Title(enabled ? T("Enabled") : T("Removed"));
            m_message.Message(D(entry.name) + L" · " + (inbound ? T("Inbound") + L" IPv4 + IPv6" : T("Outbound")) + L" · " + T("Saved"));
            m_message.IsOpen(true);
            UpdateMessageVisibility();
            ShowWarnings(warnings);
        }
        else
        {
            // Restore the last known controls. A failed refresh must not claim policy was rolled back.
            Render();
            Failure(error);
            m_status.Text(applied ? T("VerificationFailed") : T("ChangeFailed"));
        }
    }

    void Render()
    {
        if (!m_list || !m_search || !m_filter || m_closed) return;
        m_list.Items().Clear();
        auto search = Lower(std::wstring(m_search.Text()));
        auto mode = m_filter.SelectedIndex();
        size_t outbound{}, inbound{}, visible{};
        for (auto const& entry : m_entries)
        {
            // Containers without a registered package or profile are not shown, unless added manually.
            if (entry.name == L"Unregistered app container" && std::none_of(m_manual.begin(), m_manual.end(),
                [&](auto const& manual) { return manual.sid == entry.sid; })) continue;
            outbound += entry.outbound ? 1 : 0;
            inbound += entry.inboundLayers == 3 ? 1 : 0;
            if (mode == 1 && !entry.outbound && !entry.inboundLayers) continue;
            if (mode == 2 && !entry.outbound) continue;
            if (mode == 3 && !entry.inboundLayers) continue;
            if (!search.empty() && Lower(entry.name + L" " + entry.containerName + L" " + entry.sid).find(search) == std::wstring::npos) continue;
            ++visible;

            Grid row;
            row.Padding(Thickness{12, 14, 12, 14});
            row.ColumnSpacing(0);
            Column(row, 1, GridUnitType::Star);
            Column(row, 150, GridUnitType::Pixel);
            Column(row, 150, GridUnitType::Pixel);
            StackPanel identity;
            identity.Spacing(4);
            identity.Margin(Thickness{0, 0, 16, 0});
            auto name = Label(D(entry.name), 15);
            name.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            name.TextTrimming(TextTrimming::CharacterEllipsis);
            identity.Children().Append(name);
            auto package = Label(entry.containerName.empty() ? entry.sid : entry.containerName, 11);
            package.FlowDirection(FlowDirection::LeftToRight);
            package.TextAlignment(i18n::RightToLeft() ? TextAlignment::Right : TextAlignment::Left);
            package.Foreground(ColorBrush(157, 174, 194));
            package.TextTrimming(TextTrimming::CharacterEllipsis);
            identity.Children().Append(package);
            ToolTipService::SetToolTip(identity, box_value(hstring(entry.sid + L"\n" + entry.description)));
            MenuFlyout menu;
            MenuFlyoutItem copy;
            copy.Text(T("CopySid"));
            copy.Click([this, sid = entry.sid](auto&&, auto&&) {
                try {
                Windows::ApplicationModel::DataTransfer::DataPackage data;
                data.SetText(sid);
                Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(data);
                } catch (...) { Failure(ErrorText()); }
            });
            menu.Items().Append(copy);
            identity.ContextFlyout(menu);
            Place(row, identity, 0);

            ToggleSwitch outgoing;
            outgoing.IsOn(entry.outbound);
            outgoing.OnContent(box_value(T("On")));
            outgoing.OffContent(box_value(T("Off")));
            outgoing.IsEnabled(entry.outboundKnown);
            if (!entry.outboundKnown) outgoing.OffContent(box_value(T("Unknown")));
            outgoing.MinWidth(0);
            outgoing.VerticalAlignment(VerticalAlignment::Center);
            Automation::AutomationProperties::SetName(outgoing, D(entry.name) + L": " + T("OutboundTooltip"));
            ToolTipService::SetToolTip(outgoing, box_value(T("OutboundTooltip")));
            outgoing.Toggled([this, entry](auto const& sender, auto&&) {
                if (!m_busy) Change(entry, false, sender.template as<ToggleSwitch>().IsOn());
            });
            Place(row, outgoing, 0, 1);

            StackPanel incomingPanel;
            incomingPanel.VerticalAlignment(VerticalAlignment::Center);
            ToggleSwitch incoming;
            incoming.IsOn(entry.inboundLayers == 3);
            incoming.OnContent(box_value(T("On")));
            incoming.OffContent(box_value(T("Off")));
            incoming.IsEnabled(entry.inboundKnown);
            if (!entry.inboundKnown) incoming.OffContent(box_value(T("Unknown")));
            incoming.MinWidth(0);
            Automation::AutomationProperties::SetName(incoming, D(entry.name) + L": " + T("InboundTooltip") + L" IPv4 + IPv6");
            ToolTipService::SetToolTip(incoming, box_value(T("InboundTooltip")));
            incoming.Toggled([this, entry](auto const& sender, auto&&) {
                if (!m_busy) Change(entry, true, sender.template as<ToggleSwitch>().IsOn());
            });
            incomingPanel.Children().Append(incoming);
            if (entry.inboundLayers != 0 && entry.inboundLayers != 3)
            {
                auto partial = Label(T("Partial"), 10);
                partial.Foreground(ColorBrush(255, 198, 109));
                incomingPanel.Children().Append(partial);
                Button remove;
                remove.Content(box_value(T("RemovePartial")));
                remove.Click([this, entry](auto&&, auto&&) { Change(entry, true, false); });
                incomingPanel.Children().Append(remove);
            }
            Place(row, incomingPanel, 0, 2);
            ListViewItem item;
            item.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            item.Padding(Thickness{0});
            item.Content(row);
            m_list.Items().Append(item);
        }
        m_outboundSummary.Text(std::any_of(m_entries.begin(), m_entries.end(), [](auto const& app) { return !app.outboundKnown; }) ?
            T("Unavailable") : F("AppsCount", {i18n::Number(outbound)}));
        m_inboundSummary.Text(std::any_of(m_entries.begin(), m_entries.end(), [](auto const& app) { return !app.inboundKnown; }) ?
            T("Unavailable") : F("AppsCount", {i18n::Number(inbound)}));
        m_empty.Text(m_entries.empty() ? T("Empty") : T("NoMatches"));
        m_empty.Visibility(visible ? Visibility::Collapsed : Visibility::Visible);
        m_status.Text(F("ListStatus", {i18n::Number(visible), i18n::Number(m_entries.size())}));
    }

    XamlControlsXamlMetaDataProvider m_provider;
    Window m_window{nullptr};
    Grid m_toolbar{nullptr};
    ListView m_list{nullptr};
    TextBox m_search{nullptr};
    ComboBox m_filter{nullptr};
    ComboBox m_language{nullptr};
    Button m_refresh{nullptr};
    Button m_add{nullptr};
    ToggleSwitch m_autoApprove{nullptr}, m_allowExternal{nullptr};
    NavigationView m_nav{nullptr};
    NavigationViewItem m_homeItem{nullptr}, m_settingsItem{nullptr};
    bool m_settingsPage{};
    InfoBar m_message{nullptr};
    TextBlock m_empty{nullptr}, m_status{nullptr}, m_outboundSummary{nullptr}, m_inboundSummary{nullptr};
    ProgressBar m_progress{nullptr};
    loopback::Service m_service;
    std::shared_ptr<loopback::AppServiceBroker> m_broker;
    bool m_serviceApprovalActive{};
    std::vector<loopback::AppEntry> m_entries;
    std::vector<loopback::AppEntry> m_manual;
    std::vector<std::wstring> m_warnings;
    bool m_busy{}, m_closed{}, m_rebuilding{}, m_compact{};
};

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int)
{
    i18n::Initialize();
    LocalizationSmokeTest = std::wstring_view(arguments) == L"--smoke-test-localization";
    ReleaseSmokeTest = std::wstring_view(arguments) == L"--smoke-test-release";
    EnergySmokeTest = std::wstring_view(arguments) == L"--smoke-test-energy";
    {
        // Read the arguments as Windows splits them, so surrounding quotes or spaces do not matter.
        int count{};
        auto argv = CommandLineToArgvW(GetCommandLineW(), &count);
        for (int i = 1; argv && i < count; ++i)
            StoreScreenshots = StoreScreenshots || std::wstring_view(argv[i]) == L"--store-screenshots";
        if (argv) LocalFree(argv);
        if (StoreScreenshots)
            std::ofstream(ApplicationDirectory() / L"store-screenshots.txt") << "STARTING\n";
    }
    SmokeTest = ReleaseSmokeTest || LocalizationSmokeTest || EnergySmokeTest || StoreScreenshots || std::wstring_view(arguments) == L"--smoke-test";
    // A single elevated instance prevents our own outbound read/modify/write operations racing.
    HANDLE instance = CreateMutexW(nullptr, FALSE, SmokeTest ?
        L"Local\\LoopbackManager.Desktop.4f7a439d.SmokeTest" : L"Local\\LoopbackManager.Desktop.4f7a439d");
    if (!instance) return static_cast<int>(GetLastError());
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (SmokeTest || !ActivateRunningInstance())
            MessageBoxW(nullptr, T("AlreadyRunning").c_str(), T("Title").c_str(), MB_OK | MB_ICONINFORMATION);
        CloseHandle(instance);
        return 0;
    }
    // Packaged: hold the lock the App Service checks, so callers do not launch a second
    // instance while this one starts (see loopback::ipc::AcquireManagerLock).
    HANDLE managerLock = INVALID_HANDLE_VALUE;
    UINT32 packageNameLength{};
    if (!SmokeTest && GetCurrentPackageFullName(&packageNameLength, nullptr) != APPMODEL_ERROR_NO_PACKAGE)
    {
        try { managerLock = loopback::ipc::AcquireManagerLock(std::wstring(Windows::Storage::ApplicationData::Current().LocalFolder().Path())); }
        catch (...) {}
    }
    int result{};
    try
    {
        if (!loopback::Service::IsAdministrator()) throw hresult_access_denied(T("AdminRequired"));
        init_apartment(apartment_type::single_threaded);
        Application::Start([](auto&&) { make<App>(); });
    }
    catch (...)
    {
        auto error = ErrorText();
        if (SmokeTest) WriteSmokeReport(L"FAIL: " + std::wstring(error));
        else MessageBoxW(nullptr, error.c_str(), T("StartupFailed").c_str(), MB_OK | MB_ICONERROR);
        result = 1;
    }
    if (managerLock != INVALID_HANDLE_VALUE) CloseHandle(managerLock);
    CloseHandle(instance);
    if (SmokeTest) return SmokeSucceeded ? 0 : 1;
    return result;
}
