#include "gui_internal.h"
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

/* ============================================================================
 * KRAM Pure C GitHub Releases Auto-Updater (WinHTTP, Zero External Deps)
 * Checks: https://api.github.com/repos/bommerts/KRAM/releases/latest
 * Downloads verified Windows Setup executable & launches silent in-place update
 * ============================================================================ */

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 0x00000800
#endif
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

static bool get_optional_github_token(wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    DWORD n = GetEnvironmentVariableW(L"KRAM_GITHUB_TOKEN", out, (DWORD)cap);
    if (n > 0 && n < cap) return true;
    n = GetEnvironmentVariableW(L"GITHUB_TOKEN", out, (DWORD)cap);
    if (n > 0 && n < cap) return true;

    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\KRAM", 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        DWORD type = 0, cb = (DWORD)((cap - 1) * sizeof(wchar_t));
        LONG rc = RegQueryValueExW(hk, L"GitHubToken", NULL, &type, (LPBYTE)out, &cb);
        RegCloseKey(hk);
        if (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && out[0]) {
            out[cap - 1] = 0;
            return true;
        }
    }
    out[0] = 0;
    return false;
}

bool gui_updater_parse_semver(const char *ver, int out[3]) {
    if (!ver || !out) return false;
    out[0] = out[1] = out[2] = 0;
    const char *p = ver;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == 'v' || *p == 'V') p++;
    if (!isdigit((unsigned char)*p)) return false;

    for (int part = 0; part < 3; part++) {
        if (!isdigit((unsigned char)*p)) break;
        int val = 0;
        while (isdigit((unsigned char)*p)) {
            val = val * 10 + (*p - '0');
            if (val > 999999) val = 999999;
            p++;
        }
        out[part] = val;
        if (*p == '.') p++;
        else break;
    }
    return true;
}

bool gui_updater_is_newer(const char *remote_ver, const char *local_ver) {
    int r[3] = {0}, l[3] = {0};
    if (!gui_updater_parse_semver(remote_ver, r)) return false;
    if (!gui_updater_parse_semver(local_ver, l)) return false;
    for (int i = 0; i < 3; i++) {
        if (r[i] != l[i]) return (r[i] > l[i]);
    }
    return false;
}

/* --- Minimal Safe JSON Helpers (Depth-Aware, Escape-Safe) --- */
static const char *json_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static const char *json_read_string(const char *p, char *out, size_t cap) {
    if (*p != '"') return NULL;
    p++;
    size_t w = 0;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            char e = *p++;
            if (e == '"' || e == '\\' || e == '/') c = e;
            else if (e == 'n') c = '\n';
            else if (e == 'r') c = '\r';
            else if (e == 't') c = '\t';
            else if (e == 'u' && p[0] && p[1] && p[2] && p[3]) {
                unsigned code = 0;
                for (int k = 0; k < 4; k++) {
                    char h = p[k];
                    code <<= 4;
                    if (h >= '0' && h <= '9') code |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') code |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') code |= (unsigned)(h - 'A' + 10);
                }
                p += 4;
                c = (code < 128) ? (char)code : '?';
            } else {
                c = e;
            }
        }
        if (out && w + 1 < cap) out[w++] = c;
    }
    if (out && cap > 0) out[w] = '\0';
    return (*p == '"') ? (p + 1) : NULL;
}

