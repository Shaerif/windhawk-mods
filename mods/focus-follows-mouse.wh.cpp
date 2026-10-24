// ==WindhawkMod==
// @id              focus-follows-mouse
// @name            Focus Follows Mouse
// @description     Focus the window under the mouse without clicking. Optionally keep it from jumping to the front
// @version         0.1.1
// @author          Shaerif
// @include         explorer.exe
// @compilerOptions -luser32 -ladvapi32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Focus Follows Mouse
Linux desktops can focus the window under the mouse without a click. Windows 11
has a weak version of this hidden in Accessibility settings. It always pulls the
window to the front.

This mod turns on the built-in Windows hover focus and gives you control over it.

## What it does
- Turns on "activate a window by hovering over it".
- Lets you pick the hover delay.
- Lets you keep the hovered window where it is in the stack. It gets keyboard
  focus but doesn't cover the windows around it. This is the main reason to use
  the mod.

## How it works
The mod uses three Windows system settings: active window tracking, the
tracking delay, and the raise-on-hover flag. It only changes them for the
current sign in and doesn't write to the registry. When it unloads, it reads your
saved Windows values from the registry and puts those back. It doesn't trust the
values that are live when it loads, because after an Explorer crash those can
still be the mod's own, and an older version restored them and left hover focus
stuck on. Windows also resets these values at the next sign in, and the mod sets
them again each time Explorer starts.

## Limits
- If you change these options in Windows Settings while the mod runs, the mod
  keeps its own values until you change a mod setting or reload it.
- Windows decides which windows count. Menus and the taskbar behave as Windows
  decides.
- If Explorer crashes and you disable the mod before Explorer comes back, the
  mod never gets the chance to clean up and hover focus stays on. Sign out and
  back in, or turn the mod on and off once.

## Changelog
- v0.1.1: I changed what the mod puts back when it turns off or unloads. It
  now reads your saved hover focus values from the registry. It used to put
  back the values it found when it loaded, and after an Explorer restart those
  were its own, so hover focus stayed on.
- v0.1.0: First version.

## Tutorial
First open two windows that overlap a little, and click the one you want in
front.

