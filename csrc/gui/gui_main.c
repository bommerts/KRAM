#include "gui_internal.h"
#include <stdio.h>
#include <ctype.h>

/* ============================================================================
 * KRAM Pure C Modern Win32 Archive Manager (WinRAR-Inspired & Upgraded!)
 * - Seamless Disk + Inside-Archive Browsing (.krm, .zip, .rar, .arj)
 * - Custom Slim Menu Bar + Modern Action Toolbar + Nav/Live-Filter Strip
 * - 3-Pane Layout: Places/Drives Sidebar | Custom-Drawn ListView w/ Visual
 *   Compression Ratio Bars | Live Savings Inspector & Instant File Preview
 * - Full Light / Dark / System Theme Engine on EVERY Window & Control
 * - Full Windows Explorer Right-Click Context Menu Command Dispatcher
 * ============================================================================ */

enum {
    /* Control IDs */
    IDC_ADDR_EDIT    = 2001,
    IDC_FILTER_EDIT  = 2002,
    IDC_LISTVIEW     = 2003,
    IDC_PREVIEW_EDIT = 2004,
    IDC_POPOUT_BTN   = 2005,

    /* Menu / Command IDs */
    IDM_OPEN_ARCHIVE = 3001,
    IDM_ADD_ARCHIVE,
    IDM_QUICK_KRM,
    IDM_QUICK_ZIP,
    IDM_QUICK_RAR,
    IDM_QUICK_ARJ,
    IDM_EXTRACT_TO,
    IDM_EXTRACT_HERE,
    IDM_EXTRACT_SUB,
    IDM_TEST_ARCHIVE,
    IDM_QUICK_VIEW,
    IDM_CONVERT_ARC,
    IDM_ARCHIVE_INFO,
    IDM_TOGGLE_SIDEBAR,
    IDM_TOGGLE_INSPECTOR,
    IDM_THEME_SYSTEM,
    IDM_THEME_LIGHT,
    IDM_THEME_DARK,
    IDM_THEME_CYCLE,
    IDM_REFRESH,
    IDM_SETTINGS_SHELL,
    IDM_SHELL_REGISTER,
    IDM_SHELL_UNREGISTER,
    IDM_CHECK_UPDATES,
    IDM_ABOUT,
    IDM_EXIT,
    IDM_OPEN_ITEM,
    IDM_NAV_BACK,
    IDM_NAV_UP,
    IDM_NAV_HOME
};

/* ============================================================================
 * View Row Model (Unified for both Filesystem and Inside-Archive Browsing!)
 * ============================================================================ */
typedef enum {
    ROW_PARENT = 0,
    ROW_DIR,
    ROW_ARCHIVE,
    ROW_FILE
} row_kind_t;

typedef struct {
    row_kind_t kind;
    char       name[260];
    char       full_path[MAX_PATH * 2]; /* disk path OR archive-internal path */
    char       type_str[24];
    char       method[24];
    uint64_t   raw_size;
    uint64_t   packed_size;
    uint32_t   checksum;
    bool       has_checksum;
    bool       is_archive_entry;
} view_row_t;

typedef struct {
    char label[64];
    char path[MAX_PATH * 2];
    int  icon;
    bool is_header;
    bool is_vdir;
} sidebar_item_t;

typedef struct {
    int id;
    int icon;
    const wchar_t *label;
    bool right_align;
    RECT rc;
} tb_btn_t;

typedef struct {
    const wchar_t *label;
    RECT rc;
} menu_tab_t;

typedef struct {
    HWND hwnd;
    HWND h_addr, h_filter, h_list, h_header, h_preview, h_popout;
    WNDPROC orig_header_proc;
    WNDPROC orig_addr_proc;

    /* Navigation state */
    char cur_dir[MAX_PATH * 2];
    bool in_archive;
    char arc_path[MAX_PATH * 2];
    char arc_subdir[MAX_PATH * 2]; /* "" or "sub/dir/" */
    kram_arc_listing_t listing;

    /* Back history */
    char hist[32][MAX_PATH * 2];
    bool hist_is_arc[32];
    int  hist_len;

    /* Filtered & sorted rows currently displayed */
    view_row_t *rows;
    size_t n_rows, cap_rows;
    int sort_col;
    bool sort_asc;
    char filter_text[128];

    /* Sidebar items */
    sidebar_item_t sb_items[64];
    int sb_count;
    int sb_hover;

    /* Custom chrome hit-testing */
    menu_tab_t menu_tabs[5];
    int menu_hover;
    tb_btn_t tb_btns[9];
    int tb_count;
    int tb_hover;
    RECT nav_rects[4]; /* Back, Up, Home, Refresh */
    int nav_hover;
    RECT rc_addr_box;
    RECT rc_filter_box;
    RECT insp_quick_rc[4]; /* Disk mode quick-pack pills (.krm/.zip/.rar/.arj) */
    int insp_quick_hover;

    /* Layout regions */
    bool show_sidebar;
    bool show_inspector;
    RECT rc_menubar;
    RECT rc_toolbar;
    RECT rc_nav;
    RECT rc_sidebar;
    RECT rc_inspector;
    RECT rc_insp_card;
    RECT rc_status;

    /* Cached preview payload for current selection */
    char preview_name[260];
    kram_buf_t preview_data;

    /* Pending auto-update banner & prompt state */
    int     upd_state; /* 0 = none, 1 = downloading, 2 = ready, 3 = installing */
    wchar_t upd_version[64];
    wchar_t pending_upd_installer[MAX_PATH * 2];
    bool    upd_prompt_pending;
    bool    upd_prompt_shown;
    RECT    rc_upd_banner;
    RECT    rc_upd_btn_install;
    RECT    rc_upd_btn_dismiss;
    int     upd_hover; /* -1 = none, 0 = install, 1 = dismiss */
    bool    upd_check_busy;
    bool    shell_busy;
} main_state_t;

#define WM_KRAM_AUTO_UPDATE_READY  (WM_APP + 30)
#define WM_KRAM_UPDATE_FOUND       (WM_APP + 31)
#define WM_KRAM_SHOW_UPDATE_PROMPT (WM_APP + 32)
#define WM_KRAM_SHELL_DONE         (WM_APP + 33)
#define WM_KRAM_MANUAL_UPD_DONE    (WM_APP + 34)

typedef struct {
    HWND main_hwnd;
    bool is_register;
} main_shell_job_t;

typedef struct {
    bool is_register;
    bool ok;
    char err[256];
} main_shell_ev_t;

static DWORD WINAPI main_shell_worker(LPVOID arg) {
    main_shell_job_t *job = (main_shell_job_t *)arg;
    HWND main_hwnd = job->main_hwnd;
    bool is_reg = job->is_register;
    free(job);

    main_shell_ev_t *ev = (main_shell_ev_t *)calloc(1, sizeof(main_shell_ev_t));
    if (!ev) return 0;
    ev->is_register = is_reg;
    ev->ok = is_reg ? gui_shell_register(ev->err, sizeof(ev->err))
                    : gui_shell_unregister_ex(false, ev->err, sizeof(ev->err));
    if (!IsWindow(main_hwnd) || !PostMessageW(main_hwnd, WM_KRAM_SHELL_DONE, 0, (LPARAM)ev)) {
        free(ev);
    }
    return 0;
}

typedef struct {
    wchar_t version[64];
    wchar_t installer_path[MAX_PATH * 2];
} startup_upd_ready_t;

static DWORD WINAPI startup_update_worker(LPVOID arg) {
    HWND main_hwnd = (HWND)arg;
    /* Brief delay so initial window paint & folder scan stay instant */
    Sleep(1200);
    if (!IsWindow(main_hwnd) || !g_auto_update) return 0;

    gui_update_info_t info;
    if (!gui_updater_check(&info) || !info.update_available || !info.has_installer_asset) {
        return 0;
    }

    /* Immediately show the "Update available" notice on the main screen while downloading */
    startup_upd_ready_t *found = (startup_upd_ready_t *)calloc(1, sizeof(startup_upd_ready_t));
    if (found) {
        gui_a2w(info.latest_version, found->version, 64);
        if (!IsWindow(main_hwnd) || !PostMessageW(main_hwnd, WM_KRAM_UPDATE_FOUND, 1, (LPARAM)found)) {
            free(found);
            return 0;
        }
    }

    wchar_t inst_path[MAX_PATH * 2] = {0};
    char err[256] = {0};
    if (!gui_updater_download(&info, inst_path, MAX_PATH * 2, err, sizeof(err))) {
        if (IsWindow(main_hwnd)) PostMessageW(main_hwnd, WM_KRAM_UPDATE_FOUND, 0, 0);
        return 0;
    }

    startup_upd_ready_t *ev = (startup_upd_ready_t *)calloc(1, sizeof(startup_upd_ready_t));
    if (!ev) return 0;
    gui_a2w(info.latest_version, ev->version, 64);
    wcsncpy(ev->installer_path, inst_path, MAX_PATH * 2 - 1);
    if (!IsWindow(main_hwnd) || !PostMessageW(main_hwnd, WM_KRAM_AUTO_UPDATE_READY, 0, (LPARAM)ev)) {
        free(ev);
    }
    return 0;
}

typedef struct {
    bool    ready;
    UINT    icon;
    wchar_t version[64];
    wchar_t installer_path[MAX_PATH * 2];
    wchar_t msg[320];
} manual_upd_ev_t;

static void post_manual_upd_done(HWND main_hwnd, bool ready, UINT icon,
                                 const wchar_t *version, const wchar_t *inst_path,
                                 const wchar_t *msg) {
    manual_upd_ev_t *ev = (manual_upd_ev_t *)calloc(1, sizeof(manual_upd_ev_t));
    if (!ev) return;
    ev->ready = ready;
    ev->icon = icon;
    if (version) wcsncpy(ev->version, version, 63);
    if (inst_path) wcsncpy(ev->installer_path, inst_path, MAX_PATH * 2 - 1);
    if (msg) wcsncpy(ev->msg, msg, 319);
    if (!IsWindow(main_hwnd) || !PostMessageW(main_hwnd, WM_KRAM_MANUAL_UPD_DONE, 0, (LPARAM)ev)) {
        free(ev);
    }
}

static DWORD WINAPI manual_update_worker(LPVOID arg) {
    HWND main_hwnd = (HWND)arg;
    gui_update_info_t info;
    if (!gui_updater_check(&info)) {
        wchar_t we[256], msg[320];
        gui_a2w(info.error[0] ? info.error : "Could not check GitHub for updates.", we, 256);
        swprintf(msg, 320, L"Update check failed: %s", we);
        post_manual_upd_done(main_hwnd, false, MB_ICONWARNING, NULL, NULL, msg);
        return 0;
    }

    if (!info.update_available) {
        wchar_t wcur[32], wlat[64], msg[320];
        gui_a2w(KRAM_APP_VERSION, wcur, 32);
        gui_a2w(info.latest_version, wlat, 64);
        swprintf(msg, 320, L"KRAM v%s is up to date (latest GitHub release: v%s).", wcur, wlat);
        post_manual_upd_done(main_hwnd, false, MB_ICONINFORMATION, NULL, NULL, msg);
        return 0;
    }

    wchar_t wlat[64];
    gui_a2w(info.latest_version, wlat, 64);
    if (!info.has_installer_asset) {
        wchar_t msg[320];
        swprintf(msg, 320, L"KRAM v%s is available on GitHub, but no Windows installer asset was attached.", wlat);
        post_manual_upd_done(main_hwnd, false, MB_ICONWARNING, wlat, NULL, msg);
        return 0;
    }

    /* Show the existing main-window downloading banner while fetching the installer */
    startup_upd_ready_t *found = (startup_upd_ready_t *)calloc(1, sizeof(startup_upd_ready_t));
    if (found) {
        wcsncpy(found->version, wlat, 63);
        if (!IsWindow(main_hwnd) || !PostMessageW(main_hwnd, WM_KRAM_UPDATE_FOUND, 1, (LPARAM)found)) {
            free(found);
            return 0;
        }
    }

    wchar_t inst_path[MAX_PATH * 2] = {0};
    char dl_err[256] = {0};
    if (!gui_updater_download(&info, inst_path, MAX_PATH * 2, dl_err, sizeof(dl_err))) {
        if (IsWindow(main_hwnd)) PostMessageW(main_hwnd, WM_KRAM_UPDATE_FOUND, 0, 0);
        wchar_t we[256], msg[320];
        gui_a2w(dl_err[0] ? dl_err : "Download failed.", we, 256);
        swprintf(msg, 320, L"Failed downloading KRAM v%s: %s", wlat, we);
        post_manual_upd_done(main_hwnd, false, MB_ICONERROR, wlat, NULL, msg);
        return 0;
    }

    post_manual_upd_done(main_hwnd, true, MB_ICONINFORMATION, wlat, inst_path, NULL);
    return 0;
}

static main_state_t *g_main = NULL;

static bool is_supported_archive_ext(const char *path) {
    const char *e = kram_get_ext(path);
    return (_stricmp(e, "kram") == 0 || _stricmp(e, "krm") == 0 ||
            _stricmp(e, "zip") == 0  || _stricmp(e, "rar") == 0 ||
            _stricmp(e, "arj") == 0);
}

static bool str_icontains(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return true;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t k = 0;
        while (k < nl && p[k] && tolower((unsigned char)p[k]) == tolower((unsigned char)needle[k])) k++;
        if (k == nl) return true;
    }
    return false;
}

static void strip_ext_copy(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path);
    char *dot = strrchr(out, '.');
    char *sl1 = strrchr(out, '\\');
    char *sl2 = strrchr(out, '/');
    char *sl = (sl1 > sl2) ? sl1 : sl2;
    if (dot && (!sl || dot > sl)) *dot = '\0';
}

static void parent_dir_copy(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path);
    size_t l = strlen(out);
    while (l > 3 && (out[l - 1] == '\\' || out[l - 1] == '/')) out[--l] = '\0';
    char *sl = strrchr(out, '\\');
    if (sl) {
        if (sl == out + 2 && out[1] == ':') sl[1] = '\0';
        else *sl = '\0';
    }
}

/* ============================================================================
 * Row Collection, Filtering, Sorting & Preview
 * ============================================================================ */
static void rows_clear(main_state_t *st) { st->n_rows = 0; }

static void rows_push(main_state_t *st, const view_row_t *r) {
    if (st->n_rows == st->cap_rows) {
        st->cap_rows = st->cap_rows ? st->cap_rows * 2 : 128;
        st->rows = (view_row_t *)realloc(st->rows, st->cap_rows * sizeof(view_row_t));
    }
    st->rows[st->n_rows++] = *r;
}

static int g_sort_col_cmp = 0;
static bool g_sort_asc_cmp = true;

static int cmp_rows(const void *a, const void *b) {
    const view_row_t *ra = (const view_row_t *)a;
    const view_row_t *rb = (const view_row_t *)b;
    if (ra->kind == ROW_PARENT) return -1;
    if (rb->kind == ROW_PARENT) return 1;
    bool da = (ra->kind == ROW_DIR), db = (rb->kind == ROW_DIR);
    if (da != db) return da ? -1 : 1;

    int d = 0;
    switch (g_sort_col_cmp) {
        case 0: d = _stricmp(ra->name, rb->name); break;
        case 1: d = _stricmp(ra->type_str, rb->type_str); break;
        case 2: d = (ra->raw_size < rb->raw_size) ? -1 : (ra->raw_size > rb->raw_size ? 1 : 0); break;
        case 3: d = (ra->packed_size < rb->packed_size) ? -1 : (ra->packed_size > rb->packed_size ? 1 : 0); break;
        case 4: {
            double pa = ra->raw_size ? (double)ra->packed_size / (double)ra->raw_size : 1.0;
            double pb = rb->raw_size ? (double)rb->packed_size / (double)rb->raw_size : 1.0;
            d = (pa < pb) ? -1 : (pa > pb ? 1 : 0);
            break;
        }
        case 5: d = _stricmp(ra->method, rb->method); break;
        default: d = _stricmp(ra->name, rb->name); break;
    }
    if (d == 0) d = _stricmp(ra->name, rb->name);
    return g_sort_asc_cmp ? d : -d;
}

