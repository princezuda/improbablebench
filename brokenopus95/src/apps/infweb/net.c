/* Loading for Infinity Web. Every page load runs on its own worker thread
 * (WININET for http/https, the file system for file:// including directory
 * listings) and reports back with posted messages, so the window never
 * waits on the network. Images of a page are fetched one after another on
 * a second worker and decoded there by INFIMG.DLL when it is installed;
 * transparent pixels are blended onto the page background.
 *
 * Stop closes the request handle a worker is blocked in (WININET wakes
 * it); a worker whose job was cancelled or superseded just throws its
 * result away. */
#include "web.h"
#include <wininet.h>

typedef HBITMAP(WINAPI *load_mem_fn)(const void *, DWORD, int *, int *);

static HINTERNET session;
static load_mem_fn load_mem;
static CRITICAL_SECTION lock;

struct job {
    volatile LONG refs;
    int gen;
    HWND hwnd;
    char url[URL_MAX];
    int reload;
    volatile LONG cancel;
    HINTERNET req;
    int busy, stopped;
    /* images */
    char **urls;
    int *index;
    int n;
    COLORREF bg;
};

static struct job *page_job, *img_job;

void net_init(void)
{
    InitializeCriticalSection(&lock);
    session = InternetOpenA("Mozilla/4.0 (compatible; Infinity Web 1.0; Infinity 95)", INTERNET_OPEN_TYPE_DIRECT, NULL,
                            NULL, 0);
    DWORD tmo = 30000;
    InternetSetOptionA(session, INTERNET_OPTION_RECEIVE_TIMEOUT, &tmo, sizeof tmo);
    InternetSetOptionA(session, INTERNET_OPTION_SEND_TIMEOUT, &tmo, sizeof tmo);
    HMODULE m = LoadLibraryA("INFIMG.DLL");
    if (m)
        load_mem = (load_mem_fn)GetProcAddress(m, "InfImageLoadMemA");
}

int net_have_images(void) { return load_mem != NULL; }

static void job_put(struct job *j)
{
    if (!j || InterlockedDecrement((LONG *)&j->refs))
        return;
    for (int i = 0; i < j->n; i++)
        xfree(j->urls[i]);
    xfree(j->urls);
    xfree(j->index);
    xfree(j);
}

static void cancel_job(struct job *j)
{
    if (!j)
        return;
    EnterCriticalSection(&lock);
    j->cancel = 1;
    if (j->busy && j->req && !j->stopped) {
        InternetCloseHandle(j->req);
        j->stopped = 1;
    }
    LeaveCriticalSection(&lock);
}

void net_stop(void)
{
    EnterCriticalSection(&lock);
    struct job *a = page_job, *b = img_job;
    page_job = img_job = NULL;
    LeaveCriticalSection(&lock);
    cancel_job(a);
    cancel_job(b);
    job_put(a);
    job_put(b);
}

void free_result(struct result *r)
{
    if (!r)
        return;
    xfree(r->data);
    xfree(r);
}

static void post(struct job *j, UINT msg, void *data)
{
    if (!PostMessageA(j->hwnd, msg, (WPARAM)j->gen, (LPARAM)data)) {
        if (msg == WM_APP_DONE)
            free_result(data);
        else if (msg == WM_APP_IMAGE) {
            struct imgresult *ir = data;
            if (ir->bm)
                DeleteObject(ir->bm);
            xfree(ir);
        } else
            xfree(data);
    }
}

static void progress(struct job *j, DWORD got, DWORD total, const char *text)
{
    struct progress *p = xalloc(sizeof *p);
    p->got = got;
    p->total = total;
    scpy(p->text, text ? text : "", sizeof p->text);
    post(j, WM_APP_PROGRESS, p);
}

/* one blocking WININET call on the job's request, stoppable */
static int begin_call(struct job *j)
{
    EnterCriticalSection(&lock);
    int ok = !j->cancel;
    if (ok)
        j->busy = 1;
    LeaveCriticalSection(&lock);
    return ok;
}

static void end_call(struct job *j)
{
    EnterCriticalSection(&lock);
    j->busy = 0;
    LeaveCriticalSection(&lock);
}

static void close_req(struct job *j)
{
    EnterCriticalSection(&lock);
    HINTERNET h = j->stopped ? NULL : j->req;
    j->req = NULL;
    LeaveCriticalSection(&lock);
    if (h)
        InternetCloseHandle(h);
}

