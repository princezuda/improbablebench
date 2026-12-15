/* DATE values: days since 30 December 1899 in a double, the fraction being
 * the time of day (always positive, so -1.25 is 29 Dec 1899 06:00).
 * Conversions to and from SYSTEMTIME, DOS date/time and text. */
#include "oleaut.h"

#define DATE_MIN -657434.0         /* 1 Jan 100 */
#define DATE_MAX 2958465.99999999  /* 31 Dec 9999 23:59:59 */

/* days from 1 Mar 0 of the proleptic Gregorian calendar */
static long days_from_civil(long y, int m, int d)
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468; /* relative to 1 Jan 1970 */
}

static void civil_from_days(long z, int *py, int *pm, int *pd)
{
    z += 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = yoe + era * 400;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *py = (int)(y + (m <= 2));
    *pm = m;
    *pd = d;
}

#define DAYS_1899 (-25569L) /* 30 Dec 1899 relative to 1 Jan 1970 */

static int month_days(int y, int m)
{
    static const int md[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
        return 29;
    return md[m - 1];
}

/* two-digit years follow OLE: 0-29 -> 2000s, 30-99 -> 1900s */
BOOL oa_date_from_parts(int y, int m, int d, int hh, int mm, int ss, double *out)
{
    if (y >= 0 && y < 30)
        y += 2000;
    else if (y >= 30 && y < 100)
        y += 1900;
    if (y < 100 || y > 9999 || m < 1 || m > 12 || d < 1 || d > month_days(y, m) || hh < 0 || hh > 23 || mm < 0 ||
        mm > 59 || ss < 0 || ss > 59)
        return FALSE;
    long days = days_from_civil(y, m, d) - DAYS_1899;
    double t = (hh * 3600 + mm * 60 + ss) / 86400.0;
    *out = days >= 0 ? days + t : days - t;
    return TRUE;
}

BOOL oa_date_to_parts(double dt, SYSTEMTIME *st)
{
    if (!(dt >= DATE_MIN && dt < DATE_MAX + 0.00001))
        return FALSE;
    long day = (long)dt; /* truncates toward zero */
    double frac = dt - day;
    if (frac < 0)
        frac = -frac;
    long secs = (long)oa_round_even(frac * 86400.0);
    if (secs >= 86400) {
        secs -= 86400;
        day += 1;
    }
    int y, m, d;
    civil_from_days(day + DAYS_1899, &y, &m, &d);
    memset(st, 0, sizeof *st);
    st->wYear = (WORD)y;
    st->wMonth = (WORD)m;
    st->wDay = (WORD)d;
    st->wHour = (WORD)(secs / 3600);
    st->wMinute = (WORD)((secs / 60) % 60);
    st->wSecond = (WORD)(secs % 60);
    long dow = (day + 6) % 7; /* 30 Dec 1899 was a Saturday */
    if (dow < 0)
        dow += 7;
    st->wDayOfWeek = (WORD)dow;
    return TRUE;
}

INT WINAPI SystemTimeToVariantTime(LPSYSTEMTIME st, double *out)
{
    if (!st || !out)
        return FALSE;
    if (st->wMonth < 1 || st->wMonth > 12 || st->wDay < 1 || st->wDay > 31)
        return FALSE;
    return oa_date_from_parts(st->wYear, st->wMonth, st->wDay, st->wHour, st->wMinute, st->wSecond, out);
}

INT WINAPI VariantTimeToSystemTime(double v, LPSYSTEMTIME st)
{
    if (!st)
        return FALSE;
    return oa_date_to_parts(v, st);
}

INT WINAPI DosDateTimeToVariantTime(USHORT date, USHORT time, double *out)
{
    if (!out)
        return FALSE;
    int y = 1980 + (date >> 9), m = (date >> 5) & 15, d = date & 31;
    int hh = time >> 11, mm = (time >> 5) & 63, ss = (time & 31) * 2;
    return oa_date_from_parts(y, m, d, hh, mm, ss, out);
}

INT WINAPI VariantTimeToDosDateTime(double v, USHORT *date, USHORT *time)
{
    SYSTEMTIME st;
    if (!oa_date_to_parts(v, &st) || st.wYear < 1980 || st.wYear > 2099)
        return FALSE;
    if (date)
        *date = (USHORT)(((st.wYear - 1980) << 9) | (st.wMonth << 5) | st.wDay);
    if (time)
        *time = (USHORT)((st.wHour << 11) | (st.wMinute << 5) | (st.wSecond / 2));
    return TRUE;
}

HRESULT WINAPI VarDateFromUdateEx(UDATE *u, LCID lcid, ULONG flags, DATE *out)
{
    if (!u || !out)
        return E_INVALIDARG;
    SYSTEMTIME *s = &u->st;
    /* UDATE allows out-of-range fields that roll over; normalise month and day */
    int y = s->wYear, m = s->wMonth, d = s->wDay;
    if (y >= 0 && y < 30)
        y += 2000;
    else if (y >= 30 && y < 100)
        y += 1900;
    while (m > 12) {
        m -= 12;
        y++;
    }
    if (m < 1)
        return E_INVALIDARG;
    if (d < 1)
        d = 1;
    long days = days_from_civil(y, m, 1) + (d - 1) - DAYS_1899;
    if (flags & VAR_TIMEVALUEONLY)
        days = 0;
    double t = (flags & VAR_DATEVALUEONLY) ? 0 : (s->wHour * 3600 + s->wMinute * 60 + s->wSecond) / 86400.0;
    double r = days >= 0 ? days + t : days - t;
    if (!(r >= DATE_MIN && r <= DATE_MAX))
        return E_INVALIDARG;
    *out = r;
    return S_OK;
}
HRESULT WINAPI VarDateFromUdate(UDATE *u, ULONG flags, DATE *out) { return VarDateFromUdateEx(u, 0, flags, out); }

HRESULT WINAPI VarUdateFromDate(DATE d, ULONG flags, UDATE *u)
{
    if (!u)
        return E_INVALIDARG;
    memset(u, 0, sizeof *u);
    if (!oa_date_to_parts(d, &u->st))
        return E_INVALIDARG;
    SYSTEMTIME *s = &u->st;
    u->wDayOfYear = (USHORT)(days_from_civil(s->wYear, s->wMonth, s->wDay) - days_from_civil(s->wYear, 1, 1) + 1);
    return S_OK;
}

/* "1/2/1998 3:04:05 PM"; midnight gives only the date, day zero only the time */
int oa_format_date(double dt, ULONG flags, char *out)
{
    SYSTEMTIME st;
    if (!oa_date_to_parts(dt, &st))
        return -1;
    BOOL has_time = st.wHour || st.wMinute || st.wSecond;
    BOOL has_date = (long)dt != 0 || !has_time;
    if (flags & VAR_TIMEVALUEONLY)
        has_date = FALSE, has_time = TRUE;
    if (flags & VAR_DATEVALUEONLY)
        has_time = FALSE, has_date = TRUE;
    char *o = out;
    if (has_date)
        o += oa_fmt(o, 32, "%u/%u/%u", st.wMonth, st.wDay, st.wYear);
    if (has_time) {
        int h = st.wHour % 12;
        if (!h)
            h = 12;
        o += oa_fmt(o, 32, "%s%d:%02u:%02u %s", has_date ? " " : "", h, st.wMinute, st.wSecond,
                    st.wHour < 12 ? "AM" : "PM");
    }
    *o = 0;
    return (int)(o - out);
}

/* ------------------------------------------------------------------ parsing */
static const char *month_names[] = { "january", "february", "march", "april", "may", "june", "july",
                                     "august", "september", "october", "november", "december" };
static const char *day_names[] = { "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday" };

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

/* month name or 3+ letter abbreviation */
static int match_month(const char *w, int n)
{
    if (n < 3)
        return 0;
    for (int m = 0; m < 12; m++) {
        const char *name = month_names[m];
        int i = 0;
        while (i < n && name[i] && lc(w[i]) == name[i])
            i++;
        if (i == n)
            return m + 1;
    }
    return 0;
}
static BOOL match_day(const char *w, int n)
{
    if (n < 3)
        return FALSE;
    for (int d = 0; d < 7; d++) {
        const char *name = day_names[d];
        int i = 0;
        while (i < n && name[i] && lc(w[i]) == name[i])
            i++;
        if (i == n)
            return TRUE;
    }
    return FALSE;
}

HRESULT oa_parse_date(const char *s, double *out)
{
    int nums[8], nn = 0, numlen[8];
    int tnums[3], tn = 0;
    int month_word = 0, ampm = 0;
    BOOL have_time = FALSE, iso = FALSE;
    const char *p = s;
    while (*p) {
        if (*p == ' ' || *p == ',' || *p == '\t') {
            p++;
            continue;
        }
        if (*p >= '0' && *p <= '9') {
            int v = 0, len = 0;
            while (*p >= '0' && *p <= '9') {
                v = v * 10 + (*p - '0');
                p++;
                len++;
                if (len > 5)
                    return DISP_E_TYPEMISMATCH;
            }
            if (*p == ':' || (have_time && tn > 0 && tn < 3 && p[-len - 1] == ':')) {
                /* part of a time */
                if (tn >= 3)
                    return DISP_E_TYPEMISMATCH;
                tnums[tn++] = v;
                have_time = TRUE;
                if (*p == ':')
                    p++;
                continue;
            }
            if (have_time && tn > 0 && tn < 3 && len <= 2 && p[-len - 1] == ':') {
                tnums[tn++] = v;
                continue;
            }
            if (nn >= 8)
                return DISP_E_TYPEMISMATCH;
            numlen[nn] = len;
            nums[nn++] = v;
            if (*p == '-' && nn == 1 && len == 4)
                iso = TRUE;
            if (*p == '/' || *p == '-' || *p == '.')
                p++;
            continue;
        }
        if ((lc(*p) >= 'a' && lc(*p) <= 'z')) {
            const char *w = p;
            while (lc(*p) >= 'a' && lc(*p) <= 'z')
                p++;
            int n = (int)(p - w);
            if ((n == 2 || n == 1) && (lc(w[0]) == 'a' || lc(w[0]) == 'p') && (n == 1 || lc(w[1]) == 'm')) {
                ampm = lc(w[0]) == 'a' ? 1 : 2;
                continue;
            }
            int m = match_month(w, n);
            if (m) {
                if (month_word)
                    return DISP_E_TYPEMISMATCH;
                month_word = m;
                if (*p == '.' || *p == '-' || *p == '/')
                    p++;
                continue;
            }
            if (match_day(w, n))
                continue;
            return DISP_E_TYPEMISMATCH;
        }
        if (*p == '.' || *p == '-' || *p == '/') {
            p++;
            continue;
        }
        return DISP_E_TYPEMISMATCH;
    }
    /* time */
    int hh = 0, mm = 0, ss = 0;
    if (tn) {
        hh = tnums[0];
        mm = tn > 1 ? tnums[1] : 0;
        ss = tn > 2 ? tnums[2] : 0;
    } else if (ampm && nn >= 1) {
        /* "3 PM": the last lone number is the hour */
        hh = nums[--nn];
        have_time = TRUE;
    }
    if (ampm) {
        if (hh < 1 || hh > 12)
            return DISP_E_TYPEMISMATCH;
        if (ampm == 1 && hh == 12)
            hh = 0;
        else if (ampm == 2 && hh != 12)
            hh += 12;
    }
    /* date */
    int y, m, d;
    SYSTEMTIME now;
    GetLocalTime(&now);
    if (!nn && !month_word) {
        if (!have_time)
            return DISP_E_TYPEMISMATCH;
        /* time only: day zero */
        double t;
        if (!oa_date_from_parts(1899, 12, 30, hh, mm, ss, &t))
            return DISP_E_TYPEMISMATCH;
        *out = t;
        return S_OK;
    }
    if (month_word) {
        m = month_word;
        if (nn == 2) {
            /* "January 2, 1998" or "2 Jan 1998" */
            if (nums[0] > 31 || numlen[0] >= 3) {
                y = nums[0];
                d = nums[1];
            } else {
                d = nums[0];
                y = nums[1];
            }
        } else if (nn == 1) {
            if (nums[0] > 31 || numlen[0] >= 3) {
                y = nums[0];
                d = 1;
            } else {
                d = nums[0];
                y = now.wYear;
            }
        } else
            return DISP_E_TYPEMISMATCH;
    } else if (nn == 3) {
        if (iso || numlen[0] >= 3 || nums[0] > 31) {
            y = nums[0];
            m = nums[1];
            d = nums[2];
        } else {
            m = nums[0];
            d = nums[1];
            y = nums[2];
            if (m > 12 && d <= 12) {
                /* 31/12/1999: day first */
                int t = m;
                m = d;
                d = t;
            }
        }
    } else if (nn == 2) {
        if (numlen[1] >= 3 || nums[1] > 31) {
            /* month/year */
            m = nums[0];
            y = nums[1];
            d = 1;
        } else {
            m = nums[0];
            d = nums[1];
            y = now.wYear;
            if (m > 12 && d <= 12) {
                int t = m;
                m = d;
                d = t;
            }
        }
    } else
        return DISP_E_TYPEMISMATCH;
    if (!oa_date_from_parts(y, m, d, hh, mm, ss, out))
        return DISP_E_TYPEMISMATCH;
    return S_OK;
}

/* ------------------------------------------------------------------ names */
HRESULT WINAPI VarMonthName(INT month, INT abbrev, ULONG flags, BSTR *out)
{
    char n[16];
    if (!out || month < 1 || month > 12)
        return E_INVALIDARG;
    lstrcpyA(n, month_names[month - 1]);
    n[0] -= 32;
    if (abbrev)
        n[3] = 0;
    *out = oa_bstr_from_ansi(n);
    return *out ? S_OK : E_OUTOFMEMORY;
}

HRESULT WINAPI VarWeekdayName(INT day, INT abbrev, INT first, ULONG flags, BSTR *out)
{
    char n[16];
    if (!out || day < 1 || day > 7 || first < 0 || first > 7)
        return E_INVALIDARG;
    if (!first)
        first = 1; /* vbUseSystemDayOfWeek: Sunday */
    int idx = (day - 1 + first - 1) % 7;
    lstrcpyA(n, day_names[idx]);
    n[0] -= 32;
    if (abbrev)
        n[3] = 0;
    *out = oa_bstr_from_ansi(n);
    return *out ? S_OK : E_OUTOFMEMORY;
}
