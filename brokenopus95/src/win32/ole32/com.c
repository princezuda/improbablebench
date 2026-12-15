/* COM activation: apartment initialisation, the class-object table
 * (CoRegisterClassObject), in-process servers from HKCR\CLSID\{...}\
 * InprocServer32 (LoadLibrary + DllGetClassObject), CoCreateInstance and the
 * housekeeping calls around them. Everything runs in-process: there is no
 * RPC, so local servers and marshalling are refused cleanly. */
#include "ole.h"

/* ------------------------------------------------------------------ init */
HRESULT WINAPI CoInitializeEx(LPVOID reserved, DWORD model)
{
    THREADSTATE *t = ole_thread();
    if (!t)
        return E_OUTOFMEMORY;
    if (t->com_inits) {
        /* COINIT_MULTITHREADED is 0, so the apartment bit is the one to compare */
        if ((t->model & COINIT_APARTMENTTHREADED) != (model & COINIT_APARTMENTTHREADED))
            return RPC_E_CHANGED_MODE;
        t->com_inits++;
        return S_FALSE;
    }
    t->model = model;
    t->com_inits = 1;
    return S_OK;
}

HRESULT WINAPI CoInitialize(LPVOID reserved) { return CoInitializeEx(reserved, COINIT_APARTMENTTHREADED); }

void WINAPI CoUninitialize(void)
{
    THREADSTATE *t = ole_thread();
    if (!t || t->com_inits <= 0)
        return;
    if (--t->com_inits == 0)
        CoFreeUnusedLibraries();
}

DWORD WINAPI CoBuildVersion(void) { return MAKELONG(0x0000, 23); }
DWORD WINAPI OleBuildVersion(void) { return MAKELONG(0x0000, 23); }

static BOOL initialised(void)
{
    THREADSTATE *t = ole_thread();
    return t && t->com_inits > 0;
}

/* ------------------------------------------------------------------ registered class objects */
typedef struct {
    CLSID clsid;
    IUnknown *obj;
    DWORD ctx, flags, cookie, tid;
    BOOL suspended;
} REGCLASS;

static REGCLASS regs[64];
static DWORD next_cookie = 0x100;
static CRITICAL_SECTION regs_cs;
static BOOL regs_cs_ready;

static void regs_lock(void)
{
    if (!regs_cs_ready) {
        InitializeCriticalSection(&regs_cs);
        regs_cs_ready = TRUE;
    }
    EnterCriticalSection(&regs_cs);
}
static void regs_unlock(void) { LeaveCriticalSection(&regs_cs); }

HRESULT WINAPI CoRegisterClassObject(REFCLSID clsid, LPUNKNOWN obj, DWORD ctx, DWORD flags, LPDWORD cookie)
{
    if (!clsid || !obj || !cookie)
        return E_INVALIDARG;
    *cookie = 0;
    regs_lock();
    /* single-use classes may be registered once */
    for (unsigned i = 0; i < OLE_ARRAY(regs); i++)
        if (regs[i].obj && IsEqualCLSID(&regs[i].clsid, clsid) && !(flags & REGCLS_MULTI_SEPARATE) &&
            (regs[i].flags == REGCLS_SINGLEUSE)) {
            regs_unlock();
            return CO_E_OBJISREG;
        }
    for (unsigned i = 0; i < OLE_ARRAY(regs); i++)
        if (!regs[i].obj) {
            regs[i].clsid = *clsid;
            regs[i].obj = obj;
            regs[i].ctx = ctx;
            regs[i].flags = flags;
            regs[i].cookie = next_cookie++;
            regs[i].tid = GetCurrentThreadId();
            regs[i].suspended = (flags & REGCLS_SUSPENDED) != 0;
            obj->lpVtbl->AddRef(obj);
            *cookie = regs[i].cookie;
            regs_unlock();
            return S_OK;
        }
    regs_unlock();
    return E_OUTOFMEMORY;
}

HRESULT WINAPI CoRevokeClassObject(DWORD cookie)
{
    regs_lock();
    for (unsigned i = 0; i < OLE_ARRAY(regs); i++)
        if (regs[i].obj && regs[i].cookie == cookie) {
            IUnknown *o = regs[i].obj;
            regs[i].obj = NULL;
            regs_unlock();
            o->lpVtbl->Release(o);
            return S_OK;
        }
    regs_unlock();
    return E_INVALIDARG;
}

