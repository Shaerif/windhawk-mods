// ==WindhawkMod==
// @id              clipboard-pin
// @name            Clipboard Pin
// @description     Adds a visible pin button to each item in the Windows 11 clipboard history panel
// @version         0.1.3
// @author          Shaerif
// @github          https://github.com/Shaerif
// @license         MIT
// @include         TextInputHost.exe
// @compilerOptions -lole32 -loleaut32 -lruntimeobject -luser32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Clipboard Pin

This mod adds a visible pin button to each item in the Windows 11 clipboard
history panel. You open that panel with Win+V.

## What it does

On some Windows 11 builds, the pin button in the clipboard history panel does
nothing. Windows accepts the click and then doesn't pin the item. This mod
attaches to TextInputHost.exe through Windows XAML diagnostics. It finds the
WebView that draws the Win+V panel and takes over the pin click.

Here's how a pin works. When you click the pin button, the mod saves the full
text in its own storage file. The button shows the pinned state at once. The mod
also asks Windows to pin the item. If Windows really pins it, the mod drops its
own copy. If Windows ignores the call, the mod keeps the pin. The mod can do this
for text items only.

The mod brings pinned text back. When the panel loads, after you click Clear
all, and after a restart, the mod reads Windows clipboard history. It copies
each saved text that is missing back into the history. Then it puts back what
was on your clipboard before. Click the pin button again to unpin.

The panel script and the mod talk through a queue. The script puts messages in
a list inside the page. The mod reads that list every 400 ms. Version 0.1.1 used
the WebView ScriptNotify event for this. On the panel page that event never
arrived, so no click ever reached the mod.

## Settings

- Turn the mod on. Turn this off to hide the injected pin buttons without
  reloading the mod.
- Always show the mod pin button. Off by default. When off, the mod adds its own
  button only when the panel has no pin button on an item. When the panel does
  show its own pin button, the mod takes over clicks on that button instead.
- Log the visual tree. Off by default. Turn this on to write the XAML visual
  tree of TextInputHost.exe to the Windhawk log.

## Log files

The mod always writes clipboard-pin-diag.log in its storage folder. The
Windhawk log shows the full path when the mod starts. The log has a line for
each step: the XAML attach, the script injection and its result, the button
creation, each click, each message the mod receives, the Windows pin result,
the saved list, and each restore. The log holds text lengths and counts. It
never holds your clipboard text. The file is cut back when it passes 512 KB.

## Tutorial

1. Install this mod in Windhawk and enable it.
2. Restart TextInputHost.exe or sign out and back in, so the panel loads the
   new script.
3. Copy two or three lines of text in any app so your clipboard history is not
   empty.
4. Press Win+V to open the clipboard history panel.
5. Click the pin icon on an item. The icon fills in.
6. Click Clear all, then press Win+V. The pinned item comes back within a few
   seconds.
7. Restart your PC and press Win+V to confirm the item is still there.
8. If the pin doesn't stick, send clipboard-pin-diag.log.

## Limits

- This version has not been tested on the live panel yet. It passed a syntax
  check against the Windows 11 build 26300 headers. Its panel script ran against
  a mock page.
- The button uses the panel's own action look: same markup, same icon font, the
  Pin glyph and the filled Unpin glyph, and the panel's own hover and focus. The
  panel page has no Pinned tab and no pinned color, so there is nothing more to
  switch on. The mod does mark its pinned items as pinned in the panel's own
  item data. A pinned item then counts as pinned for the panel's Clear all
  animation and screen reader label.
- Windows has no public call that pins a clipboard item. The mod does not write
  into the Windows clipboard history files. Pinned text comes back as a new
  history entry, so its position in the list can differ from the original.
- The mod can pin text items only. It can't pin images or rich formats.
- The mod keeps the pinned text in a plain file in its storage folder. Anyone
  who can read that folder can read the text.
- To bring a missing pinned text back, the mod writes it to the clipboard.
  Other clipboard tools can see those writes. The mod puts your previous text
  back afterward. If your clipboard holds something other than text at that
  moment, the mod tries to restore it from clipboard history. That can fail.
- Clipboard history must be on in Windows settings.
- Unpin an item before you delete it. If you delete a pinned item with the
  delete button, the mod unpins it. If something else removes it, the mod brings
  it back.
- The mod matches an item by the preview text Windows shows. The preview is cut
  at 200 characters. Two items that start with the same 200 characters can be
  mixed up.
- Windows XAML diagnostics allows only one tool per process at a time. Another
  mod or tool that uses XAML diagnostics in TextInputHost.exe can conflict with
  this mod.

## Credits

The XAML diagnostics attach code follows the pattern used by TranslucentTB
and by Windhawk's Windows 11 Taskbar Styler by m417z. Both projects are
licensed GPL-3.0. This mod is MIT licensed.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- enabled: true
  $name: Turn the mod on
  $description: Turn this off to hide the injected pin buttons without reloading.
- alwaysShowButton: false
  $name: Always show the mod pin button
  $description: Show the mod pin button even when Windows already shows a pin button on the item.
- logVisualTree: false
  $name: Log the visual tree
  $description: Write the XAML visual tree of TextInputHost.exe and a DOM summary to the Windhawk log.
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <Unknwn.h>
#include <combaseapi.h>
#include <ocidl.h>
#include <xamlom.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#undef GetCurrentTime

#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/base.h>

namespace wf = winrt::Windows::Foundation;
namespace wfc = winrt::Windows::Foundation::Collections;
namespace wadt = winrt::Windows::ApplicationModel::DataTransfer;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxc = winrt::Windows::UI::Xaml::Controls;
namespace wuxm = winrt::Windows::UI::Xaml::Media;

////////////////////////////////////////////////////////////////////////////////
// Settings and state

struct ModSettings {
    std::atomic<bool> enabled{true};
    std::atomic<bool> alwaysShowButton{false};
    std::atomic<bool> logVisualTree{false};
};

static ModSettings g_settings;
static std::atomic<bool> g_unloading{false};
static std::atomic<bool> g_tapInjected{false};

static HANDLE g_stopEvent = nullptr;
static HANDLE g_attachThread = nullptr;

static std::mutex g_pinnedMutex;
static std::vector<std::wstring> g_pinnedItems;

static std::mutex g_adviseThreadsMutex;
static std::vector<HANDLE> g_adviseThreads;

// Forward declarations.
static void InjectIntoWebView(wuxc::WebView const& webView);
static void RestoreFallbackPinnedItems();

static constexpr int kCheckDelayMs = 2000;
static constexpr size_t kLabelMax = 200;

static HMODULE GetCurrentModuleHandle() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&GetCurrentModuleHandle),
                            &module)) {
        return nullptr;
    }
    return module;
}

static void LoadSettings() {
    g_settings.enabled.store(Wh_GetIntSetting(L"enabled") != 0);
    g_settings.alwaysShowButton.store(
        Wh_GetIntSetting(L"alwaysShowButton") != 0);
    g_settings.logVisualTree.store(Wh_GetIntSetting(L"logVisualTree") != 0);
}

////////////////////////////////////////////////////////////////////////////////
// UTF-8 helpers

static std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                  static_cast<int>(wide.size()), nullptr, 0,
                                  nullptr, nullptr);
    if (len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), len, nullptr, nullptr);
    return out;
}

static std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                  static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        out.data(), len);
    return out;
}

