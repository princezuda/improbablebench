/* Icons. The shell's own icons are painted here from geometry (rectangles,
 * ellipses, polygons, strokes and the ∞ curve, anti-aliased by 4x4
 * supersampling) at 32 and 16 pixels. Program icons are read straight out
 * of the EXE file: our own PE resource walker finds RT_GROUP_ICON, picks the
 * best RT_ICON and hands the bytes to CreateIconFromResourceEx. The file is
 * read, never loaded, so a program that cannot run here still shows its
 * icon and nothing is mapped into the shell. */
#include "shell.h"

static double fsq(double x)
{
    double r;
    __asm__("fsqrt" : "=t"(r) : "0"(x));
    return r;
}

/* ------------------------------------------------------------------ the painter */
static u32 *P;
static int S;
static double K;

enum { SH_RECT, SH_ELL, SH_LINE, SH_POLY, SH_RING, SH_INF, SH_RRECT };
typedef struct {
    int t;
    double a, b, c, d, e;
    const double *pts;
    int n;
} SHAPE;

static int inside(const SHAPE *s, double x, double y)
{
    switch (s->t) {
    case SH_RECT:
        return x >= s->a && x < s->c && y >= s->b && y < s->d;
    case SH_RRECT: {
        if (!(x >= s->a && x < s->c && y >= s->b && y < s->d))
            return 0;
        double r = s->e, cx = x, cy = y;
        if (x < s->a + r)
            cx = s->a + r;
        else if (x > s->c - r)
            cx = s->c - r;
        if (y < s->b + r)
            cy = s->b + r;
        else if (y > s->d - r)
            cy = s->d - r;
        return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
    }
    case SH_ELL: {
        double u = (x - s->a) / s->c, v = (y - s->b) / s->d;
        return u * u + v * v <= 1.0;
    }
    case SH_RING: {
        double dx = x - s->a, dy = y - s->b, r2 = dx * dx + dy * dy;
        double ro = s->c + s->d / 2, ri = s->c - s->d / 2;
        return r2 <= ro * ro && r2 >= ri * ri;
    }
    case SH_LINE: {
        double vx = s->c - s->a, vy = s->d - s->b, wx = x - s->a, wy = y - s->b;
        double l2 = vx * vx + vy * vy, t = l2 > 0 ? (wx * vx + wy * vy) / l2 : 0;
        if (t < 0)
            t = 0;
        if (t > 1)
            t = 1;
        double px = s->a + t * vx - x, py = s->b + t * vy - y;
        return px * px + py * py <= (s->e / 2) * (s->e / 2);
    }
    case SH_POLY: {
        int c = 0;
        for (int i = 0, j = s->n - 1; i < s->n; j = i++) {
            double xi = s->pts[i * 2], yi = s->pts[i * 2 + 1], xj = s->pts[j * 2], yj = s->pts[j * 2 + 1];
            if (((yi > y) != (yj > y)) && (x < (xj - xi) * (y - yi) / (yj - yi) + xi))
                c = !c;
        }
        return c;
    }
    case SH_INF: {
        /* centre a,b; half width c; lobe half height d; stroke e */
        double u = (x - s->a) / s->c, v = (y - s->b) / (s->d / 0.3536);
        double q = u * u + v * v, f = q * q - (u * u - v * v);
        double fu = (4 * u * q - 2 * u) / s->c, fv = (4 * v * q + 2 * v) / (s->d / 0.3536);
        double g = fu * fu + fv * fv;
        double dist = g < 1e-12 ? 0 : (f < 0 ? -f : f) / fsq(g);
        return dist <= s->e / 2;
    }
    }
    return 0;
}

static void bbox(const SHAPE *s, double *x0, double *y0, double *x1, double *y1)
{
    switch (s->t) {
    case SH_RECT:
    case SH_RRECT:
        *x0 = s->a; *y0 = s->b; *x1 = s->c; *y1 = s->d;
        return;
    case SH_ELL:
        *x0 = s->a - s->c; *x1 = s->a + s->c; *y0 = s->b - s->d; *y1 = s->b + s->d;
        return;
    case SH_RING:
        *x0 = s->a - s->c - s->d; *x1 = s->a + s->c + s->d; *y0 = s->b - s->c - s->d; *y1 = s->b + s->c + s->d;
        return;
    case SH_LINE:
        *x0 = (s->a < s->c ? s->a : s->c) - s->e; *x1 = (s->a > s->c ? s->a : s->c) + s->e;
        *y0 = (s->b < s->d ? s->b : s->d) - s->e; *y1 = (s->b > s->d ? s->b : s->d) + s->e;
        return;
    case SH_POLY:
        *x0 = *y0 = 1e9; *x1 = *y1 = -1e9;
        for (int i = 0; i < s->n; i++) {
            double x = s->pts[i * 2], y = s->pts[i * 2 + 1];
            if (x < *x0) *x0 = x;
            if (x > *x1) *x1 = x;
            if (y < *y0) *y0 = y;
            if (y > *y1) *y1 = y;
        }
        return;
    case SH_INF:
        *x0 = s->a - s->c - s->e; *x1 = s->a + s->c + s->e; *y0 = s->b - s->d - s->e; *y1 = s->b + s->d + s->e;
        return;
    }
}

