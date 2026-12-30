#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#endif

static constexpr LPCWSTR REG_PATH = L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore";
static constexpr LPCWSTR REG_NAME = L"ShowDlssIndicator";
static constexpr LPCWSTR REGEDIT_APPLET_PATH =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Applets\\Regedit";
static constexpr LPCWSTR AUTOSTART_KEY =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static constexpr LPCWSTR STARTUP_APPROVED_KEY =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
static constexpr LPCWSTR AUTOSTART_VALUE = L"DlssIndicatorTray";
static constexpr LPCWSTR THEME_KEY =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

static constexpr UINT WM_TRAY_ICON = WM_APP + 1;
static constexpr UINT WM_APPLY_DONE = WM_APP + 2;

static constexpr UINT_PTR IDT_TRAY_RETRY = 1;
static constexpr UINT TRAY_RETRY_INTERVAL_MS = 1000;
static constexpr UINT TRAY_MAX_RETRIES = 60;
static constexpr DWORD ELEVATED_WAIT_TIMEOUT_MS = 60000;
static constexpr DWORD kCoinitApartmentThreaded = 0x2;
static constexpr DWORD kCoinitDisableOle1Dde = 0x4;

static constexpr UINT ID_MODE_OFF = 1001;
static constexpr UINT ID_MODE_DEV = 1002;
static constexpr UINT ID_MODE_ON = 1003;
static constexpr UINT ID_REFRESH = 1004;
static constexpr UINT ID_OPEN_REGEDIT = 1005;
static constexpr UINT ID_EXIT = 1006;
static constexpr UINT ID_ENABLE_AUTOSTART = 1007;
static constexpr UINT ID_DISABLE_AUTOSTART = 1008;

enum class RegReadState {
    Present,
    Missing,
    Error,
};

enum ApplyStatus : LPARAM {
    APPLY_OK = 0,
    APPLY_CANCELLED = 1,
    APPLY_FAILED = 2,
    APPLY_TIMEOUT = 3,
};

struct ApplyRequest {
    HWND window;
    DWORD value;
};

struct TrayMenuItem {
    LPCWSTR text;
    BOOL separator;
    BOOL disabled;
};

static HWND g_window = nullptr;
static HICON g_trayIcon = nullptr;
static UINT g_taskbarCreated = 0;
static bool g_trayAdded = false;
static UINT g_trayRetryCount = 0;

static RegReadState g_valueState = RegReadState::Missing;
static DWORD g_value = 0;
static LONG g_valueError = ERROR_SUCCESS;

static LONG g_applyInProgress = 0;
static bool g_menuOpen = false;
static bool g_menuDarkTheme = false;
static bool g_menuHighContrast = false;
static UINT g_menuDpi = 96;
static HFONT g_menuFont = nullptr;
static bool g_menuFontOwned = false;

template <typename Fn>
static Fn LoadProcSafe(HMODULE module, LPCSTR nameOrOrdinal) {
    if (!module) return nullptr;
    FARPROC proc = GetProcAddress(module, nameOrOrdinal);
    if (!proc) return nullptr;
    Fn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(proc), "Function pointer size mismatch");
    memcpy(&fn, &proc, sizeof(fn));
    return fn;
}

static UINT GetDpiForMonitorSafe(HMONITOR monitor, bool allowLoadShcore) {
    if (!monitor) return 0;
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    HMODULE shcore = GetModuleHandleW(L"shcore.dll");
    if (!shcore && allowLoadShcore) {
        shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    GetDpiForMonitorFn getDpiForMonitor =
        LoadProcSafe<GetDpiForMonitorFn>(shcore, "GetDpiForMonitor");
    if (!getDpiForMonitor) return 0;

    UINT dpiX = 0;
    UINT dpiY = 0;
    constexpr int kMdtEffectiveDpi = 0;
    if (SUCCEEDED(getDpiForMonitor(monitor, kMdtEffectiveDpi, &dpiX, &dpiY)) &&
        dpiX != 0) {
        return dpiX;
    }
    return 0;
}

static UINT GetDpiForWindowSafe(HWND window) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static GetDpiForWindowFn getDpiForWindow =
        LoadProcSafe<GetDpiForWindowFn>(GetModuleHandleW(L"user32.dll"),
                                        "GetDpiForWindow");
    if (getDpiForWindow && window) {
        UINT dpi = getDpiForWindow(window);
        if (dpi != 0) return dpi;
    }
    HDC dc = GetDC(window);
    if (dc) {
        int dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(window, dc);
        if (dpi > 0) return static_cast<UINT>(dpi);
    }
    return 96;
}

static UINT GetDpiForPointSafe(POINT pt) {
    if (GetSystemMetrics(SM_CMONITORS) > 1) {
        HMONITOR monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        UINT dpi = GetDpiForMonitorSafe(monitor, true);
        if (dpi != 0) return dpi;
    }
    return GetDpiForWindowSafe(g_window);
}

static UINT GetTrayDpi() {
    if (g_trayAdded && g_window &&
        GetModuleHandleW(L"shcore.dll") != nullptr) {
        NOTIFYICONIDENTIFIER ident = {};
        ident.cbSize = sizeof(ident);
        ident.hWnd = g_window;
        ident.uID = 1;
        RECT iconRect = {};
        if (SUCCEEDED(Shell_NotifyIconGetRect(&ident, &iconRect))) {
            HMONITOR monitor = MonitorFromRect(&iconRect, MONITOR_DEFAULTTONEAREST);
            UINT dpi = GetDpiForMonitorSafe(monitor, false);
            if (dpi != 0) return dpi;
        }
    }
    return GetDpiForWindowSafe(g_window);
}

static int GetSystemMetricForDpiSafe(int index, UINT dpi) {
    using GetSystemMetricsForDpiFn = int(WINAPI*)(int, UINT);
    static GetSystemMetricsForDpiFn getSystemMetricsForDpi =
        LoadProcSafe<GetSystemMetricsForDpiFn>(
            GetModuleHandleW(L"user32.dll"), "GetSystemMetricsForDpi");
    if (getSystemMetricsForDpi && dpi != 0) {
        return getSystemMetricsForDpi(index, dpi);
    }
    return GetSystemMetrics(index);
}

static HFONT CreateMenuFontForDpi(UINT dpi, bool* outOwned) {
    *outOwned = false;
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);

    using SystemParametersInfoForDpiFn = BOOL(WINAPI*)(UINT, UINT, PVOID, UINT, UINT);
    static SystemParametersInfoForDpiFn spiForDpi =
        LoadProcSafe<SystemParametersInfoForDpiFn>(
            GetModuleHandleW(L"user32.dll"), "SystemParametersInfoForDpi");

    BOOL ok = spiForDpi
        ? spiForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi)
        : SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    if (ok) {
        HFONT font = CreateFontIndirectW(&ncm.lfMenuFont);
        if (font) {
            *outOwned = true;
            return font;
        }
    }
    return static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
}

static void DestroyMenuFont() {
    if (g_menuFont && g_menuFontOwned) {
        DeleteObject(g_menuFont);
    }
    g_menuFont = nullptr;
    g_menuFontOwned = false;
}

static bool IsHighContrastEnabled() {
    HIGHCONTRASTW hc = {};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) {
        return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    return false;
}