static std::string EscapeLine(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\n') {
            out += "\\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

static std::string UnescapeLine(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char next = s[i + 1];
            if (next == '\\') {
                out.push_back('\\');
                i++;
                continue;
            }
            if (next == 'r') {
                out.push_back('\r');
                i++;
                continue;
            }
            if (next == 'n') {
                out.push_back('\n');
                i++;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

////////////////////////////////////////////////////////////////////////////////
// Mod storage files and the diagnostic log

static std::wstring GetStorageFilePath(const wchar_t* fileName) {
    wchar_t dir[MAX_PATH] = {};
    size_t len = Wh_GetModStoragePath(dir, ARRAYSIZE(dir));
    if (len == 0 || len >= ARRAYSIZE(dir)) {
        return {};
    }
    std::wstring path(dir, len);
    if (!path.empty() && path.back() != L'\\') {
        path.push_back(L'\\');
    }
    path += fileName;
    return path;
}

static std::wstring GetPinnedStorageFilePath() {
    return GetStorageFilePath(L"pinned-items.txt");
}

static std::wstring GetDiagLogPath() {
    return GetStorageFilePath(L"clipboard-pin-diag.log");
}

static std::mutex g_diagMutex;

static void DiagWriteLine(std::wstring_view line) {
    std::wstring path = GetDiagLogPath();
    if (path.empty()) {
        return;
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t stamp[48];
    _snwprintf(stamp, ARRAYSIZE(stamp), L"%04u-%02u-%02u %02u:%02u:%02u.%03u ",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds);

    std::wstring full = stamp;
    full.append(line);
    full += L"\r\n";
    std::string utf8 = WideToUtf8(full);

    std::lock_guard<std::mutex> lock(g_diagMutex);

    DWORD disposition = OPEN_ALWAYS;
    HANDLE probe = CreateFileW(path.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (probe != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(probe, &size) && size.QuadPart > 512 * 1024) {
            disposition = CREATE_ALWAYS;
        }
        CloseHandle(probe);
    }

    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written,
              nullptr);
    FlushFileBuffers(file);
    CloseHandle(file);
}

// Callers pass numbers and fixed words only. Never pass clipboard text.
static void DiagLog(const wchar_t* format, ...) {
    wchar_t buffer[512];
    va_list args;
    va_start(args, format);
    _vsnwprintf(buffer, ARRAYSIZE(buffer) - 1, format, args);
    va_end(args);
    buffer[ARRAYSIZE(buffer) - 1] = L'\0';
    DiagWriteLine(buffer);
}

////////////////////////////////////////////////////////////////////////////////
// Pinned text list

static void LoadFallbackPinnedItems() {
    std::wstring path = GetPinnedStorageFilePath();
    if (path.empty()) {
        return;
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }

    LARGE_INTEGER size{};
    std::string content;
    if (GetFileSizeEx(file, &size) && size.QuadPart > 0 &&
        size.QuadPart < 4 * 1024 * 1024) {
        content.resize(static_cast<size_t>(size.QuadPart));
        DWORD bytesRead = 0;
        if (!ReadFile(file, content.data(), static_cast<DWORD>(content.size()),
                      &bytesRead, nullptr)) {
            content.clear();
        } else {
            content.resize(bytesRead);
        }
    }
    CloseHandle(file);

    std::vector<std::wstring> loaded;
    size_t start = 0;
    while (start < content.size()) {
        size_t nl = content.find('\n', start);
        if (nl == std::string::npos) {
            nl = content.size();
        }
        std::string_view line(content.data() + start, nl - start);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (!line.empty()) {
            std::wstring item = Utf8ToWide(UnescapeLine(line));
            if (!item.empty() &&
                std::find(loaded.begin(), loaded.end(), item) == loaded.end()) {
                loaded.push_back(std::move(item));
            }
        }
        start = nl + 1;
    }

    size_t count = loaded.size();
    {
        std::lock_guard<std::mutex> lock(g_pinnedMutex);
        g_pinnedItems = std::move(loaded);
    }
    DiagLog(L"loaded %zu pinned items from storage", count);
}

static void SaveFallbackPinnedItemsLocked() {
    std::wstring path = GetPinnedStorageFilePath();
    if (path.empty()) {
        return;
    }

    std::string content;
    for (const auto& item : g_pinnedItems) {
        content += EscapeLine(WideToUtf8(item));
        content.push_back('\n');
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        Wh_Log(L"Failed to write fallback pinned storage: %u", GetLastError());
        DiagLog(L"storage write failed error=%u", GetLastError());
        return;
    }

    DWORD written = 0;
    if (!content.empty()) {
        WriteFile(file, content.data(), static_cast<DWORD>(content.size()),
                  &written, nullptr);
    }
    CloseHandle(file);
}

static void SetFallbackPinned(std::wstring const& text, bool pinned) {
    if (text.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_pinnedMutex);
    auto it = std::find(g_pinnedItems.begin(), g_pinnedItems.end(), text);
    if (pinned) {
        if (it == g_pinnedItems.end()) {
            g_pinnedItems.push_back(text);
            SaveFallbackPinnedItemsLocked();
        }
    } else {
        if (it != g_pinnedItems.end()) {
            g_pinnedItems.erase(it);
            SaveFallbackPinnedItemsLocked();
        }
    }
}

// Removes whitespace and a trailing ellipsis so a preview label can be
// compared with the start of a full text.
static std::wstring NormalizeForMatch(std::wstring_view s, size_t maxChars) {
    std::wstring out;
    for (wchar_t c : s) {
        if (out.size() >= maxChars) {
            break;
        }
        if (iswspace(c) || c == 0x00A0) {
            continue;
        }
        out.push_back(c);
    }
    return out;
}

static std::wstring NormalizeLabel(std::wstring_view label) {
    std::wstring n = NormalizeForMatch(label, kLabelMax * 2);
    if (!n.empty() && n.back() == 0x2026) {
        n.pop_back();
    } else if (n.size() >= 3 && n.compare(n.size() - 3, 3, L"...") == 0) {
        n.resize(n.size() - 3);
    }
    return n;
}

static bool TextMatchesLabel(std::wstring_view text, std::wstring_view label) {
    std::wstring n = NormalizeLabel(label);
    if (n.empty()) {
        return false;
    }
    std::wstring t = NormalizeForMatch(text, n.size());
    return t == n;
}

static void RemoveFallbackPinnedByLabel(std::wstring const& label) {
    size_t removed = 0;
    {
        std::lock_guard<std::mutex> lock(g_pinnedMutex);
        for (auto it = g_pinnedItems.begin(); it != g_pinnedItems.end();) {
            if (TextMatchesLabel(*it, label)) {
                it = g_pinnedItems.erase(it);
                removed++;
                break;
            } else {
                ++it;
            }
        }
        if (removed) {
            SaveFallbackPinnedItemsLocked();
        }
    }
    DiagLog(L"unpin request len=%zu removed=%zu", label.size(), removed);
}

static std::wstring EscapeJsString(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t c : s) {
        switch (c) {
            case L'\\':
                out += L"\\\\";
                break;
            case L'"':
                out += L"\\\"";
                break;
            case L'\r':
                out += L"\\r";
                break;
            case L'\n':
                out += L"\\n";
                break;
            case L'\t':
                out += L"\\t";
                break;
            case 0x2028:
                out += L"\\u2028";
                break;
            case 0x2029:
                out += L"\\u2029";
                break;
            default:
                out.push_back(c);
                break;
        }
    }
    return out;
}

// Only the first 200 characters go to the panel script. The panel shows the
// same preview length.
static std::wstring BuildFallbackPinnedJsonArray() {
    std::lock_guard<std::mutex> lock(g_pinnedMutex);
    std::wstring out = L"[";
    for (size_t i = 0; i < g_pinnedItems.size(); i++) {
        if (i > 0) {
            out += L",";
        }
        out += L"\"";
        out += EscapeJsString(
            std::wstring_view(g_pinnedItems[i]).substr(0, kLabelMax));
        out += L"\"";
    }
    out += L"]";
    return out;
}

////////////////////////////////////////////////////////////////////////////////
// Clipboard access and the worker thread

// A hidden message-only window owns the clipboard while the mod writes it.
// With a null owner, EmptyClipboard leaves no owner and SetClipboardData fails.
static HWND g_clipOwner = nullptr;

static bool Win32GetClipboardText(std::wstring& out) {
    out.clear();
    bool opened = false;
    for (int i = 0; i < 10; i++) {
        if (OpenClipboard(g_clipOwner)) {
            opened = true;
            break;
        }
        Sleep(30);
    }
    if (!opened) {
        return false;
    }
    bool ok = false;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            out.assign(p);
            GlobalUnlock(h);
            ok = true;
        }
    }
    CloseClipboard();
    return ok;
}

static bool Win32SetClipboardText(std::wstring const& text) {
    bool opened = false;
    for (int i = 0; i < 10; i++) {
        if (OpenClipboard(g_clipOwner)) {
            opened = true;
            break;
        }
        Sleep(30);
    }
    if (!opened) {
        return false;
    }
    bool ok = false;
    if (!EmptyClipboard()) {
        DiagLog(L"clipboard empty failed error=%u", GetLastError());
    }
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (auto* p = static_cast<wchar_t*>(GlobalLock(mem))) {
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(mem);
            if (SetClipboardData(CF_UNICODETEXT, mem)) {
                ok = true;
            } else {
                DiagLog(L"SetClipboardData failed error=%u", GetLastError());
                GlobalFree(mem);
            }
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
    return ok;
}

// Sets the clipboard text. Tries Win32 first, then the WinRT clipboard.
static void SetClipboardTextForRestore(std::wstring const& text) {
    bool ok = Win32SetClipboardText(text);
    DiagLog(L"clipboard write len=%zu method=win32 ok=%d", text.size(),
            ok ? 1 : 0);
    if (ok) {
        return;
    }
    try {
        wadt::DataPackage pkg;
        pkg.SetText(text);
        wadt::Clipboard::SetContent(pkg);
        wadt::Clipboard::Flush();
        DiagLog(L"clipboard write len=%zu method=winrt ok=1", text.size());
    } catch (...) {
        DiagLog(L"clipboard write winrt failed hr=%08X", winrt::to_hresult());
    }
}

static std::mutex g_workMutex;
static std::vector<std::wstring> g_pinQueue;
static bool g_restoreRequested = false;
static bool g_resetAttempts = false;
static HANDLE g_workEvent = nullptr;
static HANDLE g_workThread = nullptr;
static std::map<std::wstring, int> g_restoreAttempts;
static ULONGLONG g_lastRestoreTick = 0;

static void RequestRestore(bool resetAttempts) {
    if (!g_workEvent || g_unloading) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_workMutex);
        g_restoreRequested = true;
        if (resetAttempts) {
            g_resetAttempts = true;
        }
    }
    SetEvent(g_workEvent);
}