static void over(u32 *d, u32 col, int cov16)
{
    u32 sa = ((col >> 24) * cov16) / 16;
    if (!sa)
        return;
    u32 da = *d >> 24;
    u32 oa = sa + da * (255 - sa) / 255;
    if (!oa) {
        *d = 0;
        return;
    }
    u32 r = (((col >> 16) & 255) * sa + ((*d >> 16) & 255) * da * (255 - sa) / 255) / oa;
    u32 g = (((col >> 8) & 255) * sa + ((*d >> 8) & 255) * da * (255 - sa) / 255) / oa;
    u32 b = ((col & 255) * sa + (*d & 255) * da * (255 - sa) / 255) / oa;
    *d = (oa << 24) | (r << 16) | (g << 8) | b;
}

static void paint(const SHAPE *s, u32 col, int erase)
{
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bbox(s, &x0, &y0, &x1, &y1);
    int i0 = (int)(x0 * K) - 1, i1 = (int)(x1 * K) + 1, j0 = (int)(y0 * K) - 1, j1 = (int)(y1 * K) + 1;
    if (i0 < 0) i0 = 0;
    if (j0 < 0) j0 = 0;
    if (i1 >= S) i1 = S - 1;
    if (j1 >= S) j1 = S - 1;
    for (int j = j0; j <= j1; j++)
        for (int i = i0; i <= i1; i++) {
            int cov = 0;
            for (int sj = 0; sj < 4; sj++)
                for (int si = 0; si < 4; si++)
                    cov += inside(s, (i + (si + 0.5) / 4) / K, (j + (sj + 0.5) / 4) / K);
            if (!cov)
                continue;
            u32 *d = &P[j * S + i];
            if (erase) {
                u32 a = (*d >> 24) * (16 - cov) / 16;
                *d = (a << 24) | (*d & 0xFFFFFF);
            } else
                over(d, col, cov);
        }
}

#define BLACK 0xFF000000u
#define WHITE 0xFFFFFFFFu
#define LGRAY 0xFFC0C0C0u
#define MGRAY 0xFFA0A0A0u
#define DGRAY 0xFF808080u
#define NAVY 0xFF000080u
#define TEAL 0xFF008080u
#define YELLOW 0xFFFFE040u
#define MANILA 0xFFF6D873u
#define MANILA_D 0xFFD2A93Cu

static void R(double x0, double y0, double x1, double y1, u32 c)
{
    SHAPE s = { SH_RECT, x0, y0, x1, y1 };
    paint(&s, c, 0);
}
static void RR(double x0, double y0, double x1, double y1, double r, u32 c)
{
    SHAPE s = { SH_RRECT, x0, y0, x1, y1, r };
    paint(&s, c, 0);
}
static void RO(double x0, double y0, double x1, double y1, u32 c)
{
    R(x0, y0, x1, y1, BLACK);
    R(x0 + 1, y0 + 1, x1 - 1, y1 - 1, c);
}
static void E(double cx, double cy, double rx, double ry, u32 c)
{
    SHAPE s = { SH_ELL, cx, cy, rx, ry };
    paint(&s, c, 0);
}
static void EO(double cx, double cy, double rx, double ry, u32 c)
{
    E(cx, cy, rx + 1, ry + 1, BLACK);
    E(cx, cy, rx, ry, c);
}
static void L(double x0, double y0, double x1, double y1, double w, u32 c)
{
    SHAPE s = { SH_LINE, x0, y0, x1, y1, w };
    paint(&s, c, 0);
}
static void RING(double cx, double cy, double r, double th, u32 c)
{
    SHAPE s = { SH_RING, cx, cy, r, th };
    paint(&s, c, 0);
}
static void POLY(const double *pts, int n, u32 c)
{
    SHAPE s = { SH_POLY, 0, 0, 0, 0, 0, pts, n };
    paint(&s, c, 0);
}
static void INF(double cx, double cy, double hw, double hh, double th, u32 c)
{
    SHAPE s = { SH_INF, cx, cy, hw, hh, th };
    paint(&s, c, 0);
}
static void CLR(double x0, double y0, double x1, double y1)
{
    SHAPE s = { SH_RECT, x0, y0, x1, y1 };
    paint(&s, 0, 1);
}

/* ------------------------------------------------------------------ the pictures (32-unit space) */
static void pic_window(double x0, double y0, double x1, double y1, u32 title, u32 body)
{
    RO(x0, y0, x1, y1, LGRAY);
    R(x0 + 2, y0 + 2, x1 - 2, y0 + 6, title);
    R(x0 + 2, y0 + 7, x1 - 2, y1 - 2, body);
    R(x0 + 2, y0 + 7, x1 - 2, y0 + 8, DGRAY);
}

