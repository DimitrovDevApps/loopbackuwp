#include <Windows.h>
#include <shobjidl.h>
#include <iostream>

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) { std::wcerr << L"Usage: ActivatePackage <package-family!App> [arguments] [package-full-name-to-clear-debugger]\n"; return 2; }
    auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized)) return 3;
    if (argc == 3 && std::wstring_view(argv[1]) == L"--disable-debugging-only")
    {
        IPackageDebugSettings* settings{};
        auto reset = CoCreateInstance(CLSID_PackageDebugSettings, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&settings));
        if (SUCCEEDED(reset)) { reset = settings->DisableDebugging(argv[2]); settings->Release(); }
        CoUninitialize();
        std::wcout << L"DisableDebugging only HRESULT=0x" << std::hex << static_cast<unsigned long>(reset) << L'\n';
        return SUCCEEDED(reset) ? 0 : 1;
    }
    if (argc > 3)
    {
        IPackageDebugSettings* settings{};
        auto reset = CoCreateInstance(CLSID_PackageDebugSettings, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&settings));
        if (SUCCEEDED(reset)) { reset = settings->DisableDebugging(argv[3]); settings->Release(); }
        std::wcout << L"DisableDebugging HRESULT=0x" << std::hex << static_cast<unsigned long>(reset) << L'\n';
        if (FAILED(reset)) { CoUninitialize(); return 4; }
    }
    IApplicationActivationManager* manager{};
    auto result = CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&manager));
    DWORD processId{};
    if (SUCCEEDED(result))
    {
        CoAllowSetForegroundWindow(manager, nullptr);
        result = manager->ActivateApplication(argv[1], argc > 2 ? argv[2] : L"", AO_NOSPLASHSCREEN, &processId);
        manager->Release();
    }
    CoUninitialize();
    std::wcout << L"ActivateApplication HRESULT=0x" << std::hex << static_cast<unsigned long>(result)
        << L" PID=" << std::dec << processId << L'\n';
    return SUCCEEDED(result) ? 0 : 1;
}
