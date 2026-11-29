#include "gui_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * KRAM Pure C17 GDI+ Antialiased Vector Icon & Primitives Engine
 * - Dynamically loads Windows built-in gdiplus.dll (pure C Flat API)
 * - Normalized 24x24 design grid with cubic Beziers, arcs, linear gradients,
 *   duotone tinted fills, and rounded caps/joins
 * - Zero-churn premultiplied 32bpp ARGB bitmap cache blitted via AlphaBlend
 * - Native DPI-aware app icon loading (LoadIconWithScaleDown + LoadImageW)
 * ============================================================================ */

HICON g_hicon_big   = NULL;
HICON g_hicon_small = NULL;
HICON g_hicon_about = NULL;

/* --- Minimal Pure C GDI+ Flat API Declarations (exact Windows SDK ABI) --- */
typedef int GpStatus;
typedef DWORD GpARGB;
typedef void GpGraphics;
typedef void GpBrush;
typedef void GpSolidFill;
typedef void GpLineGradient;
typedef void GpPen;
typedef void GpPath;
typedef void GpImage;
typedef void GpBitmap;

typedef struct {
    float x;
    float y;
} GpPointF;

typedef struct {
    UINT32 GdiplusVersion;
    void  *DebugEventCallback;
    BOOL   SuppressBackgroundThread;
    BOOL   SuppressExternalCodecs;
} GpStartupInput;

enum {
    GP_OK                     = 0,
    GP_UNIT_PIXEL             = 2,
    GP_FILL_ALTERNATE         = 0,
    GP_FILL_WINDING           = 1,
    GP_LINECAP_FLAT           = 0,
    GP_LINECAP_ROUND          = 2,
    GP_LINEJOIN_ROUND         = 2,
    GP_SMOOTH_ANTIALIAS       = 4,
    GP_PIXELOFFSET_HQ         = 2,
    GP_WRAP_TILEFLIPXY        = 3,
    GP_PIXFMT_32BPP_PARGB     = 0x000E200B
};

typedef GpStatus (WINAPI *pfn_GdiplusStartup)(ULONG_PTR *, const GpStartupInput *, void *);
typedef void     (WINAPI *pfn_GdiplusShutdown)(ULONG_PTR);
typedef GpStatus (WINAPI *pfn_GdipCreateFromHDC)(HDC, GpGraphics **);
typedef GpStatus (WINAPI *pfn_GdipDeleteGraphics)(GpGraphics *);
typedef GpStatus (WINAPI *pfn_GdipSetSmoothingMode)(GpGraphics *, int);
typedef GpStatus (WINAPI *pfn_GdipSetPixelOffsetMode)(GpGraphics *, int);
typedef GpStatus (WINAPI *pfn_GdipGraphicsClear)(GpGraphics *, GpARGB);
typedef GpStatus (WINAPI *pfn_GdipCreateSolidFill)(GpARGB, GpSolidFill **);
typedef GpStatus (WINAPI *pfn_GdipCreateLineBrush)(const GpPointF *, const GpPointF *, GpARGB, GpARGB, int, GpLineGradient **);
typedef GpStatus (WINAPI *pfn_GdipDeleteBrush)(GpBrush *);
typedef GpStatus (WINAPI *pfn_GdipCreatePen1)(GpARGB, float, int, GpPen **);
typedef GpStatus (WINAPI *pfn_GdipSetPenStartCap)(GpPen *, int);
typedef GpStatus (WINAPI *pfn_GdipSetPenEndCap)(GpPen *, int);
typedef GpStatus (WINAPI *pfn_GdipSetPenLineJoin)(GpPen *, int);
typedef GpStatus (WINAPI *pfn_GdipDeletePen)(GpPen *);
typedef GpStatus (WINAPI *pfn_GdipCreatePath)(int, GpPath **);
typedef GpStatus (WINAPI *pfn_GdipDeletePath)(GpPath *);
typedef GpStatus (WINAPI *pfn_GdipStartPathFigure)(GpPath *);
typedef GpStatus (WINAPI *pfn_GdipClosePathFigure)(GpPath *);
typedef GpStatus (WINAPI *pfn_GdipAddPathLine)(GpPath *, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipAddPathLine2)(GpPath *, const GpPointF *, int);
typedef GpStatus (WINAPI *pfn_GdipAddPathArc)(GpPath *, float, float, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipAddPathBezier)(GpPath *, float, float, float, float, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipAddPathEllipse)(GpPath *, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipAddPathRectangle)(GpPath *, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipDrawPath)(GpGraphics *, GpPen *, GpPath *);
typedef GpStatus (WINAPI *pfn_GdipFillPath)(GpGraphics *, GpBrush *, GpPath *);
typedef GpStatus (WINAPI *pfn_GdipDrawLine)(GpGraphics *, GpPen *, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipDrawLines)(GpGraphics *, GpPen *, const GpPointF *, int);
typedef GpStatus (WINAPI *pfn_GdipDrawArc)(GpGraphics *, GpPen *, float, float, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipDrawEllipse)(GpGraphics *, GpPen *, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipFillEllipse)(GpGraphics *, GpBrush *, float, float, float, float);
typedef GpStatus (WINAPI *pfn_GdipCreateBitmapFromScan0)(int, int, int, int, BYTE *, GpBitmap **);
typedef GpStatus (WINAPI *pfn_GdipGetImageGraphicsContext)(GpImage *, GpGraphics **);
typedef GpStatus (WINAPI *pfn_GdipDisposeImage)(GpImage *);

typedef HRESULT (WINAPI *pfn_LoadIconWithScaleDown)(HINSTANCE, PCWSTR, int, int, HICON *);

static struct {
    HMODULE dll;
    ULONG_PTR token;
    bool ready;
    pfn_GdiplusStartup             Startup;
    pfn_GdiplusShutdown            Shutdown;
    pfn_GdipCreateFromHDC          CreateFromHDC;
    pfn_GdipDeleteGraphics         DeleteGraphics;
    pfn_GdipSetSmoothingMode       SetSmoothingMode;
    pfn_GdipSetPixelOffsetMode     SetPixelOffsetMode;
    pfn_GdipGraphicsClear          GraphicsClear;
    pfn_GdipCreateSolidFill        CreateSolidFill;
    pfn_GdipCreateLineBrush        CreateLineBrush;
    pfn_GdipDeleteBrush            FreeBrush;
    pfn_GdipCreatePen1             CreatePen1;
    pfn_GdipSetPenStartCap         SetPenStartCap;
    pfn_GdipSetPenEndCap           SetPenEndCap;
    pfn_GdipSetPenLineJoin         SetPenLineJoin;
    pfn_GdipDeletePen              FreePen;
    pfn_GdipCreatePath             CreatePath;
    pfn_GdipDeletePath             DeletePath;
    pfn_GdipStartPathFigure        StartPathFigure;
    pfn_GdipClosePathFigure        ClosePathFigure;
    pfn_GdipAddPathLine            AddPathLine;
    pfn_GdipAddPathLine2           AddPathLine2;
    pfn_GdipAddPathArc             AddPathArc;
    pfn_GdipAddPathBezier          AddPathBezier;
    pfn_GdipAddPathEllipse         AddPathEllipse;
    pfn_GdipAddPathRectangle       AddPathRectangle;
    pfn_GdipDrawPath               DrawPath;
    pfn_GdipFillPath               FillPath;
    pfn_GdipDrawLine               DrawLine;
    pfn_GdipDrawLines              DrawLines;
    pfn_GdipDrawArc                DrawArc;
    pfn_GdipDrawEllipse            DrawEllipse;
    pfn_GdipFillEllipse            FillEllipse;
    pfn_GdipCreateBitmapFromScan0  CreateBitmapFromScan0;
    pfn_GdipGetImageGraphicsContext GetImageGraphicsContext;
    pfn_GdipDisposeImage           DisposeImage;
} gp;

/* --- Premultiplied ARGB Icon Bitmap Cache --- */
#define ICON_CACHE_CAP 192
typedef struct {
    int      icon_id;
    int      sz;
    COLORREF col;
    bool     is_dark;
    HBITMAP  hbmp;
    int      bw;
    int      bh;
} icon_cache_entry_t;

static icon_cache_entry_t s_cache[ICON_CACHE_CAP];
static int s_cache_count = 0;

/* --- Color Utilities --- */
static inline GpARGB make_argb(BYTE a, BYTE r, BYTE g, BYTE b) {
    return ((GpARGB)a << 24) | ((GpARGB)r << 16) | ((GpARGB)g << 8) | (GpARGB)b;
}