1. Rest the pointer on the part of the back window you can see, with no click,
   and type. The text goes into the back window, and the front window stays on
   top.
   ![Two overlapping test windows. Back window shows the words typed here inside a red box, and Front window still sits on top of its top right corner](https://raw.githubusercontent.com/Shaerif/windhawk-mods/main/docs/screenshots/focus-follows-mouse-step-1-typing-into-back-window.png)
2. Set Hover delay (milliseconds) to a value from 0 to 5000. The default is 300.
3. Turn on Bring the window to the front when it gets focus if you want the
   hovered window to come to the front too.

### Gotchas
- Step 1: Focus moves only after the pointer has rested for the delay, so keys
  you type sooner should still go to the old window. That comes from the code,
  and no test has checked it.
- Step 2: A value below 0 counts as 0, and a value above 5000 counts as 5000.
- Step 3: With it on, the window you hover covers the one you were reading.

Read the full guide in
[docs/focus-follows-mouse.md](https://github.com/Shaerif/windhawk-mods/blob/main/docs/focus-follows-mouse.md).
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- enabled: true
  $name: Focus the window under the mouse
- delayMs: 300
  $name: Hover delay (milliseconds)
- raiseWindow: false
  $name: Bring the window to the front when it gets focus
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#ifndef SPI_GETACTIVEWINDOWTRACKING
#define SPI_GETACTIVEWINDOWTRACKING 0x1000
#define SPI_SETACTIVEWINDOWTRACKING 0x1001
#endif
#ifndef SPI_GETACTIVEWNDTRKZORDER
#define SPI_GETACTIVEWNDTRKZORDER 0x100C
#define SPI_SETACTIVEWNDTRKZORDER 0x100D
#endif
#ifndef SPI_GETACTIVEWNDTRKTIMEOUT
#define SPI_GETACTIVEWNDTRKTIMEOUT 0x2002
#define SPI_SETACTIVEWNDTRKTIMEOUT 0x2003
#endif

struct {
    bool enabled;
    int delayMs;
    bool raiseWindow;
} g_settings;

struct Saved {
    bool valid = false;
    BOOL tracking = FALSE;
    BOOL zorder = FALSE;
    DWORD timeout = 0;
} g_saved;

static void LoadSettings() {
    g_settings.enabled = Wh_GetIntSetting(L"enabled") != 0;
    g_settings.delayMs = Wh_GetIntSetting(L"delayMs");
    if (g_settings.delayMs < 0) g_settings.delayMs = 0;
    if (g_settings.delayMs > 5000) g_settings.delayMs = 5000;
    g_settings.raiseWindow = Wh_GetIntSetting(L"raiseWindow") != 0;
}

// The user's saved preference lives in the registry, which this mod never
// writes. The live session values can't be trusted as the original: if
// Explorer crashed while the mod was on, the next load would read the mod's
// own values back and "restore" them later.
static bool ReadUserPreference(Saved* out) {
    const wchar_t* key = L"Control Panel\\Desktop";
    BYTE mask[64] = {};
    DWORD size = sizeof(mask);
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"UserPreferencesMask", RRF_RT_REG_BINARY,
                     nullptr, mask, &size) != ERROR_SUCCESS ||
        size < 1) {
        return false;
    }
    out->tracking = (mask[0] & 0x01) ? TRUE : FALSE;
    out->zorder = (mask[0] & 0x40) ? TRUE : FALSE;

    // Missing means the Windows default of 0.
    out->timeout = 0;
    DWORD timeout = 0;
    size = sizeof(timeout);
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"ActiveWndTrackTimeout", RRF_RT_REG_DWORD,
                     nullptr, &timeout, &size) == ERROR_SUCCESS) {
        out->timeout = timeout;
    } else {
        wchar_t text[16] = {};
        size = sizeof(text);
        if (RegGetValueW(HKEY_CURRENT_USER, key, L"ActiveWndTrackTimeout", RRF_RT_REG_SZ,
                         nullptr, text, &size) == ERROR_SUCCESS) {
            out->timeout = (DWORD)_wtoi(text);
        }
    }
    out->valid = true;
    return true;
}

static void SaveOriginalOnce() {
    if (g_saved.valid) return;
    if (!ReadUserPreference(&g_saved)) {
        Wh_Log(L"Could not read the saved hover focus settings");
        return;
    }
    Wh_Log(L"Saved original: tracking=%d zorder=%d timeout=%lu", g_saved.tracking,
           g_saved.zorder, g_saved.timeout);
}

static void RestoreOriginal() {
    if (!g_saved.valid) return;
    // Read again, so a change made in Control Panel while the mod ran wins.
    Saved now;
    if (ReadUserPreference(&now)) g_saved = now;
    SystemParametersInfoW(SPI_SETACTIVEWINDOWTRACKING, 0, (PVOID)(INT_PTR)g_saved.tracking, 0);
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKZORDER, 0, (PVOID)(INT_PTR)g_saved.zorder, 0);
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKTIMEOUT, 0, (PVOID)(UINT_PTR)g_saved.timeout, 0);
    Wh_Log(L"Restored saved hover focus settings: tracking=%d zorder=%d timeout=%lu",
           g_saved.tracking, g_saved.zorder, g_saved.timeout);
}

static void Apply() {
    if (!g_settings.enabled) {
        RestoreOriginal();
        return;
    }
    SaveOriginalOnce();
    if (!g_saved.valid) return;
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKZORDER, 0,
                          (PVOID)(INT_PTR)(g_settings.raiseWindow ? TRUE : FALSE), 0);
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKTIMEOUT, 0, (PVOID)(UINT_PTR)g_settings.delayMs, 0);
    SystemParametersInfoW(SPI_SETACTIVEWINDOWTRACKING, 0, (PVOID)(INT_PTR)TRUE, 0);
    Wh_Log(L"Applied: delay=%d raise=%d", g_settings.delayMs, g_settings.raiseWindow ? 1 : 0);
}

BOOL Wh_ModInit() {
    LoadSettings();
    Apply();
    return TRUE;
}

void Wh_ModSettingsChanged() {
    LoadSettings();
    Apply();
}

void Wh_ModUninit() {
    RestoreOriginal();
}
