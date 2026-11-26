#pragma once

#if defined(_WIN32)
#include <commdlg.h>
#include <shellapi.h>
#include "../common/Direct2DTheme.hpp"
#include "../dsp/SF2MixerDSP.hpp"
#include <mutex>
#include <vector>
#include <string>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Fraudize {

class SF2MixerUI {
public:
    static constexpr int UI_WIDTH = 440;
    static constexpr int UI_HEIGHT = 392;

    using ParamChangedCallback = void (*)(void* userData, int paramId, float value);

    SF2MixerUI(SF2MixerEngine* eng, ParamChangedCallback cb = nullptr, void* cbUser = nullptr)
        : engine(eng), onParamCb(cb), onParamUser(cbUser) {
        initLayout();
        initDirect2D();
    }

    ~SF2MixerUI() {
        closeWindow();
        cleanupDirect2D();
    }

    void setParamCallback(ParamChangedCallback cb, void* cbUser) {
        onParamCb = cb;
        onParamUser = cbUser;
    }

    bool openWindow(void* parentWin) {
        closeWindow();
        parentHWnd = static_cast<HWND>(parentWin);

        HINSTANCE hInstance = getModuleInstance();
        registerWindowClass();

        hWnd = CreateWindowExA(
            0,
            "SF2MixerFraudizeWindow",
            "",
            WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
            0, 0, UI_WIDTH, UI_HEIGHT,
            parentHWnd,
            nullptr,
            hInstance,
            this
        );

        if (!hWnd) return false;

        SetWindowLongPtr(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        DragAcceptFiles(hWnd, TRUE);
        createDeviceResources();
        ShowWindow(hWnd, SW_SHOW);
        UpdateWindow(hWnd);

        SetTimer(hWnd, TIMER_ID, 33, nullptr);
        return true;
    }

    void closeWindow() {
        if (hWnd) {
            KillTimer(hWnd, TIMER_ID);
            DestroyWindow(hWnd);
            hWnd = nullptr;
        }
        discardDeviceResources();
    }

    HWND getHWnd() const { return hWnd; }

private:
    static constexpr UINT_PTR TIMER_ID = 5002;

    // Header SoundFont A & B selector geometry
    static constexpr float ROW_A_Y = 10.0f;
    static constexpr float ROW_B_Y = 46.0f;
    static constexpr float ROW_H = 28.0f;

    static constexpr float FILE_X = 14.0f;
    static constexpr float FILE_W = 148.0f;
    static constexpr float PATCH_X = 168.0f;
    static constexpr float PATCH_W = 258.0f;
    static constexpr float ARROW_W = 28.0f;

    // Mode bar geometry (top of main recessed card)
    static constexpr float MODE_X = 26.0f;
    static constexpr float MODE_Y = 104.0f;
    static constexpr float MODE_W = 388.0f;
    static constexpr float MODE_H = 22.0f;

    // Hover zones:
    // 0 = none
    // 1 = file A, 2 = patch A <, 3 = patch A center, 4 = patch A >
    // 5 = file B, 6 = patch B <, 7 = patch B center, 8 = patch B >
    int hoverZone = 0;
    int hoverModeBtn = -1;

    SF2MixerEngine* engine = nullptr;
    ParamChangedCallback onParamCb = nullptr;
    void* onParamUser = nullptr;

    HWND parentHWnd = nullptr;
    HWND hWnd = nullptr;

    ID2D1Factory* pD2DFactory = nullptr;
    IDWriteFactory* pDWriteFactory = nullptr;
    ID2D1HwndRenderTarget* pRenderTarget = nullptr;
    ID2D1SolidColorBrush* pSolidBrush = nullptr;

    IDWriteTextFormat* pFormatPreset = nullptr;
    IDWriteTextFormat* pFormatChevron = nullptr;
    IDWriteTextFormat* pFormatFile = nullptr;
    IDWriteTextFormat* pFormatMicro = nullptr;
    IDWriteTextFormat* pFormatLabelLeft = nullptr;
    IDWriteTextFormat* pFormatValueRight = nullptr;

    std::vector<SliderWidget> sliders;

    int activeSliderId = -1;
    int hoverSliderId = -1;
    bool trackingMouseLeave = false;
    bool fineDragActive = false;
    int dragStartX = 0;
    float dragStartVal = 0.0f;

    std::mutex renderMutex;

    static std::wstring utf8ToWide(const std::string& s) {
        if (s.empty()) return L"";
        int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
        if (needed <= 0) {
            return std::wstring(s.begin(), s.end());
        }
        std::wstring out(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], needed);
        return out;
    }