static inline GpARGB cref_argb(COLORREF c, BYTE a) {
    return make_argb(a, GetRValue(c), GetGValue(c), GetBValue(c));
}

static COLORREF blend_cref(COLORREF c1, COLORREF c2, float t) {
    int r = (int)((1.0f - t) * GetRValue(c1) + t * GetRValue(c2) + 0.5f);
    int g = (int)((1.0f - t) * GetGValue(c1) + t * GetGValue(c2) + 0.5f);
    int b = (int)((1.0f - t) * GetBValue(c1) + t * GetBValue(c2) + 0.5f);
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return RGB(r, g, b);
}

static COLORREF lighten_cref(COLORREF c, float t) { return blend_cref(c, RGB(255, 255, 255), t); }
static COLORREF darken_cref(COLORREF c, float t)  { return blend_cref(c, RGB(0, 0, 0), t); }

/* --- Lifecycle --- */
void gui_icons_init(void) {
    memset(&gp, 0, sizeof(gp));
    gp.dll = LoadLibraryW(L"gdiplus.dll");
    if (!gp.dll) return;

    #define LOAD_GP(field, sym) gp.field = (pfn_##sym)GetProcAddress(gp.dll, #sym)
    LOAD_GP(Startup,                 GdiplusStartup);
    LOAD_GP(Shutdown,                GdiplusShutdown);
    LOAD_GP(CreateFromHDC,           GdipCreateFromHDC);
    LOAD_GP(DeleteGraphics,          GdipDeleteGraphics);
    LOAD_GP(SetSmoothingMode,        GdipSetSmoothingMode);
    LOAD_GP(SetPixelOffsetMode,      GdipSetPixelOffsetMode);
    LOAD_GP(GraphicsClear,           GdipGraphicsClear);
    LOAD_GP(CreateSolidFill,         GdipCreateSolidFill);
    LOAD_GP(CreateLineBrush,         GdipCreateLineBrush);
    LOAD_GP(FreeBrush,               GdipDeleteBrush);
    LOAD_GP(CreatePen1,              GdipCreatePen1);
    LOAD_GP(SetPenStartCap,          GdipSetPenStartCap);
    LOAD_GP(SetPenEndCap,            GdipSetPenEndCap);
    LOAD_GP(SetPenLineJoin,          GdipSetPenLineJoin);
    LOAD_GP(FreePen,                 GdipDeletePen);
    LOAD_GP(CreatePath,              GdipCreatePath);
    LOAD_GP(DeletePath,              GdipDeletePath);
    LOAD_GP(StartPathFigure,         GdipStartPathFigure);
    LOAD_GP(ClosePathFigure,         GdipClosePathFigure);
    LOAD_GP(AddPathLine,             GdipAddPathLine);
    LOAD_GP(AddPathLine2,            GdipAddPathLine2);
    LOAD_GP(AddPathArc,              GdipAddPathArc);
    LOAD_GP(AddPathBezier,           GdipAddPathBezier);
    LOAD_GP(AddPathEllipse,          GdipAddPathEllipse);
    LOAD_GP(AddPathRectangle,        GdipAddPathRectangle);
    LOAD_GP(DrawPath,                GdipDrawPath);
    LOAD_GP(FillPath,                GdipFillPath);
    LOAD_GP(DrawLine,                GdipDrawLine);
    LOAD_GP(DrawLines,               GdipDrawLines);
    LOAD_GP(DrawArc,                 GdipDrawArc);
    LOAD_GP(DrawEllipse,             GdipDrawEllipse);
    LOAD_GP(FillEllipse,             GdipFillEllipse);
    LOAD_GP(CreateBitmapFromScan0,   GdipCreateBitmapFromScan0);
    LOAD_GP(GetImageGraphicsContext, GdipGetImageGraphicsContext);
    LOAD_GP(DisposeImage,            GdipDisposeImage);
    #undef LOAD_GP

    if (!gp.Startup || !gp.Shutdown || !gp.CreateFromHDC || !gp.CreateBitmapFromScan0 ||
        !gp.GetImageGraphicsContext || !gp.CreatePath || !gp.CreatePen1 || !gp.CreateSolidFill) {
        FreeLibrary(gp.dll);
        gp.dll = NULL;
        return;
    }

    GpStartupInput in;
    memset(&in, 0, sizeof(in));
    in.GdiplusVersion = 1;
    if (gp.Startup(&gp.token, &in, NULL) == GP_OK) {
        gp.ready = true;
    }
}

void gui_icons_clear_cache(void) {
    for (int i = 0; i < s_cache_count; i++) {
        if (s_cache[i].hbmp) DeleteObject(s_cache[i].hbmp);
    }
    s_cache_count = 0;
}

void gui_icons_shutdown(void) {
    gui_icons_clear_cache();
    if (gp.ready && gp.Shutdown) {
        gp.Shutdown(gp.token);
        gp.ready = false;
    }
    if (gp.dll) {
        FreeLibrary(gp.dll);
        gp.dll = NULL;
    }
}

static HICON load_res_icon_sized(HINSTANCE hinst, int res_id, int px) {
    if (px < 16) px = 16;
    HICON hi = NULL;
    HMODULE cc = GetModuleHandleW(L"comctl32.dll");
    if (!cc) cc = LoadLibraryW(L"comctl32.dll");
    if (cc) {
        pfn_LoadIconWithScaleDown fn = (pfn_LoadIconWithScaleDown)GetProcAddress(cc, "LoadIconWithScaleDown");
        if (fn && SUCCEEDED(fn(hinst, MAKEINTRESOURCEW(res_id), px, px, &hi)) && hi) {
            return hi;
        }
    }
    return (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(res_id), IMAGE_ICON, px, px, LR_DEFAULTCOLOR);
}

void gui_icons_load_app_icons(HINSTANCE hinst) {
    gui_icons_free_app_icons();
    int cx_sm  = GetSystemMetrics(SM_CXSMICON);
    int cx_big = GetSystemMetrics(SM_CXICON);
    if (cx_sm < 16) cx_sm = gui_dpi(16);
    if (cx_big < 32) cx_big = gui_dpi(32);
    g_hicon_small = load_res_icon_sized(hinst, 1, cx_sm);
    g_hicon_big   = load_res_icon_sized(hinst, 1, cx_big);
    g_hicon_about = load_res_icon_sized(hinst, 1, gui_dpi(56));
}

void gui_icons_free_app_icons(void) {
    if (g_hicon_big)   { DestroyIcon(g_hicon_big);   g_hicon_big   = NULL; }
    if (g_hicon_small) { DestroyIcon(g_hicon_small); g_hicon_small = NULL; }
    if (g_hicon_about) { DestroyIcon(g_hicon_about); g_hicon_about = NULL; }
}

/* ============================================================================
 * Smooth GDI+ Path & Pen Helpers (24x24 Normalized Viewbox)
 * ============================================================================ */
typedef struct {
    GpGraphics *g;
    float ox;   /* pixel origin X */
    float oy;   /* pixel origin Y */
    float sc;   /* scale: px / 24.0f */
} icon_ctx_t;

static inline float vx(const icon_ctx_t *c, float x) { return c->ox + x * c->sc; }
static inline float vy(const icon_ctx_t *c, float y) { return c->oy + y * c->sc; }
static inline float vs(const icon_ctx_t *c, float s) { return s * c->sc; }

static GpPen *make_round_pen(GpARGB argb, float width_px) {
    if (width_px < 1.15f) width_px = 1.15f;
    GpPen *pen = NULL;
    if (gp.CreatePen1(argb, width_px, GP_UNIT_PIXEL, &pen) != GP_OK || !pen) return NULL;
    gp.SetPenStartCap(pen, GP_LINECAP_ROUND);
    gp.SetPenEndCap(pen, GP_LINECAP_ROUND);
    gp.SetPenLineJoin(pen, GP_LINEJOIN_ROUND);
    return pen;
}

static GpPath *make_rrect_path(float x, float y, float w, float h, float r) {
    GpPath *p = NULL;
    if (gp.CreatePath(GP_FILL_WINDING, &p) != GP_OK || !p) return NULL;
    if (w <= 0.0f || h <= 0.0f) return p;
    float max_r = (w < h ? w : h) * 0.5f;
    if (r > max_r) r = max_r;
    if (r <= 0.25f) {
        gp.AddPathRectangle(p, x, y, w, h);
    } else {
        float d = r * 2.0f;
        gp.AddPathArc(p, x,         y,         d, d, 180.0f, 90.0f);
        gp.AddPathArc(p, x + w - d, y,         d, d, 270.0f, 90.0f);
        gp.AddPathArc(p, x + w - d, y + h - d, d, d,   0.0f, 90.0f);
        gp.AddPathArc(p, x,         y + h - d, d, d,  90.0f, 90.0f);
        gp.ClosePathFigure(p);
    }
    return p;
}

