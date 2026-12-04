#include <windows.h>
#include <mfapi.h>
#include <shellapi.h>

#include "MainWindow.h"
#include "Ui.h"

namespace {

void EnableDpiAwareness() {
    using SetContext = BOOL(WINAPI*)(HANDLE);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const auto setContext = reinterpret_cast<SetContext>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (setContext != nullptr && setContext(reinterpret_cast<HANDLE>(-4))) {
        return;
    }
    SetProcessDPIAware();
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    EnableDpiAwareness();

    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(comResult)) {
        MessageBoxW(nullptr, lockking::ui::HResultMessage(comResult).c_str(),
            L"开锁哥17787860873", MB_OK | MB_ICONERROR);
        return 1;
    }

    const HRESULT mediaResult = MFStartup(MF_VERSION);
    if (FAILED(mediaResult)) {
        MessageBoxW(nullptr, lockking::ui::HResultMessage(mediaResult).c_str(),
            L"开锁哥17787860873", MB_OK | MB_ICONERROR);
        CoUninitialize();
        return 1;
    }

    int exitCode = 0;
    {
        lockking::MainWindow window;
        if (!window.Create(instance)) {
            MessageBoxW(nullptr, L"无法创建播放器主窗口。", L"开锁哥17787860873", MB_OK | MB_ICONERROR);
            exitCode = 1;
        } else {
            ShowWindow(window.Handle(), showCommand);
            UpdateWindow(window.Handle());
            window.ShowInitialPanels();
            int argumentCount = 0;
            LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
            if (arguments != nullptr) {
                std::vector<std::wstring> paths;
                for (int index = 1; index < argumentCount; ++index) {
                    paths.emplace_back(arguments[index]);
                }
                window.OpenFiles(paths);
                LocalFree(arguments);
            }

            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                if (window.PreTranslateMessage(message)) {
                    continue;
                }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            exitCode = static_cast<int>(message.wParam);
        }
    }

    MFShutdown();
    CoUninitialize();
    return exitCode;
}
