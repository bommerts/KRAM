#ifndef COBJMACROS
#define COBJMACROS
#endif

#include "gui_internal.h"
#include <tlhelp32.h>
#include <roapi.h>
#include <winstring.h>
#include <asyncinfo.h>
#include <windows.foundation.h>
#include <windows.applicationmodel.h>
#include <windows.management.deployment.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

/* ============================================================================
 * Windows 11 Modern Top-Level Context Menu (IExplorerCommand Sparse Package)
 * + Classic HKCU Context Menu & .kram/.krm File Association (Zero Admin!)
 *
 * Uses native WinRT Windows.Management.Deployment.PackageManager directly in
 * pure C (no powershell.exe startup overhead) and pre-stops any idle
 * KRAM.ShellExtension dllhost.exe COM surrogate so Windows AppX deployment
 * never stalls for 30 seconds on a PLM Quiesce timeout.
 * ============================================================================ */

#define KRAM_PKG_NAME          L"KRAM.ShellExtension"
#define KRAM_PKG_PUBLISHER     L"CN=KRAM"
#define KRAM_PKG_PREFIX        L"KRAM.ShellExtension_"
#define KRAM_PKG_PREFIX_LEN    20
#define KRAM_APPX_TIMEOUT_MS   60000U
#define KRAM_MAX_PKGS          16

static const wchar_t * const k_repo_packages_key =
    L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages";

static const wchar_t * const k_packaged_com_key =
    L"Software\\Classes\\PackagedCom\\Package";

static const wchar_t * const k_classic_menu_keys[7] = {
    L"Software\\Classes\\*\\shell\\KRAM",
    L"Software\\Classes\\Directory\\shell\\KRAM",
    L"Software\\Classes\\SystemFileAssociations\\.kram\\shell\\KRAM_Extract",
    L"Software\\Classes\\SystemFileAssociations\\.krm\\shell\\KRAM_Extract",
    L"Software\\Classes\\SystemFileAssociations\\.zip\\shell\\KRAM_Extract",
    L"Software\\Classes\\SystemFileAssociations\\.rar\\shell\\KRAM_Extract",
    L"Software\\Classes\\SystemFileAssociations\\.arj\\shell\\KRAM_Extract"
};

/* ============================================================================
 * Exact WinRT / COM Interface GUIDs (avoids linking runtimeobject.lib/uuid.lib)
 * ============================================================================ */
static const GUID KRAM_IID_IUnknown =
    { 0x00000000, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID KRAM_IID_IAgileObject =
    { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };
static const GUID KRAM_IID_IAsyncInfo =
    { 0x00000036, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID KRAM_IID_IUriRuntimeClassFactory =
    { 0x44a9796f, 0x723e, 0x4fdf, { 0xa2, 0x18, 0x03, 0x3e, 0x75, 0xb0, 0xc0, 0x84 } };
static const GUID KRAM_IID_IPackageManager =
    { 0x9a7d4b65, 0x5e8f, 0x4fc7, { 0xa2, 0xe5, 0x7f, 0x69, 0x25, 0xcb, 0x8b, 0x53 } };
static const GUID KRAM_IID_IPackageManager2 =
    { 0xf7aad08d, 0x0840, 0x46f2, { 0xb5, 0xd8, 0xca, 0xd4, 0x76, 0x93, 0xa0, 0x95 } };
static const GUID KRAM_IID_IPackageManager9 =
    { 0x1aa79035, 0xcc71, 0x4b2e, { 0x80, 0xa6, 0xc7, 0x04, 0x1d, 0x85, 0x79, 0xa7 } };
static const GUID KRAM_IID_IRegisterPackageOptions =
    { 0x677112a7, 0x50d4, 0x496c, { 0x84, 0x15, 0x06, 0x02, 0xb4, 0xc6, 0xd3, 0xbf } };
static const GUID KRAM_IID_DeployCompletedHandler =
    { 0x6e1c7129, 0x61e0, 0x5d88, { 0x9f, 0xd4, 0xf3, 0xce, 0x65, 0xa0, 0x57, 0x19 } };
static const GUID KRAM_IID_IPackage3 =
    { 0x5f738b61, 0xf86a, 0x4917, { 0x93, 0xd1, 0xf1, 0xee, 0x9d, 0x3b, 0x35, 0xd9 } };
static const GUID KRAM_IID_IPackage8 =
    { 0x2c584f7b, 0xce2a, 0x4be6, { 0xa0, 0x93, 0x77, 0xcf, 0xbb, 0x2a, 0x7e, 0xa1 } };

typedef __x_ABI_CWindows_CFoundation_CIUriRuntimeClassFactory  kram_uri_factory_t;
typedef __x_ABI_CWindows_CFoundation_CIUriRuntimeClass         kram_uri_t;
typedef __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager           kram_pm_t;
typedef __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager2          kram_pm2_t;
typedef __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager9          kram_pm9_t;
typedef __x_ABI_CWindows_CManagement_CDeployment_CIRegisterPackageOptions   kram_reg_opts_t;
typedef __x_ABI_CWindows_CManagement_CDeployment_CIDeploymentResult         kram_deploy_res_t;
typedef __FIAsyncOperationWithProgress_2_Windows__CManagement__CDeployment__CDeploymentResult_Windows__CManagement__CDeployment__CDeploymentProgress kram_deploy_op_t;
typedef __FIAsyncOperationWithProgressCompletedHandler_2_Windows__CManagement__CDeployment__CDeploymentResult_Windows__CManagement__CDeployment__CDeploymentProgress kram_deploy_cb_t;
typedef __FIAsyncOperationWithProgressCompletedHandler_2_Windows__CManagement__CDeployment__CDeploymentResult_Windows__CManagement__CDeployment__CDeploymentProgressVtbl kram_deploy_cb_vtbl_t;
typedef __FIIterable_1_Windows__CApplicationModel__CPackage    kram_pkg_iterable_t;
typedef __FIIterator_1_Windows__CApplicationModel__CPackage    kram_pkg_iterator_t;
typedef __x_ABI_CWindows_CApplicationModel_CIPackage           kram_pkg_t;
typedef __x_ABI_CWindows_CApplicationModel_CIPackage3          kram_pkg3_t;
typedef __x_ABI_CWindows_CApplicationModel_CIPackage8          kram_pkg8_t;
typedef __x_ABI_CWindows_CApplicationModel_CIPackageId         kram_pkg_id_t;
typedef __x_ABI_CWindows_CApplicationModel_CIPackageStatus     kram_pkg_status_t;

/* Dynamically loaded combase.dll WinRT entry points */
typedef HRESULT (WINAPI *pfn_RoInitialize)(RO_INIT_TYPE);
typedef void    (WINAPI *pfn_RoUninitialize)(void);
typedef HRESULT (WINAPI *pfn_RoActivateInstance)(HSTRING, IInspectable **);
typedef HRESULT (WINAPI *pfn_RoGetActivationFactory)(HSTRING, REFIID, void **);
typedef HRESULT (WINAPI *pfn_WindowsCreateString)(PCNZWCH, UINT32, HSTRING *);
typedef HRESULT (WINAPI *pfn_WindowsDeleteString)(HSTRING);
typedef PCWSTR  (WINAPI *pfn_WindowsGetStringRawBuffer)(HSTRING, UINT32 *);
typedef LONG    (WINAPI *pfn_GetPackageFullName)(HANDLE, UINT32 *, PWSTR);

typedef struct {
    HMODULE h_combase;
    bool    loaded_combase;
    pfn_RoInitialize              RoInitialize;
    pfn_RoUninitialize            RoUninitialize;
    pfn_RoActivateInstance        RoActivateInstance;
    pfn_RoGetActivationFactory    RoGetActivationFactory;
    pfn_WindowsCreateString       WindowsCreateString;
    pfn_WindowsDeleteString       WindowsDeleteString;
    pfn_WindowsGetStringRawBuffer WindowsGetStringRawBuffer;
} winrt_api_t;

static bool guid_eq(const GUID *a, const GUID *b) {
    return (memcmp(a, b, sizeof(GUID)) == 0);
}

static bool winrt_load(winrt_api_t *api) {
    memset(api, 0, sizeof(*api));
    api->h_combase = GetModuleHandleW(L"combase.dll");
    if (!api->h_combase) {
        api->h_combase = LoadLibraryW(L"combase.dll");
        api->loaded_combase = (api->h_combase != NULL);
    }
    if (!api->h_combase) return false;

    api->RoInitialize              = (pfn_RoInitialize)GetProcAddress(api->h_combase, "RoInitialize");
    api->RoUninitialize            = (pfn_RoUninitialize)GetProcAddress(api->h_combase, "RoUninitialize");
    api->RoActivateInstance        = (pfn_RoActivateInstance)GetProcAddress(api->h_combase, "RoActivateInstance");
    api->RoGetActivationFactory    = (pfn_RoGetActivationFactory)GetProcAddress(api->h_combase, "RoGetActivationFactory");
    api->WindowsCreateString       = (pfn_WindowsCreateString)GetProcAddress(api->h_combase, "WindowsCreateString");
    api->WindowsDeleteString       = (pfn_WindowsDeleteString)GetProcAddress(api->h_combase, "WindowsDeleteString");
    api->WindowsGetStringRawBuffer = (pfn_WindowsGetStringRawBuffer)GetProcAddress(api->h_combase, "WindowsGetStringRawBuffer");

    if (!api->RoInitialize || !api->RoUninitialize || !api->RoActivateInstance ||
        !api->RoGetActivationFactory || !api->WindowsCreateString ||
        !api->WindowsDeleteString || !api->WindowsGetStringRawBuffer) {
        if (api->loaded_combase) FreeLibrary(api->h_combase);
        memset(api, 0, sizeof(*api));
        return false;
    }
    return true;
}

static void winrt_unload(winrt_api_t *api) {
    if (api && api->loaded_combase && api->h_combase) {
        FreeLibrary(api->h_combase);
    }
    if (api) memset(api, 0, sizeof(*api));
}

static HSTRING winrt_hstr(const winrt_api_t *api, const wchar_t *ws) {
    HSTRING hs = NULL;
    if (!ws || !ws[0]) return NULL;
    if (FAILED(api->WindowsCreateString(ws, (UINT32)wcslen(ws), &hs))) return NULL;
    return hs;
}

static void winrt_hstr_copy(const winrt_api_t *api, HSTRING hs, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!hs) return;
    UINT32 len = 0;
    PCWSTR raw = api->WindowsGetStringRawBuffer(hs, &len);
    if (!raw || len == 0) return;
    size_t n = (len < cap - 1) ? (size_t)len : (cap - 1);
    memcpy(out, raw, n * sizeof(wchar_t));
    out[n] = 0;
}

/* ============================================================================
 * Registry & String Helpers
 * ============================================================================ */
static bool reg_set_str(HKEY root, const wchar_t *subkey, const wchar_t *name, const wchar_t *val) {
    HKEY hk = NULL;
    if (RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &hk, NULL) != ERROR_SUCCESS) {
        return false;
    }
    DWORD bytes = (DWORD)((wcslen(val) + 1) * sizeof(wchar_t));
    /* Skip redundant writes when the exact REG_SZ value is already set */
    wchar_t cur[1024];
    DWORD cur_type = 0;
    DWORD cur_cb = sizeof(cur);
    if (bytes <= sizeof(cur) &&
        RegQueryValueExW(hk, name, NULL, &cur_type, (LPBYTE)cur, &cur_cb) == ERROR_SUCCESS &&
        cur_type == REG_SZ && cur_cb == bytes && memcmp(cur, val, bytes) == 0) {
        RegCloseKey(hk);
        return true;
    }
    LONG rc = RegSetValueExW(hk, name, 0, REG_SZ, (const BYTE *)val, bytes);
    RegCloseKey(hk);
    return (rc == ERROR_SUCCESS);
}