static void v_rrect_fill(const icon_ctx_t *c, float x, float y, float w, float h, float r, GpBrush *br) {
    GpPath *p = make_rrect_path(vx(c, x), vy(c, y), vs(c, w), vs(c, h), vs(c, r));
    if (p) { gp.FillPath(c->g, br, p); gp.DeletePath(p); }
}

static void v_rrect_stroke(const icon_ctx_t *c, float x, float y, float w, float h, float r, GpPen *pen) {
    GpPath *p = make_rrect_path(vx(c, x), vy(c, y), vs(c, w), vs(c, h), vs(c, r));
    if (p) { gp.DrawPath(c->g, pen, p); gp.DeletePath(p); }
}

static void v_line(const icon_ctx_t *c, float x1, float y1, float x2, float y2, GpPen *pen) {
    gp.DrawLine(c->g, pen, vx(c, x1), vy(c, y1), vx(c, x2), vy(c, y2));
}

static void v_polyline(const icon_ctx_t *c, const float *xy, int npts, GpPen *pen) {
    GpPointF pts[16];
    if (npts > 16) npts = 16;
    for (int i = 0; i < npts; i++) {
        pts[i].x = vx(c, xy[i * 2]);
        pts[i].y = vy(c, xy[i * 2 + 1]);
    }
    gp.DrawLines(c->g, pen, pts, npts);
}

static void v_circle_fill(const icon_ctx_t *c, float cx, float cy, float r, GpBrush *br) {
    gp.FillEllipse(c->g, br, vx(c, cx - r), vy(c, cy - r), vs(c, r * 2.0f), vs(c, r * 2.0f));
}

static void v_circle_stroke(const icon_ctx_t *c, float cx, float cy, float r, GpPen *pen) {
    gp.DrawEllipse(c->g, pen, vx(c, cx - r), vy(c, cy - r), vs(c, r * 2.0f), vs(c, r * 2.0f));
}

static GpLineGradient *v_vgrad(const icon_ctx_t *c, float y1, float y2, GpARGB top_col, GpARGB bot_col) {
    GpPointF p1 = { vx(c, 12.0f), vy(c, y1) };
    GpPointF p2 = { vx(c, 12.0f), vy(c, y2) };
    GpLineGradient *br = NULL;
    gp.CreateLineBrush(&p1, &p2, top_col, bot_col, GP_WRAP_TILEFLIPXY, &br);
    return br;
}

/* Smooth GDI+ Antialiased Rounded Rectangle (used by buttons, pills, bars, cards) */
bool gui_gdip_fill_round_rect(HDC hdc, const RECT *rc, float rad, COLORREF fill, COLORREF border) {
    if (!gp.ready || !rc) return false;
    float w = (float)(rc->right - rc->left);
    float h = (float)(rc->bottom - rc->top);
    if (w <= 0.0f || h <= 0.0f) return true;

    GpGraphics *g = NULL;
    if (gp.CreateFromHDC(hdc, &g) != GP_OK || !g) return false;
    gp.SetSmoothingMode(g, GP_SMOOTH_ANTIALIAS);
    gp.SetPixelOffsetMode(g, GP_PIXELOFFSET_HQ);

    if (fill != CLR_NONE) {
        GpSolidFill *br = NULL;
        if (gp.CreateSolidFill(cref_argb(fill, 255), &br) == GP_OK && br) {
            GpPath *p = make_rrect_path((float)rc->left, (float)rc->top, w, h, rad);
            if (p) { gp.FillPath(g, br, p); gp.DeletePath(p); }
            gp.FreeBrush(br);
        }
    }
    if (border != CLR_NONE && w >= 2.0f && h >= 2.0f) {
        GpPen *pen = NULL;
        if (gp.CreatePen1(cref_argb(border, 255), 1.0f, GP_UNIT_PIXEL, &pen) == GP_OK && pen) {
            GpPath *p = make_rrect_path((float)rc->left + 0.5f, (float)rc->top + 0.5f, w - 1.0f, h - 1.0f, rad > 0.5f ? rad - 0.5f : 0.0f);
            if (p) { gp.DrawPath(g, pen, p); gp.DeletePath(p); }
            gp.FreePen(pen);
        }
    }

    gp.DeleteGraphics(g);
    return true;
}

/* ============================================================================
 * Polished Studio-Grade 24x24 Vector Icon Library
 * ============================================================================ */
static void draw_doc_shell(const icon_ctx_t *c, GpBrush *fill_br, GpBrush *fold_br, GpPen *pen) {
    /* Dog-eared document path (x: 4.5..19.5, y: 2.5..21.5, fold=5.0) */
    GpPath *p = NULL;
    if (gp.CreatePath(GP_FILL_WINDING, &p) == GP_OK && p) {
        float r = vs(c, 1.8f);
        float d = r * 2.0f;
        float x0 = vx(c, 4.5f), x1 = vx(c, 19.5f);
        float y0 = vy(c, 2.5f), y1 = vy(c, 21.5f);
        float fx = vx(c, 14.3f), fy = vy(c, 7.7f);

        gp.AddPathArc(p, x0, y0, d, d, 180.0f, 90.0f);
        gp.AddPathLine(p, x0 + r, y0, fx, y0);
        gp.AddPathLine(p, fx, y0, x1, fy);
        gp.AddPathLine(p, x1, fy, x1, y1 - r);
        gp.AddPathArc(p, x1 - d, y1 - d, d, d, 0.0f, 90.0f);
        gp.AddPathLine(p, x1 - r, y1, x0 + r, y1);
        gp.AddPathArc(p, x0, y1 - d, d, d, 90.0f, 90.0f);
        gp.ClosePathFigure(p);

        if (fill_br) gp.FillPath(c->g, fill_br, p);
        if (pen) gp.DrawPath(c->g, pen, p);
        gp.DeletePath(p);
    }

    /* Dog-ear fold corner */
    GpPath *fp = NULL;
    if (gp.CreatePath(GP_FILL_WINDING, &fp) == GP_OK && fp) {
        GpPointF pts[3] = {
            { vx(c, 14.3f), vy(c, 2.5f) },
            { vx(c, 14.3f), vy(c, 7.7f) },
            { vx(c, 19.5f), vy(c, 7.7f) }
        };
        gp.AddPathLine2(fp, pts, 3);
        gp.ClosePathFigure(fp);
        if (fold_br) gp.FillPath(c->g, fold_br, fp);
        gp.DeletePath(fp);
    }
    if (pen) {
        float fold_xy[6] = { 14.3f, 2.8f, 14.3f, 7.7f, 19.2f, 7.7f };
        v_polyline(c, fold_xy, 3, pen);
    }
}