HRESULT WINAPI CoSuspendClassObjects(void)
{
    regs_lock();
    for (unsigned i = 0; i < OLE_ARRAY(regs); i++)
        regs[i].suspended = TRUE;
    regs_unlock();
    return S_OK;
}
HRESULT WINAPI CoResumeClassObjects(void)
{
    regs_lock();
    for (unsigned i = 0; i < OLE_ARRAY(regs); i++)
        regs[i].suspended = FALSE;
    regs_unlock();
    return S_OK;
}

static IUnknown *find_registered(REFCLSID clsid, DWORD ctx)
{
    IUnknown *r = NULL;
    regs_lock();
    for (unsigned i = 0; i < OLE_ARRAY(regs); i++)
        if (regs[i].obj && !regs[i].suspended && IsEqualCLSID(&regs[i].clsid, clsid) && (regs[i].ctx & ctx)) {
            r = regs[i].obj;
            r->lpVtbl->AddRef(r);
            if (regs[i].flags == REGCLS_SINGLEUSE)
                regs[i].suspended = TRUE;
            break;
        }
    regs_unlock();
    return r;
}

/* ------------------------------------------------------------------ in-process servers */
typedef struct {
    char path[MAX_PATH];
    HMODULE mod;
} SERVER;
static SERVER servers[32];

typedef HRESULT(WINAPI *GETCLASSOBJ)(REFCLSID, REFIID, LPVOID *);
typedef HRESULT(WINAPI *CANUNLOAD)(void);

static HMODULE server_load(const char *path)
{
    for (unsigned i = 0; i < OLE_ARRAY(servers); i++)
        if (servers[i].mod && !lstrcmpiA(servers[i].path, path))
            return servers[i].mod;
    HMODULE m = LoadLibraryA(path);
    if (!m)
        return NULL;
    for (unsigned i = 0; i < OLE_ARRAY(servers); i++)
        if (!servers[i].mod) {
            lstrcpynA(servers[i].path, path, MAX_PATH);
            servers[i].mod = m;
            break;
        }
    return m;
}

/* built-in classes the registry may not list: SHELL32's shell link and desktop */
static const struct {
    GUID clsid;
    const char *dll;
} builtin_classes[] = {
    { { 0x00021401, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } }, "SHELL32.DLL" }, /* ShellLink */
    { { 0x00021400, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } }, "SHELL32.DLL" }, /* ShellDesktop */
};

static BOOL inproc_path(REFCLSID clsid, char *out, BOOL handler)
{
    char g[40], key[128];
    guid_to_ansi(clsid, g);
    ole_fmt(key, sizeof key, "CLSID\\%s\\%s", g, handler ? "InprocHandler32" : "InprocServer32");
    if (lr_get_string(HKEY_CLASSES_ROOT, key, NULL, out, MAX_PATH) && out[0]) {
        /* strip quotes */
        int l = lstrlenA(out);
        if (out[0] == '"' && l > 1 && out[l - 1] == '"') {
            out[l - 1] = 0;
            memmove(out, out + 1, l - 1);
        }
        return TRUE;
    }
    if (!handler)
        for (unsigned i = 0; i < OLE_ARRAY(builtin_classes); i++)
            if (IsEqualCLSID(&builtin_classes[i].clsid, clsid)) {
                lstrcpyA(out, builtin_classes[i].dll);
                return TRUE;
            }
    return FALSE;
}

/* TreatAs redirection */
HRESULT WINAPI CoGetTreatAsClass(REFCLSID old, LPCLSID out)
{
    char g[40], key[128], val[64];
    if (!out)
        return E_INVALIDARG;
    *out = *old;
    guid_to_ansi(old, g);
    ole_fmt(key, sizeof key, "CLSID\\%s\\TreatAs", g);
    if (lr_get_string(HKEY_CLASSES_ROOT, key, NULL, val, sizeof val) && guid_from_ansi(val, out))
        return S_OK;
    return S_FALSE;
}