static const char *error_text(DWORD e)
{
    switch (e) {
    case ERROR_INTERNET_NAME_NOT_RESOLVED: return "The server name could not be found (DNS lookup failed).";
    case ERROR_INTERNET_CANNOT_CONNECT: return "The server refused the connection or could not be reached.";
    case ERROR_INTERNET_TIMEOUT: return "The server did not answer in time.";
    case ERROR_INTERNET_CONNECTION_RESET: return "The connection was reset or closed by the server.";
    case ERROR_INTERNET_INVALID_URL: return "The address is not a valid URL.";
    case ERROR_INTERNET_UNRECOGNIZED_SCHEME: return "This kind of address (scheme) is not supported.";
    case ERROR_INTERNET_SECURITY_CHANNEL_ERROR: return "A secure (TLS) connection could not be set up with the server.";
    case ERROR_INTERNET_SEC_INVALID_CERT: return "The server's certificate is unreadable.";
    case ERROR_INTERNET_INVALID_CA: return "The server's certificate is not from a trusted authority.";
    case ERROR_HTTP_INVALID_SERVER_RESPONSE: return "The server's answer was not valid HTTP.";
    case ERROR_INTERNET_OPERATION_CANCELLED: return "The operation was stopped.";
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: return "The file could not be found.";
    case ERROR_ACCESS_DENIED: return "Access to the file was denied.";
    }
    return "The page could not be loaded.";
}

static int ends_with(const char *s, const char *suf)
{
    int a = slen(s), b = slen(suf);
    return a >= b && sieq(s + a - b, suf);
}

static void html_escape(char *out, int max, const char *s)
{
    int o = 0;
    for (; *s && o < max - 7; s++) {
        const char *e = *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '&' ? "&amp;" : *s == '"' ? "&quot;" : NULL;
        if (e)
            while (*e)
                out[o++] = *e++;
        else
            out[o++] = *s;
    }
    out[o] = 0;
}

/* a directory as a page of links */
static void dir_listing(struct result *r, const char *path)
{
    int cap = 65536, n = 0;
    char *buf = xalloc(cap);
    char esc[URL_MAX];
    html_escape(esc, sizeof esc, path);
    n += rtl_snprintf(buf + n, cap - n, "<html><head><title>Index of %s</title></head><body><h2>Index of %s</h2><hr><pre>",
                      esc, esc);
    char pat[MAX_PATH];
    rtl_snprintf(pat, sizeof pat, "%s%s*.*", path, ends_with(path, "\\") ? "" : "\\");
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    n += rtl_snprintf(buf + n, cap - n, "<a href=\"../\">[Parent directory]</a>\n");
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
                continue;
            if (n > cap - 600) {
                char *nb = xalloc(cap * 2);
                memcpy(nb, buf, n);
                xfree(buf);
                buf = nb;
                cap *= 2;
            }
            int dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            html_escape(esc, sizeof esc, fd.cFileName);
            n += rtl_snprintf(buf + n, cap - n, "<a href=\"%s%s\">%s%s</a>", esc, dir ? "/" : "", esc, dir ? "/" : "");
            int pad = 32 - slen(fd.cFileName) - dir;
            while (pad-- > 0)
                buf[n++] = ' ';
            if (dir)
                n += rtl_snprintf(buf + n, cap - n, "   &lt;DIR&gt;\n");
            else
                n += rtl_snprintf(buf + n, cap - n, " %10u bytes\n", fd.nFileSizeLow);
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    n += rtl_snprintf(buf + n, cap - n, "</pre><hr></body></html>");
    r->data = (u8 *)buf;
    r->len = n;
    scpy(r->ctype, "text/html", sizeof r->ctype);
}