static bool reg_get_str(HKEY root, const wchar_t *subkey, const wchar_t *name, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return false;
    DWORD type = 0;
    DWORD cb = (DWORD)((cap - 1) * sizeof(wchar_t));
    LONG rc = RegQueryValueExW(hk, name, NULL, &type, (LPBYTE)out, &cb);
    RegCloseKey(hk);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        out[0] = 0;
        return false;
    }
    out[cap - 1] = 0;
    return true;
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
    wchar_t buf[128] = {0};
    if (!reg_get_str(root, subkey, NULL, buf, 128)) return false;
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

static bool reg_set_none(HKEY root, const wchar_t *subkey, const wchar_t *name) {
    HKEY hk = NULL;
    if (RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &hk, NULL) != ERROR_SUCCESS) {
        return false;
    }
    DWORD cur_type = 0, cur_cb = 0;
    if (RegQueryValueExW(hk, name, NULL, &cur_type, NULL, &cur_cb) == ERROR_SUCCESS &&
        cur_type == REG_NONE && cur_cb == 0) {
        RegCloseKey(hk);
        return true;
    }
    LONG rc = RegSetValueExW(hk, name, 0, REG_NONE, NULL, 0);
    RegCloseKey(hk);
    return (rc == ERROR_SUCCESS);
}

static bool reg_delete_value_ok(HKEY root, const wchar_t *subkey, const wchar_t *name) {
    HKEY hk = NULL;
    LONG rc = RegOpenKeyExW(root, subkey, 0, KEY_SET_VALUE, &hk);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return true;
    if (rc != ERROR_SUCCESS) return false;
    rc = RegDeleteValueW(hk, name);
    RegCloseKey(hk);
    return (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND);
}