static void RestoreFallbackPinnedItems() {
    RequestRestore(true);
}

static void RequestPinResolve(std::wstring const& label) {
    if (!g_workEvent || g_unloading) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_workMutex);
        g_pinQueue.push_back(label);
    }
    SetEvent(g_workEvent);
}

// Finds the full text for a panel preview label in clipboard history, then
// saves it to the pinned list.
static void ResolveAndPin(std::wstring const& label) {
    std::wstring found;
    const wchar_t* source = L"none";
    size_t scanned = 0;
    try {
        auto result = wadt::Clipboard::GetHistoryItemsAsync().get();
        if (result.Status() == wadt::ClipboardHistoryItemsResultStatus::Success) {
            for (auto const& item : result.Items()) {
                auto content = item.Content();
                if (!content.Contains(wadt::StandardDataFormats::Text())) {
                    continue;
                }
                std::wstring text{content.GetTextAsync().get()};
                scanned++;
                if (TextMatchesLabel(text, label)) {
                    found = std::move(text);
                    source = L"history";
                    break;
                }
            }
        }
    } catch (...) {
        DiagLog(L"pin resolve error hr=%08X", winrt::to_hresult());
    }
    if (found.empty() && !label.empty() && label.size() < kLabelMax - 10) {
        found = label;
        source = L"label";
    }
    if (found.empty()) {
        DiagLog(L"pin resolve failed labelLen=%zu scanned=%zu", label.size(),
                scanned);
        return;
    }
    SetFallbackPinned(found, true);
    DiagLog(L"fallback saved len=%zu source=%ls scanned=%zu", found.size(),
            source, scanned);
}

static size_t CountMissing(std::vector<std::wstring> const& pinned,
                           std::vector<std::wstring> const& historyTexts) {
    size_t missing = 0;
    for (auto const& p : pinned) {
        if (std::find(historyTexts.begin(), historyTexts.end(), p) ==
            historyTexts.end()) {
            missing++;
        }
    }
    return missing;
}

static bool ReadHistory(std::vector<std::wstring>& texts,
                        wadt::ClipboardHistoryItem& top) {
    texts.clear();
    top = nullptr;
    auto result = wadt::Clipboard::GetHistoryItemsAsync().get();
    if (result.Status() != wadt::ClipboardHistoryItemsResultStatus::Success) {
        return false;
    }
    bool first = true;
    for (auto const& item : result.Items()) {
        if (first) {
            top = item;
            first = false;
        }
        auto content = item.Content();
        if (content.Contains(wadt::StandardDataFormats::Text())) {
            texts.push_back(std::wstring{content.GetTextAsync().get()});
        }
    }
    return true;
}

// Adds each pinned text that is missing from clipboard history. Then puts the
// previous clipboard content back.
static void RestoreMissing() {
    std::vector<std::wstring> pinned;
    {
        std::lock_guard<std::mutex> lock(g_pinnedMutex);
        pinned = g_pinnedItems;
    }
    if (pinned.empty()) {
        DiagLog(L"restore check: no pinned items in the mod list");
        return;
    }

    ULONGLONG now = GetTickCount64();
    if (g_lastRestoreTick && now - g_lastRestoreTick < 1500) {
        DiagLog(L"restore check: skipped, last restore was under 1.5s ago");
        return;
    }

    try {
        if (!wadt::Clipboard::IsHistoryEnabled()) {
            DiagLog(L"restore skipped, clipboard history is off");
            return;
        }

        std::vector<std::wstring> texts;
        wadt::ClipboardHistoryItem top{nullptr};
        if (!ReadHistory(texts, top)) {
            DiagLog(L"restore skipped, history read failed");
            return;
        }

        std::vector<std::wstring> missing;
        for (auto const& p : pinned) {
            if (std::find(texts.begin(), texts.end(), p) != texts.end()) {
                continue;
            }
            int& attempts = g_restoreAttempts[p];
            if (attempts >= 3) {
                DiagLog(L"restore skipped one item, 3 attempts used len=%zu",
                        p.size());
                continue;
            }
            attempts++;
            missing.push_back(p);
        }
        if (missing.empty()) {
            DiagLog(L"restore check: pinned=%zu historyTexts=%zu none missing",
                    pinned.size(), texts.size());
            return;
        }

        std::wstring current;
        bool haveCurrent = Win32GetClipboardText(current) && !current.empty();

        for (auto const& m : missing) {
            if (g_unloading) {
                return;
            }
            SetClipboardTextForRestore(m);
            WaitForSingleObject(g_stopEvent, 350);
        }

        const wchar_t* restored = L"none";
        if (haveCurrent) {
            SetClipboardTextForRestore(current);
            restored = L"text";
        } else if (top) {
            try {
                wadt::Clipboard::SetHistoryItemAsContent(top);
                restored = L"history-item";
            } catch (...) {
                restored = L"history-item-failed";
            }
        }
        WaitForSingleObject(g_stopEvent, 300);

        std::vector<std::wstring> after;
        wadt::ClipboardHistoryItem topAfter{nullptr};
        size_t stillMissing = CountMissing(pinned, after);
        if (ReadHistory(after, topAfter)) {
            stillMissing = CountMissing(pinned, after);
        }
        DiagLog(
            L"restore pinned=%zu missingBefore=%zu stillMissing=%zu "
            L"restoredCurrent=%ls",
            pinned.size(), missing.size(), stillMissing, restored);
        g_lastRestoreTick = GetTickCount64();
    } catch (...) {
        DiagLog(L"restore error hr=%08X", winrt::to_hresult());
        g_lastRestoreTick = GetTickCount64();
    }
}

static DWORD WINAPI WorkerThreadProc(LPVOID) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
    }
    g_clipOwner = CreateWindowExW(0, L"STATIC", L"ClipboardPinOwner", 0, 0, 0,
                                  0, 0, HWND_MESSAGE, nullptr, nullptr,
                                  nullptr);
    DiagLog(L"worker started clipboardOwner=%d", g_clipOwner ? 1 : 0);
    HANDLE handles[2] = {g_stopEvent, g_workEvent};
    while (!g_unloading) {
        DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (wait != WAIT_OBJECT_0 + 1) {
            break;
        }
        std::vector<std::wstring> pins;
        bool restore = false;
        {
            std::lock_guard<std::mutex> lock(g_workMutex);
            pins.swap(g_pinQueue);
            restore = g_restoreRequested;
            g_restoreRequested = false;
            if (g_resetAttempts) {
                g_restoreAttempts.clear();
                g_resetAttempts = false;
            }
        }
        for (auto const& label : pins) {
            if (g_unloading) {
                break;
            }
            ResolveAndPin(label);
        }
        if (restore && !g_unloading) {
            RestoreMissing();
        }
    }
    if (g_clipOwner) {
        DestroyWindow(g_clipOwner);
        g_clipOwner = nullptr;
    }
    return 0;
}

////////////////////////////////////////////////////////////////////////////////
// JavaScript payload injected into the Clipboard History WebView
//
// The script puts messages in window.__whClipPinQ. The mod reads that queue
// with InvokeScriptAsync every 400 ms. These are the messages:
//   PIN:<preview label>    the item was pinned by the mod
//   UNPIN:<preview label>  the item was unpinned or deleted
//   CHECK                  the item list changed, restore missing pinned text
//   DROP:<preview label>   Windows holds the pin now, drop the mod copy
//   LOG:<text>             a diagnostic line (numbers and fixed words only)
//   PROBE                  sent once through window.external.notify

