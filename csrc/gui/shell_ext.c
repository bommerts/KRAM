/* ============================================================================
 * KramShellExt.dll - Windows 11 Modern Explorer Context Menu
 * Implements COM IClassFactory, IExplorerCommand, and IEnumExplorerCommand!
 *
 * Appears directly in Windows 11's TOP-LEVEL right-click menu (above "Show
 * more options"), showing dynamic selected file/folder names just like WinRAR:
 *   Files/Folders -> KRAM >
 *     Add to archive...
 *     Add to "<name>.krm"
 *     Add to "<name>.zip"
 *     Add to "<name>.rar"
 *     Add to "<name>.arj"
 *   Archives (.krm/.zip/.rar/.arj) -> KRAM >
 *     Open with KRAM
 *     Extract files...
 *     Extract Here
 *     Extract to "<name>\"
 *     Test archive
 *     Shrink to "<name>.krm"    (when .zip/.rar/.arj)
 *     Add to archive...
 * ============================================================================ */

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#include <stdlib.h>
#include <stdbool.h>

/* {7E4A91B2-5C3D-4F8E-9A12-3B6D8E0F4C11} - Win11 top-level IExplorerCommand */
static const GUID CLSID_KramExplorerCommand =
    { 0x7e4a91b2, 0x5c3d, 0x4f8e, { 0x9a, 0x12, 0x3b, 0x6d, 0x8e, 0x0f, 0x4c, 0x11 } };

/* {7E4A91B2-5C3D-4F8E-9A12-3B6D8E0F4C22} - Explorer right-drag IShellExtInit + IContextMenu */
static const GUID CLSID_KramDragDropHandler =
    { 0x7e4a91b2, 0x5c3d, 0x4f8e, { 0x9a, 0x12, 0x3b, 0x6d, 0x8e, 0x0f, 0x4c, 0x22 } };

/* Command IDs */
enum {
    CMD_ROOT = 0,
    CMD_OPEN,
    CMD_EXTRACT_DIALOG,
    CMD_EXTRACT_HERE,
    CMD_EXTRACT_FOLDER,
    CMD_TEST,
    CMD_CONVERT_KRM,
    CMD_SEP,
    CMD_ADD_DIALOG,
    CMD_ADD_KRM,
    CMD_ADD_ZIP,
    CMD_ADD_RAR,
    CMD_ADD_ARJ,
    CMD_CHILD_COUNT = 12 /* CMD_OPEN .. CMD_ADD_ARJ */
};

/* Distinct canonical GUIDs per subcommand */
static GUID make_cmd_guid(int cmd_id) {
    GUID g = CLSID_KramExplorerCommand;
    g.Data4[7] = (unsigned char)(0x11 + cmd_id);
    return g;
}

static HMODULE g_hModule = NULL;
static volatile LONG g_cDllRef = 0;

/* ============================================================================
 * Path & Selection Helpers
 * ============================================================================ */
static void get_kramgui_path(wchar_t *out, size_t cap) {
    wchar_t mod[MAX_PATH * 2];
    mod[0] = 0;
    GetModuleFileNameW(g_hModule, mod, MAX_PATH * 2);
    wchar_t *sl = wcsrchr(mod, L'\\');
    if (sl) sl[1] = 0;
    swprintf(out, cap, L"%skramgui.exe", mod);
}

static bool has_ext_ci(const wchar_t *path, const wchar_t *ext) {
    const wchar_t *dot = wcsrchr(path, L'.');
    const wchar_t *sl = wcsrchr(path, L'\\');
    if (!dot || (sl && dot < sl)) return false;
    return _wcsicmp(dot, ext) == 0;
}

static const wchar_t *get_preferred_kram_ext(void) {
    HKEY hk = NULL;
    wchar_t buf[32] = {0};
    DWORD type = 0, cb = sizeof(buf) - sizeof(wchar_t);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\KRAM", 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        LONG rc = RegQueryValueExW(hk, L"DefaultExt", NULL, &type, (LPBYTE)buf, &cb);
        RegCloseKey(hk);
        if (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
            if (_wcsicmp(buf, L"krm") == 0 || _wcsicmp(buf, L".krm") == 0) {
                return L".krm";
            }
        }
    }
    return L".kram";
}

static bool is_archive_path(const wchar_t *path) {
    return has_ext_ci(path, L".kram") || has_ext_ci(path, L".krm") ||
           has_ext_ci(path, L".zip")  || has_ext_ci(path, L".rar") ||
           has_ext_ci(path, L".arj");
}

static void extract_stem_for_selection(IShellItemArray *arr, wchar_t *out_stem, size_t cap,
                                       bool *out_single_archive, bool *out_is_krm) {
    wcscpy(out_stem, L"archive");
    *out_single_archive = false;
    *out_is_krm = false;
    if (!arr) return;

    DWORD cnt = 0;
    if (FAILED(IShellItemArray_GetCount(arr, &cnt)) || cnt == 0) return;

    IShellItem *item = NULL;
    if (FAILED(IShellItemArray_GetItemAt(arr, 0, &item)) || !item) return;

    LPWSTR fpath = NULL;
    if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &fpath)) && fpath) {
        DWORD attr = GetFileAttributesW(fpath);
        bool is_dir = (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);

        if (cnt == 1) {
            if (!is_dir && is_archive_path(fpath)) {
                *out_single_archive = true;
                *out_is_krm = has_ext_ci(fpath, L".kram") || has_ext_ci(fpath, L".krm");
            }
            /* Use filename stem (or full folder name) */
            const wchar_t *base = wcsrchr(fpath, L'\\');
            base = base ? (base + 1) : fpath;
            wcsncpy(out_stem, base, cap - 1);
            out_stem[cap - 1] = 0;
            size_t l = wcslen(out_stem);
            while (l > 0 && out_stem[l - 1] == L'\\') out_stem[--l] = 0;
            if (!is_dir) {
                wchar_t *dot = wcsrchr(out_stem, L'.');
                if (dot && dot > out_stem) *dot = 0;
            }
        } else {
            /* Multiple items selected -> name archive after their parent directory (just like WinRAR!) */
            wchar_t par[MAX_PATH * 2];
            wcsncpy(par, fpath, MAX_PATH * 2 - 1);
            par[MAX_PATH * 2 - 1] = 0;
            wchar_t *sl = wcsrchr(par, L'\\');
            if (sl) {
                *sl = 0;
                const wchar_t *pbase = wcsrchr(par, L'\\');
                pbase = pbase ? (pbase + 1) : par;
                if (pbase[0] && pbase[1] != L':') {
                    wcsncpy(out_stem, pbase, cap - 1);
                    out_stem[cap - 1] = 0;
                }
            }
        }
        CoTaskMemFree(fpath);
    }
    IShellItem_Release(item);
}