static bool IsDarkSystemTheme() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, THEME_KEY, 0, KEY_QUERY_VALUE,
                      &hKey) == ERROR_SUCCESS) {
        DWORD appsUseLightTheme = 1;
        DWORD size = sizeof(appsUseLightTheme);
        DWORD type = 0;
        LONG res = RegQueryValueExW(
            hKey, L"AppsUseLightTheme", nullptr, &type,
            reinterpret_cast<LPBYTE>(&appsUseLightTheme), &size);
        RegCloseKey(hKey);
        if (res == ERROR_SUCCESS && type == REG_DWORD &&
            size == sizeof(DWORD)) {
            return appsUseLightTheme == 0;
        }
    }

    COLORREF windowColor = GetSysColor(COLOR_WINDOW);
    return (GetRValue(windowColor) * 299 + GetGValue(windowColor) * 587 +
            GetBValue(windowColor) * 114) / 1000 < 128;
}

static void ApplyPreferredAppModeForMenus(bool allowDark) {
    using RtlGetNtVersionNumbersFn = void(WINAPI*)(DWORD*, DWORD*, DWORD*);
    static RtlGetNtVersionNumbersFn rtlGetNtVersionNumbers =
        LoadProcSafe<RtlGetNtVersionNumbersFn>(
            GetModuleHandleW(L"ntdll.dll"), "RtlGetNtVersionNumbers");
    if (!rtlGetNtVersionNumbers) return;

    DWORD major = 0;
    DWORD minor = 0;
    DWORD build = 0;
    rtlGetNtVersionNumbers(&major, &minor, &build);
    build &= 0x0FFFFFFFu;
    if (major < 10 || (major == 10 && build < 18362)) return;

    using SetPreferredAppModeFn = int(WINAPI*)(int);
    using FlushMenuThemesFn = void(WINAPI*)();
    static HMODULE uxtheme =
        LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static SetPreferredAppModeFn setPreferredAppMode =
        LoadProcSafe<SetPreferredAppModeFn>(uxtheme, MAKEINTRESOURCEA(135));
    static FlushMenuThemesFn flushMenuThemes =
        LoadProcSafe<FlushMenuThemesFn>(uxtheme, MAKEINTRESOURCEA(136));

    if (setPreferredAppMode) {
        setPreferredAppMode(allowDark ? 2 : 3);
    }
    if (flushMenuThemes) {
        flushMenuThemes();
    }
}

static bool IsWideWhitespace(WCHAR ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\r' ||
           ch == L'\n' || ch == L'\v' || ch == L'\f';
}

static void TrimInPlace(WCHAR* text) {
    if (!text) return;
    size_t start = 0;
    while (text[start] != L'\0' && IsWideWhitespace(text[start])) ++start;
    size_t end = wcslen(text);
    while (end > start && IsWideWhitespace(text[end - 1])) --end;
    text[end] = L'\0';
    if (start > 0) {
        memmove(text, text + start, (end - start + 1) * sizeof(WCHAR));
    }
}

static WCHAR* GetCurrentExecutablePath() {
    DWORD capacity = MAX_PATH;
    for (;;) {
        WCHAR* buffer = static_cast<WCHAR*>(
            HeapAlloc(GetProcessHeap(), 0,
                      static_cast<size_t>(capacity) * sizeof(WCHAR)));
        if (!buffer) return nullptr;
        DWORD length = GetModuleFileNameW(nullptr, buffer, capacity);
        if (length == 0) {
            HeapFree(GetProcessHeap(), 0, buffer);
            return nullptr;
        }
        if (length < capacity) {
            buffer[length] = L'\0';
            return buffer;
        }
        HeapFree(GetProcessHeap(), 0, buffer);
        if (capacity >= 32768) return nullptr;
        capacity *= 2;
    }
}

static RegReadState ReadRegValue(DWORD* outValue, LONG* outError = nullptr) {
    if (outValue) *outValue = 0;
    if (outError) *outError = ERROR_SUCCESS;

    HKEY hKey = nullptr;
    LONG result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, REG_PATH, 0,
                                KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hKey);
    if (result == ERROR_FILE_NOT_FOUND) return RegReadState::Missing;
    if (result != ERROR_SUCCESS) {
        if (outError) *outError = result;
        return RegReadState::Error;
    }

    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    result = RegQueryValueExW(hKey, REG_NAME, nullptr, &type,
                              reinterpret_cast<LPBYTE>(&value), &size);
    RegCloseKey(hKey);

    if (result == ERROR_FILE_NOT_FOUND) return RegReadState::Missing;
    if (result != ERROR_SUCCESS) {
        if (outError) *outError = result;
        return RegReadState::Error;
    }
    if (type != REG_DWORD || size != sizeof(DWORD)) {
        if (outError) *outError = ERROR_INVALID_DATA;
        return RegReadState::Error;
    }
    if (outValue) *outValue = value;
    return RegReadState::Present;
}

static LONG WriteRegValue(DWORD value) {
    HKEY hKey = nullptr;
    LONG result = RegCreateKeyExW(HKEY_LOCAL_MACHINE, REG_PATH, 0, nullptr,
                                  REG_OPTION_NON_VOLATILE,
                                  KEY_SET_VALUE | KEY_WOW64_64KEY,
                                  nullptr, &hKey, nullptr);
    if (result != ERROR_SUCCESS) return result;
    result = RegSetValueExW(hKey, REG_NAME, 0, REG_DWORD,
                            reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(hKey);
    return result;
}

static bool ReadRunEntryPath(HKEY hKey, LPCWSTR valueName, bool* outFound,
                             WCHAR** outPath) {
    *outFound = false;
    *outPath = nullptr;

    DWORD type = 0;
    DWORD size = 0;
    LONG result = RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &size);
    if (result == ERROR_FILE_NOT_FOUND) return true;
    if (result != ERROR_SUCCESS) return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    if (size == 0) {
        *outFound = true;
        return true;
    }

    constexpr DWORD kMaxRunBytes = 1u << 20;
    BYTE* raw = nullptr;
    DWORD readSize = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (raw) {
            HeapFree(GetProcessHeap(), 0, raw);
            raw = nullptr;
        }
        if (size > kMaxRunBytes) return false;
        raw = static_cast<BYTE*>(
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                      static_cast<size_t>(size) + sizeof(WCHAR)));
        if (!raw) return false;

        readSize = size;
        result = RegQueryValueExW(hKey, valueName, nullptr, &type, raw, &readSize);
        if (result == ERROR_MORE_DATA) {
            size = readSize;
            continue;
        }
        break;
    }

    if (result == ERROR_FILE_NOT_FOUND) {
        HeapFree(GetProcessHeap(), 0, raw);
        return true;
    }
    if (result != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ)) {
        HeapFree(GetProcessHeap(), 0, raw);
        return false;
    }

    WCHAR* text = reinterpret_cast<WCHAR*>(raw);
    text[readSize / sizeof(WCHAR)] = L'\0';
    if (type == REG_EXPAND_SZ) {
        DWORD needed = ExpandEnvironmentStringsW(text, nullptr, 0);
        if (needed == 0 || needed > kMaxRunBytes / sizeof(WCHAR)) {
            HeapFree(GetProcessHeap(), 0, text);
            return false;
        }
        WCHAR* expanded = static_cast<WCHAR*>(
            HeapAlloc(GetProcessHeap(), 0,
                      static_cast<size_t>(needed) * sizeof(WCHAR)));
        if (!expanded) {
            HeapFree(GetProcessHeap(), 0, text);
            return false;
        }
        DWORD written = ExpandEnvironmentStringsW(text, expanded, needed);
        HeapFree(GetProcessHeap(), 0, text);
        if (written == 0 || written > needed) {
            HeapFree(GetProcessHeap(), 0, expanded);
            return false;
        }
        expanded[written - 1] = L'\0';
        text = expanded;
    }

    TrimInPlace(text);
    size_t len = wcslen(text);
    if (len >= 2 && text[0] == L'"' && text[len - 1] == L'"') {
        text[len - 1] = L'\0';
        memmove(text, text + 1, (len - 1) * sizeof(WCHAR));
        TrimInPlace(text);
    }

    *outFound = true;
    if (text[0] == L'\0') {
        HeapFree(GetProcessHeap(), 0, text);
    } else {
        *outPath = text;
    }
    return true;
}

