// ==WindhawkMod==
// @id              taskbar-disable-thumbnails
// @name            Taskbar Disable Thumbnails
// @description     Stops the Windows 11 taskbar from showing hover thumbnails and hover tooltips on its buttons, with no PDB symbols needed
// @version         0.1.0
// @author          Shaerif
// @github          https://github.com/Shaerif
// @license         MIT
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -luser32 -lole32 -loleaut32 -lruntimeobject
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Taskbar Disable Thumbnails

## What it does
Hover a taskbar button and Windows 11 shows a thumbnail popup and a text
tooltip. This mod stops both. It doesn't show a text list in place of the
thumbnails. Tray icon tooltips, the clock, Start, Search and the Task View
switcher stay as they are.

## How it works
Three layers work on their own. A layer that can't start logs why and stays off.

- Tooltips. The mod hooks the put_IsOpen method of the XAML ToolTip, found
  through the public COM layout, so it needs no symbols. It opens one ToolTip on
  the taskbar thread and reads slot 9 of the vtable. When a tooltip belongs to a
  taskbar button, the hook returns without opening it.
- Thumbnails with symbols. If Taskbar.View.dll has symbols, the mod holds back
  the window that explorer shows for the hover thumbnail. Microsoft hasn't
  published symbols for every build, so this layer often stays off.
- Thumbnails without symbols. Otherwise the mod hooks the system call that shows
  a window. It blocks the show call when the window is a XAML popup on the
  taskbar thread, the mouse is over the taskbar and no mouse button is down.

## Settings
- Turn the mod on or off. Turning it off restores the normal behavior at once,
  with no reload.
- Write a debug log. Adds one Windhawk log line for each show call the
  symbol-free layer looks at, with the class, title, thread, rect and decision.
  The windows it lets through get a line too. Off by default.

## Limits
- Built for explorer.exe on x86-64 and Windows 11 build 26300. Version 0.1.0
  hid the hover thumbnail in a VM on build 29712. It hasn't been tried on
  build 26300 yet.
- The symbol-free thumbnail layer is a first version. It can't tell a
  thumbnail apart from other XAML popups on the taskbar. A tray tooltip, a jump
  list or a thumbnail you open with a click may be blocked too. Read the log to
  see which windows it saw.
- A click on a grouped button isn't handled yet.
- Hide Taskbar Tooltips hooks the same tooltip method. We haven't tried the two
  mods together.

## Changelog
- v0.1.0: First version. I block hover tooltips through the XAML ToolTip
  hook and hover thumbnails through the symbol layer or the show call hook.

## Credits
Disable Taskbar Thumbnails by m417z and Hide Taskbar Tooltips by gilnett are the
behavior references. Both are GPL-3.0. No code was taken from them. The symbol
names in the symbol layer are Microsoft's, spelled the same way.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- enabled: true
  $name: Turn the mod on
  $description: Turn this off to get the normal thumbnails and tooltips back without a reload.
- debugLog: false
  $name: Write a debug log
  $description: Logs every show call the symbol-free thumbnail layer looks at. Use it only to find a problem.
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <atomic>
#include <string_view>

#undef GetCurrentTime

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/base.h>

namespace wux = winrt::Windows::UI::Xaml;
namespace wuxc = winrt::Windows::UI::Xaml::Controls;

static std::atomic<bool> g_enabled{true};
static std::atomic<bool> g_debug{false};
static std::atomic<bool> g_toolTipHooked{false};
static std::atomic<bool> g_symbolsActive{false};
static std::atomic<bool> g_symbolsTried{false};
static std::atomic<DWORD> g_taskbarThread{0};
static std::atomic<DWORD> g_flyoutThread{0};