/* Query Windows' actual effective default handler via shlwapi!AssocQueryStringW */
static bool is_ext_effective_kram(const wchar_t *ext, const wchar_t *expected_progid) {
    typedef HRESULT (WINAPI *pfn_AssocQueryStringW)(DWORD, DWORD, LPCWSTR, LPCWSTR, LPWSTR, DWORD *);
    static pfn_AssocQueryStringW s_fn = NULL;
    static bool s_resolved = false;
    if (!s_resolved) {
        HMODULE h_sh = GetModuleHandleW(L"shlwapi.dll");
        if (!h_sh) h_sh = LoadLibraryW(L"shlwapi.dll");
        if (h_sh) s_fn = (pfn_AssocQueryStringW)GetProcAddress(h_sh, "AssocQueryStringW");
        s_resolved = true;
    }
    if (!s_fn) {
        wchar_t key[128];
        swprintf(key, 128, L"Software\\Classes\\%s", ext);
        return reg_default_equals(HKEY_CURRENT_USER, key, expected_progid);
    }

    /* ASSOCF_NOFIXUPS (0x100) | ASSOCF_INIT_IGNOREUNKNOWN (0x400); ASSOCSTR_PROGID = 20 */
    const DWORD flags = 0x00000100u | 0x00000400u;
    wchar_t buf[MAX_PATH * 2];
    DWORD cch = MAX_PATH * 2;
    if (SUCCEEDED(s_fn(flags, 20u, ext, L"open", buf, &cch)) && buf[0]) {
        if (_wcsicmp(buf, expected_progid) == 0) return true;
    }
    /* Also check ASSOCSTR_EXECUTABLE (2) in case user chose kramgui.exe directly via Open With */
    cch = MAX_PATH * 2;
    if (SUCCEEDED(s_fn(flags, 2u, ext, L"open", buf, &cch)) && buf[0]) {
        const wchar_t *base = wcsrchr(buf, L'\\');
        base = base ? (base + 1) : buf;
        if (_wcsicmp(base, L"kramgui.exe") == 0) return true;
    }
    return false;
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

static bool path_eq_norm_w(const wchar_t *a, const wchar_t *b) {
    if (!a || !b || !a[0] || !b[0]) return false;
    if (_wcsnicmp(a, L"\\\\?\\", 4) == 0) a += 4;
    if (_wcsnicmp(b, L"\\\\?\\", 4) == 0) b += 4;
    size_t la = wcslen(a);
    size_t lb = wcslen(b);
    while (la > 3 && (a[la - 1] == L'\\' || a[la - 1] == L'/')) la--;
    while (lb > 3 && (b[lb - 1] == L'\\' || b[lb - 1] == L'/')) lb--;
    if (la != lb) return false;
    for (size_t i = 0; i < la; i++) {
        wchar_t ca = (a[i] == L'/') ? L'\\' : (wchar_t)towlower(a[i]);
        wchar_t cb = (b[i] == L'/') ? L'\\' : (wchar_t)towlower(b[i]);
        if (ca != cb) return false;
    }
    return true;
}

static bool is_windows_11_or_later(void) {
    typedef LONG (WINAPI *pfn_RtlGetVersion)(OSVERSIONINFOW *);
    HMODULE h_nt = GetModuleHandleW(L"ntdll.dll");
    if (!h_nt) return true;
    pfn_RtlGetVersion fn = (pfn_RtlGetVersion)GetProcAddress(h_nt, "RtlGetVersion");
    if (!fn) return true;
    OSVERSIONINFOW osv;
    memset(&osv, 0, sizeof(osv));
    osv.dwOSVersionInfoSize = sizeof(osv);
    if (fn(&osv) != 0) return true;
    return (osv.dwMajorVersion > 10 || (osv.dwMajorVersion == 10 && osv.dwBuildNumber >= 22000));
}

/* Parse Identity Version="x.y.z.w" from AppxManifest.xml */
static bool parse_manifest_version(const wchar_t *manifest_path, wchar_t *out_ver, size_t cap) {
    if (!out_ver || cap == 0) return false;
    out_ver[0] = 0;
    HANDLE hf = CreateFileW(manifest_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    char buf[4096];
    DWORD got = 0;
    BOOL ok = ReadFile(hf, buf, sizeof(buf) - 1, &got, NULL);
    CloseHandle(hf);
    if (!ok || got == 0) return false;
    buf[got] = '\0';

    const char *id = strstr(buf, "<Identity");
    if (!id) return false;
    const char *end = strchr(id, '>');
    const char *v = strstr(id, "Version=\"");
    if (!v || (end && v > end)) return false;
    v += 9;
    size_t o = 0;
    while (*v && *v != '"' && o + 1 < cap) {
        unsigned char c = (unsigned char)*v++;
        if ((c >= '0' && c <= '9') || c == '.') out_ver[o++] = (wchar_t)c;
        else break;
    }
    out_ver[o] = 0;
    return (o > 0);
}

/* Convert local/UNC Windows filesystem path to RFC 3986 file:// URI (UTF-8 percent-encoded) */
static bool path_to_file_uri_w(const wchar_t *path, wchar_t *out, size_t cap) {
    if (!path || !path[0] || !out || cap < 16) return false;
    if (_wcsnicmp(path, L"\\\\?\\", 4) == 0) path += 4;

    bool is_unc = (path[0] == L'\\' && path[1] == L'\\');
    const wchar_t *body = is_unc ? (path + 2) : path;
    const wchar_t *prefix = is_unc ? L"file://" : L"file:///";

    int u8_len = WideCharToMultiByte(CP_UTF8, 0, body, -1, NULL, 0, NULL, NULL);
    if (u8_len <= 1) return false;
    char *u8 = (char *)malloc((size_t)u8_len);
    if (!u8) return false;
    WideCharToMultiByte(CP_UTF8, 0, body, -1, u8, u8_len, NULL, NULL);

    static const wchar_t hex[17] = L"0123456789ABCDEF";
    size_t o = wcslen(prefix);
    if (o + 1 >= cap) { free(u8); return false; }
    memcpy(out, prefix, o * sizeof(wchar_t));

    for (int i = 0; u8[i] != '\0'; i++) {
        unsigned char c = (unsigned char)u8[i];
        if (c == '\\' || c == '/') {
            if (o + 1 >= cap) { free(u8); return false; }
            out[o++] = L'/';
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                   c == '.' || c == '~' || c == ':' || c == '!' ||
                   c == '$' || c == '&' || c == '\'' || c == '(' ||
                   c == ')' || c == '*' || c == '+' || c == ',' ||
                   c == ';' || c == '=' || c == '@') {
            if (o + 1 >= cap) { free(u8); return false; }
            out[o++] = (wchar_t)c;
        } else {
            if (o + 3 >= cap) { free(u8); return false; }
            out[o++] = L'%';
            out[o++] = hex[(c >> 4) & 0x0F];
            out[o++] = hex[c & 0x0F];
        }
    }
    out[o] = 0;
    free(u8);
    return true;
}

/* ============================================================================
 * Stop Idle KRAM.ShellExtension COM Surrogate (dllhost.exe)
 *
 * When Windows removes or updates a sparse package whose <com:SurrogateServer>
 * dllhost.exe is alive, Windows PLM waits 30 seconds for Quiesce before
 * forcibly killing dllhost.exe (Application Hang Event 1002). Stopping only
 * our own stateless dllhost.exe surrogate beforehand eliminates the 30s stall
 * and immediately unlocks KramShellExt.dll for reloads and updates.
 * ============================================================================ */
static void stop_kram_shell_surrogates(void) {
    HMODULE h_k32 = GetModuleHandleW(L"kernel32.dll");
    if (!h_k32) return;
    pfn_GetPackageFullName fn_get_pkg =
        (pfn_GetPackageFullName)GetProcAddress(h_k32, "GetPackageFullName");
    if (!fn_get_pkg) return;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    DWORD self_pid = GetCurrentProcessId();
    HANDLE killed[32];
    DWORD killed_cnt = 0;

    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == self_pid) continue;
            if (_wcsicmp(pe.szExeFile, L"dllhost.exe") != 0) continue;

            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE,
                                    FALSE, pe.th32ProcessID);
            if (!hp) continue;

            wchar_t full_name[256];
            UINT32 len = 256;
            LONG rc = fn_get_pkg(hp, &len, full_name);
            if (rc == ERROR_SUCCESS &&
                _wcsnicmp(full_name, KRAM_PKG_PREFIX, KRAM_PKG_PREFIX_LEN) == 0) {
                TerminateProcess(hp, 0);
                if (killed_cnt < 32) {
                    killed[killed_cnt++] = hp;
                    hp = NULL;
                } else {
                    WaitForSingleObject(hp, 1000);
                }
            }
            if (hp) CloseHandle(hp);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (killed_cnt > 0) {
        WaitForMultipleObjects(killed_cnt, killed, TRUE, 2000);
        for (DWORD i = 0; i < killed_cnt; i++) CloseHandle(killed[i]);
    }
}

/* ============================================================================
 * Pure-C Agile WinRT Async Completion Handler (zero polling)
 * ============================================================================ */
typedef struct {
    const kram_deploy_cb_vtbl_t *lpVtbl;
    volatile LONG ref;
    HANDLE h_event;
    volatile LONG status;
} deploy_cb_t;