static const wchar_t kInjectScript[] = LR"JS(
(function() {
    var cfg = __WH_CFG__;
    window.__whClipPinConfig = cfg;

    var VER = '0.1.3';
    if (window.__whClipPinInstalled && window.__whClipPinVersion !== VER) {
        // An older copy of this script is still in the page. Native code
        // reloads the page so only one copy runs.
        return 'stale';
    }

    // Messages wait in a queue. Native code drains it with InvokeScriptAsync.
    // window.external.notify is not used for messages, because ScriptNotify
    // never fired on the panel page in version 0.1.1.
    if (!window.__whClipPinQ) {
        window.__whClipPinQ = [];
    }
    function notifyHost(msg) {
        try {
            var q = window.__whClipPinQ;
            q.push(String(msg).replace(/\u0001/g, ' '));
            if (q.length > 400) {
                q.splice(0, q.length - 400);
            }
        } catch (e) {}
    }

    // Diagnostic lines never contain item text. Only numbers and fixed words.
    function log(msg) {
        notifyHost('LOG:js ' + msg);
    }

    function norm(s) {
        s = String(s || '').replace(/\s+/g, '');
        s = s.replace(/(\u2026|\.\.\.)$/, '');
        return s.substring(0, 60);
    }

    var fbKeys = {};
    function setKeysFromList(list) {
        fbKeys = {};
        for (var i = 0; i < list.length; i++) {
            var k = norm(list[i]);
            if (k) {
                fbKeys[k] = true;
            }
        }
    }
    setKeysFromList(cfg.fallbackPinned || []);

    if (window.__whClipPinInstalled) {
        if (typeof window.__whClipPinSetKeys === 'function') {
            window.__whClipPinSetKeys(cfg.fallbackPinned || []);
        }
        if (typeof window.__whClipPinRefresh === 'function') {
            window.__whClipPinRefresh();
        }
        return 'updated';
    }
    window.__whClipPinInstalled = true;
    window.__whClipPinVersion = VER;
    window.__whClipPinSetKeys = setKeysFromList;

    function isFallbackPinned(label) {
        var k = norm(label);
        return !!(k && fbKeys[k]);
    }

    function setFallbackPinned(label, pinned) {
        var k = norm(label);
        if (!k) {
            return;
        }
        if (pinned) {
            fbKeys[k] = true;
        } else {
            delete fbKeys[k];
        }
    }

    function ensureStyle() {
        if (document.getElementById('wh-clip-pin-style')) {
            return;
        }
        var style = document.createElement('style');
        style.id = 'wh-clip-pin-style';
        // The panel's own CSS for its action buttons draws size, hover, press,
        // focus and color. The mod adds only the pointer cursor.
        style.textContent = '.wh-clip-pin-btn { cursor: pointer; }';
        (document.head || document.documentElement).appendChild(style);
    }

    // The panel draws its own pin action with a glyph from its private icon
    // font. U+E840 is Pin. U+F676 is Unpin, which the panel shows on pinned
    // items. The mod uses the same glyphs and the same font as the panel.
    var GLYPH_PIN = '\ue840';
    var GLYPH_UNPIN = '\uf676';
    var FALLBACK_ICON_FONT = "'Segoe Fluent Icons', 'Segoe MDL2 Assets', sans-serif";

    // Reads the icon font the panel set on one of its own action icons in the
    // same item, so the glyph matches exactly.
    function nativeIconFont(actionsList) {
        try {
            var icons = actionsList.querySelectorAll('li.clipboard-history-items-list-item-action > .clipboard-history-items-list-item-action-icon');
            for (var i = 0; i < icons.length; i++) {
                if (icons[i].parentNode.getAttribute('data-wh-clip-pin') === '1') {
                    continue;
                }
                var f = icons[i].style && icons[i].style.fontFamily;
                if (f) {
                    return f;
                }
            }
        } catch (e) {}
        return '';
    }

    function getVm(el) {
        try {
            if (window.ko && typeof window.ko.dataFor === 'function') {
                return window.ko.dataFor(el);
            }
        } catch (e) {}
        return null;
    }

    function getItemText(li, vm) {
        try {
            if (vm && vm.label) {
                var val = (typeof vm.label === 'function') ? vm.label() : vm.label;
                if (typeof val === 'string' && val.length > 0) {
                    return val;
                }
            }
        } catch (e) {}
        var txt = li.querySelector('.clipboard-history-items-list-item-text');
        return txt ? (txt.textContent || '') : '';
    }

    function allItems() {
        return document.querySelectorAll('li[ux-test-class="expanded-view-list-item"]');
    }

    function findVmById(id) {
        if (id === null || id === undefined) {
            return null;
        }
        var items = allItems();
        for (var i = 0; i < items.length; i++) {
            var v = getVm(items[i]);
            if (v && v.id === id) {
                return v;
            }
        }
        return null;
    }

    function vmPinned(vm) {
        try {
            return !!(vm && typeof vm.isPinned === 'function' && vm.isPinned() && !vm.__whMark);
        } catch (e) {}
        return false;
    }

    function isTextItem(vm) {
        try {
            return !!(vm && vm.availableFormats && vm.availableFormats.indexOf('Text') >= 0);
        } catch (e) {}
        return false;
    }

    function errName(e) {
        try {
            if (e && e.name) {
                return String(e.name).replace(/[^A-Za-z0-9_]/g, '').substring(0, 40);
            }
        } catch (x) {}
        return typeof e;
    }

    // Reports whether the panel itself would show a pin or unpin action.
    function nativeActionInfo(vm) {
        var pinOn = 'na';
        var unpinOn = 'na';
        try {
            var acts = (typeof vm.actions === 'function') ? vm.actions() : vm.actions;
            for (var i = 0; acts && i < acts.length; i++) {
                var a = acts[i];
                if (a.id === 2 && typeof a.isEnabled === 'function') {
                    pinOn = !!a.isEnabled();
                }
                if (a.id === 3 && typeof a.isEnabled === 'function') {
                    unpinOn = !!a.isEnabled();
                }
            }
        } catch (e) {}
        return 'nativePinEnabled=' + pinOn + ' nativeUnpinEnabled=' + unpinOn;
    }

    function hasVisibleNativePinButton(actionsList) {
        if (!actionsList) {
            return false;
        }
        var children = actionsList.querySelectorAll('li.clipboard-history-items-list-item-action');
        for (var i = 0; i < children.length; i++) {
            var el = children[i];
            if (el.getAttribute('data-wh-clip-pin') === '1') {
                continue;
            }
            var rect = el.getBoundingClientRect();
            if (rect.width <= 0 || rect.height <= 0) {
                continue;
            }
            var actionVm = getVm(el);
            if (actionVm && (actionVm.id === 2 || actionVm.id === 3)) {
                return true;
            }
            var icon = el.querySelector('.clipboard-history-items-list-item-action-icon');
            if (icon) {
                var t = icon.textContent || '';
                if (t.indexOf('\ue840') >= 0 || t.indexOf('\uf676') >= 0) {
                    return true;
                }
            }
        }
        return false;
    }

    function isItemPinned(vm, text) {
        return vmPinned(vm) || isFallbackPinned(text);
    }

    function updateButtonVisual(btn, pinned) {
        if (!btn || btn.getAttribute('data-wh-clip-pin') !== '1') {
            return;
        }
        btn.setAttribute('data-pinned', pinned ? '1' : '0');
        btn.setAttribute('aria-label', pinned ? 'Unpin item' : 'Pin item');
        btn.setAttribute('data-tooltip', pinned ? 'Unpin item' : 'Pin item');
        var icon = btn.querySelector('.clipboard-history-items-list-item-action-icon');
        if (!icon) {
            icon = document.createElement('span');
            icon.className = 'clipboard-history-items-list-item-action-icon';
            btn.appendChild(icon);
        }
        var font = btn.getAttribute('data-wh-font') || FALLBACK_ICON_FONT;
        if (icon.style.fontFamily !== font) {
            icon.style.fontFamily = font;
        }
        var glyph = pinned ? GLYPH_UNPIN : GLYPH_PIN;
        if (icon.textContent !== glyph) {
            icon.textContent = glyph;
        }
    }

    // Marks an item pinned in the panel's own view model, so the panel treats
    // it like a pinned item: its Unpin action state, its pinned screen reader
    // label and the Clear all animation (which skips pinned items). The panel
    // has no Pinned tab or pinned color of its own to switch on. A native
    // refresh builds a new item with the Windows value, so the scan sets the
    // mark again. Only the mod's own pins carry the mark.
    function setVmMark(vm, on) {
        try {
            if (!vm || typeof vm.isPinned !== 'function') {
                return;
            }
            if (on) {
                if (!vm.isPinned()) {
                    vm.__whMark = true;
                    vm.isPinned(true);
                }
            } else if (vm.__whMark) {
                vm.__whMark = false;
                vm.isPinned(false);
            }
        } catch (e) {}
    }

    var clickCount = 0;
    var pendingIds = {};

    // Handles one click on the mod button, or on the panel's own pin button.
    // The mod saves text items in its own list first, so the pin holds even
    // when Windows ignores the system pin call. The system call still runs, and
    // its result is logged.
    function handlePinClick(ev, li, btn, source) {
        ev.preventDefault();
        ev.stopPropagation();
        if (typeof ev.stopImmediatePropagation === 'function') {
            ev.stopImmediatePropagation();
        }
        clickCount++;

        var vm = getVm(li);
        var id = vm ? vm.id : null;
        var label = getItemText(li, vm);
        var sysBefore = vmPinned(vm);
        var fbBefore = isFallbackPinned(label);
        var wantPin = !(sysBefore || fbBefore);
        var textItem = label.length > 0 && isTextItem(vm);
        var head = 'click#' + clickCount + ' src=' + source +
                   ' len=' + label.length +
                   ' want=' + (wantPin ? 'pin' : 'unpin') +
                   ' text=' + textItem +
                   ' isPinnedBefore=' + sysBefore +
                   ' modPinnedBefore=' + fbBefore + ' ' +
                   (vm ? nativeActionInfo(vm) : 'noVm=true');
        log(head + ' stage=received');

        var fallbackChosen = 'none';
        if (wantPin) {
            if (textItem) {
                setFallbackPinned(label, true);
                notifyHost('PIN:' + label);
                fallbackChosen = 'modPin';
            }
        } else {
            setFallbackPinned(label, false);
            setVmMark(vm, false);
            notifyHost('UNPIN:' + label);
            fallbackChosen = 'modUnpin';
        }
        updateButtonVisual(btn, wantPin ? textItem : vmPinned(vm));
        log(head + ' stage=modList fallback=' + fallbackChosen);

        if (!vm || typeof vm.pinUnpinAsync !== 'function') {
            if (wantPin && textItem) {
                setVmMark(vm, true);
            }
            log(head + ' stage=system call=none');
            return;
        }
        if (!wantPin && !sysBefore) {
            // Only the mod held this pin. Nothing to do in Windows.
            return;
        }

        var sysResult = 'pending';
        var done = false;
        // While the system call is being checked, the scan must not mark the
        // item, or the check could not tell the Windows pin from the mod mark.
        if (id !== null) {
            pendingIds[id] = true;
        }
        function verify() {
            if (done) {
                return;
            }
            done = true;
            if (id !== null) {
                delete pendingIds[id];
            }
            var vm2 = findVmById(id) || vm;
            var after = vmPinned(vm2);
            var ok = (after === wantPin);
            if (!ok) {
                // The panel sets the in-progress flag and only clears it when
                // the history changes. Clear it so the item is usable again.
                try {
                    if (vm2 && typeof vm2.isPinUnpinInProgress === 'function') {
                        vm2.isPinUnpinInProgress(false);
                    }
                } catch (e) {}
            }
            if (!ok && wantPin && textItem) {
                // Windows did not pin it. The panel still shows it as pinned.
                setVmMark(vm2, true);
            }
            log(head + ' stage=system call=' + sysResult +
                ' isPinnedAfter=' + after + ' result=' + (ok ? 'ok' : 'noChange') +
                ' fallback=' + fallbackChosen);
            if (ok && wantPin && textItem) {
                // Windows holds the pin. Drop the mod copy so the two lists
                // can't disagree when you unpin from the panel itself.
                setFallbackPinned(label, false);
                setVmMark(vm2, false);
                notifyHost('DROP:' + label);
            }
            updateButtonVisual(btn, isItemPinned(vm2, label));
        }

        try {
            var promise = vm.pinUnpinAsync(wantPin);
            if (promise && typeof promise.then === 'function') {
                promise.then(function() {
                    sysResult = 'resolved';
                }, function(err) {
                    sysResult = 'rejected:' + errName(err);
                    verify();
                });
            } else {
                sysResult = 'returned';
            }
            window.setTimeout(verify, cfg.checkDelayMs);
        } catch (e) {
            sysResult = 'threw:' + errName(e);
            window.setTimeout(verify, 0);
        }
    }

    function itemOf(el) {
        return (el && el.closest) ? el.closest('li[ux-test-class="expanded-view-list-item"]') : null;
    }

    // Finds out whether an event target is the mod button or the panel's own
    // pin or unpin button.
    function pinTargetOf(t) {
        try {
            if (!t || !t.closest) {
                return null;
            }
            var curCfg = window.__whClipPinConfig || cfg;
            if (!curCfg.enabled) {
                return null;
            }
            var modBtn = t.closest('li[data-wh-clip-pin="1"]');
            if (modBtn) {
                var li1 = itemOf(modBtn);
                return li1 ? {li: li1, btn: modBtn, src: 'mod'} : null;
            }
            var act = t.closest('li.clipboard-history-items-list-item-action');
            if (act) {
                var avm = getVm(act);
                if (avm && (avm.id === 2 || avm.id === 3)) {
                    var li2 = itemOf(act);
                    return li2 ? {li: li2, btn: null, src: 'native'} : null;
                }
            }
        } catch (e) {}
        return null;
    }

    // One listener on the document in the capture phase. It keeps working when
    // Knockout draws the list again.
    function swallowPress(ev) {
        var p = pinTargetOf(ev.target);
        if (p) {
            ev.stopPropagation();
        }
    }
    ['pointerdown', 'pointerup', 'mousedown', 'mouseup'].forEach(function(type) {
        document.addEventListener(type, swallowPress, true);
    });
    document.addEventListener('click', function(ev) {
        var p = pinTargetOf(ev.target);
        if (p) {
            try {
                handlePinClick(ev, p.li, p.btn, p.src);
            } catch (e) {
                log('click handler threw ' + errName(e));
            }
        }
    }, true);
    document.addEventListener('keydown', function(ev) {
        if (ev.key !== 'Enter' && ev.key !== ' ') {
            return;
        }
        var t = ev.target;
        if (t && t.getAttribute && t.getAttribute('data-wh-clip-pin') === '1') {
            var p = pinTargetOf(t);
            if (p) {
                try {
                    handlePinClick(ev, p.li, p.btn, 'modKey');
                } catch (e) {
                    log('key handler threw ' + errName(e));
                }
            }
        }
    }, true);

    // Deleting a pinned item with its delete button must unpin it, or the mod
    // would bring it back.
    document.addEventListener('click', function(ev) {
        try {
            var t = ev.target;
            var actionLi = (t && t.closest) ? t.closest('li.clipboard-history-items-list-item-action') : null;
            if (!actionLi || actionLi.getAttribute('data-wh-clip-pin') === '1') {
                return;
            }
            var avm = getVm(actionLi);
            if (!avm || avm.id !== 0) {
                return;
            }
            var itemLi = actionLi.closest('li[ux-test-class="expanded-view-list-item"]');
            if (!itemLi) {
                return;
            }
            var label = getItemText(itemLi, getVm(itemLi));
            if (isFallbackPinned(label)) {
                setFallbackPinned(label, false);
                setVmMark(getVm(itemLi), false);
                notifyHost('UNPIN:' + label);
                log('delete click on mod pinned item len=' + label.length + ' result=unpinned');
            }
        } catch (e) {}
    }, true);

    var diagSent = false;
    var lastCount = -1;
    var checkTimer = null;

    function requestCheck() {
        if (checkTimer) {
            return;
        }
        checkTimer = window.setTimeout(function() {
            checkTimer = null;
            notifyHost('CHECK');
        }, cfg.checkDebounceMs);
    }

    function scan() {
        var curCfg = window.__whClipPinConfig || cfg;
        ensureStyle();

        var items = allItems();
        var nativePinCount = 0;
        var addedCount = 0;
        var hasPinFn = false;

        if (items.length !== lastCount) {
            log('item count changed from ' + lastCount + ' to ' + items.length);
            lastCount = items.length;
            requestCheck();
        }

        for (var i = 0; i < items.length; i++) {
            var li = items[i];
            var actionsList = li.querySelector('.clipboard-history-items-list-item-actions-primary-view');
            if (!actionsList) {
                continue;
            }
            var vm = getVm(li);
            if (!vm || typeof vm.id !== 'string' || typeof vm.isPinned !== 'function') {
                continue;
            }
            if (typeof vm.pinUnpinAsync === 'function') {
                hasPinFn = true;
            }

            var existingBtn = actionsList.querySelector('li[data-wh-clip-pin="1"]');
            if (!curCfg.enabled) {
                setVmMark(vm, false);
                if (existingBtn && existingBtn.parentNode) {
                    existingBtn.parentNode.removeChild(existingBtn);
                }
                continue;
            }
            // Keep the panel's own view model in step with the mod list.
            if (!pendingIds[vm.id]) {
                setVmMark(vm, isTextItem(vm) && isFallbackPinned(getItemText(li, vm)));
            }

            var hasNative = hasVisibleNativePinButton(actionsList);
            if (hasNative) {
                nativePinCount++;
            }

            if (hasNative && !curCfg.alwaysShowButton) {
                if (existingBtn && existingBtn.parentNode) {
                    existingBtn.parentNode.removeChild(existingBtn);
                }
                continue;
            }

            var text = getItemText(li, vm);
            var pinned = isItemPinned(vm, text);

            if (!existingBtn) {
                var btn = document.createElement('li');
                btn.setAttribute('role', 'button');
                btn.setAttribute('tabindex', '0');
                btn.setAttribute('data-custom-tabindex', '2');
                btn.setAttribute('data-wh-clip-pin', '1');
                btn.setAttribute('data-wh-font', nativeIconFont(actionsList));
                btn.className = 'clipboard-history-items-list-item-action wh-clip-pin-btn';
                updateButtonVisual(btn, pinned);
                actionsList.appendChild(btn);
                addedCount++;
            } else if (existingBtn.getAttribute('data-pinned') !== (pinned ? '1' : '0') ||
                       !existingBtn.querySelector('.clipboard-history-items-list-item-action-icon')) {
                updateButtonVisual(existingBtn, pinned);
            }
        }

        var modTotal = document.querySelectorAll('li[data-wh-clip-pin="1"]').length;
        if (addedCount > 0) {
            log('buttons created=' + addedCount + ' modButtonsNow=' + modTotal +
                ' nativePinButtons=' + nativePinCount + ' items=' + items.length);
        }
        if (!diagSent && items.length > 0) {
            diagSent = true;
            log('panel items=' + items.length + ' ko=' + (!!window.ko) +
                ' pinFn=' + hasPinFn + ' nativePinButtons=' + nativePinCount +
                ' added=' + addedCount + ' modButtonsNow=' + modTotal);
        }
    }

    window.__whClipPinRefresh = scan;

    var timer = null;
    function scheduleScan() {
        if (timer) {
            return;
        }
        timer = window.setTimeout(function() {
            timer = null;
            scan();
        }, 50);
    }

    if (document.body && typeof MutationObserver === 'function') {
        var obs = new MutationObserver(scheduleScan);
        obs.observe(document.body, { childList: true, subtree: true });
    }
    // Safety net in case a mutation slips past the observer.
    window.setInterval(scheduleScan, 1500);

    var hasExt = false;
    try {
        hasExt = !!(window.external && typeof window.external.notify === 'function');
        if (hasExt) {
            window.external.notify('PROBE');
        }
    } catch (e) {}
    log('script installed version=' + VER + ' ext=' + hasExt + ' ko=' + (!!window.ko) +
        ' readyState=' + document.readyState + ' items=' + allItems().length);
    scan();
    return 'installed';
})();
)JS";