static void pic_page(double x0, double y0, double x1, double y1)
{
    double f = 5;
    double p[] = { x0, y0, x1 - f, y0, x1, y0 + f, x1, y1, x0, y1 };
    double o[] = { x0 - 1, y0 - 1, x1 - f + 0.5, y0 - 1, x1 + 1, y0 + f - 0.5, x1 + 1, y1 + 1, x0 - 1, y1 + 1 };
    POLY(o, 5, BLACK);
    POLY(p, 5, WHITE);
    double t[] = { x1 - f, y0, x1 - f, y0 + f, x1, y0 + f };
    POLY(t, 3, LGRAY);
    L(x1 - f, y0, x1 - f, y0 + f, 1, BLACK);
    L(x1 - f, y0 + f, x1, y0 + f, 1, BLACK);
}

static void pic_folder(double dx, double dy, double sc)
{
#define FX(x) (dx + (x) * sc)
#define FY(y) (dy + (y) * sc)
    R(FX(2), FY(6), FX(12), FY(10), BLACK);
    R(FX(3), FY(7), FX(11), FY(10), MANILA_D);
    RO(FX(2), FY(9), FX(29), FY(27), MANILA_D);
    double fr[] = { FX(2), FY(13), FX(26), FY(13), FX(29), FY(27), FX(2), FY(27) };
    double fo[] = { FX(1), FY(12), FX(26.6), FY(12), FX(30), FY(28), FX(1), FY(28) };
    POLY(fo, 4, BLACK);
    POLY(fr, 4, MANILA);
    L(FX(3), FY(14), FX(25.5), FY(14), 1, 0xFFFFF4C0u);
#undef FX
#undef FY
}

static void pic_monitor(double x0, double y0, double x1, double y1, u32 screen)
{
    RO(x0, y0, x1, y1, LGRAY);
    R(x0 + 3, y0 + 3, x1 - 3, y1 - 3, BLACK);
    R(x0 + 4, y0 + 4, x1 - 3, y1 - 3, screen);
}

static void pic_magnifier(double cx, double cy, double r)
{
    L(cx + r * 0.6, cy + r * 0.6, cx + r * 1.9, cy + r * 1.9, r * 0.75, BLACK);
    E(cx, cy, r, r, 0x90B0E0FFu);
    RING(cx, cy, r, r * 0.45, 0xFF303030u);
}

static void pic_cog(double cx, double cy, double r, u32 c)
{
    for (int i = 0; i < 4; i++) {
        static const double dx[4] = { 1, 0, 0.7071, 0.7071 }, dy[4] = { 0, 1, 0.7071, -0.7071 };
        L(cx - dx[i] * r * 1.3, cy - dy[i] * r * 1.3, cx + dx[i] * r * 1.3, cy + dy[i] * r * 1.3, r * 0.6, c);
    }
    E(cx, cy, r, r, c);
    E(cx, cy, r * 0.4, r * 0.4, WHITE);
}