static bool IsStartupApprovedDisabled(bool* outDisabled) {
    *outDisabled = false;
    HKEY hKey = nullptr;
    LONG result = RegOpenKeyExW(HKEY_CURRENT_USER, STARTUP_APPROVED_KEY, 0,
                                KEY_QUERY_VALUE, &hKey);
    if (result == ERROR_FILE_NOT_FOUND) return true;
    if (result != ERROR_SUCCESS) return false;

    DWORD type = 0;
    DWORD size = 0;
    result = RegQueryValueExW(hKey, AUTOSTART_VALUE, nullptr, &type, nullptr, &size);
    if (result == ERROR_FILE_NOT_FOUND) {
        RegCloseKey(hKey);
        return true;
    }
    if (result != ERROR_SUCCESS || type != REG_BINARY || size == 0 || size > 4096) {
        RegCloseKey(hKey);
        return false;
    }

    BYTE stackBuf[16] = {};
    BYTE* buf = stackBuf;
    bool heapUsed = false;
    if (size > sizeof(stackBuf)) {
        buf = static_cast<BYTE*>(HeapAlloc(GetProcessHeap(), 0, size));
        if (!buf) {
            RegCloseKey(hKey);
            return false;
        }
        heapUsed = true;
    }

    DWORD readSize = size;
    result = RegQueryValueExW(hKey, AUTOSTART_VALUE, nullptr, &type, buf, &readSize);
    RegCloseKey(hKey);
    bool ok = result == ERROR_SUCCESS && type == REG_BINARY && readSize > 0;
    if (ok) *outDisabled = (buf[0] == 0x00 || (buf[0] & 0x01) != 0);
    if (heapUsed) HeapFree(GetProcessHeap(), 0, buf);
    return ok;
}

static BOOL IsAutoStartEnabled(BOOL* enabled) {
    *enabled = FALSE;
    HKEY hKey = nullptr;
    LONG result = RegOpenKeyExW(HKEY_CURRENT_USER, AUTOSTART_KEY, 0,
                                KEY_QUERY_VALUE, &hKey);
    if (result == ERROR_FILE_NOT_FOUND) return TRUE;
    if (result != ERROR_SUCCESS) return FALSE;

    bool found = false;
    WCHAR* configuredPath = nullptr;
    bool ok = ReadRunEntryPath(hKey, AUTOSTART_VALUE, &found, &configuredPath);
    RegCloseKey(hKey);
    if (!ok) return FALSE;
    if (!found || !configuredPath) return TRUE;

    WCHAR* currentPath = GetCurrentExecutablePath();
    if (!currentPath) {
        HeapFree(GetProcessHeap(), 0, configuredPath);
        return FALSE;
    }
    const int cmp = CompareStringOrdinal(configuredPath, -1, currentPath, -1, TRUE);
    HeapFree(GetProcessHeap(), 0, configuredPath);
    HeapFree(GetProcessHeap(), 0, currentPath);
    if (cmp != CSTR_EQUAL) {
        return TRUE;
    }

    bool approvedDisabled = false;
    if (!IsStartupApprovedDisabled(&approvedDisabled)) return FALSE;
    *enabled = approvedDisabled ? FALSE : TRUE;
    return TRUE;
}

static LONG DeleteValueIfPresent(LPCWSTR subKey, LPCWSTR valueName) {
    HKEY hKey = nullptr;
    LONG result = RegOpenKeyExW(HKEY_CURRENT_USER, subKey, 0, KEY_SET_VALUE,
                                &hKey);
    if (result == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS;
    if (result != ERROR_SUCCESS) return result;
    result = RegDeleteValueW(hKey, valueName);
    RegCloseKey(hKey);
    return result == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : result;
}

static BOOL SetAutoStartEnabled(BOOL enabled) {
    HKEY hKey = nullptr;
    if (!enabled) {
        LONG result = RegOpenKeyExW(HKEY_CURRENT_USER, AUTOSTART_KEY, 0,
                                    KEY_SET_VALUE, &hKey);
        if (result == ERROR_SUCCESS) {
            result = RegDeleteValueW(hKey, AUTOSTART_VALUE);
            RegCloseKey(hKey);
            if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND) {
                return FALSE;
            }
        } else if (result != ERROR_FILE_NOT_FOUND) {
            return FALSE;
        }
        return DeleteValueIfPresent(STARTUP_APPROVED_KEY, AUTOSTART_VALUE) ==
               ERROR_SUCCESS;
    }

    WCHAR* executablePath = GetCurrentExecutablePath();
    if (!executablePath) return FALSE;
    const size_t pathLen = wcslen(executablePath);
    const size_t bytes = (pathLen + 3) * sizeof(WCHAR);
    if (bytes > MAXDWORD) {
        HeapFree(GetProcessHeap(), 0, executablePath);
        return FALSE;
    }
    WCHAR* command = static_cast<WCHAR*>(HeapAlloc(GetProcessHeap(), 0, bytes));
    if (!command) {
        HeapFree(GetProcessHeap(), 0, executablePath);
        return FALSE;
    }
    command[0] = L'"';
    memcpy(command + 1, executablePath, pathLen * sizeof(WCHAR));
    command[1 + pathLen] = L'"';
    command[2 + pathLen] = L'\0';
    HeapFree(GetProcessHeap(), 0, executablePath);

    if (RegCreateKeyExW(HKEY_CURRENT_USER, AUTOSTART_KEY, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &hKey,
                        nullptr) != ERROR_SUCCESS) {
        HeapFree(GetProcessHeap(), 0, command);
        return FALSE;
    }
    LONG result = RegSetValueExW(hKey, AUTOSTART_VALUE, 0, REG_SZ,
                                 reinterpret_cast<const BYTE*>(command),
                                 static_cast<DWORD>(bytes));
    RegCloseKey(hKey);
    HeapFree(GetProcessHeap(), 0, command);
    if (result != ERROR_SUCCESS) return FALSE;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, STARTUP_APPROVED_KEY, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &hKey,
                        nullptr) != ERROR_SUCCESS) {
        return FALSE;
    }
    BYTE approved[12] = { 0x02 };
    result = RegSetValueExW(hKey, AUTOSTART_VALUE, 0, REG_BINARY, approved,
                            sizeof(approved));
    RegCloseKey(hKey);
    return result == ERROR_SUCCESS;
}

static DWORD MakePremulBgra(BYTE r, BYTE g, BYTE b, BYTE a) {
    const DWORD pr = (static_cast<DWORD>(r) * a + 127) / 255;
    const DWORD pg = (static_cast<DWORD>(g) * a + 127) / 255;
    const DWORD pb = (static_cast<DWORD>(b) * a + 127) / 255;
    return (static_cast<DWORD>(a) << 24) | (pr << 16) | (pg << 8) | pb;
}

static void DrawGlyphScaled(DWORD* pixels, BYTE* maskBits, int maskStride,
                            int size, int dstX, int dstY,
                            const BYTE* rows, int glyphW, int glyphH,
                            int scale, DWORD fg) {
    const unsigned int topBit = 1u << (glyphW - 1);
    for (int gy = 0; gy < glyphH; ++gy) {
        for (int gx = 0; gx < glyphW; ++gx) {
            if ((rows[gy] & (topBit >> gx)) == 0) continue;
            for (int sy = 0; sy < scale; ++sy) {
                int py = dstY + gy * scale + sy;
                if (py < 0 || py >= size) continue;
                for (int sx = 0; sx < scale; ++sx) {
                    int px = dstX + gx * scale + sx;
                    if (px >= 0 && px < size) {
                        pixels[py * size + px] = fg;
                        maskBits[py * maskStride + (px / 8)] &=
                            static_cast<BYTE>(~(0x80 >> (px % 8)));
                    }
                }
            }
        }
    }
}