static std::wstring BuildInjectScript() {
    std::wstring cfg = L"{enabled:";
    cfg += g_settings.enabled.load() ? L"true" : L"false";
    cfg += L",alwaysShowButton:";
    cfg += g_settings.alwaysShowButton.load() ? L"true" : L"false";
    cfg += L",diag:";
    cfg += L"true";
    cfg += L",checkDelayMs:" + std::to_wstring(kCheckDelayMs);
    cfg += L",checkDebounceMs:800";
    cfg += L",fallbackPinned:" + BuildFallbackPinnedJsonArray();
    cfg += L"}";

    std::wstring script = kInjectScript;
    const std::wstring placeholder = L"__WH_CFG__";
    size_t pos = script.find(placeholder);
    if (pos != std::wstring::npos) {
        script.replace(pos, placeholder.size(), cfg);
    }
    return script;
}

////////////////////////////////////////////////////////////////////////////////
// Visual tree diagnostic logging and WebView tracking

struct TrackedWebView {
    InstanceHandle handle = 0;
    winrt::weak_ref<wuxc::WebView> weakView;
    winrt::event_token navToken{};
    winrt::event_token domToken{};
    winrt::event_token notifyToken{};
    bool eventsAttached = false;
    // Agile, so the poll thread can queue work onto the WebView's own thread.
    winrt::Windows::UI::Core::CoreDispatcher dispatcher{nullptr};
    // Set while a poll for this WebView is still running.
    std::shared_ptr<std::atomic<bool>> pollBusy =
        std::make_shared<std::atomic<bool>>(false);
};