static void draw_picture(int id)
{
    switch (id) {
    case IC_COMPUTER:
        pic_monitor(4, 3, 28, 22, TEAL);
        INF(16, 12.5, 5.5, 2.4, 1.4, WHITE);
        R(12, 22, 20, 25, DGRAY);
        RO(7, 24, 25, 29, LGRAY);
        L(17, 27, 23, 27, 1, 0xFF20A020u);
        break;
    case IC_PROMPT:
        RO(2, 4, 30, 28, LGRAY);
        R(3, 5, 29, 9, NAVY);
        INF(8, 7, 3, 1.2, 1, WHITE);
        R(3, 9, 29, 27, BLACK);
        L(6, 13, 10, 17, 1.8, WHITE);
        L(10, 17, 6, 21, 1.8, WHITE);
        R(12, 20, 18, 22, 0xFFE0E0E0u);
        break;
    case IC_JOTTER:
        RO(6, 3, 26, 30, WHITE);
        for (int y = 10; y <= 26; y += 4)
            L(9, y, 23, y, 1, 0xFF7C9CE8u);
        L(10, 4, 10, 29, 1, 0xFFE08080u);
        for (int x = 9; x <= 23; x += 4)
            RING(x, 4, 1.6, 1, 0xFF404040u);
        L(26, 12, 17, 27, 4.4, BLACK);
        L(26, 12, 17, 27, 2.6, YELLOW);
        L(18.2, 25, 16.3, 28.4, 1.6, 0xFF404040u);
        break;
    case IC_DOODLE:
        EO(15, 18, 13, 10, 0xFFE8C88Cu);
        E(9, 23, 2.6, 2.2, 0);
        CLR(6, 20, 12, 26);
        RING(9, 23, 2.8, 1, BLACK);
        E(8, 15, 2.4, 2.2, 0xFFE02020u);
        E(14, 12, 2.4, 2.2, 0xFF2040E0u);
        E(20, 13, 2.4, 2.2, 0xFF20A020u);
        E(22, 19, 2.4, 2.2, 0xFFF0C000u);
        L(29, 2, 17, 22, 2.8, 0xFF8B4513u);
        L(18.5, 19.5, 15.5, 24, 3, BLACK);
        break;
    case IC_BASIC:
        RO(2, 4, 30, 28, LGRAY);
        R(3, 5, 29, 9, NAVY);
        R(3, 9, 29, 27, 0xFF0000A8u);
        R(5, 12, 17, 14, 0xFFFFFF55u);
        R(5, 16, 25, 18, WHITE);
        R(5, 20, 13, 22, WHITE);
        R(15, 20, 21, 22, 0xFF55FFFFu);
        break;
    case IC_FILES:
        pic_folder(0, 0, 1);
        pic_magnifier(20, 18, 5);
        break;
    case IC_FOLDER:
        pic_folder(0, 0, 1);
        break;
    case IC_WINAPPS:
        pic_folder(0, 0, 1);
        pic_window(12, 13, 27, 25, NAVY, WHITE);
        INF(19.5, 20.5, 3.5, 1.5, 1.2, TEAL);
        break;
    case IC_BIN:
    case IC_BINFULL: {
        double body[] = { 8, 10, 24, 10, 22, 30, 10, 30 };
        double bo[] = { 7, 9, 25, 9, 23, 31, 9, 31 };
        POLY(bo, 4, BLACK);
        POLY(body, 4, 0xFFD8D8D8u);
        for (int x = 12; x <= 20; x += 4)
            L(x, 13, x - (x - 16) * 0.12, 27, 1.2, DGRAY);
        if (id == IC_BINFULL) {
            EO(13, 7, 5, 3.5, WHITE);
            EO(20, 6, 4, 3, 0xFFF0F0C0u);
        }
        RO(6, 8, 26, 11, LGRAY);
        R(13, 6, 19, 8, BLACK);
        break;
    }
    case IC_DOC:
        pic_page(7, 3, 25, 29);
        break;
    case IC_TEXT:
        pic_page(7, 3, 25, 29);
        for (int y = 11; y <= 25; y += 3)
            L(10, y, y == 25 ? 17 : 22, y, 1, DGRAY);
        break;
    case IC_BAS:
        pic_page(7, 3, 25, 29);
        R(8, 12, 24, 20, 0xFF0000A8u);
        R(10, 14, 18, 15.5, 0xFFFFFF55u);
        R(10, 17, 21, 18.5, WHITE);
        break;
    case IC_BATCH:
        pic_page(7, 3, 25, 29);
        pic_cog(14, 16, 3.2, DGRAY);
        pic_cog(20, 23, 2.4, 0xFF505050u);
        break;
    case IC_IMAGE:
        pic_page(7, 3, 25, 29);
        R(9, 11, 23, 25, 0xFF80C8F8u);
        E(19, 15, 2, 2, 0xFFFFD020u);
        {
            double h[] = { 9, 25, 14, 17, 18, 21, 20, 19, 23, 23, 23, 25 };
            POLY(h, 6, 0xFF30A040u);
        }
        break;
    case IC_WEB:
        pic_page(7, 3, 25, 29);
        EO(16, 18, 6.5, 6.5, 0xFF3070E0u);
        E(14, 16, 3, 2, 0xFF30B040u);
        E(18.5, 21, 2, 2.2, 0xFF30B040u);
        break;
    case IC_DOS:
        RO(2, 5, 30, 27, DGRAY);
        R(4, 7, 28, 25, BLACK);
        L(7, 11, 11, 14.5, 1.8, WHITE);
        L(11, 14.5, 7, 18, 1.8, WHITE);
        R(13, 18, 19, 20, 0xFF40FF40u);
        R(7, 21, 25, 22, 0xFF606060u);
        break;
    case IC_APP:
        pic_window(3, 5, 29, 27, NAVY, WHITE);
        R(24, 6.5, 27, 8.5, LGRAY);
        break;
    case IC_RUN: {
        pic_window(9, 3, 30, 22, NAVY, WHITE);
        L(3, 29, 13, 19, 3.2, 0xFF108010u);
        double ah[] = { 9, 15, 17, 15, 17, 23 };
        POLY(ah, 3, 0xFF108010u);
        break;
    }
    case IC_SHUTDOWN:
        pic_monitor(4, 3, 28, 22, 0xFF003060u);
        R(12, 22, 20, 25, DGRAY);
        RO(7, 24, 25, 29, LGRAY);
        RING(16, 12.5, 4.5, 1.8, 0xFFFF6040u);
        CLR(14.4, 6, 17.6, 11);
        L(16, 7.5, 16, 12.5, 1.8, 0xFFFF6040u);
        break;
    case IC_SETTINGS:
    case IC_CONTROL:
        if (id == IC_CONTROL)
            pic_folder(0, 0, 1);
        RO(id == IC_CONTROL ? 10 : 4, id == IC_CONTROL ? 12 : 5, 28, 28, LGRAY);
        for (int i = 0; i < 3; i++) {
            double x = (id == IC_CONTROL ? 14 : 9) + i * (id == IC_CONTROL ? 5 : 7);
            L(x, id == IC_CONTROL ? 15 : 9, x, 25, 1.4, BLACK);
            static const u32 kc[3] = { 0xFFE03030u, 0xFF3060E0u, 0xFF30A030u };
            double ky = (id == IC_CONTROL ? 15 : 10) + ((i * 7 + 3) % 10);
            RO(x - 2.2, ky, x + 2.2, ky + 3, kc[i]);
        }
        break;
    case IC_FIND:
        pic_page(5, 3, 21, 26);
        for (int y = 10; y <= 20; y += 3)
            L(8, y, 17, y, 1, DGRAY);
        pic_magnifier(18, 17, 6);
        break;
    case IC_HELP:
        RO(6, 3, 26, 29, 0xFF2050B0u);
        R(22, 5, 25, 28, WHITE);
        R(7, 4, 9, 28, 0xFF14307Au);
        RING(16, 12, 4, 2.2, WHITE);
        CLR(11, 12, 16, 17);
        L(16, 16, 16, 19.5, 2.2, WHITE);
        E(16, 23.5, 1.5, 1.5, WHITE);
        break;
    case IC_DOCUMENTS:
        pic_folder(0, 0, 1);
        pic_page(11, 7, 24, 24);
        for (int y = 14; y <= 21; y += 3)
            L(13, y, 20, y, 1, DGRAY);
        break;
    case IC_PROGRAMS:
        pic_folder(0, 0, 1);
        pic_window(10, 12, 26, 25, TEAL, WHITE);
        break;
    case IC_GAMES:
        pic_folder(0, 0, 1);
        EO(19, 24, 7, 2.5, 0xFF303030u);
        L(19, 23, 16, 14, 2, 0xFF303030u);
        EO(16, 13.5, 2.6, 2.6, 0xFFE02020u);
        break;
    case IC_TOOLS:
        pic_folder(0, 0, 1);
        L(11, 26, 22, 15, 2.4, 0xFF8B5A2Bu);
        RO(18, 11, 27, 16, DGRAY);
        break;
    case IC_SKINS:
        RO(3, 3, 17, 22, TEAL);
        RO(9, 7, 23, 26, 0xFF202050u);
        RO(15, 11, 29, 30, 0xFFF08030u);
        INF(22, 20.5, 4, 1.6, 1.3, WHITE);
        break;
    case IC_DEVMGR:
        pic_monitor(3, 3, 24, 20, TEAL);
        R(10, 20, 17, 23, DGRAY);
        RO(12, 16, 30, 30, 0xFF208040u);
        RO(17, 19, 25, 27, 0xFF202020u);
        for (int i = 0; i < 3; i++) {
            L(18 + i * 3, 17, 18 + i * 3, 19, 1, 0xFFE0C040u);
            L(18 + i * 3, 27, 18 + i * 3, 29, 1, 0xFFE0C040u);
        }
        break;
    case IC_REGEDIT:
        for (int i = 0; i < 3; i++) {
            static const double cx[3] = { 9, 20, 14.5 }, cy[3] = { 9, 9, 20 };
            double x = cx[i], y = cy[i];
            RO(x - 6, y - 5, x + 5, y + 6, 0xFF3070D0u);
            R(x - 5, y - 4, x + 4, y - 2, 0xFF80B0F0u);
            R(x + 1, y - 2, x + 4, y + 5, 0xFF2050A0u);
        }
        break;
    case IC_LOGVIEW:
        pic_page(6, 3, 26, 29);
        for (int i = 0; i < 5; i++) {
            static const u32 lc[5] = { 0xFF30A030u, 0xFF30A030u, 0xFFE0A020u, 0xFF30A030u, 0xFFE03030u };
            E(10, 11 + i * 3.5, 1.2, 1.2, lc[i]);
            L(13, 11 + i * 3.5, 22, 11 + i * 3.5, 1, DGRAY);
        }
        break;
    case IC_CALC:
        RO(7, 2, 25, 30, LGRAY);
        RO(9, 4, 23, 10, 0xFFB0D8A0u);
        for (int j = 0; j < 4; j++)
            for (int i = 0; i < 3; i++)
                RO(9.5 + i * 4.8, 12 + j * 4.4, 13 + i * 4.8, 15 + j * 4.4, i == 2 && j == 3 ? 0xFFE08040u : WHITE);
        break;
    case IC_VOLUME: {
        double sp[] = { 5, 12, 11, 12, 18, 6, 18, 26, 11, 20, 5, 20 };
        double so[] = { 4, 11, 10.6, 11, 19, 4, 19, 28, 10.6, 21, 4, 21 };
        RING(18, 16, 6, 1.8, BLACK);
        RING(18, 16, 10.5, 1.8, BLACK);
        CLR(0, 0, 21, 32);
        CLR(21, 0, 32, 7);
        CLR(21, 25, 32, 32);
        POLY(so, 6, BLACK);
        POLY(sp, 6, LGRAY);
        break;
    }
    case IC_NETWORK:
        pic_monitor(2, 3, 18, 16, TEAL);
        pic_monitor(14, 13, 30, 26, TEAL);
        L(10, 16, 10, 29, 1.6, BLACK);
        L(10, 29, 22, 29, 1.6, BLACK);
        L(22, 26, 22, 29, 1.6, BLACK);
        break;
    case IC_DRIVE:
        RO(3, 11, 29, 23, LGRAY);
        L(5, 19, 20, 19, 1, DGRAY);
        R(23, 18, 26, 20, 0xFF30D030u);
        break;
    case IC_CDROM:
        EO(16, 16, 12, 12, 0xFFE8E8F0u);
        RING(16, 16, 8, 3, 0xFFB8C8F0u);
        E(16, 16, 3, 3, BLACK);
        E(16, 16, 2, 2, 0);
        CLR(14.5, 14.5, 17.5, 17.5);
        break;
    case IC_SHORTCUT: {
        RO(0, 20, 12, 32, WHITE);
        L(4, 29, 8.5, 24.5, 1.8, BLACK);
        double ah[] = { 5.5, 23, 10, 23, 10, 27.5 };
        POLY(ah, 3, BLACK);
        break;
    }
    case IC_INFINITY:
        INF(16, 16, 13, 5.5, 4.2, 0xFF004040u);
        INF(16, 16, 13, 5.5, 3, 0xFF20C0C0u);
        break;
    case IC_WARNING: {
        double t[] = { 16, 2, 30, 28, 2, 28 };
        double to[] = { 16, 0, 31.8, 29, 0.2, 29 };
        POLY(to, 3, BLACK);
        POLY(t, 3, 0xFFFFE000u);
        L(16, 10, 16, 20, 3, BLACK);
        E(16, 24, 1.7, 1.7, BLACK);
        break;
    }
    case IC_ERROR:
        EO(16, 16, 13, 13, 0xFFE02020u);
        L(11, 11, 21, 21, 3, WHITE);
        L(21, 11, 11, 21, 3, WHITE);
        break;
    case IC_INFO:
        EO(16, 16, 13, 13, WHITE);
        E(16, 9.5, 2, 2, 0xFF2040C0u);
        R(14, 13, 18, 24, 0xFF2040C0u);
        break;
    case IC_QUESTION:
        EO(16, 16, 13, 13, WHITE);
        RING(16, 12.5, 4.2, 2.4, 0xFF2040C0u);
        CLR(10, 12.5, 16, 17);
        L(16, 16.5, 16, 19.5, 2.4, 0xFF2040C0u);
        E(16, 24, 1.7, 1.7, 0xFF2040C0u);
        break;
    }
}