static void load_file(struct job *j, struct result *r)
{
    char path[MAX_PATH];
    if (!url_to_path(j->url, path, sizeof path)) {
        r->error = ERROR_INTERNET_INVALID_URL;
        return;
    }
    DWORD attr = GetFileAttributesA(path);
    if (attr != 0xFFFFFFFF && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        dir_listing(r, path);
        /* make relative links work: the URL of a directory ends in '/' */
        if (!ends_with(r->url, "/"))
            scpy(r->url + slen(r->url), "/", sizeof r->url - slen(r->url));
        return;
    }
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        r->error = GetLastError();
        if (!r->error)
            r->error = ERROR_FILE_NOT_FOUND;
        return;
    }
    DWORD size = GetFileSize(h, NULL), got = 0;
    if (size > 64 * 1024 * 1024)
        size = 64 * 1024 * 1024;
    r->data = xalloc(size + 1);
    ReadFile(h, r->data, size, &got, NULL);
    CloseHandle(h);
    r->len = (int)got;
    r->status = 200;
    if (ends_with(path, ".htm") || ends_with(path, ".html") || ends_with(path, ".shtml"))
        scpy(r->ctype, "text/html", sizeof r->ctype);
    else if (ends_with(path, ".png"))
        scpy(r->ctype, "image/png", sizeof r->ctype);
    else if (ends_with(path, ".gif"))
        scpy(r->ctype, "image/gif", sizeof r->ctype);
    else if (ends_with(path, ".jpg") || ends_with(path, ".jpeg"))
        scpy(r->ctype, "image/jpeg", sizeof r->ctype);
    else if (ends_with(path, ".bmp"))
        scpy(r->ctype, "image/bmp", sizeof r->ctype);
    else
        scpy(r->ctype, "text/plain", sizeof r->ctype);
}

static void header(HINTERNET h, DWORD what, char *out, int max)
{
    DWORD l = (DWORD)max;
    out[0] = 0;
    if (!HttpQueryInfoA(h, what, out, &l, NULL))
        out[0] = 0;
}

static void load_http(struct job *j, struct result *r)
{
    char msg[URL_MAX + 64];
    char host[256];
    rtl_snprintf(msg, sizeof msg, "Connecting to %s...", url_host(j->url, host, sizeof host));
    progress(j, 0, 0, msg);
    char url[URL_MAX];
    url_strip_fragment(j->url, url, sizeof url, NULL);
    HINTERNET h = InternetOpenUrlA(session, url, NULL, 0,
                                   INTERNET_FLAG_NO_UI | (j->reload ? INTERNET_FLAG_RELOAD | INTERNET_FLAG_PRAGMA_NOCACHE : 0),
                                   0);
    if (!h) {
        r->error = GetLastError();
        return;
    }
    EnterCriticalSection(&lock);
    j->req = h;
    LeaveCriticalSection(&lock);
    DWORD l = sizeof r->status;
    HttpQueryInfoA(h, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &r->status, &l, NULL);
    l = sizeof r->url;
    char final[URL_MAX];
    if (InternetQueryOptionA(h, INTERNET_OPTION_URL, final, &l)) {
        /* keep the fragment the user asked for */
        const char *frag;
        char tmp[URL_MAX];
        url_strip_fragment(j->url, tmp, sizeof tmp, &frag);
        rtl_snprintf(r->url, sizeof r->url, "%s%s%s", final, frag ? "#" : "", frag ? frag : "");
    }
    header(h, HTTP_QUERY_CONTENT_TYPE, r->ctype, sizeof r->ctype);
    const char *cs = sistr(r->ctype, "charset=");
    if (cs) {
        cs += 8;
        int k = 0;
        while (cs[k] && cs[k] != ';' && cs[k] != ' ' && k < (int)sizeof r->charset - 1) {
            r->charset[k] = cs[k] == '"' ? ' ' : cs[k];
            k++;
        }
        r->charset[k] = 0;
    }
    r->secure = sineq(r->url, "https:", 6);
    if (r->secure) {
        l = sizeof r->secflags;
        InternetQueryOptionA(h, INTERNET_OPTION_SECURITY_FLAGS, &r->secflags, &l);
        l = sizeof r->tls;
        if (!InternetQueryOptionA(h, 0x7F000012, r->tls, &l))
            r->tls[0] = 0;
        l = sizeof r->cert;
        if (!InternetQueryOptionA(h, INTERNET_OPTION_SECURITY_CERTIFICATE, r->cert, &l))
            r->cert[0] = 0;
    }
    DWORD total = 0;
    l = sizeof total;
    HttpQueryInfoA(h, HTTP_QUERY_CONTENT_LENGTH | HTTP_QUERY_FLAG_NUMBER, &total, &l, NULL);
    int cap = total && total < 32 * 1024 * 1024 ? (int)total + 1 : 65536;
    r->data = xalloc(cap + 1);
    DWORD last = GetTickCount();
    rtl_snprintf(msg, sizeof msg, "Reading %s...", url);
    progress(j, 0, total, msg);
    for (;;) {
        if (r->len + 16384 > cap) {
            if (cap >= 64 * 1024 * 1024)
                break;
            u8 *nb = xalloc(cap * 2 + 1);
            memcpy(nb, r->data, r->len);
            xfree(r->data);
            r->data = nb;
            cap *= 2;
        }
        DWORD got = 0;
        if (!begin_call(j)) {
            r->cancelled = 1;
            break;
        }
        BOOL ok = InternetReadFile(h, r->data + r->len, 16384, &got);
        DWORD e = GetLastError();
        end_call(j);
        if (j->cancel) {
            r->cancelled = 1;
            break;
        }
        if (!ok) {
            if (!r->len)
                r->error = e ? e : ERROR_INTERNET_CONNECTION_RESET;
            break;
        }
        if (!got)
            break;
        r->len += (int)got;
        if (GetTickCount() - last > 150) {
            last = GetTickCount();
            progress(j, (DWORD)r->len, total, msg);
        }
    }
    close_req(j);
}