static HRESULT STDMETHODCALLTYPE deploy_cb_qi(kram_deploy_cb_t *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (guid_eq(riid, &KRAM_IID_IUnknown) ||
        guid_eq(riid, &KRAM_IID_IAgileObject) ||
        guid_eq(riid, &KRAM_IID_DeployCompletedHandler)) {
        *ppv = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE deploy_cb_addref(kram_deploy_cb_t *This) {
    deploy_cb_t *self = (deploy_cb_t *)This;
    return (ULONG)InterlockedIncrement(&self->ref);
}

static ULONG STDMETHODCALLTYPE deploy_cb_release(kram_deploy_cb_t *This) {
    deploy_cb_t *self = (deploy_cb_t *)This;
    ULONG r = (ULONG)InterlockedDecrement(&self->ref);
    if (r == 0) {
        if (self->h_event) CloseHandle(self->h_event);
        free(self);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE deploy_cb_invoke(kram_deploy_cb_t *This,
                                                  kram_deploy_op_t *op,
                                                  AsyncStatus status) {
    (void)op;
    deploy_cb_t *self = (deploy_cb_t *)This;
    InterlockedExchange(&self->status, (LONG)status);
    if (self->h_event) SetEvent(self->h_event);
    return S_OK;
}

static const kram_deploy_cb_vtbl_t g_deploy_cb_vtbl = {
    deploy_cb_qi,
    deploy_cb_addref,
    deploy_cb_release,
    deploy_cb_invoke
};

static void format_hr_error(HRESULT hr, char *out, size_t cap) {
    if (!out || cap == 0) return;
    wchar_t wbuf[256] = {0};
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, (DWORD)hr, 0, wbuf, 255, NULL);
    if (n > 0) {
        char abuf[256] = {0};
        WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, abuf, (int)sizeof(abuf), NULL, NULL);
        sanitize_single_line(abuf);
        if (abuf[0]) {
            snprintf(out, cap, "%s (0x%08lX)", abuf, (unsigned long)hr);
            return;
        }
    }
    snprintf(out, cap, "Windows AppX error 0x%08lX", (unsigned long)hr);
}

static bool await_deploy_op(const winrt_api_t *api, kram_deploy_op_t *op,
                            HRESULT *out_ext_hr, char *err_out, size_t err_cap) {
    if (out_ext_hr) *out_ext_hr = S_OK;
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!op) {
        if (err_out) snprintf(err_out, err_cap, "AppX deployment did not start.");
        return false;
    }

    deploy_cb_t *cb = (deploy_cb_t *)calloc(1, sizeof(deploy_cb_t));
    if (!cb) {
        if (err_out) snprintf(err_out, err_cap, "Out of memory waiting for AppX deployment.");
        return false;
    }
    cb->lpVtbl = &g_deploy_cb_vtbl;
    cb->ref = 1;
    cb->status = (LONG)Started;
    cb->h_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!cb->h_event) {
        free(cb);
        if (err_out) snprintf(err_out, err_cap, "Failed to create AppX wait event.");
        return false;
    }

    HRESULT hr = op->lpVtbl->put_Completed(op, (kram_deploy_cb_t *)cb);
    if (FAILED(hr)) {
        cb->lpVtbl->Release((kram_deploy_cb_t *)cb);
        if (out_ext_hr) *out_ext_hr = hr;
        format_hr_error(hr, err_out, err_cap);
        return false;
    }

    DWORD w = WaitForSingleObject(cb->h_event, KRAM_APPX_TIMEOUT_MS);
    AsyncStatus st = (AsyncStatus)InterlockedCompareExchange(&cb->status, 0, 0);
    cb->lpVtbl->Release((kram_deploy_cb_t *)cb);

    IAsyncInfo *info = NULL;
    if (w == WAIT_TIMEOUT) {
        if (SUCCEEDED(op->lpVtbl->QueryInterface(op, &KRAM_IID_IAsyncInfo, (void **)&info)) && info) {
            info->lpVtbl->Cancel(info);
            info->lpVtbl->Close(info);
            info->lpVtbl->Release(info);
        }
        if (out_ext_hr) *out_ext_hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (err_out) snprintf(err_out, err_cap, "Timed out waiting for Windows AppX shell registration.");
        return false;
    }

    HRESULT info_hr = S_OK;
    if (SUCCEEDED(op->lpVtbl->QueryInterface(op, &KRAM_IID_IAsyncInfo, (void **)&info)) && info) {
        AsyncStatus cur_st = st;
        if (SUCCEEDED(info->lpVtbl->get_Status(info, &cur_st))) st = cur_st;
        info->lpVtbl->get_ErrorCode(info, &info_hr);
    }

    kram_deploy_res_t *res = NULL;
    HRESULT res_hr = op->lpVtbl->GetResults(op, &res);
    HRESULT ext_hr = S_OK;
    char text_buf[256] = {0};

    if (res) {
        res->lpVtbl->get_ExtendedErrorCode(res, &ext_hr);
        HSTRING hs_err = NULL;
        if (SUCCEEDED(res->lpVtbl->get_ErrorText(res, &hs_err)) && hs_err) {
            UINT32 len = 0;
            PCWSTR raw = api->WindowsGetStringRawBuffer(hs_err, &len);
            if (raw && len > 0) {
                WideCharToMultiByte(CP_UTF8, 0, raw, (int)len, text_buf, (int)sizeof(text_buf) - 1, NULL, NULL);
                text_buf[sizeof(text_buf) - 1] = '\0';
                sanitize_single_line(text_buf);
            }
            api->WindowsDeleteString(hs_err);
        }
        res->lpVtbl->Release(res);
    }

    if (info) {
        info->lpVtbl->Close(info);
        info->lpVtbl->Release(info);
    }

    if (st == Completed && SUCCEEDED(res_hr) && SUCCEEDED(ext_hr)) {
        return true;
    }

    HRESULT final_hr = FAILED(ext_hr) ? ext_hr : (FAILED(info_hr) ? info_hr : res_hr);
    if (SUCCEEDED(final_hr)) final_hr = E_FAIL;
    if (out_ext_hr) *out_ext_hr = final_hr;

    if (err_out && err_cap > 0) {
        if (text_buf[0]) snprintf(err_out, err_cap, "%s", text_buf);
        else format_hr_error(final_hr, err_out, err_cap);
    }
    return false;
}

static kram_uri_t *winrt_make_file_uri(const winrt_api_t *api, kram_uri_factory_t *uf, const wchar_t *path) {
    wchar_t uri_w[MAX_PATH * 6];
    if (!path_to_file_uri_w(path, uri_w, MAX_PATH * 6)) return NULL;
    HSTRING hs = winrt_hstr(api, uri_w);
    if (!hs) return NULL;
    kram_uri_t *uri = NULL;
    HRESULT hr = uf->lpVtbl->CreateUri(uf, hs, &uri);
    api->WindowsDeleteString(hs);
    return SUCCEEDED(hr) ? uri : NULL;
}

/* ============================================================================
 * Installed KRAM.ShellExtension Enumeration & Operations
 * ============================================================================ */
typedef struct {
    wchar_t full_name[256];
    wchar_t inst_path[MAX_PATH * 2];
    wchar_t ext_path[MAX_PATH * 2];
    bool    status_ok;
} kram_pkg_info_t;

static void append_unique_pkg(kram_pkg_info_t *list, int *count, const kram_pkg_info_t *item) {
    if (*count >= KRAM_MAX_PKGS || !item->full_name[0]) return;
    for (int i = 0; i < *count; i++) {
        if (_wcsicmp(list[i].full_name, item->full_name) == 0) return;
    }
    list[(*count)++] = *item;
}