static HICON CreateStatusIcon(RegReadState state, DWORD value, UINT dpi) {
    int smIcon = GetSystemMetricForDpiSafe(SM_CXSMICON, dpi);
    int scale = smIcon / 16;
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;
    const int size = 16 * scale;

    BYTE r = 220, g = 50, b = 47;
    enum class GlyphMode { Off, Dev, On, Unknown, Error };
    GlyphMode mode = GlyphMode::Off;

    if (state == RegReadState::Error) {
        r = 140; g = 140; b = 140;
        mode = GlyphMode::Error;
    } else if (state == RegReadState::Missing || value == 0) {
        r = 220; g = 50; b = 47;
        mode = GlyphMode::Off;
    } else if (value == 1) {
        r = 52; g = 152; b = 219;
        mode = GlyphMode::Dev;
    } else if (value == 1024) {
        r = 46; g = 204; b = 64;
        mode = GlyphMode::On;
    } else {
        r = 205; g = 135; b = 35;
        mode = GlyphMode::Unknown;
    }

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return nullptr;
    void* colorBits = nullptr;
    HBITMAP colorBitmap =
        CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &colorBits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!colorBitmap || !colorBits) {
        if (colorBitmap) DeleteObject(colorBitmap);
        return nullptr;
    }

    DWORD* pixels = static_cast<DWORD*>(colorBits);
    memset(pixels, 0, static_cast<size_t>(size) * static_cast<size_t>(size) * sizeof(DWORD));

    const int maskStride = ((size + 15) / 16) * 2;
    BYTE maskBits[8 * 64];
    memset(maskBits, 0xFF, static_cast<size_t>(maskStride) * static_cast<size_t>(size));

    static const BYTE oGlyph[9] = { 0x06, 0x0F, 0x09, 0x09, 0x09, 0x09, 0x09, 0x0F, 0x06 };
    static const BYTE fGlyph[9] = { 0x0F, 0x0F, 0x08, 0x08, 0x0E, 0x0E, 0x08, 0x08, 0x08 };
    static const BYTE nGlyph[9] = { 0x09, 0x0D, 0x0D, 0x0B, 0x0B, 0x09, 0x09, 0x09, 0x09 };
    static const BYTE qGlyph[9] = { 0x06, 0x0F, 0x09, 0x01, 0x02, 0x06, 0x00, 0x06, 0x06 };
    static const BYTE bGlyph[9] = { 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x00, 0x06, 0x06 };
    static const BYTE dGlyph[7] = { 0x06, 0x05, 0x05, 0x05, 0x05, 0x05, 0x06 };
    static const BYTE eGlyph[7] = { 0x07, 0x04, 0x06, 0x04, 0x04, 0x04, 0x07 };
    static const BYTE vGlyph[7] = { 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x02 };

    const DWORD fg = MakePremulBgra(r, g, b, 255);
    if (mode == GlyphMode::Off) {
        const int y0 = 3 * scale;
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 1 * scale, y0, oGlyph, 4, 9, scale, fg);
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 6 * scale, y0, fGlyph, 4, 9, scale, fg);
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 11 * scale, y0, fGlyph, 4, 9, scale, fg);
    } else if (mode == GlyphMode::On) {
        const int y0 = 3 * scale;
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 3 * scale, y0, oGlyph, 4, 9, scale, fg);
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 8 * scale, y0, nGlyph, 4, 9, scale, fg);
    } else if (mode == GlyphMode::Dev) {
        const int y0 = 4 * scale;
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 2 * scale, y0, dGlyph, 3, 7, scale, fg);
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 6 * scale, y0, eGlyph, 3, 7, scale, fg);
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 10 * scale, y0, vGlyph, 3, 7, scale, fg);
    } else if (mode == GlyphMode::Error) {
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 6 * scale, 3 * scale, bGlyph, 4, 9, scale, fg);
    } else {
        DrawGlyphScaled(pixels, maskBits, maskStride, size, 6 * scale, 3 * scale, qGlyph, 4, 9, scale, fg);
    }

    HBITMAP maskBitmap = CreateBitmap(size, size, 1, 1, maskBits);
    HICON icon = nullptr;
    if (maskBitmap) {
        ICONINFO iconInfo = {};
        iconInfo.fIcon = TRUE;
        iconInfo.hbmMask = maskBitmap;
        iconInfo.hbmColor = colorBitmap;
        icon = CreateIconIndirect(&iconInfo);
        DeleteObject(maskBitmap);
    }
    DeleteObject(colorBitmap);
    return icon;
}

static void FormatStatusText(RegReadState state, DWORD value, LONG err,
                             WCHAR* text, size_t textCount) {
    if (state == RegReadState::Error) {
        if (swprintf_s(text, textCount, L"Error (%ld)", err) < 0) text[0] = L'\0';
    } else if (state == RegReadState::Missing) {
        wcsncpy_s(text, textCount, L"OFF (not set)", _TRUNCATE);
    } else if (value == 0) {
        wcsncpy_s(text, textCount, L"OFF", _TRUNCATE);
    } else if (value == 1) {
        wcsncpy_s(text, textCount, L"DEV (1)", _TRUNCATE);
    } else if (value == 1024) {
        wcsncpy_s(text, textCount, L"ON (1024)", _TRUNCATE);
    } else {
        if (swprintf_s(text, textCount, L"Value %lu", value) < 0) text[0] = L'\0';
    }
}

static BOOL UpdateTrayIcon(BOOL add) {
    DWORD newValue = 0;
    LONG newError = ERROR_SUCCESS;
    RegReadState newState = ReadRegValue(&newValue, &newError);

    HICON icon = CreateStatusIcon(newState, newValue, GetTrayDpi());
    if (!icon) return FALSE;

    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = g_window;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = WM_TRAY_ICON;
    data.hIcon = icon;

    WCHAR status[48] = {};
    FormatStatusText(newState, newValue, newError, status, ARRAYSIZE(status));
    if (newState == RegReadState::Error) {
        swprintf_s(data.szTip, ARRAYSIZE(data.szTip),
                   L"DlssIndicator: %ls\nRight-click for options", status);
    } else {
        const bool isOff = (newState == RegReadState::Missing) || (newValue == 0);
        swprintf_s(data.szTip, ARRAYSIZE(data.szTip),
                   L"DlssIndicator: %ls\nLeft-click: turn %ls",
                   status, isOff ? L"ON" : L"OFF");
    }

    const bool doAdd = add || !g_trayAdded;
    BOOL succeeded = Shell_NotifyIconW(doAdd ? NIM_ADD : NIM_MODIFY, &data);
    if (succeeded && doAdd) {
        data.uVersion = NOTIFYICON_VERSION_4;
        if (!Shell_NotifyIconW(NIM_SETVERSION, &data)) {
            Shell_NotifyIconW(NIM_DELETE, &data);
            succeeded = FALSE;
        } else {
            data.uFlags = NIF_TIP | NIF_SHOWTIP;
            Shell_NotifyIconW(NIM_MODIFY, &data);
        }
    }

    if (succeeded) {
        HICON previousIcon = g_trayIcon;
        g_trayIcon = icon;
        if (previousIcon) DestroyIcon(previousIcon);

        g_valueState = newState;
        g_value = newValue;
        g_valueError = newError;
        g_trayAdded = true;
        g_trayRetryCount = 0;
        KillTimer(g_window, IDT_TRAY_RETRY);
    } else {
        DestroyIcon(icon);
    }
    return succeeded;
}