static const char *json_skip_value(const char *p) {
    p = json_skip_ws(p);
    if (!*p) return p;
    if (*p == '"') {
        const char *e = json_read_string(p, NULL, 0);
        return e ? e : (p + strlen(p));
    }
    if (*p == '{' || *p == '[') {
        char open_c = *p, close_c = (*p == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                const char *e = json_read_string(p, NULL, 0);
                if (!e) return p + strlen(p);
                p = e;
                continue;
            }
            if (*p == open_c) depth++;
            else if (*p == close_c) depth--;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

/* Find a direct child field inside a JSON object starting at `{` */
static const char *json_obj_find_field(const char *obj_start, const char *target_key) {
    const char *p = json_skip_ws(obj_start);
    if (*p != '{') return NULL;
    p++;
    for (;;) {
        p = json_skip_ws(p);
        if (!*p || *p == '}') return NULL;
        if (*p == ',') { p++; continue; }
        if (*p != '"') return NULL;
        char key[128];
        p = json_read_string(p, key, sizeof(key));
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p != ':') return NULL;
        p = json_skip_ws(p + 1);
        if (strcmp(key, target_key) == 0) return p;
        p = json_skip_value(p);
    }
}

static bool json_obj_get_str(const char *obj, const char *key, char *out, size_t cap) {
    const char *v = json_obj_find_field(obj, key);
    if (!v || *v != '"') return false;
    return json_read_string(v, out, cap) != NULL;
}

static bool json_obj_get_u64(const char *obj, const char *key, uint64_t *out) {
    const char *v = json_obj_find_field(obj, key);
    if (!v || !isdigit((unsigned char)*v)) return false;
    *out = strtoull(v, NULL, 10);
    return true;
}

static bool ci_contains(const char *hay, const char *needle) {
    size_t nl = strlen(needle);
    if (nl == 0) return true;
    for (const char *p = hay; *p; p++) {
        size_t k = 0;
        while (k < nl && p[k] && tolower((unsigned char)p[k]) == tolower((unsigned char)needle[k])) k++;
        if (k == nl) return true;
    }
    return false;
}

static bool ci_ends_with(const char *s, const char *suf) {
    size_t sl = strlen(s), fl = strlen(suf);
    return (sl >= fl && _stricmp(s + sl - fl, suf) == 0);
}

static int score_windows_asset(const char *name) {
    if (!ci_ends_with(name, ".exe")) return 0;
    int score = 1;
    if (ci_contains(name, "setup") || ci_contains(name, "installer")) score += 3;
    if (ci_contains(name, "x64") || ci_contains(name, "win64") || ci_contains(name, "amd64")) score += 2;
    if (ci_contains(name, "kram")) score += 1;
    return score;
}

/* --- WinHTTP Session & HTTPS Helpers --- */
static HINTERNET open_http_session(void) {
    wchar_t ua[128];
    wchar_t wver[32];
    gui_a2w(KRAM_APP_VERSION, wver, 32);
    swprintf(ua, 128, L"KRAM-Archiver/%s", wver);

    HINTERNET h = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h) {
        h = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!h) return NULL;

    DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(h, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos))) {
        protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(h, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
    }
    WinHttpSetTimeouts(h, 8000, 10000, 15000, 30000);
    return h;
}

static bool winhttp_get_to_buf(const wchar_t *url, const wchar_t *extra_headers,
                               bool follow_redirects, DWORD *out_status,
                               wchar_t *out_location, size_t loc_cap,
                               kram_buf_t *out_body, char *err_buf, size_t err_cap) {
    if (out_status) *out_status = 0;
    if (out_location && loc_cap > 0) out_location[0] = 0;
    if (out_body) buf_init(out_body);

    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[2048] = {0};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath  = path; uc.dwUrlPathLength  = 2048;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) {
        if (err_buf) snprintf(err_buf, err_cap, "Invalid update URL.");
        return false;
    }

    HINTERNET hSess = open_http_session();
    if (!hSess) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed to initialize WinHTTP session.");
        return false;
    }

    HINTERNET hConn = WinHttpConnect(hSess, host, uc.nPort, 0);
    if (!hConn) {
        DWORD e = GetLastError();
        WinHttpCloseHandle(hSess);
        if (err_buf) snprintf(err_buf, err_cap, "Could not connect to server (error %lu).", (unsigned long)e);
        return false;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path[0] ? path : L"/",
                                        NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        DWORD e = GetLastError();
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSess);
        if (err_buf) snprintf(err_buf, err_cap, "Failed to open HTTP request (error %lu).", (unsigned long)e);
        return false;
    }

    DWORD redir = follow_redirects ? WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS : WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    if (extra_headers && extra_headers[0]) {
        WinHttpAddRequestHeaders(hReq, extra_headers, (DWORD)-1L,
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    bool ok = false;
    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, NULL)) {
        DWORD e = GetLastError();
        if (err_buf) snprintf(err_buf, err_cap, "Network request failed (WinHTTP error %lu).", (unsigned long)e);
        goto cleanup;
    }

    DWORD status = 0, st_sz = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &st_sz, WINHTTP_NO_HEADER_INDEX);
    if (out_status) *out_status = status;

    if (out_location && loc_cap > 0) {
        DWORD lcb = (DWORD)((loc_cap - 1) * sizeof(wchar_t));
        if (!WinHttpQueryHeaders(hReq, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                 out_location, &lcb, WINHTTP_NO_HEADER_INDEX)) {
            out_location[0] = 0;
        }
    }

    if (out_body) {
        const size_t max_body = 2 * 1024 * 1024; /* 2 MB JSON cap */
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
            if (avail > 65536) avail = 65536;
            if (out_body->len + avail > max_body) break;
            buf_reserve(out_body, avail + 1);
            DWORD got = 0;
            if (!WinHttpReadData(hReq, out_body->data + out_body->len, avail, &got) || got == 0) break;
            out_body->len += got;
        }
        buf_push(out_body, 0);
    }
    ok = true;