/* ============================================================================
 * Launch kramgui.exe with All Selected Paths
 * ============================================================================ */
static void launch_kramgui(const wchar_t *flag, const wchar_t *extra_arg, IShellItemArray *arr) {
    if (!arr) return;
    DWORD cnt = 0;
    if (FAILED(IShellItemArray_GetCount(arr, &cnt)) || cnt == 0) return;

    wchar_t exe[MAX_PATH * 2];
    get_kramgui_path(exe, MAX_PATH * 2);

    size_t cap = 4096 + (size_t)cnt * (MAX_PATH + 8);
    wchar_t *cmd = (wchar_t *)calloc(cap, sizeof(wchar_t));
    if (!cmd) return;

    size_t pos = (size_t)swprintf(cmd, cap, L"\"%s\"", exe);
    if (flag && flag[0]) {
        pos += (size_t)swprintf(cmd + pos, cap - pos, L" %s", flag);
    }
    if (extra_arg && extra_arg[0]) {
        pos += (size_t)swprintf(cmd + pos, cap - pos, L" %s", extra_arg);
    }

    DWORD max_items = (flag && (wcscmp(flag, L"--pack-dialog") == 0 || wcscmp(flag, L"--quick-pack") == 0)) ? cnt : 1;
    for (DWORD i = 0; i < max_items; i++) {
        IShellItem *it = NULL;
        if (SUCCEEDED(IShellItemArray_GetItemAt(arr, i, &it)) && it) {
            LPWSTR p = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p)) && p) {
                /* Avoid trailing backslash before closing quote (Windows argv escaping rule!) */
                size_t pl = wcslen(p);
                while (pl > 3 && p[pl - 1] == L'\\') p[--pl] = 0;
                if (pos + pl + 8 < cap) {
                    pos += (size_t)swprintf(cmd + pos, cap - pos, L" \"%s\"", p);
                }
                CoTaskMemFree(p);
            }
            IShellItem_Release(it);
        }
    }

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    free(cmd);
}

/* ============================================================================
 * Pure C COM Implementation: IExplorerCommand & IEnumExplorerCommand
 * ============================================================================ */
typedef struct KramCmd KramCmd;
typedef struct KramEnum KramEnum;

struct KramCmd {
    const IExplorerCommandVtbl *lpVtbl;
    volatile LONG ref;
    int cmd_id;
};

struct KramEnum {
    const IEnumExplorerCommandVtbl *lpVtbl;
    volatile LONG ref;
    ULONG index;
    IExplorerCommand *cmds[CMD_CHILD_COUNT];
};

static KramCmd *create_cmd(int cmd_id);
static HRESULT create_enum(IEnumExplorerCommand **ppEnum);