static int find_installed_kram_pkgs(const winrt_api_t *api, kram_pm_t *pm,
                                    kram_pkg_info_t *out, int max_out) {
    int cnt = 0;
    if (max_out > KRAM_MAX_PKGS) max_out = KRAM_MAX_PKGS;

    if (pm) {
        HSTRING hs_name = winrt_hstr(api, KRAM_PKG_NAME);
        HSTRING hs_pub  = winrt_hstr(api, KRAM_PKG_PUBLISHER);
        kram_pkg_iterable_t *iter_able = NULL;
        /* Empty userSecurityId (NULL HSTRING) queries packages for the current user */
        HRESULT hr = pm->lpVtbl->FindPackagesByUserSecurityIdNamePublisher(
            pm, NULL, hs_name, hs_pub, &iter_able);
        if (hs_name) api->WindowsDeleteString(hs_name);
        if (hs_pub)  api->WindowsDeleteString(hs_pub);

        if (SUCCEEDED(hr) && iter_able) {
            kram_pkg_iterator_t *it = NULL;
            if (SUCCEEDED(iter_able->lpVtbl->First(iter_able, &it)) && it) {
                boolean has_cur = FALSE;
                while (cnt < max_out &&
                       SUCCEEDED(it->lpVtbl->get_HasCurrent(it, &has_cur)) && has_cur) {
                    kram_pkg_t *pkg = NULL;
                    if (SUCCEEDED(it->lpVtbl->get_Current(it, &pkg)) && pkg) {
                        kram_pkg_info_t info;
                        memset(&info, 0, sizeof(info));

                        kram_pkg_id_t *pid = NULL;
                        if (SUCCEEDED(pkg->lpVtbl->get_Id(pkg, &pid)) && pid) {
                            HSTRING hs_fn = NULL;
                            if (SUCCEEDED(pid->lpVtbl->get_FullName(pid, &hs_fn)) && hs_fn) {
                                winrt_hstr_copy(api, hs_fn, info.full_name, 256);
                                api->WindowsDeleteString(hs_fn);
                            }
                            pid->lpVtbl->Release(pid);
                        }

                        kram_pkg3_t *pkg3 = NULL;
                        if (SUCCEEDED(pkg->lpVtbl->QueryInterface(pkg, &KRAM_IID_IPackage3, (void **)&pkg3)) && pkg3) {
                            kram_pkg_status_t *ps = NULL;
                            if (SUCCEEDED(pkg3->lpVtbl->get_Status(pkg3, &ps)) && ps) {
                                boolean ok = FALSE;
                                if (SUCCEEDED(ps->lpVtbl->VerifyIsOK(ps, &ok))) info.status_ok = (ok != FALSE);
                                ps->lpVtbl->Release(ps);
                            }
                            pkg3->lpVtbl->Release(pkg3);
                        }

                        kram_pkg8_t *pkg8 = NULL;
                        if (SUCCEEDED(pkg->lpVtbl->QueryInterface(pkg, &KRAM_IID_IPackage8, (void **)&pkg8)) && pkg8) {
                            HSTRING hs_p = NULL;
                            if (SUCCEEDED(pkg8->lpVtbl->get_InstalledPath(pkg8, &hs_p)) && hs_p) {
                                winrt_hstr_copy(api, hs_p, info.inst_path, MAX_PATH * 2);
                                api->WindowsDeleteString(hs_p);
                            }
                            hs_p = NULL;
                            if (SUCCEEDED(pkg8->lpVtbl->get_EffectiveExternalPath(pkg8, &hs_p)) && hs_p) {
                                winrt_hstr_copy(api, hs_p, info.ext_path, MAX_PATH * 2);
                                api->WindowsDeleteString(hs_p);
                            }
                            pkg8->lpVtbl->Release(pkg8);
                        }

                        if (!info.ext_path[0] && info.full_name[0]) {
                            wchar_t rkey[512];
                            swprintf(rkey, 512, L"%s\\%s", k_repo_packages_key, info.full_name);
                            reg_get_str(HKEY_CURRENT_USER, rkey, L"PackageRootFolder",
                                        info.ext_path, MAX_PATH * 2);
                        }

                        append_unique_pkg(out, &cnt, &info);
                        pkg->lpVtbl->Release(pkg);
                    }
                    boolean moved = FALSE;
                    if (FAILED(it->lpVtbl->MoveNext(it, &moved)) || !moved) break;
                }
                it->lpVtbl->Release(it);
            }
            iter_able->lpVtbl->Release(iter_able);
        }
    }

    /* Also catch any stale HKCU repository entry (e.g. if publisher ever differed) */
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, k_repo_packages_key, 0, KEY_ENUMERATE_SUB_KEYS, &hk) == ERROR_SUCCESS) {
        for (DWORD idx = 0; cnt < max_out; idx++) {
            wchar_t name[256];
            DWORD cch = 256;
            LONG rc = RegEnumKeyExW(hk, idx, name, &cch, NULL, NULL, NULL, NULL);
            if (rc == ERROR_NO_MORE_ITEMS) break;
            if (rc == ERROR_SUCCESS && cch >= KRAM_PKG_PREFIX_LEN &&
                _wcsnicmp(name, KRAM_PKG_PREFIX, KRAM_PKG_PREFIX_LEN) == 0) {
                kram_pkg_info_t info;
                memset(&info, 0, sizeof(info));
                wcsncpy(info.full_name, name, 255);
                wchar_t rkey[512];
                swprintf(rkey, 512, L"%s\\%s", k_repo_packages_key, name);
                reg_get_str(HKEY_CURRENT_USER, rkey, L"PackageRootFolder", info.ext_path, MAX_PATH * 2);
                append_unique_pkg(out, &cnt, &info);
            }
            if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) break;
        }
        RegCloseKey(hk);
    }

    return cnt;
}

static bool winrt_remove_pkg(const winrt_api_t *api, kram_pm2_t *pm2,
                             const wchar_t *full_name, char *err_out, size_t err_cap) {
    HSTRING hs_fn = winrt_hstr(api, full_name);
    if (!hs_fn) {
        if (err_out) snprintf(err_out, err_cap, "Out of memory allocating package name.");
        return false;
    }
    kram_deploy_op_t *op = NULL;
    HRESULT hr = pm2->lpVtbl->RemovePackageWithOptionsAsync(pm2, hs_fn, RemovalOptions_None, &op);
    api->WindowsDeleteString(hs_fn);
    if (FAILED(hr) || !op) {
        format_hr_error(hr, err_out, err_cap);
        return false;
    }
    bool ok = await_deploy_op(api, op, NULL, err_out, err_cap);
    op->lpVtbl->Release(op);
    return ok;
}

static bool winrt_register_pkg(const winrt_api_t *api, kram_pm9_t *pm9,
                               kram_uri_t *manifest_uri, kram_uri_t *ext_uri,
                               bool dev_mode, bool allow_unsigned,
                               HRESULT *out_ext_hr, char *err_out, size_t err_cap) {
    if (out_ext_hr) *out_ext_hr = S_OK;
    HSTRING hs_cls = winrt_hstr(api, L"Windows.Management.Deployment.RegisterPackageOptions");
    if (!hs_cls) {
        if (err_out) snprintf(err_out, err_cap, "Out of memory creating WinRT options class name.");
        return false;
    }
    IInspectable *insp = NULL;
    HRESULT hr = api->RoActivateInstance(hs_cls, &insp);
    api->WindowsDeleteString(hs_cls);
    if (FAILED(hr) || !insp) {
        if (out_ext_hr) *out_ext_hr = hr;
        format_hr_error(hr, err_out, err_cap);
        return false;
    }

    kram_reg_opts_t *opts = NULL;
    hr = insp->lpVtbl->QueryInterface(insp, &KRAM_IID_IRegisterPackageOptions, (void **)&opts);
    insp->lpVtbl->Release(insp);
    if (FAILED(hr) || !opts) {
        if (out_ext_hr) *out_ext_hr = hr;
        format_hr_error(hr, err_out, err_cap);
        return false;
    }

    opts->lpVtbl->put_ExternalLocationUri(opts, ext_uri);
    opts->lpVtbl->put_DeveloperMode(opts, dev_mode ? TRUE : FALSE);
    opts->lpVtbl->put_ForceAppShutdown(opts, TRUE);
    opts->lpVtbl->put_ForceTargetAppShutdown(opts, TRUE);
    opts->lpVtbl->put_ForceUpdateFromAnyVersion(opts, TRUE);
    if (allow_unsigned) {
        opts->lpVtbl->put_AllowUnsigned(opts, TRUE);
    }

    kram_deploy_op_t *op = NULL;
    hr = pm9->lpVtbl->RegisterPackageByUriAsync(pm9, manifest_uri, opts, &op);
    opts->lpVtbl->Release(opts);
    if (FAILED(hr) || !op) {
        if (out_ext_hr) *out_ext_hr = hr;
        format_hr_error(hr, err_out, err_cap);
        return false;
    }

    bool ok = await_deploy_op(api, op, out_ext_hr, err_out, err_cap);
    op->lpVtbl->Release(op);
    return ok;
}

/* ============================================================================
 * MTA Worker for Native WinRT AppX Registration & Removal
 * ============================================================================ */
typedef struct {
    bool    is_register;
    wchar_t exe_dir[MAX_PATH * 2];
    wchar_t manifest[MAX_PATH * 2];
    bool    ok;
    bool    unsupported_os;
    char    err[256];
} appx_task_t;