cleanup:
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSess);
    return ok;
}

static bool winhttp_download_file(const wchar_t *url, const wchar_t *extra_headers,
                                  const wchar_t *dst_path, uint64_t *out_bytes,
                                  char *err_buf, size_t err_cap) {
    if (out_bytes) *out_bytes = 0;

    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[2048] = {0};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath  = path; uc.dwUrlPathLength  = 2048;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) {
        if (err_buf) snprintf(err_buf, err_cap, "Invalid asset download URL.");
        return false;
    }

    HINTERNET hSess = open_http_session();
    if (!hSess) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed to initialize WinHTTP session.");
        return false;
    }
    WinHttpSetTimeouts(hSess, 10000, 15000, 30000, 120000);

    HINTERNET hConn = WinHttpConnect(hSess, host, uc.nPort, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSess);
        if (err_buf) snprintf(err_buf, err_cap, "Could not connect to download host.");
        return false;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path[0] ? path : L"/",
                                        NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSess);
        if (err_buf) snprintf(err_buf, err_cap, "Failed to open download request.");
        return false;
    }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
    if (extra_headers && extra_headers[0]) {
        WinHttpAddRequestHeaders(hReq, extra_headers, (DWORD)-1L,
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    bool ok = false;
    HANDLE hf = INVALID_HANDLE_VALUE;
    uint8_t *chunk = NULL;
    uint64_t total = 0;

    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, NULL)) {
        DWORD e = GetLastError();
        if (err_buf) snprintf(err_buf, err_cap, "Download failed (WinHTTP error %lu).", (unsigned long)e);
        goto cleanup;
    }

    DWORD status = 0, st_sz = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &st_sz, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        if (err_buf) snprintf(err_buf, err_cap, "Download returned HTTP %lu.", (unsigned long)status);
        goto cleanup;
    }

    hf = CreateFileW(dst_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        if (err_buf) snprintf(err_buf, err_cap, "Failed to create temporary update file.");
        goto cleanup;
    }

    chunk = (uint8_t *)malloc(65536);
    if (!chunk) {
        if (err_buf) snprintf(err_buf, err_cap, "Out of memory during update download.");
        goto cleanup;
    }

    const uint64_t max_bytes = 256ULL * 1024ULL * 1024ULL;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
            if (err_buf) snprintf(err_buf, err_cap, "Connection interrupted during update download.");
            goto cleanup;
        }
        if (avail == 0) break;
        if (avail > 65536) avail = 65536;
        DWORD got = 0;
        if (!WinHttpReadData(hReq, chunk, avail, &got)) {
            if (err_buf) snprintf(err_buf, err_cap, "Read error during update download.");
            goto cleanup;
        }
        if (got == 0) break;
        if (total + got > max_bytes) {
            if (err_buf) snprintf(err_buf, err_cap, "Update file exceeds safety size limit.");
            goto cleanup;
        }
        DWORD written = 0;
        if (!WriteFile(hf, chunk, got, &written, NULL) || written != got) {
            if (err_buf) snprintf(err_buf, err_cap, "Disk write error saving update installer.");
            goto cleanup;
        }
        total += got;
    }

    if (out_bytes) *out_bytes = total;
    ok = true;

cleanup:
    free(chunk);
    if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
    if (!ok) DeleteFileW(dst_path);
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSess);
    return ok;
}

