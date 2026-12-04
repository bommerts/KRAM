#ifndef KRAM_GUI_INTERNAL_H
#define KRAM_GUI_INTERNAL_H

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include "kram.h"

/* ============================================================================
 * Theme System (System / Light / Dark) - Applied to EVERY Window & Dialog
 * ============================================================================ */
typedef enum {
    GUI_THEME_SYSTEM = 0,
    GUI_THEME_LIGHT  = 1,
    GUI_THEME_DARK   = 2
} gui_theme_mode_t;

typedef struct {
    bool     is_dark;
    COLORREF bg_window;
    COLORREF bg_surface;
    COLORREF bg_elevated;
    COLORREF bg_input;
    COLORREF bg_list;
    COLORREF bg_list_alt;
    COLORREF bg_hover;
    COLORREF bg_selected;
    COLORREF border;
    COLORREF border_strong;
    COLORREF text_primary;
    COLORREF text_secondary;
    COLORREF text_muted;
    COLORREF accent;
    COLORREF accent_hover;
    COLORREF accent_text;
    COLORREF success;
    COLORREF info;
    COLORREF warning;
    COLORREF danger;
    COLORREF badge_krm;
    COLORREF badge_zip;
    COLORREF badge_rar;
    COLORREF badge_arj;

    /* Cached GDI brushes & fonts for fast zero-leak painting */
    HBRUSH br_window;
    HBRUSH br_surface;
    HBRUSH br_elevated;
    HBRUSH br_input;
    HBRUSH br_list;

    HFONT  font_ui;
    HFONT  font_ui_bold;
    HFONT  font_ui_small;
    HFONT  font_ui_title;
    HFONT  font_mono;
    int    dpi;
} gui_theme_t;

extern gui_theme_t g_theme;
extern gui_theme_mode_t g_theme_mode;
extern HINSTANCE g_hinst;
extern HICON g_hicon_big;
extern HICON g_hicon_small;
extern HICON g_hicon_about;

/* User preferences (persisted in HKCU\Software\KRAM) */
typedef enum {
    GUI_EXT_KRAM = 0, /* ".kram" (default) */
    GUI_EXT_KRM  = 1  /* ".krm" */
} gui_default_ext_t;

extern gui_default_ext_t g_default_ext;
extern bool g_auto_update;

gui_default_ext_t gui_pref_load_default_ext(void);
void gui_pref_save_default_ext(gui_default_ext_t ext);
const char    *gui_kram_ext_a(void);       /* ".kram" or ".krm" */
const wchar_t *gui_kram_ext_w(void);       /* L".kram" or L".krm" */
const char    *gui_kram_ext_bare_a(void);  /* "kram" or "krm" */

bool gui_pref_load_auto_update(void);
void gui_pref_save_auto_update(bool enabled);

/* Embedded EXE icon group indices (matches csrc/gui/kram.rc) */
enum {
    KRAM_ICO_APP     = 0,
    KRAM_ICO_KRM     = 1,
    KRAM_ICO_ADD     = 2,
    KRAM_ICO_EXTRACT = 3,
    KRAM_ICO_TEST    = 4,
    KRAM_ICO_CONVERT = 5,
    KRAM_ICO_ZIP     = 6,
    KRAM_ICO_RAR     = 7,
    KRAM_ICO_ARJ     = 8
};

/* Theme lifecycle & helpers (gui_theme.c) */
void gui_theme_init(void);
void gui_theme_shutdown(void);
gui_theme_mode_t gui_theme_load_pref(void);
void gui_theme_save_pref(gui_theme_mode_t mode);
bool gui_theme_system_is_dark(void);
void gui_theme_apply_mode(gui_theme_mode_t mode, int dpi);
void gui_theme_apply_window(HWND hwnd);
void gui_theme_apply_control(HWND hwnd);
const wchar_t *gui_theme_mode_label(gui_theme_mode_t mode);
int  gui_dpi(int px);

