/* Time: time_t conversions, time zones (TZ variable or the system setting),
 * broken-down time, formatting. time_t is 32-bit as in Visual C++ 2.0-6.0;
 * the _*64 forms of later runtimes are provided as well. */
#include "crt.h"

#define EPOCH_FT 116444736000000000ULL      /* 1970-01-01 in FILETIME units */

long _timezone = 28800;
int _daylight = 1;
long _dstbias = -3600;
static char tzstd[64] = "PST", tzdst[64] = "PDT";
char *_tzname[2] = { tzstd, tzdst };
static int tz_done;
static TIME_ZONE_INFORMATION tzinfo;
static int use_tzinfo;
static DWORD start_tick;

long *__p__timezone(void) { return &_timezone; }
int *__p__daylight(void) { return &_daylight; }
long *__p__dstbias(void) { return &_dstbias; }
char **__p__tzname(void) { return _tzname; }

long long crt_filetime_to_time64(const FILETIME *ft)
{
    u64 v = ((u64)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    return ((s64)v - (s64)EPOCH_FT) / 10000000;
}

time_t crt_filetime_to_time(const FILETIME *ft)
{
    return (time_t)crt_filetime_to_time64(ft);
}

void crt_time_to_filetime(long long t, FILETIME *ft)
{
    u64 v = (u64)(t * 10000000LL) + EPOCH_FT;
    ft->dwLowDateTime = (DWORD)v;
    ft->dwHighDateTime = (DWORD)(v >> 32);
}

/* ------------------------------------------------------------------ calendar */
static const int cum_days[2][13] = {
    { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365 },
    { 0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366 },
};

static int leap(long y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static s64 days_from_civil(s64 y, int m, int d)   /* m 1-12 -> days since 1970-01-01 */
{
    y -= m <= 2;
    s64 era = (y >= 0 ? y : y - 399) / 400;
    s64 yoe = y - era * 400;
    s64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    s64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void to_tm(s64 t, struct tm *tm)
{
    s64 days = t / 86400, secs = t % 86400;
    if (secs < 0) {
        secs += 86400;
        days--;
    }
    tm->tm_hour = (int)(secs / 3600);
    tm->tm_min = (int)(secs / 60 % 60);
    tm->tm_sec = (int)(secs % 60);
    tm->tm_wday = (int)((days + 4) % 7);
    if (tm->tm_wday < 0)
        tm->tm_wday += 7;
    s64 z = days + 719468;
    s64 era = (z >= 0 ? z : z - 146096) / 146097;
    s64 doe = z - era * 146097;
    s64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    s64 y = yoe + era * 400;
    s64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    s64 mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2)
        y++;
    tm->tm_year = (int)(y - 1900);
    tm->tm_mon = m - 1;
    tm->tm_mday = d;
    tm->tm_yday = cum_days[leap((long)y)][m - 1] + d - 1;
    tm->tm_isdst = 0;
}

/* ------------------------------------------------------------------ time zone */
void _tzset(void)
{
    char *tz = getenv("TZ");
    use_tzinfo = 0;
    if (tz && *tz) {
        /* e.g. PST8PDT, EST5EDT, GMT0, CET-1CEST */
        int i = 0;
        while (tz[i] && i < 3 && ((tz[i] >= 'A' && tz[i] <= 'Z') || (tz[i] >= 'a' && tz[i] <= 'z')))
            i++;
        memcpy(tzstd, tz, i);
        tzstd[i] = 0;
        const char *p = tz + i;
        int neg = 0;
        if (*p == '-' || *p == '+') {
            neg = *p == '-';
            p++;
        }
        long secs = 0;
        long h = 0;
        while (*p >= '0' && *p <= '9')
            h = h * 10 + (*p++ - '0');
        secs = h * 3600;
        if (*p == ':') {
            p++;
            long mnt = 0;
            while (*p >= '0' && *p <= '9')
                mnt = mnt * 10 + (*p++ - '0');
            secs += mnt * 60;
            if (*p == ':') {
                p++;
                long s = 0;
                while (*p >= '0' && *p <= '9')
                    s = s * 10 + (*p++ - '0');
                secs += s;
            }
        }
        _timezone = neg ? -secs : secs;
        int k = 0;
        while (p[k] && k < 3 && ((p[k] >= 'A' && p[k] <= 'Z') || (p[k] >= 'a' && p[k] <= 'z')))
            k++;
        _daylight = k > 0;
        memcpy(tzdst, p, k);
        tzdst[k] = 0;
        _dstbias = -3600;
    } else if (GetTimeZoneInformation(&tzinfo) != TIME_ZONE_ID_INVALID) {
        use_tzinfo = 1;
        _timezone = tzinfo.Bias * 60;
        if (tzinfo.StandardDate.wMonth)
            _timezone += tzinfo.StandardBias * 60;
        if (tzinfo.DaylightDate.wMonth && tzinfo.DaylightBias) {
            _daylight = 1;
            _dstbias = (tzinfo.DaylightBias - tzinfo.StandardBias) * 60;
        } else {
            _daylight = 0;
            _dstbias = 0;
        }
        WideCharToMultiByte(CP_ACP, 0, tzinfo.StandardName, -1, tzstd, 63, NULL, NULL);
        WideCharToMultiByte(CP_ACP, 0, tzinfo.DaylightName, -1, tzdst, 63, NULL, NULL);
        tzstd[63] = tzdst[63] = 0;
    }
    tz_done = 1;
}

static void tz_init(void)
{
    if (!tz_done)
        _tzset();
}

/* day of year (0 based) of a transition rule in a given year */
static int rule_yday(int year, int mon, int week, int dow, int absday)
{
    int ly = leap(year);
    if (absday)
        return cum_days[ly][mon - 1] + week - 1;
    /* week-th dow of mon, week 5 = last */
    int first = cum_days[ly][mon - 1];
    s64 d = days_from_civil(year, mon, 1);
    int wd1 = (int)((d + 4) % 7);
    if (wd1 < 0)
        wd1 += 7;
    int day = first + ((dow - wd1 + 7) % 7) + (week - 1) * 7;
    int mdays = cum_days[ly][mon] - first;
    while (day - first >= mdays)
        day -= 7;
    return day;
}

/* is local standard time (broken down) inside daylight saving time? */
static int in_dst(const struct tm *tm)
{
    if (!_daylight)
        return 0;
    int y = tm->tm_year + 1900;
    int sy, ey, sh, eh;
    if (use_tzinfo && tzinfo.DaylightDate.wMonth) {
        const SYSTEMTIME *a = &tzinfo.DaylightDate, *b = &tzinfo.StandardDate;
        sy = rule_yday(y, a->wMonth, a->wDay, a->wDayOfWeek, a->wYear != 0);
        ey = rule_yday(y, b->wMonth, b->wDay, b->wDayOfWeek, b->wYear != 0);
        sh = a->wHour;
        eh = b->wHour;
    } else {
        /* the traditional US rule: first Sunday in April to last Sunday in October, 2 a.m. */
        sy = rule_yday(y, 4, 1, 0, 0);
        ey = rule_yday(y, 10, 5, 0, 0);
        sh = 2;
        eh = 1;
    }
    long t = tm->tm_yday * 24L + tm->tm_hour;
    long s = sy * 24L + sh, e = ey * 24L + eh;
    if (s < e)
        return t >= s && t < e;
    return t >= s || t < e;
}

/* ------------------------------------------------------------------ conversions */
static struct tm *gm_common(s64 t, struct tm *out)
{
    to_tm(t, out);
    return out;
}

static struct tm *local_common(s64 t, struct tm *out)
{
    tz_init();
    s64 lt = t - _timezone;
    to_tm(lt, out);
    if (in_dst(out)) {
        to_tm(lt - _dstbias, out);
        out->tm_isdst = 1;
    }
    return out;
}

struct tm *gmtime(const time_t *t)
{
    if (!t || *t < 0)
        return NULL;
    return gm_common(*t, &crt_td()->tmbuf);
}

struct tm *localtime(const time_t *t)
{
    if (!t || *t < 0)
        return NULL;
    return local_common(*t, &crt_td()->tmbuf);
}

struct tm *_gmtime64(const __time64_t *t)
{
    if (!t || *t < 0)
        return NULL;
    return gm_common(*t, &crt_td()->tmbuf);
}

struct tm *_localtime64(const __time64_t *t)
{
    if (!t || *t < 0)
        return NULL;
    return local_common(*t, &crt_td()->tmbuf);
}

static s64 mk_common(struct tm *tm, int local)
{
    s64 mon = tm->tm_mon, year = tm->tm_year + 1900LL;
    year += mon / 12;
    mon %= 12;
    if (mon < 0) {
        mon += 12;
        year--;
    }
    s64 days = days_from_civil(year, (int)mon + 1, 1) + tm->tm_mday - 1;
    s64 t = days * 86400 + tm->tm_hour * 3600LL + tm->tm_min * 60LL + tm->tm_sec;
    if (local) {
        tz_init();
        t += _timezone;
        struct tm probe;
        int isdst = tm->tm_isdst;
        if (isdst < 0) {
            to_tm(t - _timezone, &probe);
            isdst = in_dst(&probe);
        }
        if (isdst > 0)
            t += _dstbias;
        local_common(t, tm);
    } else
        to_tm(t, tm);
    return t;
}

time_t mktime(struct tm *tm)
{
    struct tm save = *tm;
    s64 t = mk_common(tm, 1);
    if (t < 0 || t > 0x7FFFFFFF) {
        *tm = save;
        return -1;
    }
    return (time_t)t;
}

__time64_t _mktime64(struct tm *tm)
{
    struct tm save = *tm;
    s64 t = mk_common(tm, 1);
    if (t < 0) {
        *tm = save;
        return -1;
    }
    return t;
}

time_t _mkgmtime(struct tm *tm)
{
    s64 t = mk_common(tm, 0);
    return t < 0 || t > 0x7FFFFFFF ? -1 : (time_t)t;
}

__time64_t _time64(__time64_t *out)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    s64 t = crt_filetime_to_time64(&ft);
    if (out)
        *out = t;
    return t;
}

time_t time(time_t *out)
{
    time_t t = (time_t)_time64(NULL);
    if (out)
        *out = t;
    return t;
}

double difftime(time_t a, time_t b) { return (double)a - (double)b; }

clock_t clock(void)
{
    if (!start_tick)
        start_tick = GetTickCount();
    return (clock_t)(GetTickCount() - start_tick);
}

void crt_clock_init(void) { start_tick = GetTickCount(); }

struct timeb {
    time_t time;
    unsigned short millitm;
    short timezone;
    short dstflag;
};

void _ftime(struct timeb *tb)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    u64 v = ((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    tz_init();
    tb->time = (time_t)((v - EPOCH_FT) / 10000000);
    tb->millitm = (unsigned short)((v / 10000) % 1000);
    tb->timezone = (short)(_timezone / 60);
    struct tm tm;
    time_t t = tb->time;
    local_common(t, &tm);
    tb->dstflag = (short)tm.tm_isdst;
}

/* ------------------------------------------------------------------ text */
static const char *const wday_abbr[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const wday_full[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday",
                                         "Saturday" };
static const char *const mon_abbr[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const mon_full[] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };

static void asctime_into(const struct tm *tm, char *buf)
{
    int wd = tm->tm_wday >= 0 && tm->tm_wday < 7 ? tm->tm_wday : 0;
    int mo = tm->tm_mon >= 0 && tm->tm_mon < 12 ? tm->tm_mon : 0;
    crt_snprintf(buf, 26, "%s %s %02d %02d:%02d:%02d %04d\n", wday_abbr[wd], mon_abbr[mo], tm->tm_mday,
                 tm->tm_hour, tm->tm_min, tm->tm_sec, tm->tm_year + 1900);
}

char *asctime(const struct tm *tm)
{
    char *b = crt_td()->asctime_buf;
    asctime_into(tm, b);
    return b;
}

char *ctime(const time_t *t)
{
    struct tm *tm = localtime(t);
    return tm ? asctime(tm) : NULL;
}

char *_ctime64(const __time64_t *t)
{
    struct tm *tm = _localtime64(t);
    return tm ? asctime(tm) : NULL;
}

wchar_t *_wasctime(const struct tm *tm)
{
    char b[32];
    wchar_t *w = crt_td()->wasctime_buf;
    asctime_into(tm, b);
    int i = 0;
    for (; b[i]; i++)
        w[i] = (unsigned char)b[i];
    w[i] = 0;
    return w;
}

wchar_t *_wctime(const time_t *t)
{
    struct tm *tm = localtime(t);
    return tm ? _wasctime(tm) : NULL;
}

char *_strdate(char *buf)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    crt_snprintf(buf, 9, "%02d/%02d/%02d", st.wMonth, st.wDay, st.wYear % 100);
    return buf;
}

char *_strtime(char *buf)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    crt_snprintf(buf, 9, "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
    return buf;
}

wchar_t *_wstrdate(wchar_t *buf)
{
    char b[9];
    _strdate(b);
    for (int i = 0; i < 9; i++)
        buf[i] = (unsigned char)b[i];
    return buf;
}

wchar_t *_wstrtime(wchar_t *buf)
{
    char b[9];
    _strtime(b);
    for (int i = 0; i < 9; i++)
        buf[i] = (unsigned char)b[i];
    return buf;
}

struct sbuf {
    char *p;
    size_t left;
    int overflow;
};

static void sput(struct sbuf *b, const char *s)
{
    while (*s) {
        if (b->left <= 1) {
            b->overflow = 1;
            return;
        }
        *b->p++ = *s++;
        b->left--;
    }
}

static void snum(struct sbuf *b, int v, int width, int pad)
{
    char t[16];
    if (pad)
        crt_snprintf(t, sizeof t, "%0*d", width, v);
    else
        crt_snprintf(t, sizeof t, "%d", v);
    sput(b, t);
}

static int week_number(const struct tm *tm, int first_monday)
{
    int wd = tm->tm_wday;
    if (first_monday)
        wd = (wd + 6) % 7;
    return (tm->tm_yday + 7 - wd) / 7;
}

size_t strftime(char *out, size_t max, const char *fmt, const struct tm *tm)
{
    struct sbuf b = { out, max, 0 };
    if (!max)
        return 0;
    for (; *fmt && !b.overflow; fmt++) {
        if (*fmt != '%') {
            char c[2] = { *fmt, 0 };
            sput(&b, c);
            continue;
        }
        fmt++;
        int alt = 0;
        if (*fmt == '#') {
            alt = 1;
            fmt++;
        }
        int pad = !alt;
        int wd = tm->tm_wday >= 0 && tm->tm_wday < 7 ? tm->tm_wday : 0;
        int mo = tm->tm_mon >= 0 && tm->tm_mon < 12 ? tm->tm_mon : 0;
        switch (*fmt) {
        case 'a': sput(&b, wday_abbr[wd]); break;
        case 'A': sput(&b, wday_full[wd]); break;
        case 'b': sput(&b, mon_abbr[mo]); break;
        case 'B': sput(&b, mon_full[mo]); break;
        case 'c':
            if (alt) {
                char t[128];
                crt_snprintf(t, sizeof t, "%s, %s %d, %d %02d:%02d:%02d", wday_full[wd], mon_full[mo], tm->tm_mday,
                             tm->tm_year + 1900, tm->tm_hour, tm->tm_min, tm->tm_sec);
                sput(&b, t);
            } else {
                snum(&b, tm->tm_mon + 1, 2, 1);
                sput(&b, "/");
                snum(&b, tm->tm_mday, 2, 1);
                sput(&b, "/");
                snum(&b, tm->tm_year % 100, 2, 1);
                sput(&b, " ");
                snum(&b, tm->tm_hour, 2, 1);
                sput(&b, ":");
                snum(&b, tm->tm_min, 2, 1);
                sput(&b, ":");
                snum(&b, tm->tm_sec, 2, 1);
            }
            break;
        case 'd': snum(&b, tm->tm_mday, 2, pad); break;
        case 'H': snum(&b, tm->tm_hour, 2, pad); break;
        case 'I': snum(&b, tm->tm_hour % 12 ? tm->tm_hour % 12 : 12, 2, pad); break;
        case 'j': snum(&b, tm->tm_yday + 1, 3, pad); break;
        case 'm': snum(&b, tm->tm_mon + 1, 2, pad); break;
        case 'M': snum(&b, tm->tm_min, 2, pad); break;
        case 'p': sput(&b, tm->tm_hour < 12 ? "AM" : "PM"); break;
        case 'S': snum(&b, tm->tm_sec, 2, pad); break;
        case 'U': snum(&b, week_number(tm, 0), 2, pad); break;
        case 'w': snum(&b, tm->tm_wday, 1, 0); break;
        case 'W': snum(&b, week_number(tm, 1), 2, pad); break;
        case 'x':
            if (alt) {
                char t[96];
                crt_snprintf(t, sizeof t, "%s, %s %d, %d", wday_full[wd], mon_full[mo], tm->tm_mday,
                             tm->tm_year + 1900);
                sput(&b, t);
            } else {
                snum(&b, tm->tm_mon + 1, 2, 1);
                sput(&b, "/");
                snum(&b, tm->tm_mday, 2, 1);
                sput(&b, "/");
                snum(&b, tm->tm_year % 100, 2, 1);
            }
            break;
        case 'X':
            snum(&b, tm->tm_hour, 2, 1);
            sput(&b, ":");
            snum(&b, tm->tm_min, 2, 1);
            sput(&b, ":");
            snum(&b, tm->tm_sec, 2, 1);
            break;
        case 'y': snum(&b, tm->tm_year % 100, 2, pad); break;
        case 'Y': snum(&b, tm->tm_year + 1900, 4, pad); break;
        case 'z':
        case 'Z':
            tz_init();
            sput(&b, _tzname[tm->tm_isdst > 0 ? 1 : 0]);
            break;
        case '%': sput(&b, "%"); break;
        case 0:
            fmt--;
            break;
        default:
            break;
        }
    }
    if (b.overflow) {
        out[0] = 0;
        return 0;
    }
    *b.p = 0;
    return b.p - out;
}

size_t wcsftime(wchar_t *out, size_t max, const wchar_t *fmt, const struct tm *tm)
{
    char f[256], o[1024];
    int i = 0;
    for (; fmt[i] && i < 255; i++)
        f[i] = fmt[i] < 256 ? (char)fmt[i] : '?';
    f[i] = 0;
    size_t n = strftime(o, max < sizeof o ? max : sizeof o, f, tm);
    if (!n && max)
        out[0] = 0;
    for (size_t k = 0; k <= n && k < max; k++)
        out[k] = (unsigned char)o[k];
    return n;
}

/* locale-time helpers exported for the C++ library */
char *_Getdays(void)
{
    char *s = malloc(160);
    if (!s)
        return NULL;
    s[0] = 0;
    for (int i = 0; i < 7; i++) {
        strcat(s, ":");
        strcat(s, wday_abbr[i]);
        strcat(s, ":");
        strcat(s, wday_full[i]);
    }
    return s;
}

char *_Getmonths(void)
{
    char *s = malloc(200);
    if (!s)
        return NULL;
    s[0] = 0;
    for (int i = 0; i < 12; i++) {
        strcat(s, ":");
        strcat(s, mon_abbr[i]);
        strcat(s, ":");
        strcat(s, mon_full[i]);
    }
    return s;
}

void *_Gettnames(void) { return NULL; }

size_t _Strftime(char *out, size_t max, const char *fmt, const struct tm *tm, void *names)
{
    return strftime(out, max, fmt, tm);
}