static void render_icon_gdip(GpGraphics *g, float ox, float oy, float sz, int icon_id, COLORREF col) {
    icon_ctx_t ctx = { g, ox, oy, sz / 24.0f };
    const icon_ctx_t *c = &ctx;

    /* Optical stroke weight: crisp & balanced across 14px..32px */
    float sw = vs(c, (sz <= 16.5f) ? 2.05f : 1.85f);
    float sw_thin = vs(c, (sz <= 16.5f) ? 1.65f : 1.50f);
    BYTE tint_a = g_theme.is_dark ? 44 : 34;
    BYTE tint_hi = g_theme.is_dark ? 72 : 54;

    GpPen *pen      = make_round_pen(cref_argb(col, 255), sw);
    GpPen *pen_thin = make_round_pen(cref_argb(col, 235), sw_thin);
    GpSolidFill *br_solid = NULL;
    GpSolidFill *br_tint  = NULL;
    GpSolidFill *br_hi    = NULL;
    gp.CreateSolidFill(cref_argb(col, 255), &br_solid);
    gp.CreateSolidFill(cref_argb(col, tint_a), &br_tint);
    gp.CreateSolidFill(cref_argb(col, tint_hi), &br_hi);

    switch (icon_id) {
        case VICON_ADD: {
            /* Sleek archive box with crisp single-seam lid & centered '+' */
            v_rrect_fill(c, 3.6f, 8.2f, 16.8f, 12.2f, 2.4f, br_tint);
            v_rrect_fill(c, 2.6f, 4.0f, 18.8f, 4.2f, 1.5f, br_hi);
            /* Open-top U-body under the lid so the lid bottom stroke isn't doubled */
            GpPath *bp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &bp) == GP_OK && bp) {
                float x0 = vx(c, 3.8f), x1 = vx(c, 20.2f);
                float yt = vy(c, 8.4f), yb = vy(c, 20.3f);
                float r = vs(c, 2.4f), d = r * 2.0f;
                gp.AddPathLine(bp, x0, yt, x0, yb - r);
                gp.AddPathArc(bp, x0, yb - d, d, d, 180.0f, -90.0f);
                gp.AddPathLine(bp, x0 + r, yb, x1 - r, yb);
                gp.AddPathArc(bp, x1 - d, yb - d, d, d, 90.0f, -90.0f);
                gp.AddPathLine(bp, x1, yb - r, x1, yt);
                gp.DrawPath(c->g, pen, bp);
                gp.DeletePath(bp);
            }
            v_rrect_stroke(c, 2.6f, 4.0f, 18.8f, 4.2f, 1.5f, pen);
            /* Crisp '+' centered inside the package */
            v_line(c, 12.0f, 11.4f, 12.0f, 17.4f, pen);
            v_line(c, 9.0f,  14.4f, 15.0f, 14.4f, pen);
            break;
        }
        case VICON_EXTRACT: {
            /* Seamless flat-top U-tray gradient fill + smooth U-tray stroke + upward arrow */
            GpPath *tp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &tp) == GP_OK && tp) {
                float x0 = vx(c, 3.8f), x1 = vx(c, 20.2f);
                float yt = vy(c, 14.0f), yb = vy(c, 20.2f);
                float r = vs(c, 2.5f), d = r * 2.0f;
                gp.AddPathLine(tp, x0, yt, x0, yb - r);
                gp.AddPathArc(tp, x0, yb - d, d, d, 180.0f, -90.0f);
                gp.AddPathLine(tp, x0 + r, yb, x1 - r, yb);
                gp.AddPathArc(tp, x1 - d, yb - d, d, d, 90.0f, -90.0f);
                gp.AddPathLine(tp, x1, yb - r, x1, yt);

                GpLineGradient *tray_fill = v_vgrad(c, 14.0f, 20.2f, cref_argb(col, 8), cref_argb(col, tint_hi));
                if (tray_fill) {
                    gp.FillPath(c->g, tray_fill, tp);
                    gp.FreeBrush(tray_fill);
                }
                gp.DrawPath(c->g, pen, tp);
                gp.DeletePath(tp);
            }
            /* Upward extraction arrow */
            v_line(c, 12.0f, 15.5f, 12.0f, 4.4f, pen);
            float chev[6] = { 7.4f, 8.9f, 12.0f, 4.3f, 16.6f, 8.9f };
            v_polyline(c, chev, 3, pen);
            break;
        }
        case VICON_TEST: {
            /* Sculpted symmetric cubic-Bezier shield + centered checkmark */
            GpPath *sp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &sp) == GP_OK && sp) {
                gp.AddPathBezier(sp,
                    vx(c, 12.0f), vy(c, 2.6f),
                    vx(c, 15.0f), vy(c, 4.4f),
                    vx(c, 17.6f), vy(c, 5.1f),
                    vx(c, 19.6f), vy(c, 5.5f));
                gp.AddPathBezier(sp,
                    vx(c, 19.6f), vy(c, 5.5f),
                    vx(c, 19.8f), vy(c, 13.4f),
                    vx(c, 16.9f), vy(c, 18.6f),
                    vx(c, 12.0f), vy(c, 21.3f));
                gp.AddPathBezier(sp,
                    vx(c, 12.0f), vy(c, 21.3f),
                    vx(c, 7.1f),  vy(c, 18.6f),
                    vx(c, 4.2f),  vy(c, 13.4f),
                    vx(c, 4.4f),  vy(c, 5.5f));
                gp.AddPathBezier(sp,
                    vx(c, 4.4f),  vy(c, 5.5f),
                    vx(c, 6.4f),  vy(c, 5.1f),
                    vx(c, 9.0f),  vy(c, 4.4f),
                    vx(c, 12.0f), vy(c, 2.6f));
                gp.ClosePathFigure(sp);
                gp.FillPath(c->g, br_tint, sp);
                gp.DrawPath(c->g, pen, sp);
                gp.DeletePath(sp);
            }
            float chk[6] = { 8.6f, 12.2f, 11.0f, 14.7f, 15.8f, 9.6f };
            v_polyline(c, chk, 3, pen);
            break;
        }
        case VICON_VIEW: {
            /* Graceful cubic-Bezier almond eye + iris ring + specular highlight */
            GpPath *ep = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &ep) == GP_OK && ep) {
                gp.AddPathBezier(ep,
                    vx(c, 2.3f),  vy(c, 12.0f),
                    vx(c, 5.6f),  vy(c, 5.6f),
                    vx(c, 18.4f), vy(c, 5.6f),
                    vx(c, 21.7f), vy(c, 12.0f));
                gp.AddPathBezier(ep,
                    vx(c, 21.7f), vy(c, 12.0f),
                    vx(c, 18.4f), vy(c, 18.4f),
                    vx(c, 5.6f),  vy(c, 18.4f),
                    vx(c, 2.3f),  vy(c, 12.0f));
                gp.ClosePathFigure(ep);
                gp.FillPath(c->g, br_tint, ep);
                gp.DrawPath(c->g, pen, ep);
                gp.DeletePath(ep);
            }
            v_circle_fill(c, 12.0f, 12.0f, 3.6f, br_hi);
            v_circle_stroke(c, 12.0f, 12.0f, 3.5f, pen);
            v_circle_fill(c, 12.0f, 12.0f, 1.45f, br_solid);
            break;
        }
        case VICON_CONVERT: {
            /* Clean airy non-colliding dual horizontal exchange arrows */
            /* Top arrow pointing right (y = 7.6) */
            v_line(c, 4.4f, 7.6f, 19.4f, 7.6f, pen);
            float top_c[6] = { 15.6f, 4.1f, 19.5f, 7.6f, 15.6f, 11.1f };
            v_polyline(c, top_c, 3, pen);
            /* Bottom arrow pointing left (y = 16.4) */
            v_line(c, 19.6f, 16.4f, 4.6f, 16.4f, pen);
            float bot_c[6] = { 8.4f, 12.9f, 4.5f, 16.4f, 8.4f, 19.9f };
            v_polyline(c, bot_c, 3, pen);
            break;
        }
        case VICON_INFO: {
            /* Smooth circular badge + crisp centered 'i' */
            v_circle_fill(c, 12.0f, 12.0f, 9.2f, br_tint);
            v_circle_stroke(c, 12.0f, 12.0f, 9.2f, pen);
            v_line(c, 12.0f, 11.3f, 12.0f, 16.5f, pen);
            v_circle_fill(c, 12.0f, 7.8f, 1.25f, br_solid);
            break;
        }
        case VICON_INSPECTOR: {
            /* Modern split-pane inspector window */
            v_rrect_fill(c, 14.6f, 4.2f, 6.2f, 15.6f, 1.8f, br_hi);
            v_rrect_stroke(c, 3.2f, 4.2f, 17.6f, 15.6f, 2.5f, pen);
            v_line(c, 14.5f, 4.4f, 14.5f, 19.6f, pen);
            /* Subtle metadata lines in inspector column */
            v_line(c, 16.7f, 8.6f,  18.8f, 8.6f,  pen_thin);
            v_line(c, 16.7f, 12.0f, 18.8f, 12.0f, pen_thin);
            v_line(c, 16.7f, 15.4f, 18.2f, 15.4f, pen_thin);
            break;
        }
        case VICON_SHELL: {
            /* Windows Explorer right-click menu card */
            v_rrect_fill(c, 4.2f, 3.2f, 15.6f, 17.6f, 2.6f, br_tint);
            /* Highlighted active row inside menu */
            v_rrect_fill(c, 6.2f, 6.2f, 11.6f, 3.6f, 1.2f, br_hi);
            v_rrect_stroke(c, 4.2f, 3.2f, 15.6f, 17.6f, 2.6f, pen);
            v_line(c, 7.6f, 8.0f,  15.6f, 8.0f,  pen_thin);
            v_line(c, 7.6f, 12.4f, 16.2f, 12.4f, pen_thin);
            v_line(c, 7.6f, 16.2f, 13.4f, 16.2f, pen_thin);
            break;
        }
        case VICON_SETTINGS: {
            /* Clean 8-tooth Fluent gear */
            GpPen *tp = make_round_pen(cref_argb(col, 255), vs(c, 2.5f));
            if (tp) {
                for (int k = 0; k < 8; k++) {
                    float ang = (float)k * 0.78539816f;
                    float ca = cosf(ang), sa = sinf(ang);
                    v_line(c, 12.0f + ca * 6.8f, 12.0f + sa * 6.8f,
                              12.0f + ca * 9.3f, 12.0f + sa * 9.3f, tp);
                }
                gp.FreePen(tp);
            }
            v_circle_fill(c, 12.0f, 12.0f, 6.4f, br_tint);
            v_circle_stroke(c, 12.0f, 12.0f, 6.4f, pen);
            v_circle_fill(c, 12.0f, 12.0f, 2.6f, br_hi);
            v_circle_stroke(c, 12.0f, 12.0f, 2.6f, pen);
            break;
        }
        case VICON_THEME: {
            /* System / Auto contrast emblem: smooth circle + right filled semicircle */
            v_circle_fill(c, 12.0f, 12.0f, 8.8f, br_tint);
            GpPath *hp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &hp) == GP_OK && hp) {
                gp.AddPathArc(hp, vx(c, 3.2f), vy(c, 3.2f), vs(c, 17.6f), vs(c, 17.6f), -90.0f, 180.0f);
                gp.ClosePathFigure(hp);
                gp.FillPath(c->g, br_solid, hp);
                gp.DeletePath(hp);
            }
            v_circle_stroke(c, 12.0f, 12.0f, 8.8f, pen);
            break;
        }
        case VICON_THEME_LIGHT: {
            /* Crisp radiant sun (Light mode) */
            v_circle_fill(c, 12.0f, 12.0f, 4.3f, br_hi);
            v_circle_stroke(c, 12.0f, 12.0f, 4.3f, pen);
            for (int k = 0; k < 8; k++) {
                float ang = (float)k * 0.78539816f;
                float ca = cosf(ang), sa = sinf(ang);
                v_line(c, 12.0f + ca * 7.2f, 12.0f + sa * 7.2f,
                          12.0f + ca * 9.6f, 12.0f + sa * 9.6f, pen);
            }
            break;
        }
        case VICON_THEME_DARK: {
            /* Sculpted crescent moon + crisp star accent (Dark mode) */
            GpPath *mp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &mp) == GP_OK && mp) {
                gp.AddPathArc(mp, vx(c, 3.6f), vy(c, 3.6f), vs(c, 16.8f), vs(c, 16.8f), 25.0f, 238.0f);
                gp.AddPathBezier(mp,
                    vx(c, 10.98f), vy(c, 3.66f),
                    vx(c, 9.2f),   vy(c, 10.6f),
                    vx(c, 13.4f),  vy(c, 14.8f),
                    vx(c, 19.61f), vy(c, 15.55f));
                gp.ClosePathFigure(mp);
                gp.FillPath(c->g, br_tint, mp);
                gp.DrawPath(c->g, pen, mp);
                gp.DeletePath(mp);
            }
            /* Tiny crisp sparkle star in top-right */
            v_circle_fill(c, 17.6f, 6.4f, 1.35f, br_solid);
            break;
        }
        case VICON_BACK: {
            v_line(c, 19.0f, 12.0f, 5.4f, 12.0f, pen);
            float chev[6] = { 11.2f, 6.2f, 5.2f, 12.0f, 11.2f, 17.8f };
            v_polyline(c, chev, 3, pen);
            break;
        }
        case VICON_UP: {
            v_line(c, 12.0f, 19.0f, 12.0f, 5.4f, pen);
            float chev[6] = { 6.2f, 11.2f, 12.0f, 5.2f, 17.8f, 11.2f };
            v_polyline(c, chev, 3, pen);
            break;
        }
        case VICON_HOME: {
            /* Clean architectural house with rounded roof & door recess */
            GpPath *hp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &hp) == GP_OK && hp) {
                GpPointF pts[5] = {
                    { vx(c, 5.2f),  vy(c, 10.6f) },
                    { vx(c, 12.0f), vy(c, 4.6f)  },
                    { vx(c, 18.8f), vy(c, 10.6f) },
                    { vx(c, 18.8f), vy(c, 19.8f) },
                    { vx(c, 5.2f),  vy(c, 19.8f) }
                };
                gp.AddPathLine2(hp, pts, 5);
                gp.ClosePathFigure(hp);
                gp.FillPath(c->g, br_tint, hp);
                gp.DeletePath(hp);
            }
            float roof[6] = { 3.2f, 11.2f, 12.0f, 3.8f, 20.8f, 11.2f };
            v_polyline(c, roof, 3, pen);
            float wall[8] = { 5.4f, 10.4f, 5.4f, 19.8f, 18.6f, 19.8f, 18.6f, 10.4f };
            v_polyline(c, wall, 4, pen);
            /* Door */
            v_rrect_fill(c, 9.8f, 13.8f, 4.4f, 6.0f, 1.0f, br_hi);
            float door[8] = { 9.8f, 19.8f, 9.8f, 14.2f, 14.2f, 14.2f, 14.2f, 19.8f };
            v_polyline(c, door, 4, pen_thin);
            break;
        }
        case VICON_REFRESH: {
            /* Classic clockwise circular refresh arc ending cleanly at upper-right arrowhead */
            gp.DrawArc(c->g, pen, vx(c, 4.6f), vy(c, 4.6f), vs(c, 14.8f), vs(c, 14.8f), 32.0f, 286.0f);
            float ah[6] = { 17.8f, 4.0f, 17.8f, 8.0f, 13.8f, 8.0f };
            v_polyline(c, ah, 3, pen);
            break;
        }
        case VICON_FOLDER: {
            /* Authentic Windows 11 Fluent two-tone layered folder! */
            COLORREF c_back = darken_cref(col, 0.22f);
            COLORREF c_top  = lighten_cref(col, 0.18f);
            COLORREF c_bot  = darken_cref(col, 0.08f);
            GpSolidFill *br_back = NULL;
            GpLineGradient *br_front = v_vgrad(c, 8.2f, 20.4f, cref_argb(c_top, 255), cref_argb(c_bot, 255));
            gp.CreateSolidFill(cref_argb(c_back, 255), &br_back);

            /* Back tab silhouette */
            GpPath *bp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &bp) == GP_OK && bp) {
                float r = vs(c, 2.0f), d = r * 2.0f;
                gp.AddPathArc(bp, vx(c, 2.2f), vy(c, 4.2f), d, d, 180.0f, 90.0f);
                gp.AddPathLine(bp, vx(c, 4.2f), vy(c, 4.2f), vx(c, 9.2f), vy(c, 4.2f));
                gp.AddPathLine(bp, vx(c, 9.2f), vy(c, 4.2f), vx(c, 11.4f), vy(c, 6.8f));
                gp.AddPathLine(bp, vx(c, 11.4f), vy(c, 6.8f), vx(c, 19.8f), vy(c, 6.8f));
                gp.AddPathArc(bp, vx(c, 17.8f), vy(c, 6.8f), d, d, 270.0f, 90.0f);
                gp.AddPathLine(bp, vx(c, 21.8f), vy(c, 8.8f), vx(c, 21.8f), vy(c, 18.0f));
                gp.AddPathLine(bp, vx(c, 21.8f), vy(c, 18.0f), vx(c, 2.2f), vy(c, 18.0f));
                gp.ClosePathFigure(bp);
                if (br_back) gp.FillPath(c->g, br_back, bp);
                gp.DeletePath(bp);
            }
            /* Front flap with smooth vertical gradient */
            if (br_front) {
                v_rrect_fill(c, 2.2f, 8.2f, 19.6f, 11.8f, 2.2f, br_front);
                gp.FreeBrush(br_front);
            }
            /* Crisp subtle top specular edge highlight on front flap */
            GpPen *hi_pen = make_round_pen(make_argb(120, 255, 255, 255), vs(c, 1.0f));
            if (hi_pen) {
                v_line(c, 4.2f, 8.9f, 19.8f, 8.9f, hi_pen);
                gp.FreePen(hi_pen);
            }
            if (br_back) gp.FreeBrush(br_back);
            break;
        }
        case VICON_FOLDER_UP: {
            /* Clean folder outline with bold return-up arrow inside */
            GpPath *fp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &fp) == GP_OK && fp) {
                float r = vs(c, 2.0f), d = r * 2.0f;
                gp.AddPathArc(fp, vx(c, 2.6f), vy(c, 4.6f), d, d, 180.0f, 90.0f);
                gp.AddPathLine(fp, vx(c, 4.6f), vy(c, 4.6f), vx(c, 9.4f), vy(c, 4.6f));
                gp.AddPathLine(fp, vx(c, 9.4f), vy(c, 4.6f), vx(c, 11.4f), vy(c, 7.0f));
                gp.AddPathLine(fp, vx(c, 11.4f), vy(c, 7.0f), vx(c, 19.4f), vy(c, 7.0f));
                gp.AddPathArc(fp, vx(c, 17.4f), vy(c, 7.0f), d, d, 270.0f, 90.0f);
                gp.AddPathLine(fp, vx(c, 21.4f), vy(c, 9.0f), vx(c, 21.4f), vy(c, 17.4f));
                gp.AddPathArc(fp, vx(c, 17.4f), vy(c, 15.4f), d, d, 0.0f, 90.0f);
                gp.AddPathLine(fp, vx(c, 19.4f), vy(c, 19.4f), vx(c, 4.6f), vy(c, 19.4f));
                gp.AddPathArc(fp, vx(c, 2.6f), vy(c, 15.4f), d, d, 90.0f, 90.0f);
                gp.ClosePathFigure(fp);
                gp.FillPath(c->g, br_tint, fp);
                gp.DrawPath(c->g, pen_thin, fp);
                gp.DeletePath(fp);
            }
            /* Crisp up-arrow centered in folder */
            v_line(c, 12.0f, 16.4f, 12.0f, 10.6f, pen);
            float ch[6] = { 9.2f, 13.2f, 12.0f, 10.4f, 14.8f, 13.2f };
            v_polyline(c, ch, 3, pen);
            break;
        }
        case VICON_DESKTOP: {
            v_rrect_fill(c, 3.0f, 4.2f, 18.0f, 11.6f, 2.2f, br_tint);
            v_rrect_stroke(c, 3.0f, 4.2f, 18.0f, 11.6f, 2.2f, pen);
            v_line(c, 12.0f, 16.0f, 12.0f, 19.6f, pen);
            v_line(c, 8.2f,  19.8f, 15.8f, 19.8f, pen);
            break;
        }
        case VICON_DOCUMENTS: {
            draw_doc_shell(c, br_tint, br_hi, pen);
            v_line(c, 8.0f, 11.6f, 16.0f, 11.6f, pen_thin);
            v_line(c, 8.0f, 14.8f, 16.0f, 14.8f, pen_thin);
            v_line(c, 8.0f, 18.0f, 13.2f, 18.0f, pen_thin);
            break;
        }
        case VICON_DOWNLOADS: {
            GpPath *tp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &tp) == GP_OK && tp) {
                float x0 = vx(c, 4.0f), x1 = vx(c, 20.0f);
                float yt = vy(c, 14.6f), yb = vy(c, 20.0f);
                float r = vs(c, 2.4f), d = r * 2.0f;
                gp.AddPathLine(tp, x0, yt, x0, yb - r);
                gp.AddPathArc(tp, x0, yb - d, d, d, 180.0f, -90.0f);
                gp.AddPathLine(tp, x0 + r, yb, x1 - r, yb);
                gp.AddPathArc(tp, x1 - d, yb - d, d, d, 90.0f, -90.0f);
                gp.AddPathLine(tp, x1, yb - r, x1, yt);
                gp.DrawPath(c->g, pen, tp);
                gp.DeletePath(tp);
            }
            v_line(c, 12.0f, 4.4f, 12.0f, 15.2f, pen);
            float chev[6] = { 7.6f, 11.0f, 12.0f, 15.4f, 16.4f, 11.0f };
            v_polyline(c, chev, 3, pen);
            break;
        }
        case VICON_WORKSPACE: {
            /* Sleek folder with crisp code chevron '>' inside */
            GpPath *fp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &fp) == GP_OK && fp) {
                float r = vs(c, 2.0f), d = r * 2.0f;
                gp.AddPathArc(fp, vx(c, 2.6f), vy(c, 4.6f), d, d, 180.0f, 90.0f);
                gp.AddPathLine(fp, vx(c, 4.6f), vy(c, 4.6f), vx(c, 9.4f), vy(c, 4.6f));
                gp.AddPathLine(fp, vx(c, 9.4f), vy(c, 4.6f), vx(c, 11.4f), vy(c, 7.0f));
                gp.AddPathLine(fp, vx(c, 11.4f), vy(c, 7.0f), vx(c, 19.4f), vy(c, 7.0f));
                gp.AddPathArc(fp, vx(c, 17.4f), vy(c, 7.0f), d, d, 270.0f, 90.0f);
                gp.AddPathLine(fp, vx(c, 21.4f), vy(c, 9.0f), vx(c, 21.4f), vy(c, 17.4f));
                gp.AddPathArc(fp, vx(c, 17.4f), vy(c, 15.4f), d, d, 0.0f, 90.0f);
                gp.AddPathLine(fp, vx(c, 19.4f), vy(c, 19.4f), vx(c, 4.6f), vy(c, 19.4f));
                gp.AddPathArc(fp, vx(c, 2.6f), vy(c, 15.4f), d, d, 90.0f, 90.0f);
                gp.ClosePathFigure(fp);
                gp.FillPath(c->g, br_tint, fp);
                gp.DrawPath(c->g, pen, fp);
                gp.DeletePath(fp);
            }
            float gt[6] = { 7.8f, 11.2f, 10.6f, 13.6f, 7.8f, 16.0f };
            v_polyline(c, gt, 3, pen_thin);
            v_line(c, 12.4f, 16.0f, 16.2f, 16.0f, pen_thin);
            break;
        }
        case VICON_ARCHIVE: {
            /* Polished format-colored archive package with crisp vertical zipper track! */
            int lum = (int)GetRValue(col) + (int)GetGValue(col) + (int)GetBValue(col);
            bool light_body = (lum > 640);
            COLORREF c_top = light_body ? RGB(255, 255, 255) : lighten_cref(col, 0.16f);
            COLORREF c_bot = light_body ? RGB(226, 232, 240) : darken_cref(col, 0.18f);
            GpLineGradient *bg = v_vgrad(c, 3.0f, 21.0f, cref_argb(c_top, 255), cref_argb(c_bot, 255));
            if (bg) {
                v_rrect_fill(c, 3.4f, 3.0f, 17.2f, 18.0f, 3.2f, bg);
                gp.FreeBrush(bg);
            }
            /* Subtle vertical zipper channel + alternating teeth + clasp */
            GpSolidFill *ch_br = NULL;
            GpSolidFill *fg_br = NULL;
            gp.CreateSolidFill(light_body ? make_argb(48, 30, 41, 59) : make_argb(60, 255, 255, 255), &ch_br);
            gp.CreateSolidFill(light_body ? make_argb(215, 51, 65, 85) : make_argb(242, 255, 255, 255), &fg_br);
            if (ch_br) {
                v_rrect_fill(c, 10.4f, 3.2f, 3.2f, 11.5f, 0.8f, ch_br);
                gp.FreeBrush(ch_br);
            }
            if (fg_br) {
                v_rrect_fill(c, 9.6f,  4.8f, 2.3f, 1.3f, 0.5f, fg_br);
                v_rrect_fill(c, 12.1f, 7.0f, 2.3f, 1.3f, 0.5f, fg_br);
                v_rrect_fill(c, 9.6f,  9.2f, 2.3f, 1.3f, 0.5f, fg_br);
                v_rrect_fill(c, 9.4f, 12.2f, 5.2f, 5.4f, 1.4f, fg_br);
                gp.FreeBrush(fg_br);
            }
            /* Inner cutout on zipper clasp */
            GpSolidFill *cut_br = NULL;
            gp.CreateSolidFill(cref_argb(c_bot, 255), &cut_br);
            if (cut_br) {
                v_rrect_fill(c, 10.8f, 14.0f, 2.4f, 2.2f, 0.7f, cut_br);
                gp.FreeBrush(cut_br);
            }
            /* Crisp top edge highlight */
            if (!light_body) {
                GpPen *hi = make_round_pen(make_argb(95, 255, 255, 255), vs(c, 0.95f));
                if (hi) { v_line(c, 5.6f, 3.8f, 18.4f, 3.8f, hi); gp.FreePen(hi); }
            }
            break;
        }
        case VICON_FILE: {
            draw_doc_shell(c, br_tint, br_hi, pen_thin);
            break;
        }
        case VICON_FILE_TEXT: {
            draw_doc_shell(c, br_tint, br_hi, pen_thin);
            v_line(c, 8.0f, 11.6f, 16.0f, 11.6f, pen_thin);
            v_line(c, 8.0f, 14.8f, 16.0f, 14.8f, pen_thin);
            v_line(c, 8.0f, 18.0f, 13.0f, 18.0f, pen_thin);
            break;
        }
        case VICON_FILE_CODE: {
            draw_doc_shell(c, br_tint, br_hi, pen_thin);
            float lt[6] = { 10.5f, 12.0f, 7.9f, 14.6f, 10.5f, 17.2f };
            float gt[6] = { 13.5f, 12.0f, 16.1f, 14.6f, 13.5f, 17.2f };
            v_polyline(c, lt, 3, pen_thin);
            v_polyline(c, gt, 3, pen_thin);
            break;
        }
        case VICON_FILE_IMAGE: {
            v_rrect_fill(c, 3.4f, 4.4f, 17.2f, 15.2f, 2.6f, br_tint);
            v_rrect_stroke(c, 3.4f, 4.4f, 17.2f, 15.2f, 2.6f, pen_thin);
            v_circle_fill(c, 8.4f, 9.2f, 1.6f, br_solid);
            /* Smooth mountain ridge */
            GpPath *mp = NULL;
            if (gp.CreatePath(GP_FILL_WINDING, &mp) == GP_OK && mp) {
                GpPointF pts[5] = {
                    { vx(c, 4.2f),  vy(c, 18.6f) },
                    { vx(c, 9.4f),  vy(c, 13.0f) },
                    { vx(c, 12.4f), vy(c, 15.8f) },
                    { vx(c, 15.6f), vy(c, 11.4f) },
                    { vx(c, 19.8f), vy(c, 18.6f) }
                };
                gp.AddPathLine2(mp, pts, 5);
                gp.ClosePathFigure(mp);
                gp.FillPath(c->g, br_hi, mp);
                gp.DeletePath(mp);
            }
            float ridge[8] = { 5.4f, 17.8f, 9.4f, 13.2f, 12.4f, 15.8f, 15.6f, 11.6f };
            v_polyline(c, ridge, 4, pen_thin);
            v_line(c, 15.6f, 11.6f, 19.2f, 17.8f, pen_thin);
            break;
        }
        case VICON_FILE_AUDIO: {
            v_rrect_fill(c, 3.4f, 4.4f, 17.2f, 15.2f, 2.6f, br_tint);
            v_rrect_stroke(c, 3.4f, 4.4f, 17.2f, 15.2f, 2.6f, pen_thin);
            /* Symmetrical waveform bars */
            v_line(c, 7.2f,  10.4f, 7.2f,  13.6f, pen);
            v_line(c, 9.6f,  8.4f,  9.6f,  15.6f, pen);
            v_line(c, 12.0f, 6.8f,  12.0f, 17.2f, pen);
            v_line(c, 14.4f, 9.0f,  14.4f, 15.0f, pen);
            v_line(c, 16.8f, 10.6f, 16.8f, 13.4f, pen);
            break;
        }
        case VICON_FILE_BIN: {
            /* Sleek binary/executable app window */
            v_rrect_fill(c, 3.4f, 4.4f, 17.2f, 15.2f, 2.4f, br_tint);
            v_rrect_fill(c, 3.4f, 4.4f, 17.2f, 4.2f, 1.8f, br_hi);
            v_rrect_stroke(c, 3.4f, 4.4f, 17.2f, 15.2f, 2.4f, pen_thin);
            v_line(c, 3.8f, 8.6f, 20.2f, 8.6f, pen_thin);
            float prompt[6] = { 7.6f, 11.8f, 10.4f, 14.0f, 7.6f, 16.2f };
            v_polyline(c, prompt, 3, pen_thin);
            v_line(c, 12.2f, 16.2f, 16.2f, 16.2f, pen_thin);
            break;
        }
        case VICON_DRIVE: {
            /* Sleek modern SSD/HDD drive enclosure with front bezel & LED */
            v_rrect_fill(c, 2.8f, 6.2f, 18.4f, 11.6f, 2.6f, br_tint);
            v_rrect_fill(c, 2.8f, 12.4f, 18.4f, 5.4f, 2.2f, br_hi);
            v_rrect_stroke(c, 2.8f, 6.2f, 18.4f, 11.6f, 2.6f, pen);
            v_line(c, 3.4f, 12.4f, 20.6f, 12.4f, pen_thin);
            v_line(c, 6.2f, 15.1f, 11.4f, 15.1f, pen_thin);
            v_circle_fill(c, 17.2f, 15.1f, 1.35f, br_solid);
            break;
        }
        case VICON_SEARCH: {
            v_circle_fill(c, 10.4f, 10.4f, 6.0f, br_tint);
            v_circle_stroke(c, 10.4f, 10.4f, 6.0f, pen);
            v_line(c, 15.0f, 15.0f, 20.2f, 20.2f, pen);
            break;
        }
        case VICON_CHECK: {
            float chk[6] = { 5.2f, 12.5f, 10.0f, 17.4f, 19.0f, 7.2f };
            GpPen *cp = make_round_pen(cref_argb(col, 255), vs(c, 2.5f));
            if (cp) { v_polyline(c, chk, 3, cp); gp.FreePen(cp); }
            break;
        }
        case VICON_CHECK_CIRCLE: {
            v_circle_fill(c, 12.0f, 12.0f, 9.6f, br_solid);
            GpPen *wp = make_round_pen(make_argb(255, 255, 255, 255), vs(c, 2.3f));
            if (wp) {
                float chk[6] = { 7.6f, 12.3f, 10.6f, 15.4f, 16.8f, 8.8f };
                v_polyline(c, chk, 3, wp);
                gp.FreePen(wp);
            }
            break;
        }
        case VICON_ERROR_CIRCLE: {
            v_circle_fill(c, 12.0f, 12.0f, 9.6f, br_solid);
            GpPen *wp = make_round_pen(make_argb(255, 255, 255, 255), vs(c, 2.3f));
            if (wp) {
                v_line(c, 8.4f, 8.4f, 15.6f, 15.6f, wp);
                v_line(c, 15.6f, 8.4f, 8.4f, 15.6f, wp);
                gp.FreePen(wp);
            }
            break;
        }
        case VICON_CHEVRON_UP: {
            float ch[6] = { 6.5f, 14.8f, 12.0f, 9.2f, 17.5f, 14.8f };
            GpPen *cp = make_round_pen(cref_argb(col, 255), vs(c, 2.3f));
            if (cp) { v_polyline(c, ch, 3, cp); gp.FreePen(cp); }
            break;
        }
        case VICON_CHEVRON_DOWN: {
            float ch[6] = { 6.5f, 9.2f, 12.0f, 14.8f, 17.5f, 9.2f };
            GpPen *cp = make_round_pen(cref_argb(col, 255), vs(c, 2.3f));
            if (cp) { v_polyline(c, ch, 3, cp); gp.FreePen(cp); }
            break;
        }
        case VICON_KRAM_MARK: {
            /* Mini polished KRAM brand emblem */
            GpPointF p1 = { vx(c, 2.0f), vy(c, 2.0f) };
            GpPointF p2 = { vx(c, 22.0f), vy(c, 22.0f) };
            GpLineGradient *bg = NULL;
            if (gp.CreateLineBrush(&p1, &p2, make_argb(255, 79, 70, 229), make_argb(255, 14, 165, 233), GP_WRAP_TILEFLIPXY, &bg) == GP_OK && bg) {
                v_rrect_fill(c, 2.0f, 2.0f, 20.0f, 20.0f, 5.2f, bg);
                gp.FreeBrush(bg);
            }
            GpPen *wp = make_round_pen(make_argb(255, 255, 255, 255), vs(c, 2.4f));
            if (wp) {
                v_line(c, 8.2f, 6.4f, 8.2f, 15.0f, wp);
                v_line(c, 15.8f, 6.6f, 8.8f, 11.4f, wp);
                v_line(c, 11.2f, 10.2f, 16.0f, 15.0f, wp);
                gp.FreePen(wp);
            }
            GpSolidFill *cyan = NULL;
            gp.CreateSolidFill(make_argb(240, 125, 211, 252), &cyan);
            if (cyan) {
                v_rrect_fill(c, 7.2f, 17.5f, 6.8f, 1.9f, 0.95f, cyan);
                gp.FreeBrush(cyan);
            }
            break;
        }
    }

    if (pen)      gp.FreePen(pen);
    if (pen_thin) gp.FreePen(pen_thin);
    if (br_solid) gp.FreeBrush(br_solid);
    if (br_tint)  gp.FreeBrush(br_tint);
    if (br_hi)    gp.FreeBrush(br_hi);
}

