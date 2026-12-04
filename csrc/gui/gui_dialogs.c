#include "gui_internal.h"
#include <stdio.h>
#include <ctype.h>

/* ============================================================================
 * KRAM Pure C Themed Modal Dialogs (Light / Dark / System on EVERY Window!)
 * - Add to Archive, Extract To, Convert Archive, Threaded Progress,
 *   Quick Preview Viewer (Text/Hex), Archive Info, Settings/Shell Menu, About
 * ============================================================================ */

static void center_window(HWND hwnd, HWND owner) {
    RECT wr, pr;
    GetWindowRect(hwnd, &wr);
    int w = wr.right - wr.left;
    int h = wr.bottom - wr.top;
    if (owner && IsWindowVisible(owner)) {
        GetWindowRect(owner, &pr);
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &pr, 0);
    }
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;
    if (x + w > wa.right) x = wa.right - w;
    if (y + h > wa.bottom) y = wa.bottom - h;
    SetWindowPos(hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

static void run_modal_loop(HWND hwnd, HWND owner, bool *done_flag) {
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    MSG msg;
    while (!(*done_flag) && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
            continue;
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
}

static LRESULT handle_common_ctlcolor(UINT msg, HDC hdc) {
    if (msg == WM_CTLCOLORSTATIC) {
        SetTextColor(hdc, g_theme.text_primary);
        SetBkColor(hdc, g_theme.bg_window);
        return (LRESULT)g_theme.br_window;
    }
    if (msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX) {
        SetTextColor(hdc, g_theme.text_primary);
        SetBkColor(hdc, g_theme.bg_input);
        return (LRESULT)g_theme.br_input;
    }
    if (msg == WM_CTLCOLORBTN) {
        SetTextColor(hdc, g_theme.text_primary);
        SetBkColor(hdc, g_theme.bg_window);
        return (LRESULT)g_theme.br_window;
    }
    return 0;
}

static void draw_seg_button_icon(const DRAWITEMSTRUCT *dis, bool active, COLORREF active_col, int icon_id) {
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    FillRect(hdc, &rc, g_theme.br_window);
    COLORREF bg = active ? active_col : g_theme.bg_elevated;
    COLORREF fg = active ? RGB(255, 255, 255) : g_theme.text_primary;
    COLORREF brd = active ? active_col : g_theme.border_strong;
    gui_fill_round_rect(hdc, &rc, gui_dpi(6), bg, brd);

    wchar_t txt[128];
    GetWindowTextW(dis->hwndItem, txt, 128);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, fg);
    HGDIOBJ of = SelectObject(hdc, active ? g_theme.font_ui_bold : g_theme.font_ui);

    if (icon_id > 0) {
        SIZE tsz = {0};
        GetTextExtentPoint32W(hdc, txt, (int)wcslen(txt), &tsz);
        int isz = gui_dpi(15);
        int gap = gui_dpi(6);
        int total_w = isz + gap + tsz.cx;
        int start_x = (rc.left + rc.right - total_w) / 2;
        int cy = (rc.top + rc.bottom) / 2;
        gui_draw_vector_icon(hdc, start_x + isz / 2, cy, isz, icon_id, active ? RGB(255, 255, 255) : active_col);
        RECT tr = { start_x + isz + gap, rc.top, rc.right - gui_dpi(4), rc.bottom };
        DrawTextW(hdc, txt, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        DrawTextW(hdc, txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(hdc, of);
}

static void draw_seg_button(const DRAWITEMSTRUCT *dis, bool active, COLORREF active_col) {
    draw_seg_button_icon(dis, active, active_col, 0);
}

static HWND make_label(HWND parent, const wchar_t *txt, int x, int y, int w, int h, bool bold) {
    HWND hw = CreateWindowExW(0, L"STATIC", txt, WS_CHILD | WS_VISIBLE | SS_LEFT,
                              gui_dpi(x), gui_dpi(y), gui_dpi(w), gui_dpi(h),
                              parent, NULL, g_hinst, NULL);
    SendMessageW(hw, WM_SETFONT, (WPARAM)(bold ? g_theme.font_ui_bold : g_theme.font_ui), TRUE);
    return hw;
}

static HWND make_edit(HWND parent, int id, const wchar_t *txt, int x, int y, int w, int h, DWORD extra) {
    HWND hw = CreateWindowExW(0, L"EDIT", txt,
                              WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL | extra,
                              gui_dpi(x), gui_dpi(y), gui_dpi(w), gui_dpi(h),
                              parent, (HMENU)(INT_PTR)id, g_hinst, NULL);
    SendMessageW(hw, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
    gui_theme_apply_control(hw);
    return hw;
}

static HWND make_btn(HWND parent, int id, const wchar_t *txt, int x, int y, int w, int h) {
    HWND hw = CreateWindowExW(0, L"BUTTON", txt,
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                              gui_dpi(x), gui_dpi(y), gui_dpi(w), gui_dpi(h),
                              parent, (HMENU)(INT_PTR)id, g_hinst, NULL);
    SendMessageW(hw, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
    return hw;
}

bool gui_browse_folder(HWND owner, const wchar_t *title, char *out_dir, size_t out_cap) {
    static const CLSID k_clsid_file_open_dlg = {
        0xDC1C5A9Cu, 0xE88Au, 0x4DDEu, { 0xA5, 0xA1, 0x60, 0xF8, 0x2A, 0x20, 0xAE, 0xF7 }
    };
    static const IID k_iid_file_open_dlg = {
        0xD57C7288u, 0xD4ADu, 0x4768u, { 0xBE, 0x02, 0x9D, 0x96, 0x95, 0x32, 0xD9, 0x60 }
    };

    IFileOpenDialog *pfd = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_file_open_dlg, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_file_open_dlg, (void **)&pfd);
    if (SUCCEEDED(hr) && pfd) {
        DWORD opts = 0;
        if (SUCCEEDED(pfd->lpVtbl->GetOptions(pfd, &opts))) {
            pfd->lpVtbl->SetOptions(pfd, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        if (title && title[0]) {
            pfd->lpVtbl->SetTitle(pfd, title);
        }
        bool ok = false;
        if (SUCCEEDED(pfd->lpVtbl->Show(pfd, owner))) {
            IShellItem *psi = NULL;
            if (SUCCEEDED(pfd->lpVtbl->GetResult(pfd, &psi)) && psi) {
                PWSTR wpath = NULL;
                if (SUCCEEDED(psi->lpVtbl->GetDisplayName(psi, SIGDN_FILESYSPATH, &wpath)) && wpath) {
                    gui_w2a(wpath, out_dir, (int)out_cap);
                    CoTaskMemFree(wpath);
                    ok = true;
                }
                psi->lpVtbl->Release(psi);
            }
        }
        pfd->lpVtbl->Release(pfd);
        return ok;
    }

    BROWSEINFOW bi;
    memset(&bi, 0, sizeof(bi));
    bi.hwndOwner = owner;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return false;
    wchar_t wpath[MAX_PATH * 2];
    bool ok = SHGetPathFromIDListW(pidl, wpath) != FALSE;
    CoTaskMemFree(pidl);
    if (ok) gui_w2a(wpath, out_dir, (int)out_cap);
    return ok;
}

/* ============================================================================
 * 1. Add to Archive Dialog
 * ============================================================================ */
enum {
    ID_PACK_PATH = 1001, ID_PACK_BROWSE,
    ID_PACK_FMT_KRM, ID_PACK_FMT_ZIP, ID_PACK_FMT_RAR, ID_PACK_FMT_ARJ,
    ID_PACK_MODE_FAST, ID_PACK_MODE_BAL, ID_PACK_MODE_MAX, ID_PACK_MODE_NEURAL,
    ID_PACK_MODEL, ID_PACK_FP8, ID_PACK_CTX,
    ID_PACK_OK, ID_PACK_CANCEL
};

typedef struct {
    gui_pack_cfg_t *cfg;
    const char **in_paths;
    size_t n_paths;
    wchar_t src_summary[256];
    HWND h_path, h_model, h_fp8, h_ctx;
    bool done;
} pack_dlg_state_t;

static void pack_update_ext(pack_dlg_state_t *st) {
    wchar_t cur[MAX_PATH * 2];
    GetWindowTextW(st->h_path, cur, MAX_PATH * 2);
    const wchar_t *new_ext = gui_kram_ext_w();
    if (st->cfg->fmt == ARC_FMT_ZIP) new_ext = L".zip";
    else if (st->cfg->fmt == ARC_FMT_RAR) new_ext = L".rar";
    else if (st->cfg->fmt == ARC_FMT_ARJ) new_ext = L".arj";

    wchar_t *dot = wcsrchr(cur, L'.');
    wchar_t *sl1 = wcsrchr(cur, L'\\');
    wchar_t *sl2 = wcsrchr(cur, L'/');
    wchar_t *sl = (sl1 > sl2) ? sl1 : sl2;
    if (dot && (!sl || dot > sl)) *dot = 0;
    wcscat(cur, new_ext);
    SetWindowTextW(st->h_path, cur);
}

static void pack_update_neural_controls(HWND hwnd, pack_dlg_state_t *st) {
    bool neural_on = (st->cfg->fmt == ARC_FMT_KRM && st->cfg->mode == MODE_NEURAL);
    EnableWindow(st->h_model, neural_on);
    EnableWindow(st->h_fp8, neural_on);
    EnableWindow(st->h_ctx, neural_on);
    InvalidateRect(hwnd, NULL, TRUE);
}

static const wchar_t *pack_advisor_text(kram_arc_fmt_t fmt, kram_mode_t mode) {
    if (fmt == ARC_FMT_KRM) {
        if (mode == MODE_FAST)     return L"KRAM Fast: Semantic transforms + FastCDC dedup + Zstd. Ultra-fast (200-800 MB/s), still beats ZIP & LZMA2 on structured/office data.";
        if (mode == MODE_BALANCED) return L"KRAM Balanced: Full domain transforms + adaptive Zstd/LZMA2/rANS. Best daily speed-to-size ratio with 100% BLAKE3 verification.";
        if (mode == MODE_MAX)      return L"KRAM Max: Maximum CPU density (up to 60-68% smaller than LZMA2-9 on office, CSV, logs, XML & media), 100% BLAKE3 verified.";
        return L"KRAM Neural GPU: Direct CUDA Qwen2.5 LLM + FP8/BF16 Tensor Cores + on-GPU rANS - up to 67-72% smaller than LZMA2-9 on text & source code.";
    }
    if (fmt == ARC_FMT_ZIP) return L"ZIP / ZIP64: Universal compatibility (Windows, macOS, Linux, browsers). Parallel zlib Deflate + CRC32.";
    if (fmt == ARC_FMT_RAR) return L"RAR5: Standard RAR 5.0 LZSS + Canonical Huffman with LRU distance cache. Interoperable with WinRAR, 7-Zip & libarchive.";
    return L"ARJ: Classic ARJ format - Method 4 Fastest LZSS (Fast) or Method 1 26 KB LZSS + Block Huffman (Balanced/Max) with full CRC32.";
}

static LRESULT CALLBACK pack_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    pack_dlg_state_t *st = (pack_dlg_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            st = (pack_dlg_state_t *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);

            HWND htitle = make_label(hwnd, L"Add to Archive", 52, 14, 460, 24, true);
            if (htitle) SendMessageW(htitle, WM_SETFONT, (WPARAM)g_theme.font_ui_title, TRUE);

            make_label(hwnd, st->src_summary, 52, 40, 488, 20, false);

            make_label(hwnd, L"Archive Path", 20, 72, 200, 18, true);
            wchar_t wout[MAX_PATH * 2];
            gui_a2w(st->cfg->out_path, wout, MAX_PATH * 2);
            st->h_path = make_edit(hwnd, ID_PACK_PATH, wout, 20, 94, 428, 28, 0);
            make_btn(hwnd, ID_PACK_BROWSE, L"Browse...", 456, 94, 84, 28);

            make_label(hwnd, L"Archive Format", 20, 134, 200, 18, true);
            wchar_t kram_lbl[32];
            swprintf(kram_lbl, 32, L"KRAM (%s)", gui_kram_ext_w());
            make_btn(hwnd, ID_PACK_FMT_KRM, kram_lbl,       20,  156, 124, 34);
            make_btn(hwnd, ID_PACK_FMT_ZIP, L"ZIP (.zip)",  152, 156, 124, 34);
            make_btn(hwnd, ID_PACK_FMT_RAR, L"RAR5 (.rar)", 284, 156, 124, 34);
            make_btn(hwnd, ID_PACK_FMT_ARJ, L"ARJ (.arj)",  416, 156, 124, 34);

            make_label(hwnd, L"Compression Profile", 20, 204, 200, 18, true);
            make_btn(hwnd, ID_PACK_MODE_FAST,   L"Fast",       20,  226, 124, 32);
            make_btn(hwnd, ID_PACK_MODE_BAL,    L"Balanced",   152, 226, 124, 32);
            make_btn(hwnd, ID_PACK_MODE_MAX,    L"Max",        284, 226, 124, 32);
            make_btn(hwnd, ID_PACK_MODE_NEURAL, L"Neural GPU", 416, 226, 124, 32);

            make_label(hwnd, L"Neural GPU Model (KRAM + Neural only)", 20, 270, 320, 18, true);
            st->h_model = CreateWindowExW(0, L"COMBOBOX", NULL,
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                          gui_dpi(20), gui_dpi(292), gui_dpi(230), gui_dpi(160),
                                          hwnd, (HMENU)(INT_PTR)ID_PACK_MODEL, g_hinst, NULL);
            SendMessageW(st->h_model, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
            gui_theme_apply_control(st->h_model);
            SendMessageW(st->h_model, CB_ADDSTRING, 0, (LPARAM)L"Qwen/Qwen2.5-0.5B");
            SendMessageW(st->h_model, CB_ADDSTRING, 0, (LPARAM)L"Qwen/Qwen2.5-1.5B");
            SendMessageW(st->h_model, CB_ADDSTRING, 0, (LPARAM)L"Qwen/Qwen2.5-3B");
            SendMessageW(st->h_model, CB_SETCURSEL, 0, 0);

            st->h_fp8 = CreateWindowExW(0, L"COMBOBOX", NULL,
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                        gui_dpi(262), gui_dpi(292), gui_dpi(134), gui_dpi(120),
                                        hwnd, (HMENU)(INT_PTR)ID_PACK_FP8, g_hinst, NULL);
            SendMessageW(st->h_fp8, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
            gui_theme_apply_control(st->h_fp8);
            SendMessageW(st->h_fp8, CB_ADDSTRING, 0, (LPARAM)L"FP8 Tensor Core");
            SendMessageW(st->h_fp8, CB_ADDSTRING, 0, (LPARAM)L"BF16 Precision");
            SendMessageW(st->h_fp8, CB_SETCURSEL, 0, 0);

            st->h_ctx = CreateWindowExW(0, L"COMBOBOX", NULL,
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                        gui_dpi(408), gui_dpi(292), gui_dpi(132), gui_dpi(120),
                                        hwnd, (HMENU)(INT_PTR)ID_PACK_CTX, g_hinst, NULL);
            SendMessageW(st->h_ctx, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
            gui_theme_apply_control(st->h_ctx);
            SendMessageW(st->h_ctx, CB_ADDSTRING, 0, (LPARAM)L"Context: 512");
            SendMessageW(st->h_ctx, CB_ADDSTRING, 0, (LPARAM)L"Context: 1024");
            SendMessageW(st->h_ctx, CB_SETCURSEL, 0, 0);

            make_btn(hwnd, ID_PACK_CANCEL, L"Cancel", 336, 404, 96, 34);
            make_btn(hwnd, ID_PACK_OK,     L"Compress", 440, 404, 100, 34);

            pack_update_neural_controls(hwnd, st);
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            gui_draw_vector_icon(hdc, gui_dpi(33), gui_dpi(32), gui_dpi(24), VICON_ADD, g_theme.accent);
            /* Advisor card */
            RECT card = { gui_dpi(20), gui_dpi(332), gui_dpi(540), gui_dpi(390) };
            gui_fill_round_rect(hdc, &card, gui_dpi(8), g_theme.bg_elevated, g_theme.border);
            gui_draw_vector_icon(hdc, card.left + gui_dpi(19), (card.top + card.bottom) / 2, gui_dpi(17), VICON_INFO, g_theme.info);
            RECT tr = { card.left + gui_dpi(36), card.top + gui_dpi(8), card.right - gui_dpi(12), card.bottom - gui_dpi(8) };
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, g_theme.text_secondary);
            HGDIOBJ of = SelectObject(hdc, g_theme.font_ui_small);
            DrawTextW(hdc, pack_advisor_text(st->cfg->fmt, st->cfg->mode), -1, &tr, DT_WORDBREAK | DT_LEFT);
            SelectObject(hdc, of);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORLISTBOX:
            return handle_common_ctlcolor(msg, (HDC)wp);
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            int id = (int)dis->CtlID;
            if (id == ID_PACK_OK)          gui_draw_button(dis, true, false);
            else if (id == ID_PACK_CANCEL || id == ID_PACK_BROWSE) gui_draw_button(dis, false, false);
            else if (id == ID_PACK_FMT_KRM) draw_seg_button_icon(dis, st->cfg->fmt == ARC_FMT_KRM, g_theme.badge_krm, VICON_ARCHIVE);
            else if (id == ID_PACK_FMT_ZIP) draw_seg_button_icon(dis, st->cfg->fmt == ARC_FMT_ZIP, g_theme.badge_zip, VICON_ARCHIVE);
            else if (id == ID_PACK_FMT_RAR) draw_seg_button_icon(dis, st->cfg->fmt == ARC_FMT_RAR, g_theme.badge_rar, VICON_ARCHIVE);
            else if (id == ID_PACK_FMT_ARJ) draw_seg_button_icon(dis, st->cfg->fmt == ARC_FMT_ARJ, g_theme.badge_arj, VICON_ARCHIVE);
            else if (id == ID_PACK_MODE_FAST)   draw_seg_button(dis, st->cfg->mode == MODE_FAST, g_theme.accent);
            else if (id == ID_PACK_MODE_BAL)    draw_seg_button(dis, st->cfg->mode == MODE_BALANCED, g_theme.accent);
            else if (id == ID_PACK_MODE_MAX)    draw_seg_button(dis, st->cfg->mode == MODE_MAX, g_theme.accent);
            else if (id == ID_PACK_MODE_NEURAL) draw_seg_button(dis, st->cfg->mode == MODE_NEURAL, g_theme.badge_krm);
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_PACK_FMT_KRM) { st->cfg->fmt = ARC_FMT_KRM; pack_update_ext(st); pack_update_neural_controls(hwnd, st); }
            else if (id == ID_PACK_FMT_ZIP) { st->cfg->fmt = ARC_FMT_ZIP; if (st->cfg->mode == MODE_NEURAL) st->cfg->mode = MODE_MAX; pack_update_ext(st); pack_update_neural_controls(hwnd, st); }
            else if (id == ID_PACK_FMT_RAR) { st->cfg->fmt = ARC_FMT_RAR; if (st->cfg->mode == MODE_NEURAL) st->cfg->mode = MODE_MAX; pack_update_ext(st); pack_update_neural_controls(hwnd, st); }
            else if (id == ID_PACK_FMT_ARJ) { st->cfg->fmt = ARC_FMT_ARJ; if (st->cfg->mode == MODE_NEURAL) st->cfg->mode = MODE_MAX; pack_update_ext(st); pack_update_neural_controls(hwnd, st); }
            else if (id == ID_PACK_MODE_FAST)   { st->cfg->mode = MODE_FAST;     pack_update_neural_controls(hwnd, st); }
            else if (id == ID_PACK_MODE_BAL)    { st->cfg->mode = MODE_BALANCED; pack_update_neural_controls(hwnd, st); }
            else if (id == ID_PACK_MODE_MAX)    { st->cfg->mode = MODE_MAX;      pack_update_neural_controls(hwnd, st); }
            else if (id == ID_PACK_MODE_NEURAL) { st->cfg->fmt = ARC_FMT_KRM; st->cfg->mode = MODE_NEURAL; pack_update_ext(st); pack_update_neural_controls(hwnd, st); }
            else if (id == ID_PACK_BROWSE) {
                wchar_t fbuf[MAX_PATH * 2];
                GetWindowTextW(st->h_path, fbuf, MAX_PATH * 2);
                OPENFILENAMEW ofn;
                memset(&ofn, 0, sizeof(ofn));
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter = L"KRAM Archive (*.kram;*.krm)\0*.kram;*.krm\0ZIP Archive (*.zip)\0*.zip\0RAR5 Archive (*.rar)\0*.rar\0ARJ Archive (*.arj)\0*.arj\0All Files (*.*)\0*.*\0";
                ofn.nFilterIndex = (DWORD)st->cfg->fmt;
                ofn.lpstrFile = fbuf;
                ofn.nMaxFile = MAX_PATH * 2;
                ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
                if (GetSaveFileNameW(&ofn)) {
                    SetWindowTextW(st->h_path, fbuf);
                    char tmp[MAX_PATH * 2];
                    gui_w2a(fbuf, tmp, sizeof(tmp));
                    st->cfg->fmt = arc_fmt_from_ext(tmp);
                    pack_update_neural_controls(hwnd, st);
                }
            } else if (id == ID_PACK_OK) {
                wchar_t wout[MAX_PATH * 2];
                GetWindowTextW(st->h_path, wout, MAX_PATH * 2);
                gui_w2a(wout, st->cfg->out_path, sizeof(st->cfg->out_path));
                int msel = (int)SendMessageW(st->h_model, CB_GETCURSEL, 0, 0);
                if (msel == 1) strcpy(st->cfg->neural_model, "Qwen/Qwen2.5-1.5B");
                else if (msel == 2) strcpy(st->cfg->neural_model, "Qwen/Qwen2.5-3B");
                else strcpy(st->cfg->neural_model, "Qwen/Qwen2.5-0.5B");
                st->cfg->neural_fp8 = ((int)SendMessageW(st->h_fp8, CB_GETCURSEL, 0, 0) == 0) ? 1 : 0;
                st->cfg->neural_ctx = ((int)SendMessageW(st->h_ctx, CB_GETCURSEL, 0, 0) == 1) ? 1024 : 512;
                st->cfg->confirmed = (st->cfg->out_path[0] != '\0');
                st->done = true;
            } else if (id == ID_PACK_CANCEL) {
                st->cfg->confirmed = false;
                st->done = true;
            }
            return 0;
        }
        case WM_CLOSE:
            st->cfg->confirmed = false;
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool gui_show_pack_dialog(HWND owner, const char **in_paths, size_t n_paths, gui_pack_cfg_t *cfg) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = pack_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramPackDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    pack_dlg_state_t st;
    memset(&st, 0, sizeof(st));
    st.cfg = cfg;
    st.in_paths = in_paths;
    st.n_paths = n_paths;
    if (n_paths == 1) {
        wchar_t wb[256];
        gui_a2w(kram_get_basename(in_paths[0]), wb, 256);
        swprintf(st.src_summary, 256, L"Source: %s", wb);
    } else {
        swprintf(st.src_summary, 256, L"Source: %zu selected files / folders", n_paths);
    }

    RECT wr = { 0, 0, gui_dpi(560), gui_dpi(456) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramPackDlg", L"KRAM - Add to Archive",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    run_modal_loop(hwnd, owner, &st.done);
    return cfg->confirmed;
}

/* ============================================================================
 * 2. Extract To Dialog
 * ============================================================================ */
enum {
    ID_EXT_DIR = 1101, ID_EXT_BROWSE, ID_EXT_SUB, ID_EXT_OPEN, ID_EXT_OK, ID_EXT_CANCEL
};

typedef struct {
    gui_extract_cfg_t *cfg;
    const char *archive_path;
    HWND h_dir;
    bool done;
} ext_dlg_state_t;

static LRESULT CALLBACK ext_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ext_dlg_state_t *st = (ext_dlg_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            st = (ext_dlg_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);

            HWND ht = make_label(hwnd, L"Extract Archive", 52, 14, 448, 24, true);
            SendMessageW(ht, WM_SETFONT, (WPARAM)g_theme.font_ui_title, TRUE);

            wchar_t wname[256], wsub[320];
            gui_a2w(kram_get_basename(st->archive_path), wname, 256);
            swprintf(wsub, 320, L"Archive: %s", wname);
            make_label(hwnd, wsub, 52, 40, 448, 20, false);

            make_label(hwnd, L"Destination Folder", 20, 74, 240, 18, true);
            wchar_t wdir[MAX_PATH * 2];
            gui_a2w(st->cfg->out_dir, wdir, MAX_PATH * 2);
            st->h_dir = make_edit(hwnd, ID_EXT_DIR, wdir, 20, 96, 386, 28, 0);
            make_btn(hwnd, ID_EXT_BROWSE, L"Browse...", 414, 96, 86, 28);

            make_btn(hwnd, ID_EXT_SUB,  L"", 20, 140, 480, 30);
            make_btn(hwnd, ID_EXT_OPEN, L"", 20, 178, 480, 30);

            make_btn(hwnd, ID_EXT_CANCEL, L"Cancel",  296, 226, 96, 34);
            make_btn(hwnd, ID_EXT_OK,     L"Extract", 400, 226, 100, 34);
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            gui_draw_vector_icon(hdc, gui_dpi(33), gui_dpi(32), gui_dpi(24), VICON_EXTRACT, g_theme.success);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORBTN:
            return handle_common_ctlcolor(msg, (HDC)wp);
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            int id = (int)dis->CtlID;
            if (id == ID_EXT_OK) gui_draw_button(dis, true, false);
            else if (id == ID_EXT_CANCEL || id == ID_EXT_BROWSE) gui_draw_button(dis, false, false);
            else if (id == ID_EXT_SUB || id == ID_EXT_OPEN) {
                bool chk = (id == ID_EXT_SUB) ? st->cfg->create_subfolder : st->cfg->open_after;
                const wchar_t *lbl = (id == ID_EXT_SUB) ?
                    L"Extract into a subfolder named after the archive" :
                    L"Open destination folder in Explorer when finished";
                HDC hdc = dis->hDC;
                RECT rc = dis->rcItem;
                FillRect(hdc, &rc, g_theme.br_window);
                int bsz = gui_dpi(18);
                int by = (rc.top + rc.bottom - bsz) / 2;
                RECT box = { rc.left, by, rc.left + bsz, by + bsz };
                gui_fill_round_rect(hdc, &box, gui_dpi(5), chk ? g_theme.accent : g_theme.bg_input,
                                    chk ? g_theme.accent : g_theme.border_strong);
                if (chk) {
                    gui_draw_vector_icon(hdc, (box.left + box.right) / 2, (box.top + box.bottom) / 2,
                                         gui_dpi(13), VICON_CHECK, RGB(255, 255, 255));
                }
                RECT tr = { box.right + gui_dpi(10), rc.top, rc.right, rc.bottom };
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, g_theme.text_primary);
                HGDIOBJ of = SelectObject(hdc, g_theme.font_ui);
                DrawTextW(hdc, lbl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                SelectObject(hdc, of);
            }
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_EXT_SUB) { st->cfg->create_subfolder = !st->cfg->create_subfolder; InvalidateRect(GetDlgItem(hwnd, ID_EXT_SUB), NULL, TRUE); }
            else if (id == ID_EXT_OPEN) { st->cfg->open_after = !st->cfg->open_after; InvalidateRect(GetDlgItem(hwnd, ID_EXT_OPEN), NULL, TRUE); }
            else if (id == ID_EXT_BROWSE) {
                char dir[MAX_PATH * 2];
                if (gui_browse_folder(hwnd, L"Select Extraction Destination", dir, sizeof(dir))) {
                    wchar_t wdir[MAX_PATH * 2];
                    gui_a2w(dir, wdir, MAX_PATH * 2);
                    SetWindowTextW(st->h_dir, wdir);
                }
            } else if (id == ID_EXT_OK) {
                wchar_t wdir[MAX_PATH * 2];
                GetWindowTextW(st->h_dir, wdir, MAX_PATH * 2);
                gui_w2a(wdir, st->cfg->out_dir, sizeof(st->cfg->out_dir));
                st->cfg->confirmed = (st->cfg->out_dir[0] != '\0');
                st->done = true;
            } else if (id == ID_EXT_CANCEL) {
                st->cfg->confirmed = false;
                st->done = true;
            }
            return 0;
        }
        case WM_CLOSE:
            st->cfg->confirmed = false;
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool gui_show_extract_dialog(HWND owner, const char *archive_path, gui_extract_cfg_t *cfg) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = ext_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramExtractDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    ext_dlg_state_t st = { cfg, archive_path, NULL, false };
    RECT wr = { 0, 0, gui_dpi(520), gui_dpi(276) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramExtractDlg", L"KRAM - Extract Files",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    run_modal_loop(hwnd, owner, &st.done);
    return cfg->confirmed;
}

/* ============================================================================
 * 3. Convert Archive Dialog
 * ============================================================================ */
enum {
    ID_CONV_PATH = 1201, ID_CONV_BROWSE,
    ID_CONV_KRM, ID_CONV_ZIP, ID_CONV_RAR, ID_CONV_ARJ,
    ID_CONV_FAST, ID_CONV_BAL, ID_CONV_MAX,
    ID_CONV_OK, ID_CONV_CANCEL
};

typedef struct {
    gui_convert_cfg_t *cfg;
    const char *src_archive;
    HWND h_path;
    bool done;
} conv_dlg_state_t;

static void conv_update_ext(conv_dlg_state_t *st) {
    wchar_t cur[MAX_PATH * 2];
    GetWindowTextW(st->h_path, cur, MAX_PATH * 2);
    const wchar_t *ext = (st->cfg->fmt == ARC_FMT_ZIP) ? L".zip" :
                         (st->cfg->fmt == ARC_FMT_RAR) ? L".rar" :
                         (st->cfg->fmt == ARC_FMT_ARJ) ? L".arj" : gui_kram_ext_w();
    wchar_t *dot = wcsrchr(cur, L'.');
    wchar_t *sl = wcsrchr(cur, L'\\');
    if (dot && (!sl || dot > sl)) *dot = 0;
    wcscat(cur, ext);
    SetWindowTextW(st->h_path, cur);
}

static LRESULT CALLBACK conv_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    conv_dlg_state_t *st = (conv_dlg_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            st = (conv_dlg_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);

            HWND ht = make_label(hwnd, L"Convert / Shrink Archive", 52, 14, 448, 24, true);
            SendMessageW(ht, WM_SETFONT, (WPARAM)g_theme.font_ui_title, TRUE);
            wchar_t wn[256], ws[320];
            gui_a2w(kram_get_basename(st->src_archive), wn, 256);
            swprintf(ws, 320, L"Source: %s", wn);
            make_label(hwnd, ws, 52, 40, 448, 20, false);

            make_label(hwnd, L"Target Format", 20, 74, 200, 18, true);
            wchar_t kram_lbl[32];
            swprintf(kram_lbl, 32, L"KRAM (%s)", gui_kram_ext_w());
            make_btn(hwnd, ID_CONV_KRM, kram_lbl,       20,  96, 114, 34);
            make_btn(hwnd, ID_CONV_ZIP, L"ZIP (.zip)",  142, 96, 114, 34);
            make_btn(hwnd, ID_CONV_RAR, L"RAR5 (.rar)", 264, 96, 114, 34);
            make_btn(hwnd, ID_CONV_ARJ, L"ARJ (.arj)",  386, 96, 114, 34);

            make_label(hwnd, L"Compression Mode", 20, 142, 200, 18, true);
            make_btn(hwnd, ID_CONV_FAST, L"Fast",     20,  164, 154, 32);
            make_btn(hwnd, ID_CONV_BAL,  L"Balanced", 183, 164, 154, 32);
            make_btn(hwnd, ID_CONV_MAX,  L"Max",      346, 164, 154, 32);

            make_label(hwnd, L"Output Path", 20, 208, 200, 18, true);
            wchar_t wo[MAX_PATH * 2];
            gui_a2w(st->cfg->out_path, wo, MAX_PATH * 2);
            st->h_path = make_edit(hwnd, ID_CONV_PATH, wo, 20, 230, 386, 28, 0);
            make_btn(hwnd, ID_CONV_BROWSE, L"Browse...", 414, 230, 86, 28);

            make_btn(hwnd, ID_CONV_CANCEL, L"Cancel",  296, 278, 96, 34);
            make_btn(hwnd, ID_CONV_OK,     L"Convert", 400, 278, 100, 34);
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            gui_draw_vector_icon(hdc, gui_dpi(33), gui_dpi(32), gui_dpi(24), VICON_CONVERT, g_theme.badge_krm);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORBTN:
            return handle_common_ctlcolor(msg, (HDC)wp);
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            int id = (int)dis->CtlID;
            if (id == ID_CONV_OK) gui_draw_button(dis, true, false);
            else if (id == ID_CONV_CANCEL || id == ID_CONV_BROWSE) gui_draw_button(dis, false, false);
            else if (id == ID_CONV_KRM) draw_seg_button_icon(dis, st->cfg->fmt == ARC_FMT_KRM, g_theme.badge_krm, VICON_ARCHIVE);
            else if (id == ID_CONV_ZIP) draw_seg_button_icon(dis, st->cfg->fmt == ARC_FMT_ZIP, g_theme.badge_zip, VICON_ARCHIVE);
            else if (id == ID_CONV_RAR) draw_seg_button_icon(dis, st->cfg->fmt == ARC_FMT_RAR, g_theme.badge_rar, VICON_ARCHIVE);
            else if (id == ID_CONV_ARJ) draw_seg_button_icon(dis, st->cfg->fmt == ARC_FMT_ARJ, g_theme.badge_arj, VICON_ARCHIVE);
            else if (id == ID_CONV_FAST) draw_seg_button(dis, st->cfg->mode == MODE_FAST, g_theme.accent);
            else if (id == ID_CONV_BAL)  draw_seg_button(dis, st->cfg->mode == MODE_BALANCED, g_theme.accent);
            else if (id == ID_CONV_MAX)  draw_seg_button(dis, st->cfg->mode == MODE_MAX, g_theme.accent);
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_CONV_KRM) { st->cfg->fmt = ARC_FMT_KRM; conv_update_ext(st); InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_CONV_ZIP) { st->cfg->fmt = ARC_FMT_ZIP; conv_update_ext(st); InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_CONV_RAR) { st->cfg->fmt = ARC_FMT_RAR; conv_update_ext(st); InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_CONV_ARJ) { st->cfg->fmt = ARC_FMT_ARJ; conv_update_ext(st); InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_CONV_FAST) { st->cfg->mode = MODE_FAST; InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_CONV_BAL)  { st->cfg->mode = MODE_BALANCED; InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_CONV_MAX)  { st->cfg->mode = MODE_MAX; InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_CONV_BROWSE) {
                wchar_t fbuf[MAX_PATH * 2];
                GetWindowTextW(st->h_path, fbuf, MAX_PATH * 2);
                OPENFILENAMEW ofn = {0};
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter = L"KRAM (*.kram;*.krm)\0*.kram;*.krm\0ZIP (*.zip)\0*.zip\0RAR5 (*.rar)\0*.rar\0ARJ (*.arj)\0*.arj\0";
                ofn.lpstrFile = fbuf;
                ofn.nMaxFile = MAX_PATH * 2;
                ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
                if (GetSaveFileNameW(&ofn)) SetWindowTextW(st->h_path, fbuf);
            } else if (id == ID_CONV_OK) {
                wchar_t wo[MAX_PATH * 2];
                GetWindowTextW(st->h_path, wo, MAX_PATH * 2);
                gui_w2a(wo, st->cfg->out_path, sizeof(st->cfg->out_path));
                st->cfg->confirmed = (st->cfg->out_path[0] != '\0');
                st->done = true;
            } else if (id == ID_CONV_CANCEL) {
                st->cfg->confirmed = false;
                st->done = true;
            }
            return 0;
        }
        case WM_CLOSE:
            st->cfg->confirmed = false;
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool gui_show_convert_dialog(HWND owner, const char *archive_path, gui_convert_cfg_t *cfg) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = conv_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramConvertDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    conv_dlg_state_t st = { cfg, archive_path, NULL, false };
    RECT wr = { 0, 0, gui_dpi(520), gui_dpi(328) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramConvertDlg", L"KRAM - Convert Archive",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    run_modal_loop(hwnd, owner, &st.done);
    return cfg->confirmed;
}

/* ============================================================================
 * 4. Threaded Progress & Result Dialog
 * ============================================================================ */
#define WM_KRAM_OP_DONE (WM_APP + 10)
enum { ID_PROG_OPEN = 1301, ID_PROG_CLOSE };

typedef struct {
    gui_op_task_t *task;
    HWND hwnd;
    HWND h_open, h_close;
    double start_sec;
    int anim_tick;
    volatile LONG pct_x100; /* -1 = indeterminate, 0..10000 = 0.00%..100.00% */
    CRITICAL_SECTION stage_cs;
    char stage_text[128];
    bool finished;
    bool done;
} prog_dlg_state_t;

static void gui_pack_progress_cb(double fraction, const char *stage, void *ctx) {
    prog_dlg_state_t *st = (prog_dlg_state_t *)ctx;
    if (!st) return;
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    LONG next_v = (LONG)(fraction * 10000.0 + 0.5);
    if (next_v > 10000) next_v = 10000;
    for (;;) {
        LONG cur = st->pct_x100;
        if (next_v <= cur) break;
        if (InterlockedCompareExchange(&st->pct_x100, next_v, cur) == cur) break;
    }
    if (stage && stage[0]) {
        EnterCriticalSection(&st->stage_cs);
        snprintf(st->stage_text, sizeof(st->stage_text), "%s", stage);
        LeaveCriticalSection(&st->stage_cs);
    }
}

static DWORD WINAPI prog_worker_thread(LPVOID arg) {
    prog_dlg_state_t *st = (prog_dlg_state_t *)arg;
    gui_op_task_t *t = st->task;
    t->ok = false;

    if (t->kind == OP_PACK_MULTI) {
        kram_pack_stats_t ps = {0};
        kram_progress_set(gui_pack_progress_cb, st);
        t->ok = kram_arc_pack_multi(t->in_paths, t->n_in_paths, t->out_path, t->fmt, t->mode, &t->nopts, &ps, true);
        kram_progress_set(NULL, NULL);
        if (t->ok) {
            InterlockedExchange(&st->pct_x100, 10000);
            double r_mb = (double)ps.total_raw_bytes / 1048576.0;
            double a_mb = (double)ps.archive_bytes / 1048576.0;
            double saved = ps.total_raw_bytes ? (100.0 * (1.0 - (double)ps.archive_bytes / (double)ps.total_raw_bytes)) : 0.0;
            snprintf(t->summary, sizeof(t->summary),
                     "Packed %zu file(s): %.2f MB -> %.2f MB (%.1f%% smaller) in %.2fs (%.1f MB/s)",
                     ps.file_count, r_mb, a_mb, saved, ps.elapsed_sec,
                     ps.elapsed_sec > 0 ? r_mb / ps.elapsed_sec : 0.0);
        } else {
            snprintf(t->summary, sizeof(t->summary), "Failed to create archive: %s", t->out_path);
        }
    } else if (t->kind == OP_UNPACK) {
        kram_unpack_stats_t us = {0};
        t->ok = kram_arc_unpack(t->archive_path, t->out_path, &us, true);
        if (t->ok) {
            double r_mb = (double)us.total_raw_bytes / 1048576.0;
            snprintf(t->summary, sizeof(t->summary),
                     "Extracted %zu/%zu file(s) (%.2f MB) in %.2fs (%.1f MB/s) - 100%% Checksum Verified",
                     us.verified_ok, us.file_count, r_mb, us.elapsed_sec,
                     us.elapsed_sec > 0 ? r_mb / us.elapsed_sec : 0.0);
        } else {
            snprintf(t->summary, sizeof(t->summary), "Extraction failed or checksum mismatch on %s", t->archive_path);
        }
    } else if (t->kind == OP_VERIFY) {
        kram_unpack_stats_t us = {0};
        t->ok = kram_arc_unpack(t->archive_path, NULL, &us, true);
        if (t->ok) {
            double r_mb = (double)us.total_raw_bytes / 1048576.0;
            snprintf(t->summary, sizeof(t->summary),
                     "Integrity PASS: %zu/%zu file(s) (%.2f MB) bit-exact in %.2fs (%.1f MB/s)",
                     us.verified_ok, us.file_count, r_mb, us.elapsed_sec,
                     us.elapsed_sec > 0 ? r_mb / us.elapsed_sec : 0.0);
        } else {
            snprintf(t->summary, sizeof(t->summary), "Integrity FAILED on %s", t->archive_path);
        }
    } else if (t->kind == OP_CONVERT) {
        double t0 = kram_now_sec();
        WIN32_FILE_ATTRIBUTE_DATA fa_in = {0}, fa_out = {0};
        GetFileAttributesExA(t->archive_path, GetFileExInfoStandard, &fa_in);
        uint64_t sz_in = ((uint64_t)fa_in.nFileSizeHigh << 32) | fa_in.nFileSizeLow;
        t->ok = kram_arc_convert(t->archive_path, t->out_path, t->fmt, t->mode, &t->nopts);
        double dt = kram_now_sec() - t0;
        if (t->ok) {
            GetFileAttributesExA(t->out_path, GetFileExInfoStandard, &fa_out);
            uint64_t sz_out = ((uint64_t)fa_out.nFileSizeHigh << 32) | fa_out.nFileSizeLow;
            double diff = sz_in ? (100.0 * (1.0 - (double)sz_out / (double)sz_in)) : 0.0;
            snprintf(t->summary, sizeof(t->summary),
                     "Converted: %.2f MB -> %.2f MB (%+.1f%% saved) in %.2fs",
                     (double)sz_in / 1048576.0, (double)sz_out / 1048576.0, diff, dt);
        } else {
            snprintf(t->summary, sizeof(t->summary), "Archive conversion failed.");
        }
    }

    PostMessageW(st->hwnd, WM_KRAM_OP_DONE, 0, 0);
    return 0;
}

static LRESULT CALLBACK prog_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    prog_dlg_state_t *st = (prog_dlg_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            st = (prog_dlg_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            st->hwnd = hwnd;
            st->start_sec = kram_now_sec();
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);

            st->h_open = make_btn(hwnd, ID_PROG_OPEN, L"Open Location", 268, 152, 118, 32);
            st->h_close = make_btn(hwnd, ID_PROG_CLOSE, L"Close", 394, 152, 92, 32);
            EnableWindow(st->h_open, FALSE);
            EnableWindow(st->h_close, FALSE);

            SetTimer(hwnd, 1, 30, NULL);
            HANDLE ht = CreateThread(NULL, 0, prog_worker_thread, st, 0, NULL);
            if (ht) CloseHandle(ht);
            return 0;
        }
        case WM_TIMER:
            st->anim_tick++;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_KRAM_OP_DONE: {
            KillTimer(hwnd, 1);
            st->finished = true;
            EnableWindow(st->h_close, TRUE);
            if (st->task->ok && st->task->kind != OP_VERIFY && st->task->out_path[0]) {
                EnableWindow(st->h_open, TRUE);
                if (st->task->open_dest_after && st->task->kind == OP_UNPACK) {
                    ShellExecuteA(NULL, "open", st->task->out_path, NULL, NULL, SW_SHOWNORMAL);
                }
            }
            SetFocus(st->h_close);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);
            HDC mem = CreateCompatibleDC(hdc);
            HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
            HGDIOBJ ob = SelectObject(mem, bmp);

            FillRect(mem, &rc, g_theme.br_window);
            SetBkMode(mem, TRANSPARENT);

            /* Heading + crisp status icon / animated spinner */
            const wchar_t *head = L"Working...";
            if (!st->finished) {
                if (st->task->kind == OP_PACK_MULTI) head = L"Compressing Archive...";
                else if (st->task->kind == OP_UNPACK) head = L"Extracting Archive...";
                else if (st->task->kind == OP_VERIFY) head = L"Verifying Archive Integrity...";
                else head = L"Converting Archive...";
                gui_draw_spinner(mem, gui_dpi(32), gui_dpi(29), gui_dpi(22),
                                 (float)((st->anim_tick * 12) % 360), g_theme.accent);
            } else {
                head = st->task->ok ? L"Operation Complete" : L"Operation Failed";
                gui_draw_vector_icon(mem, gui_dpi(32), gui_dpi(29), gui_dpi(22),
                                     st->task->ok ? VICON_CHECK_CIRCLE : VICON_ERROR_CIRCLE,
                                     st->task->ok ? g_theme.success : g_theme.danger);
            }
            SetTextColor(mem, st->finished ? (st->task->ok ? g_theme.success : g_theme.danger) : g_theme.text_primary);
            HGDIOBJ of = SelectObject(mem, g_theme.font_ui_title);
            RECT hr = { gui_dpi(50), gui_dpi(16), rc.right - gui_dpi(20), gui_dpi(42) };
            DrawTextW(mem, head, -1, &hr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            /* Target path subtitle */
            wchar_t wsub[MAX_PATH * 2];
            const char *disp = (st->task->kind == OP_VERIFY) ? st->task->archive_path : st->task->out_path;
            gui_a2w(disp, wsub, MAX_PATH * 2);
            SelectObject(mem, g_theme.font_ui_small);
            SetTextColor(mem, g_theme.text_secondary);
            RECT sr = { gui_dpi(20), gui_dpi(46), rc.right - gui_dpi(20), gui_dpi(66) };
            DrawTextW(mem, wsub, -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);

            /* Progress bar track + percentage complete */
            LONG p100 = InterlockedCompareExchange(&st->pct_x100, 0, 0);
            bool has_pct = (p100 >= 0);

            if (has_pct || (st->finished && st->task->ok)) {
                double pct = 0.0;
                if (st->finished) {
                    pct = st->task->ok ? 100.0 : (double)p100 / 100.0;
                } else {
                    pct = (double)p100 / 100.0;
                }
                if (pct < 0.0) pct = 0.0;
                if (pct > 100.0) pct = 100.0;
                int pct_int = st->finished ? (st->task->ok ? 100 : (int)(pct + 0.5)) : (int)pct;
                if (!st->finished && pct_int > 99) pct_int = 99;

                RECT bar = { gui_dpi(20), gui_dpi(76), rc.right - gui_dpi(72), gui_dpi(94) };
                gui_fill_round_rect(mem, &bar, gui_dpi(7), g_theme.bg_elevated, g_theme.border);

                int bw = bar.right - bar.left - 4;
                int fill_w = (st->finished && st->task->ok) ? bw : (int)((double)bw * (pct / 100.0) + 0.5);
                if (fill_w > bw) fill_w = bw;
                if (fill_w > 0 || (pct > 0.0 && bw > 0)) {
                    int min_w = gui_dpi(8);
                    if (fill_w < min_w) fill_w = (min_w < bw) ? min_w : bw;
                    RECT fill = { bar.left + 2, bar.top + 2, bar.left + 2 + fill_w, bar.bottom - 2 };
                    COLORREF col = st->finished ? (st->task->ok ? g_theme.success : g_theme.danger) : g_theme.accent;
                    gui_fill_round_rect(mem, &fill, gui_dpi(6), col, CLR_NONE);
                }

                wchar_t pctbuf[32];
                swprintf(pctbuf, 32, L"%d%%", pct_int);
                SelectObject(mem, g_theme.font_ui_bold);
                SetTextColor(mem, st->finished ? (st->task->ok ? g_theme.success : g_theme.danger) : g_theme.text_primary);
                RECT pct_rc = { rc.right - gui_dpi(66), gui_dpi(72), rc.right - gui_dpi(20), gui_dpi(98) };
                DrawTextW(mem, pctbuf, -1, &pct_rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            } else {
                RECT bar = { gui_dpi(20), gui_dpi(76), rc.right - gui_dpi(20), gui_dpi(94) };
                gui_fill_round_rect(mem, &bar, gui_dpi(7), g_theme.bg_elevated, g_theme.border);
                if (!st->finished) {
                    int bw = bar.right - bar.left - 4;
                    int seg = bw / 3;
                    int pos = (st->anim_tick * gui_dpi(10)) % (bw + seg) - seg;
                    RECT fill = { bar.left + 2 + (pos < 0 ? 0 : pos), bar.top + 2,
                                  bar.left + 2 + ((pos + seg > bw) ? bw : pos + seg), bar.bottom - 2 };
                    if (fill.right > fill.left) {
                        gui_fill_round_rect(mem, &fill, gui_dpi(6), g_theme.accent, CLR_NONE);
                    }
                } else {
                    RECT fill = { bar.left + 2, bar.top + 2, bar.right - 2, bar.bottom - 2 };
                    gui_fill_round_rect(mem, &fill, gui_dpi(6), g_theme.danger, CLR_NONE);
                }
            }

            /* Status / summary text */
            wchar_t msgbuf[512];
            if (!st->finished) {
                double el = kram_now_sec() - st->start_sec;
                if (has_pct) {
                    char stage_copy[128];
                    EnterCriticalSection(&st->stage_cs);
                    snprintf(stage_copy, sizeof(stage_copy), "%s", st->stage_text);
                    LeaveCriticalSection(&st->stage_cs);
                    wchar_t wstage[128];
                    gui_a2w(stage_copy[0] ? stage_copy : "Compressing archive...", wstage, 128);
                    swprintf(msgbuf, 512, L"%ls  Elapsed: %.1fs", wstage, el);
                } else {
                    swprintf(msgbuf, 512, L"Running multi-threaded compression engine...  Elapsed: %.1fs", el);
                }
            } else {
                gui_a2w(st->task->summary, msgbuf, 512);
            }
            SelectObject(mem, g_theme.font_ui);
            SetTextColor(mem, g_theme.text_primary);
            RECT mr = { gui_dpi(20), gui_dpi(104), rc.right - gui_dpi(20), gui_dpi(144) };
            DrawTextW(mem, msgbuf, -1, &mr, DT_LEFT | DT_WORDBREAK);

            SelectObject(mem, of);
            BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, ob);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            gui_draw_button(dis, dis->CtlID == ID_PROG_CLOSE, false);
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_PROG_CLOSE && st->finished) {
                st->done = true;
            } else if (id == ID_PROG_OPEN && st->finished) {
                if (st->task->kind == OP_UNPACK) {
                    ShellExecuteA(NULL, "open", st->task->out_path, NULL, NULL, SW_SHOWNORMAL);
                } else {
                    char param[MAX_PATH * 2 + 16];
                    snprintf(param, sizeof(param), "/select,\"%s\"", st->task->out_path);
                    ShellExecuteA(NULL, "open", "explorer.exe", param, NULL, SW_SHOWNORMAL);
                }
            }
            return 0;
        }
        case WM_CLOSE:
            if (st->finished) st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool gui_run_progress_dialog(HWND owner, gui_op_task_t *task) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = prog_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramProgressDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    prog_dlg_state_t st;
    memset(&st, 0, sizeof(st));
    st.task = task;
    st.pct_x100 = (task->kind == OP_PACK_MULTI) ? 0 : -1;
    InitializeCriticalSection(&st.stage_cs);
    snprintf(st.stage_text, sizeof(st.stage_text), "Preparing files...");
    RECT wr = { 0, 0, gui_dpi(506), gui_dpi(202) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramProgressDlg", L"KRAM",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    run_modal_loop(hwnd, owner, &st.done);
    DeleteCriticalSection(&st.stage_cs);
    return task->ok;
}

/* ============================================================================
 * 5. Quick Preview Viewer Dialog (Text / Hex Toggle, Full Theme Support)
 * ============================================================================ */
enum { ID_PV_TEXT = 1401, ID_PV_HEX, ID_PV_EDIT, ID_PV_CLOSE };

typedef struct {
    const char *title;
    const uint8_t *data;
    size_t len;
    bool hex_mode;
    HWND h_edit;
    bool done;
} pv_dlg_state_t;

static bool data_looks_binary(const uint8_t *d, size_t n) {
    size_t lim = (n > 4096) ? 4096 : n;
    size_t bad = 0;
    for (size_t i = 0; i < lim; i++) {
        if (d[i] == 0) return true;
        if (d[i] < 0x09 || (d[i] > 0x0D && d[i] < 0x20)) bad++;
    }
    return (lim > 0 && bad * 20 > lim);
}

static void pv_populate(pv_dlg_state_t *st) {
    kram_buf_t txt;
    buf_init_cap(&txt, 8192);
    if (!st->hex_mode) {
        size_t lim = (st->len > 262144) ? 262144 : st->len;
        for (size_t i = 0; i < lim; i++) {
            uint8_t c = st->data[i];
            if (c == '\n') {
                if (i == 0 || st->data[i - 1] != '\r') buf_push(&txt, '\r');
                buf_push(&txt, '\n');
            } else if (c == 0) {
                buf_push(&txt, '.');
            } else {
                buf_push(&txt, c);
            }
        }
        if (st->len > lim) {
            const char *note = "\r\n\r\n--- [Preview truncated at 256 KB] ---\r\n";
            buf_append(&txt, note, strlen(note));
        }
    } else {
        size_t lim = (st->len > 65536) ? 65536 : st->len;
        char line[128];
        for (size_t off = 0; off < lim; off += 16) {
            int p = snprintf(line, sizeof(line), "%08zX  ", off);
            for (size_t k = 0; k < 16; k++) {
                if (off + k < lim) p += snprintf(line + p, sizeof(line) - p, "%02X ", st->data[off + k]);
                else p += snprintf(line + p, sizeof(line) - p, "   ");
                if (k == 7) line[p++] = ' ';
            }
            line[p++] = ' '; line[p++] = '|';
            for (size_t k = 0; k < 16 && off + k < lim; k++) {
                uint8_t c = st->data[off + k];
                line[p++] = (c >= 32 && c < 127) ? (char)c : '.';
            }
            line[p++] = '|'; line[p++] = '\r'; line[p++] = '\n';
            buf_append(&txt, line, (size_t)p);
        }
        if (st->len > lim) {
            const char *note = "\r\n--- [Hex dump truncated at 64 KB] ---\r\n";
            buf_append(&txt, note, strlen(note));
        }
    }
    buf_push(&txt, 0);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)txt.data, -1, NULL, 0);
    wchar_t *wbuf = (wchar_t *)malloc((size_t)(wlen + 2) * sizeof(wchar_t));
    if (wbuf) {
        MultiByteToWideChar(CP_UTF8, 0, (const char *)txt.data, -1, wbuf, wlen + 1);
        SetWindowTextW(st->h_edit, wbuf);
        free(wbuf);
    }
    buf_free(&txt);
}

static LRESULT CALLBACK pv_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    pv_dlg_state_t *st = (pv_dlg_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            st = (pv_dlg_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);

            make_btn(hwnd, ID_PV_TEXT,  L"Text View", 14,  10, 96, 28);
            make_btn(hwnd, ID_PV_HEX,   L"Hex Dump",  116, 10, 96, 28);
            make_btn(hwnd, ID_PV_CLOSE, L"Close",     680, 10, 86, 28);

            st->h_edit = CreateWindowExW(0, L"EDIT", L"",
                                         WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | WS_HSCROLL |
                                         ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                                         0, 0, 100, 100, hwnd, (HMENU)(INT_PTR)ID_PV_EDIT, g_hinst, NULL);
            SendMessageW(st->h_edit, WM_SETFONT, (WPARAM)g_theme.font_mono, TRUE);
            gui_theme_apply_control(st->h_edit);
            pv_populate(st);
            return 0;
        }
        case WM_SIZE: {
            int cw = LOWORD(lp), ch = HIWORD(lp);
            int pad = gui_dpi(14);
            int top = gui_dpi(48);
            MoveWindow(GetDlgItem(hwnd, ID_PV_CLOSE), cw - pad - gui_dpi(86), gui_dpi(10), gui_dpi(86), gui_dpi(28), TRUE);
            MoveWindow(st->h_edit, pad, top, cw - pad * 2, ch - top - pad, TRUE);
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            HDC hdc = (HDC)wp;
            SetTextColor(hdc, g_theme.text_primary);
            SetBkColor(hdc, g_theme.bg_input);
            return (LRESULT)g_theme.br_input;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            if (dis->CtlID == ID_PV_TEXT) draw_seg_button(dis, !st->hex_mode, g_theme.accent);
            else if (dis->CtlID == ID_PV_HEX) draw_seg_button(dis, st->hex_mode, g_theme.accent);
            else gui_draw_button(dis, false, false);
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_PV_TEXT && st->hex_mode) { st->hex_mode = false; pv_populate(st); InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_PV_HEX && !st->hex_mode) { st->hex_mode = true; pv_populate(st); InvalidateRect(hwnd, NULL, TRUE); }
            else if (id == ID_PV_CLOSE) st->done = true;
            return 0;
        }
        case WM_CLOSE:
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void gui_show_preview_dialog(HWND owner, const char *title, const uint8_t *data, size_t len) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = pv_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramPreviewDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    pv_dlg_state_t st = { title, data, len, data_looks_binary(data, len), NULL, false };
    wchar_t wt[320], wname[256], wsz[64];
    gui_a2w(title, wname, 256);
    gui_format_size(len, wsz, 64);
    swprintf(wt, 320, L"KRAM Quick View - %s (%s)", wname, wsz);
    HWND hwnd = CreateWindowExW(0, L"KramPreviewDlg", wt,
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                                gui_dpi(800), gui_dpi(560),
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    run_modal_loop(hwnd, owner, &st.done);
}

/* ============================================================================
 * 6. Archive Info & Diagnostics Dialog
 * ============================================================================ */
enum { ID_INFO_CLOSE = 1501 };

typedef struct {
    const char *path;
    const kram_arc_listing_t *lst;
    bool done;
} info_dlg_state_t;

static LRESULT CALLBACK info_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    info_dlg_state_t *st = (info_dlg_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            st = (info_dlg_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);
            make_btn(hwnd, ID_INFO_CLOSE, L"Close", 448, 412, 92, 32);
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            const kram_arc_listing_t *l = st->lst;
            SetBkMode(hdc, TRANSPARENT);

            wchar_t wname[256], wfmt[64], wraw[64], warc[64], wdedup[64];
            gui_a2w(kram_get_basename(st->path), wname, 256);
            gui_a2w(l->format_detail, wfmt, 64);
            gui_format_size(l->total_raw_bytes, wraw, 64);
            gui_format_size(l->archive_bytes, warc, 64);
            gui_format_size(l->dedup_saved_bytes, wdedup, 64);

            COLORREF bcol = (l->fmt == ARC_FMT_KRM) ? g_theme.badge_krm :
                            (l->fmt == ARC_FMT_ZIP) ? g_theme.badge_zip :
                            (l->fmt == ARC_FMT_RAR) ? g_theme.badge_rar : g_theme.badge_arj;
            gui_draw_vector_icon(hdc, gui_dpi(32), gui_dpi(29), gui_dpi(22), VICON_ARCHIVE, bcol);

            HGDIOBJ of = SelectObject(hdc, g_theme.font_ui_title);
            SetTextColor(hdc, g_theme.text_primary);
            RECT tr = { gui_dpi(50), gui_dpi(16), gui_dpi(424), gui_dpi(42) };
            DrawTextW(hdc, wname, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            RECT pill = { gui_dpi(435), gui_dpi(18), gui_dpi(540), gui_dpi(40) };
            gui_draw_pill(hdc, &pill, wfmt, bcol, RGB(255, 255, 255));

            /* Summary metrics card */
            RECT card = { gui_dpi(20), gui_dpi(54), gui_dpi(540), gui_dpi(166) };
            gui_fill_round_rect(hdc, &card, gui_dpi(8), g_theme.bg_elevated, g_theme.border);

            double ratio = l->total_raw_bytes ? (100.0 * (double)l->archive_bytes / (double)l->total_raw_bytes) : 0.0;
            double saved = 100.0 - ratio;
            wchar_t stat[256];
            swprintf(stat, 256, L"Files: %zu   |   Raw: %s   |   Archive: %s   |   Ratio: %.2f%% (%.1f%% saved)",
                     l->n_entries, wraw, warc, ratio, saved);
            SelectObject(hdc, g_theme.font_ui_bold);
            SetTextColor(hdc, g_theme.text_primary);
            RECT sr = { card.left + gui_dpi(14), card.top + gui_dpi(14), card.right - gui_dpi(14), card.top + gui_dpi(36) };
            DrawTextW(hdc, stat, -1, &sr, DT_LEFT | DT_SINGLELINE);

            /* Visual bar */
            RECT bar = { card.left + gui_dpi(14), card.top + gui_dpi(46), card.right - gui_dpi(14), card.top + gui_dpi(66) };
            gui_fill_round_rect(hdc, &bar, gui_dpi(6), g_theme.bg_input, g_theme.border);
            int bw = bar.right - bar.left - 4;
            int fw = (int)(bw * (ratio > 100.0 ? 1.0 : (ratio < 0.0 ? 0.0 : ratio / 100.0)));
            if (fw < gui_dpi(6)) fw = gui_dpi(6);
            RECT bf = { bar.left + 2, bar.top + 2, bar.left + 2 + fw, bar.bottom - 2 };
            gui_fill_round_rect(hdc, &bf, gui_dpi(5), saved >= 60.0 ? g_theme.success : (saved >= 30.0 ? g_theme.info : g_theme.warning), CLR_NONE);

            swprintf(stat, 256, L"Cross-file FastCDC/BLAKE3 Deduplication Saved: %s", wdedup);
            SelectObject(hdc, g_theme.font_ui_small);
            SetTextColor(hdc, g_theme.text_secondary);
            RECT dr = { card.left + gui_dpi(14), card.top + gui_dpi(78), card.right - gui_dpi(14), card.top + gui_dpi(98) };
            DrawTextW(hdc, stat, -1, &dr, DT_LEFT | DT_SINGLELINE);

            /* Semantic Bucket Breakdown (for KRAM) or top files */
            SelectObject(hdc, g_theme.font_ui_bold);
            SetTextColor(hdc, g_theme.text_primary);
            RECT bh = { gui_dpi(20), gui_dpi(180), gui_dpi(540), gui_dpi(202) };
            DrawTextW(hdc, l->n_buckets > 0 ? L"KRAM Semantic Bucket Breakdown" : L"Largest Entries in Archive", -1, &bh, DT_LEFT | DT_SINGLELINE);

            int y = gui_dpi(208);
            SelectObject(hdc, g_theme.font_ui_small);
            if (l->n_buckets > 0) {
                size_t show = (l->n_buckets > 7) ? 7 : l->n_buckets;
                for (size_t i = 0; i < show; i++) {
                    const kram_list_bucket_t *b = &l->buckets[i];
                    wchar_t wsc[32], wcd[24], wrs[32], wcs[32], line[160];
                    gui_a2w(b->sclass, wsc, 32);
                    gui_a2w(b->codec, wcd, 24);
                    gui_format_size(b->raw_size, wrs, 32);
                    gui_format_size(b->comp_size, wcs, 32);
                    double br = b->raw_size ? (100.0 * (double)b->comp_size / (double)b->raw_size) : 0.0;
                    swprintf(line, 160, L"%-16s  [%-9s]   %s -> %s (%.1f%%)", wsc, wcd, wrs, wcs, br);
                    SetTextColor(hdc, g_theme.text_primary);
                    RECT lr = { gui_dpi(20), y, gui_dpi(380), y + gui_dpi(22) };
                    DrawTextW(hdc, line, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

                    RECT mb = { gui_dpi(390), y + gui_dpi(5), gui_dpi(540), y + gui_dpi(17) };
                    gui_fill_round_rect(hdc, &mb, gui_dpi(4), g_theme.bg_elevated, g_theme.border);
                    int mw = (int)((mb.right - mb.left - 2) * (br > 100.0 ? 1.0 : br / 100.0));
                    if (mw > 2) {
                        RECT mf = { mb.left + 1, mb.top + 1, mb.left + 1 + mw, mb.bottom - 1 };
                        gui_fill_round_rect(hdc, &mf, gui_dpi(3), g_theme.accent, CLR_NONE);
                    }
                    y += gui_dpi(27);
                }
            } else {
                size_t show = (l->n_entries > 7) ? 7 : l->n_entries;
                for (size_t i = 0; i < show; i++) {
                    const kram_list_entry_t *e = &l->entries[i];
                    wchar_t wp2[128], wrs[32], wps[32], wm[32], line[256];
                    gui_a2w(kram_get_basename(e->path), wp2, 128);
                    gui_format_size(e->raw_size, wrs, 32);
                    gui_format_size(e->packed_size, wps, 32);
                    gui_a2w(e->method, wm, 32);
                    swprintf(line, 256, L"%s  [%s]  %s -> %s", wp2, wm, wrs, wps);
                    SetTextColor(hdc, g_theme.text_primary);
                    RECT lr = { gui_dpi(20), y, gui_dpi(540), y + gui_dpi(22) };
                    DrawTextW(hdc, line, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                    y += gui_dpi(26);
                }
            }

            SelectObject(hdc, of);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM:
            gui_draw_button((const DRAWITEMSTRUCT *)lp, true, false);
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(wp) == ID_INFO_CLOSE) st->done = true;
            return 0;
        case WM_CLOSE:
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void gui_show_info_dialog(HWND owner, const char *archive_path, const kram_arc_listing_t *lst) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = info_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramInfoDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    info_dlg_state_t st = { archive_path, lst, false };
    RECT wr = { 0, 0, gui_dpi(560), gui_dpi(460) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramInfoDlg", L"KRAM - Archive Information",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    run_modal_loop(hwnd, owner, &st.done);
}

/* ============================================================================
 * 7. Settings: Theme, Default Extension (.kram/.krm), Auto-Update & Shell Menus
 * ============================================================================ */
#define WM_KRAM_SET_UPD_MSG   (WM_APP + 21)
#define WM_KRAM_SET_SHELL_MSG (WM_APP + 22)

enum {
    ID_SET_TH_SYS = 1601, ID_SET_TH_LIGHT, ID_SET_TH_DARK,
    ID_SET_EXT_KRAM, ID_SET_EXT_KRM,
    ID_SET_UPD_ON, ID_SET_UPD_OFF, ID_SET_UPD_CHECK,
    ID_SET_KEEP_ASSOC, ID_SET_REG, ID_SET_DEF_APPS, ID_SET_UNREG, ID_SET_CLOSE
};

enum {
    SET_STATUS_INFO = 0,
    SET_STATUS_OK,
    SET_STATUS_WARN,
    SET_STATUS_ERR
};

typedef struct {
    int     status_kind;
    bool    finished;
    bool    launch_install;
    wchar_t version[64];
    wchar_t msg[320];
    wchar_t installer_path[MAX_PATH * 2];
} settings_upd_ev_t;

typedef struct {
    HWND dlg;
} settings_upd_job_t;

typedef struct {
    int     status_kind;
    wchar_t msg[320];
} settings_shell_ev_t;

typedef struct {
    HWND dlg;
    bool is_register;
    bool remove_assoc;
    bool had_menus;
} settings_shell_job_t;

typedef struct {
    HWND owner;
    void (*on_theme_changed)(HWND main_hwnd);
    HWND h_reg, h_def_apps, h_unreg, h_keep_assoc, h_upd_check;
    gui_shell_status_t shell_status;
    bool keep_krm_assoc;
    bool upd_busy;
    bool shell_busy;
    bool shell_busy_is_reg;
    wchar_t status_msg[320];
    int status_kind;
    bool done;
} settings_dlg_state_t;

static void post_upd_ev(HWND dlg, int kind, bool finished, bool launch,
                        const wchar_t *version, const wchar_t *msg, const wchar_t *inst_path) {
    settings_upd_ev_t *ev = (settings_upd_ev_t *)calloc(1, sizeof(settings_upd_ev_t));
    if (!ev) return;
    ev->status_kind = kind;
    ev->finished = finished;
    ev->launch_install = launch;
    if (version) wcsncpy(ev->version, version, 63);
    if (msg) wcsncpy(ev->msg, msg, 319);
    if (inst_path) wcsncpy(ev->installer_path, inst_path, MAX_PATH * 2 - 1);
    if (!IsWindow(dlg) || !PostMessageW(dlg, WM_KRAM_SET_UPD_MSG, 0, (LPARAM)ev)) {
        free(ev);
    }
}

static DWORD WINAPI settings_upd_worker(LPVOID arg) {
    settings_upd_job_t *job = (settings_upd_job_t *)arg;
    HWND dlg = job->dlg;
    free(job);

    gui_update_info_t info;
    if (!gui_updater_check(&info)) {
        wchar_t we[256], msg[320];
        gui_a2w(info.error[0] ? info.error : "Could not check GitHub for updates.", we, 256);
        swprintf(msg, 320, L"Update check failed: %s", we);
        post_upd_ev(dlg, SET_STATUS_WARN, true, false, NULL, msg, NULL);
        return 0;
    }

    if (!info.update_available) {
        wchar_t wcur[32], wlat[64], msg[320];
        gui_a2w(KRAM_APP_VERSION, wcur, 32);
        gui_a2w(info.latest_version, wlat, 64);
        swprintf(msg, 320, L"KRAM v%s is up to date (latest GitHub release: v%s).", wcur, wlat);
        post_upd_ev(dlg, SET_STATUS_OK, true, false, NULL, msg, NULL);
        return 0;
    }

    if (!info.has_installer_asset) {
        wchar_t wlat[64], msg[320];
        gui_a2w(info.latest_version, wlat, 64);
        swprintf(msg, 320, L"KRAM v%s is available on GitHub, but no Windows installer asset was attached.", wlat);
        post_upd_ev(dlg, SET_STATUS_WARN, true, false, wlat, msg, NULL);
        return 0;
    }

    wchar_t wlat[64], msg[320];
    gui_a2w(info.latest_version, wlat, 64);
    swprintf(msg, 320, L"New version KRAM v%s found! Downloading update from GitHub...", wlat);
    post_upd_ev(dlg, SET_STATUS_INFO, false, false, wlat, msg, NULL);

    wchar_t inst_path[MAX_PATH * 2] = {0};
    char dl_err[256] = {0};
    if (!gui_updater_download(&info, inst_path, MAX_PATH * 2, dl_err, sizeof(dl_err))) {
        wchar_t we[256];
        gui_a2w(dl_err[0] ? dl_err : "Download failed.", we, 256);
        swprintf(msg, 320, L"Failed downloading KRAM v%s: %s", wlat, we);
        post_upd_ev(dlg, SET_STATUS_ERR, true, false, wlat, msg, NULL);
        return 0;
    }

    swprintf(msg, 320, L"KRAM v%s is downloaded and ready to install.", wlat);
    post_upd_ev(dlg, SET_STATUS_OK, true, true, wlat, msg, inst_path);
    return 0;
}

static DWORD WINAPI settings_shell_worker(LPVOID arg) {
    settings_shell_job_t *job = (settings_shell_job_t *)arg;
    HWND dlg = job->dlg;
    bool is_reg = job->is_register;
    bool remove_assoc = job->remove_assoc;
    bool had_menus = job->had_menus;
    free(job);

    settings_shell_ev_t *ev = (settings_shell_ev_t *)calloc(1, sizeof(settings_shell_ev_t));
    if (!ev) return 0;

    char err[256] = {0};
    if (is_reg) {
        bool ok = gui_shell_register(err, sizeof(err));
        if (ok) {
            if (err[0]) {
                gui_a2w(err, ev->msg, 320);
                ev->status_kind = SET_STATUS_WARN;
            } else {
                gui_shell_status_t cur;
                gui_shell_get_status(&cur);
                wchar_t pending[96] = {0};
                if (!cur.krm_assoc) wcscat(pending, L".kram/.krm");
                if (!cur.zip_assoc) { if (pending[0]) wcscat(pending, L", "); wcscat(pending, L".zip"); }
                if (!cur.rar_assoc) { if (pending[0]) wcscat(pending, L", "); wcscat(pending, L".rar"); }
                if (!cur.arj_assoc) { if (pending[0]) wcscat(pending, L", "); wcscat(pending, L".arj"); }
                if (pending[0]) {
                    swprintf(ev->msg, 320,
                             L"Menus & associations registered. Click 'Default Apps...' to confirm %s in Windows Settings.",
                             pending);
                    ev->status_kind = SET_STATUS_INFO;
                } else {
                    wcscpy(ev->msg, L"Explorer context menus & archive associations (.kram/.krm/.zip/.rar/.arj) installed.");
                    ev->status_kind = SET_STATUS_OK;
                }
            }
        } else {
            gui_a2w(err[0] ? err : "Failed to install Windows Explorer context menus.", ev->msg, 320);
            ev->status_kind = SET_STATUS_ERR;
        }
    } else {
        bool ok = gui_shell_unregister_ex(remove_assoc, err, sizeof(err));
        if (ok) {
            if (!had_menus && remove_assoc) {
                wcscpy(ev->msg, L"Archive file associations removed.");
            } else if (remove_assoc) {
                wcscpy(ev->msg, L"Windows Explorer context menus & archive file associations removed.");
            } else {
                wcscpy(ev->msg, L"Windows Explorer context menus removed (file associations kept).");
            }
            ev->status_kind = SET_STATUS_OK;
        } else {
            gui_a2w(err[0] ? err : "Failed to remove Windows Explorer context menus.", ev->msg, 320);
            ev->status_kind = SET_STATUS_ERR;
        }
    }

    if (!IsWindow(dlg) || !PostMessageW(dlg, WM_KRAM_SET_SHELL_MSG, 0, (LPARAM)ev)) {
        free(ev);
    }
    return 0;
}

static void settings_sync_shell_ui(HWND hwnd, settings_dlg_state_t *st) {
    gui_shell_get_status(&st->shell_status);
    bool has_menus = st->shell_status.modern_menu || st->shell_status.classic_menu;
    bool has_assoc = st->shell_status.assoc_registered || st->shell_status.krm_assoc;
    bool fully_installed = st->shell_status.modern_menu && st->shell_status.classic_menu && st->shell_status.assoc_registered;
    bool can_remove = has_menus || (!st->keep_krm_assoc && has_assoc);

    if (st->h_reg) {
        SetWindowTextW(st->h_reg,
                       (st->shell_busy && st->shell_busy_is_reg) ? L"Installing..." :
                       fully_installed ? L"Reinstall Menus" : L"Install Menus");
        EnableWindow(st->h_reg, st->shell_busy ? FALSE : TRUE);
    }
    if (st->h_def_apps) {
        EnableWindow(st->h_def_apps, st->shell_busy ? FALSE : TRUE);
    }
    if (st->h_unreg) {
        SetWindowTextW(st->h_unreg,
                       (st->shell_busy && !st->shell_busy_is_reg) ? L"Removing..." :
                       (!has_menus && !st->keep_krm_assoc && has_assoc)
                           ? L"Remove Assoc"
                           : L"Remove Menus");
        EnableWindow(st->h_unreg, (!st->shell_busy && can_remove) ? TRUE : FALSE);
    }
    if (st->h_upd_check) {
        SetWindowTextW(st->h_upd_check, st->upd_busy ? L"Checking..." : L"Check for Updates");
        EnableWindow(st->h_upd_check, st->upd_busy ? FALSE : TRUE);
    }
    RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
    if (st->owner) InvalidateRect(st->owner, NULL, TRUE);
}

static void draw_status_chip(HDC hdc, const RECT *rc, const wchar_t *label, bool active) {
    gui_fill_round_rect(hdc, rc, gui_dpi(6), g_theme.bg_input, active ? g_theme.success : g_theme.border);
    int cy = (rc->top + rc->bottom) / 2;
    gui_draw_vector_icon(hdc, rc->left + gui_dpi(13), cy, gui_dpi(14),
                         active ? VICON_CHECK_CIRCLE : VICON_ERROR_CIRCLE,
                         active ? g_theme.success : g_theme.text_muted);
    RECT tr = { rc->left + gui_dpi(26), rc->top, rc->right - gui_dpi(6), rc->bottom };
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, active ? g_theme.text_primary : g_theme.text_muted);
    HGDIOBJ of = SelectObject(hdc, g_theme.font_ui_small);
    DrawTextW(hdc, label, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(hdc, of);
}

static LRESULT CALLBACK settings_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    settings_dlg_state_t *st = (settings_dlg_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            st = (settings_dlg_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);

            make_btn(hwnd, ID_SET_TH_SYS,   L"System (Auto)", 20,  70, 172, 34);
            make_btn(hwnd, ID_SET_TH_LIGHT, L"Light Mode",    204, 70, 172, 34);
            make_btn(hwnd, ID_SET_TH_DARK,  L"Dark Mode",     388, 70, 172, 34);

            make_btn(hwnd, ID_SET_EXT_KRAM, L".kram  (Default)", 20,  140, 264, 34);
            make_btn(hwnd, ID_SET_EXT_KRM,  L".krm  (Short)",    296, 140, 264, 34);

            make_btn(hwnd, ID_SET_UPD_ON,   L"On (Auto-Check)", 20,  210, 174, 34);
            make_btn(hwnd, ID_SET_UPD_OFF,  L"Off (Manual)",    204, 210, 152, 34);
            st->h_upd_check = make_btn(hwnd, ID_SET_UPD_CHECK, L"Check for Updates", 368, 210, 192, 34);

            st->h_keep_assoc = make_btn(hwnd, ID_SET_KEEP_ASSOC, L"", 20, 468, 540, 28);

            st->h_reg      = make_btn(hwnd, ID_SET_REG,      L"Install Menus",   20,  506, 164, 36);
            st->h_def_apps = make_btn(hwnd, ID_SET_DEF_APPS, L"Default Apps...", 192, 506, 126, 36);
            st->h_unreg    = make_btn(hwnd, ID_SET_UNREG,    L"Remove Menus",    326, 506, 144, 36);
            make_btn(hwnd, ID_SET_CLOSE, L"Done", 478, 506, 82, 36);

            settings_sync_shell_ui(hwnd, st);
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE && st && !st->shell_busy) {
                settings_sync_shell_ui(hwnd, st);
            }
            return 0;
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            SetBkMode(hdc, TRANSPARENT);

            gui_draw_vector_icon(hdc, gui_dpi(32), gui_dpi(28), gui_dpi(22), VICON_SETTINGS, g_theme.accent);
            HGDIOBJ of = SelectObject(hdc, g_theme.font_ui_title);
            SetTextColor(hdc, g_theme.text_primary);
            RECT r1 = { gui_dpi(50), gui_dpi(15), gui_dpi(460), gui_dpi(41) };
            DrawTextW(hdc, L"Settings", -1, &r1, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);

            wchar_t wver[32], wvp[40];
            gui_a2w(KRAM_APP_VERSION, wver, 32);
            swprintf(wvp, 40, L"v%s", wver);
            RECT vpill = { gui_dpi(486), gui_dpi(17), gui_dpi(560), gui_dpi(39) };
            gui_draw_pill(hdc, &vpill, wvp, g_theme.badge_krm, RGB(255, 255, 255));

            /* Section 1: Theme */
            SelectObject(hdc, g_theme.font_ui_bold);
            SetTextColor(hdc, g_theme.text_primary);
            RECT r2 = { gui_dpi(20), gui_dpi(48), gui_dpi(560), gui_dpi(66) };
            DrawTextW(hdc, L"Window Theme", -1, &r2, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);

            /* Section 2: Default Extension */
            RECT r_ext = { gui_dpi(20), gui_dpi(118), gui_dpi(310), gui_dpi(136) };
            DrawTextW(hdc, L"Default KRAM Archive Extension", -1, &r_ext, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(hdc, g_theme.font_ui_small);
            SetTextColor(hdc, g_theme.text_muted);
            RECT r_exth = { gui_dpi(310), gui_dpi(118), gui_dpi(560), gui_dpi(136) };
            DrawTextW(hdc, L"Used for new archives & Explorer menus", -1, &r_exth, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            /* Section 3: Auto-Update */
            SelectObject(hdc, g_theme.font_ui_bold);
            SetTextColor(hdc, g_theme.text_primary);
            RECT r_upd = { gui_dpi(20), gui_dpi(188), gui_dpi(560), gui_dpi(206) };
            DrawTextW(hdc, L"Automatic Updates  (github.com/bommerts/KRAM)", -1, &r_upd, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);

            /* Section 4: Explorer Context Menus */
            RECT r3 = { gui_dpi(20), gui_dpi(260), gui_dpi(390), gui_dpi(280) };
            DrawTextW(hdc, L"Windows Explorer Context Menus", -1, &r3, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);

            const gui_shell_status_t *sh = &st->shell_status;
            const wchar_t *pill_txt = (sh->modern_menu && sh->classic_menu) ? L"INSTALLED" :
                                      sh->modern_menu ? L"WIN11 ONLY" :
                                      sh->classic_menu ? L"CLASSIC ONLY" : L"NOT INSTALLED";
            COLORREF pill_col = (sh->modern_menu && sh->classic_menu) ? g_theme.success :
                                (sh->modern_menu || sh->classic_menu) ? g_theme.info : g_theme.warning;
            RECT pill = { gui_dpi(400), gui_dpi(258), gui_dpi(560), gui_dpi(280) };
            gui_draw_pill(hdc, &pill, pill_txt, pill_col, RGB(255, 255, 255));

            RECT card = { gui_dpi(20), gui_dpi(286), gui_dpi(560), gui_dpi(458) };
            gui_fill_round_rect(hdc, &card, gui_dpi(8), g_theme.bg_elevated, g_theme.border);

            /* Live component status chips (2 rows x 3 chips) */
            RECT c0 = { card.left + gui_dpi(12),  card.top + gui_dpi(10), card.left + gui_dpi(178), card.top + gui_dpi(36) };
            RECT c1 = { card.left + gui_dpi(187), card.top + gui_dpi(10), card.left + gui_dpi(353), card.top + gui_dpi(36) };
            RECT c2 = { card.left + gui_dpi(362), card.top + gui_dpi(10), card.left + gui_dpi(528), card.top + gui_dpi(36) };
            draw_status_chip(hdc, &c0, L"Win11 Top-Level", sh->modern_menu);
            draw_status_chip(hdc, &c1, L"Classic Menu",    sh->classic_menu);
            draw_status_chip(hdc, &c2, L".kram / .krm",    sh->krm_assoc);

            RECT c3 = { card.left + gui_dpi(12),  card.top + gui_dpi(42), card.left + gui_dpi(178), card.top + gui_dpi(68) };
            RECT c4 = { card.left + gui_dpi(187), card.top + gui_dpi(42), card.left + gui_dpi(353), card.top + gui_dpi(68) };
            RECT c5 = { card.left + gui_dpi(362), card.top + gui_dpi(42), card.left + gui_dpi(528), card.top + gui_dpi(68) };
            draw_status_chip(hdc, &c3, L".zip Default",    sh->zip_assoc);
            draw_status_chip(hdc, &c4, L".rar Default",    sh->rar_assoc);
            draw_status_chip(hdc, &c5, L".arj Default",    sh->arj_assoc);

            HPEN div_pen = CreatePen(PS_SOLID, 1, g_theme.border);
            HGDIOBJ op = SelectObject(hdc, div_pen);
            MoveToEx(hdc, card.left + gui_dpi(12), card.top + gui_dpi(78), NULL);
            LineTo(hdc, card.right - gui_dpi(12), card.top + gui_dpi(78));
            SelectObject(hdc, op);
            DeleteObject(div_pen);

            SelectObject(hdc, g_theme.font_ui_small);
            SetTextColor(hdc, g_theme.text_secondary);
            RECT cr = { card.left + gui_dpi(12), card.top + gui_dpi(86), card.right - gui_dpi(12), card.bottom - gui_dpi(8) };
            wchar_t desc[512];
            swprintf(desc, 512,
                L"\u2022 Right-click files or folders -> KRAM > Add to archive..., %s, .zip, .rar, .arj\n"
                L"\u2022 Registers .kram, .krm, .zip, .rar, and .arj per-user (no Admin elevation needed).\n"
                L"\u2022 Windows protects existing .zip/.rar defaults: click \"Default Apps...\" to confirm KRAM.\n"
                L"\u2022 Click \"Remove Menus\" below to cleanly unregister Explorer right-click entries.",
                gui_kram_ext_w());
            DrawTextW(hdc, desc, -1, &cr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

            if (st->status_msg[0]) {
                RECT sm = { gui_dpi(20), gui_dpi(552), gui_dpi(560), gui_dpi(598) };
                COLORREF sc = g_theme.info;
                if (st->status_kind == SET_STATUS_OK)        sc = g_theme.success;
                else if (st->status_kind == SET_STATUS_WARN) sc = g_theme.warning;
                else if (st->status_kind == SET_STATUS_ERR)  sc = g_theme.danger;
                SelectObject(hdc, g_theme.font_ui_small);
                SetTextColor(hdc, sc);
                DrawTextW(hdc, st->status_msg, -1, &sm, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            }

            SelectObject(hdc, of);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            int id = (int)dis->CtlID;
            if (id == ID_SET_TH_SYS)        draw_seg_button_icon(dis, g_theme_mode == GUI_THEME_SYSTEM, g_theme.accent, VICON_THEME);
            else if (id == ID_SET_TH_LIGHT) draw_seg_button_icon(dis, g_theme_mode == GUI_THEME_LIGHT,  g_theme.warning, VICON_THEME_LIGHT);
            else if (id == ID_SET_TH_DARK)  draw_seg_button_icon(dis, g_theme_mode == GUI_THEME_DARK,   g_theme.badge_krm, VICON_THEME_DARK);
            else if (id == ID_SET_EXT_KRAM) draw_seg_button_icon(dis, g_default_ext == GUI_EXT_KRAM,    g_theme.badge_krm, VICON_ARCHIVE);
            else if (id == ID_SET_EXT_KRM)  draw_seg_button_icon(dis, g_default_ext == GUI_EXT_KRM,     g_theme.badge_krm, VICON_ARCHIVE);
            else if (id == ID_SET_UPD_ON)   draw_seg_button_icon(dis, g_auto_update,                    g_theme.success, VICON_CHECK_CIRCLE);
            else if (id == ID_SET_UPD_OFF)  draw_seg_button(dis, !g_auto_update, g_theme.text_muted);
            else if (id == ID_SET_UPD_CHECK) gui_draw_button(dis, false, false);
            else if (id == ID_SET_KEEP_ASSOC) {
                HDC hdc = dis->hDC;
                RECT rc = dis->rcItem;
                FillRect(hdc, &rc, g_theme.br_window);
                int bsz = gui_dpi(18);
                int by = (rc.top + rc.bottom - bsz) / 2;
                RECT box = { rc.left, by, rc.left + bsz, by + bsz };
                gui_fill_round_rect(hdc, &box, gui_dpi(5),
                                    st->keep_krm_assoc ? g_theme.accent : g_theme.bg_input,
                                    st->keep_krm_assoc ? g_theme.accent : g_theme.border_strong);
                if (st->keep_krm_assoc) {
                    gui_draw_vector_icon(hdc, (box.left + box.right) / 2, (box.top + box.bottom) / 2,
                                         gui_dpi(13), VICON_CHECK, RGB(255, 255, 255));
                }
                RECT tr = { box.right + gui_dpi(10), rc.top, rc.right, rc.bottom };
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, g_theme.text_primary);
                HGDIOBJ of = SelectObject(hdc, g_theme.font_ui);
                DrawTextW(hdc, L"Keep archive file associations when removing context menus",
                          -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(hdc, of);
            }
            else if (id == ID_SET_REG)   gui_draw_button(dis, true, false);
            else if (id == ID_SET_UNREG) gui_draw_danger_button(dis, false);
            else gui_draw_button(dis, false, false);
            return TRUE;
        }
        case WM_KRAM_SET_UPD_MSG: {
            settings_upd_ev_t *ev = (settings_upd_ev_t *)lp;
            if (!ev) return 0;
            if (!st || st->done) { free(ev); return 0; }
            wcsncpy(st->status_msg, ev->msg, 319);
            st->status_msg[319] = 0;
            st->status_kind = ev->status_kind;
            if (ev->finished) st->upd_busy = false;

            if (ev->launch_install && ev->installer_path[0]) {
                wchar_t inst_copy[MAX_PATH * 2] = {0};
                wchar_t ver_copy[64] = {0};
                wcsncpy(inst_copy, ev->installer_path, MAX_PATH * 2 - 1);
                wcsncpy(ver_copy, ev->version, 63);
                free(ev);
                settings_sync_shell_ui(hwnd, st);

                if (st->owner) {
                    gui_main_notify_update_ready(st->owner, ver_copy, inst_copy);
                }

                if (gui_show_update_prompt_dialog(hwnd, ver_copy)) {
                    char lerr[256] = {0};
                    if (gui_updater_launch_installer(inst_copy, lerr, sizeof(lerr))) {
                        st->done = true;
                        if (st->owner) PostMessageW(st->owner, WM_CLOSE, 0, 0);
                        return 0;
                    } else {
                        gui_a2w(lerr[0] ? lerr : "Failed to launch downloaded update installer.", st->status_msg, 320);
                        st->status_kind = SET_STATUS_ERR;
                    }
                } else {
                    swprintf(st->status_msg, 320,
                             L"KRAM v%s is ready. Click 'Install Now' on the main screen whenever ready.",
                             ver_copy[0] ? ver_copy : L"latest");
                    st->status_kind = SET_STATUS_INFO;
                }
                settings_sync_shell_ui(hwnd, st);
                return 0;
            }
            free(ev);
            settings_sync_shell_ui(hwnd, st);
            return 0;
        }
        case WM_KRAM_SET_SHELL_MSG: {
            settings_shell_ev_t *ev = (settings_shell_ev_t *)lp;
            if (!ev) return 0;
            if (!st || st->done) { free(ev); return 0; }
            st->shell_busy = false;
            wcsncpy(st->status_msg, ev->msg, 319);
            st->status_msg[319] = 0;
            st->status_kind = ev->status_kind;
            free(ev);
            settings_sync_shell_ui(hwnd, st);
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_SET_TH_SYS || id == ID_SET_TH_LIGHT || id == ID_SET_TH_DARK) {
                gui_theme_mode_t nm = (id == ID_SET_TH_LIGHT) ? GUI_THEME_LIGHT :
                                      (id == ID_SET_TH_DARK)  ? GUI_THEME_DARK  : GUI_THEME_SYSTEM;
                gui_theme_save_pref(nm);
                gui_theme_apply_mode(nm, g_theme.dpi);
                gui_theme_apply_window(hwnd);
                if (st->on_theme_changed && st->owner) st->on_theme_changed(st->owner);
                swprintf(st->status_msg, 320, L"Theme switched to %s (%s).",
                         gui_theme_mode_label(nm), g_theme.is_dark ? L"Dark" : L"Light");
                st->status_kind = SET_STATUS_INFO;
                RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
            } else if (id == ID_SET_EXT_KRAM || id == ID_SET_EXT_KRM) {
                gui_default_ext_t ne = (id == ID_SET_EXT_KRM) ? GUI_EXT_KRM : GUI_EXT_KRAM;
                gui_pref_save_default_ext(ne);
                gui_shell_refresh_classic_menus();
                swprintf(st->status_msg, 320, L"Default KRAM archive extension set to %s.", gui_kram_ext_w());
                st->status_kind = SET_STATUS_OK;
                settings_sync_shell_ui(hwnd, st);
            } else if (id == ID_SET_UPD_ON || id == ID_SET_UPD_OFF) {
                bool on = (id == ID_SET_UPD_ON);
                gui_pref_save_auto_update(on);
                wcscpy(st->status_msg, on
                    ? L"Auto-update enabled: KRAM will check for new GitHub releases and prompt before installing."
                    : L"Auto-update disabled: use 'Check for Updates' to check manually.");
                st->status_kind = SET_STATUS_INFO;
                settings_sync_shell_ui(hwnd, st);
            } else if (id == ID_SET_UPD_CHECK) {
                if (!st->upd_busy) {
                    settings_upd_job_t *job = (settings_upd_job_t *)calloc(1, sizeof(settings_upd_job_t));
                    if (job) {
                        job->dlg = hwnd;
                        st->upd_busy = true;
                        wcscpy(st->status_msg, L"Checking github.com/bommerts/KRAM for updates...");
                        st->status_kind = SET_STATUS_INFO;
                        settings_sync_shell_ui(hwnd, st);
                        HANDLE ht = CreateThread(NULL, 0, settings_upd_worker, job, 0, NULL);
                        if (ht) CloseHandle(ht);
                        else { free(job); st->upd_busy = false; settings_sync_shell_ui(hwnd, st); }
                    }
                }
            } else if (id == ID_SET_KEEP_ASSOC) {
                st->keep_krm_assoc = !st->keep_krm_assoc;
                settings_sync_shell_ui(hwnd, st);
            } else if (id == ID_SET_REG) {
                if (!st->shell_busy) {
                    settings_shell_job_t *job = (settings_shell_job_t *)calloc(1, sizeof(settings_shell_job_t));
                    if (job) {
                        job->dlg = hwnd;
                        job->is_register = true;
                        st->shell_busy = true;
                        st->shell_busy_is_reg = true;
                        wcscpy(st->status_msg, L"Installing Windows Explorer context menus...");
                        st->status_kind = SET_STATUS_INFO;
                        settings_sync_shell_ui(hwnd, st);
                        HANDLE ht = CreateThread(NULL, 0, settings_shell_worker, job, 0, NULL);
                        if (ht) CloseHandle(ht);
                        else { free(job); st->shell_busy = false; settings_sync_shell_ui(hwnd, st); }
                    }
                }
            } else if (id == ID_SET_DEF_APPS) {
                if (gui_shell_open_default_apps(hwnd)) {
                    wcscpy(st->status_msg, L"Opened Windows Default Apps for KRAM. Select KRAM as default for .zip, .rar, and .arj.");
                    st->status_kind = SET_STATUS_INFO;
                } else {
                    wcscpy(st->status_msg, L"Could not open Windows Default Apps settings.");
                    st->status_kind = SET_STATUS_WARN;
                }
                settings_sync_shell_ui(hwnd, st);
            } else if (id == ID_SET_UNREG) {
                if (!st->shell_busy) {
                    settings_shell_job_t *job = (settings_shell_job_t *)calloc(1, sizeof(settings_shell_job_t));
                    if (job) {
                        job->dlg = hwnd;
                        job->is_register = false;
                        job->remove_assoc = !st->keep_krm_assoc;
                        job->had_menus = st->shell_status.modern_menu || st->shell_status.classic_menu;
                        st->shell_busy = true;
                        st->shell_busy_is_reg = false;
                        wcscpy(st->status_msg, L"Removing Windows Explorer context menus...");
                        st->status_kind = SET_STATUS_INFO;
                        settings_sync_shell_ui(hwnd, st);
                        HANDLE ht = CreateThread(NULL, 0, settings_shell_worker, job, 0, NULL);
                        if (ht) CloseHandle(ht);
                        else { free(job); st->shell_busy = false; settings_sync_shell_ui(hwnd, st); }
                    }
                }
            } else if (id == ID_SET_CLOSE) {
                st->done = true;
            }
            return 0;
        }
        case WM_CLOSE:
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void gui_show_settings_dialog(HWND owner, void (*on_theme_changed)(HWND main_hwnd)) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = settings_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramSettingsDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    settings_dlg_state_t st;
    memset(&st, 0, sizeof(st));
    st.owner = owner;
    st.on_theme_changed = on_theme_changed;
    st.keep_krm_assoc = true;
    RECT wr = { 0, 0, gui_dpi(580), gui_dpi(608) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramSettingsDlg", L"KRAM - Settings",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    run_modal_loop(hwnd, owner, &st.done);
}

/* ============================================================================
 * 8. About Dialog
 * ============================================================================ */
enum { ID_ABT_CLOSE = 1701 };
typedef struct { bool done; } abt_state_t;

static LRESULT CALLBACK abt_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    abt_state_t *st = (abt_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE:
            st = (abt_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);
            make_btn(hwnd, ID_ABT_CLOSE, L"OK", 340, 210, 90, 32);
            return 0;
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            SetBkMode(hdc, TRANSPARENT);
            HICON h_abt = g_hicon_about ? g_hicon_about : g_hicon_big;
            if (h_abt) DrawIconEx(hdc, gui_dpi(20), gui_dpi(18), h_abt, gui_dpi(56), gui_dpi(56), 0, NULL, DI_NORMAL);

            HGDIOBJ of = SelectObject(hdc, g_theme.font_ui_title);
            SetTextColor(hdc, g_theme.text_primary);
            RECT r1 = { gui_dpi(88), gui_dpi(22), gui_dpi(430), gui_dpi(48) };
            wchar_t wver[32], whead[96];
            gui_a2w(KRAM_APP_VERSION, wver, 32);
            swprintf(whead, 96, L"KRAM v%s - Multi-Format Archiver", wver);
            DrawTextW(hdc, whead, -1, &r1, DT_LEFT | DT_SINGLELINE);

            SelectObject(hdc, g_theme.font_ui);
            SetTextColor(hdc, g_theme.text_secondary);
            RECT r2 = { gui_dpi(88), gui_dpi(50), gui_dpi(430), gui_dpi(70) };
            DrawTextW(hdc, L"Zero Runtime Dependencies \u2022 Bit-Exact Lossless", -1, &r2, DT_LEFT | DT_SINGLELINE);

            RECT card = { gui_dpi(20), gui_dpi(88), gui_dpi(430), gui_dpi(200) };
            gui_fill_round_rect(hdc, &card, gui_dpi(8), g_theme.bg_elevated, g_theme.border);
            SelectObject(hdc, g_theme.font_ui_small);
            SetTextColor(hdc, g_theme.text_primary);
            wchar_t body[512];
            swprintf(body, 512,
                     L"Native Formats:  KRAM (.kram/.krm), ZIP/ZIP64, RAR5/RAR4, ARJ\n"
                     L"Core Engine:     Semantic Transforms + FastCDC/BLAKE3 + Zstd + LZMA2 + rANS\n"
                     L"Neural GPU:      %s\n"
                     L"Preferences:     Default: %s   •   Auto-Update: %s   •   Theme: %s",
                     kram_neural_available() ? L"CUDA Driver Detected (Qwen2.5 FP8/BF16 Ready)" : L"CPU Mode (CUDA Runtime Optional)",
                     gui_kram_ext_w(),
                     g_auto_update ? L"On" : L"Off",
                     gui_theme_mode_label(g_theme_mode));
            RECT cr = { card.left + gui_dpi(12), card.top + gui_dpi(12), card.right - gui_dpi(12), card.bottom - gui_dpi(12) };
            DrawTextW(hdc, body, -1, &cr, DT_LEFT | DT_WORDBREAK);
            SelectObject(hdc, of);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM:
            gui_draw_button((const DRAWITEMSTRUCT *)lp, true, false);
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(wp) == ID_ABT_CLOSE) st->done = true;
            return 0;
        case WM_CLOSE:
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void gui_show_about_dialog(HWND owner) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = abt_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramAboutDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    abt_state_t st = { false };
    RECT wr = { 0, 0, gui_dpi(450), gui_dpi(256) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramAboutDlg", L"About KRAM",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    run_modal_loop(hwnd, owner, &st.done);
}

/* ============================================================================
 * 8b. Update Available Confirmation Dialog ("Install Now?" / "Later")
 * ============================================================================ */
enum { ID_UPD_INSTALL = 1751, ID_UPD_LATER = 1752 };

typedef struct {
    wchar_t new_version[64];
    bool    install_now;
    bool    done;
} upd_prompt_state_t;

static LRESULT CALLBACK upd_prompt_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    upd_prompt_state_t *st = (upd_prompt_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            st = (upd_prompt_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);

            HWND h_later = make_btn(hwnd, ID_UPD_LATER, L"Later", 242, 146, 92, 34);
            HWND h_inst  = make_btn(hwnd, ID_UPD_INSTALL, L"Install Now", 342, 146, 114, 34);
            (void)h_later;
            SetFocus(h_inst);
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);

            int foot_y = gui_dpi(134);
            RECT foot = { 0, foot_y, rc.right, rc.bottom };
            FillRect(hdc, &foot, g_theme.br_surface);
            HPEN pen = CreatePen(PS_SOLID, 1, g_theme.border);
            HGDIOBJ op = SelectObject(hdc, pen);
            MoveToEx(hdc, 0, foot_y, NULL);
            LineTo(hdc, rc.right, foot_y);
            SelectObject(hdc, op);
            DeleteObject(pen);

            SetBkMode(hdc, TRANSPARENT);
            gui_draw_vector_icon(hdc, gui_dpi(34), gui_dpi(34), gui_dpi(28), VICON_KRAM_MARK, g_theme.accent);

            HGDIOBJ of = SelectObject(hdc, g_theme.font_ui_title);
            SetTextColor(hdc, g_theme.text_primary);
            RECT hr = { gui_dpi(60), gui_dpi(18), gui_dpi(310), gui_dpi(46) };
            DrawTextW(hdc, L"Update Available", -1, &hr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            wchar_t wcur[32], pill_txt[80];
            gui_a2w(KRAM_APP_VERSION, wcur, 32);
            const wchar_t *nv = st->new_version[0] ? st->new_version : L"new";
            swprintf(pill_txt, 80, L"v%s -> v%s", wcur, nv);
            RECT pr = { gui_dpi(318), gui_dpi(21), rc.right - gui_dpi(20), gui_dpi(43) };
            gui_draw_pill(hdc, &pr, pill_txt, g_theme.success, RGB(255, 255, 255));

            SelectObject(hdc, g_theme.font_ui);
            SetTextColor(hdc, g_theme.text_primary);
            wchar_t body[384];
            swprintf(body, 384,
                     L"KRAM v%s has been downloaded and is ready to install.\n\n"
                     L"Install now? KRAM will update automatically and restart.",
                     nv);
            RECT br = { gui_dpi(60), gui_dpi(56), rc.right - gui_dpi(22), foot_y - gui_dpi(10) };
            DrawTextW(hdc, body, -1, &br, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

            SelectObject(hdc, of);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            HDC hdc = dis->hDC;
            RECT rc = dis->rcItem;
            bool is_primary = (dis->CtlID == ID_UPD_INSTALL);
            bool pressed = (dis->itemState & ODS_SELECTED) != 0;
            COLORREF bg = is_primary ? g_theme.accent : (pressed ? g_theme.bg_selected : g_theme.bg_elevated);
            COLORREF fg = is_primary ? g_theme.accent_text : g_theme.text_primary;
            COLORREF brd = is_primary ? bg : ((dis->itemState & ODS_FOCUS) ? g_theme.accent : g_theme.border_strong);
            FillRect(hdc, &rc, g_theme.br_surface);
            gui_fill_round_rect(hdc, &rc, gui_dpi(6), bg, brd);
            wchar_t txt[64];
            GetWindowTextW(dis->hwndItem, txt, 64);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, fg);
            HGDIOBJ of = SelectObject(hdc, is_primary ? g_theme.font_ui_bold : g_theme.font_ui);
            DrawTextW(hdc, txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, of);
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_UPD_INSTALL || id == IDOK) {
                st->install_now = true;
                st->done = true;
            } else if (id == ID_UPD_LATER || id == IDCANCEL) {
                st->install_now = false;
                st->done = true;
            }
            return 0;
        }
        case WM_CLOSE:
            st->install_now = false;
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool gui_show_update_prompt_dialog(HWND owner, const wchar_t *new_version) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = upd_prompt_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramUpdatePromptDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    upd_prompt_state_t st;
    memset(&st, 0, sizeof(st));
    if (new_version) wcsncpy(st.new_version, new_version, 63);

    RECT wr = { 0, 0, gui_dpi(476), gui_dpi(194) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramUpdatePromptDlg", L"Update Available",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_ESCAPE) {
                SendMessageW(hwnd, WM_CLOSE, 0, 0);
                continue;
            }
            if (msg.wParam == VK_RETURN) {
                HWND hf = GetFocus();
                int cid = hf ? GetDlgCtrlID(hf) : ID_UPD_INSTALL;
                if (cid != ID_UPD_INSTALL && cid != ID_UPD_LATER) cid = ID_UPD_INSTALL;
                SendMessageW(hwnd, WM_COMMAND, (WPARAM)cid, 0);
                continue;
            }
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    return st.install_now;
}

/* ============================================================================
 * 9. Themed Message Box Popup (Respects Dark / Light / System Theme)
 * ============================================================================ */
enum { ID_MB_PRIMARY = 1801, ID_MB_SECONDARY = 1802 };

typedef struct {
    const wchar_t *text;
    UINT flags;
    int  result;
    int  text_x;
    int  text_y;
    int  text_w;
    int  text_h;
    int  btn_y;
    bool done;
} msgbox_state_t;

static LRESULT CALLBACK msgbox_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    msgbox_state_t *st = (msgbox_state_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            st = (msgbox_state_t *)((CREATESTRUCTW *)lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
            gui_theme_apply_window(hwnd);
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_hicon_big);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hicon_small);

            RECT cr;
            GetClientRect(hwnd, &cr);
            int bw = gui_dpi(88);
            int bh = gui_dpi(32);
            int pad = gui_dpi(18);
            UINT btn_type = st->flags & 0x0Fu;

            if (btn_type == MB_YESNO || btn_type == MB_OKCANCEL) {
                const wchar_t *p_lbl = (btn_type == MB_YESNO) ? L"Yes" : L"OK";
                const wchar_t *s_lbl = (btn_type == MB_YESNO) ? L"No"  : L"Cancel";
                HWND hs = CreateWindowExW(0, L"BUTTON", s_lbl,
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                          cr.right - pad - bw, st->btn_y, bw, bh,
                                          hwnd, (HMENU)(INT_PTR)ID_MB_SECONDARY, g_hinst, NULL);
                SendMessageW(hs, WM_SETFONT, (WPARAM)g_theme.font_ui, TRUE);
                HWND hp = CreateWindowExW(0, L"BUTTON", p_lbl,
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                          cr.right - pad - bw * 2 - gui_dpi(8), st->btn_y, bw, bh,
                                          hwnd, (HMENU)(INT_PTR)ID_MB_PRIMARY, g_hinst, NULL);
                SendMessageW(hp, WM_SETFONT, (WPARAM)g_theme.font_ui_bold, TRUE);
                SetFocus(hp);
            } else {
                HWND hp = CreateWindowExW(0, L"BUTTON", L"OK",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                          cr.right - pad - bw, st->btn_y, bw, bh,
                                          hwnd, (HMENU)(INT_PTR)ID_MB_PRIMARY, g_hinst, NULL);
                SendMessageW(hp, WM_SETFONT, (WPARAM)g_theme.font_ui_bold, TRUE);
                SetFocus(hp);
            }
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect((HDC)wp, &rc, g_theme.br_window);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);

            int div_y = st->btn_y - gui_dpi(12);
            RECT foot = { 0, div_y, rc.right, rc.bottom };
            FillRect(hdc, &foot, g_theme.br_surface);
            HPEN pen = CreatePen(PS_SOLID, 1, g_theme.border);
            HGDIOBJ op = SelectObject(hdc, pen);
            MoveToEx(hdc, 0, div_y, NULL);
            LineTo(hdc, rc.right, div_y);
            SelectObject(hdc, op);
            DeleteObject(pen);

            UINT icon_type = st->flags & 0xF0u;
            int icon_id = VICON_INFO;
            COLORREF icon_col = g_theme.accent;
            if (icon_type == MB_ICONERROR) {
                icon_id = VICON_ERROR_CIRCLE;
                icon_col = g_theme.danger;
            } else if (icon_type == MB_ICONWARNING) {
                icon_id = VICON_INFO;
                icon_col = g_theme.warning;
            } else if (icon_type == MB_ICONINFORMATION) {
                icon_id = VICON_INFO;
                icon_col = g_theme.accent;
            }
            gui_draw_vector_icon(hdc, gui_dpi(34), gui_dpi(34), gui_dpi(28), icon_id, icon_col);

            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, g_theme.text_primary);
            HGDIOBJ of = SelectObject(hdc, g_theme.font_ui);
            RECT tr = { st->text_x, st->text_y, st->text_x + st->text_w, st->text_y + st->text_h + gui_dpi(6) };
            DrawTextW(hdc, st->text ? st->text : L"", -1, &tr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            SelectObject(hdc, of);

            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lp;
            HDC hdc = dis->hDC;
            RECT rc = dis->rcItem;
            bool is_primary = (dis->CtlID == ID_MB_PRIMARY);
            bool pressed = (dis->itemState & ODS_SELECTED) != 0;
            COLORREF bg = is_primary ? g_theme.accent : (pressed ? g_theme.bg_selected : g_theme.bg_elevated);
            COLORREF fg = is_primary ? g_theme.accent_text : g_theme.text_primary;
            COLORREF brd = is_primary ? bg : ((dis->itemState & ODS_FOCUS) ? g_theme.accent : g_theme.border_strong);
            FillRect(hdc, &rc, g_theme.br_surface);
            gui_fill_round_rect(hdc, &rc, gui_dpi(6), bg, brd);
            wchar_t txt[64];
            GetWindowTextW(dis->hwndItem, txt, 64);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, fg);
            HGDIOBJ of = SelectObject(hdc, is_primary ? g_theme.font_ui_bold : g_theme.font_ui);
            DrawTextW(hdc, txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, of);
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            UINT btn_type = st->flags & 0x0Fu;
            if (id == ID_MB_PRIMARY || id == IDOK) {
                st->result = (btn_type == MB_YESNO) ? IDYES : IDOK;
                st->done = true;
            } else if (id == ID_MB_SECONDARY || id == IDCANCEL) {
                st->result = (btn_type == MB_YESNO) ? IDNO : IDCANCEL;
                st->done = true;
            }
            return 0;
        }
        case WM_CLOSE: {
            UINT btn_type = st->flags & 0x0Fu;
            st->result = (btn_type == MB_YESNO) ? IDNO : ((btn_type == MB_OKCANCEL) ? IDCANCEL : IDOK);
            st->done = true;
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int gui_msgbox(HWND owner, const wchar_t *text, const wchar_t *title, UINT flags) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = msgbox_dlg_proc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"KramMsgBoxDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    msgbox_state_t st;
    memset(&st, 0, sizeof(st));
    st.text = text ? text : L"";
    st.flags = flags;
    st.result = IDOK;

    int client_w = gui_dpi(440);
    st.text_x = gui_dpi(60);
    st.text_y = gui_dpi(20);
    st.text_w = client_w - st.text_x - gui_dpi(22);

    HDC hdc = GetDC(NULL);
    HGDIOBJ of = SelectObject(hdc, g_theme.font_ui);
    RECT calc = { 0, 0, st.text_w, 0 };
    DrawTextW(hdc, st.text, -1, &calc, DT_CALCRECT | DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(hdc, of);
    ReleaseDC(NULL, hdc);

    st.text_h = calc.bottom - calc.top;
    if (st.text_h < gui_dpi(34)) st.text_h = gui_dpi(34);
    int body_bot = st.text_y + st.text_h + gui_dpi(22);
    st.btn_y = body_bot + gui_dpi(12);
    int client_h = st.btn_y + gui_dpi(32) + gui_dpi(14);

    RECT wr = { 0, 0, client_w, client_h };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"KramMsgBoxDlg",
                                (title && title[0]) ? title : L"KRAM",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                owner, NULL, g_hinst, &st);
    center_window(hwnd, owner);
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_ESCAPE) {
                SendMessageW(hwnd, WM_CLOSE, 0, 0);
                continue;
            }
            if (msg.wParam == VK_RETURN) {
                HWND hf = GetFocus();
                int cid = hf ? GetDlgCtrlID(hf) : ID_MB_PRIMARY;
                if (cid != ID_MB_PRIMARY && cid != ID_MB_SECONDARY) cid = ID_MB_PRIMARY;
                SendMessageW(hwnd, WM_COMMAND, (WPARAM)cid, 0);
                continue;
            }
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    return st.result;
}