    void registerWindowClass() {
        HINSTANCE hInstance = getModuleInstance();
        WNDCLASSEXA existing = {};
        existing.cbSize = sizeof(WNDCLASSEXA);
        if (!GetClassInfoExA(hInstance, "SF2MixerFraudizeWindow", &existing)) {
            WNDCLASSEXA wc = {};
            wc.cbSize = sizeof(WNDCLASSEXA);
            wc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc = WndProcStatic;
            wc.hInstance = hInstance;
            wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
            wc.lpszClassName = "SF2MixerFraudizeWindow";
            RegisterClassExA(&wc);
        }
    }

    HINSTANCE getModuleInstance() const {
        HMODULE hModule = nullptr;
        GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&SF2MixerUI::WndProcStatic),
            &hModule
        );
        return hModule ? hModule : GetModuleHandle(nullptr);
    }

    static LRESULT CALLBACK WndProcStatic(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
        SF2MixerUI* pThis = reinterpret_cast<SF2MixerUI*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
        if (uMsg == WM_NCCREATE) {
            CREATESTRUCTA* cs = reinterpret_cast<CREATESTRUCTA*>(lParam);
            pThis = reinterpret_cast<SF2MixerUI*>(cs->lpCreateParams);
            SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pThis));
        }
        return pThis ? pThis->handleMessage(hwnd, uMsg, wParam, lParam) : DefWindowProcA(hwnd, uMsg, wParam, lParam);
    }

    LRESULT handleMessage(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
        switch (uMsg) {
            case WM_PAINT: {
                PAINTSTRUCT ps;
                BeginPaint(hwnd, &ps);
                render();
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_ERASEBKGND:
                return 1;
            case WM_TIMER:
                if (wParam == TIMER_ID && engine && engine->isUiDirty()) {
                    engine->clearUiDirty();
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_DROPFILES: {
                HDROP hDrop = reinterpret_cast<HDROP>(wParam);
                char filePath[MAX_PATH] = {};
                if (DragQueryFileA(hDrop, 0, filePath, MAX_PATH) > 0 && engine) {
                    POINT pt{};
                    DragQueryPoint(hDrop, &pt);
                    int targetSlot = (pt.y >= static_cast<LONG>(ROW_B_Y - 4.0f)) ? SLOT_B : SLOT_A;
                    engine->loadSoundFont(targetSlot, filePath);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                DragFinish(hDrop);
                return 0;
            }
            case WM_LBUTTONDOWN: {
                int mx = GET_X_LPARAM(lParam);
                int my = GET_Y_LPARAM(lParam);
                bool shift = (wParam & MK_SHIFT) != 0;
                onMouseDown(mx, my, false, shift);
                return 0;
            }
            case WM_CAPTURECHANGED:
                if (activeSliderId >= 0) {
                    activeSliderId = -1;
                    fineDragActive = false;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_LBUTTONDBLCLK: {
                int mx = GET_X_LPARAM(lParam);
                int my = GET_Y_LPARAM(lParam);
                bool shift = (wParam & MK_SHIFT) != 0;
                onMouseDown(mx, my, true, shift);
                return 0;
            }
            case WM_MOUSEMOVE: {
                int mx = GET_X_LPARAM(lParam);
                int my = GET_Y_LPARAM(lParam);
                bool shift = (wParam & MK_SHIFT) != 0;
                if (!trackingMouseLeave) {
                    TRACKMOUSEEVENT tme = {};
                    tme.cbSize = sizeof(TRACKMOUSEEVENT);
                    tme.dwFlags = TME_LEAVE;
                    tme.hwndTrack = hwnd;
                    TrackMouseEvent(&tme);
                    trackingMouseLeave = true;
                }
                onMouseMove(mx, my, shift);
                return 0;
            }
            case WM_MOUSELEAVE:
                trackingMouseLeave = false;
                if (hoverSliderId != -1 || hoverZone != 0 || hoverModeBtn != -1) {
                    hoverSliderId = -1;
                    hoverZone = 0;
                    hoverModeBtn = -1;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_LBUTTONUP:
                ReleaseCapture();
                if (activeSliderId >= 0) {
                    activeSliderId = -1;
                    fineDragActive = false;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_MOUSEWHEEL: {
                POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                ScreenToClient(hwnd, &pt);
                int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                bool shift = (GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) != 0;
                onMouseWheel(pt.x, pt.y, delta, shift);
                return 0;
            }
            case WM_DESTROY:
                discardDeviceResources();
                return 0;
        }
        return DefWindowProcA(hwnd, uMsg, wParam, lParam);
    }

    void notifyParam(int id, float val) {
        if (!engine) return;
        engine->setParam(id, val);
        if (onParamCb) {
            onParamCb(onParamUser, id, val);
        }
    }

    int hitTestHeaderZone(int mx, int my) const {
        auto checkRow = [&](float ry, int baseZone) -> int {
            if (my < ry || my > ry + ROW_H) return 0;
            if (mx >= FILE_X && mx <= FILE_X + FILE_W) return baseZone;
            if (mx >= PATCH_X && mx <= PATCH_X + PATCH_W) {
                if (mx < PATCH_X + ARROW_W) return baseZone + 1;
                if (mx > PATCH_X + PATCH_W - ARROW_W) return baseZone + 3;
                return baseZone + 2;
            }
            return 0;
        };
        int z = checkRow(ROW_A_Y, 1);
        if (z > 0) return z;
        return checkRow(ROW_B_Y, 5);
    }

    int hitTestModeBtn(int mx, int my) const {
        if (mx < MODE_X || mx > MODE_X + MODE_W || my < MODE_Y || my > MODE_Y + MODE_H) return -1;
        float rel = (static_cast<float>(mx) - MODE_X) / (MODE_W / 3.0f);
        return std::clamp(static_cast<int>(rel), 0, 2);
    }

    int hitTestSlider(int mx, int my) const {
        for (const auto& s : sliders) {
            if (mx >= s.x - 14.0f && mx <= s.x + s.w + 14.0f &&
                my >= s.y - 17.0f && my <= s.y + s.h + 13.0f) {
                return s.paramId;
            }
        }
        return -1;
    }

    const SliderWidget* findSlider(int paramId) const {
        for (const auto& s : sliders) {
            if (s.paramId == paramId) return &s;
        }
        return nullptr;
    }

    static float getDefaultParam(int id) {
        if (id == PARAM_WARP) return 0.55f;
        if (id == PARAM_MODE) return 0.00f;
        return 0.50f;
    }

    static const wchar_t* getSliderTitle(int id) {
        switch (id) {
            case PARAM_MORPH:   return L"MORPH  A \u2194 B";
            case PARAM_WARP:    return L"WARP";
            case PARAM_EVOLVE:  return L"EVOLVE";
            case PARAM_TUNE_B:  return L"TUNE B";
            case PARAM_FORMANT: return L"FORMANT";
            case PARAM_STRETCH: return L"STRETCH";
            default: return L"";
        }
    }

    void openFileDialog(int slot) {
        if (!engine || !hWnd) return;
        char szFile[MAX_PATH] = "";
        OPENFILENAMEA ofn = {};
        ofn.lStructSize = sizeof(OPENFILENAMEA);
        ofn.hwndOwner = hWnd;
        ofn.lpstrFilter = "SoundFont Files (*.sf2)\0*.sf2\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = szFile;
        ofn.nMaxFile = sizeof(szFile);
        ofn.lpstrTitle = (slot == SLOT_A) ? "Select SoundFont A (.sf2)" : "Select SoundFont B (.sf2)";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        if (GetOpenFileNameA(&ofn)) {
            engine->loadSoundFont(slot, szFile);
            InvalidateRect(hWnd, nullptr, FALSE);
        }
    }

    void openPatchMenu(int slot, float anchorY) {
        if (!engine || !hWnd || !engine->isLoaded(slot)) return;
        int total = engine->getNumPresets(slot);
        if (total <= 0) return;

        HMENU hMenu = CreatePopupMenu();
        if (!hMenu) return;

        int current = engine->getCurrentPreset(slot);

        if (total <= 30) {
            for (int i = 0; i < total; ++i) {
                std::string name = engine->getPresetName(slot, i);
                char itemText[128];
                std::snprintf(itemText, sizeof(itemText), "%03d: %s", i, name.c_str());
                UINT flags = MF_STRING | (i == current ? MF_CHECKED : 0);
                AppendMenuA(hMenu, flags, i + 1, itemText);
            }
        } else {
            int groupSize = 20;
            int numGroups = (total + groupSize - 1) / groupSize;
            for (int g = 0; g < numGroups; ++g) {
                int start = g * groupSize;
                int end = std::min(start + groupSize - 1, total - 1);

                HMENU hSub = CreatePopupMenu();
                char groupTitle[128];
                std::snprintf(groupTitle, sizeof(groupTitle), "[%03d - %03d] %s...",
                              start, end, engine->getPresetName(slot, start).c_str());

                for (int i = start; i <= end; ++i) {
                    std::string name = engine->getPresetName(slot, i);
                    char itemText[128];
                    std::snprintf(itemText, sizeof(itemText), "%03d: %s", i, name.c_str());
                    UINT flags = MF_STRING | (i == current ? MF_CHECKED : 0);
                    AppendMenuA(hSub, flags, i + 1, itemText);
                }
                AppendMenuA(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hSub), groupTitle);
            }
        }

        POINT pt = { static_cast<LONG>(PATCH_X), static_cast<LONG>(anchorY + ROW_H) };
        ClientToScreen(hWnd, &pt);

        int selectedId = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, hWnd, nullptr);
        DestroyMenu(hMenu);

        if (selectedId > 0 && selectedId <= total) {
            engine->setPresetIndex(slot, selectedId - 1);
            InvalidateRect(hWnd, nullptr, FALSE);
        }
    }

    void onMouseDown(int mx, int my, bool isDoubleClick, bool isShift) {
        if (!engine) return;

        int zone = hitTestHeaderZone(mx, my);
        if (zone > 0 && !isDoubleClick) {
            int slot = (zone >= 5) ? SLOT_B : SLOT_A;
            int local = (zone >= 5) ? (zone - 4) : zone; // 1: file, 2: <, 3: center, 4: >
            float ry = (slot == SLOT_A) ? ROW_A_Y : ROW_B_Y;

            if (local == 1) {
                openFileDialog(slot);
                return;
            }
            int n = engine->getNumPresets(slot);
            if (n > 0) {
                if (local == 2) {
                    int p = engine->getCurrentPreset(slot) - 1;
                    if (p < 0) p = n - 1;
                    engine->setPresetIndex(slot, p);
                    InvalidateRect(hWnd, nullptr, FALSE);
                } else if (local == 4) {
                    int p = (engine->getCurrentPreset(slot) + 1) % n;
                    engine->setPresetIndex(slot, p);
                    InvalidateRect(hWnd, nullptr, FALSE);
                } else {
                    openPatchMenu(slot, ry);
                }
            } else if (local == 3) {
                openFileDialog(slot);
            }
            return;
        }

        int modeBtn = hitTestModeBtn(mx, my);
        if (modeBtn >= 0 && !isDoubleClick) {
            notifyParam(PARAM_MODE, static_cast<float>(modeBtn) * 0.5f);
            InvalidateRect(hWnd, nullptr, FALSE);
            return;
        }

        int sid = hitTestSlider(mx, my);
        if (sid >= 0) {
            const SliderWidget* s = findSlider(sid);
            if (!s) return;
            if (isDoubleClick) {
                notifyParam(sid, getDefaultParam(sid));
                InvalidateRect(hWnd, nullptr, FALSE);
                return;
            }
            activeSliderId = sid;
            SetCapture(hWnd);
            fineDragActive = isShift;
            dragStartX = mx;
            if (isShift) {
                dragStartVal = engine->getParam(sid);
            } else {
                float newVal = std::clamp((static_cast<float>(mx) - s->x) / s->w, 0.0f, 1.0f);
                dragStartVal = newVal;
                notifyParam(sid, newVal);
            }
            InvalidateRect(hWnd, nullptr, FALSE);
        }
    }

    void onMouseMove(int mx, int my, bool isShift) {
        if (!engine) return;

        if (activeSliderId >= 0) {
            const SliderWidget* s = findSlider(activeSliderId);
            if (!s) return;
            float newVal;
            if (isShift || fineDragActive) {
                if (!fineDragActive) {
                    fineDragActive = true;
                    dragStartX = mx;
                    dragStartVal = engine->getParam(activeSliderId);
                }
                float delta = static_cast<float>(mx - dragStartX) / (s->w * 8.0f);
                newVal = std::clamp(dragStartVal + delta, 0.0f, 1.0f);
            } else {
                newVal = std::clamp((static_cast<float>(mx) - s->x) / s->w, 0.0f, 1.0f);
            }
            notifyParam(activeSliderId, newVal);
            InvalidateRect(hWnd, nullptr, FALSE);
            return;
        }

        int newHoverSlider = hitTestSlider(mx, my);
        int newHoverZone = hitTestHeaderZone(mx, my);
        int newHoverMode = hitTestModeBtn(mx, my);
        if (newHoverSlider != hoverSliderId || newHoverZone != hoverZone || newHoverMode != hoverModeBtn) {
            hoverSliderId = newHoverSlider;
            hoverZone = newHoverZone;
            hoverModeBtn = newHoverMode;
            InvalidateRect(hWnd, nullptr, FALSE);
        }
    }

    void onMouseWheel(int mx, int my, int delta, bool isShift) {
        if (!engine) return;
        int modeBtn = hitTestModeBtn(mx, my);
        if (modeBtn >= 0) {
            int curMode = (engine->getParam(PARAM_MODE) < 0.25f) ? 0 : (engine->getParam(PARAM_MODE) < 0.75f ? 1 : 2);
            int nextMode = std::clamp(curMode + (delta < 0 ? 1 : -1), 0, 2);
            notifyParam(PARAM_MODE, static_cast<float>(nextMode) * 0.5f);
            InvalidateRect(hWnd, nullptr, FALSE);
            return;
        }
        int sid = hitTestSlider(mx, my);
        if (sid >= 0) {
            float dir = (delta > 0) ? 1.0f : -1.0f;
            float step;
            if (sid == PARAM_TUNE_B) {
                step = dir * (isShift ? (0.1f / 48.0f) : (1.0f / 48.0f));
            } else if (sid == PARAM_FORMANT) {
                step = dir * (isShift ? (0.1f / 24.0f) : (1.0f / 24.0f));
            } else {
                step = dir * (isShift ? 0.004f : 0.025f);
            }
            float cur = engine->getParam(sid);
            notifyParam(sid, std::clamp(cur + step, 0.0f, 1.0f));
            InvalidateRect(hWnd, nullptr, FALSE);
            return;
        }
        int zone = hitTestHeaderZone(mx, my);
        if (zone == 2 || zone == 3 || zone == 4 || zone == 6 || zone == 7 || zone == 8) {
            int slot = (zone >= 5) ? SLOT_B : SLOT_A;
            int n = engine->getNumPresets(slot);
            if (n > 0) {
                int cur = engine->getCurrentPreset(slot);
                int next = (delta < 0) ? ((cur + 1) % n) : ((cur - 1 + n) % n);
                engine->setPresetIndex(slot, next);
                InvalidateRect(hWnd, nullptr, FALSE);
            }
        }
    }

    void initLayout() {
        sliders.clear();
        sliders.push_back({ PARAM_MORPH,   26.0f, 152.0f, 388.0f, 8.0f });
        sliders.push_back({ PARAM_WARP,    26.0f, 192.0f, 388.0f, 8.0f });
        sliders.push_back({ PARAM_EVOLVE,  26.0f, 232.0f, 388.0f, 8.0f });
        sliders.push_back({ PARAM_TUNE_B,  26.0f, 272.0f, 388.0f, 8.0f });
        sliders.push_back({ PARAM_FORMANT, 26.0f, 312.0f, 388.0f, 8.0f });
        sliders.push_back({ PARAM_STRETCH, 26.0f, 352.0f, 388.0f, 8.0f });
    }

    void initDirect2D() {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &pD2DFactory);
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&pDWriteFactory));
        UITheme::initTextFormats(pDWriteFactory, &pFormatPreset, &pFormatChevron);

        if (pDWriteFactory) {
            auto makeFmt = [&](float size, DWRITE_TEXT_ALIGNMENT align, IDWriteTextFormat** ppFmt) {
                pDWriteFactory->CreateTextFormat(
                    L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", ppFmt
                );
                if (*ppFmt) {
                    (*ppFmt)->SetTextAlignment(align);
                    (*ppFmt)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    (*ppFmt)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                    DWRITE_TRIMMING trimming = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
                    IDWriteInlineObject* ellipsis = nullptr;
                    if (SUCCEEDED(pDWriteFactory->CreateEllipsisTrimmingSign(*ppFmt, &ellipsis)) && ellipsis) {
                        (*ppFmt)->SetTrimming(&trimming, ellipsis);
                        ellipsis->Release();
                    }
                }
            };
            makeFmt(10.0f, DWRITE_TEXT_ALIGNMENT_CENTER, &pFormatFile);
            makeFmt(8.5f, DWRITE_TEXT_ALIGNMENT_CENTER, &pFormatMicro);
            makeFmt(8.5f, DWRITE_TEXT_ALIGNMENT_LEADING, &pFormatLabelLeft);
            makeFmt(8.5f, DWRITE_TEXT_ALIGNMENT_TRAILING, &pFormatValueRight);
        }
    }

    void cleanupDirect2D() {
        discardDeviceResources();
        if (pFormatValueRight) { pFormatValueRight->Release(); pFormatValueRight = nullptr; }
        if (pFormatLabelLeft) { pFormatLabelLeft->Release(); pFormatLabelLeft = nullptr; }
        if (pFormatMicro) { pFormatMicro->Release(); pFormatMicro = nullptr; }
        if (pFormatFile) { pFormatFile->Release(); pFormatFile = nullptr; }
        if (pFormatChevron) { pFormatChevron->Release(); pFormatChevron = nullptr; }
        if (pFormatPreset) { pFormatPreset->Release(); pFormatPreset = nullptr; }
        if (pDWriteFactory) { pDWriteFactory->Release(); pDWriteFactory = nullptr; }
        if (pD2DFactory) { pD2DFactory->Release(); pD2DFactory = nullptr; }
    }

    void createDeviceResources() {
        if (!pRenderTarget && hWnd && pD2DFactory) {
            RECT rc;
            GetClientRect(hWnd, &rc);
            D2D1_SIZE_U size = D2D1::SizeU(
                std::max<UINT32>(1, static_cast<UINT32>(rc.right - rc.left)),
                std::max<UINT32>(1, static_cast<UINT32>(rc.bottom - rc.top))
            );

            D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
            );
            D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(hWnd, size, D2D1_PRESENT_OPTIONS_IMMEDIATELY);

            if (SUCCEEDED(pD2DFactory->CreateHwndRenderTarget(rtProps, hwndProps, &pRenderTarget))) {
                pRenderTarget->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                pRenderTarget->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
                pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &pSolidBrush);
            }
        }
    }

    void discardDeviceResources() {
        if (pSolidBrush) { pSolidBrush->Release(); pSolidBrush = nullptr; }
        if (pRenderTarget) { pRenderTarget->Release(); pRenderTarget = nullptr; }
    }

    void render() {
        std::lock_guard<std::mutex> lock(renderMutex);
        if (!pRenderTarget) {
            createDeviceResources();
            if (!pRenderTarget) return;
        }

        pRenderTarget->BeginDraw();

        // 1. Matte Slate Chassis (exact 2sliders palette)
        setBrush(Colors::BgChassis);
        pRenderTarget->FillRectangle(D2D1::RectF(0, 0, UI_WIDTH, UI_HEIGHT), pSolidBrush);
        setBrush(Colors::BorderChassis);
        pRenderTarget->DrawRectangle(D2D1::RectF(0.5f, 0.5f, UI_WIDTH - 0.5f, UI_HEIGHT - 0.5f), pSolidBrush, 1.0f);

        // 2. Top Header Bar (SF2 A & SF2 B Selectors)
        setBrush(Colors::BgHeader);
        pRenderTarget->FillRectangle(D2D1::RectF(1.0f, 1.0f, UI_WIDTH - 1.0f, 84.0f), pSolidBrush);
        setBrush(Colors::BorderCard);
        pRenderTarget->DrawLine(D2D1::Point2F(1.0f, 84.0f), D2D1::Point2F(UI_WIDTH - 1.0f, 84.0f), pSolidBrush, 1.0f);

        drawSlotRow(SLOT_A, ROW_A_Y, 1);
        drawSlotRow(SLOT_B, ROW_B_Y, 5);

        // 3. Recessed Main Card (Mode Selector + 6 Machined Sliders)
        setBrush(Colors::BgCard);
        pRenderTarget->FillRectangle(D2D1::RectF(14.0f, 94.0f, UI_WIDTH - 14.0f, UI_HEIGHT - 14.0f), pSolidBrush);
        setBrush(Colors::BorderCard);
        pRenderTarget->DrawRectangle(D2D1::RectF(14.5f, 94.5f, UI_WIDTH - 14.5f, UI_HEIGHT - 14.5f), pSolidBrush, 1.0f);

        drawModeBar();

        for (const auto& s : sliders) {
            drawSlider(s);
        }

        HRESULT hr = pRenderTarget->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            discardDeviceResources();
        }
    }

    void drawModeBar() {
        if (!engine) return;
        float mVal = engine->getParam(PARAM_MODE);
        int activeMode = (mVal < 0.25f) ? 0 : (mVal < 0.75f ? 1 : 2);
        const wchar_t* labels[3] = { L"FUSE", L"X-BREED", L"INTERSECT" };

        D2D1_ROUNDED_RECT outer = D2D1::RoundedRect(
            D2D1::RectF(MODE_X, MODE_Y, MODE_X + MODE_W, MODE_Y + MODE_H), 2.5f, 2.5f
        );
        setBrush(Colors::BgHeader);
        pRenderTarget->FillRoundedRectangle(outer, pSolidBrush);
        setBrush(Colors::BorderChassis);
        pRenderTarget->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(MODE_X + 0.5f, MODE_Y + 0.5f, MODE_X + MODE_W - 0.5f, MODE_Y + MODE_H - 0.5f), 2.5f, 2.5f),
            pSolidBrush, 1.0f
        );

        float segW = MODE_W / 3.0f;
        for (int i = 0; i < 3; ++i) {
            float sx0 = MODE_X + static_cast<float>(i) * segW;
            float sx1 = sx0 + segW;
            bool isOn = (activeMode == i);
            bool isHov = (hoverModeBtn == i);

            if (isOn) {
                D2D1_RECT_F fillR = D2D1::RectF(sx0 + 1.5f, MODE_Y + 1.5f, sx1 - 1.5f, MODE_Y + MODE_H - 1.5f);
                setBrush(Colors::ButtonActiveBg);
                pRenderTarget->FillRectangle(fillR, pSolidBrush);
                setBrush(Colors::ButtonActiveText);
            } else if (isHov) {
                D2D1_RECT_F fillR = D2D1::RectF(sx0 + 1.5f, MODE_Y + 1.5f, sx1 - 1.5f, MODE_Y + MODE_H - 1.5f);
                setBrush(Colors::ButtonInactiveBg);
                pRenderTarget->FillRectangle(fillR, pSolidBrush);
                setBrush(Colors::TextBright);
            } else {
                setBrush(Colors::TextMuted);
            }

            drawText(labels[i], sx0, MODE_Y, segW, MODE_H, pFormatMicro ? pFormatMicro : pFormatPreset);

            if (i > 0) {
                setBrush(Colors::BorderCard);
                pRenderTarget->DrawLine(
                    D2D1::Point2F(sx0, MODE_Y + 4.0f),
                    D2D1::Point2F(sx0, MODE_Y + MODE_H - 4.0f),
                    pSolidBrush, 1.0f
                );
            }
        }
    }

    void drawSlotRow(int slot, float y, int baseZone) {
        if (!engine) return;

        bool loaded = engine->isLoaded(slot);
        bool hoverFile = (hoverZone == baseZone);
        bool hoverPatch = (hoverZone >= baseZone + 1 && hoverZone <= baseZone + 3);

        // Left: Load SF2 button / filename box
        D2D1_RECT_F rFile = D2D1::RectF(FILE_X, y, FILE_X + FILE_W, y + ROW_H);
        setBrush(loaded ? Colors::BgCard : Colors::ButtonInactiveBg);
        pRenderTarget->FillRectangle(rFile, pSolidBrush);
        setBrush(hoverFile ? Colors::BorderChassis : (loaded ? Colors::BorderCard : Colors::ButtonInactiveBorder));
        pRenderTarget->DrawRectangle(D2D1::RectF(FILE_X + 0.5f, y + 0.5f, FILE_X + FILE_W - 0.5f, y + ROW_H - 0.5f), pSolidBrush, 1.0f);

        std::string fileLabel;
        if (loaded) {
            fileLabel = (slot == SLOT_A ? "A: " : "B: ") + engine->getSoundFontName(slot);
        } else {
            fileLabel = (slot == SLOT_A) ? "LOAD SF2 A" : "LOAD SF2 B";
        }
        std::wstring wFile = utf8ToWide(fileLabel);
        setBrush(hoverFile ? Colors::TextBright : (loaded ? Colors::TextActive : Colors::TextMuted));
        drawText(wFile.c_str(), FILE_X + 6.0f, y, FILE_W - 12.0f, ROW_H, pFormatFile ? pFormatFile : pFormatPreset);

        // Right: Patch Selector bar (< | Patch v | >)
        setBrush(Colors::BgCard);
        pRenderTarget->FillRectangle(D2D1::RectF(PATCH_X, y, PATCH_X + PATCH_W, y + ROW_H), pSolidBrush);
        setBrush(hoverPatch ? Colors::BorderChassis : Colors::BorderCard);
        pRenderTarget->DrawRectangle(D2D1::RectF(PATCH_X + 0.5f, y + 0.5f, PATCH_X + PATCH_W - 0.5f, y + ROW_H - 0.5f), pSolidBrush, 1.0f);

        setBrush(Colors::BorderCard);
        pRenderTarget->DrawLine(D2D1::Point2F(PATCH_X + ARROW_W, y + 5.0f),
                                D2D1::Point2F(PATCH_X + ARROW_W, y + ROW_H - 5.0f), pSolidBrush, 1.0f);
        pRenderTarget->DrawLine(D2D1::Point2F(PATCH_X + PATCH_W - ARROW_W, y + 5.0f),
                                D2D1::Point2F(PATCH_X + PATCH_W - ARROW_W, y + ROW_H - 5.0f), pSolidBrush, 1.0f);

        // Prev <
        setBrush((hoverZone == baseZone + 1) ? Colors::TextBright : (loaded ? Colors::TextMuted : Colors::TextDim));
        drawText(L"<", PATCH_X, y, ARROW_W, ROW_H, pFormatChevron);

        // Patch Name + v
        std::string disp;
        if (loaded && engine->getNumPresets(slot) > 0) {
            int cur = engine->getCurrentPreset(slot);
            disp = engine->getPresetName(slot, cur) + "   v";
        } else {
            disp = "No Preset";
        }
        std::wstring wDisp = utf8ToWide(disp);
        setBrush((hoverZone == baseZone + 2 && loaded) ? Colors::TextBright : (loaded ? Colors::TextActive : Colors::TextDim));
        drawText(wDisp.c_str(), PATCH_X + ARROW_W + 4.0f, y, PATCH_W - 2.0f * ARROW_W - 8.0f, ROW_H, pFormatPreset);

        // Next >
        setBrush((hoverZone == baseZone + 3) ? Colors::TextBright : (loaded ? Colors::TextMuted : Colors::TextDim));
        drawText(L">", PATCH_X + PATCH_W - ARROW_W, y, ARROW_W, ROW_H, pFormatChevron);
    }

    void drawSlider(const SliderWidget& s) {
        if (!engine) return;
        float val = engine->getParam(s.paramId);
        bool isActive = (activeSliderId == s.paramId);
        bool isHover = (hoverSliderId == s.paramId);
        bool isBipolar = (s.paramId == PARAM_EVOLVE || s.paramId == PARAM_TUNE_B ||
                          s.paramId == PARAM_FORMANT || s.paramId == PARAM_STRETCH);

        // Parameter label (left) and formatted live value (right)
        float labelY = s.y - 16.0f;
        setBrush((isActive || isHover) ? Colors::TextActive : Colors::TextMuted);
        drawText(getSliderTitle(s.paramId), s.x, labelY, s.w * 0.55f, 13.0f, pFormatLabelLeft ? pFormatLabelLeft : pFormatMicro);

        std::wstring valText = utf8ToWide(engine->getParamDisplay(s.paramId));
        setBrush(isActive ? Colors::TextBright : Colors::TextActive);
        drawText(valText.c_str(), s.x + s.w * 0.45f, labelY, s.w * 0.55f, 13.0f, pFormatValueRight ? pFormatValueRight : pFormatMicro);

        float cy = s.y + s.h * 0.5f;

        // Subtle evenly spaced calibration ticks behind track (highlighted center on bipolar controls)
        for (int i = 0; i <= 10; ++i) {
            float tx = s.x + (static_cast<float>(i) / 10.0f) * s.w;
            bool center = (i == 5);
            float tickH = (i == 0 || center || i == 10) ? 8.5f : 5.5f;
            setBrush((center && isBipolar) ? Colors::TextDim : Colors::BorderCard);
            pRenderTarget->DrawLine(D2D1::Point2F(tx, cy - tickH), D2D1::Point2F(tx, cy + tickH), pSolidBrush, 1.0f);
        }

        // Recessed Dark Rail
        D2D1_ROUNDED_RECT trackRect = D2D1::RoundedRect(
            D2D1::RectF(s.x, s.y, s.x + s.w, s.y + s.h), 2.0f, 2.0f
        );
        setBrush(Colors::BgHeader);
        pRenderTarget->FillRoundedRectangle(trackRect, pSolidBrush);
        setBrush((isActive || isHover) ? Colors::ButtonInactiveBorder : Colors::BorderChassis);
        pRenderTarget->DrawRoundedRectangle(trackRect, pSolidBrush, 1.0f);

        // Inner hairline center rail
        setBrush(Colors::KnobTrack);
        pRenderTarget->DrawLine(D2D1::Point2F(s.x + 3.0f, cy), D2D1::Point2F(s.x + s.w - 3.0f, cy), pSolidBrush, 1.5f);

        // Machined Fader Cap (exact 2sliders thumb)
        float thumbX = s.x + val * s.w;
        float capW = 18.0f;
        float capH = 22.0f;
        D2D1_ROUNDED_RECT capRect = D2D1::RoundedRect(
            D2D1::RectF(thumbX - capW * 0.5f, cy - capH * 0.5f, thumbX + capW * 0.5f, cy + capH * 0.5f),
            2.5f, 2.5f
        );

        setBrush(isActive ? D2DColor(0.145f, 0.155f, 0.185f) : (isHover ? D2DColor(0.125f, 0.135f, 0.160f) : Colors::KnobInner));
        pRenderTarget->FillRoundedRectangle(capRect, pSolidBrush);

        setBrush(isActive ? Colors::TextBright : (isHover ? Colors::TextActive : Colors::ButtonInactiveBorder));
        pRenderTarget->DrawRoundedRectangle(capRect, pSolidBrush, 1.25f);

        // Crisp Silver Center Indicator Slit on Fader Cap
        setBrush(isActive ? Colors::ButtonActiveBg : Colors::TextActive);
        pRenderTarget->FillRectangle(
            D2D1::RectF(thumbX - 1.25f, cy - 7.0f, thumbX + 1.25f, cy + 7.0f),
            pSolidBrush
        );
    }

    void drawText(const wchar_t* str, float x, float y, float w, float h, IDWriteTextFormat* pFmt) {
        if (pRenderTarget && pSolidBrush && pFmt) {
            pRenderTarget->DrawText(str, static_cast<UINT32>(wcslen(str)), pFmt, D2D1::RectF(x, y, x + w, y + h), pSolidBrush);
        }
    }

    void setBrush(const D2DColor& c) {
        if (pSolidBrush) pSolidBrush->SetColor(c.toD2D());
    }
};

} // namespace Fraudize
#endif