bool gui_updater_check(gui_update_info_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    wchar_t wrepo[128], url[512];
    gui_a2w(KRAM_GITHUB_REPO, wrepo, 128);
    swprintf(url, 512, L"https://api.github.com/repos/%s/releases/latest", wrepo);

    wchar_t tok[256] = {0}, hdrs[512];
    if (get_optional_github_token(tok, 256)) {
        swprintf(hdrs, 512,
                 L"Accept: application/vnd.github+json\r\n"
                 L"X-GitHub-Api-Version: 2022-11-28\r\n"
                 L"Authorization: Bearer %s\r\n", tok);
    } else {
        wcscpy(hdrs,
               L"Accept: application/vnd.github+json\r\n"
               L"X-GitHub-Api-Version: 2022-11-28\r\n");
    }

    DWORD status = 0;
    kram_buf_t body;
    buf_init(&body);
    if (!winhttp_get_to_buf(url, hdrs, true, &status, NULL, 0, &body, out->error, sizeof(out->error))) {
        buf_free(&body);
        return false;
    }

    if (status == 404) {
        snprintf(out->error, sizeof(out->error),
                 "No published GitHub release found on %s (or repo is private).", KRAM_GITHUB_REPO);
        buf_free(&body);
        return false;
    }
    if (status == 401 || status == 403) {
        snprintf(out->error, sizeof(out->error),
                 "GitHub API access denied or rate-limited (HTTP %lu).", (unsigned long)status);
        buf_free(&body);
        return false;
    }
    if (status != 200 || body.len == 0) {
        snprintf(out->error, sizeof(out->error),
                 "Unexpected response from GitHub Releases (HTTP %lu).", (unsigned long)status);
        buf_free(&body);
        return false;
    }

    const char *json = (const char *)body.data;
    if (!json_obj_get_str(json, "tag_name", out->latest_tag, sizeof(out->latest_tag))) {
        snprintf(out->error, sizeof(out->error), "Release metadata missing tag_name.");
        buf_free(&body);
        return false;
    }
    json_obj_get_str(json, "html_url", out->release_url, sizeof(out->release_url));

    /* Clean normalized version string */
    const char *vp = out->latest_tag;
    if (*vp == 'v' || *vp == 'V') vp++;
    snprintf(out->latest_version, sizeof(out->latest_version), "%s", vp);

    /* Scan assets[] for best Windows installer (.exe) */
    const char *assets = json_obj_find_field(json, "assets");
    int best_score = 0;
    if (assets && *assets == '[') {
        const char *p = assets + 1;
        for (;;) {
            p = json_skip_ws(p);
            if (!*p || *p == ']') break;
            if (*p == ',') { p++; continue; }
            if (*p == '{') {
                char aname[160] = {0}, adl[512] = {0}, aapi[512] = {0};
                uint64_t asz = 0;
                json_obj_get_str(p, "name", aname, sizeof(aname));
                json_obj_get_str(p, "browser_download_url", adl, sizeof(adl));
                json_obj_get_str(p, "url", aapi, sizeof(aapi));
                json_obj_get_u64(p, "size", &asz);
                int sc = score_windows_asset(aname);
                if (sc > best_score && (adl[0] || aapi[0])) {
                    best_score = sc;
                    snprintf(out->asset_name, sizeof(out->asset_name), "%s", aname);
                    snprintf(out->download_url, sizeof(out->download_url), "%s", adl);
                    snprintf(out->api_asset_url, sizeof(out->api_asset_url), "%s", aapi);
                    out->asset_size = asz;
                    out->has_installer_asset = true;
                }
            }
            p = json_skip_value(p);
        }
    }

    out->checked = true;
    out->update_available = gui_updater_is_newer(out->latest_tag, KRAM_APP_VERSION);
    buf_free(&body);
    return true;
}