/* Antialiased GDI+ Vector Icon & Primitives Engine (gui_icons.c) */
void gui_icons_init(void);
void gui_icons_shutdown(void);
void gui_icons_clear_cache(void);
void gui_icons_load_app_icons(HINSTANCE hinst);
void gui_icons_free_app_icons(void);
bool gui_gdip_fill_round_rect(HDC hdc, const RECT *rc, float rad, COLORREF fill, COLORREF border);
void gui_draw_vector_icon(HDC hdc, int cx, int cy, int sz, int icon_id, COLORREF col);
void gui_draw_spinner(HDC hdc, int cx, int cy, int sz, float angle_deg, COLORREF col);
HBITMAP gui_icon_create_menu_bitmap(int icon_id, int sz, COLORREF col);
int  gui_icon_for_filename(const char *name, COLORREF *out_col);
COLORREF gui_color_for_archive(const char *name);

/* Drawing helpers (gui_theme.c) */
void gui_fill_round_rect(HDC hdc, const RECT *rc, int rad, COLORREF fill, COLORREF border);
void gui_draw_button(const DRAWITEMSTRUCT *dis, bool is_primary, bool is_hovered);
void gui_draw_danger_button(const DRAWITEMSTRUCT *dis, bool is_hovered);
void gui_draw_pill(HDC hdc, const RECT *rc, const wchar_t *text, COLORREF bg, COLORREF fg);
void gui_format_size(uint64_t bytes, wchar_t *out, size_t cap);
void gui_a2w(const char *src, wchar_t *dst, int dst_cap);
void gui_w2a(const wchar_t *src, char *dst, int dst_cap);

/* Vector icon IDs */
enum {
    VICON_ADD = 1,
    VICON_EXTRACT,
    VICON_TEST,
    VICON_VIEW,
    VICON_CONVERT,
    VICON_INFO,
    VICON_INSPECTOR,
    VICON_SHELL,
    VICON_SETTINGS,
    VICON_THEME,
    VICON_THEME_LIGHT,
    VICON_THEME_DARK,
    VICON_BACK,
    VICON_UP,
    VICON_HOME,
    VICON_REFRESH,
    VICON_FOLDER,
    VICON_FOLDER_UP,
    VICON_DESKTOP,
    VICON_DOCUMENTS,
    VICON_DOWNLOADS,
    VICON_WORKSPACE,
    VICON_FILE,
    VICON_FILE_TEXT,
    VICON_FILE_CODE,
    VICON_FILE_IMAGE,
    VICON_FILE_AUDIO,
    VICON_FILE_BIN,
    VICON_ARCHIVE,
    VICON_DRIVE,
    VICON_SEARCH,
    VICON_CHECK,
    VICON_CHECK_CIRCLE,
    VICON_ERROR_CIRCLE,
    VICON_CHEVRON_UP,
    VICON_CHEVRON_DOWN,
    VICON_KRAM_MARK
};

/* ============================================================================
 * Windows Explorer Right-Click Context Menu & .kram/.krm File Association (gui_shell.c)
 * ============================================================================ */
typedef struct {
    bool modern_menu;       /* Windows 11 top-level IExplorerCommand sparse package */
    bool classic_menu;      /* Classic HKCU cascading right-click menus */
    bool krm_assoc;         /* .kram / .krm file associations (double-click opens in KRAM) */
    bool zip_assoc;         /* .zip effective default handler is KRAM */
    bool rar_assoc;         /* .rar effective default handler is KRAM */
    bool arj_assoc;         /* .arj effective default handler is KRAM */
    bool assoc_registered;  /* KRAM ProgIDs / Default Apps capabilities registered in HKCU */
} gui_shell_status_t;

void gui_shell_get_status(gui_shell_status_t *out);
bool gui_shell_is_registered(void);
bool gui_shell_register(char *err_buf, size_t err_cap);
bool gui_shell_open_default_apps(HWND owner);
bool gui_shell_refresh_classic_menus(void);
bool gui_shell_unregister(char *err_buf, size_t err_cap);
bool gui_shell_unregister_ex(bool remove_krm_assoc, char *err_buf, size_t err_cap);