static HWND FindTaskbarWnd() {
    HWND found = nullptr;
    EnumWindows(
        [](HWND hWnd, LPARAM lParam) -> BOOL {
            DWORD pid;
            WCHAR cls[32];
            if (GetWindowThreadProcessId(hWnd, &pid) &&
                pid == GetCurrentProcessId() &&
                GetClassNameW(hWnd, cls, ARRAYSIZE(cls)) &&
                _wcsicmp(cls, L"Shell_TrayWnd") == 0) {
                *reinterpret_cast<HWND*>(lParam) = hWnd;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

// Runs proc on the thread that owns hWnd, through a short lived WH_CALLWNDPROC
// hook. Same pattern the other taskbar mods use.
using ThreadProc_t = void (*)();
static ThreadProc_t g_threadProc;

static bool RunOnWindowThread(HWND hWnd, ThreadProc_t proc) {
    static const UINT msg =
        RegisterWindowMessageW(L"Windhawk_RunOnWindowThread_" WH_MOD_ID);
    DWORD tid = GetWindowThreadProcessId(hWnd, nullptr);
    if (!tid) {
        return false;
    }
    if (tid == GetCurrentThreadId()) {
        proc();
        return true;
    }
    g_threadProc = proc;
    HHOOK hook = SetWindowsHookExW(
        WH_CALLWNDPROC,
        [](int code, WPARAM wParam, LPARAM lParam) -> LRESULT {
            const auto* cwp = reinterpret_cast<const CWPSTRUCT*>(lParam);
            if (code == HC_ACTION && cwp->message == msg && g_threadProc) {
                g_threadProc();
            }
            return CallNextHookEx(nullptr, code, wParam, lParam);
        },
        nullptr, tid);
    if (!hook) {
        Wh_Log(L"SetWindowsHookEx failed: %u", GetLastError());
        return false;
    }
    SendMessageW(hWnd, msg, 0, 0);
    UnhookWindowsHookEx(hook);
    return true;
}

////////////////////////////////////////////////////////////////////////////////
// Layer T: tooltips, no symbols. IToolTip::put_IsOpen is vtable slot 9.

using PutIsOpen_t = HRESULT(__stdcall*)(void* pThis, bool value);
static PutIsOpen_t PutIsOpen_Original;

// 1 = tooltip of a taskbar button, 0 = another shell tooltip, -1 = unknown.
static int ClassifyToolTip(void* pThis) {
    try {
        winrt::Windows::Foundation::IInspectable obj{nullptr};
        winrt::copy_from_abi(obj, pThis);
        auto tip = obj.try_as<wuxc::ToolTip>();
        if (!tip) {
            return -1;
        }
        wux::DependencyObject cur{nullptr};
        if (auto target = tip.PlacementTarget()) {
            cur = target;
        }
        for (int i = 0; cur && i < 24; i++) {
            winrt::hstring name = winrt::get_class_name(cur);
            std::wstring_view sv{name};
            if (sv == L"Taskbar.TaskListButton") {
                return 1;
            }
            if (sv.starts_with(L"SystemTray.") ||
                sv == L"Taskbar.StartButton" ||
                sv == L"Taskbar.SearchBoxButton" ||
                sv == L"Taskbar.TaskViewButton" ||
                sv == L"Taskbar.ExperienceToggleButton" ||
                sv == L"Taskbar.AugmentedEntryPointButton" ||
                sv == L"Taskbar.OverflowToggleButton") {
                return 0;
            }
            cur = wux::Media::VisualTreeHelper::GetParent(cur);
        }
    } catch (...) {
        Wh_Log(L"ClassifyToolTip threw");
    }
    return -1;
}

// GUESS: Taskbar.View.dll on the stack, and SystemTray.dll not, means the
// tooltip belongs to a taskbar button. Only used when the class walk is unsure.
static bool TaskbarViewOnStack() {
    void* stack[32];
    USHORT n = CaptureStackBackTrace(1, ARRAYSIZE(stack), stack, nullptr);
    HMODULE view = GetModuleHandleW(L"Taskbar.View.dll");
    HMODULE tray = GetModuleHandleW(L"SystemTray.dll");
    bool seen = false;
    for (USHORT i = 0; i < n; i++) {
        HMODULE mod = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(stack[i]), &mod)) {
            if (mod && mod == tray) {
                return false;
            }
            if (mod && mod == view) {
                seen = true;
            }
        }
    }
    return seen;
}

static HRESULT __stdcall PutIsOpen_Hook(void* pThis, bool value) {
    if (value && g_enabled) {
        int kind = ClassifyToolTip(pThis);
        if (kind < 0) {
            kind = TaskbarViewOnStack() ? 1 : 0;
        }
        if (kind == 1) {
            if (g_debug) {
                Wh_Log(L"tooltip blocked %p", pThis);
            }
            return S_OK;
        }
    }
    return PutIsOpen_Original(pThis, value);
}

static void InstallToolTipHook() {
    if (g_toolTipHooked) {
        return;
    }
    try {
        wuxc::ToolTip probe;
        void** vtable = *reinterpret_cast<void***>(winrt::get_abi(probe));
        auto target = reinterpret_cast<PutIsOpen_t>(vtable ? vtable[9] : nullptr);
        if (!target) {
            Wh_Log(L"ToolTip vtable slot 9 is empty, tooltip layer off");
            return;
        }
        HMODULE mod = nullptr;
        WCHAR path[MAX_PATH] = L"?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(target), &mod)) {
            GetModuleFileNameW(mod, path, ARRAYSIZE(path));
        }
        if (WindhawkUtils::SetFunctionHook(target, PutIsOpen_Hook,
                                           &PutIsOpen_Original) &&
            Wh_ApplyHookOperations()) {
            g_toolTipHooked = true;
            Wh_Log(L"Tooltip layer on, put_IsOpen in %s", path);
        } else {
            Wh_Log(L"Wh_SetFunctionHook for put_IsOpen failed, tooltip layer off");
        }
    } catch (...) {
        Wh_Log(L"Tooltip layer threw, off");
    }
}

////////////////////////////////////////////////////////////////////////////////
// Layer S: thumbnails with symbols (optional). Layer W: thumbnails without.

using ShowWindow_t = BOOL(WINAPI*)(HWND hWnd, int nCmdShow);
using EnableWindow_t = BOOL(WINAPI*)(HWND hWnd, BOOL bEnable);
static ShowWindow_t NtShow_Original;
static EnableWindow_t NtEnable_Original;

// Show and enable calls swallowed while the hover flyout is being shown.
static struct {
    HWND hWnd = nullptr;
    int cmdShow = SW_HIDE;
    BOOL enable = FALSE;
} g_pending;
static bool g_inSticky;

static bool IsTaskbarClass(PCWSTR cls) {
    return _wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
           _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

// GUESS: the hover thumbnail host is a XamlExplorerHostIslandWindow with a
// title other than Task Switching, or a Xaml* popup window (F9 of the brief).
static bool ShouldBlockFlyout(HWND hWnd, int cmd) {
    WCHAR cls[64] = L"", title[64] = L"", rootCls[32] = L"";
    GetClassNameW(hWnd, cls, ARRAYSIZE(cls));
    GetWindowTextW(hWnd, title, ARRAYSIZE(title));

    bool xaml = _wcsicmp(cls, L"XamlExplorerHostIslandWindow") == 0
                    ? wcscmp(title, L"Task Switching") != 0
                    : _wcsnicmp(cls, L"Xaml", 4) == 0;

    POINT pt;
    bool overTaskbar = false;
    if (GetCursorPos(&pt)) {
        HWND root = GetAncestor(WindowFromPoint(pt), GA_ROOT);
        overTaskbar = root && GetClassNameW(root, rootCls, ARRAYSIZE(rootCls)) &&
                      IsTaskbarClass(rootCls);
    }

    bool down = (GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) |
                 GetAsyncKeyState(VK_MBUTTON)) & 0x8000;

    bool block = xaml && !IsTaskbarClass(cls) && overTaskbar && !down;
    if (g_debug) {
        RECT rc = {};
        GetWindowRect(hWnd, &rc);
        Wh_Log(L"show %s hwnd=%p class=%s title=%s thread=%u rect=%d,%d,%d,%d "
               L"cmd=%d xaml=%d overTaskbar=%d down=%d",
               block ? L"BLOCK" : L"pass", hWnd, cls, title,
               GetCurrentThreadId(), rc.left, rc.top, rc.right, rc.bottom, cmd,
               xaml, overTaskbar, down);
    }
    return block;
}

static BOOL WINAPI NtShow_Hook(HWND hWnd, int cmd) {
    if (cmd != SW_HIDE && g_enabled) {
        DWORD tid = GetCurrentThreadId();
        if (g_flyoutThread == tid && !g_inSticky) {
            if (hWnd != g_pending.hWnd) {
                g_pending = {.hWnd = hWnd};
            }
            g_pending.cmdShow = cmd;
            return TRUE;
        }
        if (!g_symbolsActive && tid == g_taskbarThread &&
            ShouldBlockFlyout(hWnd, cmd)) {
            return TRUE;
        }
    } else if (cmd == SW_HIDE && hWnd == g_pending.hWnd) {
        g_pending.cmdShow = SW_HIDE;
    }
    return NtShow_Original(hWnd, cmd);
}

static BOOL WINAPI NtEnable_Hook(HWND hWnd, BOOL enable) {
    if (enable && g_enabled && g_flyoutThread == GetCurrentThreadId() &&
        !g_inSticky) {
        if (hWnd != g_pending.hWnd) {
            g_pending = {.hWnd = hWnd};
        }
        g_pending.enable = enable;
        return TRUE;
    }
    return NtEnable_Original(hWnd, enable);
}

using FlyoutShow_t = void(WINAPI*)(void*, void*, void*, int, int);
static FlyoutShow_t FlyoutShow_Original;
static void WINAPI FlyoutShow_Hook(void* p, void* a, void* b, int c, int d) {
    if (!g_enabled) {
        return FlyoutShow_Original(p, a, b, c, d);
    }
    g_flyoutThread = GetCurrentThreadId();
    FlyoutShow_Original(p, a, b, c, d);
    g_flyoutThread = 0;
}

using Sticky_t = void(WINAPI*)(void*, void*);
static Sticky_t Sticky_Original;
static void WINAPI Sticky_Hook(void* p, void* a) {
    g_inSticky = true;
    Sticky_Original(p, a);
    g_inSticky = false;
    if (g_pending.hWnd) {
        if (g_pending.cmdShow != SW_HIDE) {
            NtShow_Original(g_pending.hWnd, g_pending.cmdShow);
        }
        if (g_pending.enable) {
            NtEnable_Original(g_pending.hWnd, g_pending.enable);
        }
    }
    g_pending = {};
}

// Both spellings of ShowTaskListButtonHoverFlyout go to one 5 argument hook.
// The older one takes four, the extra argument is read and passed along unused.
static void HookFlyoutSymbols(HMODULE view) {
    if (g_symbolsTried.exchange(true) || !NtShow_Original) {
        return;
    }
    WindhawkUtils::SYMBOL_HOOK hooks[] = {
        {{LR"(private: void __cdecl winrt::Taskbar::implementation::HoverFlyoutController::ShowTaskListButtonHoverFlyout(class std::vector<struct winrt::weak_ref<struct winrt::Windows::UI::Xaml::FrameworkElement>,class std::allocator<struct winrt::weak_ref<struct winrt::Windows::UI::Xaml::FrameworkElement> > >,struct winrt::Windows::Foundation::Collections::IVector<struct winrt::Windows::Foundation::IInspectable> const &,enum winrt::WindowsUdk::UI::Shell::InputDeviceKind,enum winrt::WindowsUdk::UI::Shell::TaskbarFlyoutKind))",
          LR"(private: void __cdecl winrt::Taskbar::implementation::HoverFlyoutController::ShowTaskListButtonHoverFlyout(class std::vector<struct winrt::weak_ref<struct winrt::Windows::UI::Xaml::FrameworkElement>,class std::allocator<struct winrt::weak_ref<struct winrt::Windows::UI::Xaml::FrameworkElement> > >,struct winrt::Windows::Foundation::Collections::IVector<struct winrt::Windows::Foundation::IInspectable> const &,enum winrt::WindowsUdk::UI::Shell::InputDeviceKind))"},
         &FlyoutShow_Original, FlyoutShow_Hook, true},
        {{LR"(private: void __cdecl winrt::Taskbar::implementation::HoverFlyoutModel::TransitionToFlyoutVisibleStickyState(struct winrt::hstring))"},
         &Sticky_Original, Sticky_Hook, true},
    };
    if (!WindhawkUtils::HookSymbols(view, hooks, ARRAYSIZE(hooks))) {
        Wh_Log(L"Symbol layer off: HookSymbols failed, using the Win32 layer");
        return;
    }
    if (!FlyoutShow_Original) {
        Wh_Log(L"Symbol layer off: ShowTaskListButtonHoverFlyout not found");
        return;
    }
    HMODULE win32u = GetModuleHandleW(L"win32u.dll");
    auto pEnable = win32u ? GetProcAddress(win32u, "NtUserEnableWindow") : nullptr;
    if (!pEnable ||
        !WindhawkUtils::SetFunctionHook(reinterpret_cast<EnableWindow_t>(pEnable),
                                        NtEnable_Hook, &NtEnable_Original)) {
        Wh_Log(L"Symbol layer off: NtUserEnableWindow hook failed");
        return;
    }
    g_symbolsActive = true;
    Wh_Log(L"Symbol layer on");
}

////////////////////////////////////////////////////////////////////////////////

static void LoadSettings() {
    g_enabled = Wh_GetIntSetting(L"enabled") != 0;
    g_debug = Wh_GetIntSetting(L"debugLog") != 0;
}

BOOL Wh_ModInit() {
    LoadSettings();

    if (HWND tray = FindTaskbarWnd()) {
        g_taskbarThread = GetWindowThreadProcessId(tray, nullptr);
    } else {
        Wh_Log(L"Taskbar window not found yet, will look again after init");
    }

    HMODULE win32u = GetModuleHandleW(L"win32u.dll");
    auto pShow = win32u ? GetProcAddress(win32u, "NtUserShowWindow") : nullptr;
    bool win32Layer =
        pShow && WindhawkUtils::SetFunctionHook(reinterpret_cast<ShowWindow_t>(pShow),
                                                NtShow_Hook, &NtShow_Original);
    if (!win32Layer) {
        Wh_Log(L"NtUserShowWindow hook failed, thumbnail layers off");
    }

    if (HMODULE view = GetModuleHandleW(L"Taskbar.View.dll")) {
        HookFlyoutSymbols(view);
    }

    // The tooltip layer is installed in Wh_ModAfterInit from the taskbar thread.
    // With no Win32 hook and no taskbar window yet, no layer can start.
    if (!win32Layer && !g_taskbarThread) {
        Wh_Log(L"No layer can start, the taskbar is left untouched");
        return FALSE;
    }
    return TRUE;
}

void Wh_ModAfterInit() {
    if (!g_taskbarThread) {
        if (HWND tray = FindTaskbarWnd()) {
            g_taskbarThread = GetWindowThreadProcessId(tray, nullptr);
        }
    }

    if (!g_symbolsTried) {
        if (HMODULE view = GetModuleHandleW(L"Taskbar.View.dll")) {
            HookFlyoutSymbols(view);
            Wh_ApplyHookOperations();
        }
    }

    HWND tray = FindTaskbarWnd();
    if (!tray || !RunOnWindowThread(tray, InstallToolTipHook)) {
        Wh_Log(L"Tooltip layer off: couldn't reach the taskbar thread");
    }

    if (!g_toolTipHooked && !NtShow_Original) {
        Wh_Log(L"No layer is active, the taskbar is left untouched");
    }
}

void Wh_ModSettingsChanged() {
    LoadSettings();
}

void Wh_ModUninit() {
    g_enabled = false;
    g_flyoutThread = 0;
    g_symbolsActive = false;
}