/* --- KramCmd (IExplorerCommand) --- */
static HRESULT STDMETHODCALLTYPE Cmd_QueryInterface(IExplorerCommand *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IExplorerCommand)) {
        *ppv = This;
        IExplorerCommand_AddRef(This);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE Cmd_AddRef(IExplorerCommand *This) {
    KramCmd *self = (KramCmd *)This;
    return (ULONG)InterlockedIncrement(&self->ref);
}

static ULONG STDMETHODCALLTYPE Cmd_Release(IExplorerCommand *This) {
    KramCmd *self = (KramCmd *)This;
    ULONG r = (ULONG)InterlockedDecrement(&self->ref);
    if (r == 0) {
        free(self);
        InterlockedDecrement(&g_cDllRef);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE Cmd_GetTitle(IExplorerCommand *This, IShellItemArray *psiItemArray, LPWSTR *ppszName) {
    KramCmd *self = (KramCmd *)This;
    if (!ppszName) return E_POINTER;
    *ppszName = NULL;
    if (self->cmd_id == CMD_SEP) return S_FALSE;

    /* Return static labels without touching the filesystem or registry */
    switch (self->cmd_id) {
        case CMD_ROOT:           return SHStrDupW(L"KRAM", ppszName);
        case CMD_OPEN:           return SHStrDupW(L"Open with KRAM", ppszName);
        case CMD_EXTRACT_DIALOG: return SHStrDupW(L"Extract files...", ppszName);
        case CMD_EXTRACT_HERE:   return SHStrDupW(L"Extract Here", ppszName);
        case CMD_TEST:           return SHStrDupW(L"Test archive", ppszName);
        case CMD_ADD_DIALOG:     return SHStrDupW(L"Add to archive...", ppszName);
        default: break;
    }

    wchar_t stem[260];
    bool is_arc = false, is_krm = false;
    extract_stem_for_selection(psiItemArray, stem, 260, &is_arc, &is_krm);

    wchar_t buf[384];
    switch (self->cmd_id) {
        case CMD_EXTRACT_FOLDER: swprintf(buf, 384, L"Extract to \"%s\\\"", stem); break;
        case CMD_CONVERT_KRM:    swprintf(buf, 384, L"Shrink to \"%s%s\"", stem, get_preferred_kram_ext()); break;
        case CMD_ADD_KRM:        swprintf(buf, 384, L"Add to \"%s%s\"", stem, get_preferred_kram_ext()); break;
        case CMD_ADD_ZIP:        swprintf(buf, 384, L"Add to \"%s.zip\"", stem); break;
        case CMD_ADD_RAR:        swprintf(buf, 384, L"Add to \"%s.rar\"", stem); break;
        case CMD_ADD_ARJ:        swprintf(buf, 384, L"Add to \"%s.arj\"", stem); break;
        default:                 wcscpy(buf, L"KRAM"); break;
    }
    return SHStrDupW(buf, ppszName);
}

static HRESULT STDMETHODCALLTYPE Cmd_GetIcon(IExplorerCommand *This, IShellItemArray *psiItemArray, LPWSTR *ppszIcon) {
    (void)psiItemArray;
    KramCmd *self = (KramCmd *)This;
    if (!ppszIcon) return E_POINTER;
    *ppszIcon = NULL;
    if (self->cmd_id == CMD_SEP) return E_NOTIMPL;

    int idx = 0; /* Embedded icon group index in kramgui.exe (matches kram.rc) */
    switch (self->cmd_id) {
        case CMD_ROOT:
        case CMD_OPEN:           idx = 0; break; /* KRAM App Icon */
        case CMD_ADD_KRM:        idx = 1; break; /* .krm Archive Icon */
        case CMD_ADD_DIALOG:     idx = 2; break; /* Add to Archive */
        case CMD_EXTRACT_DIALOG:
        case CMD_EXTRACT_HERE:
        case CMD_EXTRACT_FOLDER: idx = 3; break; /* Extract */
        case CMD_TEST:           idx = 4; break; /* Test Integrity */
        case CMD_CONVERT_KRM:    idx = 5; break; /* Convert / Shrink */
        case CMD_ADD_ZIP:        idx = 6; break; /* .zip Format Icon */
        case CMD_ADD_RAR:        idx = 7; break; /* .rar Format Icon */
        case CMD_ADD_ARJ:        idx = 8; break; /* .arj Format Icon */
        default:                 idx = 0; break;
    }

    wchar_t exe[MAX_PATH * 2], icon[MAX_PATH * 2 + 16];
    get_kramgui_path(exe, MAX_PATH * 2);
    swprintf(icon, MAX_PATH * 2 + 16, L"%s,%d", exe, idx);
    return SHStrDupW(icon, ppszIcon);
}

static HRESULT STDMETHODCALLTYPE Cmd_GetToolTip(IExplorerCommand *This, IShellItemArray *psiItemArray, LPWSTR *ppszInfotip) {
    (void)This; (void)psiItemArray;
    if (!ppszInfotip) return E_POINTER;
    *ppszInfotip = NULL;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE Cmd_GetCanonicalName(IExplorerCommand *This, GUID *pguidCommandName) {
    KramCmd *self = (KramCmd *)This;
    if (!pguidCommandName) return E_POINTER;
    *pguidCommandName = make_cmd_guid(self->cmd_id);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE Cmd_GetState(IExplorerCommand *This, IShellItemArray *psiItemArray,
                                              BOOL fOkToBeSlow, EXPCMDSTATE *pCmdState) {
    (void)fOkToBeSlow;
    KramCmd *self = (KramCmd *)This;
    if (!pCmdState) return E_POINTER;

    if (self->cmd_id == CMD_ROOT) {
        *pCmdState = ECS_ENABLED;
        return S_OK;
    }

    wchar_t stem[260];
    bool is_arc = false, is_krm = false;
    extract_stem_for_selection(psiItemArray, stem, 260, &is_arc, &is_krm);

    switch (self->cmd_id) {
        case CMD_OPEN:
        case CMD_EXTRACT_DIALOG:
        case CMD_EXTRACT_HERE:
        case CMD_EXTRACT_FOLDER:
        case CMD_TEST:
        case CMD_SEP:
            *pCmdState = is_arc ? ECS_ENABLED : ECS_HIDDEN;
            break;
        case CMD_CONVERT_KRM:
            *pCmdState = (is_arc && !is_krm) ? ECS_ENABLED : ECS_HIDDEN;
            break;
        case CMD_ADD_DIALOG:
            *pCmdState = ECS_ENABLED;
            break;
        case CMD_ADD_KRM:
        case CMD_ADD_ZIP:
        case CMD_ADD_RAR:
        case CMD_ADD_ARJ:
            *pCmdState = is_arc ? ECS_HIDDEN : ECS_ENABLED;
            break;
        default:
            *pCmdState = ECS_HIDDEN;
            break;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE Cmd_Invoke(IExplorerCommand *This, IShellItemArray *psiItemArray, IBindCtx *pbc) {
    (void)pbc;
    KramCmd *self = (KramCmd *)This;
    switch (self->cmd_id) {
        case CMD_OPEN:           launch_kramgui(NULL, NULL, psiItemArray); break;
        case CMD_EXTRACT_DIALOG: launch_kramgui(L"--extract-dialog", NULL, psiItemArray); break;
        case CMD_EXTRACT_HERE:   launch_kramgui(L"--extract-here", NULL, psiItemArray); break;
        case CMD_EXTRACT_FOLDER: launch_kramgui(L"--extract-folder", NULL, psiItemArray); break;
        case CMD_TEST:           launch_kramgui(L"--verify", NULL, psiItemArray); break;
        case CMD_CONVERT_KRM:    launch_kramgui(L"--convert-krm", NULL, psiItemArray); break;
        case CMD_ADD_DIALOG:     launch_kramgui(L"--pack-dialog", NULL, psiItemArray); break;
        case CMD_ADD_KRM:        launch_kramgui(L"--quick-pack", L"krm", psiItemArray); break;
        case CMD_ADD_ZIP:        launch_kramgui(L"--quick-pack", L"zip", psiItemArray); break;
        case CMD_ADD_RAR:        launch_kramgui(L"--quick-pack", L"rar", psiItemArray); break;
        case CMD_ADD_ARJ:        launch_kramgui(L"--quick-pack", L"arj", psiItemArray); break;
        default: break;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE Cmd_GetFlags(IExplorerCommand *This, EXPCMDFLAGS *pFlags) {
    KramCmd *self = (KramCmd *)This;
    if (!pFlags) return E_POINTER;
    if (self->cmd_id == CMD_ROOT) *pFlags = ECF_HASSUBCOMMANDS;
    else if (self->cmd_id == CMD_SEP) *pFlags = ECF_ISSEPARATOR;
    else *pFlags = ECF_DEFAULT;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE Cmd_EnumSubCommands(IExplorerCommand *This, IEnumExplorerCommand **ppEnum) {
    KramCmd *self = (KramCmd *)This;
    if (!ppEnum) return E_POINTER;
    *ppEnum = NULL;
    if (self->cmd_id != CMD_ROOT) return E_NOTIMPL;
    return create_enum(ppEnum);
}

static const IExplorerCommandVtbl g_CmdVtbl = {
    Cmd_QueryInterface,
    Cmd_AddRef,
    Cmd_Release,
    Cmd_GetTitle,
    Cmd_GetIcon,
    Cmd_GetToolTip,
    Cmd_GetCanonicalName,
    Cmd_GetState,
    Cmd_Invoke,
    Cmd_GetFlags,
    Cmd_EnumSubCommands
};

static KramCmd *create_cmd(int cmd_id) {
    KramCmd *c = (KramCmd *)calloc(1, sizeof(KramCmd));
    if (!c) return NULL;
    c->lpVtbl = &g_CmdVtbl;
    c->ref = 1;
    c->cmd_id = cmd_id;
    InterlockedIncrement(&g_cDllRef);
    return c;
}

/* --- KramEnum (IEnumExplorerCommand) --- */
static HRESULT STDMETHODCALLTYPE Enum_QueryInterface(IEnumExplorerCommand *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IEnumExplorerCommand)) {
        *ppv = This;
        IEnumExplorerCommand_AddRef(This);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE Enum_AddRef(IEnumExplorerCommand *This) {
    KramEnum *self = (KramEnum *)This;
    return (ULONG)InterlockedIncrement(&self->ref);
}

static ULONG STDMETHODCALLTYPE Enum_Release(IEnumExplorerCommand *This) {
    KramEnum *self = (KramEnum *)This;
    ULONG r = (ULONG)InterlockedDecrement(&self->ref);
    if (r == 0) {
        for (int i = 0; i < CMD_CHILD_COUNT; i++) {
            if (self->cmds[i]) IExplorerCommand_Release(self->cmds[i]);
        }
        free(self);
        InterlockedDecrement(&g_cDllRef);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE Enum_Next(IEnumExplorerCommand *This, ULONG celt,
                                           IExplorerCommand **pUICommand, ULONG *pceltFetched) {
    KramEnum *self = (KramEnum *)This;
    if (!pUICommand) return E_POINTER;
    ULONG fetched = 0;
    while (fetched < celt && self->index < CMD_CHILD_COUNT) {
        IExplorerCommand *c = self->cmds[self->index++];
        IExplorerCommand_AddRef(c);
        pUICommand[fetched++] = c;
    }
    if (pceltFetched) *pceltFetched = fetched;
    return (fetched == celt) ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE Enum_Skip(IEnumExplorerCommand *This, ULONG celt) {
    KramEnum *self = (KramEnum *)This;
    self->index += celt;
    if (self->index > CMD_CHILD_COUNT) {
        self->index = CMD_CHILD_COUNT;
        return S_FALSE;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE Enum_Reset(IEnumExplorerCommand *This) {
    KramEnum *self = (KramEnum *)This;
    self->index = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE Enum_Clone(IEnumExplorerCommand *This, IEnumExplorerCommand **ppenum) {
    (void)This;
    if (!ppenum) return E_POINTER;
    *ppenum = NULL;
    return E_NOTIMPL;
}

static const IEnumExplorerCommandVtbl g_EnumVtbl = {
    Enum_QueryInterface,
    Enum_AddRef,
    Enum_Release,
    Enum_Next,
    Enum_Skip,
    Enum_Reset,
    Enum_Clone
};

static HRESULT create_enum(IEnumExplorerCommand **ppEnum) {
    KramEnum *e = (KramEnum *)calloc(1, sizeof(KramEnum));
    if (!e) return E_OUTOFMEMORY;
    e->lpVtbl = &g_EnumVtbl;
    e->ref = 1;
    e->index = 0;
    InterlockedIncrement(&g_cDllRef);

    static const int order[CMD_CHILD_COUNT] = {
        CMD_OPEN, CMD_EXTRACT_DIALOG, CMD_EXTRACT_HERE, CMD_EXTRACT_FOLDER,
        CMD_TEST, CMD_CONVERT_KRM, CMD_SEP,
        CMD_ADD_DIALOG, CMD_ADD_KRM, CMD_ADD_ZIP, CMD_ADD_RAR, CMD_ADD_ARJ
    };
    for (int i = 0; i < CMD_CHILD_COUNT; i++) {
        e->cmds[i] = (IExplorerCommand *)create_cmd(order[i]);
        if (!e->cmds[i]) {
            IEnumExplorerCommand_Release((IEnumExplorerCommand *)e);
            return E_OUTOFMEMORY;
        }
    }
    *ppEnum = (IEnumExplorerCommand *)e;
    return S_OK;
}

/* ============================================================================
 * Pure C COM Implementation: Explorer Right-Drag Handler
 * (IShellExtInit + IContextMenu registered under HKCU Folder DragDropHandlers)
 * ============================================================================ */
enum {
    DD_EXTRACT_HERE = 0,
    DD_EXTRACT_SUB,
    DD_EXTRACT_DIALOG,
    DD_CMD_COUNT
};

static const char * const k_dd_verbs_a[DD_CMD_COUNT] = {
    "kram_extract_here",
    "kram_extract_sub",
    "kram_extract_dlg"
};

static const wchar_t * const k_dd_verbs_w[DD_CMD_COUNT] = {
    L"kram_extract_here",
    L"kram_extract_sub",
    L"kram_extract_dlg"
};

static const wchar_t * const k_dd_help_w[DD_CMD_COUNT] = {
    L"Extract archive contents directly into this folder using KRAM",
    L"Extract archive contents into a new subfolder here using KRAM",
    L"Choose extraction options and extract using KRAM"
};

typedef struct KramDragDrop {
    const IShellExtInitVtbl *lpInitVtbl;
    const IContextMenuVtbl  *lpMenuVtbl;
    volatile LONG ref;
    wchar_t  dest_dir[MAX_PATH * 2];
    wchar_t **archives;
    DWORD    arc_count;
    HBITMAP  hbmp_app;
} KramDragDrop;

static inline KramDragDrop *dd_from_init(IShellExtInit *p) {
    return (KramDragDrop *)((char *)p - offsetof(KramDragDrop, lpInitVtbl));
}

static inline KramDragDrop *dd_from_menu(IContextMenu *p) {
    return (KramDragDrop *)((char *)p - offsetof(KramDragDrop, lpMenuVtbl));
}

static void dd_clear_archives(KramDragDrop *self) {
    if (self->archives) {
        for (DWORD i = 0; i < self->arc_count; i++) free(self->archives[i]);
        free(self->archives);
        self->archives = NULL;
    }
    self->arc_count = 0;
    self->dest_dir[0] = 0;
}

static void dd_escape_menu_text(const wchar_t *src, wchar_t *dst, size_t cap, size_t max_chars) {
    if (!dst || cap == 0) return;
    size_t o = 0, seen = 0;
    size_t slen = wcslen(src);
    bool trunc = (max_chars > 4 && slen > max_chars);
    size_t limit = trunc ? (max_chars - 3) : slen;

    for (size_t i = 0; i < limit && src[i] && o + 2 < cap; i++) {
        if (src[i] == L'&') {
            if (o + 3 >= cap) break;
            dst[o++] = L'&';
            dst[o++] = L'&';
        } else {
            dst[o++] = src[i];
        }
        seen++;
    }
    if (trunc && seen == limit && o + 4 <= cap) {
        dst[o++] = L'.';
        dst[o++] = L'.';
        dst[o++] = L'.';
    }
    dst[o] = 0;
}

/* Append a Windows CommandLineToArgvW-safe quoted argument (handles drive roots like C:\) */
static bool dd_append_quoted_arg(wchar_t *buf, size_t cap, size_t *pos, const wchar_t *arg) {
    size_t p = *pos;
    if (p + 4 >= cap) return false;
    buf[p++] = L' ';
    buf[p++] = L'"';
    size_t bs = 0;
    for (const wchar_t *s = arg; *s; s++) {
        if (*s == L'\\') {
            bs++;
        } else if (*s == L'"') {
            if (p + bs * 2 + 2 >= cap) return false;
            for (size_t k = 0; k < bs * 2 + 1; k++) buf[p++] = L'\\';
            buf[p++] = L'"';
            bs = 0;
        } else {
            if (p + bs + 1 >= cap) return false;
            for (size_t k = 0; k < bs; k++) buf[p++] = L'\\';
            buf[p++] = *s;
            bs = 0;
        }
    }
    if (p + bs * 2 + 2 >= cap) return false;
    for (size_t k = 0; k < bs * 2; k++) buf[p++] = L'\\';
    buf[p++] = L'"';
    buf[p] = 0;
    *pos = p;
    return true;
}

/* Convert an embedded icon resource from kramgui.exe into a 32-bit PARGB menu bitmap */
static HBITMAP dd_load_icon_pargb(const wchar_t *exe_path, WORD res_id, int sz) {
    if (sz < 12) sz = 16;
    HMODULE hm = LoadLibraryExW(exe_path, NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!hm) return NULL;

    HICON hi = (HICON)LoadImageW(hm, MAKEINTRESOURCEW(res_id), IMAGE_ICON, sz, sz, LR_DEFAULTCOLOR);
    FreeLibrary(hm);
    if (!hi) return NULL;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = sz;
    bmi.bmiHeader.biHeight = -sz; /* top-down */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    uint32_t *bits = NULL;
    HDC hscr = GetDC(NULL);
    HBITMAP hbmp = CreateDIBSection(hscr, &bmi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    if (!hbmp || !bits) {
        if (hscr) ReleaseDC(NULL, hscr);
        if (hbmp) DeleteObject(hbmp);
        DestroyIcon(hi);
        return NULL;
    }

    size_t npix = (size_t)sz * (size_t)sz;
    memset(bits, 0, npix * sizeof(uint32_t));

    bool copied_argb = false;
    ICONINFO ii;
    memset(&ii, 0, sizeof(ii));
    if (GetIconInfo(hi, &ii)) {
        if (ii.hbmColor) {
            BITMAP bm;
            memset(&bm, 0, sizeof(bm));
            if (GetObjectW(ii.hbmColor, sizeof(bm), &bm) == sizeof(bm) &&
                bm.bmWidth == sz && bm.bmHeight == sz &&
                GetDIBits(hscr, ii.hbmColor, 0, (UINT)sz, bits, &bmi, DIB_RGB_COLORS) == sz) {
                bool has_alpha = false;
                for (size_t i = 0; i < npix; i++) {
                    if ((bits[i] >> 24) != 0) { has_alpha = true; break; }
                }
                if (has_alpha) {
                    for (size_t i = 0; i < npix; i++) {
                        uint32_t p = bits[i];
                        uint32_t a = (p >> 24) & 0xFFu;
                        uint32_t r = (((p >> 16) & 0xFFu) * a + 127u) / 255u;
                        uint32_t g = (((p >>  8) & 0xFFu) * a + 127u) / 255u;
                        uint32_t b = (( p        & 0xFFu) * a + 127u) / 255u;
                        bits[i] = (a << 24) | (r << 16) | (g << 8) | b;
                    }
                    copied_argb = true;
                }
            }
        }
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (ii.hbmMask)  DeleteObject(ii.hbmMask);
    }

    if (!copied_argb) {
        HDC hmem = CreateCompatibleDC(hscr);
        if (hmem) {
            HGDIOBJ old = SelectObject(hmem, hbmp);
            DrawIconEx(hmem, 0, 0, hi, sz, sz, 0, NULL, DI_NORMAL);
            SelectObject(hmem, old);
            DeleteDC(hmem);
        }
    }

    if (hscr) ReleaseDC(NULL, hscr);
    DestroyIcon(hi);
    return hbmp;
}

static bool dd_menu_item_is_sep(HMENU hmenu, UINT pos) {
    MENUITEMINFOW mii;
    memset(&mii, 0, sizeof(mii));
    mii.cbSize = sizeof(mii);
    mii.fMask = MIIM_FTYPE;
    if (!GetMenuItemInfoW(hmenu, pos, TRUE, &mii)) return false;
    return ((mii.fType & MFT_SEPARATOR) != 0);
}

static HRESULT dd_qi_common(KramDragDrop *self, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IShellExtInit)) {
        *ppv = &self->lpInitVtbl;
        InterlockedIncrement(&self->ref);
        return S_OK;
    }
    if (IsEqualIID(riid, &IID_IContextMenu)) {
        *ppv = &self->lpMenuVtbl;
        InterlockedIncrement(&self->ref);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG dd_addref_common(KramDragDrop *self) {
    return (ULONG)InterlockedIncrement(&self->ref);
}

static ULONG dd_release_common(KramDragDrop *self) {
    ULONG r = (ULONG)InterlockedDecrement(&self->ref);
    if (r == 0) {
        dd_clear_archives(self);
        if (self->hbmp_app) DeleteObject(self->hbmp_app);
        free(self);
        InterlockedDecrement(&g_cDllRef);
    }
    return r;
}

/* --- IShellExtInit --- */
static HRESULT STDMETHODCALLTYPE DDInit_QueryInterface(IShellExtInit *This, REFIID riid, void **ppv) {
    return dd_qi_common(dd_from_init(This), riid, ppv);
}

static ULONG STDMETHODCALLTYPE DDInit_AddRef(IShellExtInit *This) {
    return dd_addref_common(dd_from_init(This));
}

static ULONG STDMETHODCALLTYPE DDInit_Release(IShellExtInit *This) {
    return dd_release_common(dd_from_init(This));
}

static HRESULT STDMETHODCALLTYPE DDInit_Initialize(IShellExtInit *This, PCIDLIST_ABSOLUTE pidlFolder,
                                                   IDataObject *pdtobj, HKEY hkeyProgID) {
    (void)hkeyProgID;
    KramDragDrop *self = dd_from_init(This);
    dd_clear_archives(self);

    if (!pidlFolder || !pdtobj) return E_INVALIDARG;
    if (!SHGetPathFromIDListW(pidlFolder, self->dest_dir) || !self->dest_dir[0]) {
        self->dest_dir[0] = 0;
        return E_FAIL;
    }
    size_t dl = wcslen(self->dest_dir);
    while (dl > 3 && self->dest_dir[dl - 1] == L'\\') self->dest_dir[--dl] = 0;

    DWORD dattr = GetFileAttributesW(self->dest_dir);
    if (dattr == INVALID_FILE_ATTRIBUTES || (dattr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        self->dest_dir[0] = 0;
        return E_FAIL;
    }

    FORMATETC fmt = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM stg;
    memset(&stg, 0, sizeof(stg));
    HRESULT hr = IDataObject_GetData(pdtobj, &fmt, &stg);
    if (FAILED(hr)) return hr;

    HDROP hdrop = (HDROP)stg.hGlobal;
    UINT total = hdrop ? DragQueryFileW(hdrop, 0xFFFFFFFFu, NULL, 0) : 0;
    const DWORD max_arcs = 256;
    if (total > 0) {
        DWORD cap = (total < max_arcs) ? (DWORD)total : max_arcs;
        self->archives = (wchar_t **)calloc(cap, sizeof(wchar_t *));
        if (self->archives) {
            for (UINT i = 0; i < total && self->arc_count < cap; i++) {
                UINT need = DragQueryFileW(hdrop, i, NULL, 0);
                if (need == 0 || need > 4096) continue;
                wchar_t *path = (wchar_t *)malloc((need + 1) * sizeof(wchar_t));
                if (!path) break;
                if (DragQueryFileW(hdrop, i, path, need + 1) == 0) {
                    free(path);
                    continue;
                }
                DWORD attr = GetFileAttributesW(path);
                bool is_dir = (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
                if (!is_dir && is_archive_path(path)) {
                    self->archives[self->arc_count++] = path;
                } else {
                    free(path);
                }
            }
        }
    }
    ReleaseStgMedium(&stg);

    if (self->arc_count == 0) {
        dd_clear_archives(self);
        return S_FALSE;
    }
    return S_OK;
}

static const IShellExtInitVtbl g_DDInitVtbl = {
    DDInit_QueryInterface,
    DDInit_AddRef,
    DDInit_Release,
    DDInit_Initialize
};

/* --- IContextMenu --- */
static HRESULT STDMETHODCALLTYPE DDMenu_QueryInterface(IContextMenu *This, REFIID riid, void **ppv) {
    return dd_qi_common(dd_from_menu(This), riid, ppv);
}

static ULONG STDMETHODCALLTYPE DDMenu_AddRef(IContextMenu *This) {
    return dd_addref_common(dd_from_menu(This));
}

static ULONG STDMETHODCALLTYPE DDMenu_Release(IContextMenu *This) {
    return dd_release_common(dd_from_menu(This));
}

static HRESULT STDMETHODCALLTYPE DDMenu_QueryContextMenu(IContextMenu *This, HMENU hmenu, UINT indexMenu,
                                                         UINT idCmdFirst, UINT idCmdLast, UINT uFlags) {
    KramDragDrop *self = dd_from_menu(This);
    if (!hmenu || (uFlags & CMF_DEFAULTONLY)) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
    if (self->arc_count == 0 || !self->dest_dir[0]) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
    if (idCmdLast < idCmdFirst || (idCmdLast - idCmdFirst + 1u) < DD_CMD_COUNT) {
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
    }

    if (!self->hbmp_app) {
        wchar_t exe[MAX_PATH * 2];
        get_kramgui_path(exe, MAX_PATH * 2);
        int sz = GetSystemMetrics(SM_CXSMICON);
        if (sz < 16) sz = 16;
        /* Resource ID 1 = kram.ico in kram.rc */
        self->hbmp_app = dd_load_icon_pargb(exe, 1, sz);
    }

    int cur_cnt = GetMenuItemCount(hmenu);
    if (cur_cnt < 0) cur_cnt = 0;
    if (indexMenu > (UINT)cur_cnt) indexMenu = (UINT)cur_cnt;

    bool sep_before = (indexMenu > 0) && !dd_menu_item_is_sep(hmenu, indexMenu - 1);
    bool sep_after  = (indexMenu < (UINT)cur_cnt) && !dd_menu_item_is_sep(hmenu, indexMenu);

    UINT pos = indexMenu;
    if (sep_before) {
        MENUITEMINFOW sep;
        memset(&sep, 0, sizeof(sep));
        sep.cbSize = sizeof(sep);
        sep.fMask = MIIM_FTYPE;
        sep.fType = MFT_SEPARATOR;
        InsertMenuItemW(hmenu, pos++, TRUE, &sep);
    }

    wchar_t sub_lbl[256];
    if (self->arc_count == 1) {
        const wchar_t *base = wcsrchr(self->archives[0], L'\\');
        base = base ? (base + 1) : self->archives[0];
        wchar_t stem[260];
        wcsncpy(stem, base, 259);
        stem[259] = 0;
        wchar_t *dot = wcsrchr(stem, L'.');
        if (dot && dot > stem) *dot = 0;
        wchar_t esc[160];
        dd_escape_menu_text(stem, esc, 160, 44);
        swprintf(sub_lbl, 256, L"Extract to \"%s\\\" with KRAM", esc);
    } else {
        swprintf(sub_lbl, 256, L"Extract each to subfolder\\ with KRAM");
    }

    const wchar_t *labels[DD_CMD_COUNT] = {
        L"Extract here with KRAM",
        sub_lbl,
        L"Extract files with KRAM..."
    };

    for (UINT i = 0; i < DD_CMD_COUNT; i++) {
        MENUITEMINFOW mii;
        memset(&mii, 0, sizeof(mii));
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_ID | MIIM_STRING | (self->hbmp_app ? MIIM_BITMAP : 0);
        mii.wID = idCmdFirst + i;
        mii.dwTypeData = (LPWSTR)labels[i];
        mii.hbmpItem = self->hbmp_app;
        InsertMenuItemW(hmenu, pos++, TRUE, &mii);
    }

    if (sep_after) {
        MENUITEMINFOW sep;
        memset(&sep, 0, sizeof(sep));
        sep.cbSize = sizeof(sep);
        sep.fMask = MIIM_FTYPE;
        sep.fType = MFT_SEPARATOR;
        InsertMenuItemW(hmenu, pos++, TRUE, &sep);
    }

    return MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, DD_CMD_COUNT);
}

static HRESULT STDMETHODCALLTYPE DDMenu_InvokeCommand(IContextMenu *This, CMINVOKECOMMANDINFO *pici) {
    KramDragDrop *self = dd_from_menu(This);
    if (!pici) return E_INVALIDARG;
    if (self->arc_count == 0 || !self->dest_dir[0]) return E_FAIL;

    int cmd = -1;
    bool is_unicode = (pici->cbSize >= sizeof(CMINVOKECOMMANDINFOEX)) &&
                      ((pici->fMask & CMIC_MASK_UNICODE) != 0);
    if (is_unicode && !IS_INTRESOURCE(((const CMINVOKECOMMANDINFOEX *)pici)->lpVerbW)) {
        LPCWSTR vw = ((const CMINVOKECOMMANDINFOEX *)pici)->lpVerbW;
        for (int i = 0; i < DD_CMD_COUNT; i++) {
            if (_wcsicmp(vw, k_dd_verbs_w[i]) == 0) { cmd = i; break; }
        }
    } else if (!IS_INTRESOURCE(pici->lpVerb)) {
        for (int i = 0; i < DD_CMD_COUNT; i++) {
            if (_stricmp(pici->lpVerb, k_dd_verbs_a[i]) == 0) { cmd = i; break; }
        }
    } else {
        UINT id = LOWORD(pici->lpVerb);
        if (id < DD_CMD_COUNT) cmd = (int)id;
    }
    if (cmd < 0) return E_INVALIDARG;

    const wchar_t *flag =
        (cmd == DD_EXTRACT_HERE)   ? L"--extract-here" :
        (cmd == DD_EXTRACT_SUB)    ? L"--extract-folder" :
                                     L"--extract-dialog";

    wchar_t exe[MAX_PATH * 2];
    get_kramgui_path(exe, MAX_PATH * 2);

    const size_t cap = 32760;
    wchar_t *cmdline = (wchar_t *)calloc(cap, sizeof(wchar_t));
    if (!cmdline) return E_OUTOFMEMORY;

    size_t pos = (size_t)swprintf(cmdline, cap, L"\"%s\" %s --dest", exe, flag);
    if (!dd_append_quoted_arg(cmdline, cap, &pos, self->dest_dir)) {
        free(cmdline);
        return E_FAIL;
    }

    DWORD count = (cmd == DD_EXTRACT_DIALOG) ? 1u : self->arc_count;
    DWORD added = 0;
    for (DWORD i = 0; i < count; i++) {
        if (!dd_append_quoted_arg(cmdline, cap, &pos, self->archives[i])) break;
        added++;
    }
    if (added == 0) {
        free(cmdline);
        return E_FAIL;
    }

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL ok = CreateProcessW(exe, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
    free(cmdline);
    if (!ok) return HRESULT_FROM_WIN32(GetLastError());

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE DDMenu_GetCommandString(IContextMenu *This, UINT_PTR idCmd, UINT uType,
                                                       UINT *pReserved, CHAR *pszName, UINT cchMax) {
    (void)This; (void)pReserved;
    if (idCmd >= DD_CMD_COUNT) return E_INVALIDARG;
    if (uType == GCS_VALIDATEA || uType == GCS_VALIDATEW) return S_OK;
    if (!pszName || cchMax == 0) return E_INVALIDARG;

    switch (uType) {
        case GCS_VERBA:
            snprintf(pszName, cchMax, "%s", k_dd_verbs_a[idCmd]);
            return S_OK;
        case GCS_VERBW:
            wcsncpy((wchar_t *)pszName, k_dd_verbs_w[idCmd], cchMax - 1);
            ((wchar_t *)pszName)[cchMax - 1] = 0;
            return S_OK;
        case GCS_HELPTEXTA:
            WideCharToMultiByte(CP_ACP, 0, k_dd_help_w[idCmd], -1, pszName, (int)cchMax, NULL, NULL);
            pszName[cchMax - 1] = '\0';
            return S_OK;
        case GCS_HELPTEXTW:
            wcsncpy((wchar_t *)pszName, k_dd_help_w[idCmd], cchMax - 1);
            ((wchar_t *)pszName)[cchMax - 1] = 0;
            return S_OK;
        default:
            return E_NOTIMPL;
    }
}

static const IContextMenuVtbl g_DDMenuVtbl = {
    DDMenu_QueryInterface,
    DDMenu_AddRef,
    DDMenu_Release,
    DDMenu_QueryContextMenu,
    DDMenu_InvokeCommand,
    DDMenu_GetCommandString
};

static KramDragDrop *create_drag_drop(void) {
    KramDragDrop *d = (KramDragDrop *)calloc(1, sizeof(KramDragDrop));
    if (!d) return NULL;
    d->lpInitVtbl = &g_DDInitVtbl;
    d->lpMenuVtbl = &g_DDMenuVtbl;
    d->ref = 1;
    InterlockedIncrement(&g_cDllRef);
    return d;
}

/* ============================================================================
 * COM Class Factory & DLL Entry Points
 * ============================================================================ */
enum {
    FAC_KIND_EXPLORER_CMD = 0,
    FAC_KIND_DRAG_DROP    = 1
};

typedef struct {
    const IClassFactoryVtbl *lpVtbl;
    volatile LONG ref;
    int kind;
} KramFactory;

static HRESULT STDMETHODCALLTYPE Fac_QueryInterface(IClassFactory *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory)) {
        *ppv = This;
        IClassFactory_AddRef(This);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE Fac_AddRef(IClassFactory *This) {
    return (ULONG)InterlockedIncrement(&((KramFactory *)This)->ref);
}

static ULONG STDMETHODCALLTYPE Fac_Release(IClassFactory *This) {
    KramFactory *f = (KramFactory *)This;
    ULONG r = (ULONG)InterlockedDecrement(&f->ref);
    if (r == 0) {
        free(f);
        InterlockedDecrement(&g_cDllRef);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE Fac_CreateInstance(IClassFactory *This, IUnknown *pUnkOuter,
                                                    REFIID riid, void **ppv) {
    KramFactory *f = (KramFactory *)This;
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (pUnkOuter) return CLASS_E_NOAGGREGATION;
    if (f->kind == FAC_KIND_DRAG_DROP) {
        KramDragDrop *dd = create_drag_drop();
        if (!dd) return E_OUTOFMEMORY;
        HRESULT hr = dd_qi_common(dd, riid, ppv);
        dd_release_common(dd);
        return hr;
    }
    KramCmd *cmd = create_cmd(CMD_ROOT);
    if (!cmd) return E_OUTOFMEMORY;
    HRESULT hr = IExplorerCommand_QueryInterface((IExplorerCommand *)cmd, riid, ppv);
    IExplorerCommand_Release((IExplorerCommand *)cmd);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Fac_LockServer(IClassFactory *This, BOOL fLock) {
    (void)This;
    if (fLock) InterlockedIncrement(&g_cDllRef);
    else InterlockedDecrement(&g_cDllRef);
    return S_OK;
}

static const IClassFactoryVtbl g_FacVtbl = {
    Fac_QueryInterface,
    Fac_AddRef,
    Fac_Release,
    Fac_CreateInstance,
    Fac_LockServer
};

HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID *ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    int kind = -1;
    if (IsEqualCLSID(rclsid, &CLSID_KramExplorerCommand)) kind = FAC_KIND_EXPLORER_CMD;
    else if (IsEqualCLSID(rclsid, &CLSID_KramDragDropHandler)) kind = FAC_KIND_DRAG_DROP;
    else return CLASS_E_CLASSNOTAVAILABLE;

    KramFactory *f = (KramFactory *)calloc(1, sizeof(KramFactory));
    if (!f) return E_OUTOFMEMORY;
    f->lpVtbl = &g_FacVtbl;
    f->ref = 1;
    f->kind = kind;
    InterlockedIncrement(&g_cDllRef);
    HRESULT hr = IClassFactory_QueryInterface((IClassFactory *)f, riid, ppv);
    IClassFactory_Release((IClassFactory *)f);
    return hr;
}

HRESULT STDAPICALLTYPE DllCanUnloadNow(void) {
    return (g_cDllRef == 0) ? S_OK : S_FALSE;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}
