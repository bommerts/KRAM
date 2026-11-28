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
 * Theme System (System / Light / Dark) — Applied to EVERY Window & Dialog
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

/* Drawing helpers (gui_theme.c) */
void gui_fill_round_rect(HDC hdc, const RECT *rc, int rad, COLORREF fill, COLORREF border);
void gui_draw_button(const DRAWITEMSTRUCT *dis, bool is_primary, bool is_hovered);
void gui_draw_pill(HDC hdc, const RECT *rc, const wchar_t *text, COLORREF bg, COLORREF fg);
void gui_draw_vector_icon(HDC hdc, int cx, int cy, int sz, int icon_id, COLORREF col);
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
    VICON_THEME,
    VICON_BACK,
    VICON_UP,
    VICON_HOME,
    VICON_FOLDER,
    VICON_FILE,
    VICON_ARCHIVE,
    VICON_DRIVE,
    VICON_SEARCH
};

/* ============================================================================
 * Windows Explorer Right-Click Context Menu & .krm File Association (gui_shell.c)
 * ============================================================================ */
bool gui_shell_is_registered(void);
bool gui_shell_register(char *err_buf, size_t err_cap);
bool gui_shell_unregister(char *err_buf, size_t err_cap);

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

/* Folder picker helper */
bool gui_browse_folder(HWND owner, const wchar_t *title, char *out_dir, size_t out_cap);

/* Main window theme refresh hook */
void gui_main_refresh_theme(HWND hwnd);

#endif /* KRAM_GUI_INTERNAL_H */
