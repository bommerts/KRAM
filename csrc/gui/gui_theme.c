#include "gui_internal.h"
#include <stdio.h>

/* ============================================================================
 * KRAM Pure C Theme Engine (System / Light / Dark) + Vector GDI Primitives
 * ============================================================================ */

gui_theme_t g_theme;
gui_theme_mode_t g_theme_mode = GUI_THEME_SYSTEM;
HINSTANCE g_hinst = NULL;
HICON g_hicon_big = NULL;
HICON g_hicon_small = NULL;

typedef HRESULT (WINAPI *pfn_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
typedef HRESULT (WINAPI *pfn_SetWindowTheme)(HWND, LPCWSTR, LPCWSTR);
typedef int     (WINAPI *pfn_SetPreferredAppMode)(int);
typedef void    (WINAPI *pfn_FlushMenuThemes)(void);
typedef UINT    (WINAPI *pfn_GetDpiForSystem)(void);

static HMODULE s_dwmapi = NULL;
static HMODULE s_uxtheme = NULL;
static pfn_DwmSetWindowAttribute s_dwm_set_attr = NULL;
static pfn_SetWindowTheme        s_set_win_theme = NULL;
static pfn_SetPreferredAppMode   s_set_app_mode = NULL;
static pfn_FlushMenuThemes       s_flush_menus = NULL;

int gui_dpi(int px) {
    int d = (g_theme.dpi > 0) ? g_theme.dpi : 96;
    return MulDiv(px, d, 96);
}

void gui_a2w(const char *src, wchar_t *dst, int dst_cap) {
    if (!dst || dst_cap <= 0) return;
    if (!src || !src[0]) { dst[0] = 0; return; }
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1, dst, dst_cap);
    if (n == 0) MultiByteToWideChar(CP_ACP, 0, src, -1, dst, dst_cap);
    dst[dst_cap - 1] = 0;
}

void gui_w2a(const wchar_t *src, char *dst, int dst_cap) {
    if (!dst || dst_cap <= 0) return;
    if (!src || !src[0]) { dst[0] = 0; return; }
    WideCharToMultiByte(CP_ACP, 0, src, -1, dst, dst_cap, NULL, NULL);
    dst[dst_cap - 1] = 0;
}

void gui_format_size(uint64_t bytes, wchar_t *out, size_t cap) {
    if (bytes < 1024ULL) {
        swprintf(out, cap, L"%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        swprintf(out, cap, L"%.1f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        swprintf(out, cap, L"%.2f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        swprintf(out, cap, L"%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
}

bool gui_theme_system_is_dark(void) {
    HKEY hkey = NULL;
    DWORD val = 1, sz = sizeof(val);
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &hkey) == ERROR_SUCCESS) {
        RegQueryValueExW(hkey, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&val, &sz);
        RegCloseKey(hkey);
    }
    return (val == 0);
}

gui_theme_mode_t gui_theme_load_pref(void) {
    HKEY hkey = NULL;
    DWORD val = 0, sz = sizeof(val);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\KRAM", 0, KEY_READ, &hkey) == ERROR_SUCCESS) {
        RegQueryValueExW(hkey, L"Theme", NULL, NULL, (LPBYTE)&val, &sz);
        RegCloseKey(hkey);
    }
    if (val > 2) val = 0;
    return (gui_theme_mode_t)val;
}

void gui_theme_save_pref(gui_theme_mode_t mode) {
    HKEY hkey = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\KRAM", 0, NULL, 0, KEY_WRITE, NULL, &hkey, NULL) == ERROR_SUCCESS) {
        DWORD val = (DWORD)mode;
        RegSetValueExW(hkey, L"Theme", 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
        RegCloseKey(hkey);
    }
}

const wchar_t *gui_theme_mode_label(gui_theme_mode_t mode) {
    switch (mode) {
        case GUI_THEME_LIGHT: return L"Light";
        case GUI_THEME_DARK:  return L"Dark";
        default:              return L"System";
    }
}