static DWORD WINAPI page_thread(LPVOID arg)
{
    struct job *j = arg;
    struct result *r = xalloc(sizeof *r);
    scpy(r->url, j->url, sizeof r->url);
    if (url_is_file(j->url))
        load_file(j, r);
    else if (sineq(j->url, "http://", 7) || sineq(j->url, "https://", 8))
        load_http(j, r);
    else
        r->error = ERROR_INTERNET_UNRECOGNIZED_SCHEME;
    if (r->error && !r->errtext[0])
        scpy(r->errtext, error_text(r->error), sizeof r->errtext);
    if (j->cancel)
        r->cancelled = 1;
    post(j, WM_APP_DONE, r);
    job_put(j);
    return 0;
}

void net_start(HWND hwnd, int gen, const char *url, int reload)
{
    net_stop();
    struct job *j = xalloc(sizeof *j);
    j->refs = 2;        /* the thread's and page_job's */
    j->gen = gen;
    j->hwnd = hwnd;
    j->reload = reload;
    scpy(j->url, url, sizeof j->url);
    EnterCriticalSection(&lock);
    page_job = j;
    LeaveCriticalSection(&lock);
    DWORD tid;
    HANDLE t = CreateThread(NULL, 256 * 1024, page_thread, j, 0, &tid);
    if (t)
        CloseHandle(t);
    else {
        job_put(j);
        struct result *r = xalloc(sizeof *r);
        scpy(r->url, url, sizeof r->url);
        r->error = ERROR_NOT_ENOUGH_MEMORY;
        scpy(r->errtext, "No thread could be started for the download.", sizeof r->errtext);
        PostMessageA(hwnd, WM_APP_DONE, gen, (LPARAM)r);
    }
}

/* ------------------------------------------------------------------ images */
static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    return c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}

static u8 *fetch_bytes(struct job *j, const char *url, int *len)
{
    *len = 0;
    if (sineq(url, "data:", 5)) {
        const char *comma = url;
        while (*comma && *comma != ',')
            comma++;
        if (!*comma || !sistr(url, ";base64"))
            return NULL;
        int n = slen(comma + 1);
        u8 *out = xalloc(n * 3 / 4 + 4);
        u32 acc = 0;
        int bits = 0, o = 0;
        for (const char *p = comma + 1; *p; p++) {
            int v = b64v((u8)*p);
            if (v < 0)
                continue;
            acc = acc << 6 | (u32)v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out[o++] = (u8)(acc >> bits);
            }
        }
        *len = o;
        return out;
    }
    if (url_is_file(url)) {
        char path[MAX_PATH];
        if (!url_to_path(url, path, sizeof path))
            return NULL;
        HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE)
            return NULL;
        DWORD size = GetFileSize(h, NULL), got = 0;
        if (size > 16 * 1024 * 1024) {
            CloseHandle(h);
            return NULL;
        }
        u8 *data = xalloc(size + 1);
        ReadFile(h, data, size, &got, NULL);
        CloseHandle(h);
        *len = (int)got;
        return data;
    }
    if (!sineq(url, "http://", 7) && !sineq(url, "https://", 8))
        return NULL;
    char u[URL_MAX];
    url_strip_fragment(url, u, sizeof u, NULL);
    HINTERNET h = InternetOpenUrlA(session, u, NULL, 0, INTERNET_FLAG_NO_UI, 0);
    if (!h)
        return NULL;
    EnterCriticalSection(&lock);
    j->req = h;
    j->stopped = 0;
    LeaveCriticalSection(&lock);
    DWORD status = 0, l = sizeof status;
    HttpQueryInfoA(h, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &l, NULL);
    int cap = 65536, n = 0;
    u8 *data = xalloc(cap + 1);
    while (status == 200) {
        if (n + 16384 > cap) {
            if (cap >= 16 * 1024 * 1024)
                break;
            u8 *nb = xalloc(cap * 2 + 1);
            memcpy(nb, data, n);
            xfree(data);
            data = nb;
            cap *= 2;
        }
        DWORD got = 0;
        if (!begin_call(j))
            break;
        BOOL ok = InternetReadFile(h, data + n, 16384, &got);
        end_call(j);
        if (!ok || !got || j->cancel)
            break;
        n += (int)got;
    }
    close_req(j);
    if (status != 200 || j->cancel) {
        xfree(data);
        return NULL;
    }
    *len = n;
    return data;
}