static DWORD WINAPI appx_mta_worker(LPVOID arg) {
    appx_task_t *task = (appx_task_t *)arg;
    task->ok = false;
    task->unsupported_os = false;
    task->err[0] = '\0';

    winrt_api_t api;
    if (!winrt_load(&api)) {
        task->unsupported_os = true;
        snprintf(task->err, sizeof(task->err), "Windows Runtime (combase.dll) is unavailable.");
        return 0;
    }

    HRESULT ro_hr = api.RoInitialize(RO_INIT_MULTITHREADED);
    bool did_ro_init = (ro_hr == S_OK || ro_hr == S_FALSE);

    IInspectable *pm_insp = NULL;
    kram_pm_t  *pm  = NULL;
    kram_pm2_t *pm2 = NULL;
    kram_pm9_t *pm9 = NULL;
    kram_uri_factory_t *uf = NULL;
    kram_uri_t *manifest_uri = NULL;
    kram_uri_t *ext_uri = NULL;

    HSTRING hs_pm = winrt_hstr(&api, L"Windows.Management.Deployment.PackageManager");
    HRESULT hr = hs_pm ? api.RoActivateInstance(hs_pm, &pm_insp) : E_OUTOFMEMORY;
    if (hs_pm) api.WindowsDeleteString(hs_pm);
    if (FAILED(hr) || !pm_insp) {
        format_hr_error(hr, task->err, sizeof(task->err));
        goto cleanup;
    }

    hr = pm_insp->lpVtbl->QueryInterface(pm_insp, &KRAM_IID_IPackageManager, (void **)&pm);
    if (FAILED(hr) || !pm) {
        format_hr_error(hr, task->err, sizeof(task->err));
        goto cleanup;
    }
    hr = pm_insp->lpVtbl->QueryInterface(pm_insp, &KRAM_IID_IPackageManager2, (void **)&pm2);
    if (FAILED(hr) || !pm2) {
        format_hr_error(hr, task->err, sizeof(task->err));
        goto cleanup;
    }

    kram_pkg_info_t pkgs[KRAM_MAX_PKGS];
    int pkg_cnt = find_installed_kram_pkgs(&api, pm, pkgs, KRAM_MAX_PKGS);

    if (!task->is_register) {
        if (pkg_cnt == 0) {
            task->ok = true;
            goto cleanup;
        }
        stop_kram_shell_surrogates();
        bool all_ok = true;
        for (int i = 0; i < pkg_cnt; i++) {
            char rerr[256] = {0};
            if (!winrt_remove_pkg(&api, pm2, pkgs[i].full_name, rerr, sizeof(rerr))) {
                all_ok = false;
                if (!task->err[0]) snprintf(task->err, sizeof(task->err), "%s", rerr);
            }
        }
        task->ok = all_ok;
        goto cleanup;
    }

    /* Register flow */
    hr = pm_insp->lpVtbl->QueryInterface(pm_insp, &KRAM_IID_IPackageManager9, (void **)&pm9);
    if (FAILED(hr) || !pm9) {
        task->unsupported_os = true;
        snprintf(task->err, sizeof(task->err), "Sparse AppX packages require Windows 10 2004+ / Windows 11.");
        goto cleanup;
    }

    wchar_t expected_inst[MAX_PATH * 2];
    swprintf(expected_inst, MAX_PATH * 2, L"%s\\shell_pkg", task->exe_dir);

    wchar_t manifest_ver[64] = {0};
    parse_manifest_version(task->manifest, manifest_ver, 64);

    /* Fast path: if the exact version & install paths are already registered and healthy,
     * only recycle any idle dllhost.exe surrogate so updated DLLs reload cleanly. */
    if (pkg_cnt == 1 && manifest_ver[0] && pkgs[0].status_ok) {
        wchar_t ver_prefix[128];
        swprintf(ver_prefix, 128, L"%s%s_", KRAM_PKG_PREFIX, manifest_ver);
        size_t vplen = wcslen(ver_prefix);
        wchar_t pcom_key[512];
        swprintf(pcom_key, 512, L"%s\\%s", k_packaged_com_key, pkgs[0].full_name);

        if (_wcsnicmp(pkgs[0].full_name, ver_prefix, vplen) == 0 &&
            path_eq_norm_w(pkgs[0].ext_path, task->exe_dir) &&
            (!pkgs[0].inst_path[0] || path_eq_norm_w(pkgs[0].inst_path, expected_inst)) &&
            reg_key_exists(HKEY_CURRENT_USER, pcom_key)) {
            stop_kram_shell_surrogates();
            task->ok = true;
            goto cleanup;
        }
    }

    HSTRING hs_uri_cls = winrt_hstr(&api, L"Windows.Foundation.Uri");
    hr = hs_uri_cls
        ? api.RoGetActivationFactory(hs_uri_cls, &KRAM_IID_IUriRuntimeClassFactory, (void **)&uf)
        : E_OUTOFMEMORY;
    if (hs_uri_cls) api.WindowsDeleteString(hs_uri_cls);
    if (FAILED(hr) || !uf) {
        format_hr_error(hr, task->err, sizeof(task->err));
        goto cleanup;
    }

    manifest_uri = winrt_make_file_uri(&api, uf, task->manifest);
    ext_uri      = winrt_make_file_uri(&api, uf, task->exe_dir);
    if (!manifest_uri || !ext_uri) {
        snprintf(task->err, sizeof(task->err), "Failed to construct file URI for shell package.");
        goto cleanup;
    }

    /* Always stop any active KRAM.ShellExtension dllhost.exe BEFORE AppX deployment
     * so Windows PLM never stalls 30s waiting on Quiesce. */
    stop_kram_shell_surrogates();

    /* Only pre-remove packages pointing to a DIFFERENT location (avoids 5s 0x80073D0B error)
     * or if multiple stale entries exist. Same-location upgrades update in-place directly. */
    bool kept_existing = false;
    for (int i = 0; i < pkg_cnt; i++) {
        bool same_loc = (pkg_cnt == 1) &&
                        path_eq_norm_w(pkgs[i].ext_path, task->exe_dir) &&
                        (!pkgs[i].inst_path[0] || path_eq_norm_w(pkgs[i].inst_path, expected_inst));
        if (same_loc) {
            kept_existing = true;
            continue;
        }
        char rerr[256] = {0};
        if (!winrt_remove_pkg(&api, pm2, pkgs[i].full_name, rerr, sizeof(rerr))) {
            snprintf(task->err, sizeof(task->err), "%s", rerr);
            goto cleanup;
        }
    }

    HRESULT ext_hr = S_OK;
    if (winrt_register_pkg(&api, pm9, manifest_uri, ext_uri, true, false,
                           &ext_hr, task->err, sizeof(task->err))) {
        task->ok = true;
        goto cleanup;
    }

    /* If an in-place update collided with an existing package (e.g. 0x80073D0B),
     * remove existing entries cleanly and retry once. */
    if (kept_existing) {
        stop_kram_shell_surrogates();
        int cur_cnt = find_installed_kram_pkgs(&api, pm, pkgs, KRAM_MAX_PKGS);
        bool rm_ok = true;
        for (int i = 0; i < cur_cnt; i++) {
            char rerr[256] = {0};
            if (!winrt_remove_pkg(&api, pm2, pkgs[i].full_name, rerr, sizeof(rerr))) {
                rm_ok = false;
                snprintf(task->err, sizeof(task->err), "%s", rerr);
                break;
            }
        }
        if (rm_ok && winrt_register_pkg(&api, pm9, manifest_uri, ext_uri, true, false,
                                        &ext_hr, task->err, sizeof(task->err))) {
            task->ok = true;
            goto cleanup;
        }
    }

    /* If DeveloperMode registration was blocked (ERROR_INSTALL_OPEN_PACKAGE_FAILED / 0x80073CFF),
     * try once with AllowUnsigned=true before returning a clear message. */
    if ((DWORD)ext_hr == 0x80073CFFUL) {
        char retry_err[256] = {0};
        if (winrt_register_pkg(&api, pm9, manifest_uri, ext_uri, false, true,
                               &ext_hr, retry_err, sizeof(retry_err))) {
            task->ok = true;
            task->err[0] = '\0';
            goto cleanup;
        }
        snprintf(task->err, sizeof(task->err),
                 "Enable Developer Mode in Windows Settings to register the Win11 top-level menu.");
    }

cleanup:
    if (ext_uri)      ext_uri->lpVtbl->Release(ext_uri);
    if (manifest_uri) manifest_uri->lpVtbl->Release(manifest_uri);
    if (uf)           uf->lpVtbl->Release(uf);
    if (pm9)          pm9->lpVtbl->Release(pm9);
    if (pm2)          pm2->lpVtbl->Release(pm2);
    if (pm)           pm->lpVtbl->Release(pm);
    if (pm_insp)      pm_insp->lpVtbl->Release(pm_insp);
    if (did_ro_init)  api.RoUninitialize();
    winrt_unload(&api);
    return 0;
}