static std::mutex g_webViewsMutex;
static std::vector<TrackedWebView> g_webViews;

static void LogSubtree(wux::DependencyObject const& obj, int depth) {
    if (!obj || depth > 12) {
        return;
    }

    winrt::hstring typeName = winrt::get_class_name(obj);
    winrt::hstring elemName;
    if (auto fe = obj.try_as<wux::FrameworkElement>()) {
        elemName = fe.Name();
    }

    std::wstring indent(static_cast<size_t>(depth * 2), L' ');
    Wh_Log(L"[Tree] %s%s name='%s'", indent.c_str(), typeName.c_str(),
           elemName.c_str());

    int count = wuxm::VisualTreeHelper::GetChildrenCount(obj);
    for (int i = 0; i < count; i++) {
        auto child = wuxm::VisualTreeHelper::GetChild(obj, i);
        LogSubtree(child, depth + 1);
    }
}

// Handles one message from the panel script. Messages arrive through the poll
// queue. ScriptNotify only delivers PROBE, to show whether it ever fires.
static void HandleScriptNotify(std::wstring_view value) {
    if (value.rfind(L"PIN:", 0) == 0) {
        // The label is a short preview. The worker finds the full text.
        DiagLog(L"native recv PIN labelLen=%zu", value.size() - 4);
        RequestPinResolve(std::wstring(value.substr(4)));
    } else if (value.rfind(L"UNPIN:", 0) == 0) {
        DiagLog(L"native recv UNPIN labelLen=%zu", value.size() - 6);
        RemoveFallbackPinnedByLabel(std::wstring(value.substr(6)));
    } else if (value.rfind(L"DROP:", 0) == 0) {
        DiagLog(L"native recv DROP labelLen=%zu (Windows holds the pin)",
                value.size() - 5);
        RemoveFallbackPinnedByLabel(std::wstring(value.substr(5)));
    } else if (value == L"CHECK") {
        DiagLog(L"native recv CHECK");
        RequestRestore(false);
    } else if (value == L"PROBE") {
        DiagLog(L"ScriptNotify works: PROBE received");
    } else if (value.rfind(L"LOG:", 0) == 0) {
        DiagWriteLine(value.substr(4));
    }
}

static std::atomic<int> g_staleReloads{0};

// Runs on the WebView's own thread.
static void InjectIntoWebView(wuxc::WebView const& webView) {
    if (!webView || g_unloading) {
        return;
    }
    try {
        std::wstring script = BuildInjectScript();
        DiagLog(L"inject start scriptLen=%zu", script.size());
        auto args = winrt::single_threaded_vector<winrt::hstring>(
            {winrt::hstring(script)});
        auto op = webView.InvokeScriptAsync(L"eval", args);
        auto weak = winrt::make_weak(webView);
        op.Completed([weak](wf::IAsyncOperation<winrt::hstring> const& asyncOp,
                            wf::AsyncStatus status) {
            if (status != wf::AsyncStatus::Completed) {
                DiagLog(L"inject result status=%d", static_cast<int>(status));
                return;
            }
            try {
                winrt::hstring res = asyncOp.GetResults();
                DiagLog(L"inject result=%ls", res.c_str());
                if (res == L"stale" && g_staleReloads.fetch_add(1) < 2) {
                    // An older script copy is in the page. Reload the page.
                    DiagLog(L"old script copy found, reloading the page");
                    auto args2 = winrt::single_threaded_vector<winrt::hstring>(
                        {winrt::hstring(L"location.reload()")});
                    if (auto view = weak.get()) {
                        view.InvokeScriptAsync(L"eval", args2);
                    }
                }
            } catch (...) {
                DiagLog(L"inject result error hr=%08X", winrt::to_hresult());
            }
        });
    } catch (...) {
        DiagLog(L"inject InvokeScriptAsync error hr=%08X", winrt::to_hresult());
    }
}

static void AttachToWebView(InstanceHandle handle,
                            wuxc::WebView const& webView) {
    if (!webView || g_unloading) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_webViewsMutex);
        for (auto const& entry : g_webViews) {
            if (entry.handle == handle) {
                return;
            }
        }
    }

    TrackedWebView tracked;
    tracked.handle = handle;
    tracked.weakView = winrt::make_weak(webView);
    bool threadAccess = false;
    try {
        tracked.dispatcher = webView.Dispatcher();
        threadAccess = tracked.dispatcher && tracked.dispatcher.HasThreadAccess();
    } catch (...) {
        DiagLog(L"webview dispatcher error hr=%08X", winrt::to_hresult());
    }

    try {
        tracked.domToken = webView.DOMContentLoaded(
            [](wuxc::WebView const& sender,
               wuxc::WebViewDOMContentLoadedEventArgs const&) {
                DiagLog(L"webview DOMContentLoaded");
                if (!g_unloading) {
                    RestoreFallbackPinnedItems();
                    InjectIntoWebView(sender);
                }
            });
        tracked.navToken = webView.NavigationCompleted(
            [](wuxc::WebView const& sender,
               wuxc::WebViewNavigationCompletedEventArgs const&) {
                DiagLog(L"webview NavigationCompleted");
                if (!g_unloading) {
                    RestoreFallbackPinnedItems();
                    InjectIntoWebView(sender);
                }
            });
        tracked.notifyToken = webView.ScriptNotify(
            [](wf::IInspectable const&, wuxc::NotifyEventArgs const& args) {
                if (!g_unloading) {
                    auto val = args.Value();
                    HandleScriptNotify(std::wstring_view(val.c_str(), val.size()));
                }
            });
        tracked.eventsAttached = true;
    } catch (...) {
        Wh_Log(L"AttachToWebView event hook error %08X", winrt::to_hresult());
    }

    bool eventsOk = tracked.eventsAttached;
    size_t total = 0;
    {
        std::lock_guard<std::mutex> lock(g_webViewsMutex);
        g_webViews.push_back(std::move(tracked));
        total = g_webViews.size();
    }

    DiagLog(L"webview attached handle=%llu events=%d uiThread=%d tracked=%zu",
            static_cast<unsigned long long>(handle), eventsOk ? 1 : 0,
            threadAccess ? 1 : 0, total);

    RestoreFallbackPinnedItems();
    InjectIntoWebView(webView);
}

// The poll script drains the message queue of the panel script. It returns an
// empty string when there is nothing to read, NOINST when the panel script is
// missing or from another version, and the messages joined by U+0001.
static const wchar_t kPollScript[] =
    LR"JS((function(){try{if(!window.__whClipPinInstalled||window.__whClipPinVersion!=='0.1.3'){return 'NOINST';}var q=window.__whClipPinQ;if(!q||!q.length){return '';}return q.splice(0,q.length).join('\u0001');}catch(e){return 'ERR:'+e;}})())JS";

static std::atomic<ULONGLONG> g_lastReinjectTick{0};
static std::atomic<long> g_pollOk{0};
static std::atomic<long> g_pollFail{0};
static std::atomic<long> g_pollMsgs{0};