static void populate_sidebar(main_state_t *st) {
    st->sb_count = 0;
    #define SB_ADD(lbl, pth, ic, hdr, vd) do { \
        if (st->sb_count < 64) { \
            sidebar_item_t *it = &st->sb_items[st->sb_count++]; \
            snprintf(it->label, sizeof(it->label), "%s", lbl); \
            snprintf(it->path, sizeof(it->path), "%s", pth); \
            it->icon = ic; it->is_header = hdr; it->is_vdir = vd; \
        } \
    } while (0)

    if (st->in_archive) {
        SB_ADD("ARCHIVE", "", 0, true, false);
        SB_ADD("Archive Root", "", VICON_ARCHIVE, false, true);
        /* Collect unique top-level virtual folders inside archive */
        char seen[16][64];
        int nseen = 0;
        for (size_t i = 0; i < st->listing.n_entries && nseen < 12; i++) {
            const char *p = st->listing.entries[i].path;
            const char *sl = strchr(p, '/');
            if (sl && sl > p) {
                size_t dl = (size_t)(sl - p);
                if (dl >= 60) dl = 59;
                char dn[64]; memcpy(dn, p, dl); dn[dl] = 0;
                bool dup = false;
                for (int k = 0; k < nseen; k++) if (_stricmp(seen[k], dn) == 0) { dup = true; break; }
                if (!dup) {
                    strcpy(seen[nseen++], dn);
                    char vd[80]; snprintf(vd, sizeof(vd), "%s/", dn);
                    SB_ADD(dn, vd, VICON_FOLDER, false, true);
                }
            }
        }
    }

    SB_ADD("PLACES", "", 0, true, false);
    char user[MAX_PATH];
    if (GetEnvironmentVariableA("USERPROFILE", user, MAX_PATH) > 0) {
        char p[MAX_PATH * 2];
        snprintf(p, sizeof(p), "%s\\Desktop", user);   SB_ADD("Desktop", p, VICON_DESKTOP, false, false);
        snprintf(p, sizeof(p), "%s\\Documents", user); SB_ADD("Documents", p, VICON_DOCUMENTS, false, false);
        snprintf(p, sizeof(p), "%s\\Downloads", user); SB_ADD("Downloads", p, VICON_DOWNLOADS, false, false);
        SB_ADD("Home", user, VICON_HOME, false, false);
    }
    char cwd[MAX_PATH];
    if (GetCurrentDirectoryA(MAX_PATH, cwd) > 0) {
        SB_ADD("Workspace", cwd, VICON_WORKSPACE, false, false);
    }

    SB_ADD("DRIVES", "", 0, true, false);
    DWORD mask = GetLogicalDrives();
    for (int d = 0; d < 26; d++) {
        if (mask & (1u << d)) {
            char drv[8]; snprintf(drv, sizeof(drv), "%c:\\", 'A' + d);
            char lbl[32]; snprintf(lbl, sizeof(lbl), "Local Disk (%c:)", 'A' + d);
            SB_ADD(lbl, drv, VICON_DRIVE, false, false);
        }
    }
    #undef SB_ADD
}

static void refresh_listview_ui(main_state_t *st) {
    SendMessageW(st->h_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(st->h_list);

    for (size_t i = 0; i < st->n_rows; i++) {
        const view_row_t *r = &st->rows[i];
        wchar_t wbuf[300];
        gui_a2w(r->name, wbuf, 300);

        LVITEMW lvi = {0};
        lvi.mask = LVIF_TEXT | LVIF_PARAM;
        lvi.iItem = (int)i;
        lvi.pszText = wbuf;
        lvi.lParam = (LPARAM)i;
        ListView_InsertItem(st->h_list, &lvi);

        gui_a2w(r->type_str, wbuf, 300);
        ListView_SetItemText(st->h_list, (int)i, 1, wbuf);

        if (r->kind == ROW_DIR || r->kind == ROW_PARENT) {
            ListView_SetItemText(st->h_list, (int)i, 2, L"");
            ListView_SetItemText(st->h_list, (int)i, 3, L"");
            ListView_SetItemText(st->h_list, (int)i, 4, L"");
            ListView_SetItemText(st->h_list, (int)i, 5, L"");
            ListView_SetItemText(st->h_list, (int)i, 6, L"");
        } else {
            gui_format_size(r->raw_size, wbuf, 300);
            ListView_SetItemText(st->h_list, (int)i, 2, wbuf);
            if (r->is_archive_entry) {
                gui_format_size(r->packed_size, wbuf, 300);
                ListView_SetItemText(st->h_list, (int)i, 3, wbuf);
                double pct = r->raw_size ? (100.0 * (double)r->packed_size / (double)r->raw_size) : 0.0;
                swprintf(wbuf, 300, L"%.1f%%", pct);
                ListView_SetItemText(st->h_list, (int)i, 4, wbuf);
                gui_a2w(r->method, wbuf, 300);
                ListView_SetItemText(st->h_list, (int)i, 5, wbuf);
                if (r->has_checksum) {
                    swprintf(wbuf, 300, L"%08X", r->checksum);
                    ListView_SetItemText(st->h_list, (int)i, 6, wbuf);
                }
            } else {
                ListView_SetItemText(st->h_list, (int)i, 3, L"-");
                ListView_SetItemText(st->h_list, (int)i, 4, L"-");
                ListView_SetItemText(st->h_list, (int)i, 5, r->kind == ROW_ARCHIVE ? L"Archive" : L"File");
                ListView_SetItemText(st->h_list, (int)i, 6, L"-");
            }
        }
    }

    SendMessageW(st->h_list, WM_SETREDRAW, TRUE, 0);
    /* Auto-select first real file entry in archive view so Live Preview pops immediately */
    if (st->in_archive && st->n_rows > 1) {
        for (size_t i = 0; i < st->n_rows; i++) {
            if (st->rows[i].kind != ROW_PARENT && st->rows[i].kind != ROW_DIR) {
                ListView_SetItemState(st->h_list, (int)i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                break;
            }
        }
    }
    InvalidateRect(st->h_list, NULL, TRUE);
    InvalidateRect(st->hwnd, &st->rc_status, FALSE);
    InvalidateRect(st->hwnd, &st->rc_insp_card, FALSE);
}

static void update_address_bar(main_state_t *st) {
    char disp[MAX_PATH * 2 + 128];
    if (st->in_archive) {
        if (st->arc_subdir[0]) snprintf(disp, sizeof(disp), "%s  >  %s", st->arc_path, st->arc_subdir);
        else snprintf(disp, sizeof(disp), "%s", st->arc_path);
    } else {
        snprintf(disp, sizeof(disp), "%s", st->cur_dir);
    }
    wchar_t wdisp[MAX_PATH * 2 + 128];
    gui_a2w(disp, wdisp, MAX_PATH * 2 + 128);
    SetWindowTextW(st->h_addr, wdisp);

    wchar_t wtitle[320], wbase[200];
    gui_a2w(kram_get_basename(st->in_archive ? st->arc_path : st->cur_dir), wbase, 200);
    if (!wbase[0] || _wcsicmp(wbase, L"KRAM Archiver") == 0 || _wcsicmp(wbase, L"KRAM") == 0) {
        wcscpy(wtitle, L"KRAM Archiver");
    } else {
        swprintf(wtitle, 320, L"%s - KRAM Archiver", wbase);
    }
    SetWindowTextW(st->hwnd, wtitle);
}

static void reload_view(main_state_t *st) {
    rows_clear(st);

    if (st->in_archive) {
        view_row_t up = {0};
        up.kind = ROW_PARENT;
        strcpy(up.name, "..");
        strcpy(up.type_str, "Up");
        rows_push(st, &up);

        size_t plen = strlen(st->arc_subdir);
        /* Track virtual subdirectories at current arc_subdir level */
        char seen_dirs[256][128];
        int n_seen = 0;

        for (size_t i = 0; i < st->listing.n_entries; i++) {
            const kram_list_entry_t *e = &st->listing.entries[i];
            if (e->is_dir) continue;
            if (plen > 0 && _strnicmp(e->path, st->arc_subdir, plen) != 0) continue;
            const char *rem = e->path + plen;
            if (!rem[0]) continue;

            const char *sl = strchr(rem, '/');
            if (sl) {
                size_t dl = (size_t)(sl - rem);
                if (dl >= 127) dl = 126;
                char dname[128]; memcpy(dname, rem, dl); dname[dl] = 0;
                if (!str_icontains(dname, st->filter_text)) continue;
                bool dup = false;
                for (int k = 0; k < n_seen; k++) if (_stricmp(seen_dirs[k], dname) == 0) { dup = true; break; }
                if (!dup && n_seen < 256) {
                    strcpy(seen_dirs[n_seen++], dname);
                    view_row_t dr = {0};
                    dr.kind = ROW_DIR;
                    snprintf(dr.name, sizeof(dr.name), "%s", dname);
                    snprintf(dr.full_path, sizeof(dr.full_path), "%s%s/", st->arc_subdir, dname);
                    strcpy(dr.type_str, "Folder");
                    dr.is_archive_entry = true;
                    rows_push(st, &dr);
                }
            } else {
                if (!str_icontains(rem, st->filter_text)) continue;
                view_row_t fr = {0};
                fr.kind = is_supported_archive_ext(rem) ? ROW_ARCHIVE : ROW_FILE;
                snprintf(fr.name, sizeof(fr.name), "%s", rem);
                snprintf(fr.full_path, sizeof(fr.full_path), "%s", e->path);
                const char *ext = kram_get_ext(rem);
                if (ext[0]) snprintf(fr.type_str, sizeof(fr.type_str), ".%s", ext);
                else strcpy(fr.type_str, "File");
                snprintf(fr.method, sizeof(fr.method), "%s", e->method);
                fr.raw_size = e->raw_size;
                fr.packed_size = e->packed_size;
                fr.checksum = e->checksum;
                fr.has_checksum = true;
                fr.is_archive_entry = true;
                rows_push(st, &fr);
            }
        }
    } else {
        /* Filesystem view */
        if (strlen(st->cur_dir) > 3) {
            view_row_t up = {0};
            up.kind = ROW_PARENT;
            strcpy(up.name, "..");
            strcpy(up.type_str, "Up");
            rows_push(st, &up);
        }

        char pat[MAX_PATH * 2];
        size_t dl = strlen(st->cur_dir);
        if (dl > 0 && st->cur_dir[dl - 1] == '\\') snprintf(pat, sizeof(pat), "%s*", st->cur_dir);
        else snprintf(pat, sizeof(pat), "%s\\*", st->cur_dir);

        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
                if (!str_icontains(fd.cFileName, st->filter_text)) continue;

                view_row_t r = {0};
                snprintf(r.name, sizeof(r.name), "%s", fd.cFileName);
                if (dl > 0 && st->cur_dir[dl - 1] == '\\') snprintf(r.full_path, sizeof(r.full_path), "%s%s", st->cur_dir, fd.cFileName);
                else snprintf(r.full_path, sizeof(r.full_path), "%s\\%s", st->cur_dir, fd.cFileName);

                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    r.kind = ROW_DIR;
                    strcpy(r.type_str, "Folder");
                } else {
                    r.raw_size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                    const char *ext = kram_get_ext(fd.cFileName);
                    if (is_supported_archive_ext(fd.cFileName)) {
                        r.kind = ROW_ARCHIVE;
                        snprintf(r.type_str, sizeof(r.type_str), "%s",
                                 (_stricmp(ext, "kram") == 0 || _stricmp(ext, "krm") == 0) ? "KRAM" :
                                 _stricmp(ext, "zip") == 0 ? "ZIP" :
                                 _stricmp(ext, "rar") == 0 ? "RAR" : "ARJ");
                    } else {
                        r.kind = ROW_FILE;
                        if (ext[0]) snprintf(r.type_str, sizeof(r.type_str), ".%s", ext);
                        else strcpy(r.type_str, "File");
                    }
                }
                rows_push(st, &r);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }

    g_sort_col_cmp = st->sort_col;
    g_sort_asc_cmp = st->sort_asc;
    if (st->n_rows > 1) qsort(st->rows, st->n_rows, sizeof(view_row_t), cmp_rows);

    populate_sidebar(st);
    update_address_bar(st);
    refresh_listview_ui(st);
    InvalidateRect(st->hwnd, &st->rc_sidebar, FALSE);
    InvalidateRect(st->hwnd, &st->rc_nav, FALSE);
}

static void push_history(main_state_t *st) {
    if (st->hist_len >= 32) {
        memmove(st->hist, st->hist + 1, 31 * sizeof(st->hist[0]));
        memmove(st->hist_is_arc, st->hist_is_arc + 1, 31 * sizeof(bool));
        st->hist_len = 31;
    }
    snprintf(st->hist[st->hist_len], sizeof(st->hist[0]), "%s", st->in_archive ? st->arc_path : st->cur_dir);
    st->hist_is_arc[st->hist_len] = st->in_archive;
    st->hist_len++;
}

static void nav_open_dir(main_state_t *st, const char *dir, bool record_hist) {
    DWORD attr = GetFileAttributesA(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return;
    if (record_hist) push_history(st);
    st->in_archive = false;
    st->arc_path[0] = 0;
    st->arc_subdir[0] = 0;
    kram_arc_listing_free(&st->listing);
    snprintf(st->cur_dir, sizeof(st->cur_dir), "%s", dir);
    st->filter_text[0] = 0;
    SetWindowTextW(st->h_filter, L"");
    reload_view(st);
}

static void nav_open_archive(main_state_t *st, const char *arc_path, bool record_hist) {
    kram_arc_listing_t lst;
    if (!kram_arc_list(arc_path, &lst)) {
        gui_msgbox(st->hwnd, L"Could not read archive (unsupported or corrupted).", L"KRAM", MB_ICONERROR);
        return;
    }
    if (record_hist) push_history(st);
    kram_arc_listing_free(&st->listing);
    st->listing = lst;
    st->in_archive = true;
    snprintf(st->arc_path, sizeof(st->arc_path), "%s", arc_path);
    st->arc_subdir[0] = 0;
    parent_dir_copy(arc_path, st->cur_dir, sizeof(st->cur_dir));
    st->filter_text[0] = 0;
    SetWindowTextW(st->h_filter, L"");
    reload_view(st);
}

static void nav_up(main_state_t *st) {
    if (st->in_archive) {
        if (st->arc_subdir[0]) {
            /* Strip trailing slash, then strip last component */
            size_t l = strlen(st->arc_subdir);
            if (l > 0 && st->arc_subdir[l - 1] == '/') st->arc_subdir[--l] = 0;
            char *sl = strrchr(st->arc_subdir, '/');
            if (sl) sl[1] = 0;
            else st->arc_subdir[0] = 0;
            reload_view(st);
        } else {
            nav_open_dir(st, st->cur_dir, true);
        }
    } else if (strlen(st->cur_dir) > 3) {
        char par[MAX_PATH * 2];
        parent_dir_copy(st->cur_dir, par, sizeof(par));
        nav_open_dir(st, par, true);
    }
}

static void nav_back(main_state_t *st) {
    if (st->hist_len <= 0) return;
    st->hist_len--;
    if (st->hist_is_arc[st->hist_len]) nav_open_archive(st, st->hist[st->hist_len], false);
    else nav_open_dir(st, st->hist[st->hist_len], false);
}

/* ============================================================================
 * Live Inspector Quick-Preview Loader
 * ============================================================================ */
static void update_live_preview(main_state_t *st) {
    if (!st->show_inspector) return;
    int sel = ListView_GetNextItem(st->h_list, -1, LVNI_SELECTED);
    buf_free(&st->preview_data);
    st->preview_name[0] = 0;

    if (sel < 0 || (size_t)sel >= st->n_rows) {
        SetWindowTextW(st->h_preview, L"Select any file (on disk or inside an archive) for instant zero-extract preview.");
        InvalidateRect(st->hwnd, &st->rc_inspector, FALSE);
        return;
    }

    const view_row_t *r = &st->rows[sel];
    if (r->kind == ROW_DIR || r->kind == ROW_PARENT) {
        SetWindowTextW(st->h_preview, L"Folder selected.\r\nDouble-click to browse, or click Add to compress.");
        InvalidateRect(st->hwnd, &st->rc_inspector, FALSE);
        return;
    }

    snprintf(st->preview_name, sizeof(st->preview_name), "%s", r->name);
    if (r->raw_size > 16ULL * 1024ULL * 1024ULL) {
        SetWindowTextW(st->h_preview, L"File is larger than 16 MB.\r\nClick 'View' to inspect on demand.");
        InvalidateRect(st->hwnd, &st->rc_inspector, FALSE);
        return;
    }

    bool ok = false;
    if (r->is_archive_entry) {
        ok = kram_arc_extract_one(st->arc_path, r->full_path, &st->preview_data);
    } else {
        /* Read first 64 KB directly for instant disk preview */
        FILE *fp = fopen(r->full_path, "rb");
        if (fp) {
            size_t cap = (r->raw_size > 65536) ? 65536 : (size_t)r->raw_size;
            buf_init_cap(&st->preview_data, cap);
            if (cap > 0) st->preview_data.len = fread(st->preview_data.data, 1, cap, fp);
            fclose(fp);
            ok = true;
        }
    }

    if (!ok) {
        SetWindowTextW(st->h_preview, L"(Unable to preview file)");
        InvalidateRect(st->hwnd, &st->rc_inspector, FALSE);
        return;
    }

    /* Render concise UTF-8 text or hex snippet (up to 16 KB) into preview box */
    size_t n = st->preview_data.len;
    const uint8_t *d = st->preview_data.data;
    bool bin = false;
    size_t chk = (n > 2048) ? 2048 : n;
    for (size_t i = 0; i < chk; i++) {
        if (d[i] == 0) { bin = true; break; }
    }

    kram_buf_t out;
    buf_init_cap(&out, 4096);
    if (!bin) {
        size_t lim = (n > 16384) ? 16384 : n;
        for (size_t i = 0; i < lim; i++) {
            if (d[i] == '\n') {
                if (i == 0 || d[i - 1] != '\r') buf_push(&out, '\r');
                buf_push(&out, '\n');
            } else buf_push(&out, d[i]);
        }
    } else {
        size_t lim = (n > 2048) ? 2048 : n;
        char line[96];
        for (size_t off = 0; off < lim; off += 8) {
            int p = snprintf(line, sizeof(line), "%04zX: ", off);
            for (size_t k = 0; k < 8; k++) {
                if (off + k < lim) p += snprintf(line + p, sizeof(line) - p, "%02X ", d[off + k]);
                else p += snprintf(line + p, sizeof(line) - p, "   ");
            }
            line[p++] = ' ';
            for (size_t k = 0; k < 8 && off + k < lim; k++) {
                uint8_t c = d[off + k];
                line[p++] = (c >= 32 && c < 127) ? (char)c : '.';
            }
            line[p++] = '\r'; line[p++] = '\n';
            buf_append(&out, line, (size_t)p);
        }
    }
    buf_push(&out, 0);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)out.data, -1, NULL, 0);
    wchar_t *wbuf = (wchar_t *)malloc((size_t)(wlen + 2) * sizeof(wchar_t));
    if (wbuf) {
        MultiByteToWideChar(CP_UTF8, 0, (const char *)out.data, -1, wbuf, wlen + 1);
        SetWindowTextW(st->h_preview, wbuf);
        free(wbuf);
    }
    buf_free(&out);
    InvalidateRect(st->hwnd, &st->rc_inspector, FALSE);
}