static bool run_appx_task(appx_task_t *task) {
    /* Run inside a dedicated MTA thread so callers on the Win32 STA UI thread
     * never collide with apartment state or block WinRT completion dispatch. */
    HANDLE ht = CreateThread(NULL, 0, appx_mta_worker, task, 0, NULL);
    if (!ht) {
        appx_mta_worker(task);
        return task->ok;
    }
    WaitForSingleObject(ht, INFINITE);
    CloseHandle(ht);
    return task->ok;
}

/* ============================================================================
 * Classic HKCU Cascading Menus & .kram / .krm File Associations
 * ============================================================================ */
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

typedef struct {
    const wchar_t *ext;
    const wchar_t *progid;
    const wchar_t *desc;
    int            icon_idx;
} kram_assoc_def_t;

static const kram_assoc_def_t k_assoc_defs[5] = {
    { L".kram", L"KRAM.Archive", L"KRAM Compressed Archive", KRAM_ICO_KRM },
    { L".krm",  L"KRAM.Archive", L"KRAM Compressed Archive", KRAM_ICO_KRM },
    { L".zip",  L"KRAM.ZIP",     L"ZIP Archive",             KRAM_ICO_ZIP },
    { L".rar",  L"KRAM.RAR",     L"RAR Archive",             KRAM_ICO_RAR },
    { L".arj",  L"KRAM.ARJ",     L"ARJ Archive",             KRAM_ICO_ARJ }
};

static bool register_all_file_associations(const wchar_t *exe_path) {
    wchar_t open_cmd[1024], app_icon[MAX_PATH * 2 + 16], icon_ref[MAX_PATH * 2 + 16];
    swprintf(open_cmd, 1024, L"\"%s\" \"%%1\"", exe_path);
    fmt_icon_ref(exe_path, KRAM_ICO_APP, app_icon, MAX_PATH * 2 + 16);

    /* Per-format ProgIDs, icons, HKCU defaults, and OpenWithProgids */
    for (int i = 0; i < 5; i++) {
        const kram_assoc_def_t *d = &k_assoc_defs[i];
        wchar_t pk[256], pk_ico[256], pk_open[256], pk_cmd[256], ek[256], ek_owp[256];
        swprintf(pk,      256, L"Software\\Classes\\%s", d->progid);
        swprintf(pk_ico,  256, L"%s\\DefaultIcon", pk);
        swprintf(pk_open, 256, L"%s\\shell\\open", pk);
        swprintf(pk_cmd,  256, L"%s\\command", pk_open);
        swprintf(ek,      256, L"Software\\Classes\\%s", d->ext);
        swprintf(ek_owp,  256, L"%s\\OpenWithProgids", ek);

        fmt_icon_ref(exe_path, d->icon_idx, icon_ref, MAX_PATH * 2 + 16);
        if (!reg_set_str(HKEY_CURRENT_USER, pk, NULL, d->desc) ||
            !reg_set_str(HKEY_CURRENT_USER, pk_ico, NULL, icon_ref) ||
            !reg_set_str(HKEY_CURRENT_USER, pk_open, L"FriendlyAppName", L"KRAM Archiver") ||
            !reg_set_str(HKEY_CURRENT_USER, pk_cmd, NULL, open_cmd) ||
            !reg_set_str(HKEY_CURRENT_USER, ek, NULL, d->progid) ||
            !reg_set_none(HKEY_CURRENT_USER, ek_owp, d->progid)) {
            return false;
        }
    }

    /* Register Applications\kramgui.exe so KRAM appears cleanly in Explorer "Open with" */
    if (!reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\kramgui.exe", L"FriendlyAppName", L"KRAM Archiver") ||
        !reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\kramgui.exe\\DefaultIcon", NULL, app_icon) ||
        !reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\kramgui.exe\\shell\\open\\command", NULL, open_cmd)) {
        return false;
    }
    for (int i = 0; i < 5; i++) {
        if (!reg_set_str(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\kramgui.exe\\SupportedTypes",
                         k_assoc_defs[i].ext, L"")) {
            return false;
        }
    }

    /* Register Windows Default Apps capabilities (enables ms-settings:defaultapps?registeredAppUser=...) */
    if (!reg_set_str(HKEY_CURRENT_USER, L"Software\\KRAM\\Capabilities", L"ApplicationName", L"KRAM Archiver") ||
        !reg_set_str(HKEY_CURRENT_USER, L"Software\\KRAM\\Capabilities", L"ApplicationDescription",
                     L"Multi-format lossless archiver (.kram, .krm, .zip, .rar, .arj)") ||
        !reg_set_str(HKEY_CURRENT_USER, L"Software\\KRAM\\Capabilities", L"ApplicationIcon", app_icon)) {
        return false;
    }
    for (int i = 0; i < 5; i++) {
        if (!reg_set_str(HKEY_CURRENT_USER, L"Software\\KRAM\\Capabilities\\FileAssociations",
                         k_assoc_defs[i].ext, k_assoc_defs[i].progid)) {
            return false;
        }
    }
    if (!reg_set_str(HKEY_CURRENT_USER, L"Software\\RegisteredApplications",
                     L"KRAM Archiver", L"Software\\KRAM\\Capabilities")) {
        return false;
    }
    return true;
}