/* ============================================================================
 * GitHub Releases Auto-Updater (gui_updater.c)
 * ============================================================================ */
typedef struct {
    bool     checked;
    bool     update_available;
    bool     has_installer_asset;
    char     latest_tag[64];
    char     latest_version[64];
    char     asset_name[160];
    char     download_url[512];
    char     api_asset_url[512];
    char     release_url[512];
    uint64_t asset_size;
    char     error[256];
} gui_update_info_t;

bool gui_updater_parse_semver(const char *ver, int out[3]);
bool gui_updater_is_newer(const char *remote_ver, const char *local_ver);
bool gui_updater_check(gui_update_info_t *out);
bool gui_updater_download(const gui_update_info_t *info, wchar_t *out_installer_path, size_t out_cap,
                          char *err_buf, size_t err_cap);
bool gui_updater_launch_installer(const wchar_t *installer_path, char *err_buf, size_t err_cap);

/* ============================================================================
 * Modal Dialogs & Threaded Progress Operations (gui_dialogs.c)
 * ============================================================================ */
typedef struct {
    char           out_path[MAX_PATH * 2];
    kram_arc_fmt_t fmt;
    kram_mode_t    mode;
    char           neural_model[128];
    int            neural_fp8;
    int            neural_ctx;
    bool           confirmed;
} gui_pack_cfg_t;

typedef struct {
    char out_dir[MAX_PATH * 2];
    bool create_subfolder;
    bool open_after;
    bool confirmed;
} gui_extract_cfg_t;

typedef struct {
    char           out_path[MAX_PATH * 2];
    kram_arc_fmt_t fmt;
    kram_mode_t    mode;
    bool           confirmed;
} gui_convert_cfg_t;

typedef enum {
    OP_PACK_MULTI = 1,
    OP_UNPACK,
    OP_VERIFY,
    OP_CONVERT
} gui_op_kind_t;

typedef struct {
    gui_op_kind_t      kind;
    const char       **in_paths;
    size_t             n_in_paths;
    char               archive_path[MAX_PATH * 2];
    char               out_path[MAX_PATH * 2];
    kram_arc_fmt_t     fmt;
    kram_mode_t        mode;
    kram_neural_opts_t nopts;
    bool               open_dest_after;
    bool               ok;
    char               summary[512];
} gui_op_task_t;

bool gui_show_pack_dialog(HWND owner, const char **in_paths, size_t n_paths, gui_pack_cfg_t *cfg);
bool gui_show_extract_dialog(HWND owner, const char *archive_path, gui_extract_cfg_t *cfg);
bool gui_show_convert_dialog(HWND owner, const char *archive_path, gui_convert_cfg_t *cfg);
bool gui_run_progress_dialog(HWND owner, gui_op_task_t *task);
void gui_show_preview_dialog(HWND owner, const char *title, const uint8_t *data, size_t len);
void gui_show_info_dialog(HWND owner, const char *archive_path, const kram_arc_listing_t *lst);
void gui_show_settings_dialog(HWND owner, void (*on_theme_changed)(HWND main_hwnd));
void gui_show_about_dialog(HWND owner);
bool gui_show_update_prompt_dialog(HWND owner, const wchar_t *new_version);
int  gui_msgbox(HWND owner, const wchar_t *text, const wchar_t *title, UINT flags);

/* Folder picker helper */
bool gui_browse_folder(HWND owner, const wchar_t *title, char *out_dir, size_t out_cap);

/* Main window hooks */
void gui_main_refresh_theme(HWND hwnd);
void gui_main_notify_update_ready(HWND main_hwnd, const wchar_t *version, const wchar_t *installer_path);

#endif /* KRAM_GUI_INTERNAL_H */