HRESULT WINAPI CoTreatAsClass(REFCLSID old, REFCLSID newc)
{
    char g[40], n[40], key[128];
    guid_to_ansi(old, g);
    ole_fmt(key, sizeof key, "CLSID\\%s", g);
    if (IsEqualCLSID(old, newc) || IsEqualCLSID(newc, &CLSID_NULL)) {
        HKEY k;
        if (lr_RegOpenKeyExA(HKEY_CLASSES_ROOT, key, 0, KEY_ALL_ACCESS, &k) == ERROR_SUCCESS) {
            lr_RegDeleteKeyA(k, "TreatAs");
            lr_RegCloseKey(k);
        }
        return S_OK;
    }
    guid_to_ansi(newc, n);
    lstrcatA(key, "\\TreatAs");
    return lr_set_string(HKEY_CLASSES_ROOT, key, NULL, n) ? S_OK : REGDB_E_WRITEREGDB;
}

HRESULT com_class_object(REFCLSID clsid_in, DWORD ctx, REFIID riid, void **out)
{
    CLSID clsid;
    char path[MAX_PATH];
    *out = NULL;
    CoGetTreatAsClass(clsid_in, &clsid);
    IUnknown *reg = find_registered(&clsid, ctx);
    if (reg) {
        HRESULT hr = reg->lpVtbl->QueryInterface(reg, riid, out);
        reg->lpVtbl->Release(reg);
        return hr;
    }
    if (ctx & (CLSCTX_INPROC_SERVER | CLSCTX_INPROC_HANDLER)) {
        BOOL have = FALSE;
        if (ctx & CLSCTX_INPROC_SERVER)
            have = inproc_path(&clsid, path, FALSE);
        if (!have && (ctx & CLSCTX_INPROC_HANDLER))
            have = inproc_path(&clsid, path, TRUE);
        if (have) {
            /* "ole32.dll" as a handler means the default handler: not provided */
            HMODULE m = server_load(path);
            if (!m) {
                ole_log("ole32: cannot load in-process server %s for class", path);
                return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
            }
            GETCLASSOBJ gco = (GETCLASSOBJ)GetProcAddress(m, "DllGetClassObject");
            if (!gco)
                return CO_E_ERRORINDLL;
            return gco(&clsid, riid, out);
        }
    }
    if (ctx & CLSCTX_LOCAL_SERVER) {
        char g[40], key[128];
        guid_to_ansi(&clsid, g);
        ole_fmt(key, sizeof key, "CLSID\\%s\\LocalServer32", g);
        if (lr_get_string(HKEY_CLASSES_ROOT, key, NULL, path, sizeof path) && path[0])
            return CO_E_SERVER_EXEC_FAILURE; /* no out-of-process activation without RPC */
    }
    return REGDB_E_CLASSNOTREG;
}

HRESULT WINAPI CoGetClassObject(REFCLSID clsid, DWORD ctx, LPVOID pv, REFIID riid, LPVOID *out)
{
    COSERVERINFO *server = pv;
    if (!out || !clsid || !riid)
        return E_INVALIDARG;
    *out = NULL;
    if (!initialised())
        return CO_E_NOTINITIALIZED;
    if (server && server->pwszName && server->pwszName[0])
        return E_NOTIMPL;
    return com_class_object(clsid, ctx, riid, out);
}

HRESULT WINAPI CoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID riid, LPVOID *out)
{
    if (!out || !riid || !clsid)
        return E_POINTER;
    *out = NULL;
    if (!initialised())
        return CO_E_NOTINITIALIZED;
    IClassFactory *cf = NULL;
    HRESULT hr = com_class_object(clsid, ctx, &IID_IClassFactory, (void **)&cf);
    if (FAILED(hr))
        return hr;
    hr = cf->lpVtbl->CreateInstance(cf, outer, riid, out);
    cf->lpVtbl->Release(cf);
    return hr;
}