static bool unregister_all_file_associations(void) {
    bool ok = true;
    for (int i = 0; i < 5; i++) {
        const kram_assoc_def_t *d = &k_assoc_defs[i];
        wchar_t ek[256], ek_owp[256];
        swprintf(ek, 256, L"Software\\Classes\\%s", d->ext);
        swprintf(ek_owp, 256, L"%s\\OpenWithProgids", ek);
        if (!reg_delete_value_ok(HKEY_CURRENT_USER, ek_owp, d->progid)) ok = false;
        if (reg_default_equals(HKEY_CURRENT_USER, ek, d->progid)) {
            if (i < 2) {
                /* Native KRAM extensions: remove full HKCU key */
                if (!reg_delete_tree_ok(HKEY_CURRENT_USER, ek)) ok = false;
            } else {
                /* Shared extensions (.zip/.rar/.arj): only clear default value owned by KRAM */
                if (!reg_delete_value_ok(HKEY_CURRENT_USER, ek, NULL)) ok = false;
            }
        }
    }
    const wchar_t *progids[4] = {
        L"Software\\Classes\\KRAM.Archive",
        L"Software\\Classes\\KRAM.ZIP",
        L"Software\\Classes\\KRAM.RAR",
        L"Software\\Classes\\KRAM.ARJ"
    };
    for (int i = 0; i < 4; i++) {
        if (!reg_delete_tree_ok(HKEY_CURRENT_USER, progids[i])) ok = false;
    }
    if (!reg_delete_tree_ok(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\kramgui.exe")) ok = false;
    if (!reg_delete_tree_ok(HKEY_CURRENT_USER, L"Software\\KRAM\\Capabilities")) ok = false;
    if (!reg_delete_value_ok(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", L"KRAM Archiver")) ok = false;
    return ok;
}

bool gui_shell_open_default_apps(HWND owner) {
    wchar_t exe_path[MAX_PATH * 2];
    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH * 2) > 0) {
        register_all_file_associations(exe_path);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    }
    const wchar_t *uri = is_windows_11_or_later()
        ? L"ms-settings:defaultapps?registeredAppUser=KRAM%20Archiver"
        : L"ms-settings:defaultapps";
    HINSTANCE hi = ShellExecuteW(owner, L"open", uri, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)hi <= 32) {
        hi = ShellExecuteW(owner, L"open", L"ms-settings:defaultapps", NULL, NULL, SW_SHOWNORMAL);
    }
    return ((INT_PTR)hi > 32);
}

static const wchar_t * const k_dragdrop_clsid =
    L"{7E4A91B2-5C3D-4F8E-9A12-3B6D8E0F4C22}";

static const wchar_t * const k_dragdrop_clsid_key =
    L"Software\\Classes\\CLSID\\{7E4A91B2-5C3D-4F8E-9A12-3B6D8E0F4C22}";

static const wchar_t * const k_dragdrop_handler_key =
    L"Software\\Classes\\Folder\\shellex\\DragDropHandlers\\KRAM";

static const wchar_t * const k_approved_ext_key =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved";

static bool register_dragdrop_handler(const wchar_t *dll_path) {
    if (!dll_path || GetFileAttributesW(dll_path) == INVALID_FILE_ATTRIBUTES) return true;
    wchar_t inproc_key[256];
    swprintf(inproc_key, 256, L"%s\\InProcServer32", k_dragdrop_clsid_key);
    if (!reg_set_str(HKEY_CURRENT_USER, k_dragdrop_clsid_key, NULL, L"KRAM Archiver Drag-and-Drop Handler") ||
        !reg_set_str(HKEY_CURRENT_USER, inproc_key, NULL, dll_path) ||
        !reg_set_str(HKEY_CURRENT_USER, inproc_key, L"ThreadingModel", L"Apartment") ||
        !reg_set_str(HKEY_CURRENT_USER, k_dragdrop_handler_key, NULL, k_dragdrop_clsid)) {
        return false;
    }
    reg_set_str(HKEY_CURRENT_USER, k_approved_ext_key, k_dragdrop_clsid, L"KRAM Archiver Drag-and-Drop Handler");
    return true;
}

static bool unregister_dragdrop_handler(void) {
    bool ok = true;
    if (!reg_delete_tree_ok(HKEY_CURRENT_USER, k_dragdrop_handler_key)) ok = false;
    if (!reg_delete_tree_ok(HKEY_CURRENT_USER, k_dragdrop_clsid_key)) ok = false;
    reg_delete_value_ok(HKEY_CURRENT_USER, k_approved_ext_key, k_dragdrop_clsid);
    return ok;
}

void gui_shell_get_status(gui_shell_status_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    /* Check Windows 11 sparse package registration in HKCU AppModel/PackagedCom (<0.1ms) */
    out->modern_menu =
        reg_has_subkey_prefix(HKEY_CURRENT_USER, k_packaged_com_key, KRAM_PKG_PREFIX) ||
        reg_has_subkey_prefix(HKEY_CURRENT_USER, k_repo_packages_key, KRAM_PKG_PREFIX);

    /* Check all classic HKCU context menu & right-drag handler keys */
    for (int i = 0; i < 7; i++) {
        if (reg_key_exists(HKEY_CURRENT_USER, k_classic_menu_keys[i])) {
            out->classic_menu = true;
            break;
        }
    }
    if (!out->classic_menu && reg_key_exists(HKEY_CURRENT_USER, k_dragdrop_handler_key)) {
        out->classic_menu = true;
    }

    /* Check whether KRAM ProgIDs / Default Apps capabilities exist in HKCU */
    out->assoc_registered =
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.Archive") ||
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.ZIP") ||
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.RAR") ||
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\Classes\\KRAM.ARJ") ||
        reg_key_exists(HKEY_CURRENT_USER, L"Software\\KRAM\\Capabilities");

    /* Check actual effective default handlers reported by Windows */
    out->krm_assoc = is_ext_effective_kram(L".kram", L"KRAM.Archive") &&
                     is_ext_effective_kram(L".krm",  L"KRAM.Archive");
    out->zip_assoc = is_ext_effective_kram(L".zip",  L"KRAM.ZIP");
    out->rar_assoc = is_ext_effective_kram(L".rar",  L"KRAM.RAR");
    out->arj_assoc = is_ext_effective_kram(L".arj",  L"KRAM.ARJ");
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

    /* 1. Register classic HKCU cascading menus first (<1ms; works immediately on Win10 & Win11) */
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

    wchar_t manifest[MAX_PATH * 2], dll_path[MAX_PATH * 2];
    swprintf(manifest, MAX_PATH * 2, L"%s\\shell_pkg\\AppxManifest.xml", exe_dir);
    swprintf(dll_path, MAX_PATH * 2, L"%s\\KramShellExt.dll", exe_dir);

    /* 1b. Register Explorer right-click drag-and-drop handler (Extract with KRAM on drop menu) */
    if (!register_dragdrop_handler(dll_path)) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed writing HKCU Explorer drag-and-drop handler keys.");
        return false;
    }

    /* 2. Archive file associations (.kram/.krm/.zip/.rar/.arj) + Windows Default Apps registration */
    if (!register_all_file_associations(exe_path)) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed writing archive file association keys.");
        return false;
    }

    /* 3. Register Windows 11 Top-Level Modern Context Menu via native WinRT PackageManager */

    bool modern_attempted = false;
    bool modern_ok = false;
    bool modern_unsupported = false;
    char modern_err[256] = {0};

    if (GetFileAttributesW(manifest) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(dll_path) != INVALID_FILE_ATTRIBUTES) {
        modern_attempted = true;
        appx_task_t task;
        memset(&task, 0, sizeof(task));
        task.is_register = true;
        wcsncpy(task.exe_dir, exe_dir, MAX_PATH * 2 - 1);
        wcsncpy(task.manifest, manifest, MAX_PATH * 2 - 1);
        modern_ok = run_appx_task(&task);
        modern_unsupported = task.unsupported_os;
        snprintf(modern_err, sizeof(modern_err), "%s", task.err);
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);

    if (modern_attempted && !modern_ok && err_buf) {
        /* On Windows 10, classic HKCU menus are already shown at the top level */
        if (!modern_unsupported || is_windows_11_or_later()) {
            snprintf(err_buf, err_cap, "Classic menus installed; Win11 top-level menu skipped (%s).",
                     modern_err[0] ? modern_err : "AppX registration failed");
        }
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
    wchar_t exe_dir[MAX_PATH * 2], dll_path[MAX_PATH * 2];
    wcsncpy(exe_dir, exe_path, MAX_PATH * 2 - 1);
    exe_dir[MAX_PATH * 2 - 1] = 0;
    wchar_t *sl = wcsrchr(exe_dir, L'\\');
    if (sl) {
        *sl = 0;
        swprintf(dll_path, MAX_PATH * 2, L"%s\\KramShellExt.dll", exe_dir);
        register_dragdrop_handler(dll_path);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return true;
}

bool gui_shell_unregister_ex(bool remove_krm_assoc, char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    gui_shell_status_t before;
    gui_shell_get_status(&before);

    /* 1. Remove all classic HKCU context menu & right-drag handler keys (<1ms) */
    bool classic_ok = true;
    for (int i = 0; i < 7; i++) {
        if (!reg_delete_tree_ok(HKEY_CURRENT_USER, k_classic_menu_keys[i])) {
            classic_ok = false;
        }
    }
    if (!unregister_dragdrop_handler()) {
        classic_ok = false;
    }

    /* 2. Optionally remove archive file associations & Default Apps registration */
    bool assoc_ok = true;
    if (remove_krm_assoc) {
        assoc_ok = unregister_all_file_associations();
    }

    /* 3. Remove Windows 11 sparse package only when registered (skips WinRT completely if absent) */
    bool appx_ok = true;
    char appx_err[256] = {0};
    if (before.modern_menu) {
        appx_task_t task;
        memset(&task, 0, sizeof(task));
        task.is_register = false;
        appx_ok = run_appx_task(&task);
        snprintf(appx_err, sizeof(appx_err), "%s", task.err);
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
    if (remove_krm_assoc && (!assoc_ok || after.assoc_registered)) {
        if (err_buf) {
            snprintf(err_buf, err_cap, "Context menus removed, but failed to remove one or more archive file association keys.");
        }
        return false;
    }
    return true;
}

bool gui_shell_unregister(char *err_buf, size_t err_cap) {
    return gui_shell_unregister_ex(true, err_buf, err_cap);
}