/* ============================================================================
 * Premultiplied 32bpp ARGB Bitmap Creation + Fast AlphaBlend Cache
 * ============================================================================ */
static HBITMAP render_icon_to_dib(int icon_id, int sz, int pad, COLORREF col) {
    if (!gp.ready || sz <= 0) return NULL;
    int bw = sz + pad * 2;
    int bh = sz + pad * 2;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = bw;
    bmi.bmiHeader.biHeight      = -bh; /* top-down */
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP hbmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        return NULL;
    }
    memset(bits, 0, (size_t)bw * (size_t)bh * 4);

    GpBitmap *gpbmp = NULL;
    if (gp.CreateBitmapFromScan0(bw, bh, bw * 4, GP_PIXFMT_32BPP_PARGB, (BYTE *)bits, &gpbmp) == GP_OK && gpbmp) {
        GpGraphics *g = NULL;
        if (gp.GetImageGraphicsContext(gpbmp, &g) == GP_OK && g) {
            gp.SetSmoothingMode(g, GP_SMOOTH_ANTIALIAS);
            gp.SetPixelOffsetMode(g, GP_PIXELOFFSET_HQ);
            render_icon_gdip(g, (float)pad, (float)pad, (float)sz, icon_id, col);
            gp.DeleteGraphics(g);
        }
        gp.DisposeImage(gpbmp);
    }
    return hbmp;
}