HRESULT WINAPI CoCreateInstanceEx(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, COSERVERINFO *server, DWORD n,
                                  MULTI_QI *results)
{
    if (!n || !results)
        return E_INVALIDARG;
    if (server && server->pwszName && server->pwszName[0])
        return E_NOTIMPL;
    for (DWORD i = 0; i < n; i++) {
        results[i].pItf = NULL;
        results[i].hr = E_NOINTERFACE;
    }
    IUnknown *u = NULL;
    HRESULT hr = CoCreateInstance(clsid, outer, ctx, &IID_IUnknown, (void **)&u);
    if (FAILED(hr)) {
        for (DWORD i = 0; i < n; i++)
            results[i].hr = hr;
        return hr;
    }
    DWORD ok = 0;
    for (DWORD i = 0; i < n; i++) {
        results[i].hr = u->lpVtbl->QueryInterface(u, results[i].pIID, (void **)&results[i].pItf);
        if (SUCCEEDED(results[i].hr))
            ok++;
    }
    u->lpVtbl->Release(u);
    return ok == n ? S_OK : ok ? CO_S_NOTALLINTERFACES : E_NOINTERFACE;
}

HRESULT WINAPI CoGetInstanceFromFile(COSERVERINFO *s, CLSID *clsid, IUnknown *outer, DWORD ctx, DWORD mode,
                                     OLECHAR *name, DWORD n, MULTI_QI *results)
{
    return E_NOTIMPL;
}