/* ============================================================================
 * High-Level Actions (Add, Quick-Pack, Extract, Test, View, Convert, Info)
 * ============================================================================ */
static size_t collect_selected_disk_paths(main_state_t *st, const char **out_paths, size_t max_out) {
    if (st->in_archive) return 0;
    size_t n = 0;
    int idx = -1;
    while ((idx = ListView_GetNextItem(st->h_list, idx, LVNI_SELECTED)) != -1 && n < max_out) {
        if ((size_t)idx < st->n_rows && st->rows[idx].kind != ROW_PARENT) {
            out_paths[n++] = st->rows[idx].full_path;
        }
    }
    return n;
}

static bool get_active_archive_path(main_state_t *st, char *out, size_t cap) {
    if (st->in_archive) {
        snprintf(out, cap, "%s", st->arc_path);
        return true;
    }
    int sel = ListView_GetNextItem(st->h_list, -1, LVNI_SELECTED);
    if (sel >= 0 && (size_t)sel < st->n_rows && st->rows[sel].kind == ROW_ARCHIVE) {
        snprintf(out, cap, "%s", st->rows[sel].full_path);
        return true;
    }
    return false;
}

static void action_pack_paths(HWND owner, const char **paths, size_t n_paths, kram_arc_fmt_t default_fmt, bool quick) {
    if (n_paths == 0) return;
    gui_pack_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fmt = (default_fmt == ARC_FMT_AUTO) ? ARC_FMT_KRM : default_fmt;
    cfg.mode = quick ? ((cfg.fmt == ARC_FMT_KRM) ? MODE_MAX : MODE_BALANCED) : MODE_BALANCED;
    strcpy(cfg.neural_model, "Qwen/Qwen2.5-0.5B");
    cfg.neural_fp8 = 1;
    cfg.neural_ctx = 512;

    const char *ext = (cfg.fmt == ARC_FMT_ZIP) ? ".zip" :
                      (cfg.fmt == ARC_FMT_RAR) ? ".rar" :
                      (cfg.fmt == ARC_FMT_ARJ) ? ".arj" : gui_kram_ext_a();
    if (n_paths == 1) {
        char base[MAX_PATH * 2];
        snprintf(base, sizeof(base), "%s", paths[0]);
        size_t l = strlen(base);
        while (l > 0 && (base[l - 1] == '\\' || base[l - 1] == '/')) base[--l] = 0;
        DWORD attr = GetFileAttributesA(base);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            char stem[MAX_PATH * 2];
            strip_ext_copy(base, stem, sizeof(stem));
            snprintf(cfg.out_path, sizeof(cfg.out_path), "%s%s", stem, ext);
        } else {
            snprintf(cfg.out_path, sizeof(cfg.out_path), "%s%s", base, ext);
        }
    } else {
        char par[MAX_PATH * 2];
        parent_dir_copy(paths[0], par, sizeof(par));
        const char *pbase = kram_get_basename(par);
        if (pbase[0] && pbase[1] != ':') {
            snprintf(cfg.out_path, sizeof(cfg.out_path), "%s\\%s%s", par, pbase, ext);
        } else {
            snprintf(cfg.out_path, sizeof(cfg.out_path), "%s\\archive%s", par, ext);
        }
    }

    if (!quick && !gui_show_pack_dialog(owner, paths, n_paths, &cfg)) return;

    gui_op_task_t task;
    memset(&task, 0, sizeof(task));
    task.kind = OP_PACK_MULTI;
    task.in_paths = paths;
    task.n_in_paths = n_paths;
    snprintf(task.out_path, sizeof(task.out_path), "%s", cfg.out_path);
    task.fmt = cfg.fmt;
    task.mode = cfg.mode;
    task.nopts.model_spec = cfg.neural_model;
    task.nopts.use_fp8 = cfg.neural_fp8;
    task.nopts.chunk_len = cfg.neural_ctx;
    task.nopts.top_k = 512;
    gui_run_progress_dialog(owner, &task);
}

static void action_extract_archive_to(HWND owner, const char *arc_path, int mode_kind /* 0=dialog, 1=here, 2=subfolder */,
                                      const char *dest_dir_override) {
    char par[MAX_PATH * 2];
    if (dest_dir_override && dest_dir_override[0]) {
        snprintf(par, sizeof(par), "%s", dest_dir_override);
        size_t l = strlen(par);
        while (l > 3 && (par[l - 1] == '\\' || par[l - 1] == '/')) par[--l] = '\0';
    } else {
        parent_dir_copy(arc_path, par, sizeof(par));
    }

    gui_extract_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.out_dir, sizeof(cfg.out_dir), "%s", par);
    cfg.create_subfolder = (mode_kind != 1);
    cfg.open_after = (mode_kind == 0);

    if (mode_kind == 0 && !gui_show_extract_dialog(owner, arc_path, &cfg)) return;

    gui_op_task_t task;
    memset(&task, 0, sizeof(task));
    task.kind = OP_UNPACK;
    snprintf(task.archive_path, sizeof(task.archive_path), "%s", arc_path);
    if (cfg.create_subfolder) {
        char base_stem[260];
        strip_ext_copy(kram_get_basename(arc_path), base_stem, sizeof(base_stem));
        size_t dl = strlen(cfg.out_dir);
        if (dl > 0 && (cfg.out_dir[dl - 1] == '\\' || cfg.out_dir[dl - 1] == '/')) {
            snprintf(task.out_path, sizeof(task.out_path), "%s%s", cfg.out_dir, base_stem);
        } else {
            snprintf(task.out_path, sizeof(task.out_path), "%s\\%s", cfg.out_dir, base_stem);
        }
    } else {
        snprintf(task.out_path, sizeof(task.out_path), "%s", cfg.out_dir);
    }
    task.open_dest_after = cfg.open_after;
    gui_run_progress_dialog(owner, &task);
}

static void action_extract_archive(HWND owner, const char *arc_path, int mode_kind /* 0=dialog, 1=here, 2=subfolder */) {
    action_extract_archive_to(owner, arc_path, mode_kind, NULL);
}

static void action_verify_archive(HWND owner, const char *arc_path) {
    gui_op_task_t task;
    memset(&task, 0, sizeof(task));
    task.kind = OP_VERIFY;
    snprintf(task.archive_path, sizeof(task.archive_path), "%s", arc_path);
    gui_run_progress_dialog(owner, &task);
}

static void action_convert_archive(HWND owner, const char *arc_path, bool quick_krm) {
    char stem[MAX_PATH * 2];
    strip_ext_copy(arc_path, stem, sizeof(stem));
    gui_convert_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fmt = ARC_FMT_KRM;
    cfg.mode = MODE_MAX;
    const char *kext = gui_kram_ext_a();
    snprintf(cfg.out_path, sizeof(cfg.out_path), "%s%s", stem, kext);
    if (_stricmp(cfg.out_path, arc_path) == 0) {
        snprintf(cfg.out_path, sizeof(cfg.out_path), "%s_converted%s", stem, kext);
    }
    if (!quick_krm && !gui_show_convert_dialog(owner, arc_path, &cfg)) return;

    gui_op_task_t task;
    memset(&task, 0, sizeof(task));
    task.kind = OP_CONVERT;
    snprintf(task.archive_path, sizeof(task.archive_path), "%s", arc_path);
    snprintf(task.out_path, sizeof(task.out_path), "%s", cfg.out_path);
    task.fmt = cfg.fmt;
    task.mode = cfg.mode;
    task.nopts.model_spec = "Qwen/Qwen2.5-0.5B";
    task.nopts.use_fp8 = 1;
    task.nopts.chunk_len = 512;
    task.nopts.top_k = 512;
    gui_run_progress_dialog(owner, &task);
}

static void action_quick_view_selected(main_state_t *st) {
    int sel = ListView_GetNextItem(st->h_list, -1, LVNI_SELECTED);
    if (sel < 0 || (size_t)sel >= st->n_rows) return;
    const view_row_t *r = &st->rows[sel];
    if (r->kind == ROW_DIR || r->kind == ROW_PARENT) return;

    kram_buf_t data;
    buf_init(&data);
    bool ok = r->is_archive_entry ?
              kram_arc_extract_one(st->arc_path, r->full_path, &data) :
              kram_read_file(r->full_path, &data);
    if (!ok) {
        gui_msgbox(st->hwnd, L"Unable to open file for preview.", L"KRAM", MB_ICONWARNING);
        return;
    }
    gui_show_preview_dialog(st->hwnd, r->name, data.data, data.len);
    buf_free(&data);
}

/* ============================================================================
 * Subclassed ListView Header (Full Dark/Light Custom Painting!)
 * ============================================================================ */
static LRESULT CALLBACK header_sub_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    main_state_t *st = g_main;
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT && st) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
        HGDIOBJ ob = SelectObject(mem, bmp);

        FillRect(mem, &rc, g_theme.br_elevated);
        HPEN pen = CreatePen(PS_SOLID, 1, g_theme.border);
        HGDIOBJ op = SelectObject(mem, pen);
        MoveToEx(mem, 0, rc.bottom - 1, NULL);
        LineTo(mem, rc.right, rc.bottom - 1);

        SetBkMode(mem, TRANSPARENT);
        HGDIOBJ of = SelectObject(mem, g_theme.font_ui_bold);
        int cnt = Header_GetItemCount(hwnd);
        for (int i = 0; i < cnt; i++) {
            RECT ir;
            Header_GetItemRect(hwnd, i, &ir);
            wchar_t txt[64] = {0};
            HDITEMW hdi = {0};
            hdi.mask = HDI_TEXT;
            hdi.pszText = txt;
            hdi.cchTextMax = 64;
            Header_GetItem(hwnd, i, &hdi);

            bool is_sorted = (i == st->sort_col);
            SetTextColor(mem, is_sorted ? g_theme.accent : g_theme.text_secondary);
            bool right_align = (i == 2 || i == 3);
            int pad_r = is_sorted ? gui_dpi(20) : gui_dpi(6);
            RECT tr = { ir.left + gui_dpi(8), ir.top, ir.right - pad_r, ir.bottom };
            UINT fmt = right_align ? (DT_RIGHT | DT_VCENTER | DT_SINGLELINE) : (DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawTextW(mem, txt, -1, &tr, fmt | DT_END_ELLIPSIS);
            if (is_sorted) {
                int chev_x = ir.right - gui_dpi(12);
                int chev_y = (ir.top + ir.bottom) / 2;
                gui_draw_vector_icon(mem, chev_x, chev_y, gui_dpi(12),
                                     st->sort_asc ? VICON_CHEVRON_UP : VICON_CHEVRON_DOWN, g_theme.accent);
            }

            MoveToEx(mem, ir.right - 1, ir.top + gui_dpi(5), NULL);
            LineTo(mem, ir.right - 1, ir.bottom - gui_dpi(5));
        }

        SelectObject(mem, of);
        SelectObject(mem, op);
        DeleteObject(pen);
        BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return CallWindowProcW(st->orig_header_proc, hwnd, msg, wp, lp);
}

static LRESULT CALLBACK addr_sub_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    main_state_t *st = g_main;
    if (msg == WM_KEYDOWN && wp == VK_RETURN && st) {
        wchar_t wt[MAX_PATH * 2];
        GetWindowTextW(hwnd, wt, MAX_PATH * 2);
        char path[MAX_PATH * 2];
        gui_w2a(wt, path, sizeof(path));
        /* Strip virtual " > " suffix if present */
        char *gt = strstr(path, "  >  ");
        if (gt) *gt = 0;
        DWORD attr = GetFileAttributesA(path);
        if (attr != INVALID_FILE_ATTRIBUTES) {
            if (attr & FILE_ATTRIBUTE_DIRECTORY) nav_open_dir(st, path, true);
            else if (is_supported_archive_ext(path)) nav_open_archive(st, path, true);
        }
        return 0;
    }
    return CallWindowProcW(st->orig_addr_proc, hwnd, msg, wp, lp);
}

/* ============================================================================
 * Main Window Theme Refresh & Layout Engine
 * ============================================================================ */