HBITMAP gui_icon_create_menu_bitmap(int icon_id, int sz, COLORREF col) {
    if (sz < 12) sz = 16;
    return render_icon_to_dib(icon_id, sz, 0, col);
}

void gui_draw_vector_icon(HDC hdc, int cx, int cy, int sz, int icon_id, COLORREF col) {
    if (!hdc || sz <= 0) return;

    if (!gp.ready) {
        /* Safe fallback if gdiplus.dll somehow failed to load */
        HBRUSH br = CreateSolidBrush(col);
        RECT rc = { cx - sz / 3, cy - sz / 3, cx + sz / 3, cy + sz / 3 };
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        return;
    }

    /* Look up in premultiplied ARGB bitmap cache */
    icon_cache_entry_t *hit = NULL;
    for (int i = 0; i < s_cache_count; i++) {
        if (s_cache[i].icon_id == icon_id && s_cache[i].sz == sz &&
            s_cache[i].col == col && s_cache[i].is_dark == g_theme.is_dark) {
            hit = &s_cache[i];
            break;
        }
    }

    if (!hit) {
        if (s_cache_count >= ICON_CACHE_CAP) {
            gui_icons_clear_cache();
        }
        int pad = 2;
        HBITMAP hbmp = render_icon_to_dib(icon_id, sz, pad, col);
        if (!hbmp) return;
        hit = &s_cache[s_cache_count++];
        hit->icon_id = icon_id;
        hit->sz      = sz;
        hit->col     = col;
        hit->is_dark = g_theme.is_dark;
        hit->hbmp    = hbmp;
        hit->bw      = sz + pad * 2;
        hit->bh      = sz + pad * 2;
    }

    HDC mem = CreateCompatibleDC(hdc);
    if (!mem) return;
    HGDIOBJ old = SelectObject(mem, hit->hbmp);
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    int dx = cx - hit->bw / 2;
    int dy = cy - hit->bh / 2;
    AlphaBlend(hdc, dx, dy, hit->bw, hit->bh, mem, 0, 0, hit->bw, hit->bh, bf);
    SelectObject(mem, old);
    DeleteDC(mem);
}