static void HandlePollResult(winrt::hstring const& res,
                             winrt::weak_ref<wuxc::WebView> const& weak,
                             winrt::Windows::UI::Core::CoreDispatcher const&
                                 dispatcher) {
    long ok = g_pollOk.fetch_add(1) + 1;
    if (ok == 1) {
        DiagLog(L"poll works: first InvokeScriptAsync poll completed");
    }
    std::wstring_view v(res.c_str(), res.size());
    if (v.empty()) {
        return;
    }
    if (v == L"NOINST") {
        ULONGLONG now = GetTickCount64();
        ULONGLONG last = g_lastReinjectTick.load();
        if (now - last > 2000 && g_lastReinjectTick.compare_exchange_strong(
                                     last, now)) {
            DiagLog(L"poll: panel script missing, injecting again");
            try {
                dispatcher.RunAsync(
                    winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,
                    [weak]() {
                        if (auto view = weak.get()) {
                            InjectIntoWebView(view);
                        }
                    });
            } catch (...) {
                DiagLog(L"poll: reinject dispatch error hr=%08X",
                        winrt::to_hresult());
            }
        }
        return;
    }
    if (v.rfind(L"ERR:", 0) == 0) {
        DiagLog(L"poll script error len=%zu", v.size());
        return;
    }
    size_t count = 0;
    size_t start = 0;
    while (start <= v.size()) {
        size_t end = v.find(L'\u0001', start);
        if (end == std::wstring_view::npos) {
            end = v.size();
        }
        std::wstring_view msg = v.substr(start, end - start);
        if (!msg.empty()) {
            count++;
            HandleScriptNotify(msg);
        }
        start = end + 1;
    }
    g_pollMsgs.fetch_add(static_cast<long>(count));
}

// Runs on the WebView's thread.
static void PollWebView(wuxc::WebView const& view,
                        winrt::weak_ref<wuxc::WebView> const& weak,
                        winrt::Windows::UI::Core::CoreDispatcher const&
                            dispatcher,
                        std::shared_ptr<std::atomic<bool>> const& busy) {
    try {
        auto args = winrt::single_threaded_vector<winrt::hstring>(
            {winrt::hstring(kPollScript)});
        auto op = view.InvokeScriptAsync(L"eval", args);
        op.Completed([weak, dispatcher, busy](
                         wf::IAsyncOperation<winrt::hstring> const& asyncOp,
                         wf::AsyncStatus status) {
            busy->store(false);
            if (status != wf::AsyncStatus::Completed) {
                long n = g_pollFail.fetch_add(1) + 1;
                if (n == 1 || n % 100 == 0) {
                    DiagLog(L"poll failed status=%d count=%ld",
                            static_cast<int>(status), n);
                }
                return;
            }
            try {
                HandlePollResult(asyncOp.GetResults(), weak, dispatcher);
            } catch (...) {
                long n = g_pollFail.fetch_add(1) + 1;
                if (n == 1 || n % 100 == 0) {
                    DiagLog(L"poll result error hr=%08X count=%ld",
                            winrt::to_hresult(), n);
                }
            }
        });
    } catch (...) {
        busy->store(false);
        long n = g_pollFail.fetch_add(1) + 1;
        if (n == 1 || n % 100 == 0) {
            DiagLog(L"poll InvokeScriptAsync error hr=%08X count=%ld",
                    winrt::to_hresult(), n);
        }
    }
}

static void PollOnce() {
    struct Target {
        winrt::weak_ref<wuxc::WebView> weak;
        winrt::Windows::UI::Core::CoreDispatcher dispatcher{nullptr};
        std::shared_ptr<std::atomic<bool>> busy;
    };
    std::vector<Target> targets;
    {
        std::lock_guard<std::mutex> lock(g_webViewsMutex);
        for (auto const& entry : g_webViews) {
            targets.push_back({entry.weakView, entry.dispatcher, entry.pollBusy});
        }
    }
    for (auto& t : targets) {
        if (!t.dispatcher || t.busy->exchange(true)) {
            continue;
        }
        try {
            auto weak = t.weak;
            auto dispatcher = t.dispatcher;
            auto busy = t.busy;
            dispatcher.RunAsync(
                winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,
                [weak, dispatcher, busy]() {
                    if (auto view = weak.get()) {
                        PollWebView(view, weak, dispatcher, busy);
                    } else {
                        busy->store(false);
                    }
                });
        } catch (...) {
            t.busy->store(false);
            DiagLog(L"poll dispatch error hr=%08X", winrt::to_hresult());
        }
    }
}

static std::atomic<long> g_vtcAdds{0};
static HANDLE g_pollThread = nullptr;

static DWORD WINAPI PollThreadProc(LPVOID) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
    }
    ULONGLONG begin = GetTickCount64();
    int waitLogs = 0;
    ULONGLONG lastSummary = begin;
    while (!g_unloading) {
        if (WaitForSingleObject(g_stopEvent, 400) == WAIT_OBJECT_0) {
            break;
        }
        PollOnce();

        ULONGLONG now = GetTickCount64();
        size_t tracked = 0;
        {
            std::lock_guard<std::mutex> lock(g_webViewsMutex);
            tracked = g_webViews.size();
        }
        if (tracked == 0 && waitLogs < 6 &&
            now - begin >= 5000ULL * (waitLogs + 1)) {
            waitLogs++;
            DiagLog(L"waiting for the panel WebView: tracked=0 tap=%d "
                    L"xamlElementsSeen=%ld",
                    g_tapInjected.load() ? 1 : 0, g_vtcAdds.load());
        }
        if (now - lastSummary >= 60000) {
            lastSummary = now;
            DiagLog(L"poll summary tracked=%zu ok=%ld fail=%ld messages=%ld",
                    tracked, g_pollOk.load(), g_pollFail.load(),
                    g_pollMsgs.load());
        }
    }
    return 0;
}

static void DetachAllWebViews() {
    std::vector<TrackedWebView> copy;
    {
        std::lock_guard<std::mutex> lock(g_webViewsMutex);
        copy.swap(g_webViews);
    }

    for (auto& entry : copy) {
        if (!entry.eventsAttached) {
            continue;
        }
        try {
            if (auto view = entry.weakView.get()) {
                auto dispatcher = view.Dispatcher();
                auto domToken = entry.domToken;
                auto navToken = entry.navToken;
                auto notifyToken = entry.notifyToken;
                if (dispatcher) {
                    dispatcher.RunAsync(
                        winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,
                        [view, domToken, navToken, notifyToken]() {
                            try {
                                view.DOMContentLoaded(domToken);
                                view.NavigationCompleted(navToken);
                                view.ScriptNotify(notifyToken);
                            } catch (...) {
                            }
                        });
                }
            }
        } catch (...) {
        }
    }
}

static void RefreshAllWebViews() {
    std::vector<winrt::weak_ref<wuxc::WebView>> views;
    {
        std::lock_guard<std::mutex> lock(g_webViewsMutex);
        for (auto const& entry : g_webViews) {
            views.push_back(entry.weakView);
        }
    }

    for (auto const& weak : views) {
        try {
            if (auto view = weak.get()) {
                auto dispatcher = view.Dispatcher();
                if (dispatcher) {
                    dispatcher.RunAsync(
                        winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,
                        [view]() { InjectIntoWebView(view); });
                }
            }
        } catch (...) {
        }
    }
}

////////////////////////////////////////////////////////////////////////////////
// XAML diagnostics TAP (adapted from ExplorerTAP / Windows 11 Taskbar Styler)

// {9A4F2C18-7D3E-4E91-B5C2-8F1A6D4E3B27}
static constexpr CLSID CLSID_ClipboardPinTAP = {
    0x9a4f2c18,
    0x7d3e,
    0x4e91,
    {0xb5, 0xc2, 0x8f, 0x1a, 0x6d, 0x4e, 0x3b, 0x27}};