/* wrap ARGB pixels as an icon resource and let USER make the icon */
static HICON icon_from_argb(const u32 *px, int s)
{
    int mask_stride = ((s + 31) / 32) * 4;
    int size = 40 + s * s * 4 + mask_stride * s;
    u8 *blob = xalloc(size);
    if (!blob)
        return NULL;
    BITMAPINFOHEADER *bh = (BITMAPINFOHEADER *)blob;
    bh->biSize = 40;
    bh->biWidth = s;
    bh->biHeight = s * 2;
    bh->biPlanes = 1;
    bh->biBitCount = 32;
    u32 *dst = (u32 *)(blob + 40);
    for (int y = 0; y < s; y++)
        memcpy(dst + (s - 1 - y) * s, px + y * s, s * 4);
    for (int i = 0; i < s * s; i++)
        if (!(dst[i] >> 24))
            dst[i] = 0;
    HICON h = CreateIconFromResourceEx(blob, size, TRUE, 0x30000, s, s, 0);
    xfree(blob);
    return h;
}

static HICON stock[IC_COUNT][2];

HICON icon_stock(int id, int size)
{
    if (id < 0 || id >= IC_COUNT)
        id = IC_DOC;
    int k = size <= 16 ? 1 : 0;
    if (stock[id][k])
        return stock[id][k];
    S = k ? 16 : 32;
    K = S / 32.0;
    u32 buf[32 * 32];
    memset(buf, 0, sizeof buf);
    P = buf;
    draw_picture(id);
    stock[id][k] = icon_from_argb(buf, S);
    return stock[id][k];
}