static BOOL ScheduleTrayRetry() {
    if (!g_window) return FALSE;
    g_trayRetryCount = 0;
    if (SetTimer(g_window, IDT_TRAY_RETRY, TRAY_RETRY_INTERVAL_MS, nullptr)) {
        return TRUE;
    }
    MessageBoxW(nullptr, L"Could not retry creating the notification area icon.",
                L"DLSS Indicator Tray", MB_OK | MB_ICONERROR);
    DestroyWindow(g_window);
    return FALSE;
}

static void ShowNotification(LPCWSTR title, LPCWSTR message, DWORD flags) {
    if (!g_trayAdded || !g_window) return;
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = g_window;
    data.uID = 1;
    data.uFlags = NIF_INFO;
    wcsncpy_s(data.szInfoTitle, ARRAYSIZE(data.szInfoTitle), title, _TRUNCATE);
    wcsncpy_s(data.szInfo, ARRAYSIZE(data.szInfo), message, _TRUNCATE);
    data.dwInfoFlags = flags | NIIF_RESPECT_QUIET_TIME;
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

static BOOL AddTrayMenuItem(HMENU menu, UINT command, TrayMenuItem* item) {
    if (!item) return FALSE;
    MENUITEMINFOW menuItem = {};
    menuItem.cbSize = sizeof(menuItem);
    menuItem.fMask = MIIM_FTYPE | MIIM_ID | MIIM_DATA | MIIM_STATE;
    menuItem.fType = MFT_OWNERDRAW;
    menuItem.fState = (item->disabled || item->separator)
        ? (MFS_DISABLED | MFS_GRAYED) : MFS_ENABLED;
    menuItem.wID = command;
    menuItem.dwItemData = reinterpret_cast<ULONG_PTR>(item);
    return InsertMenuItemW(menu, GetMenuItemCount(menu), TRUE, &menuItem);
}

static void MeasureTrayMenuItem(MEASUREITEMSTRUCT* measure) {
    if (!measure) return;
    const TrayMenuItem* item =
        reinterpret_cast<const TrayMenuItem*>(measure->itemData);
    if (!item) return;

    const UINT dpi = g_menuDpi ? g_menuDpi : 96;
    measure->itemWidth = MulDiv(150, dpi, 96);
    measure->itemHeight = MulDiv(item->separator ? 9 : 26, dpi, 96);
    if (item->separator || !item->text) return;

    HDC dc = GetDC(g_window);
    if (!dc) return;
    HFONT font = g_menuFont
        ? g_menuFont
        : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    HGDIOBJ previousFont = SelectObject(dc, font);
    if (!previousFont || previousFont == HGDI_ERROR) {
        ReleaseDC(g_window, dc);
        return;
    }
    SIZE textSize = {};
    GetTextExtentPoint32W(dc, item->text,
                          static_cast<int>(wcslen(item->text)), &textSize);
    SelectObject(dc, previousFont);
    ReleaseDC(g_window, dc);

    const LONG textWidth = textSize.cx + MulDiv(24, dpi, 96);
    const LONG textHeight = textSize.cy + MulDiv(8, dpi, 96);
    if (textWidth > 0 && measure->itemWidth < static_cast<UINT>(textWidth)) {
        measure->itemWidth = static_cast<UINT>(textWidth);
    }
    if (textHeight > 0 &&
        measure->itemHeight < static_cast<UINT>(textHeight)) {
        measure->itemHeight = static_cast<UINT>(textHeight);
    }
}

static void DrawTrayMenuItem(const DRAWITEMSTRUCT* draw) {
    if (!draw) return;
    const TrayMenuItem* item =
        reinterpret_cast<const TrayMenuItem*>(draw->itemData);
    if (!item) return;

    const UINT dpi = g_menuDpi ? g_menuDpi : 96;
    const bool selected = (draw->itemState & ODS_SELECTED) != 0 &&
                          !item->disabled && !item->separator;

    COLORREF background = 0;
    COLORREF foreground = 0;
    COLORREF separatorColor = 0;
    if (g_menuHighContrast) {
        background = GetSysColor(selected ? COLOR_HIGHLIGHT : COLOR_MENU);
        foreground = GetSysColor(item->disabled
                                     ? COLOR_GRAYTEXT
                                     : (selected ? COLOR_HIGHLIGHTTEXT
                                                 : COLOR_MENUTEXT));
        separatorColor = GetSysColor(COLOR_GRAYTEXT);
    } else if (g_menuDarkTheme) {
        background = selected ? RGB(62, 62, 62) : RGB(32, 32, 32);
        foreground = item->disabled ? RGB(128, 128, 128)
                                    : RGB(240, 240, 240);
        separatorColor = RGB(72, 72, 72);
    } else {
        background = selected ? RGB(220, 235, 252) : RGB(249, 249, 249);
        foreground = item->disabled ? RGB(109, 109, 109) : RGB(32, 32, 32);
        separatorColor = RGB(210, 210, 210);
    }

    HBRUSH backgroundBrush = CreateSolidBrush(background);
    if (backgroundBrush) {
        FillRect(draw->hDC, &draw->rcItem, backgroundBrush);
        DeleteObject(backgroundBrush);
    }

    if (item->separator) {
        const int y = (draw->rcItem.top + draw->rcItem.bottom) / 2;
        const int pad = MulDiv(8, dpi, 96);
        int penWidth = MulDiv(1, dpi, 96);
        if (penWidth < 1) penWidth = 1;
        HPEN pen = CreatePen(PS_SOLID, penWidth, separatorColor);
        if (pen) {
            HGDIOBJ previousPen = SelectObject(draw->hDC, pen);
            if (previousPen && previousPen != HGDI_ERROR) {
                MoveToEx(draw->hDC, draw->rcItem.left + pad, y, nullptr);
                LineTo(draw->hDC, draw->rcItem.right - pad, y);
                SelectObject(draw->hDC, previousPen);
            }
            DeleteObject(pen);
        }
        return;
    }

    if ((draw->itemState & ODS_CHECKED) != 0) {
        bool isRadio = false;
        MENUITEMINFOW info = {};
        info.cbSize = sizeof(info);
        info.fMask = MIIM_FTYPE;
        if (GetMenuItemInfoW(reinterpret_cast<HMENU>(draw->hwndItem),
                             draw->itemID, FALSE, &info)) {
            isRadio = (info.fType & MFT_RADIOCHECK) != 0;
        }

        const int centerY = (draw->rcItem.top + draw->rcItem.bottom) / 2;
        if (isRadio) {
            int r = MulDiv(3, dpi, 96);
            if (r < 2) r = 2;
            const int cx = draw->rcItem.left + MulDiv(14, dpi, 96);
            HBRUSH dotBrush = CreateSolidBrush(foreground);
            HPEN nullPen = static_cast<HPEN>(GetStockObject(NULL_PEN));
            if (dotBrush) {
                HGDIOBJ oldBrush = SelectObject(draw->hDC, dotBrush);
                HGDIOBJ oldPen = SelectObject(draw->hDC, nullPen);
                if (oldBrush && oldBrush != HGDI_ERROR &&
                    oldPen && oldPen != HGDI_ERROR) {
                    Ellipse(draw->hDC, cx - r, centerY - r,
                            cx + r + 1, centerY + r + 1);
                }
                if (oldPen && oldPen != HGDI_ERROR) {
                    SelectObject(draw->hDC, oldPen);
                }
                if (oldBrush && oldBrush != HGDI_ERROR) {
                    SelectObject(draw->hDC, oldBrush);
                }
                DeleteObject(dotBrush);
            }
        } else {
            int penWidth = MulDiv(2, dpi, 96);
            if (penWidth < 1) penWidth = 1;
            HPEN pen = CreatePen(PS_SOLID, penWidth, foreground);
            if (pen) {
                HGDIOBJ previousPen = SelectObject(draw->hDC, pen);
                if (previousPen && previousPen != HGDI_ERROR) {
                    const int x = draw->rcItem.left + MulDiv(10, dpi, 96);
                    MoveToEx(draw->hDC, x, centerY, nullptr);
                    LineTo(draw->hDC, x + MulDiv(3, dpi, 96),
                           centerY + MulDiv(3, dpi, 96));
                    LineTo(draw->hDC, x + MulDiv(9, dpi, 96),
                           centerY - MulDiv(4, dpi, 96));
                    SelectObject(draw->hDC, previousPen);
                }
                DeleteObject(pen);
            }
        }
    }

    if (item->text) {
        RECT textRect = draw->rcItem;
        textRect.left += MulDiv(28, dpi, 96);
        SetBkMode(draw->hDC, TRANSPARENT);
        SetTextColor(draw->hDC, foreground);
        HFONT font = g_menuFont
            ? g_menuFont
            : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        HGDIOBJ previousFont = SelectObject(draw->hDC, font);
        if (previousFont && previousFont != HGDI_ERROR) {
            DrawTextW(draw->hDC, item->text, -1, &textRect,
                      DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
            SelectObject(draw->hDC, previousFont);
        }
    }
}

static void ShowTrayMenu(const POINT* anchor) {
    if (g_menuOpen) return;
    g_menuOpen = true;

    UpdateTrayIcon(FALSE);

    POINT menuPos = {};
    if (anchor &&
        MonitorFromPoint(*anchor, MONITOR_DEFAULTTONULL) != nullptr) {
        menuPos = *anchor;
    } else if (!GetCursorPos(&menuPos)) {
        menuPos.x = 0;
        menuPos.y = 0;
    }

    g_menuHighContrast = IsHighContrastEnabled();
    g_menuDarkTheme = !g_menuHighContrast && IsDarkSystemTheme();
    g_menuDpi = GetDpiForPointSafe(menuPos);
    ApplyPreferredAppModeForMenus(!g_menuHighContrast && g_menuDarkTheme);
    DestroyMenuFont();
    g_menuFont = CreateMenuFontForDpi(g_menuDpi, &g_menuFontOwned);

    HMENU menu = CreatePopupMenu();
    if (!menu) {
        DestroyMenuFont();
        g_menuOpen = false;
        return;
    }

    BOOL autoStartEnabled = FALSE;
    BOOL autoStartStateKnown = IsAutoStartEnabled(&autoStartEnabled);
    if (!autoStartStateKnown) {
        ShowNotification(L"DLSS Indicator",
                         L"Could not read Windows startup setting.", NIIF_ERROR);
    }

    WCHAR status[64] = {};
    WCHAR statusLine[128] = {};
    FormatStatusText(g_valueState, g_value, g_valueError, status,
                     ARRAYSIZE(status));
    if (swprintf_s(statusLine, ARRAYSIZE(statusLine), L"Current: %ls",
                   status) < 0) {
        wcsncpy_s(statusLine, ARRAYSIZE(statusLine), L"Current: unknown",
                  _TRUNCATE);
    }

    const BOOL busy =
        InterlockedCompareExchange(&g_applyInProgress, 0, 0) != 0;
    TrayMenuItem items[] = {
        { statusLine, FALSE, TRUE },
        { nullptr, TRUE, FALSE },
        { L"OFF (0)", FALSE, busy },
        { L"DEV (1)", FALSE, busy },
        { L"ON (1024)", FALSE, busy },
        { nullptr, TRUE, FALSE },
        { L"Refresh", FALSE, FALSE },
        { L"Open in Registry Editor (copies path)", FALSE, FALSE },
        { nullptr, TRUE, FALSE },
        { L"Enable startup with Windows", FALSE, FALSE },
        { L"Disable startup with Windows", FALSE, FALSE },
        { nullptr, TRUE, FALSE },
        { L"Exit", FALSE, FALSE },
    };
    const UINT commands[] = {
        0, 0, ID_MODE_OFF, ID_MODE_DEV, ID_MODE_ON, 0,
        ID_REFRESH, ID_OPEN_REGEDIT, 0, ID_ENABLE_AUTOSTART,
        ID_DISABLE_AUTOSTART, 0, ID_EXIT
    };

    for (size_t i = 0; i < ARRAYSIZE(items); ++i) {
        if (!AddTrayMenuItem(menu, commands[i], &items[i])) {
            DestroyMenu(menu);
            DestroyMenuFont();
            g_menuOpen = false;
            return;
        }
    }

    UINT checkedCommand = 0;
    if (g_valueState == RegReadState::Present) {
        if (g_value == 0) checkedCommand = ID_MODE_OFF;
        else if (g_value == 1) checkedCommand = ID_MODE_DEV;
        else if (g_value == 1024) checkedCommand = ID_MODE_ON;
    }
    if (checkedCommand != 0) {
        CheckMenuRadioItem(menu, ID_MODE_OFF, ID_MODE_ON, checkedCommand,
                           MF_BYCOMMAND);
    }
    if (autoStartStateKnown) {
        CheckMenuRadioItem(menu, ID_ENABLE_AUTOSTART, ID_DISABLE_AUTOSTART,
                           autoStartEnabled ? ID_ENABLE_AUTOSTART
                                            : ID_DISABLE_AUTOSTART,
                           MF_BYCOMMAND);
    }

    SetForegroundWindow(g_window);
    UINT command = static_cast<UINT>(TrackPopupMenu(
        menu, TPM_RIGHTBUTTON | TPM_RETURNCMD,
        menuPos.x, menuPos.y, 0, g_window, nullptr));
    DestroyMenu(menu);
    DestroyMenuFont();
    g_menuOpen = false;

    PostMessageW(g_window, WM_NULL, 0, 0);
    if (command != 0) {
        PostMessageW(g_window, WM_COMMAND, command, 0);
    }
}

static DWORD WINAPI ApplyWorkerThread(LPVOID param) {
    ApplyRequest* request = static_cast<ApplyRequest*>(param);
    const HWND window = request->window;
    const DWORD value = request->value;
    HeapFree(GetProcessHeap(), 0, request);

    using CoInitializeExFn = HRESULT(WINAPI*)(LPVOID, DWORD);
    using CoUninitializeFn = void(WINAPI*)();
    HMODULE ole32 = LoadLibraryExW(L"ole32.dll", nullptr,
                                   LOAD_LIBRARY_SEARCH_SYSTEM32);
    CoInitializeExFn coInit =
        LoadProcSafe<CoInitializeExFn>(ole32, "CoInitializeEx");
    CoUninitializeFn coUninit =
        LoadProcSafe<CoUninitializeFn>(ole32, "CoUninitialize");
    bool comInitialized = false;
    if (coInit) {
        comInitialized = SUCCEEDED(coInit(
            nullptr, kCoinitApartmentThreaded | kCoinitDisableOle1Dde));
    }

    ApplyStatus status = APPLY_FAILED;
    WCHAR* exePath = GetCurrentExecutablePath();
    if (exePath) {
        WCHAR parameters[64] = {};
        if (swprintf_s(parameters, ARRAYSIZE(parameters),
                       L"--write-registry %lu", value) >= 0) {
            SHELLEXECUTEINFOW executeInfo = {};
            executeInfo.cbSize = sizeof(executeInfo);
            executeInfo.fMask = SEE_MASK_NOCLOSEPROCESS;
            executeInfo.hwnd = window;
            executeInfo.lpVerb = L"runas";
            executeInfo.lpFile = exePath;
            executeInfo.lpParameters = parameters;
            executeInfo.nShow = SW_HIDE;
            if (!ShellExecuteExW(&executeInfo)) {
                status = (GetLastError() == ERROR_CANCELLED)
                    ? APPLY_CANCELLED : APPLY_FAILED;
            } else if (!executeInfo.hProcess) {
                status = APPLY_FAILED;
            } else {
                DWORD waitResult = WaitForSingleObject(
                    executeInfo.hProcess, ELEVATED_WAIT_TIMEOUT_MS);
                if (waitResult == WAIT_TIMEOUT) {
                    status = APPLY_TIMEOUT;
                } else if (waitResult == WAIT_OBJECT_0) {
                    DWORD exitCode = 1;
                    if (GetExitCodeProcess(executeInfo.hProcess, &exitCode) &&
                        exitCode == 0) {
                        status = APPLY_OK;
                    }
                }
                CloseHandle(executeInfo.hProcess);
            }
        }
        HeapFree(GetProcessHeap(), 0, exePath);
    }

    if (comInitialized && coUninit) coUninit();
    if (ole32) FreeLibrary(ole32);
    if (!PostMessageW(window, WM_APPLY_DONE, static_cast<WPARAM>(value),
                      static_cast<LPARAM>(status))) {
        InterlockedExchange(&g_applyInProgress, 0);
    }
    return 0;
}

static void ApplyValue(DWORD value) {
    if (value != 0 && value != 1 && value != 1024) return;
    if (InterlockedCompareExchange(&g_applyInProgress, 1, 0) != 0) return;

    LONG directErr = WriteRegValue(value);
    if (directErr == ERROR_SUCCESS) {
        InterlockedExchange(&g_applyInProgress, 0);
        UpdateTrayIcon(FALSE);
        return;
    }
    if (directErr != ERROR_ACCESS_DENIED &&
        directErr != ERROR_PRIVILEGE_NOT_HELD) {
        InterlockedExchange(&g_applyInProgress, 0);
        ShowNotification(L"DLSS Indicator",
                         L"Could not write the registry value.", NIIF_ERROR);
        return;
    }

    ApplyRequest* request = static_cast<ApplyRequest*>(
        HeapAlloc(GetProcessHeap(), 0, sizeof(ApplyRequest)));
    if (!request) {
        InterlockedExchange(&g_applyInProgress, 0);
        ShowNotification(L"DLSS Indicator",
                         L"Could not allocate elevation request.", NIIF_ERROR);
        return;
    }
    request->window = g_window;
    request->value = value;

    HANDLE thread =
        CreateThread(nullptr, 0, ApplyWorkerThread, request, 0, nullptr);
    if (!thread) {
        HeapFree(GetProcessHeap(), 0, request);
        InterlockedExchange(&g_applyInProgress, 0);
        ShowNotification(L"DLSS Indicator",
                         L"Could not start elevation worker.", NIIF_ERROR);
        return;
    }
    CloseHandle(thread);
}

static void ToggleBinaryValue() {
    if (g_menuOpen ||
        InterlockedCompareExchange(&g_applyInProgress, 0, 0) != 0) {
        return;
    }

    DWORD currentValue = 0;
    LONG readError = ERROR_SUCCESS;
    RegReadState state = ReadRegValue(&currentValue, &readError);
    UpdateTrayIcon(FALSE);

    if (state == RegReadState::Error) {
        WCHAR message[128] = {};
        swprintf_s(message, ARRAYSIZE(message),
                   L"Could not read the registry value (error %ld); no changes made.",
                   readError);
        ShowNotification(L"DLSS Indicator", message, NIIF_ERROR);
        return;
    }
    const bool isOff =
        (state == RegReadState::Missing) || (currentValue == 0);
    ApplyValue(isOff ? 1024 : 0);
}

static void SetAutoStartFromMenu(BOOL enabled) {
    if (!SetAutoStartEnabled(enabled)) {
        ShowNotification(L"DLSS Indicator",
                         enabled ? L"Could not enable startup with Windows."
                                 : L"Could not disable startup with Windows.",
                         NIIF_ERROR);
    }
}

static BOOL CopyToClipboard(LPCWSTR text) {
    if (!text) return FALSE;
    const size_t bytes = (wcslen(text) + 1) * sizeof(WCHAR);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return FALSE;

    void* data = GlobalLock(memory);
    if (!data) {
        GlobalFree(memory);
        return FALSE;
    }
    memcpy(data, text, bytes);
    GlobalUnlock(memory);

    if (!OpenClipboard(g_window)) {
        GlobalFree(memory);
        return FALSE;
    }
    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, memory)) {
        CloseClipboard();
        GlobalFree(memory);
        return FALSE;
    }
    CloseClipboard();
    return TRUE;
}