static void free_theme_gdi(void) {
    if (g_theme.br_window)   { DeleteObject(g_theme.br_window);   g_theme.br_window = NULL; }
    if (g_theme.br_surface)  { DeleteObject(g_theme.br_surface);  g_theme.br_surface = NULL; }
    if (g_theme.br_elevated) { DeleteObject(g_theme.br_elevated); g_theme.br_elevated = NULL; }
    if (g_theme.br_input)    { DeleteObject(g_theme.br_input);    g_theme.br_input = NULL; }
    if (g_theme.br_list)     { DeleteObject(g_theme.br_list);     g_theme.br_list = NULL; }
    if (g_theme.font_ui)       { DeleteObject(g_theme.font_ui);       g_theme.font_ui = NULL; }
    if (g_theme.font_ui_bold)  { DeleteObject(g_theme.font_ui_bold);  g_theme.font_ui_bold = NULL; }
    if (g_theme.font_ui_small) { DeleteObject(g_theme.font_ui_small); g_theme.font_ui_small = NULL; }
    if (g_theme.font_ui_title) { DeleteObject(g_theme.font_ui_title); g_theme.font_ui_title = NULL; }
    if (g_theme.font_mono)     { DeleteObject(g_theme.font_mono);     g_theme.font_mono = NULL; }
}

void gui_theme_init(void) {
    memset(&g_theme, 0, sizeof(g_theme));
    s_dwmapi = LoadLibraryW(L"dwmapi.dll");
    if (s_dwmapi) {
        s_dwm_set_attr = (pfn_DwmSetWindowAttribute)GetProcAddress(s_dwmapi, "DwmSetWindowAttribute");
    }
    s_uxtheme = LoadLibraryW(L"uxtheme.dll");
    if (s_uxtheme) {
        s_set_win_theme = (pfn_SetWindowTheme)GetProcAddress(s_uxtheme, "SetWindowTheme");
        s_set_app_mode  = (pfn_SetPreferredAppMode)GetProcAddress(s_uxtheme, MAKEINTRESOURCEA(135));
        s_flush_menus   = (pfn_FlushMenuThemes)GetProcAddress(s_uxtheme, MAKEINTRESOURCEA(136));
    }

    int dpi = 96;
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        pfn_GetDpiForSystem fn = (pfn_GetDpiForSystem)GetProcAddress(u32, "GetDpiForSystem");
        if (fn) dpi = (int)fn();
    }

    g_theme_mode = gui_theme_load_pref();
    gui_theme_apply_mode(g_theme_mode, dpi);
}

void gui_theme_shutdown(void) {
    free_theme_gdi();
    if (s_uxtheme) { FreeLibrary(s_uxtheme); s_uxtheme = NULL; }
    if (s_dwmapi)  { FreeLibrary(s_dwmapi);  s_dwmapi = NULL; }
}