/* ------------------------------------------------------------------ icons inside programs */
#pragma pack(push, 1)
typedef struct {
    BYTE w, h, colors, reserved;
    WORD planes, bpp;
    DWORD bytes;
    WORD id;
} GRPENT;
#pragma pack(pop)

typedef struct {
    u8 *buf;
    DWORD len;
    DWORD sec_va;
    DWORD root;                 /* offset of the resource root inside buf */
} RSRC;

/* a directory entry's target: id >= 0 looks for that id, -1 takes the first */
static int res_entry(RSRC *r, DWORD dir, int id, DWORD *target, BOOL *is_dir)
{
    if (dir + 16 > r->len)
        return 0;
    WORD named = *(WORD *)(r->buf + dir + 12), ids = *(WORD *)(r->buf + dir + 14);
    int total = named + ids;
    if (total > 4096)
        return 0;
    for (int i = 0; i < total; i++) {
        DWORD e = dir + 16 + i * 8;
        if (e + 8 > r->len)
            return 0;
        DWORD name = *(DWORD *)(r->buf + e), off = *(DWORD *)(r->buf + e + 4);
        if (id >= 0 && ((name & 0x80000000u) || (int)(name & 0xFFFF) != id))
            continue;
        *is_dir = (off & 0x80000000u) != 0;
        *target = r->root + (off & 0x7FFFFFFFu);
        return 1;
    }
    return 0;
}