static void FindExistingRegeditTarget(WCHAR* outBuf, size_t outCount) {
    WCHAR subPath[128] = {};
    wcsncpy_s(subPath, ARRAYSIZE(subPath), REG_PATH, _TRUNCATE);
    while (subPath[0] != L'\0') {
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subPath, 0,
                          KEY_QUERY_VALUE | KEY_WOW64_64KEY,
                          &hKey) == ERROR_SUCCESS) {
            RegCloseKey(hKey);
            swprintf_s(outBuf, outCount, L"Computer\\HKEY_LOCAL_MACHINE\\%ls",
                       subPath);
            return;
        }
        WCHAR* slash = wcsrchr(subPath, L'\\');
        if (!slash) break;
        *slash = L'\0';
    }
    wcsncpy_s(outBuf, outCount, L"Computer\\HKEY_LOCAL_MACHINE\\SOFTWARE",
              _TRUNCATE);
}

static void OpenRegedit() {
    WCHAR targetPath[256] = {};
    if (swprintf_s(targetPath, ARRAYSIZE(targetPath),
                   L"Computer\\HKEY_LOCAL_MACHINE\\%ls", REG_PATH) >= 0 &&
        !CopyToClipboard(targetPath)) {
        ShowNotification(L"DLSS Indicator",
                         L"Could not copy the registry key path to the clipboard.",
                         NIIF_WARNING);
    }

    WCHAR lastKeyPath[256] = {};
    FindExistingRegeditTarget(lastKeyPath, ARRAYSIZE(lastKeyPath));
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REGEDIT_APPLET_PATH, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr,
                        &hKey, nullptr) == ERROR_SUCCESS) {
        const size_t bytes = (wcslen(lastKeyPath) + 1) * sizeof(WCHAR);
        if (bytes <= MAXDWORD) {
            LONG result = RegSetValueExW(
                hKey, L"LastKey", 0, REG_SZ,
                reinterpret_cast<const BYTE*>(lastKeyPath),
                static_cast<DWORD>(bytes));
            if (result != ERROR_SUCCESS) {
                ShowNotification(L"DLSS Indicator",
                                 L"Could not set the Registry Editor location.",
                                 NIIF_WARNING);
            }
        }
        RegCloseKey(hKey);
    } else {
        ShowNotification(L"DLSS Indicator",
                         L"Could not save the Registry Editor location.",
                         NIIF_WARNING);
    }

    WCHAR windowsDir[MAX_PATH] = {};
    UINT winLen = GetWindowsDirectoryW(windowsDir, ARRAYSIZE(windowsDir));
    if (winLen == 0 || winLen >= ARRAYSIZE(windowsDir)) {
        ShowNotification(L"DLSS Indicator",
                         L"Could not locate Registry Editor.", NIIF_ERROR);
        return;
    }

    WCHAR regeditPath[MAX_PATH + 16] = {};
    const LPCWSTR sep = windowsDir[winLen - 1] == L'\\' ? L"" : L"\\";
    if (swprintf_s(regeditPath, ARRAYSIZE(regeditPath), L"%ls%lsregedit.exe",
                   windowsDir, sep) < 0) {
        ShowNotification(L"DLSS Indicator",
                         L"Could not locate Registry Editor.", NIIF_ERROR);
        return;
    }

    SHELLEXECUTEINFOW executeInfo = {};
    executeInfo.cbSize = sizeof(executeInfo);
    executeInfo.hwnd = g_window;
    executeInfo.lpVerb = L"open";
    executeInfo.lpFile = regeditPath;
    executeInfo.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&executeInfo)) {
        if (GetLastError() == ERROR_CANCELLED) {
            ShowNotification(
                L"DLSS Indicator",
                L"Administrator approval was canceled; Registry Editor was not opened.",
                NIIF_WARNING);
        } else {
            ShowNotification(L"DLSS Indicator",
                             L"Could not open Registry Editor.", NIIF_ERROR);
        }
    }
}