void gui_theme_apply_mode(gui_theme_mode_t mode, int dpi) {
    g_theme_mode = mode;
    if (dpi <= 0) dpi = (g_theme.dpi > 0) ? g_theme.dpi : 96;
    free_theme_gdi();
    g_theme.dpi = dpi;

    bool dark = (mode == GUI_THEME_DARK) || (mode == GUI_THEME_SYSTEM && gui_theme_system_is_dark());
    g_theme.is_dark = dark;

    if (s_set_app_mode) {
        /* 2 = ForceDark, 3 = ForceLight -> themes native Win32 popup menus & scrollbars */
        s_set_app_mode(dark ? 2 : 3);
        if (s_flush_menus) s_flush_menus();
    }

    if (dark) {
        g_theme.bg_window      = RGB(20, 23, 29);
        g_theme.bg_surface     = RGB(27, 32, 41);
        g_theme.bg_elevated    = RGB(35, 41, 54);
        g_theme.bg_input       = RGB(22, 26, 34);
        g_theme.bg_list        = RGB(22, 26, 34);
        g_theme.bg_list_alt    = RGB(26, 31, 41);
        g_theme.bg_hover       = RGB(42, 50, 66);
        g_theme.bg_selected    = RGB(33, 58, 92);
        g_theme.border         = RGB(45, 53, 70);
        g_theme.border_strong  = RGB(66, 78, 102);
        g_theme.text_primary   = RGB(232, 236, 244);
        g_theme.text_secondary = RGB(160, 172, 194);
        g_theme.text_muted     = RGB(114, 126, 148);
        g_theme.accent         = RGB(79, 140, 255);
        g_theme.accent_hover   = RGB(107, 160, 255);
        g_theme.accent_text    = RGB(255, 255, 255);
        g_theme.success        = RGB(46, 204, 113);
        g_theme.info           = RGB(56, 189, 248);
        g_theme.warning        = RGB(245, 158, 11);
        g_theme.danger         = RGB(239, 68, 68);
        g_theme.badge_krm      = RGB(99, 102, 241);
        g_theme.badge_zip      = RGB(14, 165, 233);
        g_theme.badge_rar      = RGB(168, 85, 247);
        g_theme.badge_arj      = RGB(234, 88, 12);
    } else {
        g_theme.bg_window      = RGB(243, 245, 249);
        g_theme.bg_surface     = RGB(255, 255, 255);
        g_theme.bg_elevated    = RGB(238, 241, 246);
        g_theme.bg_input       = RGB(255, 255, 255);
        g_theme.bg_list        = RGB(255, 255, 255);
        g_theme.bg_list_alt    = RGB(248, 250, 252);
        g_theme.bg_hover       = RGB(232, 238, 248);
        g_theme.bg_selected    = RGB(219, 234, 254);
        g_theme.border         = RGB(213, 220, 232);
        g_theme.border_strong  = RGB(180, 192, 212);
        g_theme.text_primary   = RGB(15, 23, 42);
        g_theme.text_secondary = RGB(71, 85, 105);
        g_theme.text_muted     = RGB(100, 116, 139);
        g_theme.accent         = RGB(37, 99, 235);
        g_theme.accent_hover   = RGB(29, 78, 216);
        g_theme.accent_text    = RGB(255, 255, 255);
        g_theme.success        = RGB(22, 163, 74);
        g_theme.info           = RGB(2, 132, 199);
        g_theme.warning        = RGB(217, 119, 6);
        g_theme.danger         = RGB(220, 38, 38);
        g_theme.badge_krm      = RGB(79, 70, 229);
        g_theme.badge_zip      = RGB(2, 132, 199);
        g_theme.badge_rar      = RGB(147, 51, 234);
        g_theme.badge_arj      = RGB(194, 65, 12);
    }

    g_theme.br_window   = CreateSolidBrush(g_theme.bg_window);
    g_theme.br_surface  = CreateSolidBrush(g_theme.bg_surface);
    g_theme.br_elevated = CreateSolidBrush(g_theme.bg_elevated);
    g_theme.br_input    = CreateSolidBrush(g_theme.bg_input);
    g_theme.br_list     = CreateSolidBrush(g_theme.bg_list);

    g_theme.font_ui = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_theme.font_ui_bold = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_theme.font_ui_small = CreateFontW(-MulDiv(8, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_theme.font_ui_title = CreateFontW(-MulDiv(12, dpi, 72), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_theme.font_mono = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
}

void gui_theme_apply_window(HWND hwnd) {
    if (!hwnd || !s_dwm_set_attr) return;
    BOOL dark = g_theme.is_dark ? TRUE : FALSE;
    /* Attr 20 (Win10 20H1+ / Win11) and fallback Attr 19 */
    if (FAILED(s_dwm_set_attr(hwnd, 20, &dark, sizeof(dark)))) {
        s_dwm_set_attr(hwnd, 19, &dark, sizeof(dark));
    }
    /* Windows 11 seamless caption, text & border colors */
    COLORREF cap = g_theme.bg_surface;
    COLORREF txt = g_theme.text_primary;
    COLORREF brd = g_theme.border;
    s_dwm_set_attr(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &cap, sizeof(cap));
    s_dwm_set_attr(hwnd, 36 /* DWMWA_TEXT_COLOR */,    &txt, sizeof(txt));
    s_dwm_set_attr(hwnd, 34 /* DWMWA_BORDER_COLOR */,  &brd, sizeof(brd));
}

void gui_theme_apply_control(HWND hwnd) {
    if (!hwnd || !s_set_win_theme) return;
    wchar_t cls[64] = {0};
    GetClassNameW(hwnd, cls, 64);
    if (_wcsicmp(cls, L"ComboBox") == 0) {
        s_set_win_theme(hwnd, g_theme.is_dark ? L"DarkMode_CFD" : L"Explorer", NULL);
    } else {
        s_set_win_theme(hwnd, g_theme.is_dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
    }
}

/* ============================================================================
 * Modern Rounded GDI Primitives & Vector Icons
 * ============================================================================ */
void gui_fill_round_rect(HDC hdc, const RECT *rc, int rad, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = (border == CLR_NONE) ? (HPEN)GetStockObject(NULL_PEN) : CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_b = SelectObject(hdc, br);
    HGDIOBJ old_p = SelectObject(hdc, pen);
    RoundRect(hdc, rc->left, rc->top, rc->right, rc->bottom, rad * 2, rad * 2);
    SelectObject(hdc, old_b);
    SelectObject(hdc, old_p);
    DeleteObject(br);
    if (border != CLR_NONE) DeleteObject(pen);
}

void gui_draw_pill(HDC hdc, const RECT *rc, const wchar_t *text, COLORREF bg, COLORREF fg) {
    int rad = (rc->bottom - rc->top) / 2;
    gui_fill_round_rect(hdc, rc, rad, bg, CLR_NONE);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, fg);
    HGDIOBJ old_f = SelectObject(hdc, g_theme.font_ui_bold);
    RECT tr = *rc;
    DrawTextW(hdc, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, old_f);
}

void gui_draw_button(const DRAWITEMSTRUCT *dis, bool is_primary, bool is_hovered) {
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    bool disabled = (dis->itemState & ODS_DISABLED) != 0;

    COLORREF bg, fg, brd;
    if (disabled) {
        bg = g_theme.bg_elevated;
        fg = g_theme.text_muted;
        brd = g_theme.border;
    } else if (is_primary) {
        bg = pressed ? g_theme.accent : (is_hovered ? g_theme.accent_hover : g_theme.accent);
        fg = g_theme.accent_text;
        brd = bg;
    } else {
        bg = pressed ? g_theme.bg_selected : (is_hovered ? g_theme.bg_hover : g_theme.bg_elevated);
        fg = g_theme.text_primary;
        brd = (dis->itemState & ODS_FOCUS) ? g_theme.accent : g_theme.border_strong;
    }

    /* Clear parent background behind rounded corners */
    FillRect(hdc, &rc, g_theme.br_window);
    gui_fill_round_rect(hdc, &rc, gui_dpi(6), bg, brd);

    wchar_t txt[128];
    GetWindowTextW(dis->hwndItem, txt, 128);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, fg);
    HGDIOBJ old_f = SelectObject(hdc, is_primary ? g_theme.font_ui_bold : g_theme.font_ui);
    DrawTextW(hdc, txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, old_f);
}

void gui_draw_vector_icon(HDC hdc, int cx, int cy, int sz, int icon_id, COLORREF col) {
    int r = sz / 2;
    int lw = (sz >= 18) ? 2 : 1;
    HPEN pen = CreatePen(PS_SOLID, lw, col);
    HBRUSH br = CreateSolidBrush(col);
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));

    switch (icon_id) {
        case VICON_ADD: {
            RoundRect(hdc, cx - r, cy - r, cx + r, cy + r, 4, 4);
            MoveToEx(hdc, cx - r / 2, cy, NULL); LineTo(hdc, cx + r / 2 + 1, cy);
            MoveToEx(hdc, cx, cy - r / 2, NULL); LineTo(hdc, cx, cy + r / 2 + 1);
            break;
        }
        case VICON_EXTRACT: {
            /* Tray + up arrow */
            MoveToEx(hdc, cx - r, cy + 1, NULL); LineTo(hdc, cx - r, cy + r);
            LineTo(hdc, cx + r, cy + r); LineTo(hdc, cx + r, cy + 1);
            MoveToEx(hdc, cx, cy + r - 3, NULL); LineTo(hdc, cx, cy - r + 1);
            MoveToEx(hdc, cx - r / 2, cy - r / 3, NULL); LineTo(hdc, cx, cy - r);
            LineTo(hdc, cx + r / 2, cy - r / 3);
            break;
        }
        case VICON_TEST: {
            /* Shield with checkmark */
            POINT pts[5] = {
                {cx, cy - r}, {cx + r, cy - r / 2}, {cx + r - 1, cy + r / 3},
                {cx, cy + r}, {cx - r + 1, cy + r / 3}
            };
            POINT poly[6] = { pts[0], pts[1], pts[2], pts[3], pts[4], {cx - r, cy - r / 2} };
            Polygon(hdc, poly, 6);
            MoveToEx(hdc, cx - r / 2 + 1, cy, NULL);
            LineTo(hdc, cx - 1, cy + r / 2 - 1);
            LineTo(hdc, cx + r / 2, cy - r / 3);
            break;
        }
        case VICON_VIEW: {
            /* Eye outline + pupil */
            Ellipse(hdc, cx - r, cy - r / 2 - 1, cx + r, cy + r / 2 + 1);
            SelectObject(hdc, br);
            Ellipse(hdc, cx - r / 3, cy - r / 3, cx + r / 3 + 1, cy + r / 3 + 1);
            break;
        }
        case VICON_CONVERT: {
            /* Dual horizontal arrows */
            MoveToEx(hdc, cx - r + 1, cy - r / 3, NULL); LineTo(hdc, cx + r - 1, cy - r / 3);
            MoveToEx(hdc, cx + r / 3, cy - r + 2, NULL); LineTo(hdc, cx + r - 1, cy - r / 3);
            LineTo(hdc, cx + r / 3, cy + 1);
            MoveToEx(hdc, cx + r - 1, cy + r / 3, NULL); LineTo(hdc, cx - r + 1, cy + r / 3);
            MoveToEx(hdc, cx - r / 3, cy - 1, NULL); LineTo(hdc, cx - r + 1, cy + r / 3);
            LineTo(hdc, cx - r / 3, cy + r - 2);
            break;
        }
        case VICON_INFO: {
            Ellipse(hdc, cx - r, cy - r, cx + r, cy + r);
            MoveToEx(hdc, cx, cy - 1, NULL); LineTo(hdc, cx, cy + r / 2 + 1);
            SelectObject(hdc, br);
            Ellipse(hdc, cx - 1, cy - r / 2 - 1, cx + 2, cy - r / 2 + 2);
            break;
        }
        case VICON_INSPECTOR: {
            RoundRect(hdc, cx - r, cy - r + 1, cx + r, cy + r - 1, 3, 3);
            MoveToEx(hdc, cx + r / 4, cy - r + 1, NULL); LineTo(hdc, cx + r / 4, cy + r - 1);
            break;
        }
        case VICON_SHELL: {
            /* Context menu card */
            RoundRect(hdc, cx - r + 1, cy - r, cx + r - 1, cy + r, 3, 3);
            MoveToEx(hdc, cx - r / 2, cy - r / 3, NULL); LineTo(hdc, cx + r / 2, cy - r / 3);
            MoveToEx(hdc, cx - r / 2, cy, NULL); LineTo(hdc, cx + r / 2, cy);
            MoveToEx(hdc, cx - r / 2, cy + r / 3, NULL); LineTo(hdc, cx + r / 4, cy + r / 3);
            break;
        }
        case VICON_THEME: {
            /* Half sun / half moon circle */
            Ellipse(hdc, cx - r + 1, cy - r + 1, cx + r - 1, cy + r - 1);
            SelectObject(hdc, br);
            Pie(hdc, cx - r + 1, cy - r + 1, cx + r - 1, cy + r - 1, cx, cy - r, cx, cy + r);
            break;
        }
        case VICON_BACK: {
            MoveToEx(hdc, cx + r - 2, cy, NULL); LineTo(hdc, cx - r + 2, cy);
            MoveToEx(hdc, cx - 1, cy - r / 2, NULL); LineTo(hdc, cx - r + 2, cy);
            LineTo(hdc, cx - 1, cy + r / 2);
            break;
        }
        case VICON_UP: {
            MoveToEx(hdc, cx, cy + r - 2, NULL); LineTo(hdc, cx, cy - r + 2);
            MoveToEx(hdc, cx - r / 2, cy - 1, NULL); LineTo(hdc, cx, cy - r + 2);
            LineTo(hdc, cx + r / 2, cy - 1);
            break;
        }
        case VICON_HOME: {
            MoveToEx(hdc, cx - r, cy, NULL); LineTo(hdc, cx, cy - r + 1); LineTo(hdc, cx + r, cy);
            Rectangle(hdc, cx - r + 3, cy, cx + r - 3, cy + r - 1);
            break;
        }
        case VICON_FOLDER: {
            SelectObject(hdc, br);
            POINT pts[6] = {
                {cx - r, cy - r + 2}, {cx - 2, cy - r + 2}, {cx, cy - r + 5},
                {cx + r, cy - r + 5}, {cx + r, cy + r - 1}, {cx - r, cy + r - 1}
            };
            Polygon(hdc, pts, 6);
            break;
        }
        case VICON_ARCHIVE: {
            SelectObject(hdc, br);
            RoundRect(hdc, cx - r, cy - r + 1, cx + r, cy + r - 1, 4, 4);
            HPEN wpen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
            SelectObject(hdc, wpen);
            MoveToEx(hdc, cx - r + 2, cy, NULL); LineTo(hdc, cx + r - 2, cy);
            MoveToEx(hdc, cx, cy - r + 2, NULL); LineTo(hdc, cx, cy + r - 2);
            SelectObject(hdc, pen);
            DeleteObject(wpen);
            break;
        }
        case VICON_FILE: {
            POINT pts[5] = {
                {cx - r + 2, cy - r}, {cx + r - 5, cy - r}, {cx + r - 2, cy - r + 4},
                {cx + r - 2, cy + r}, {cx - r + 2, cy + r}
            };
            Polygon(hdc, pts, 5);
            break;
        }
        case VICON_DRIVE: {
            RoundRect(hdc, cx - r, cy - r / 2 - 1, cx + r, cy + r / 2 + 2, 3, 3);
            SelectObject(hdc, br);
            Ellipse(hdc, cx + r - 5, cy, cx + r - 2, cy + 3);
            break;
        }
        case VICON_SEARCH: {
            Ellipse(hdc, cx - r + 1, cy - r + 1, cx + r / 2, cy + r / 2);
            MoveToEx(hdc, cx + r / 3, cy + r / 3, NULL); LineTo(hdc, cx + r - 1, cy + r - 1);
            break;
        }
    }

    SelectObject(hdc, op);
    SelectObject(hdc, ob);
    DeleteObject(pen);
    DeleteObject(br);
}
