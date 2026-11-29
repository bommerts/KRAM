#include "gui_internal.h"
#include <stdio.h>
#include <stdlib.h>

/* ============================================================================
 * Windows 11 Modern Top-Level Context Menu (IExplorerCommand Sparse Package)
 * + Classic HKCU Context Menu & .krm File Association (Zero Admin Required!)
 * ============================================================================ */

static const wchar_t * const k_classic_menu_keys[7] = {
    L"Software\\Classes\\*\\shell\\KRAM",
    L"Software\\Classes\\Directory\\shell\\KRAM",
    L"Software\\Classes\\SystemFileAssociations\\.kram\\shell\\KRAM_Extract",
    L"Software\\Classes\\SystemFileAssociations\\.krm\\shell\\KRAM_Extract",
    L"Software\\Classes\\SystemFileAssociations\\.zip\\shell\\KRAM_Extract",
    L"Software\\Classes\\SystemFileAssociations\\.rar\\shell\\KRAM_Extract",
    L"Software\\Classes\\SystemFileAssociations\\.arj\\shell\\KRAM_Extract"
};

static bool reg_set_str(HKEY root, const wchar_t *subkey, const wchar_t *name, const wchar_t *val) {
    HKEY hk = NULL;
    if (RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_WRITE, NULL, &hk, NULL) != ERROR_SUCCESS) {
        return false;
    }
    DWORD bytes = (DWORD)((wcslen(val) + 1) * sizeof(wchar_t));
    LONG rc = RegSetValueExW(hk, name, 0, REG_SZ, (const BYTE *)val, bytes);
    RegCloseKey(hk);
    return (rc == ERROR_SUCCESS);
}

static bool reg_key_exists(HKEY root, const wchar_t *subkey) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        RegCloseKey(hk);
        return true;
    }
    return false;
}

static bool reg_default_equals(HKEY root, const wchar_t *subkey, const wchar_t *expected) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return false;
    wchar_t buf[128] = {0};
    DWORD type = 0;
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    LONG rc = RegQueryValueExW(hk, NULL, NULL, &type, (LPBYTE)buf, &cb);
    RegCloseKey(hk);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    return (_wcsicmp(buf, expected) == 0);
}

static bool reg_has_subkey_prefix(HKEY root, const wchar_t *subkey, const wchar_t *prefix) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_ENUMERATE_SUB_KEYS, &hk) != ERROR_SUCCESS) {
        return false;
    }
    size_t plen = wcslen(prefix);
    bool found = false;
    for (DWORD idx = 0;; idx++) {
        wchar_t name[256];
        DWORD cch = 256;
        LONG rc = RegEnumKeyExW(hk, idx, name, &cch, NULL, NULL, NULL, NULL);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc == ERROR_SUCCESS && cch >= plen && _wcsnicmp(name, prefix, plen) == 0) {
            found = true;
            break;
        }
        if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) break;
    }
    RegCloseKey(hk);
    return found;
}

static bool reg_delete_tree_ok(HKEY root, const wchar_t *subkey) {
    LONG rc = RegDeleteTreeW(root, subkey);
    return (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND);
}

static bool reg_add_subcmd(const wchar_t *base_key, const wchar_t *id,
                           const wchar_t *label, const wchar_t *icon, const wchar_t *cmd) {
    wchar_t key[512], cmd_key[512];
    swprintf(key, 512, L"%s\\shell\\%s", base_key, id);
    swprintf(cmd_key, 512, L"%s\\command", key);
    if (!reg_set_str(HKEY_CURRENT_USER, key, L"MUIVerb", label)) return false;
    if (icon && icon[0]) reg_set_str(HKEY_CURRENT_USER, key, L"Icon", icon);
    return reg_set_str(HKEY_CURRENT_USER, cmd_key, NULL, cmd);
}

/* Escape single quotes for PowerShell single-quoted string literals (' -> '') */
static void ps_escape_sq(const wchar_t *src, wchar_t *dst, size_t cap) {
    if (!dst || cap == 0) return;
    size_t o = 0;
    for (size_t i = 0; src && src[i] && o + 2 < cap; i++) {
        if (src[i] == L'\'') {
            if (o + 3 >= cap) break;
            dst[o++] = L'\'';
            dst[o++] = L'\'';
        } else {
            dst[o++] = src[i];
        }
    }
    dst[o] = 0;
}

