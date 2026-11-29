#include "gui_internal.h"
#include <stdio.h>

/* ============================================================================
 * Windows 11 Modern Top-Level Context Menu (IExplorerCommand Sparse Package)
 * + Classic HKCU Context Menu & .krm File Association (Zero Admin Required!)
 * ============================================================================ */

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

static bool reg_add_subcmd(const wchar_t *base_key, const wchar_t *id,
                           const wchar_t *label, const wchar_t *icon, const wchar_t *cmd) {
    wchar_t key[512], cmd_key[512];
    swprintf(key, 512, L"%s\\shell\\%s", base_key, id);
    swprintf(cmd_key, 512, L"%s\\command", key);
    if (!reg_set_str(HKEY_CURRENT_USER, key, L"MUIVerb", label)) return false;
    if (icon && icon[0]) reg_set_str(HKEY_CURRENT_USER, key, L"Icon", icon);
    return reg_set_str(HKEY_CURRENT_USER, cmd_key, NULL, cmd);
}

static bool run_hidden_powershell(const wchar_t *ps_cmd) {
    wchar_t cmdline[2048];
    swprintf(cmdline, 2048, L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -Command \"%s\"", ps_cmd);
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(NULL, cmdline, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD ec = 1;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (ec == 0);
}

static bool register_pack_menu(const wchar_t *root_key, const wchar_t *exe_path, const wchar_t *icon) {
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"MUIVerb", L"KRAM")) return false;
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"Icon", icon)) return false;
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"SubCommands", L"")) return false;

    wchar_t cmd[1024];
    swprintf(cmd, 1024, L"\"%s\" --pack-dialog \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"01_add", L"Add to archive...", icon, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --quick-pack krm \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"02_krm", L"Add to .krm (KRAM Max)", icon, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --quick-pack zip \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"03_zip", L"Add to .zip (ZIP)", icon, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --quick-pack rar \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"04_rar", L"Add to .rar (RAR5)", icon, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --quick-pack arj \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"05_arj", L"Add to .arj (ARJ)", icon, cmd)) return false;

    return true;
}

static bool register_archive_menu(const wchar_t *ext, const wchar_t *exe_path, const wchar_t *icon, bool can_convert) {
    wchar_t root_key[512];
    swprintf(root_key, 512, L"Software\\Classes\\SystemFileAssociations\\%s\\shell\\KRAM_Extract", ext);
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"MUIVerb", L"KRAM Archive")) return false;
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"Icon", icon)) return false;
    if (!reg_set_str(HKEY_CURRENT_USER, root_key, L"SubCommands", L"")) return false;

    wchar_t cmd[1024];
    swprintf(cmd, 1024, L"\"%s\" \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"01_open", L"Open with KRAM", icon, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --extract-dialog \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"02_extract_to", L"Extract files...", icon, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --extract-here \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"03_extract_here", L"Extract Here", icon, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --extract-folder \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"04_extract_sub", L"Extract to subfolder\\", icon, cmd)) return false;

    swprintf(cmd, 1024, L"\"%s\" --verify \"%%1\"", exe_path);
    if (!reg_add_subcmd(root_key, L"05_test", L"Test archive", icon, cmd)) return false;

    if (can_convert) {
        swprintf(cmd, 1024, L"\"%s\" --convert-krm \"%%1\"", exe_path);
        if (!reg_add_subcmd(root_key, L"06_convert", L"Shrink to .krm (KRAM Max)", icon, cmd)) return false;
    }
    return true;
}

bool gui_shell_is_registered(void) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\*\\shell\\KRAM", 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        RegCloseKey(hk);
        return true;
    }
    return false;
}

bool gui_shell_register(char *err_buf, size_t err_cap) {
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

    wchar_t icon[MAX_PATH * 2 + 16];
    swprintf(icon, MAX_PATH * 2 + 16, L"\"%s\",0", exe_path);

    /* 1. Register Windows 11 Top-Level Modern Context Menu (Sparse Package + KramShellExt.dll) */
    wchar_t manifest[MAX_PATH * 2], dll_path[MAX_PATH * 2];
    swprintf(manifest, MAX_PATH * 2, L"%s\\shell_pkg\\AppxManifest.xml", exe_dir);
    swprintf(dll_path, MAX_PATH * 2, L"%s\\KramShellExt.dll", exe_dir);
    if (GetFileAttributesW(manifest) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(dll_path) != INVALID_FILE_ATTRIBUTES) {
        wchar_t ps[1800];
        swprintf(ps, 1800,
                 L"Get-AppxPackage KRAM.ShellExtension -ErrorAction SilentlyContinue | Remove-AppxPackage -ErrorAction SilentlyContinue; "
                 L"Add-AppxPackage -Register '%s' -ExternalLocation '%s'",
                 manifest, exe_dir);
        run_hidden_powershell(ps);
    }

    /* 2. Also register classic HKCU cascading menus (Windows 10 + Win11 "Show more options") */
    if (!register_pack_menu(L"Software\\Classes\\*\\shell\\KRAM", exe_path, icon) ||
        !register_pack_menu(L"Software\\Classes\\Directory\\shell\\KRAM", exe_path, icon)) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed writing HKCU file/folder shell keys.");
        return false;
    }

    const wchar_t *exts[4] = { L".krm", L".zip", L".rar", L".arj" };
    for (int i = 0; i < 4; i++) {
        if (!register_archive_menu(exts[i], exe_path, icon, i != 0)) {
            if (err_buf) snprintf(err_buf, err_cap, "Failed writing archive association shell keys.");
            return false;
        }
    }

    /* 3. .krm default file association & custom icon */
    wchar_t open_cmd[1024];
    swprintf(open_cmd, 1024, L"\"%s\" \"%%1\"", exe_path);
    reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\.krm", NULL, L"KRAM.Archive");
    reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive", NULL, L"KRAM Compressed Archive");
    reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive\\DefaultIcon", NULL, icon);
    reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive\\shell\\open\\command", NULL, open_cmd);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return true;
}

bool gui_shell_unregister(char *err_buf, size_t err_cap) {
    (void)err_buf; (void)err_cap;
    run_hidden_powershell(L"Get-AppxPackage KRAM.ShellExtension -ErrorAction SilentlyContinue | Remove-AppxPackage -ErrorAction SilentlyContinue");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\*\\shell\\KRAM");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\KRAM");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\SystemFileAssociations\\.krm\\shell\\KRAM_Extract");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\SystemFileAssociations\\.zip\\shell\\KRAM_Extract");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\SystemFileAssociations\\.rar\\shell\\KRAM_Extract");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\SystemFileAssociations\\.arj\\shell\\KRAM_Extract");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\.krm");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive");
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return true;
}