/* type/name/language -> the data */
static u8 *res_find(RSRC *r, int type, int name, DWORD *size)
{
    DWORD t, n, l;
    BOOL d;
    if (!res_entry(r, r->root, type, &t, &d) || !d)
        return NULL;
    if (!res_entry(r, t, name, &n, &d) || !d)
        return NULL;
    if (!res_entry(r, n, -1, &l, &d) || d)
        return NULL;
    if (l + 16 > r->len)
        return NULL;
    DWORD rva = *(DWORD *)(r->buf + l), sz = *(DWORD *)(r->buf + l + 4);
    if (rva < r->sec_va || rva - r->sec_va + sz > r->len || sz == 0)
        return NULL;
    *size = sz;
    return r->buf + (rva - r->sec_va);
}

enum { EXE_NONE, EXE_DOS, EXE_NE, EXE_ICON, EXE_BAD };

static HICON exe_icon(const char *path, int size, int *kind)
{
    *kind = EXE_BAD;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    u8 hdr[4096];
    DWORD got = 0;
    HICON result = NULL;
    u8 *sec = NULL;
    memset(hdr, 0, sizeof hdr);
    ReadFile(f, hdr, sizeof hdr, &got, NULL);
    if (got < 64 || hdr[0] != 'M' || hdr[1] != 'Z') {
        *kind = EXE_DOS;     /* .COM images and anything without a header */
        goto out;
    }
    DWORD lfa = *(DWORD *)(hdr + 0x3C);
    if (lfa < 64 || lfa + 248 > got) {
        *kind = EXE_DOS;
        goto out;
    }
    if (hdr[lfa] == 'N' && hdr[lfa + 1] == 'E') {
        *kind = EXE_NE;
        goto out;
    }
    if (memcmp(hdr + lfa, "PE\0\0", 4)) {
        *kind = EXE_DOS;
        goto out;
    }
    *kind = EXE_NONE;
    u8 *fh = hdr + lfa + 4;
    int nsec = *(WORD *)(fh + 2), optsz = *(WORD *)(fh + 16);
    u8 *opt = fh + 20;
    WORD magic = *(WORD *)opt;
    int ddoff = magic == 0x20B ? 112 : 96, nrva_off = magic == 0x20B ? 108 : 92;
    if (lfa + 24 + optsz + nsec * 40 > got || optsz < ddoff + 24)
        goto out;
    DWORD nrva = *(DWORD *)(opt + nrva_off);
    if (nrva < 3)
        goto out;
    DWORD rva = *(DWORD *)(opt + ddoff + 16);
    if (!rva)
        goto out;
    u8 *st = opt + optsz;
    for (int i = 0; i < nsec && i < 96; i++) {
        u8 *s = st + i * 40;
        DWORD va = *(DWORD *)(s + 12), vsz = *(DWORD *)(s + 8), rawsz = *(DWORD *)(s + 16),
              rawp = *(DWORD *)(s + 20);
        DWORD span = vsz > rawsz ? vsz : rawsz;
        if (rva < va || rva >= va + span)
            continue;
        if (rawsz > 8 * 1024 * 1024)
            rawsz = 8 * 1024 * 1024;
        if (!rawsz)
            break;
        sec = xalloc(rawsz);
        if (!sec)
            break;
        DWORD rd = 0;
        if (SetFilePointer(f, rawp, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER || !ReadFile(f, sec, rawsz, &rd, NULL))
            break;
        RSRC r = { sec, rd, va, rva - va };
        if (r.root >= rd)
            break;
        DWORD gsz = 0;
        u8 *grp = res_find(&r, 14, -1, &gsz);
        if (!grp || gsz < 6)
            break;
        int count = *(WORD *)(grp + 4);
        if (6 + count * 14 > (int)gsz || count <= 0)
            break;
        GRPENT *e = (GRPENT *)(grp + 6);
        /* the best size first, then any other entry that USER can decode */
        int best = LookupIconIdFromDirectoryEx(grp, TRUE, size, size, 0);
        for (int pass = 0; pass <= count && !result; pass++) {
            int id = pass == 0 ? best : e[pass - 1].id;
            if (pass && id == best)
                continue;
            DWORD isz = 0;
            u8 *img = res_find(&r, 3, id, &isz);
            if (img)
                result = CreateIconFromResourceEx(img, isz, TRUE, 0x30000, size, size, 0);
        }
        if (result)
            *kind = EXE_ICON;
        break;
    }
out:
    xfree(sec);
    CloseHandle(f);
    return result;
}

HICON icon_from_exe(const char *path, int size)
{
    int k;
    return exe_icon(path, size, &k);
}

/* ------------------------------------------------------------------ icons for anything on disk */
typedef struct {
    char path[MAX_PATH];
    int size;
    HICON ic;
} ICACHE;
#define NCACHE 192
static ICACHE cache[NCACHE];
static int cache_next;

int icon_kind_for_ext(const char *ext)
{
    static const struct { const char *e; int id; } map[] = {
        { ".TXT", IC_TEXT }, { ".LOG", IC_TEXT }, { ".INI", IC_TEXT }, { ".CFG", IC_TEXT }, { ".DOC", IC_TEXT },
        { ".ME", IC_TEXT }, { ".DIZ", IC_TEXT }, { ".NFO", IC_TEXT }, { ".BMP", IC_IMAGE }, { ".PNG", IC_IMAGE },
        { ".JPG", IC_IMAGE }, { ".JPEG", IC_IMAGE }, { ".GIF", IC_IMAGE }, { ".WEBP", IC_IMAGE },
        { ".ICO", IC_IMAGE }, { ".HTM", IC_WEB }, { ".HTML", IC_WEB }, { ".BAS", IC_BAS }, { ".BAT", IC_BATCH },
        { ".EXE", IC_APP }, { ".COM", IC_DOS }, { ".PIF", IC_DOS },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (str_ieq(ext, map[i].e))
            return map[i].id;
    return IC_DOC;
}

static HICON cache_get(const char *path, int size)
{
    for (int i = 0; i < NCACHE; i++)
        if (cache[i].ic && cache[i].size == size && str_ieq(cache[i].path, path))
            return cache[i].ic;
    return NULL;
}

static void cache_put(const char *path, int size, HICON ic)
{
    ICACHE *c = &cache[cache_next];
    cache_next = (cache_next + 1) % NCACHE;
    /* stock icons are shared and never destroyed */
    BOOL is_stock = FALSE;
    for (int i = 0; i < IC_COUNT && c->ic; i++)
        if (stock[i][0] == c->ic || stock[i][1] == c->ic)
            is_stock = TRUE;
    if (c->ic && !is_stock)
        DestroyIcon(c->ic);
    scopy(c->path, path, MAX_PATH);
    c->size = size;
    c->ic = ic;
}

static HICON icon_for_path_depth(const char *path, int size, int depth)
{
    DWORD a = GetFileAttributesA(path);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
        if (str_ieq(path, WINAPPS_DIR))
            return icon_stock(IC_WINAPPS, size);
        if (lstrlenA(path) <= 3)
            return icon_stock(IC_DRIVE, size);
        return icon_stock(IC_FOLDER, size);
    }
    const char *ext = path_ext(path);
    if (is_shortcut_ext(ext) && depth < 2) {
        SHORTCUT s;
        if (shortcut_read(path, &s)) {
            if (str_istarts(s.icon, "builtin:"))
                return icon_stock(builtin_icon_by_name(s.icon + 8), size);
            if (s.icon[0])
                return icon_for_path_depth(s.icon, size, depth + 1);
            if (s.target[0])
                return icon_for_path_depth(s.target, size, depth + 1);
        }
        return icon_stock(IC_APP, size);
    }
    if (str_ieq(ext, ".EXE") || str_ieq(ext, ".DLL")) {
        HICON c = cache_get(path, size);
        if (c)
            return c;
        int kind;
        HICON ic = exe_icon(path, size, &kind);
        if (!ic)
            ic = icon_stock(kind == EXE_DOS ? IC_DOS : IC_APP, size);
        cache_put(path, size, ic);
        return ic;
    }
    if (str_ieq(ext, ".ICO")) {
        HICON c = cache_get(path, size);
        if (c)
            return c;
        HICON ic = (HICON)LoadImageA(NULL, path, IMAGE_ICON, size, size, LR_LOADFROMFILE);
        if (!ic)
            ic = icon_stock(IC_IMAGE, size);
        cache_put(path, size, ic);
        return ic;
    }
    return icon_stock(icon_kind_for_ext(ext), size);
}

HICON icon_for_path(const char *path, int size) { return icon_for_path_depth(path, size, 0); }

void icons_init(void)
{
    /* the common ones up front, so the first paint is not slowed down */
    static const int pre[] = { IC_COMPUTER, IC_PROMPT, IC_JOTTER, IC_DOODLE, IC_BASIC, IC_FILES, IC_FOLDER, IC_BIN,
                               IC_APP, IC_WINAPPS, IC_SHORTCUT };
    for (unsigned i = 0; i < sizeof pre / sizeof pre[0]; i++)
        icon_stock(pre[i], 32);
}