/* Base64-encode UTF-16LE bytes for PowerShell -EncodedCommand (zero escaping hazards) */
static wchar_t *b64_encode_utf16le(const wchar_t *ws) {
    static const wchar_t tbl[65] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t *in = (const uint8_t *)ws;
    size_t n = wcslen(ws) * sizeof(wchar_t);
    size_t out_len = ((n + 2) / 3) * 4;
    wchar_t *out = (wchar_t *)malloc((out_len + 1) * sizeof(wchar_t));
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < n) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < n) v |= ((uint32_t)in[i + 2]);
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (i + 1 < n) ? tbl[(v >> 6) & 63] : L'=';
        out[o++] = (i + 2 < n) ? tbl[v & 63] : L'=';
    }
    out[o] = 0;
    return out;
}

static void sanitize_single_line(char *s) {
    if (!s) return;
    size_t w = 0;
    bool in_ws = true;
    for (size_t r = 0; s[r]; r++) {
        unsigned char c = (unsigned char)s[r];
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!in_ws) {
                s[w++] = ' ';
                in_ws = true;
            }
        } else if (c >= 0x20) {
            s[w++] = (char)c;
            in_ws = false;
        }
    }
    while (w > 0 && s[w - 1] == ' ') w--;
    s[w] = '\0';
}

static bool run_hidden_powershell(const wchar_t *ps_script, char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';

    wchar_t *b64 = b64_encode_utf16le(ps_script);
    if (!b64) {
        if (err_out) snprintf(err_out, err_cap, "Out of memory building PowerShell command.");
        return false;
    }
    const wchar_t *prefix = L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -EncodedCommand ";
    size_t cmd_cap = wcslen(prefix) + wcslen(b64) + 2;
    wchar_t *cmdline = (wchar_t *)malloc(cmd_cap * sizeof(wchar_t));
    if (!cmdline) {
        free(b64);
        if (err_out) snprintf(err_out, err_cap, "Out of memory allocating command line.");
        return false;
    }
    swprintf(cmdline, cmd_cap, L"%s%s", prefix, b64);
    free(b64);

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE h_read = NULL, h_write = NULL;
    if (!CreatePipe(&h_read, &h_write, &sa, 0)) {
        free(cmdline);
        if (err_out) snprintf(err_out, err_cap, "Failed to create output pipe for PowerShell.");
        return false;
    }
    SetHandleInformation(h_read, HANDLE_FLAG_INHERIT, 0);

    HANDLE h_nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    si.wShowWindow = SW_HIDE;
    si.hStdInput  = (h_nul != INVALID_HANDLE_VALUE) ? h_nul : NULL;
    si.hStdOutput = h_write;
    si.hStdError  = h_write;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL created = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                                  NULL, NULL, &si, &pi);
    free(cmdline);
    CloseHandle(h_write);
    if (h_nul != INVALID_HANDLE_VALUE) CloseHandle(h_nul);

    if (!created) {
        CloseHandle(h_read);
        if (err_out) snprintf(err_out, err_cap, "Failed to launch powershell.exe (error %lu).", (unsigned long)GetLastError());
        return false;
    }

    char cap_buf[512];
    size_t cap_len = 0;
    cap_buf[0] = '\0';

    ULONGLONG deadline = GetTickCount64() + 30000ULL;
    bool timed_out = false;
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(h_read, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            char tmp[256];
            DWORD to_read = (avail < sizeof(tmp)) ? avail : (DWORD)sizeof(tmp);
            DWORD got = 0;
            if (ReadFile(h_read, tmp, to_read, &got, NULL) && got > 0) {
                if (cap_len + 1 < sizeof(cap_buf)) {
                    size_t take = got;
                    if (cap_len + take >= sizeof(cap_buf)) take = sizeof(cap_buf) - 1 - cap_len;
                    memcpy(cap_buf + cap_len, tmp, take);
                    cap_len += take;
                    cap_buf[cap_len] = '\0';
                }
            }
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 40) == WAIT_OBJECT_0) {
            /* Drain any bytes written right before exit */
            while (PeekNamedPipe(h_read, NULL, 0, NULL, &avail, NULL) && avail > 0) {
                char tmp[256];
                DWORD to_read = (avail < sizeof(tmp)) ? avail : (DWORD)sizeof(tmp);
                DWORD got = 0;
                if (!ReadFile(h_read, tmp, to_read, &got, NULL) || got == 0) break;
                if (cap_len + 1 < sizeof(cap_buf)) {
                    size_t take = got;
                    if (cap_len + take >= sizeof(cap_buf)) take = sizeof(cap_buf) - 1 - cap_len;
                    memcpy(cap_buf + cap_len, tmp, take);
                    cap_len += take;
                    cap_buf[cap_len] = '\0';
                }
            }
            break;
        }
        if (GetTickCount64() >= deadline) {
            timed_out = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            break;
        }
    }

    DWORD ec = 1;
    if (!timed_out) GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(h_read);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (timed_out) {
        if (err_out) snprintf(err_out, err_cap, "Timed out waiting for Windows AppX shell registration.");
        return false;
    }
    if (ec != 0) {
        sanitize_single_line(cap_buf);
        if (err_out) {
            if (cap_buf[0]) snprintf(err_out, err_cap, "%s", cap_buf);
            else snprintf(err_out, err_cap, "PowerShell exited with code %lu.", (unsigned long)ec);
        }
        return false;
    }
    return true;
}