/* blend straight alpha onto the background so the bitmap can be blitted */
static void flatten(HBITMAP bm, int w, int h, COLORREF bg)
{
    DIBSECTION ds;
    memset(&ds, 0, sizeof ds);
    if (GetObjectA(bm, sizeof ds, &ds) < (int)sizeof(BITMAP) || !ds.dsBm.bmBits || ds.dsBm.bmBitsPixel != 32)
        return;
    u8 *px = ds.dsBm.bmBits;
    int br = GetRValue(bg), bgg = GetGValue(bg), bb = GetBValue(bg);
    int stride = ds.dsBm.bmWidthBytes ? ds.dsBm.bmWidthBytes : w * 4;
    for (int y = 0; y < h; y++) {
        u8 *p = px + y * stride;
        for (int x = 0; x < w; x++, p += 4) {
            int a = p[3];
            if (a == 255)
                continue;
            p[0] = (u8)((p[0] * a + bb * (255 - a)) / 255);
            p[1] = (u8)((p[1] * a + bgg * (255 - a)) / 255);
            p[2] = (u8)((p[2] * a + br * (255 - a)) / 255);
            p[3] = 255;
        }
    }
}

static DWORD WINAPI image_thread(LPVOID arg)
{
    struct job *j = arg;
    for (int i = 0; i < j->n && !j->cancel; i++) {
        struct imgresult *ir = xalloc(sizeof *ir);
        ir->index = j->index[i];
        int len;
        u8 *data = fetch_bytes(j, j->urls[i], &len);
        if (data && len && load_mem && !j->cancel) {
            ir->bm = load_mem(data, (DWORD)len, &ir->w, &ir->h);
            if (ir->bm)
                flatten(ir->bm, ir->w, ir->h, j->bg);
        }
        xfree(data);
        if (j->cancel) {
            if (ir->bm)
                DeleteObject(ir->bm);
            xfree(ir);
            break;
        }
        post(j, WM_APP_IMAGE, ir);
    }
    job_put(j);
    return 0;
}

void net_images(HWND hwnd, int gen, page *p)
{
    EnterCriticalSection(&lock);
    struct job *old = img_job;
    img_job = NULL;
    LeaveCriticalSection(&lock);
    cancel_job(old);
    job_put(old);
    int n = 0;
    for (int i = 0; i < p->nimages; i++)
        if (p->images[i].state == 0)
            n++;
    if (!n)
        return;
    struct job *j = xalloc(sizeof *j);
    j->refs = 2;
    j->gen = gen;
    j->hwnd = hwnd;
    j->bg = p->bg;
    j->urls = xalloc(n * sizeof *j->urls);
    j->index = xalloc(n * sizeof *j->index);
    for (int i = 0; i < p->nimages; i++)
        if (p->images[i].state == 0) {
            j->urls[j->n] = xstrdup(p->images[i].url);
            j->index[j->n] = i;
            j->n++;
        }
    EnterCriticalSection(&lock);
    img_job = j;
    LeaveCriticalSection(&lock);
    DWORD tid;
    HANDLE t = CreateThread(NULL, 256 * 1024, image_thread, j, 0, &tid);
    if (t)
        CloseHandle(t);
    else
        job_put(j);
}
