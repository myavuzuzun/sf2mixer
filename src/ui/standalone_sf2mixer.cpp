#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <memory>
#include "../dsp/SF2MixerDSP.hpp"
#include "SF2MixerUI.hpp"

static LRESULT CALLBACK ParentWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
    auto engine = std::make_unique<Fraudize::SF2MixerEngine>();

    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(WNDCLASSEXA);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = ParentWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = "SF2MixerStandaloneParent";
    RegisterClassExA(&wc);

    RECT rc = { 0, 0, Fraudize::SF2MixerUI::UI_WIDTH, Fraudize::SF2MixerUI::UI_HEIGHT };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX, FALSE);

    HWND hParent = CreateWindowExA(
        0,
        "SF2MixerStandaloneParent",
        "sf2mixer",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, nullptr
    );

    if (!hParent) return 1;

    Fraudize::SF2MixerUI ui(engine.get());
    ui.openWindow(hParent);

    ShowWindow(hParent, nCmdShow);
    UpdateWindow(hParent);

    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    return 0;
}