static void fmt_icon_ref(const wchar_t *exe_path, int idx, wchar_t *out, size_t cap) {
    swprintf(out, cap, L"\"%s\",%d", exe_path, idx);
}

static bool register_pack_menu(const wchar_t *root_key, const wchar_t *exe_path) {
    wchar_t ic[MAX_PATH * 2 + 16];
    fmt_icon_ref(exe_path, KRAM_ICO_APP, ic, MAX_PATH * 2 + 16);
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"MUIVerb", L"KRAM")) return false;
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"Icon", ic)) return false;
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"SubCommands", L"")) return false;

    wchar_t cmd[1024];
    swprintf(cmd, 1024, L"\"%s\" --pack-dialog \"%%1\"", exe_path);
    fmt_icon_ref(exe_path, KRAM_ICO_ADD, ic, MAX_PATH * 2 + 16);
    if (!reg_add_subcmd(root_key, L"01_add", L"Add to archive...", ic, cmd)) return false;

    wchar_t lbl[64];
    swprintf(cmd, 1024, L"\"%s\" --quick-pack kram \"%%1\"", exe_path);
    swprintf(lbl, 64, L"Add to %s (KRAM Max)", gui_kram_ext_w());
    fmt_icon_ref(exe_path, KRAM_ICO_KRM, ic, MAX_PATH * 2 + 16);
    if (!reg_add_subcmd(root_key, L"02_krm", lbl, ic, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --quick-pack zip \"%%1\"", exe_path);
    fmt_icon_ref(exe_path, KRAM_ICO_ZIP, ic, MAX_PATH * 2 + 16);
    if (!reg_add_subcmd(root_key, L"03_zip", L"Add to .zip (ZIP)", ic, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --quick-pack rar \"%%1\"", exe_path);
    fmt_icon_ref(exe_path, KRAM_ICO_RAR, ic, MAX_PATH * 2 + 16);
    if (!reg_add_subcmd(root_key, L"04_rar", L"Add to .rar (RAR5)", ic, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --quick-pack arj \"%%1\"", exe_path);
    fmt_icon_ref(exe_path, KRAM_ICO_ARJ, ic, MAX_PATH * 2 + 16);
    if (!reg_add_subcmd(root_key, L"05_arj", L"Add to .arj (ARJ)", ic, cmd)) return false;

    return true;
}

static bool register_archive_menu(const wchar_t *ext, const wchar_t *exe_path, bool can_convert) {
    wchar_t root_key[512], ic[MAX_PATH * 2 + 16];
    swprintf(root_key, 512, L"Software\\Classes\\SystemFileAssociations\\%s\\shell\\KRAM_Extract", ext);
    fmt_icon_ref(exe_path, KRAM_ICO_APP, ic, MAX_PATH * 2 + 16);
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"MUIVerb", L"KRAM Archive")) return false;
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"Icon", ic)) return false;
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"SubCommands", L"")) return false;

    wchar_t cmd[1024];
    swprintf(cmd, 1024, L"\"%s\" \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"01_open", L"Open with KRAM", ic, cmd)) return false;

    fmt_icon_ref(exe_path, KRAM_ICO_EXTRACT, ic, MAX_PATH * 2 + 16);
    swprintf(cmd, 1024, L"\"%s\" --extract-dialog \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"02_extract_to", L"Extract files...", ic, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --extract-here \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"03_extract_here", L"Extract Here", ic, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --extract-folder \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"04_extract_sub", L"Extract to subfolder\\", ic, cmd)) return false;

    fmt_icon_ref(exe_path, KRAM_ICO_TEST, ic, MAX_PATH * 2 + 16);
    swprintf(cmd, 1024, L"\"%s\" --verify \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"05_test", L"Test archive", ic, cmd)) return false;

    if (can_convert) {
        wchar_t lbl[64];
        swprintf(lbl, 64, L"Shrink to %s (KRAM Max)", gui_kram_ext_w());
        fmt_icon_ref(exe_path, KRAM_ICO_CONVERT, ic, MAX_PATH * 2 + 16);
        swprintf(cmd, 1024, L"\"%s\" --convert-krm \"%%1\"", exe_path);
        if (!reg_add_subcmd(root_key, L"06_convert", lbl, ic, cmd)) return false;
    }
    return true;
}

void gui_shell_get_status(gui_shell_status_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    /* Check Windows 11 sparse package registration in HKCU AppModel/PackagedCom (fast, no PowerShell) */
    out->modern_menu =
        reg_has_subkey_prefix(HKEY_CURRENT_USER,
                              L"Software\\Classes\\PackagedCom\\Package",
                              L"KRAM.ShellExtension_") ||
        reg_has_subkey_prefix(HKEY_CURRENT_USER,
                              L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages",
                              L"KRAM.ShellExtension_");

    /* Check all classic HKCU context menu keys */
    for (int i = 0; i < 7; i++) {
        if (reg_key_exists(HKEY_CURRENT_USER, k_classic_menu_keys[i])) {
            out->classic_menu = true;
            break;
        }
    }

    /* Check .kram / .krm file associations */
    out->krm_assoc =
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive") ||
        reg_default_equals(HKEY_CURRENT_USER, L"Software\\Classes\\.kram", L"KRAM.Archive") ||
        reg_default_equals(HKEY_CURRENT_USER, L"Software\\Classes\\.krm", L"KRAM.Archive");
}

bool gui_shell_is_registered(void) {
    gui_shell_status_t st;
    gui_shell_get_status(&st);
    return (st.modern_menu || st.classic_menu);
}

bool gui_shell_register(char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    wchar_t exe_path[MAX_PATH * 2];
    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH * 2) == 0) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed to resolve kramgui.exe path.");
        return false;
    }
    wchar_t exe_dir[MAX_PATH * 2];
    wcsncpy(exe_dir, exe_path, MAX_PATH * 2 - 1);
    exe_dir[MAX_PATH * 2 - 1] = 0;
    wchar_t *sl = wcsrchr(exe_dir, L'\\');
    if (sl) *sl = 0;

    /* 1. Register Windows 11 Top-Level Modern Context Menu (Sparse Package + KramShellExt.dll) */
    wchar_t manifest[MAX_PATH * 2], dll_path[MAX_PATH * 2];
    swprintf(manifest, MAX_PATH * 2, L"%s\\shell_pkg\\AppxManifest.xml", exe_dir);
    swprintf(dll_path, MAX_PATH * 2, L"%s\\KramShellExt.dll", exe_dir);

    bool modern_attempted = false;
    bool modern_ok = false;
    char modern_err[256] = {0};

    if (GetFileAttributesW(manifest) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(dll_path) != INVALID_FILE_ATTRIBUTES) {
        modern_attempted = true;
        wchar_t esc_manifest[MAX_PATH * 4], esc_dir[MAX_PATH * 4], ps[2400];
        ps_escape_sq(manifest, esc_manifest, MAX_PATH * 4);
        ps_escape_sq(exe_dir, esc_dir, MAX_PATH * 4);
        swprintf(ps, 2400,
                 L"$ErrorActionPreference = 'Stop'\n"
                 L"try {\n"
                 L"  $pkgs = @(Get-AppxPackage -Name 'KRAM.ShellExtension' -ErrorAction SilentlyContinue)\n"
                 L"  foreach ($p in $pkgs) { Remove-AppxPackage -Package $p.PackageFullName -ErrorAction Stop }\n"
                 L"  Add-AppxPackage -Register '%s' -ExternalLocation '%s' -ErrorAction Stop\n"
                 L"} catch {\n"
                 L"  [Console]::Error.WriteLine($_.Exception.Message)\n"
                 L"  exit 1\n"
                 L"}\n",
                 esc_manifest, esc_dir);
        modern_ok = run_hidden_powershell(ps, modern_err, sizeof(modern_err));
    }

    /* 2. Also register classic HKCU cascading menus (Windows 10 + Win11 "Show more options") */
    if (!register_pack_menu(L"Software\\Classes\\*\\shell\\KRAM", exe_path) ||
        !register_pack_menu(L"Software\\Classes\\Directory\\shell\\KRAM", exe_path)) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed writing HKCU file/folder shell keys.");
        return false;
    }

    const wchar_t *exts[5] = { L".kram", L".krm", L".zip", L".rar", L".arj" };
    for (int i = 0; i < 5; i++) {
        if (!register_archive_menu(exts[i], exe_path, i >= 2)) {
            if (err_buf) snprintf(err_buf, err_cap, "Failed writing archive association shell keys.");
            return false;
        }
    }

    /* 3. .kram + .krm default file associations & dedicated Fluent archive document icon */
    wchar_t open_cmd[1024], file_icon[MAX_PATH * 2 + 16];
    swprintf(open_cmd, 1024, L"\"%s\" \"%%1\"", exe_path);
    fmt_icon_ref(exe_path, KRAM_ICO_KRM, file_icon, MAX_PATH * 2 + 16);
    if (!reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\.kram", NULL, L"KRAM.Archive") ||
        !reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\.krm", NULL, L"KRAM.Archive") ||
        !reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive", NULL, L"KRAM Compressed Archive") ||
        !reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive\\DefaultIcon", NULL, file_icon) ||
        !reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive\\shell\\open\\command", NULL, open_cmd)) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed writing .kram/.krm file association keys.");
        return false;
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);

    if (modern_attempted && !modern_ok && err_buf) {
        snprintf(err_buf, err_cap, "Classic menus installed; Win11 top-level menu skipped (%s).",
                 modern_err[0] ? modern_err : "AppX registration failed");
    }
    return true;
}