void gui_draw_spinner(HDC hdc, int cx, int cy, int sz, float angle_deg, COLORREF col) {
    if (!gp.ready || !hdc || sz <= 0) return;
    GpGraphics *g = NULL;
    if (gp.CreateFromHDC(hdc, &g) != GP_OK || !g) return;
    gp.SetSmoothingMode(g, GP_SMOOTH_ANTIALIAS);
    gp.SetPixelOffsetMode(g, GP_PIXELOFFSET_HQ);

    float r = (float)sz * 0.42f;
    float w = (float)sz * 0.12f;
    if (w < 2.0f) w = 2.0f;

    GpPen *track = make_round_pen(cref_argb(col, g_theme.is_dark ? 55 : 42), w);
    GpPen *arc   = make_round_pen(cref_argb(col, 255), w);
    if (track) {
        gp.DrawEllipse(g, track, (float)cx - r, (float)cy - r, r * 2.0f, r * 2.0f);
        gp.FreePen(track);
    }
    if (arc) {
        gp.DrawArc(g, arc, (float)cx - r, (float)cy - r, r * 2.0f, r * 2.0f, angle_deg, 110.0f);
        gp.FreePen(arc);
    }
    gp.DeleteGraphics(g);
}

/* ============================================================================
 * Smart File-Type & Archive Format Icon/Color Classifier
 * ============================================================================ */