void gui_main_refresh_theme(HWND hwnd) {
    main_state_t *st = g_main;
    if (!st) return;
    gui_theme_apply_window(hwnd);
    gui_theme_apply_control(st->h_list);
    gui_theme_apply_control(st->h_addr);
    gui_theme_apply_control(st->h_filter);
    gui_theme_apply_control(st->h_preview);

    ListView_SetBkColor(st->h_list, g_theme.bg_list);
    ListView_SetTextBkColor(st->h_list, g_theme.bg_list);
    ListView_SetTextColor(st->h_list, g_theme.text_primary);
    SendMessageW(st->h_list, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
    SendMessageW(st->h_addr, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
    SendMessageW(st->h_filter, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
    SendMessageW(st->h_preview, WM_SETFONT, (WPARAM)g_theme.font_mono, TRUE);

    RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE | RDW_FRAME);
}

static void layout_main(main_state_t *st, int cw, int ch) {
    int h_menu = gui_dpi(28);
    int h_tb   = gui_dpi(58);
    int h_nav  = gui_dpi(38);
    int h_stat = gui_dpi(26);

    SetRect(&st->rc_menubar, 0, 0, cw, h_menu);
    SetRect(&st->rc_toolbar, 0, h_menu, cw, h_menu + h_tb);
    SetRect(&st->rc_nav,     0, h_menu + h_tb, cw, h_menu + h_tb + h_nav);
    SetRect(&st->rc_status,  0, ch - h_stat, cw, ch);

    /* Menu bar tabs */
    int mx = gui_dpi(10);
    for (int i = 0; i < 5; i++) {
        int tw = gui_dpi((i == 1) ? 74 : 52);
        SetRect(&st->menu_tabs[i].rc, mx, gui_dpi(3), mx + tw, h_menu - gui_dpi(3));
        mx += tw + gui_dpi(2);
    }

    /* Toolbar buttons */
    int lx = gui_dpi(10);
    int rx = cw - gui_dpi(10);
    for (int i = 0; i < st->tb_count; i++) {
        int bw = gui_dpi(st->tb_btns[i].right_align ? 86 : 66);
        if (!st->tb_btns[i].right_align) {
            SetRect(&st->tb_btns[i].rc, lx, st->rc_toolbar.top + gui_dpi(5), lx + bw, st->rc_toolbar.bottom - gui_dpi(5));
            lx += bw + gui_dpi(4);
        }
    }
    for (int i = st->tb_count - 1; i >= 0; i--) {
        if (st->tb_btns[i].right_align) {
            int bw = gui_dpi(94);
            SetRect(&st->tb_btns[i].rc, rx - bw, st->rc_toolbar.top + gui_dpi(5), rx, st->rc_toolbar.bottom - gui_dpi(5));
            rx -= bw + gui_dpi(6);
        }
    }

    /* Nav strip: Back, Up, Home, Refresh, Address edit, Filter search box */
    int ny = st->rc_nav.top + gui_dpi(5);
    int nh = h_nav - gui_dpi(10);
    int nx = gui_dpi(10);
    for (int i = 0; i < 4; i++) {
        SetRect(&st->nav_rects[i], nx, ny, nx + gui_dpi(30), ny + nh);
        nx += gui_dpi(34);
    }
    nx += gui_dpi(6);
    int filt_w = gui_dpi(220);
    int addr_w = cw - nx - filt_w - gui_dpi(22);
    if (addr_w < gui_dpi(120)) addr_w = gui_dpi(120);
    SetRect(&st->rc_addr_box, nx, ny, nx + addr_w, ny + nh);
    int edit_h = gui_dpi(16);
    int edit_y = ny + (nh - edit_h) / 2;
    MoveWindow(st->h_addr, nx + gui_dpi(28), edit_y, addr_w - gui_dpi(34), edit_h, TRUE);

    int fx = nx + addr_w + gui_dpi(10);
    SetRect(&st->rc_filter_box, fx, ny, fx + filt_w, ny + nh);
    MoveWindow(st->h_filter, fx + gui_dpi(26), edit_y, filt_w - gui_dpi(32), edit_h, TRUE);

    /* Optional Update Available Banner Strip */
    int h_upd = (st->upd_state > 0) ? gui_dpi(36) : 0;
    if (h_upd > 0) {
        SetRect(&st->rc_upd_banner, 0, st->rc_nav.bottom, cw, st->rc_nav.bottom + h_upd);
        if (st->upd_state == 2) {
            int bh = gui_dpi(24);
            int by = st->rc_upd_banner.top + (h_upd - bh) / 2;
            int dw = gui_dpi(72);
            int iw = gui_dpi(104);
            int rx_b = cw - gui_dpi(12);
            SetRect(&st->rc_upd_btn_dismiss, rx_b - dw, by, rx_b, by + bh);
            SetRect(&st->rc_upd_btn_install, rx_b - dw - gui_dpi(8) - iw, by, rx_b - dw - gui_dpi(8), by + bh);
        } else {
            SetRectEmpty(&st->rc_upd_btn_install);
            SetRectEmpty(&st->rc_upd_btn_dismiss);
        }
    } else {
        SetRectEmpty(&st->rc_upd_banner);
        SetRectEmpty(&st->rc_upd_btn_install);
        SetRectEmpty(&st->rc_upd_btn_dismiss);
    }

    /* 3-Pane Body */
    int body_top = st->rc_nav.bottom + h_upd;
    int body_bot = st->rc_status.top;
    int body_h = body_bot - body_top;
    if (body_h < 10) body_h = 10;

    int sb_w = st->show_sidebar ? gui_dpi(196) : 0;
    int in_w = (st->show_inspector && cw >= gui_dpi(760)) ? gui_dpi(316) : 0;

    SetRect(&st->rc_sidebar, 0, body_top, sb_w, body_bot);
    SetRect(&st->rc_inspector, cw - in_w, body_top, cw, body_bot);

    int list_x = sb_w;
    int list_w = cw - sb_w - in_w;
    MoveWindow(st->h_list, list_x, body_top, list_w, body_h, TRUE);

    /* Auto-fit Name column so all 7 columns stay cleanly visible without horizontal scroll */
    int fixed_w = gui_dpi(58 + 72 + 72 + 100 + 82 + 74 + 18);
    int name_w = list_w - fixed_w;
    if (name_w < gui_dpi(160)) name_w = gui_dpi(160);
    ListView_SetColumnWidth(st->h_list, 0, name_w);

    if (in_w > 0) {
        int card_h = (body_h * 50) / 100;
        if (card_h < gui_dpi(180)) card_h = gui_dpi(180);
        if (card_h > gui_dpi(290)) card_h = gui_dpi(290);
        SetRect(&st->rc_insp_card, st->rc_inspector.left, body_top, cw, body_top + card_h);

        int pv_hdr = gui_dpi(32);
        int pad = gui_dpi(10);
        MoveWindow(st->h_popout, cw - pad - gui_dpi(68), body_top + card_h + gui_dpi(4), gui_dpi(68), gui_dpi(22), TRUE);
        MoveWindow(st->h_preview, st->rc_inspector.left + pad, body_top + card_h + pv_hdr,
                   in_w - pad * 2, body_bot - (body_top + card_h + pv_hdr) - pad, TRUE);
        ShowWindow(st->h_preview, SW_SHOW);
        ShowWindow(st->h_popout, SW_SHOW);
    } else {
        SetRectEmpty(&st->rc_insp_card);
        ShowWindow(st->h_preview, SW_HIDE);
        ShowWindow(st->h_popout, SW_HIDE);
    }
}

/* ============================================================================
 * Custom Painting (Menu Bar, Toolbar, Nav, Sidebar, Inspector, Status Bar)
 * ============================================================================ */
static void paint_main_chrome(main_state_t *st, HDC hdc, int cw, int ch) {
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ ob = SelectObject(mem, bmp);

    RECT full = { 0, 0, cw, ch };
    FillRect(mem, &full, g_theme.br_window);
    SetBkMode(mem, TRANSPARENT);
    HPEN p_brd = CreatePen(PS_SOLID, 1, g_theme.border);
    HGDIOBJ op = SelectObject(mem, p_brd);

    /* 1. Custom Slim Menu Bar */
    FillRect(mem, &st->rc_menubar, g_theme.br_surface);
    HGDIOBJ of = SelectObject(mem, g_theme.font_ui);
    for (int i = 0; i < 5; i++) {
        if (i == st->menu_hover) {
            gui_fill_round_rect(mem, &st->menu_tabs[i].rc, gui_dpi(4), g_theme.bg_hover, CLR_NONE);
        }
        SetTextColor(mem, g_theme.text_primary);
        RECT tr = st->menu_tabs[i].rc;
        DrawTextW(mem, st->menu_tabs[i].label, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    /* Right-side brand badge with mini KRAM emblem */
    SelectObject(mem, g_theme.font_ui_small);
    SetTextColor(mem, g_theme.text_muted);
    wchar_t wver_b[32], brand_txt[128];
    gui_a2w(KRAM_APP_VERSION, wver_b, 32);
    swprintf(brand_txt, 128, L"KRAM v%s  \u2022  .kram / .krm / .zip / .rar / .arj", wver_b);
    SIZE bsz = {0};
    GetTextExtentPoint32W(mem, brand_txt, (int)wcslen(brand_txt), &bsz);
    RECT br = { cw - gui_dpi(340), 0, cw - gui_dpi(12), st->rc_menubar.bottom };
    DrawTextW(mem, brand_txt, -1, &br, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    gui_draw_vector_icon(mem, cw - gui_dpi(12) - bsz.cx - gui_dpi(13), st->rc_menubar.bottom / 2,
                         gui_dpi(16), VICON_KRAM_MARK, g_theme.accent);
    MoveToEx(mem, 0, st->rc_menubar.bottom - 1, NULL); LineTo(mem, cw, st->rc_menubar.bottom - 1);

    /* 2. Action Toolbar */
    FillRect(mem, &st->rc_toolbar, g_theme.br_surface);
    for (int i = 0; i < st->tb_count; i++) {
        const tb_btn_t *b = &st->tb_btns[i];
        bool hov = (i == st->tb_hover);
        bool active_toggle = (b->id == IDM_TOGGLE_INSPECTOR && st->show_inspector);
        if (hov || active_toggle) {
            gui_fill_round_rect(mem, &b->rc, gui_dpi(7),
                                hov ? g_theme.bg_hover : g_theme.bg_elevated,
                                active_toggle ? g_theme.accent : g_theme.border);
        }
        int draw_icon = b->icon;
        COLORREF ic_col = g_theme.text_primary;
        if (b->id == IDM_ADD_ARCHIVE)           ic_col = g_theme.accent;
        else if (b->id == IDM_EXTRACT_TO)       ic_col = g_theme.success;
        else if (b->id == IDM_TEST_ARCHIVE)     ic_col = g_theme.info;
        else if (b->id == IDM_QUICK_VIEW)       ic_col = g_theme.is_dark ? RGB(203, 213, 225) : RGB(51, 65, 85);
        else if (b->id == IDM_CONVERT_ARC)      ic_col = g_theme.badge_krm;
        else if (b->id == IDM_ARCHIVE_INFO)     ic_col = g_theme.is_dark ? RGB(148, 163, 184) : RGB(71, 85, 105);
        else if (b->id == IDM_TOGGLE_INSPECTOR) ic_col = st->show_inspector ? g_theme.accent : g_theme.text_secondary;
        else if (b->id == IDM_SETTINGS_SHELL)   ic_col = g_theme.accent;
        else if (b->id == IDM_THEME_CYCLE) {
            if (g_theme_mode == GUI_THEME_LIGHT) {
                draw_icon = VICON_THEME_LIGHT;
                ic_col = g_theme.warning;
            } else if (g_theme_mode == GUI_THEME_DARK) {
                draw_icon = VICON_THEME_DARK;
                ic_col = g_theme.badge_krm;
            } else {
                draw_icon = VICON_THEME;
                ic_col = g_theme.accent;
            }
        }

        int cx = (b->rc.left + b->rc.right) / 2;
        int cy = b->rc.top + gui_dpi(18);
        gui_draw_vector_icon(mem, cx, cy, gui_dpi(21), draw_icon, ic_col);

        SelectObject(mem, g_theme.font_ui_small);
        SetTextColor(mem, hov ? g_theme.text_primary : g_theme.text_secondary);
        RECT lr = { b->rc.left, b->rc.top + gui_dpi(32), b->rc.right, b->rc.bottom - gui_dpi(2) };
        if (b->id == IDM_THEME_CYCLE) {
            wchar_t tlbl[32];
            swprintf(tlbl, 32, L"Theme: %s", gui_theme_mode_label(g_theme_mode));
            DrawTextW(mem, tlbl, -1, &lr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            DrawTextW(mem, b->label, -1, &lr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
    MoveToEx(mem, 0, st->rc_toolbar.bottom - 1, NULL); LineTo(mem, cw, st->rc_toolbar.bottom - 1);

    /* 3. Navigation Strip + Styled Search Filter Box */
    FillRect(mem, &st->rc_nav, g_theme.br_window);
    const int nav_ic[4] = { VICON_BACK, VICON_UP, VICON_HOME, VICON_REFRESH };
    for (int i = 0; i < 4; i++) {
        gui_fill_round_rect(mem, &st->nav_rects[i], gui_dpi(6),
                            (i == st->nav_hover) ? g_theme.bg_hover : g_theme.bg_elevated,
                            g_theme.border);
        int cx = (st->nav_rects[i].left + st->nav_rects[i].right) / 2;
        int cy = (st->nav_rects[i].top + st->nav_rects[i].bottom) / 2;
        gui_draw_vector_icon(mem, cx, cy, gui_dpi(15), nav_ic[i], g_theme.text_primary);
    }
    /* Rounded address bar container + live location icon (Archive or Folder) */
    gui_fill_round_rect(mem, &st->rc_addr_box, gui_dpi(6), g_theme.bg_input, g_theme.border);
    gui_draw_vector_icon(mem, st->rc_addr_box.left + gui_dpi(14),
                         (st->rc_addr_box.top + st->rc_addr_box.bottom) / 2,
                         gui_dpi(15),
                         st->in_archive ? VICON_ARCHIVE : VICON_FOLDER,
                         st->in_archive ? gui_color_for_archive(st->arc_path) : g_theme.warning);
    /* Rounded filter container + crisp magnifying glass icon */
    gui_fill_round_rect(mem, &st->rc_filter_box, gui_dpi(6), g_theme.bg_input, g_theme.border);
    gui_draw_vector_icon(mem, st->rc_filter_box.left + gui_dpi(13),
                         (st->rc_filter_box.top + st->rc_filter_box.bottom) / 2,
                         gui_dpi(14), VICON_SEARCH, g_theme.text_muted);
    MoveToEx(mem, 0, st->rc_nav.bottom - 1, NULL); LineTo(mem, cw, st->rc_nav.bottom - 1);

    /* 3b. Update Available Notification Banner (when a newer release is detected) */
    if (st->upd_state > 0 && !IsRectEmpty(&st->rc_upd_banner)) {
        HBRUSH br_ub = CreateSolidBrush(g_theme.bg_selected);
        FillRect(mem, &st->rc_upd_banner, br_ub);
        DeleteObject(br_ub);

        /* Left accent stripe */
        HBRUSH br_ac = CreateSolidBrush(g_theme.accent);
        RECT stripe = { 0, st->rc_upd_banner.top, gui_dpi(4), st->rc_upd_banner.bottom };
        FillRect(mem, &stripe, br_ac);
        DeleteObject(br_ac);

        int ucy = (st->rc_upd_banner.top + st->rc_upd_banner.bottom) / 2;
        gui_draw_vector_icon(mem, gui_dpi(20), ucy, gui_dpi(16),
                             (st->upd_state == 2) ? VICON_CHECK_CIRCLE : VICON_INFO,
                             (st->upd_state == 2) ? g_theme.success : g_theme.accent);

        RECT upill = { gui_dpi(34), ucy - gui_dpi(10), gui_dpi(156), ucy + gui_dpi(10) };
        gui_draw_pill(mem, &upill, L"UPDATE AVAILABLE", g_theme.accent, RGB(255, 255, 255));

        wchar_t umsg[256], wcur[32];
        gui_a2w(KRAM_APP_VERSION, wcur, 32);
        const wchar_t *uv = st->upd_version[0] ? st->upd_version : L"new";
        if (st->upd_state == 1) {
            swprintf(umsg, 256, L"KRAM v%s is available  -  Downloading update...", uv);
        } else if (st->upd_state == 2) {
            swprintf(umsg, 256, L"KRAM v%s is ready to install  (currently v%s)", uv, wcur);
        } else {
            swprintf(umsg, 256, L"Installing KRAM v%s...  KRAM will restart automatically.", uv);
        }

        int text_right = (st->upd_state == 2) ? (st->rc_upd_btn_install.left - gui_dpi(12)) : (cw - gui_dpi(16));
        RECT utr = { gui_dpi(166), st->rc_upd_banner.top, text_right, st->rc_upd_banner.bottom };
        SelectObject(mem, g_theme.font_ui_bold);
        SetTextColor(mem, g_theme.text_primary);
        DrawTextW(mem, umsg, -1, &utr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        if (st->upd_state == 2) {
            /* Primary "Install Now" button */
            gui_fill_round_rect(mem, &st->rc_upd_btn_install, gui_dpi(5),
                                (st->upd_hover == 0) ? g_theme.accent_hover : g_theme.accent, CLR_NONE);
            SelectObject(mem, g_theme.font_ui_bold);
            SetTextColor(mem, g_theme.accent_text);
            DrawTextW(mem, L"Install Now", -1, &st->rc_upd_btn_install, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

            /* Secondary "Dismiss" button */
            gui_fill_round_rect(mem, &st->rc_upd_btn_dismiss, gui_dpi(5),
                                (st->upd_hover == 1) ? g_theme.bg_hover : g_theme.bg_elevated,
                                g_theme.border_strong);
            SelectObject(mem, g_theme.font_ui_small);
            SetTextColor(mem, g_theme.text_primary);
            DrawTextW(mem, L"Dismiss", -1, &st->rc_upd_btn_dismiss, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        MoveToEx(mem, 0, st->rc_upd_banner.bottom - 1, NULL); LineTo(mem, cw, st->rc_upd_banner.bottom - 1);
    }

    /* 4. Left Sidebar */
    if (st->show_sidebar) {
        FillRect(mem, &st->rc_sidebar, g_theme.br_surface);
        int y = st->rc_sidebar.top + gui_dpi(8);
        int item_h = gui_dpi(28);
        for (int i = 0; i < st->sb_count && y + item_h < st->rc_sidebar.bottom; i++) {
            const sidebar_item_t *it = &st->sb_items[i];
            if (it->is_header) {
                if (i > 0) y += gui_dpi(8);
                SelectObject(mem, g_theme.font_ui_small);
                SetTextColor(mem, g_theme.text_muted);
                RECT hr = { gui_dpi(14), y, st->rc_sidebar.right - gui_dpi(10), y + gui_dpi(18) };
                wchar_t wl[64]; gui_a2w(it->label, wl, 64);
                DrawTextW(mem, wl, -1, &hr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                y += gui_dpi(20);
            } else {
                RECT ir = { gui_dpi(8), y, st->rc_sidebar.right - gui_dpi(8), y + item_h };
                bool active = (!it->is_vdir && !st->in_archive && _stricmp(it->path, st->cur_dir) == 0) ||
                              (it->is_vdir && st->in_archive && _stricmp(it->path, st->arc_subdir) == 0);
                if (active || i == st->sb_hover) {
                    gui_fill_round_rect(mem, &ir, gui_dpi(6),
                                        active ? g_theme.bg_selected : g_theme.bg_hover, CLR_NONE);
                }
                COLORREF ic = g_theme.warning;
                if (it->icon == VICON_ARCHIVE)        ic = gui_color_for_archive(st->arc_path);
                else if (it->icon == VICON_DRIVE)     ic = g_theme.info;
                else if (it->icon == VICON_DESKTOP)   ic = g_theme.info;
                else if (it->icon == VICON_DOCUMENTS) ic = g_theme.accent;
                else if (it->icon == VICON_DOWNLOADS) ic = g_theme.success;
                else if (it->icon == VICON_HOME)      ic = g_theme.badge_krm;
                else if (it->icon == VICON_WORKSPACE) ic = g_theme.badge_rar;
                gui_draw_vector_icon(mem, ir.left + gui_dpi(15), (ir.top + ir.bottom) / 2, gui_dpi(16), it->icon, ic);
                SelectObject(mem, active ? g_theme.font_ui_bold : g_theme.font_ui);
                SetTextColor(mem, active ? g_theme.accent : g_theme.text_primary);
                RECT tr = { ir.left + gui_dpi(30), ir.top, ir.right - gui_dpi(6), ir.bottom };
                wchar_t wl[64]; gui_a2w(it->label, wl, 64);
                DrawTextW(mem, wl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                y += item_h + gui_dpi(2);
            }
        }
        MoveToEx(mem, st->rc_sidebar.right - 1, st->rc_sidebar.top, NULL);
        LineTo(mem, st->rc_sidebar.right - 1, st->rc_sidebar.bottom);
    }

    /* 5. Right Live Inspector & Preview Header */
    if (!IsRectEmpty(&st->rc_inspector)) {
        FillRect(mem, &st->rc_inspector, g_theme.br_surface);
        MoveToEx(mem, st->rc_inspector.left, st->rc_inspector.top, NULL);
        LineTo(mem, st->rc_inspector.left, st->rc_inspector.bottom);

        int pad = gui_dpi(12);
        int x0 = st->rc_inspector.left + pad;
        int x1 = st->rc_inspector.right - pad;
        int y = st->rc_insp_card.top + pad;

        if (st->in_archive) {
            const kram_arc_listing_t *l = &st->listing;
            wchar_t wfmt[32], wraw[32], warc[32];
            gui_a2w(l->format_detail, wfmt, 32);
            gui_format_size(l->total_raw_bytes, wraw, 32);
            gui_format_size(l->archive_bytes, warc, 32);
            double ratio = l->total_raw_bytes ? (100.0 * (double)l->archive_bytes / (double)l->total_raw_bytes) : 0.0;
            double saved = 100.0 - ratio;

            SelectObject(mem, g_theme.font_ui_small);
            SetTextColor(mem, g_theme.text_muted);
            RECT h1 = { x0, y, x0 + gui_dpi(150), y + gui_dpi(18) };
            DrawTextW(mem, L"ARCHIVE INSPECTOR", -1, &h1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            COLORREF bc = (l->fmt == ARC_FMT_KRM) ? g_theme.badge_krm :
                          (l->fmt == ARC_FMT_ZIP) ? g_theme.badge_zip :
                          (l->fmt == ARC_FMT_RAR) ? g_theme.badge_rar : g_theme.badge_arj;
            RECT pill = { x1 - gui_dpi(84), y - gui_dpi(1), x1, y + gui_dpi(19) };
            gui_draw_pill(mem, &pill, wfmt, bc, RGB(255, 255, 255));
            y += gui_dpi(26);

            /* Big bold savings headline */
            wchar_t big[64];
            swprintf(big, 64, L"%.1f%% Smaller", saved > 0 ? saved : 0.0);
            SelectObject(mem, g_theme.font_ui_title);
            SetTextColor(mem, saved >= 60.0 ? g_theme.success : (saved >= 30.0 ? g_theme.info : g_theme.warning));
            RECT br2 = { x0, y, x1, y + gui_dpi(26) };
            DrawTextW(mem, big, -1, &br2, DT_LEFT | DT_SINGLELINE);
            y += gui_dpi(28);

            /* Stacked savings bar */
            RECT bar = { x0, y, x1, y + gui_dpi(14) };
            gui_fill_round_rect(mem, &bar, gui_dpi(5), g_theme.bg_elevated, g_theme.border);
            int bw = bar.right - bar.left - 2;
            int fw = (int)(bw * (ratio > 100.0 ? 1.0 : ratio / 100.0));
            if (fw < gui_dpi(6)) fw = gui_dpi(6);
            RECT bf = { bar.left + 1, bar.top + 1, bar.left + 1 + fw, bar.bottom - 1 };
            gui_fill_round_rect(mem, &bf, gui_dpi(4), bc, CLR_NONE);
            y += gui_dpi(22);

            SelectObject(mem, g_theme.font_ui_small);
            SetTextColor(mem, g_theme.text_secondary);
            wchar_t meta[160];
            swprintf(meta, 160, L"%s  ->  %s  (%zu files)", wraw, warc, l->n_entries);
            RECT mr = { x0, y, x1, y + gui_dpi(18) };
            DrawTextW(mem, meta, -1, &mr, DT_LEFT | DT_SINGLELINE);
            y += gui_dpi(22);

            if (l->n_buckets > 0) {
                SelectObject(mem, g_theme.font_ui_bold);
                SetTextColor(mem, g_theme.text_primary);
                RECT bh = { x0, y, x1, y + gui_dpi(18) };
                DrawTextW(mem, L"KRAM Semantic Buckets", -1, &bh, DT_LEFT | DT_SINGLELINE);
                y += gui_dpi(20);
                SelectObject(mem, g_theme.font_ui_small);
                size_t nb = (l->n_buckets > 5) ? 5 : l->n_buckets;
                for (size_t i = 0; i < nb && y + gui_dpi(18) < st->rc_insp_card.bottom - gui_dpi(4); i++) {
                    const kram_list_bucket_t *b = &l->buckets[i];
                    wchar_t wsc[24], wcd[16], bl[96];
                    gui_a2w(b->sclass, wsc, 24);
                    gui_a2w(b->codec, wcd, 16);
                    double p = b->raw_size ? (100.0 * (double)b->comp_size / (double)b->raw_size) : 0.0;
                    swprintf(bl, 96, L"%s (%s) - %.1f%%", wsc, wcd, p);
                    SetTextColor(mem, g_theme.text_secondary);
                    RECT lr = { x0, y, x1, y + gui_dpi(16) };
                    DrawTextW(mem, bl, -1, &lr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
                    y += gui_dpi(18);
                }
            }
        } else {
            /* Disk Mode Inspector: Selection summary + Instant Quick-Compress buttons! */
            SelectObject(mem, g_theme.font_ui_small);
            SetTextColor(mem, g_theme.text_muted);
            RECT h1 = { x0, y, x1, y + gui_dpi(18) };
            DrawTextW(mem, L"QUICK COMPRESS & INSPECTOR", -1, &h1, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
            y += gui_dpi(24);

            int sel_cnt = ListView_GetSelectedCount(st->h_list);
            uint64_t sel_bytes = 0;
            int idx = -1;
            while ((idx = ListView_GetNextItem(st->h_list, idx, LVNI_SELECTED)) != -1) {
                if ((size_t)idx < st->n_rows) sel_bytes += st->rows[idx].raw_size;
            }
            wchar_t wsz[32], wsum[128];
            gui_format_size(sel_bytes, wsz, 32);
            if (sel_cnt > 0) swprintf(wsum, 128, L"%d item(s) selected (%s)", sel_cnt, wsz);
            else swprintf(wsum, 128, L"Current folder (%zu items)", st->n_rows);

            SelectObject(mem, g_theme.font_ui_bold);
            SetTextColor(mem, g_theme.text_primary);
            RECT sr = { x0, y, x1, y + gui_dpi(22) };
            DrawTextW(mem, wsum, -1, &sr, DT_LEFT | DT_SINGLELINE);
            y += gui_dpi(28);

            SelectObject(mem, g_theme.font_ui_small);
            SetTextColor(mem, g_theme.text_secondary);
            RECT h2 = { x0, y, x1, y + gui_dpi(18) };
            DrawTextW(mem, L"One-click compress selection to:", -1, &h2, DT_LEFT | DT_SINGLELINE);
            y += gui_dpi(22);

            wchar_t kram_qlbl[32];
            swprintf(kram_qlbl, 32, L"KRAM (%s)", gui_kram_ext_w());
            const wchar_t *qlbl[4] = { kram_qlbl, L"ZIP (.zip)", L"RAR5 (.rar)", L"ARJ (.arj)" };
            COLORREF qcol[4] = { g_theme.badge_krm, g_theme.badge_zip, g_theme.badge_rar, g_theme.badge_arj };
            int bw = (x1 - x0 - gui_dpi(8)) / 2;
            int bh = gui_dpi(32);
            for (int k = 0; k < 4; k++) {
                int rx = x0 + (k % 2) * (bw + gui_dpi(8));
                int ry = y + (k / 2) * (bh + gui_dpi(8));
                bool qhov = (k == st->insp_quick_hover);
                SetRect(&st->insp_quick_rc[k], rx, ry, rx + bw, ry + bh);
                gui_fill_round_rect(mem, &st->insp_quick_rc[k], gui_dpi(6),
                                    qhov ? qcol[k] : g_theme.bg_elevated,
                                    qcol[k]);
                gui_draw_vector_icon(mem, rx + gui_dpi(16), ry + bh / 2, gui_dpi(15),
                                     VICON_ARCHIVE, qhov ? RGB(255, 255, 255) : qcol[k]);
                SelectObject(mem, g_theme.font_ui_bold);
                SetTextColor(mem, qhov ? RGB(255, 255, 255) : g_theme.text_primary);
                RECT qtr = { rx + gui_dpi(28), ry, rx + bw - gui_dpi(6), ry + bh };
                DrawTextW(mem, qlbl[k], -1, &qtr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
        }

        /* Divider + Quick Preview header */
        MoveToEx(mem, st->rc_inspector.left, st->rc_insp_card.bottom, NULL);
        LineTo(mem, st->rc_inspector.right, st->rc_insp_card.bottom);
        SelectObject(mem, g_theme.font_ui_small);
        SetTextColor(mem, g_theme.text_muted);
        wchar_t pv_hdr[300], wpn[200];
        if (st->preview_name[0]) {
            gui_a2w(st->preview_name, wpn, 200);
            swprintf(pv_hdr, 300, L"PREVIEW: %s", wpn);
        } else {
            wcscpy(pv_hdr, L"QUICK PREVIEW");
        }
        RECT pr = { x0, st->rc_insp_card.bottom + gui_dpi(6), x1 - gui_dpi(74), st->rc_insp_card.bottom + gui_dpi(26) };
        DrawTextW(mem, pv_hdr, -1, &pr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    /* 6. Bottom Status Bar */
    FillRect(mem, &st->rc_status, g_theme.br_surface);
    MoveToEx(mem, 0, st->rc_status.top, NULL); LineTo(mem, cw, st->rc_status.top);
    SelectObject(mem, g_theme.font_ui_small);
    SetTextColor(mem, g_theme.text_secondary);
    wchar_t sleft[256], sright[160];
    int scnt = ListView_GetSelectedCount(st->h_list);
    if (st->upd_check_busy && st->upd_state == 0) {
        wcscpy(sleft, L"  Checking for updates on GitHub...");
    } else if (st->in_archive) {
        wchar_t wfmt[32], wr[32], wa[32];
        gui_a2w(st->listing.format_detail, wfmt, 32);
        gui_format_size(st->listing.total_raw_bytes, wr, 32);
        gui_format_size(st->listing.archive_bytes, wa, 32);
        swprintf(sleft, 256, L"  %s  |  %zu visible  |  %d selected  |  Archive: %s -> %s",
                 wfmt, st->n_rows, scnt, wr, wa);
    } else {
        swprintf(sleft, 256, L"  %zu items  |  %d selected  |  Drag & drop files to pack, or double-click any .kram / .krm / .zip / .rar / .arj",
                 st->n_rows, scnt);
    }
    gui_shell_status_t sh;
    gui_shell_get_status(&sh);
    const wchar_t *menu_st = st->shell_busy ? L"Updating..." :
                             (sh.modern_menu && sh.classic_menu) ? L"Active" :
                             sh.modern_menu ? L"Win11 Only" :
                             sh.classic_menu ? L"Classic Only" : L"Not Installed";
    swprintf(sright, 160, L"Explorer Menu: %s   |   Theme: %s (%s)  ",
             menu_st,
             gui_theme_mode_label(g_theme_mode), g_theme.is_dark ? L"Dark" : L"Light");

    RECT slr = { 0, st->rc_status.top, cw - gui_dpi(360), st->rc_status.bottom };
    RECT srr = { cw - gui_dpi(360), st->rc_status.top, cw, st->rc_status.bottom };
    DrawTextW(mem, sleft, -1, &slr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    DrawTextW(mem, sright, -1, &srr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(mem, of);
    SelectObject(mem, op);
    DeleteObject(p_brd);

    BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, ob);
    DeleteObject(bmp);
    DeleteDC(mem);
}

/* ============================================================================
 * Custom-Drawn ListView Rows (Icons + Inline Visual Compression Ratio Bars!)
 * ============================================================================ */
static LRESULT handle_lv_customdraw(main_state_t *st, NMLVCUSTOMDRAW *cd) {
    switch (cd->nmcd.dwDrawStage) {
        case CDDS_PREPAINT:
            return CDRF_NOTIFYITEMDRAW;
        case CDDS_ITEMPREPAINT:
            return CDRF_NOTIFYSUBITEMDRAW;
        case CDDS_ITEMPREPAINT | CDDS_SUBITEM: {
            size_t idx = (size_t)cd->nmcd.dwItemSpec;
            if (idx >= st->n_rows) return CDRF_DODEFAULT;
            const view_row_t *r = &st->rows[idx];
            bool sel = (ListView_GetItemState(st->h_list, (int)idx, LVIS_SELECTED) & LVIS_SELECTED) != 0;

            COLORREF bg = sel ? g_theme.bg_selected : ((idx & 1) ? g_theme.bg_list_alt : g_theme.bg_list);
            COLORREF fg = (r->kind == ROW_ARCHIVE) ? g_theme.accent : g_theme.text_primary;
            if (cd->iSubItem >= 1 && cd->iSubItem != 4) fg = sel ? g_theme.text_primary : g_theme.text_secondary;

            cd->clrTextBk = bg;
            cd->clrText = fg;

            /* Custom paint Column 0 (crisp vector icon + left selection indicator + text) */
            if (cd->iSubItem == 0) {
                HDC hdc = cd->nmcd.hdc;
                RECT rc;
                ListView_GetSubItemRect(st->h_list, (int)idx, 0, LVIR_BOUNDS, &rc);
                HBRUSH br = CreateSolidBrush(bg);
                FillRect(hdc, &rc, br);
                DeleteObject(br);

                if (sel) {
                    RECT bar = { rc.left, rc.top + 1, rc.left + gui_dpi(3), rc.bottom - 1 };
                    HBRUSH ab = CreateSolidBrush(g_theme.accent);
                    FillRect(hdc, &bar, ab);
                    DeleteObject(ab);
                }

                int ic;
                COLORREF icol;
                if (r->kind == ROW_PARENT) {
                    ic = VICON_FOLDER_UP;
                    icol = g_theme.warning;
                } else if (r->kind == ROW_DIR) {
                    ic = VICON_FOLDER;
                    icol = g_theme.warning;
                } else if (r->kind == ROW_ARCHIVE) {
                    ic = VICON_ARCHIVE;
                    icol = gui_color_for_archive(r->name);
                } else {
                    ic = gui_icon_for_filename(r->name, &icol);
                }
                gui_draw_vector_icon(hdc, rc.left + gui_dpi(17), (rc.top + rc.bottom) / 2, gui_dpi(16), ic, icol);

                wchar_t wname[260];
                gui_a2w(r->name, wname, 260);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, fg);
                HGDIOBJ of = SelectObject(hdc, (r->kind == ROW_ARCHIVE || r->kind == ROW_DIR) ? g_theme.font_ui_bold : g_theme.font_ui);
                RECT tr = { rc.left + gui_dpi(34), rc.top, rc.right - gui_dpi(6), rc.bottom };
                DrawTextW(hdc, wname, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                SelectObject(hdc, of);
                return CDRF_SKIPDEFAULT;
            }

            /* Custom paint Column 4 (Inline Color-Coded Visual Ratio Bar!) */
            if (cd->iSubItem == 4 && r->is_archive_entry && r->kind != ROW_DIR && r->kind != ROW_PARENT) {
                HDC hdc = cd->nmcd.hdc;
                RECT rc;
                ListView_GetSubItemRect(st->h_list, (int)idx, 4, LVIR_BOUNDS, &rc);
                HBRUSH br = CreateSolidBrush(bg);
                FillRect(hdc, &rc, br);
                DeleteObject(br);

                double ratio = r->raw_size ? (100.0 * (double)r->packed_size / (double)r->raw_size) : 0.0;
                double saved = 100.0 - ratio;
                COLORREF bcol = (saved >= 60.0) ? g_theme.success : (saved >= 30.0 ? g_theme.info : g_theme.warning);

                int bar_w = gui_dpi(48);
                int by = (rc.top + rc.bottom - gui_dpi(8)) / 2;
                RECT track = { rc.left + gui_dpi(6), by, rc.left + gui_dpi(6) + bar_w, by + gui_dpi(8) };
                gui_fill_round_rect(hdc, &track, gui_dpi(3), g_theme.bg_elevated, g_theme.border);
                int fw = (int)((bar_w - 2) * (ratio > 100.0 ? 1.0 : (ratio < 0.0 ? 0.0 : ratio / 100.0)));
                if (fw < 3 && r->packed_size > 0) fw = 3;
                if (fw > 0) {
                    RECT fill = { track.left + 1, track.top + 1, track.left + 1 + fw, track.bottom - 1 };
                    gui_fill_round_rect(hdc, &fill, gui_dpi(2), bcol, CLR_NONE);
                }

                wchar_t pct[32];
                swprintf(pct, 32, L"%.1f%%", ratio);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, bcol);
                HGDIOBJ of = SelectObject(hdc, g_theme.font_ui_small);
                RECT tr = { track.right + gui_dpi(6), rc.top, rc.right - gui_dpi(4), rc.bottom };
                DrawTextW(hdc, pct, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                SelectObject(hdc, of);
                return CDRF_SKIPDEFAULT;
            }
            return CDRF_NEWFONT;
        }
    }
    return CDRF_DODEFAULT;
}

/* ============================================================================
 * Dropdown Menus & In-App Right-Click Context Menu (with Crisp ARGB Icons!)
 * ============================================================================ */
typedef struct {
    HBITMAP bmps[24];
    int count;
} menu_icon_pool_t;

static void menu_add_item(HMENU m, menu_icon_pool_t *pool, UINT flags, UINT id,
                          const wchar_t *text, int icon_id, COLORREF col) {
    AppendMenuW(m, flags, id, text);
    if (icon_id > 0 && !(flags & MF_CHECKED) && pool && pool->count < 24) {
        int msz = GetSystemMetrics(SM_CXSMICON);
        if (msz < 16) msz = gui_dpi(16);
        HBITMAP hb = gui_icon_create_menu_bitmap(icon_id, msz, col);
        if (hb) {
            MENUITEMINFOW mii;
            memset(&mii, 0, sizeof(mii));
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_BITMAP;
            mii.hbmpItem = hb;
            SetMenuItemInfoW(m, id, FALSE, &mii);
            pool->bmps[pool->count++] = hb;
        }
    }
}

static void menu_pool_free(menu_icon_pool_t *pool) {
    for (int i = 0; i < pool->count; i++) {
        if (pool->bmps[i]) DeleteObject(pool->bmps[i]);
    }
    pool->count = 0;
}

static void show_menubar_popup(main_state_t *st, int tab_idx) {
    HMENU m = CreatePopupMenu();
    menu_icon_pool_t pool = {0};
    if (tab_idx == 0) { /* File */
        menu_add_item(m, &pool, MF_STRING, IDM_OPEN_ARCHIVE, L"Open Archive...\tCtrl+O",       VICON_FOLDER,  g_theme.warning);
        menu_add_item(m, &pool, MF_STRING, IDM_ADD_ARCHIVE,  L"New / Add to Archive...\tCtrl+N", VICON_ADD,    g_theme.accent);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_TO,   L"Extract Archive To...\tCtrl+E", VICON_EXTRACT, g_theme.success);
        menu_add_item(m, &pool, MF_STRING, IDM_CONVERT_ARC,  L"Convert / Shrink Archive...",   VICON_CONVERT, g_theme.badge_krm);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        AppendMenuW(m, MF_STRING, IDM_EXIT, L"Exit\tAlt+F4");
    } else if (tab_idx == 1) { /* Commands */
        wchar_t qk_lbl[64];
        swprintf(qk_lbl, 64, L"Quick Compress to %s (Max)", gui_kram_ext_w());
        menu_add_item(m, &pool, MF_STRING, IDM_ADD_ARCHIVE,  L"Add to Archive...",               VICON_ADD,     g_theme.accent);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_KRM,    qk_lbl,                             VICON_ARCHIVE, g_theme.badge_krm);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_ZIP,    L"Quick Compress to .zip",          VICON_ARCHIVE, g_theme.badge_zip);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_RAR,    L"Quick Compress to .rar (RAR5)",   VICON_ARCHIVE, g_theme.badge_rar);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_ARJ,    L"Quick Compress to .arj",          VICON_ARCHIVE, g_theme.badge_arj);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_HERE, L"Extract Here",                    VICON_EXTRACT, g_theme.success);
        menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_SUB,  L"Extract to Subfolder\\",          VICON_EXTRACT, g_theme.success);
        menu_add_item(m, &pool, MF_STRING, IDM_TEST_ARCHIVE, L"Test Integrity (BLAKE3/CRC32)\tCtrl+T", VICON_TEST, g_theme.info);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_VIEW,   L"Quick View File\tF3",             VICON_VIEW,    g_theme.text_primary);
        menu_add_item(m, &pool, MF_STRING, IDM_ARCHIVE_INFO, L"Archive Info & Buckets",          VICON_INFO,    g_theme.info);
    } else if (tab_idx == 2) { /* View */
        AppendMenuW(m, MF_STRING | (st->show_sidebar ? MF_CHECKED : 0),   IDM_TOGGLE_SIDEBAR,   L"Show Places Sidebar");
        AppendMenuW(m, MF_STRING | (st->show_inspector ? MF_CHECKED : 0), IDM_TOGGLE_INSPECTOR, L"Show Inspector & Preview\tCtrl+I");
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        menu_add_item(m, &pool, MF_STRING | (g_theme_mode == GUI_THEME_SYSTEM ? MF_CHECKED : 0), IDM_THEME_SYSTEM, L"Theme: System (Auto)", VICON_THEME,       g_theme.accent);
        menu_add_item(m, &pool, MF_STRING | (g_theme_mode == GUI_THEME_LIGHT  ? MF_CHECKED : 0), IDM_THEME_LIGHT,  L"Theme: Light",         VICON_THEME_LIGHT, g_theme.warning);
        menu_add_item(m, &pool, MF_STRING | (g_theme_mode == GUI_THEME_DARK   ? MF_CHECKED : 0), IDM_THEME_DARK,   L"Theme: Dark",          VICON_THEME_DARK,  g_theme.badge_krm);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        menu_add_item(m, &pool, MF_STRING, IDM_REFRESH, L"Refresh\tF5", VICON_REFRESH, g_theme.text_primary);
    } else if (tab_idx == 3) { /* Tools */
        menu_add_item(m, &pool, MF_STRING, IDM_SETTINGS_SHELL,   L"Settings...\tCtrl+,", VICON_SETTINGS, g_theme.accent);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        menu_add_item(m, &pool, MF_STRING, IDM_SHELL_REGISTER,   L"Install Windows Explorer Context Menus", VICON_CHECK_CIRCLE, g_theme.success);
        menu_add_item(m, &pool, MF_STRING, IDM_SHELL_UNREGISTER, L"Remove Windows Explorer Context Menus",  VICON_ERROR_CIRCLE, g_theme.danger);
    } else { /* Help */
        bool upd_busy = st->upd_check_busy || st->upd_state == 1 || st->upd_state == 3;
        const wchar_t *upd_lbl =
            (st->upd_state == 3) ? L"Installing Update..." :
            (st->upd_state == 1) ? L"Downloading Update..." :
            st->upd_check_busy   ? L"Checking for Updates..." :
                                   L"Check for Updates...";
        menu_add_item(m, &pool, MF_STRING | (upd_busy ? MF_GRAYED : 0), IDM_CHECK_UPDATES,
                      upd_lbl, VICON_REFRESH, upd_busy ? g_theme.text_muted : g_theme.accent);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        menu_add_item(m, &pool, MF_STRING, IDM_ABOUT, L"About KRAM...", VICON_KRAM_MARK, g_theme.accent);
    }

    POINT pt = { st->menu_tabs[tab_idx].rc.left, st->menu_tabs[tab_idx].rc.bottom };
    ClientToScreen(st->hwnd, &pt);
    TrackPopupMenuEx(m, TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, st->hwnd, NULL);
    DestroyMenu(m);
    menu_pool_free(&pool);
}

static void show_list_context_menu(main_state_t *st, POINT screen_pt) {
    HMENU m = CreatePopupMenu();
    menu_icon_pool_t pool = {0};
    char arc_path[MAX_PATH * 2];
    bool has_arc = get_active_archive_path(st, arc_path, sizeof(arc_path));
    int sel = ListView_GetNextItem(st->h_list, -1, LVNI_SELECTED);

    if (st->in_archive) {
        if (sel >= 0 && (size_t)sel < st->n_rows && st->rows[sel].kind != ROW_DIR && st->rows[sel].kind != ROW_PARENT) {
            menu_add_item(m, &pool, MF_STRING, IDM_QUICK_VIEW, L"Quick View File", VICON_VIEW, g_theme.text_primary);
            AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        }
        menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_TO,   L"Extract Archive To...",         VICON_EXTRACT, g_theme.success);
        menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_HERE, L"Extract Here",                  VICON_EXTRACT, g_theme.success);
        menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_SUB,  L"Extract to Subfolder\\",        VICON_EXTRACT, g_theme.success);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        menu_add_item(m, &pool, MF_STRING, IDM_TEST_ARCHIVE, L"Test Integrity (BLAKE3/CRC32)", VICON_TEST,    g_theme.info);
        menu_add_item(m, &pool, MF_STRING, IDM_CONVERT_ARC,  L"Convert / Shrink Archive...",   VICON_CONVERT, g_theme.badge_krm);
        menu_add_item(m, &pool, MF_STRING, IDM_ARCHIVE_INFO, L"Archive Info & Buckets",        VICON_INFO,    g_theme.info);
    } else {
        if (sel >= 0) {
            menu_add_item(m, &pool, MF_STRING, IDM_OPEN_ITEM, L"Open", VICON_FOLDER, g_theme.warning);
            if ((size_t)sel < st->n_rows && st->rows[sel].kind != ROW_DIR && st->rows[sel].kind != ROW_PARENT) {
                menu_add_item(m, &pool, MF_STRING, IDM_QUICK_VIEW, L"Quick View", VICON_VIEW, g_theme.text_primary);
            }
            AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        }
        if (has_arc) {
            wchar_t conv_lbl[64];
            swprintf(conv_lbl, 64, L"Convert / Shrink to %s...", gui_kram_ext_w());
            menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_TO,   L"Extract files...",          VICON_EXTRACT, g_theme.success);
            menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_HERE, L"Extract Here",              VICON_EXTRACT, g_theme.success);
            menu_add_item(m, &pool, MF_STRING, IDM_EXTRACT_SUB,  L"Extract to Subfolder\\",    VICON_EXTRACT, g_theme.success);
            menu_add_item(m, &pool, MF_STRING, IDM_TEST_ARCHIVE, L"Test Archive Integrity",    VICON_TEST,    g_theme.info);
            menu_add_item(m, &pool, MF_STRING, IDM_CONVERT_ARC,  conv_lbl,                     VICON_CONVERT, g_theme.badge_krm);
            AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        }
        wchar_t pack_lbl[64];
        swprintf(pack_lbl, 64, L"Compress to %s (KRAM Max)", gui_kram_ext_w());
        menu_add_item(m, &pool, MF_STRING, IDM_ADD_ARCHIVE, L"Add to Archive...",              VICON_ADD,     g_theme.accent);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_KRM,   pack_lbl,                          VICON_ARCHIVE, g_theme.badge_krm);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_ZIP,   L"Compress to .zip",               VICON_ARCHIVE, g_theme.badge_zip);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_RAR,   L"Compress to .rar (RAR5)",        VICON_ARCHIVE, g_theme.badge_rar);
        menu_add_item(m, &pool, MF_STRING, IDM_QUICK_ARJ,   L"Compress to .arj",               VICON_ARCHIVE, g_theme.badge_arj);
    }

    TrackPopupMenuEx(m, TPM_LEFTALIGN | TPM_TOPALIGN, screen_pt.x, screen_pt.y, st->hwnd, NULL);
    DestroyMenu(m);
    menu_pool_free(&pool);
}

/* ============================================================================
 * Main Window Procedure
 * ============================================================================ */
static void activate_selected_row(main_state_t *st) {
    int sel = ListView_GetNextItem(st->h_list, -1, LVNI_SELECTED);
    if (sel < 0 || (size_t)sel >= st->n_rows) return;
    const view_row_t *r = &st->rows[sel];
    if (r->kind == ROW_PARENT) {
        nav_up(st);
    } else if (r->kind == ROW_DIR) {
        if (st->in_archive) {
            snprintf(st->arc_subdir, sizeof(st->arc_subdir), "%s", r->full_path);
            reload_view(st);
        } else {
            nav_open_dir(st, r->full_path, true);
        }
    } else if (r->kind == ROW_ARCHIVE && !st->in_archive) {
        nav_open_archive(st, r->full_path, true);
    } else if (st->in_archive) {
        action_quick_view_selected(st);
    } else {
        ShellExecuteA(st->hwnd, "open", r->full_path, NULL, NULL, SW_SHOWNORMAL);
    }
}

static void handle_command(main_state_t *st, int id) {
    switch (id) {
        case IDM_OPEN_ARCHIVE: {
            wchar_t fbuf[MAX_PATH * 2] = {0};
            OPENFILENAMEW ofn = {0};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = st->hwnd;
            ofn.lpstrFilter = L"All Supported Archives (*.kram;*.krm;*.zip;*.rar;*.arj)\0*.kram;*.krm;*.zip;*.rar;*.arj\0KRAM (*.kram;*.krm)\0*.kram;*.krm\0ZIP (*.zip)\0*.zip\0RAR (*.rar)\0*.rar\0ARJ (*.arj)\0*.arj\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = fbuf;
            ofn.nMaxFile = MAX_PATH * 2;
            ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&ofn)) {
                char p[MAX_PATH * 2]; gui_w2a(fbuf, p, sizeof(p));
                nav_open_archive(st, p, true);
            }
            break;
        }
        case IDM_ADD_ARCHIVE:
        case IDM_QUICK_KRM:
        case IDM_QUICK_ZIP:
        case IDM_QUICK_RAR:
        case IDM_QUICK_ARJ: {
            const char *paths[256];
            size_t n = collect_selected_disk_paths(st, paths, 256);
            if (n == 0) {
                if (st->in_archive) {
                    gui_msgbox(st->hwnd, L"Navigate to a disk folder (or drop files here) to create a new archive.", L"KRAM", MB_ICONINFORMATION);
                    break;
                }
                paths[0] = st->cur_dir;
                n = 1;
            }
            kram_arc_fmt_t dfmt = (id == IDM_QUICK_ZIP) ? ARC_FMT_ZIP :
                                  (id == IDM_QUICK_RAR) ? ARC_FMT_RAR :
                                  (id == IDM_QUICK_ARJ) ? ARC_FMT_ARJ : ARC_FMT_KRM;
            action_pack_paths(st->hwnd, paths, n, dfmt, id != IDM_ADD_ARCHIVE);
            reload_view(st);
            break;
        }
        case IDM_EXTRACT_TO:
        case IDM_EXTRACT_HERE:
        case IDM_EXTRACT_SUB: {
            char arc[MAX_PATH * 2];
            if (!get_active_archive_path(st, arc, sizeof(arc))) {
                gui_msgbox(st->hwnd, L"Open or select a .kram, .krm, .zip, .rar, or .arj archive first.", L"KRAM", MB_ICONINFORMATION);
                break;
            }
            int mk = (id == IDM_EXTRACT_HERE) ? 1 : (id == IDM_EXTRACT_SUB ? 2 : 0);
            action_extract_archive(st->hwnd, arc, mk);
            if (!st->in_archive) reload_view(st);
            break;
        }
        case IDM_TEST_ARCHIVE: {
            char arc[MAX_PATH * 2];
            if (!get_active_archive_path(st, arc, sizeof(arc))) {
                gui_msgbox(st->hwnd, L"Open or select an archive to verify.", L"KRAM", MB_ICONINFORMATION);
                break;
            }
            action_verify_archive(st->hwnd, arc);
            break;
        }
        case IDM_QUICK_VIEW:
            action_quick_view_selected(st);
            break;
        case IDM_CONVERT_ARC: {
            char arc[MAX_PATH * 2];
            if (!get_active_archive_path(st, arc, sizeof(arc))) {
                gui_msgbox(st->hwnd, L"Open or select an archive to convert.", L"KRAM", MB_ICONINFORMATION);
                break;
            }
            action_convert_archive(st->hwnd, arc, false);
            if (!st->in_archive) reload_view(st);
            break;
        }
        case IDM_ARCHIVE_INFO: {
            char arc[MAX_PATH * 2];
            if (!get_active_archive_path(st, arc, sizeof(arc))) {
                gui_msgbox(st->hwnd, L"Open or select an archive to inspect.", L"KRAM", MB_ICONINFORMATION);
                break;
            }
            if (st->in_archive && _stricmp(arc, st->arc_path) == 0) {
                gui_show_info_dialog(st->hwnd, arc, &st->listing);
            } else {
                kram_arc_listing_t tmp;
                if (kram_arc_list(arc, &tmp)) {
                    gui_show_info_dialog(st->hwnd, arc, &tmp);
                    kram_arc_listing_free(&tmp);
                }
            }
            break;
        }
        case IDM_TOGGLE_SIDEBAR:
            st->show_sidebar = !st->show_sidebar;
            { RECT rc; GetClientRect(st->hwnd, &rc); layout_main(st, rc.right, rc.bottom); InvalidateRect(st->hwnd, NULL, TRUE); }
            break;
        case IDM_TOGGLE_INSPECTOR:
            st->show_inspector = !st->show_inspector;
            { RECT rc; GetClientRect(st->hwnd, &rc); layout_main(st, rc.right, rc.bottom); update_live_preview(st); InvalidateRect(st->hwnd, NULL, TRUE); }
            break;
        case IDM_THEME_SYSTEM:
        case IDM_THEME_LIGHT:
        case IDM_THEME_DARK:
        case IDM_THEME_CYCLE: {
            gui_theme_mode_t nm = g_theme_mode;
            if (id == IDM_THEME_SYSTEM) nm = GUI_THEME_SYSTEM;
            else if (id == IDM_THEME_LIGHT) nm = GUI_THEME_LIGHT;
            else if (id == IDM_THEME_DARK) nm = GUI_THEME_DARK;
            else nm = (gui_theme_mode_t)((g_theme_mode + 1) % 3);
            gui_theme_save_pref(nm);
            gui_theme_apply_mode(nm, g_theme.dpi);
            gui_main_refresh_theme(st->hwnd);
            break;
        }
        case IDM_REFRESH:
            if (st->in_archive) nav_open_archive(st, st->arc_path, false);
            else reload_view(st);
            break;
        case IDM_SETTINGS_SHELL:
            gui_show_settings_dialog(st->hwnd, gui_main_refresh_theme);
            InvalidateRect(st->hwnd, NULL, TRUE);
            break;
        case IDM_SHELL_REGISTER:
        case IDM_SHELL_UNREGISTER: {
            if (!st->shell_busy) {
                main_shell_job_t *job = (main_shell_job_t *)calloc(1, sizeof(main_shell_job_t));
                if (job) {
                    job->main_hwnd = st->hwnd;
                    job->is_register = (id == IDM_SHELL_REGISTER);
                    st->shell_busy = true;
                    InvalidateRect(st->hwnd, &st->rc_status, FALSE);
                    HANDLE ht = CreateThread(NULL, 0, main_shell_worker, job, 0, NULL);
                    if (ht) CloseHandle(ht);
                    else { free(job); st->shell_busy = false; InvalidateRect(st->hwnd, &st->rc_status, FALSE); }
                }
            }
            break;
        }
        case IDM_CHECK_UPDATES:
            if (st->upd_state == 2 && st->pending_upd_installer[0]) {
                st->upd_prompt_pending = true;
                st->upd_prompt_shown = false;
                PostMessageW(st->hwnd, WM_KRAM_SHOW_UPDATE_PROMPT, 0, 0);
            } else if (!st->upd_check_busy && st->upd_state == 0) {
                st->upd_check_busy = true;
                InvalidateRect(st->hwnd, &st->rc_status, FALSE);
                HANDLE ht = CreateThread(NULL, 0, manual_update_worker, (LPVOID)st->hwnd, 0, NULL);
                if (ht) CloseHandle(ht);
                else { st->upd_check_busy = false; InvalidateRect(st->hwnd, &st->rc_status, FALSE); }
            }
            break;
        case IDM_ABOUT:
            gui_show_about_dialog(st->hwnd);
            break;
        case IDM_EXIT:
            PostMessageW(st->hwnd, WM_CLOSE, 0, 0);
            break;
        case IDM_OPEN_ITEM:
            activate_selected_row(st);
            break;
        case IDM_NAV_BACK:
            nav_back(st);
            break;
        case IDM_NAV_UP:
            nav_up(st);
            break;
        case IDM_NAV_HOME: {
            char user[MAX_PATH];
            if (GetEnvironmentVariableA("USERPROFILE", user, MAX_PATH) > 0) nav_open_dir(st, user, true);
            break;
        }
    }
}

static void main_relayout_and_paint(main_state_t *st) {
    if (!st || !IsWindow(st->hwnd)) return;
    RECT rc;
    GetClientRect(st->hwnd, &rc);
    layout_main(st, rc.right, rc.bottom);
    InvalidateRect(st->hwnd, NULL, FALSE);
}

static void main_launch_pending_update(main_state_t *st) {
    if (!st || !st->pending_upd_installer[0]) return;
    st->upd_state = 3;
    main_relayout_and_paint(st);
    UpdateWindow(st->hwnd);

    char err[256] = {0};
    if (gui_updater_launch_installer(st->pending_upd_installer, err, sizeof(err))) {
        PostMessageW(st->hwnd, WM_CLOSE, 0, 0);
    } else {
        st->upd_state = 2;
        main_relayout_and_paint(st);
        wchar_t we[320];
        gui_a2w(err[0] ? err : "Failed to launch update installer.", we, 320);
        gui_msgbox(st->hwnd, we, L"KRAM Updater", MB_ICONERROR);
    }
}

void gui_main_notify_update_ready(HWND main_hwnd, const wchar_t *version, const wchar_t *installer_path) {
    if (!g_main || g_main->hwnd != main_hwnd || !installer_path || !installer_path[0]) return;
    g_main->upd_state = 2;
    g_main->upd_prompt_shown = true;
    g_main->upd_prompt_pending = false;
    if (version) wcsncpy(g_main->upd_version, version, 63);
    g_main->upd_version[63] = 0;
    wcsncpy(g_main->pending_upd_installer, installer_path, MAX_PATH * 2 - 1);
    g_main->pending_upd_installer[MAX_PATH * 2 - 1] = 0;
    main_relayout_and_paint(g_main);
}

static LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    main_state_t *st = g_main;
    switch (msg) {
        case WM_CREATE: {
            st->hwnd = hwnd;
            st->show_sidebar = true;
            st->show_inspector = true;
            st->sort_col = 0;
            st->sort_asc = true;
            st->menu_hover = -1;
            st->tb_hover = -1;
            st->nav_hover = -1;
            st->sb_hover = -1;
            st->insp_quick_hover = -1;
            st->upd_hover = -1;

            st->menu_tabs[0].label = L"File";
            st->menu_tabs[1].label = L"Commands";
            st->menu_tabs[2].label = L"View";
            st->menu_tabs[3].label = L"Tools";
            st->menu_tabs[4].label = L"Help";

            const tb_btn_t init_tb[9] = {
                { IDM_ADD_ARCHIVE,      VICON_ADD,       L"Add",        false, {0} },
                { IDM_EXTRACT_TO,       VICON_EXTRACT,   L"Extract",    false, {0} },
                { IDM_TEST_ARCHIVE,     VICON_TEST,      L"Test",       false, {0} },
                { IDM_QUICK_VIEW,       VICON_VIEW,      L"View",       false, {0} },
                { IDM_CONVERT_ARC,      VICON_CONVERT,   L"Convert",    false, {0} },
                { IDM_ARCHIVE_INFO,     VICON_INFO,      L"Info",       false, {0} },
                { IDM_TOGGLE_INSPECTOR, VICON_INSPECTOR, L"Inspector",  true,  {0} },
                { IDM_SETTINGS_SHELL,   VICON_SETTINGS,  L"Settings",   true,  {0} },
                { IDM_THEME_CYCLE,      VICON_THEME,     L"Theme",      true,  {0} }
            };
            memcpy(st->tb_btns, init_tb, sizeof(init_tb));
            st->tb_count = 9;

            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);
            DragAcceptFiles(hwnd, TRUE);

            /* Address Bar & Live Filter (borderless inside smooth rounded containers) */
            st->h_addr = CreateWindowExW(0, L"EDIT", L"",
                                         WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                         0, 0, 100, 20, hwnd, (HMENU)(INT_PTR)IDC_ADDR_EDIT, g_hinst, NULL);
            st->orig_addr_proc = (WNDPROC)SetWindowLongPtrW(st->h_addr, GWLP_WNDPROC, (LONG_PTR)addr_sub_proc);

            st->h_filter = CreateWindowExW(0, L"EDIT", L"",
                                           WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                           0, 0, 100, 20, hwnd, (HMENU)(INT_PTR)IDC_FILTER_EDIT, g_hinst, NULL);
            SendMessageW(st->h_filter, EM_SETCUEBANNER, TRUE, (LPARAM)L"Filter files...");

            /* Main Report ListView */
            st->h_list = CreateWindowExW(0, WC_LISTVIEWW, L"",
                                         WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SHOWSELALWAYS,
                                         0, 0, 100, 100, hwnd, (HMENU)(INT_PTR)IDC_LISTVIEW, g_hinst, NULL);
            ListView_SetExtendedListViewStyle(st->h_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP);

            const struct { const wchar_t *name; int w; int fmt; } cols[7] = {
                { L"Name",     200, LVCFMT_LEFT  },
                { L"Type",      58, LVCFMT_LEFT  },
                { L"Size",      72, LVCFMT_RIGHT },
                { L"Packed",    72, LVCFMT_RIGHT },
                { L"Ratio",    100, LVCFMT_LEFT  },
                { L"Method",    82, LVCFMT_LEFT  },
                { L"Checksum",  74, LVCFMT_LEFT  }
            };
            for (int i = 0; i < 7; i++) {
                LVCOLUMNW c = {0};
                c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
                c.pszText = (LPWSTR)cols[i].name;
                c.cx = gui_dpi(cols[i].w);
                c.fmt = cols[i].fmt;
                ListView_InsertColumn(st->h_list, i, &c);
            }
            st->h_header = ListView_GetHeader(st->h_list);
            if (st->h_header) {
                st->orig_header_proc = (WNDPROC)SetWindowLongPtrW(st->h_header, GWLP_WNDPROC, (LONG_PTR)header_sub_proc);
            }

            /* Inspector Quick-Preview Edit & Pop-Out button */
            st->h_preview = CreateWindowExW(0, L"EDIT", L"",
                                            WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                            0, 0, 100, 100, hwnd, (HMENU)(INT_PTR)IDC_PREVIEW_EDIT, g_hinst, NULL);
            st->h_popout = CreateWindowExW(0, L"BUTTON", L"Pop Out",
                                           WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                                           0, 0, 68, 22, hwnd, (HMENU)(INT_PTR)IDC_POPOUT_BTN, g_hinst, NULL);

            gui_main_refresh_theme(hwnd);
            if (g_auto_update) {
                HANDLE hupd = CreateThread(NULL, 0, startup_update_worker, hwnd, 0, NULL);
                if (hupd) CloseHandle(hupd);
            }
            return 0;
        }
        case WM_KRAM_UPDATE_FOUND: {
            startup_upd_ready_t *ev = (startup_upd_ready_t *)lp;
            if (wp && ev && ev->version[0]) {
                st->upd_state = 1;
                wcsncpy(st->upd_version, ev->version, 63);
                st->upd_version[63] = 0;
                main_relayout_and_paint(st);
            } else if (!wp && st->upd_state == 1) {
                /* Download failed; hide downloading banner cleanly */
                st->upd_state = 0;
                main_relayout_and_paint(st);
            }
            if (ev) free(ev);
            return 0;
        }
        case WM_KRAM_AUTO_UPDATE_READY: {
            startup_upd_ready_t *ev = (startup_upd_ready_t *)lp;
            if (!ev) return 0;
            if (ev->installer_path[0]) {
                st->upd_state = 2;
                if (ev->version[0]) {
                    wcsncpy(st->upd_version, ev->version, 63);
                    st->upd_version[63] = 0;
                }
                wcsncpy(st->pending_upd_installer, ev->installer_path, MAX_PATH * 2 - 1);
                st->pending_upd_installer[MAX_PATH * 2 - 1] = 0;
                main_relayout_and_paint(st);

                if (!st->upd_prompt_shown) {
                    if (IsWindowEnabled(hwnd)) {
                        st->upd_prompt_pending = true;
                        PostMessageW(hwnd, WM_KRAM_SHOW_UPDATE_PROMPT, 0, 0);
                    } else {
                        /* A modal dialog is active; prompt once user returns to main window */
                        st->upd_prompt_pending = true;
                    }
                }
            }
            free(ev);
            return 0;
        }
        case WM_KRAM_SHOW_UPDATE_PROMPT: {
            if (st->upd_prompt_pending && !st->upd_prompt_shown &&
                st->upd_state == 2 && st->pending_upd_installer[0] && IsWindowEnabled(hwnd)) {
                st->upd_prompt_pending = false;
                st->upd_prompt_shown = true;
                if (gui_show_update_prompt_dialog(hwnd, st->upd_version)) {
                    main_launch_pending_update(st);
                }
            }
            return 0;
        }
        case WM_KRAM_SHELL_DONE: {
            main_shell_ev_t *ev = (main_shell_ev_t *)lp;
            if (!ev) return 0;
            st->shell_busy = false;
            InvalidateRect(hwnd, NULL, TRUE);
            if (ev->is_register) {
                if (ev->ok) {
                    if (ev->err[0]) {
                        wchar_t we[256]; gui_a2w(ev->err, we, 256);
                        gui_msgbox(hwnd, we, L"KRAM Settings", MB_ICONWARNING);
                    } else {
                        gui_shell_status_t sh;
                        gui_shell_get_status(&sh);
                        wchar_t pending[96] = {0};
                        if (!sh.krm_assoc) wcscat(pending, L".kram/.krm");
                        if (!sh.zip_assoc) { if (pending[0]) wcscat(pending, L", "); wcscat(pending, L".zip"); }
                        if (!sh.rar_assoc) { if (pending[0]) wcscat(pending, L", "); wcscat(pending, L".rar"); }
                        if (!sh.arj_assoc) { if (pending[0]) wcscat(pending, L", "); wcscat(pending, L".arj"); }
                        if (pending[0]) {
                            wchar_t msg[512];
                            swprintf(msg, 512,
                                     L"KRAM Explorer context menus & archive associations have been registered!\n\n"
                                     L"Windows requires your confirmation in Default Apps to switch %s to KRAM.\n\n"
                                     L"Open Windows Default Apps for KRAM now?",
                                     pending);
                            if (gui_msgbox(hwnd, msg, L"KRAM Settings", MB_YESNO | MB_ICONINFORMATION) == IDYES) {
                                gui_shell_open_default_apps(hwnd);
                            }
                        } else {
                            gui_msgbox(hwnd,
                                       L"KRAM Windows Explorer context menus & archive associations (.kram/.krm/.zip/.rar/.arj) installed!\n\n"
                                       L"Right-click any file, folder, or archive in Explorer.\n"
                                       L"(Installed for both the Windows 11 top-level menu and classic 'Show more options'.)",
                                       L"KRAM Settings", MB_ICONINFORMATION);
                        }
                    }
                } else {
                    wchar_t we[256]; gui_a2w(ev->err[0] ? ev->err : "Failed to install Explorer context menus.", we, 256);
                    gui_msgbox(hwnd, we, L"KRAM Error", MB_ICONERROR);
                }
            } else {
                if (ev->ok) {
                    gui_msgbox(hwnd,
                               L"KRAM Windows Explorer context menus have been removed.\n\n"
                               L"(.kram / .krm file associations were kept; open Settings if you also want to remove them.)",
                               L"KRAM Settings", MB_ICONINFORMATION);
                } else {
                    wchar_t we[256]; gui_a2w(ev->err[0] ? ev->err : "Failed to remove Explorer context menus.", we, 256);
                    gui_msgbox(hwnd, we, L"KRAM Error", MB_ICONERROR);
                }
            }
            free(ev);
            return 0;
        }
        case WM_KRAM_MANUAL_UPD_DONE: {
            manual_upd_ev_t *ev = (manual_upd_ev_t *)lp;
            if (!ev) return 0;
            st->upd_check_busy = false;
            InvalidateRect(hwnd, &st->rc_status, FALSE);
            if (ev->ready && ev->installer_path[0]) {
                gui_main_notify_update_ready(hwnd, ev->version, ev->installer_path);
                if (gui_show_update_prompt_dialog(hwnd, st->upd_version)) {
                    main_launch_pending_update(st);
                }
            } else if (ev->msg[0]) {
                gui_msgbox(hwnd, ev->msg, L"KRAM Updater", ev->icon ? ev->icon : MB_ICONINFORMATION);
            }
            free(ev);
            return 0;
        }
        case WM_ENABLE:
            if (wp && st->upd_prompt_pending && !st->upd_prompt_shown &&
                st->upd_state == 2 && st->pending_upd_installer[0]) {
                PostMessageW(hwnd, WM_KRAM_SHOW_UPDATE_PROMPT, 0, 0);
            }
            return 0;
        case WM_SIZE:
            layout_main(st, LOWORD(lp), HIWORD(lp));
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);
            paint_main_chrome(st, hdc, rc.right, rc.bottom);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            HDC hdc = (HDC)wp;
            SetTextColor(hdc, g_theme.text_primary);
            SetBkColor(hdc, g_theme.bg_input);
            return (LRESULT)g_theme.br_input;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            if (dis->CtlID == IDC_POPOUT_BTN) gui_draw_button(dis, false, false);
            return TRUE;
        }
        case WM_SETTINGCHANGE:
            if (g_theme_mode == GUI_THEME_SYSTEM) {
                gui_theme_apply_mode(GUI_THEME_SYSTEM, g_theme.dpi);
                gui_main_refresh_theme(hwnd);
            }
            return 0;
        case WM_MOUSEMOVE: {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            int om = st->menu_hover, ot = st->tb_hover, on = st->nav_hover, os = st->sb_hover, oq = st->insp_quick_hover, ou = st->upd_hover;
            st->menu_hover = st->tb_hover = st->nav_hover = st->sb_hover = st->insp_quick_hover = st->upd_hover = -1;

            for (int i = 0; i < 5; i++) if (PtInRect(&st->menu_tabs[i].rc, pt)) st->menu_hover = i;
            for (int i = 0; i < st->tb_count; i++) if (PtInRect(&st->tb_btns[i].rc, pt)) st->tb_hover = i;
            for (int i = 0; i < 4; i++) if (PtInRect(&st->nav_rects[i], pt)) st->nav_hover = i;
            if (st->upd_state == 2) {
                if (PtInRect(&st->rc_upd_btn_install, pt)) st->upd_hover = 0;
                else if (PtInRect(&st->rc_upd_btn_dismiss, pt)) st->upd_hover = 1;
            }
            if (!st->in_archive && !IsRectEmpty(&st->rc_insp_card)) {
                for (int i = 0; i < 4; i++) if (PtInRect(&st->insp_quick_rc[i], pt)) st->insp_quick_hover = i;
            }
            if (st->show_sidebar && PtInRect(&st->rc_sidebar, pt)) {
                int y = st->rc_sidebar.top + gui_dpi(8);
                int ih = gui_dpi(28);
                for (int i = 0; i < st->sb_count; i++) {
                    if (st->sb_items[i].is_header) {
                        if (i > 0) y += gui_dpi(8);
                        y += gui_dpi(20);
                    } else {
                        if (pt.y >= y && pt.y < y + ih) { st->sb_hover = i; break; }
                        y += ih + gui_dpi(2);
                    }
                }
            }
            if (om != st->menu_hover || ot != st->tb_hover || on != st->nav_hover ||
                os != st->sb_hover || oq != st->insp_quick_hover || ou != st->upd_hover) {
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            for (int i = 0; i < 5; i++) {
                if (PtInRect(&st->menu_tabs[i].rc, pt)) { show_menubar_popup(st, i); return 0; }
            }
            for (int i = 0; i < st->tb_count; i++) {
                if (PtInRect(&st->tb_btns[i].rc, pt)) { handle_command(st, st->tb_btns[i].id); return 0; }
            }
            if (st->upd_state == 2) {
                if (PtInRect(&st->rc_upd_btn_install, pt)) {
                    main_launch_pending_update(st);
                    return 0;
                }
                if (PtInRect(&st->rc_upd_btn_dismiss, pt)) {
                    st->upd_state = 0;
                    st->upd_hover = -1;
                    main_relayout_and_paint(st);
                    return 0;
                }
            }
            if (PtInRect(&st->nav_rects[0], pt)) { nav_back(st); return 0; }
            if (PtInRect(&st->nav_rects[1], pt)) { nav_up(st); return 0; }
            if (PtInRect(&st->nav_rects[2], pt)) { handle_command(st, IDM_NAV_HOME); return 0; }
            if (PtInRect(&st->nav_rects[3], pt)) { handle_command(st, IDM_REFRESH); return 0; }
            if (PtInRect(&st->rc_addr_box, pt)) { SetFocus(st->h_addr); return 0; }
            if (PtInRect(&st->rc_filter_box, pt)) { SetFocus(st->h_filter); return 0; }

            if (!st->in_archive && !IsRectEmpty(&st->rc_insp_card)) {
                const int qids[4] = { IDM_QUICK_KRM, IDM_QUICK_ZIP, IDM_QUICK_RAR, IDM_QUICK_ARJ };
                for (int i = 0; i < 4; i++) {
                    if (PtInRect(&st->insp_quick_rc[i], pt)) { handle_command(st, qids[i]); return 0; }
                }
            }
            if (st->show_sidebar && PtInRect(&st->rc_sidebar, pt) && st->sb_hover >= 0) {
                const sidebar_item_t *it = &st->sb_items[st->sb_hover];
                if (!it->is_header) {
                    if (it->is_vdir && st->in_archive) {
                        snprintf(st->arc_subdir, sizeof(st->arc_subdir), "%s", it->path);
                        reload_view(st);
                    } else if (!it->is_vdir) {
                        nav_open_dir(st, it->path, true);
                    }
                }
                return 0;
            }
            return 0;
        }
        case WM_DROPFILES: {
            HDROP hdrop = (HDROP)wp;
            UINT cnt = DragQueryFileW(hdrop, 0xFFFFFFFFu, NULL, 0);
            if (cnt == 1) {
                wchar_t wf[MAX_PATH * 2];
                DragQueryFileW(hdrop, 0, wf, MAX_PATH * 2);
                char p[MAX_PATH * 2]; gui_w2a(wf, p, sizeof(p));
                DWORD attr = GetFileAttributesA(p);
                if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY) && is_supported_archive_ext(p)) {
                    nav_open_archive(st, p, true);
                } else {
                    const char *arr[1] = { p };
                    action_pack_paths(hwnd, arr, 1, ARC_FMT_KRM, false);
                    if (!st->in_archive) reload_view(st);
                }
            } else if (cnt > 1) {
                UINT n = (cnt > 256) ? 256 : cnt;
                char **bufs = (char **)calloc(n, sizeof(char *));
                const char **arr = (const char **)calloc(n, sizeof(const char *));
                for (UINT i = 0; i < n; i++) {
                    wchar_t wf[MAX_PATH * 2];
                    DragQueryFileW(hdrop, i, wf, MAX_PATH * 2);
                    bufs[i] = (char *)malloc(MAX_PATH * 2);
                    gui_w2a(wf, bufs[i], MAX_PATH * 2);
                    arr[i] = bufs[i];
                }
                action_pack_paths(hwnd, arr, n, ARC_FMT_KRM, false);
                for (UINT i = 0; i < n; i++) free(bufs[i]);
                free(bufs); free(arr);
                if (!st->in_archive) reload_view(st);
            }
            DragFinish(hdrop);
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_FILTER_EDIT && code == EN_CHANGE) {
                wchar_t wf[128];
                GetWindowTextW(st->h_filter, wf, 128);
                gui_w2a(wf, st->filter_text, sizeof(st->filter_text));
                reload_view(st);
                return 0;
            }
            if (id == IDC_POPOUT_BTN) {
                action_quick_view_selected(st);
                return 0;
            }
            handle_command(st, id);
            return 0;
        }
        case WM_NOTIFY: {
            NMHDR *nm = (NMHDR *)lp;
            if (nm->idFrom == IDC_LISTVIEW) {
                if (nm->code == NM_CUSTOMDRAW) {
                    return handle_lv_customdraw(st, (NMLVCUSTOMDRAW *)lp);
                } else if (nm->code == NM_DBLCLK) {
                    activate_selected_row(st);
                } else if (nm->code == NM_RCLICK) {
                    POINT pt; GetCursorPos(&pt);
                    show_list_context_menu(st, pt);
                } else if (nm->code == LVN_COLUMNCLICK) {
                    NMLISTVIEW *lv = (NMLISTVIEW *)lp;
                    if (st->sort_col == lv->iSubItem) st->sort_asc = !st->sort_asc;
                    else { st->sort_col = lv->iSubItem; st->sort_asc = true; }
                    reload_view(st);
                    InvalidateRect(st->h_header, NULL, TRUE);
                } else if (nm->code == LVN_ITEMCHANGED) {
                    NMLISTVIEW *lv = (NMLISTVIEW *)lp;
                    if ((lv->uChanged & LVIF_STATE) && ((lv->uNewState ^ lv->uOldState) & LVIS_SELECTED)) {
                        update_live_preview(st);
                        InvalidateRect(hwnd, &st->rc_status, FALSE);
                        InvalidateRect(hwnd, &st->rc_insp_card, FALSE);
                    }
                } else if (nm->code == LVN_KEYDOWN) {
                    NMLVKEYDOWN *kd = (NMLVKEYDOWN *)lp;
                    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                    if (ctrl && kd->wVKey == VK_OEM_COMMA) handle_command(st, IDM_SETTINGS_SHELL);
                    else if (kd->wVKey == VK_RETURN) activate_selected_row(st);
                    else if (kd->wVKey == VK_BACK) nav_up(st);
                    else if (kd->wVKey == VK_F5) handle_command(st, IDM_REFRESH);
                    else if (kd->wVKey == VK_F3) action_quick_view_selected(st);
                }
            }
            return 0;
        }
        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && wp == 'O') handle_command(st, IDM_OPEN_ARCHIVE);
            else if (ctrl && wp == 'N') handle_command(st, IDM_ADD_ARCHIVE);
            else if (ctrl && wp == 'E') handle_command(st, IDM_EXTRACT_TO);
            else if (ctrl && wp == 'T') handle_command(st, IDM_TEST_ARCHIVE);
            else if (ctrl && wp == 'I') handle_command(st, IDM_TOGGLE_INSPECTOR);
            else if (ctrl && wp == 'F') SetFocus(st->h_filter);
            else if (ctrl && wp == VK_OEM_COMMA) handle_command(st, IDM_SETTINGS_SHELL);
            else if (wp == VK_F5) handle_command(st, IDM_REFRESH);
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ============================================================================
 * WinMain Entry Point (Handles Explorer Right-Click Menu Commands & Main GUI)
 * ============================================================================ */
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrev, LPSTR lpCmdLine, int nCmdShow) {
    (void)hPrev; (void)lpCmdLine;
    g_hinst = hInstance;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    gui_theme_init();
    gui_icons_load_app_icons(hInstance);

    /* Parse wide command-line arguments cleanly */
    int argc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &argc);

    /* Handle direct Explorer right-click menu actions without opening the full browser! */
    if (argc >= 2) {
        char cmd[128];
        gui_w2a(wargv[1], cmd, sizeof(cmd));

        if (_stricmp(cmd, "--check-update") == 0) {
            bool silent = false;
            bool install = false;
            for (int i = 2; i < argc; i++) {
                if (_wcsicmp(wargv[i], L"--silent") == 0) silent = true;
                else if (_wcsicmp(wargv[i], L"--install") == 0) install = true;
            }
            gui_update_info_t info;
            bool ok = gui_updater_check(&info);
            int exit_code = ok ? 0 : 1;
            if (ok && info.update_available && install && info.has_installer_asset) {
                wchar_t inst_path[MAX_PATH * 2] = {0};
                char err[256] = {0};
                if (gui_updater_download(&info, inst_path, MAX_PATH * 2, err, sizeof(err)) &&
                    gui_updater_launch_installer(inst_path, err, sizeof(err))) {
                    exit_code = 0;
                } else {
                    exit_code = 1;
                    if (!silent) {
                        wchar_t we[256]; gui_a2w(err[0] ? err : "Update installation failed.", we, 256);
                        gui_msgbox(NULL, we, L"KRAM Updater", MB_ICONERROR);
                    }
                }
            } else if (!silent) {
                wchar_t wmsg[384], wcur[32], wlat[64];
                gui_a2w(KRAM_APP_VERSION, wcur, 32);
                if (!ok) {
                    gui_a2w(info.error[0] ? info.error : "Update check failed.", wmsg, 384);
                } else if (info.update_available) {
                    gui_a2w(info.latest_version, wlat, 64);
                    swprintf(wmsg, 384, L"New version KRAM v%s is available (installed: v%s).", wlat, wcur);
                } else {
                    swprintf(wmsg, 384, L"KRAM v%s is up to date.", wcur);
                }
                gui_msgbox(NULL, wmsg, L"KRAM Updater", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
            }
            LocalFree(wargv); gui_theme_shutdown(); CoUninitialize(); return exit_code;
        }
        if (_stricmp(cmd, "--register-shell") == 0) {
            bool silent = false;
            for (int i = 2; i < argc; i++) {
                if (_wcsicmp(wargv[i], L"--silent") == 0) silent = true;
            }
            char err[256] = {0};
            bool ok = gui_shell_register(err, sizeof(err));
            if (!silent) {
                wchar_t wmsg[384];
                if (ok && !err[0]) {
                    wcscpy(wmsg, L"KRAM Windows Explorer context menus & .krm association installed!");
                } else {
                    gui_a2w(err[0] ? err : "Failed to install Explorer context menus.", wmsg, 384);
                }
                gui_msgbox(NULL, wmsg, L"KRAM", ok ? (err[0] ? MB_ICONWARNING : MB_ICONINFORMATION) : MB_ICONERROR);
            }
            LocalFree(wargv); gui_theme_shutdown(); CoUninitialize(); return ok ? 0 : 1;
        }
        if (_stricmp(cmd, "--unregister-shell") == 0) {
            bool silent = false;
            bool remove_assoc = true;
            for (int i = 2; i < argc; i++) {
                if (_wcsicmp(wargv[i], L"--silent") == 0) silent = true;
                else if (_wcsicmp(wargv[i], L"--keep-assoc") == 0) remove_assoc = false;
            }
            char err[256] = {0};
            bool ok = gui_shell_unregister_ex(remove_assoc, err, sizeof(err));
            if (!silent) {
                wchar_t wmsg[384];
                if (ok) {
                    wcscpy(wmsg, remove_assoc
                                     ? L"KRAM Windows Explorer context menus & .krm association removed."
                                     : L"KRAM Windows Explorer context menus removed (.krm association kept).");
                } else {
                    gui_a2w(err[0] ? err : "Failed to remove Explorer context menus.", wmsg, 384);
                }
                gui_msgbox(NULL, wmsg, L"KRAM", ok ? MB_ICONINFORMATION : MB_ICONERROR);
            }
            LocalFree(wargv); gui_theme_shutdown(); CoUninitialize(); return ok ? 0 : 1;
        }
        if (_stricmp(cmd, "--pack-dialog") == 0 && argc >= 3) {
            int n = argc - 2;
            char **paths = (char **)calloc((size_t)n, sizeof(char *));
            const char **cpaths = (const char **)calloc((size_t)n, sizeof(const char *));
            for (int i = 0; i < n; i++) {
                paths[i] = (char *)malloc(MAX_PATH * 2);
                gui_w2a(wargv[i + 2], paths[i], MAX_PATH * 2);
                cpaths[i] = paths[i];
            }
            action_pack_paths(NULL, cpaths, (size_t)n, ARC_FMT_KRM, false);
            for (int i = 0; i < n; i++) free(paths[i]);
            free(paths); free(cpaths);
            LocalFree(wargv); kram_neural_shutdown(); gui_theme_shutdown(); CoUninitialize(); return 0;
        }
        if (_stricmp(cmd, "--quick-pack") == 0 && argc >= 4) {
            char fmt_s[32];
            gui_w2a(wargv[2], fmt_s, sizeof(fmt_s));
            int n = argc - 3;
            char **paths = (char **)calloc((size_t)n, sizeof(char *));
            const char **cpaths = (const char **)calloc((size_t)n, sizeof(const char *));
            for (int i = 0; i < n; i++) {
                paths[i] = (char *)malloc(MAX_PATH * 2);
                gui_w2a(wargv[i + 3], paths[i], MAX_PATH * 2);
                cpaths[i] = paths[i];
            }
            action_pack_paths(NULL, cpaths, (size_t)n, arc_fmt_parse(fmt_s), true);
            for (int i = 0; i < n; i++) free(paths[i]);
            free(paths); free(cpaths);
            LocalFree(wargv); kram_neural_shutdown(); gui_theme_shutdown(); CoUninitialize(); return 0;
        }
        if ((_stricmp(cmd, "--extract-dialog") == 0 ||
             _stricmp(cmd, "--extract-here") == 0 ||
             _stricmp(cmd, "--extract-folder") == 0) && argc >= 3) {
            int mode_kind = (_stricmp(cmd, "--extract-dialog") == 0) ? 0 :
                            (_stricmp(cmd, "--extract-here") == 0) ? 1 : 2;
            char dest_dir[MAX_PATH * 2] = {0};
            int first_arc = 2;
            if (argc >= 5 && _wcsicmp(wargv[2], L"--dest") == 0) {
                gui_w2a(wargv[3], dest_dir, sizeof(dest_dir));
                first_arc = 4;
            }
            int last_arc = (mode_kind == 0) ? (first_arc + 1) : argc;
            if (last_arc > argc) last_arc = argc;
            for (int i = first_arc; i < last_arc; i++) {
                char arc[MAX_PATH * 2];
                gui_w2a(wargv[i], arc, sizeof(arc));
                action_extract_archive_to(NULL, arc, mode_kind, dest_dir[0] ? dest_dir : NULL);
            }
            LocalFree(wargv); kram_neural_shutdown(); gui_theme_shutdown(); CoUninitialize(); return 0;
        }
        if (_stricmp(cmd, "--verify") == 0 && argc >= 3) {
            char arc[MAX_PATH * 2]; gui_w2a(wargv[2], arc, sizeof(arc));
            action_verify_archive(NULL, arc);
            LocalFree(wargv); kram_neural_shutdown(); gui_theme_shutdown(); CoUninitialize(); return 0;
        }
        if (_stricmp(cmd, "--convert-krm") == 0 && argc >= 3) {
            char arc[MAX_PATH * 2]; gui_w2a(wargv[2], arc, sizeof(arc));
            action_convert_archive(NULL, arc, true);
            LocalFree(wargv); kram_neural_shutdown(); gui_theme_shutdown(); CoUninitialize(); return 0;
        }
    }

    /* Launch Main KRAM Explorer Window */
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hInstance;
    wc.hIcon = g_hicon_big;
    wc.hIconSm = g_hicon_small;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"KramMainWindow";
    RegisterClassExW(&wc);

    main_state_t state;
    memset(&state, 0, sizeof(state));
    g_main = &state;

    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int init_w = gui_dpi(1180);
    int init_h = gui_dpi(740);
    int max_w = ((wa.right - wa.left) * 92) / 100;
    int max_h = ((wa.bottom - wa.top) * 92) / 100;
    if (init_w > max_w) init_w = max_w;
    if (init_h > max_h) init_h = max_h;

    HWND hwnd = CreateWindowExW(0, L"KramMainWindow", L"KRAM Archiver",
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                                init_w, init_h,
                                NULL, NULL, hInstance, NULL);

    /* Initial location: argument archive/folder, or current directory */
    char init_path[MAX_PATH * 2] = {0};
    if (argc >= 2) gui_w2a(wargv[1], init_path, sizeof(init_path));
    if (wargv) LocalFree(wargv);

    DWORD iattr = init_path[0] ? GetFileAttributesA(init_path) : INVALID_FILE_ATTRIBUTES;
    if (iattr != INVALID_FILE_ATTRIBUTES) {
        if (iattr & FILE_ATTRIBUTE_DIRECTORY) {
            nav_open_dir(&state, init_path, false);
        } else if (is_supported_archive_ext(init_path)) {
            nav_open_archive(&state, init_path, false);
        } else {
            char par[MAX_PATH * 2]; parent_dir_copy(init_path, par, sizeof(par));
            nav_open_dir(&state, par, false);
        }
    } else {
        char cwd[MAX_PATH];
        if (GetCurrentDirectoryA(MAX_PATH, cwd) > 0) nav_open_dir(&state, cwd, false);
        else nav_open_dir(&state, "C:\\", false);
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);
    update_live_preview(&state);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    buf_free(&state.preview_data);
    free(state.rows);
    kram_arc_listing_free(&state.listing);
    kram_neural_shutdown();
    gui_icons_free_app_icons();
    gui_theme_shutdown();
    CoUninitialize();
    return 0;
}