void WINAPI CoFreeUnusedLibraries(void)
{
    for (unsigned i = 0; i < OLE_ARRAY(servers); i++)
        if (servers[i].mod) {
            CANUNLOAD can = (CANUNLOAD)GetProcAddress(servers[i].mod, "DllCanUnloadNow");
            if (can && can() == S_OK) {
                FreeLibrary(servers[i].mod);
                servers[i].mod = NULL;
            }
        }
}
void WINAPI CoFreeUnusedLibrariesEx(DWORD delay, DWORD res) { CoFreeUnusedLibraries(); }
void WINAPI CoFreeAllLibraries(void)
{
    for (unsigned i = 0; i < OLE_ARRAY(servers); i++)
        if (servers[i].mod) {
            FreeLibrary(servers[i].mod);
            servers[i].mod = NULL;
        }
}
HINSTANCE WINAPI CoLoadLibrary(LPOLESTR name, BOOL autofree)
{
    char a[MAX_PATH];
    WideCharToMultiByte(CP_ACP, 0, name, -1, a, MAX_PATH, NULL, NULL);
    return LoadLibraryExA(a, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}
void WINAPI CoFreeLibrary(HINSTANCE h) { FreeLibrary(h); }

HRESULT WINAPI CoLockObjectExternal(LPUNKNOWN obj, BOOL lock, BOOL last)
{
    if (!obj)
        return E_INVALIDARG;
    if (lock)
        obj->lpVtbl->AddRef(obj);
    else
        obj->lpVtbl->Release(obj);
    return S_OK;
}
HRESULT WINAPI CoDisconnectObject(LPUNKNOWN obj, DWORD res) { return S_OK; }
BOOL WINAPI CoIsHandlerConnected(LPUNKNOWN obj) { return TRUE; }
BOOL WINAPI CoIsOle1Class(REFCLSID clsid) { return FALSE; }
DWORD WINAPI CoGetCurrentProcess(void) { return GetCurrentProcessId(); }
ULONG WINAPI CoAddRefServerProcess(void)
{
    static LONG refs;
    return InterlockedIncrement(&refs);
}
ULONG WINAPI CoReleaseServerProcess(void) { return 0; }

HRESULT WINAPI CoRegisterMessageFilter(LPMESSAGEFILTER f, LPMESSAGEFILTER *old)
{
    if (old)
        *old = NULL;
    return S_OK;
}
HRESULT WINAPI CoInitializeSecurity(PSECURITY_DESCRIPTOR sd, LONG n, SOLE_AUTHENTICATION_SERVICE *svc, void *r1,
                                    DWORD authn, DWORD imp, void *list, DWORD caps, void *r3)
{
    return S_OK;
}
HRESULT WINAPI CoSetProxyBlanket(IUnknown *p, DWORD a, DWORD b, OLECHAR *c, DWORD d, DWORD e, RPC_AUTH_IDENTITY_HANDLE f,
                                 DWORD g)
{
    return S_OK;
}
HRESULT WINAPI CoQueryProxyBlanket(IUnknown *p, DWORD *a, DWORD *b, OLECHAR **c, DWORD *d, DWORD *e,
                                   RPC_AUTH_IDENTITY_HANDLE *f, DWORD *g)
{
    return E_NOTIMPL;
}
HRESULT WINAPI CoImpersonateClient(void) { return RPC_E_CALL_COMPLETE; }
HRESULT WINAPI CoRevertToSelf(void) { return RPC_E_CALL_COMPLETE; }
HRESULT WINAPI CoGetCallContext(REFIID riid, void **out)
{
    if (out)
        *out = NULL;
    return RPC_E_CALL_COMPLETE;
}

HRESULT WINAPI CoFileTimeNow(FILETIME *ft)
{
    if (!ft)
        return E_INVALIDARG;
    GetSystemTimeAsFileTime(ft);
    return S_OK;
}
BOOL WINAPI CoFileTimeToDosDateTime(FILETIME *ft, LPWORD d, LPWORD t) { return FileTimeToDosDateTime(ft, d, t); }
BOOL WINAPI CoDosDateTimeToFileTime(WORD d, WORD t, FILETIME *ft) { return DosDateTimeToFileTime(d, t, ft); }

static IUnknown *global_state;
HRESULT WINAPI CoGetState(IUnknown **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = global_state;
    if (global_state)
        global_state->lpVtbl->AddRef(global_state);
    return global_state ? S_OK : S_FALSE;
}
HRESULT WINAPI CoSetState(IUnknown *u)
{
    if (u)
        u->lpVtbl->AddRef(u);
    if (global_state)
        global_state->lpVtbl->Release(global_state);
    global_state = u;
    return S_OK;
}

HRESULT WINAPI CoGetPSClsid(REFIID riid, CLSID *out)
{
    char g[40], key[128], val[64];
    guid_to_ansi(riid, g);
    ole_fmt(key, sizeof key, "Interface\\%s\\ProxyStubClsid32", g);
    if (out && lr_get_string(HKEY_CLASSES_ROOT, key, NULL, val, sizeof val) && guid_from_ansi(val, out))
        return S_OK;
    return REGDB_E_IIDNOTREG;
}
HRESULT WINAPI CoRegisterPSClsid(REFIID riid, REFCLSID clsid) { return S_OK; }

HRESULT WINAPI CoGetObject(LPCWSTR name, BIND_OPTS *opts, REFIID riid, void **out)
{
    if (out)
        *out = NULL;
    return MK_E_SYNTAX;
}

HRESULT WINAPI CoWaitForMultipleHandles(DWORD flags, DWORD timeout, ULONG n, LPHANDLE handles, LPDWORD index)
{
    DWORD r = MsgWaitForMultipleObjects(n, handles, (flags & COWAIT_WAITALL) != 0, timeout, QS_ALLINPUT);
    if (r == WAIT_TIMEOUT)
        return RPC_S_CALLPENDING;
    if (r == WAIT_FAILED)
        return HRESULT_FROM_WIN32(GetLastError());
    if (r == WAIT_OBJECT_0 + n) {
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        return RPC_S_CALLPENDING;
    }
    if (index)
        *index = r - WAIT_OBJECT_0;
    return S_OK;
}

/* ------------------------------------------------------------------ marshalling
 * Everything lives in one process, so "marshalling" an interface into a
 * stream records the pointer itself; that is all the cross-thread helpers
 * need. Real cross-process marshalling is refused. */
HRESULT WINAPI CoMarshalInterface(LPSTREAM s, REFIID riid, LPUNKNOWN obj, DWORD ctx, LPVOID pv, DWORD flags)
{
    if (!s || !obj)
        return E_INVALIDARG;
    if (ctx != MSHCTX_INPROC)
        return E_NOTIMPL;
    IUnknown *itf = NULL;
    HRESULT hr = obj->lpVtbl->QueryInterface(obj, riid, (void **)&itf);
    if (FAILED(hr))
        return hr;
    ULONG w;
    hr = s->lpVtbl->Write(s, &itf, sizeof itf, &w);
    if (FAILED(hr))
        itf->lpVtbl->Release(itf);
    return hr;
}
HRESULT WINAPI CoUnmarshalInterface(LPSTREAM s, REFIID riid, LPVOID *out)
{
    IUnknown *itf = NULL;
    ULONG r = 0;
    if (!s || !out)
        return E_INVALIDARG;
    *out = NULL;
    HRESULT hr = s->lpVtbl->Read(s, &itf, sizeof itf, &r);
    if (FAILED(hr) || r != sizeof itf || !itf)
        return STG_E_READFAULT;
    hr = itf->lpVtbl->QueryInterface(itf, riid, out);
    itf->lpVtbl->Release(itf);
    return hr;
}
HRESULT WINAPI CoReleaseMarshalData(LPSTREAM s)
{
    IUnknown *itf = NULL;
    ULONG r = 0;
    if (s && SUCCEEDED(s->lpVtbl->Read(s, &itf, sizeof itf, &r)) && r == sizeof itf && itf)
        itf->lpVtbl->Release(itf);
    return S_OK;
}
HRESULT WINAPI CoGetMarshalSizeMax(ULONG *size, REFIID riid, LPUNKNOWN obj, DWORD ctx, LPVOID pv, DWORD flags)
{
    if (size)
        *size = sizeof(void *);
    return ctx == MSHCTX_INPROC ? S_OK : E_NOTIMPL;
}
HRESULT WINAPI CoMarshalInterThreadInterfaceInStream(REFIID riid, LPUNKNOWN obj, LPSTREAM *out)
{
    if (!out)
        return E_INVALIDARG;
    HRESULT hr = CreateStreamOnHGlobal(NULL, TRUE, out);
    if (FAILED(hr))
        return hr;
    hr = CoMarshalInterface(*out, riid, obj, MSHCTX_INPROC, NULL, MSHLFLAGS_NORMAL);
    if (FAILED(hr)) {
        (*out)->lpVtbl->Release(*out);
        *out = NULL;
        return hr;
    }
    LARGE_INTEGER zero = { 0 };
    (*out)->lpVtbl->Seek(*out, zero, STREAM_SEEK_SET, NULL);
    return S_OK;
}
HRESULT WINAPI CoGetInterfaceAndReleaseStream(LPSTREAM s, REFIID riid, LPVOID *out)
{
    if (!s)
        return E_INVALIDARG;
    HRESULT hr = CoUnmarshalInterface(s, riid, out);
    s->lpVtbl->Release(s);
    return hr;
}
HRESULT WINAPI CoCreateFreeThreadedMarshaler(LPUNKNOWN outer, LPUNKNOWN *out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI CoGetStandardMarshal(REFIID riid, IUnknown *obj, DWORD ctx, void *pv, DWORD flags, IMarshal **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI CoMarshalHresult(LPSTREAM s, HRESULT h)
{
    ULONG w;
    return s ? s->lpVtbl->Write(s, &h, sizeof h, &w) : E_INVALIDARG;
}
HRESULT WINAPI CoUnmarshalHresult(LPSTREAM s, HRESULT *h)
{
    ULONG r;
    return s && h ? s->lpVtbl->Read(s, h, sizeof *h, &r) : E_INVALIDARG;
}

/* ------------------------------------------------------------------ running object table */
HRESULT WINAPI GetRunningObjectTable(DWORD res, LPRUNNINGOBJECTTABLE *out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI CreateBindCtx(DWORD res, LPBC *out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI MkParseDisplayName(LPBC bc, LPCOLESTR name, ULONG *eaten, LPMONIKER *out)
{
    if (out)
        *out = NULL;
    return MK_E_SYNTAX;
}
HRESULT WINAPI CreateFileMoniker(LPCOLESTR path, LPMONIKER *out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI CreateItemMoniker(LPCOLESTR delim, LPCOLESTR item, LPMONIKER *out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI CreateGenericComposite(LPMONIKER a, LPMONIKER b, LPMONIKER *out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI BindMoniker(LPMONIKER m, DWORD res, REFIID riid, LPVOID *out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI GetClassFile(LPCOLESTR name, CLSID *out)
{
    if (out)
        memset(out, 0, sizeof *out);
    return MK_E_INVALIDEXTENSION;
}