COLORREF gui_color_for_archive(const char *name) {
    const char *e = kram_get_ext(name);
    if (_stricmp(e, "kram") == 0 || _stricmp(e, "krm") == 0) return g_theme.badge_krm;
    if (_stricmp(e, "zip") == 0) return g_theme.badge_zip;
    if (_stricmp(e, "rar") == 0) return g_theme.badge_rar;
    if (_stricmp(e, "arj") == 0) return g_theme.badge_arj;
    return g_theme.badge_krm;
}

static bool ext_in_list(const char *ext, const char *const *list) {
    for (int i = 0; list[i]; i++) {
        if (_stricmp(ext, list[i]) == 0) return true;
    }
    return false;
}

int gui_icon_for_filename(const char *name, COLORREF *out_col) {
    const char *ext = kram_get_ext(name);
    static const char *const code_exts[] = {
        "c", "h", "cpp", "cc", "cxx", "hpp", "hh", "py", "rs", "go", "java",
        "js", "mjs", "cjs", "ts", "tsx", "jsx", "cs", "swift", "kt", "rb", "php",
        "html", "htm", "css", "scss", "xml", "svg", "json", "ndjson", "yaml", "yml",
        "toml", "sql", "sh", "bash", "bat", "cmd", "ps1", "rc", "def", "manifest", "cmake", NULL
    };
    static const char *const img_exts[] = {
        "png", "jpg", "jpeg", "bmp", "gif", "ico", "webp", "tif", "tiff", "tga", "psd", "avif", NULL
    };
    static const char *const audio_exts[] = {
        "wav", "mp3", "flac", "ogg", "opus", "aac", "m4a", "wma",
        "mp4", "mkv", "avi", "mov", "webm", "wmv", NULL
    };
    static const char *const text_exts[] = {
        "txt", "md", "markdown", "log", "csv", "tsv", "pdf", "doc", "docx",
        "xls", "xlsx", "ppt", "pptx", "rtf", "ini", "cfg", "conf", "env", "gitignore", NULL
    };
    static const char *const bin_exts[] = {
        "exe", "dll", "lib", "obj", "res", "sys", "so", "dylib", "o", "a",
        "bin", "dat", "pdb", "exp", "ilk", "safetensors", "gguf", "onnx", "msi", "msix", NULL
    };

    if (ext && ext[0]) {
        if (ext_in_list(ext, code_exts)) {
            if (out_col) *out_col = g_theme.info;
            return VICON_FILE_CODE;
        }
        if (ext_in_list(ext, img_exts)) {
            if (out_col) *out_col = g_theme.success;
            return VICON_FILE_IMAGE;
        }
        if (ext_in_list(ext, audio_exts)) {
            if (out_col) *out_col = g_theme.badge_rar;
            return VICON_FILE_AUDIO;
        }
        if (ext_in_list(ext, text_exts)) {
            if (out_col) *out_col = g_theme.is_dark ? RGB(148, 178, 224) : RGB(59, 108, 184);
            return VICON_FILE_TEXT;
        }
        if (ext_in_list(ext, bin_exts)) {
            if (out_col) *out_col = g_theme.badge_arj;
            return VICON_FILE_BIN;
        }
    }
    if (out_col) *out_col = g_theme.text_secondary;
    return VICON_FILE;
}