static bool ParseWriteRegistryCommand(LPCWSTR commandLine, DWORD* outValue) {
    if (!commandLine || !outValue) return false;
    LPCWSTR p = commandLine;
    while (*p == L' ' || *p == L'\t') ++p;

    constexpr LPCWSTR kPrefix = L"--write-registry";
    constexpr size_t kPrefixLen = 16;
    if (wcsncmp(p, kPrefix, kPrefixLen) != 0) return false;

    p += kPrefixLen;
    if (*p != L' ' && *p != L'\t') return false;
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p < L'0' || *p > L'9') return false;

    wchar_t* end = nullptr;
    errno = 0;
    unsigned long parsed = wcstoul(p, &end, 10);
    if (errno != 0 || end == p) return false;
    while (*end == L' ' || *end == L'\t') ++end;
    if (*end != L'\0') return false;
    if (parsed != 0 && parsed != 1 && parsed != 1024) return false;

    *outValue = static_cast<DWORD>(parsed);
    return true;
}

static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam,
                                   LPARAM lParam) {
    if (g_taskbarCreated != 0 && message == g_taskbarCreated) {
        g_trayAdded = false;
        if (!UpdateTrayIcon(TRUE)) {
            ScheduleTrayRetry();
        }
        return 0;
    }

    switch (message) {
        case WM_TIMER:
            if (wParam == IDT_TRAY_RETRY) {
                if (UpdateTrayIcon(TRUE)) return 0;
                if (++g_trayRetryCount >= TRAY_MAX_RETRIES) {
                    KillTimer(window, IDT_TRAY_RETRY);
                    if (!g_trayAdded) {
                        MessageBoxW(nullptr,
                                    L"Could not create the notification area icon.",
                                    L"DLSS Indicator Tray",
                                    MB_OK | MB_ICONERROR);
                        DestroyWindow(window);
                    }
                }
                return 0;
            }
            break;
        case WM_APPLY_DONE: {
            InterlockedExchange(&g_applyInProgress, 0);
            const ApplyStatus status = static_cast<ApplyStatus>(lParam);
            if (status == APPLY_OK) {
                UpdateTrayIcon(FALSE);
            } else if (status == APPLY_CANCELLED) {
                ShowNotification(
                    L"DLSS Indicator",
                    L"Administrator approval was canceled; no changes made.",
                    NIIF_WARNING);
            } else if (status == APPLY_TIMEOUT) {
                ShowNotification(
                    L"DLSS Indicator",
                    L"Timed out waiting for the elevated registry update.",
                    NIIF_ERROR);
            } else {
                ShowNotification(L"DLSS Indicator",
                                 L"Could not write the registry value.",
                                 NIIF_ERROR);
            }
            return 0;
        }
        case WM_DISPLAYCHANGE:
            if (g_trayAdded) {
                UpdateTrayIcon(FALSE);
            }
            break;
        case WM_MEASUREITEM: {
            MEASUREITEMSTRUCT* measure =
                reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if (measure && measure->CtlType == ODT_MENU) {
                MeasureTrayMenuItem(measure);
                return TRUE;
            }
            break;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT* draw =
                reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (draw && draw->CtlType == ODT_MENU) {
                DrawTrayMenuItem(draw);
                return TRUE;
            }
            break;
        }
        case WM_TRAY_ICON: {
            const UINT event = LOWORD(lParam);
            if (event == WM_CONTEXTMENU) {
                POINT anchor = { GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam) };
                ShowTrayMenu(&anchor);
            } else if (event == NIN_SELECT || event == NIN_KEYSELECT) {
                ToggleBinaryValue();
            }
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case ID_MODE_OFF: ApplyValue(0); return 0;
                case ID_MODE_DEV: ApplyValue(1); return 0;
                case ID_MODE_ON: ApplyValue(1024); return 0;
                case ID_REFRESH: UpdateTrayIcon(FALSE); return 0;
                case ID_OPEN_REGEDIT: OpenRegedit(); return 0;
                case ID_EXIT: DestroyWindow(window); return 0;
                case ID_ENABLE_AUTOSTART: SetAutoStartFromMenu(TRUE); return 0;
                case ID_DISABLE_AUTOSTART: SetAutoStartFromMenu(FALSE); return 0;
            }
            break;
        case WM_DESTROY: {
            KillTimer(window, IDT_TRAY_RETRY);
            DestroyMenuFont();
            if (g_trayAdded) {
                NOTIFYICONDATAW data = {};
                data.cbSize = sizeof(data);
                data.hWnd = window;
                data.uID = 1;
                Shell_NotifyIconW(NIM_DELETE, &data);
                g_trayAdded = false;
            }
            if (g_trayIcon) {
                DestroyIcon(g_trayIcon);
                g_trayIcon = nullptr;
            }
            g_window = nullptr;
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int) {
    LPCWSTR trimmed = commandLine ? commandLine : L"";
    while (*trimmed == L' ' || *trimmed == L'\t') ++trimmed;
    if (*trimmed != L'\0') {
        DWORD targetValue = 0;
        if (ParseWriteRegistryCommand(trimmed, &targetValue)) {
            return WriteRegValue(targetValue) == ERROR_SUCCESS ? 0 : 1;
        }
        return 2;
    }

    SetLastError(ERROR_SUCCESS);
    HANDLE instanceMutex =
        CreateMutexW(nullptr, FALSE, L"Local\\DlssIndicatorTray");
    if (!instanceMutex) {
        return GetLastError() == ERROR_ACCESS_DENIED ? 0 : 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(instanceMutex);
        return 0;
    }

    const WCHAR className[] = L"DlssIndicatorTrayWindow";
    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = className;
    if (!RegisterClassExW(&windowClass)) {
        CloseHandle(instanceMutex);
        return 1;
    }

    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_window = CreateWindowExW(0, className, L"DLSS Indicator Tray", 0,
                               0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!g_window) {
        UnregisterClassW(className, instance);
        CloseHandle(instanceMutex);
        return 1;
    }

    if (!UpdateTrayIcon(TRUE)) {
        ScheduleTrayRetry();
    }

    MSG message = {};
    BOOL getResult = 0;
    while ((getResult = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    if (getResult == -1 && g_window && IsWindow(g_window)) {
        DestroyWindow(g_window);
    }
    UnregisterClassW(className, instance);
    CloseHandle(instanceMutex);
    return (getResult == -1) ? 1 : static_cast<int>(message.wParam);
}