bool gui_shell_refresh_classic_menus(void) {
    gui_shell_status_t st;
    gui_shell_get_status(&st);
    if (!st.classic_menu) return true;

    wchar_t exe_path[MAX_PATH * 2];
    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH * 2) == 0) return false;

    if (!register_pack_menu(L"Software\\Classes\\*\\shell\\KRAM", exe_path) ||
        !register_pack_menu(L"Software\\Classes\\Directory\\shell\\KRAM", exe_path)) {
        return false;
    }
    const wchar_t *exts[5] = { L".kram", L".krm", L".zip", L".rar", L".arj" };
    for (int i = 0; i < 5; i++) {
        if (!register_archive_menu(exts[i], exe_path, i >= 2)) return false;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return true;
}

bool gui_shell_unregister_ex(bool remove_krm_assoc, char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    gui_shell_status_t before;
    gui_shell_get_status(&before);

    /* 1. Remove Windows 11 sparse package (KRAM.ShellExtension) */
    char appx_err[256] = {0};
    const wchar_t *ps_rm =
        L"$ErrorActionPreference = 'Stop'\n"
        L"try {\n"
        L"  $pkgs = @(Get-AppxPackage -Name 'KRAM.ShellExtension' -ErrorAction SilentlyContinue)\n"
        L"  foreach ($p in $pkgs) { Remove-AppxPackage -Package $p.PackageFullName -ErrorAction Stop }\n"
        L"} catch {\n"
        L"  [Console]::Error.WriteLine($_.Exception.Message)\n"
        L"  exit 1\n"
        L"}\n";
    bool appx_ok = run_hidden_powershell(ps_rm, appx_err, sizeof(appx_err));

    /* 2. Remove all classic HKCU context menu keys */
    bool classic_ok = true;
    for (int i = 0; i < 7; i++) {
        if (!reg_delete_tree_ok(HKEY_CURRENT_USER, k_classic_menu_keys[i])) {
            classic_ok = false;
        }
    }

    /* 3. Optionally remove .kram / .krm file associations */
    bool assoc_ok = true;
    if (remove_krm_assoc) {
        if (!reg_delete_tree_ok(HKEY_CURRENT_USER, L"Software\\Classes\\.kram")) assoc_ok = false;
        if (!reg_delete_tree_ok(HKEY_CURRENT_USER, L"Software\\Classes\\.krm")) assoc_ok = false;
        if (!reg_delete_tree_ok(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive")) assoc_ok = false;
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);

    /* 4. Verify actual post-removal state */
    gui_shell_status_t after;
    gui_shell_get_status(&after);

    if (after.modern_menu || (before.modern_menu && !appx_ok)) {
        if (err_buf) {
            snprintf(err_buf, err_cap, "Failed to remove Windows 11 context menu (%s).",
                     appx_err[0] ? appx_err : "KRAM.ShellExtension still registered");
        }
        return false;
    }
    if (!classic_ok || after.classic_menu) {
        if (err_buf) {
            snprintf(err_buf, err_cap, "Failed to remove one or more classic HKCU context menu registry keys.");
        }
        return false;
    }
    if (remove_krm_assoc && (!assoc_ok || after.krm_assoc)) {
        if (err_buf) {
            snprintf(err_buf, err_cap, "Context menus removed, but failed to remove the .krm file association.");
        }
        return false;
    }
    return true;
}

bool gui_shell_unregister(char *err_buf, size_t err_cap) {
    return gui_shell_unregister_ex(true, err_buf, err_cap);
}