class VisualTreeWatcher
    : public winrt::implements<VisualTreeWatcher,
                               IVisualTreeServiceCallback2,
                               winrt::non_agile> {
   public:
    explicit VisualTreeWatcher(winrt::com_ptr<IUnknown> site)
        : m_xamlDiagnostics(site.as<IXamlDiagnostics>()) {
        AddRef();
        HANDLE thread = CreateThread(nullptr, 0, AdviseThreadProc, this, 0,
                                     nullptr);
        if (thread) {
            std::lock_guard<std::mutex> lock(g_adviseThreadsMutex);
            g_adviseThreads.push_back(thread);
        } else {
            Release();
        }
    }

    static DWORD WINAPI AdviseThreadProc(LPVOID lpParam) {
        auto* watcher = static_cast<VisualTreeWatcher*>(lpParam);
        try {
            auto service = watcher->m_xamlDiagnostics.as<IVisualTreeService3>();
            HRESULT hr = service->AdviseVisualTreeChange(watcher);
            if (FAILED(hr)) {
                Wh_Log(L"AdviseVisualTreeChange failed %08X", hr);
            }
        } catch (...) {
            Wh_Log(L"AdviseVisualTreeChange exception %08X",
                   winrt::to_hresult());
        }
        watcher->Release();
        return 0;
    }

    void UnadviseVisualTreeChange() {
        try {
            auto service = m_xamlDiagnostics.as<IVisualTreeService3>();
            service->UnadviseVisualTreeChange(this);
        } catch (...) {
        }
    }

   private:
    HRESULT STDMETHODCALLTYPE
    OnVisualTreeChange(ParentChildRelation relation,
                       VisualElement element,
                       VisualMutationType mutationType) override try {
        if (g_unloading) {
            return S_OK;
        }

        if (mutationType == Add) {
            g_vtcAdds.fetch_add(1);
            if (g_settings.logVisualTree.load()) {
                Wh_Log(L"[VTC Add] handle=%llu parent=%llu type=%s name=%s",
                       static_cast<unsigned long long>(element.Handle),
                       static_cast<unsigned long long>(relation.Parent),
                       element.Type ? element.Type : L"",
                       element.Name ? element.Name : L"");
            }

            wf::IInspectable inspectable;
            HRESULT hr = m_xamlDiagnostics->GetIInspectableFromHandle(
                element.Handle,
                reinterpret_cast<::IInspectable**>(
                    winrt::put_abi(inspectable)));
            if (SUCCEEDED(hr) && inspectable) {
                if (auto webView = inspectable.try_as<wuxc::WebView>()) {
                    AttachToWebView(element.Handle, webView);
                } else if (g_settings.logVisualTree.load() &&
                           relation.Parent == 0) {
                    if (auto depObj =
                            inspectable.try_as<wux::DependencyObject>()) {
                        LogSubtree(depObj, 0);
                    }
                }
            }
        } else if (mutationType == Remove) {
            std::lock_guard<std::mutex> lock(g_webViewsMutex);
            g_webViews.erase(
                std::remove_if(g_webViews.begin(), g_webViews.end(),
                               [&](TrackedWebView const& e) {
                                   return e.handle == element.Handle;
                               }),
                g_webViews.end());
        }

        return S_OK;
    } catch (...) {
        Wh_Log(L"OnVisualTreeChange error %08X", winrt::to_hresult());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE
    OnElementStateChanged(InstanceHandle,
                          VisualElementState,
                          LPCWSTR) noexcept override {
        return S_OK;
    }

    winrt::com_ptr<IXamlDiagnostics> m_xamlDiagnostics;
};

[[clang::no_destroy]] static winrt::com_ptr<VisualTreeWatcher>
    g_visualTreeWatcher;
static SRWLOCK g_visualTreeWatcherLock = SRWLOCK_INIT;

static winrt::com_ptr<VisualTreeWatcher> ExchangeVisualTreeWatcher(
    winrt::com_ptr<VisualTreeWatcher> watcher) {
    AcquireSRWLockExclusive(&g_visualTreeWatcherLock);
    std::swap(g_visualTreeWatcher, watcher);
    ReleaseSRWLockExclusive(&g_visualTreeWatcherLock);
    return watcher;
}

class ClipboardPinTAP
    : public winrt::implements<ClipboardPinTAP,
                               IObjectWithSite,
                               winrt::non_agile> {
   public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) override try {
        if (auto previous = ExchangeVisualTreeWatcher(nullptr)) {
            previous->UnadviseVisualTreeChange();
        }
        m_site.copy_from(pUnkSite);
        if (m_site) {
            FreeLibrary(GetCurrentModuleHandle());
            ExchangeVisualTreeWatcher(
                winrt::make_self<VisualTreeWatcher>(m_site));
        }
        return S_OK;
    } catch (...) {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid,
                                      void** ppvSite) noexcept override {
        return m_site.as(riid, ppvSite);
    }

   private:
    winrt::com_ptr<IUnknown> m_site;
};

template <class T>
struct SimpleFactory
    : winrt::implements<SimpleFactory<T>, IClassFactory, winrt::non_agile> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter,
                                             REFIID riid,
                                             void** ppvObject) override try {
        if (pUnkOuter) {
            return CLASS_E_NOAGGREGATION;
        }
        *ppvObject = nullptr;
        return winrt::make<T>().as(riid, ppvObject);
    } catch (...) {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override {
        return S_OK;
    }
};

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdll-attribute-on-redeclaration"

__declspec(dllexport) _Use_decl_annotations_ STDAPI
    DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) try {
    if (rclsid == CLSID_ClipboardPinTAP) {
        *ppv = nullptr;
        return winrt::make<SimpleFactory<ClipboardPinTAP>>().as(riid, ppv);
    }
    return CLASS_E_CLASSNOTAVAILABLE;
} catch (...) {
    return winrt::to_hresult();
}

__declspec(dllexport) _Use_decl_annotations_ STDAPI DllCanUnloadNow() {
    return winrt::get_module_lock() ? S_FALSE : S_OK;
}

#pragma clang diagnostic pop

using PFN_INITIALIZE_XAML_DIAGNOSTICS_EX =
    decltype(&InitializeXamlDiagnosticsEx);

static HRESULT InjectTAP() noexcept {
    HMODULE module = GetCurrentModuleHandle();
    if (!module) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    WCHAR location[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(module, location, ARRAYSIZE(location));
    if (len == 0 || len >= ARRAYSIZE(location)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    HMODULE wux = GetModuleHandleW(L"Windows.UI.Xaml.dll");
    if (!wux) {
        return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    }

    auto ixde = reinterpret_cast<PFN_INITIALIZE_XAML_DIAGNOSTICS_EX>(
        GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
    if (!ixde) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    HRESULT hr = E_FAIL;
    for (int i = 0; i < 10000; i++) {
        WCHAR connectionName[64];
        wsprintfW(connectionName, L"VisualDiagConnection%d", i + 1);
        hr = ixde(connectionName, GetCurrentProcessId(), L"", location,
                  CLSID_ClipboardPinTAP, nullptr);
        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
            break;
        }
    }
    return hr;
}

static DWORD WINAPI AttachThreadProc(LPVOID) {
    while (!g_unloading && !g_tapInjected.load()) {
        HRESULT hr = InjectTAP();
        if (SUCCEEDED(hr)) {
            g_tapInjected.store(true);
            Wh_Log(L"XAML diagnostics TAP attached to TextInputHost.exe");
            DiagLog(L"XAML diagnostics TAP attached");
            break;
        }
        if (hr != HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND) &&
            hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
            Wh_Log(L"InjectTAP failed %08X", hr);
            DiagLog(L"XAML diagnostics TAP failed hr=%08X", hr);
            break;
        }
        if (WaitForSingleObject(g_stopEvent, 500) == WAIT_OBJECT_0) {
            break;
        }
    }
    return 0;
}

////////////////////////////////////////////////////////////////////////////////
// Windhawk callbacks

BOOL Wh_ModInit() {
    Wh_Log(L"Clipboard Pin init");
    LoadSettings();
    std::wstring diagPath = GetDiagLogPath();
    Wh_Log(L"Diagnostic log file: %s", diagPath.c_str());
    Wh_Log(L"Pinned text file: %s", GetPinnedStorageFilePath().c_str());
    DiagLog(L"mod start version=0.1.3 pid=%u", GetCurrentProcessId());
    LoadFallbackPinnedItems();

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_workEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_stopEvent || !g_workEvent) {
        return FALSE;
    }
    g_workThread =
        CreateThread(nullptr, 0, WorkerThreadProc, nullptr, 0, nullptr);
    g_pollThread = CreateThread(nullptr, 0, PollThreadProc, nullptr, 0, nullptr);
    DiagLog(L"threads started worker=%d poll=%d", g_workThread ? 1 : 0,
            g_pollThread ? 1 : 0);
    RequestRestore(true);

    g_attachThread = CreateThread(nullptr, 0, AttachThreadProc, nullptr, 0,
                                  nullptr);
    if (!g_attachThread) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
        return FALSE;
    }

    return TRUE;
}

void Wh_ModBeforeUninit() {
    g_unloading.store(true);
    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
}

void Wh_ModUninit() {
    g_unloading.store(true);
    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
    if (g_attachThread) {
        WaitForSingleObject(g_attachThread, 5000);
        CloseHandle(g_attachThread);
        g_attachThread = nullptr;
    }
    if (g_pollThread) {
        WaitForSingleObject(g_pollThread, 5000);
        CloseHandle(g_pollThread);
        g_pollThread = nullptr;
    }
    if (g_workThread) {
        WaitForSingleObject(g_workThread, 10000);
        CloseHandle(g_workThread);
        g_workThread = nullptr;
    }
    if (g_workEvent) {
        CloseHandle(g_workEvent);
        g_workEvent = nullptr;
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }

    DetachAllWebViews();

    if (auto watcher = ExchangeVisualTreeWatcher(nullptr)) {
        watcher->UnadviseVisualTreeChange();
    }

    std::vector<HANDLE> threads;
    {
        std::lock_guard<std::mutex> lock(g_adviseThreadsMutex);
        threads.swap(g_adviseThreads);
    }
    for (HANDLE h : threads) {
        WaitForSingleObject(h, 5000);
        CloseHandle(h);
    }

    Wh_Log(L"Clipboard Pin uninit");
}

void Wh_ModSettingsChanged() {
    LoadSettings();
    RefreshAllWebViews();
}