bool gui_updater_download(const gui_update_info_t *info, wchar_t *out_installer_path, size_t out_cap,
                          char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!info || !info->has_installer_asset || (!info->download_url[0] && !info->api_asset_url[0])) {
        if (err_buf) snprintf(err_buf, err_cap, "Release does not contain a Windows installer (.exe) asset.");
        return false;
    }

    wchar_t tmp_dir[MAX_PATH] = {0};
    if (GetTempPathW(MAX_PATH, tmp_dir) == 0) wcscpy(tmp_dir, L".\\");

    /* Sanitize version tag for safe temp filename */
    wchar_t wver[64] = {0};
    size_t wi = 0;
    for (size_t i = 0; info->latest_version[i] && wi + 1 < 64; i++) {
        char c = info->latest_version[i];
        if (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_') wver[wi++] = (wchar_t)c;
    }
    if (wi == 0) wcscpy(wver, L"latest");

    wchar_t final_path[MAX_PATH * 2], part_path[MAX_PATH * 2];
    swprintf(final_path, MAX_PATH * 2, L"%sKRAM-Update-%s.exe", tmp_dir, wver);
    swprintf(part_path,  MAX_PATH * 2, L"%sKRAM-Update-%s.exe.part", tmp_dir, wver);

    wchar_t tok[256] = {0};
    bool has_tok = get_optional_github_token(tok, 256);

    wchar_t dl_url[2048] = {0};
    if (has_tok && info->api_asset_url[0]) {
        /* Resolve signed download Location using GitHub API asset endpoint (works for private repos) */
        wchar_t api_w[1024], hdrs[512];
        gui_a2w(info->api_asset_url, api_w, 1024);
        swprintf(hdrs, 512,
                 L"Accept: application/octet-stream\r\n"
                 L"X-GitHub-Api-Version: 2022-11-28\r\n"
                 L"Authorization: Bearer %s\r\n", tok);
        DWORD st = 0;
        if (winhttp_get_to_buf(api_w, hdrs, false, &st, dl_url, 2048, NULL, err_buf, err_cap) &&
            (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) && dl_url[0]) {
            /* Resolved signed redirect URL in dl_url */
        } else {
            dl_url[0] = 0;
        }
    }
    if (!dl_url[0]) {
        gui_a2w(info->download_url, dl_url, 2048);
    }

    uint64_t got_bytes = 0;
    if (!winhttp_download_file(dl_url, NULL, part_path, &got_bytes, err_buf, err_cap)) {
        return false;
    }

    /* Verify non-trivial size + PE "MZ" header */
    bool valid_pe = false;
    if (got_bytes >= 65536ULL && (info->asset_size == 0 || got_bytes == info->asset_size)) {
        HANDLE hf = CreateFileW(part_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            uint8_t mz[2] = {0, 0};
            DWORD rd = 0;
            if (ReadFile(hf, mz, 2, &rd, NULL) && rd == 2 && mz[0] == 'M' && mz[1] == 'Z') {
                valid_pe = true;
            }
            CloseHandle(hf);
        }
    }

    if (!valid_pe) {
        DeleteFileW(part_path);
        if (err_buf) snprintf(err_buf, err_cap, "Downloaded update file failed executable integrity verification.");
        return false;
    }

    if (!MoveFileExW(part_path, final_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        DeleteFileW(part_path);
        if (err_buf) snprintf(err_buf, err_cap, "Failed to finalize downloaded update installer.");
        return false;
    }

    if (out_installer_path && out_cap > 0) {
        wcsncpy(out_installer_path, final_path, out_cap - 1);
        out_installer_path[out_cap - 1] = 0;
    }
    return true;
}

bool gui_updater_launch_installer(const wchar_t *installer_path, char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!installer_path || !installer_path[0]) {
        if (err_buf) snprintf(err_buf, err_cap, "Missing installer path.");
        return false;
    }

    const wchar_t *args =
        L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /SP- "
        L"/CLOSEAPPLICATIONS /RESTARTAPPLICATIONS /KRAMUPDATE=1";

    wchar_t cmdline[MAX_PATH * 3];
    swprintf(cmdline, MAX_PATH * 3, L"\"%s\" %s", installer_path, args);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    if (CreateProcessW(installer_path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return true;
    }

    DWORD err = GetLastError();
    if (err == ERROR_ELEVATION_REQUIRED) {
        HINSTANCE hi = ShellExecuteW(NULL, L"runas", installer_path, args, NULL, SW_SHOWNORMAL);
        if ((INT_PTR)hi > 32) return true;
    }

    if (err_buf) snprintf(err_buf, err_cap, "Failed to launch update installer (error %lu).", (unsigned long)err);
    return false;
}
