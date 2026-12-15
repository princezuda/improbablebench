/*
 * Security API. Infinity 95, like Windows 95, has one user and no access
 * control, so these calls succeed plausibly: the process token names the
 * user, belongs to Everyone, Users and Administrators and holds every
 * privilege; access checks grant everything; object security reads back as
 * "owned by the user, no DACL" (which means full access).
 *
 * The SID, ACL and security descriptor helpers are real: they build and
 * parse the standard binary layouts, so code that assembles a descriptor to
 * pass to CreateFile or a registry call works unchanged.
 */
#include "adv.h"
#include <aclapi.h>
#include <sddl.h>

#define ERROR_NONE_MAPPED_  1332
#define ERROR_NO_SUCH_PRIVILEGE_ 1313
#define ERROR_NO_TOKEN_     1008
#define ERROR_INVALID_SID_  1337
#define ERROR_INVALID_ACL_  1336
#define ERROR_ALLOTTED_SPACE_EXCEEDED_ 1344

/* ------------------------------------------------------------------ user */
static void user_name(char *out, DWORD n)
{
    HKEY k;
    DWORD type, sz = n;
    out[0] = 0;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Control", 0, KEY_READ, &k) == 0) {
        if (RegQueryValueExA(k, "Current User", NULL, &type, (BYTE *)out, &sz) != 0 || type != REG_SZ)
            out[0] = 0;
        RegCloseKey(k);
    }
    out[n - 1] = 0;
    if (!out[0])
        adv_strncpy0(out, "User", n);
}

BOOL WINAPI GetUserNameA(LPSTR lpBuffer, LPDWORD pcbBuffer)
{
    char name[64];
    if (!pcbBuffer) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    user_name(name, sizeof name);
    DWORD l = adv_strlen(name);
    if (!lpBuffer || *pcbBuffer < l + 1) {
        *pcbBuffer = l + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(lpBuffer, name, l + 1);
    *pcbBuffer = l + 1;
    return TRUE;
}

BOOL WINAPI GetUserNameW(LPWSTR lpBuffer, LPDWORD pcbBuffer)
{
    char name[64];
    if (!pcbBuffer) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    user_name(name, sizeof name);
    DWORD l = adv_strlen(name);
    if (!lpBuffer || *pcbBuffer < l + 1) {
        *pcbBuffer = l + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    adv_a2w_buf(name, l + 1, lpBuffer, l + 1);
    *pcbBuffer = l + 1;
    return TRUE;
}

/* ------------------------------------------------------------------ SIDs */
#define MAXSID (8 + 4 * SID_MAX_SUB_AUTHORITIES)

static DWORD sid_len(const SID *s) { return 8 + 4 * s->SubAuthorityCount; }

BOOL WINAPI IsValidSid(PSID pSid)
{
    const SID *s = pSid;
    return s && s->Revision == SID_REVISION && s->SubAuthorityCount <= SID_MAX_SUB_AUTHORITIES;
}

DWORD WINAPI GetLengthSid(PSID pSid) { return IsValidSid(pSid) ? sid_len(pSid) : 0; }

DWORD WINAPI GetSidLengthRequired(UCHAR nSubAuthorityCount) { return 8 + 4 * nSubAuthorityCount; }

BOOL WINAPI InitializeSid(PSID Sid, PSID_IDENTIFIER_AUTHORITY pIdentifierAuthority, BYTE nSubAuthorityCount)
{
    if (!Sid || nSubAuthorityCount > SID_MAX_SUB_AUTHORITIES)
        return FALSE;
    SID *s = Sid;
    s->Revision = SID_REVISION;
    s->SubAuthorityCount = nSubAuthorityCount;
    s->IdentifierAuthority = *pIdentifierAuthority;
    for (int i = 0; i < nSubAuthorityCount; i++)
        s->SubAuthority[i] = 0;
    return TRUE;
}

BOOL WINAPI AllocateAndInitializeSid(PSID_IDENTIFIER_AUTHORITY pIdentifierAuthority, BYTE nSubAuthorityCount,
                                     DWORD nSubAuthority0, DWORD nSubAuthority1, DWORD nSubAuthority2,
                                     DWORD nSubAuthority3, DWORD nSubAuthority4, DWORD nSubAuthority5,
                                     DWORD nSubAuthority6, DWORD nSubAuthority7, PSID *pSid)
{
    if (!pSid || !pIdentifierAuthority || nSubAuthorityCount > 8) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    SID *s = adv_zalloc(GetSidLengthRequired(nSubAuthorityCount));
    if (!s) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    InitializeSid(s, pIdentifierAuthority, nSubAuthorityCount);
    DWORD v[8] = { nSubAuthority0, nSubAuthority1, nSubAuthority2, nSubAuthority3,
                   nSubAuthority4, nSubAuthority5, nSubAuthority6, nSubAuthority7 };
    for (int i = 0; i < nSubAuthorityCount; i++)
        s->SubAuthority[i] = v[i];
    *pSid = s;
    return TRUE;
}

PVOID WINAPI FreeSid(PSID pSid)
{
    adv_free(pSid);
    return NULL;
}

BOOL WINAPI EqualSid(PSID pSid1, PSID pSid2)
{
    if (!IsValidSid(pSid1) || !IsValidSid(pSid2))
        return FALSE;
    DWORD l = sid_len(pSid1);
    return l == sid_len(pSid2) && !memcmp(pSid1, pSid2, l);
}

BOOL WINAPI EqualPrefixSid(PSID pSid1, PSID pSid2)
{
    SID *a = pSid1, *b = pSid2;
    if (!IsValidSid(a) || !IsValidSid(b) || a->SubAuthorityCount != b->SubAuthorityCount)
        return FALSE;
    if (!a->SubAuthorityCount)
        return !memcmp(a, b, 8);
    return !memcmp(a, b, 8 + 4 * (a->SubAuthorityCount - 1));
}

BOOL WINAPI CopySid(DWORD nDestinationSidLength, PSID pDestinationSid, PSID pSourceSid)
{
    if (!IsValidSid(pSourceSid)) {
        SetLastError(ERROR_INVALID_SID_);
        return FALSE;
    }
    DWORD l = sid_len(pSourceSid);
    if (nDestinationSidLength < l) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(pDestinationSid, pSourceSid, l);
    return TRUE;
}

PSID_IDENTIFIER_AUTHORITY WINAPI GetSidIdentifierAuthority(PSID pSid) { return &((SID *)pSid)->IdentifierAuthority; }
PUCHAR WINAPI GetSidSubAuthorityCount(PSID pSid) { return &((SID *)pSid)->SubAuthorityCount; }
PDWORD WINAPI GetSidSubAuthority(PSID pSid, DWORD nSubAuthority) { return &((SID *)pSid)->SubAuthority[nSubAuthority]; }

/* the SIDs this system knows by name */
struct known_sid {
    BYTE auth;
    BYTE n;
    DWORD sub[5];
    const char *name, *domain;
    SID_NAME_USE use;
};

static const struct known_sid known[] = {
    { 5, 5, { 21, 1995082495, 950, 1996, 1000 }, NULL, NULL, SidTypeUser },     /* the user: name from the registry */
    { 1, 1, { 0 }, "Everyone", "", SidTypeWellKnownGroup },
    { 2, 1, { 0 }, "LOCAL", "", SidTypeWellKnownGroup },
    { 3, 1, { 0 }, "CREATOR OWNER", "", SidTypeWellKnownGroup },
    { 3, 1, { 1 }, "CREATOR GROUP", "", SidTypeWellKnownGroup },
    { 5, 1, { 4 }, "INTERACTIVE", "INFINITY AUTHORITY", SidTypeWellKnownGroup },
    { 5, 1, { 11 }, "Authenticated Users", "INFINITY AUTHORITY", SidTypeWellKnownGroup },
    { 5, 1, { 18 }, "SYSTEM", "INFINITY AUTHORITY", SidTypeWellKnownGroup },
    { 5, 1, { 19 }, "LOCAL SERVICE", "INFINITY AUTHORITY", SidTypeWellKnownGroup },
    { 5, 1, { 20 }, "NETWORK SERVICE", "INFINITY AUTHORITY", SidTypeWellKnownGroup },
    { 5, 2, { 32, 544 }, "Administrators", "BUILTIN", SidTypeAlias },
    { 5, 2, { 32, 545 }, "Users", "BUILTIN", SidTypeAlias },
    { 5, 2, { 32, 546 }, "Guests", "BUILTIN", SidTypeAlias },
    { 16, 1, { 12288 }, "High Mandatory Level", "Mandatory Label", SidTypeLabel },
};
#define KS_USER 0
#define KS_EVERYONE 1
#define KS_INTERACTIVE 5
#define KS_AUTH_USERS 6
#define KS_ADMINS 10
#define KS_USERS 11
#define KS_HIGH_IL 13

static DWORD make_sid(const struct known_sid *k, void *out)
{
    SID *s = out;
    s->Revision = SID_REVISION;
    s->SubAuthorityCount = k->n;
    memset(&s->IdentifierAuthority, 0, 6);
    s->IdentifierAuthority.Value[5] = k->auth;
    for (int i = 0; i < k->n; i++)
        s->SubAuthority[i] = k->sub[i];
    return 8 + 4 * k->n;
}

static int find_known(const SID *s)
{
    BYTE buf[MAXSID];
    for (u32 i = 0; i < sizeof known / sizeof known[0]; i++) {
        DWORD l = make_sid(&known[i], buf);
        if (l == sid_len(s) && !memcmp(buf, s, l))
            return (int)i;
    }
    return -1;
}

static void known_names(int i, const char **name, const char **domain, char *ubuf, char *dbuf)
{
    if (i == KS_USER) {
        user_name(ubuf, 64);
        DWORD n = 32;
        if (!GetComputerNameA(dbuf, &n))
            adv_strncpy0(dbuf, "INFINITY95", 32);
        *name = ubuf;
        *domain = dbuf;
    } else {
        *name = known[i].name;
        *domain = known[i].domain;
    }
}

static BOOL put_str(const char *s, LPSTR out, LPDWORD cch, BOOL *fits)
{
    DWORD l = adv_strlen(s);
    if (!out || *cch < l + 1) {
        *cch = l + 1;
        *fits = FALSE;
        return FALSE;
    }
    memcpy(out, s, l + 1);
    *cch = l;
    return TRUE;
}

BOOL WINAPI LookupAccountSidA(LPCSTR lpSystemName, PSID Sid, LPSTR Name, LPDWORD cchName, LPSTR ReferencedDomainName,
                              LPDWORD cchReferencedDomainName, PSID_NAME_USE peUse)
{
    if (!IsValidSid(Sid) || !cchName || !cchReferencedDomainName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int i = find_known(Sid);
    if (i < 0) {
        SetLastError(ERROR_NONE_MAPPED_);
        return FALSE;
    }
    char ub[64], db[32];
    const char *name, *domain;
    known_names(i, &name, &domain, ub, db);
    BOOL fits = TRUE;
    DWORD nn = *cchName, dn = *cchReferencedDomainName;
    put_str(name, Name, &nn, &fits);
    put_str(domain, ReferencedDomainName, &dn, &fits);
    if (!fits) {
        /* report both sizes needed */
        *cchName = adv_strlen(name) + 1;
        *cchReferencedDomainName = adv_strlen(domain) + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    *cchName = nn;
    *cchReferencedDomainName = dn;
    if (peUse)
        *peUse = known[i].use;
    return TRUE;
}

BOOL WINAPI LookupAccountSidW(LPCWSTR lpSystemName, PSID Sid, LPWSTR Name, LPDWORD cchName,
                              LPWSTR ReferencedDomainName, LPDWORD cchReferencedDomainName, PSID_NAME_USE peUse)
{
    if (!cchName || !cchReferencedDomainName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char n[64], d[64];
    DWORD nn = sizeof n, dn = sizeof d;
    if (!LookupAccountSidA(NULL, Sid, n, &nn, d, &dn, peUse))
        return FALSE;
    if (!Name || *cchName < nn + 1 || !ReferencedDomainName || *cchReferencedDomainName < dn + 1) {
        *cchName = nn + 1;
        *cchReferencedDomainName = dn + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    adv_a2w_buf(n, nn + 1, Name, *cchName);
    adv_a2w_buf(d, dn + 1, ReferencedDomainName, *cchReferencedDomainName);
    *cchName = nn;
    *cchReferencedDomainName = dn;
    return TRUE;
}

BOOL WINAPI LookupAccountNameA(LPCSTR lpSystemName, LPCSTR lpAccountName, PSID Sid, LPDWORD cbSid,
                               LPSTR ReferencedDomainName, LPDWORD cchReferencedDomainName, PSID_NAME_USE peUse)
{
    if (!lpAccountName || !cbSid || !cchReferencedDomainName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    const char *acct = lpAccountName, *bs = NULL;
    for (const char *p = acct; *p; p++)
        if (*p == '\\')
            bs = p;
    char want_domain[64] = "";
    if (bs) {
        int l = bs - acct;
        if (l > 63)
            l = 63;
        memcpy(want_domain, acct, l);
        want_domain[l] = 0;
        acct = bs + 1;
    }
    for (u32 i = 0; i < sizeof known / sizeof known[0]; i++) {
        char ub[64], db[32];
        const char *name, *domain;
        known_names(i, &name, &domain, ub, db);
        if (adv_stricmp(name, acct) || (bs && adv_stricmp(domain, want_domain)))
            continue;
        BYTE sid[MAXSID];
        DWORD sl = make_sid(&known[i], sid), dl = adv_strlen(domain);
        if (!Sid || *cbSid < sl || !ReferencedDomainName || *cchReferencedDomainName < dl + 1) {
            *cbSid = sl;
            *cchReferencedDomainName = dl + 1;
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        memcpy(Sid, sid, sl);
        *cbSid = sl;
        memcpy(ReferencedDomainName, domain, dl + 1);
        *cchReferencedDomainName = dl;
        if (peUse)
            *peUse = known[i].use;
        return TRUE;
    }
    SetLastError(ERROR_NONE_MAPPED_);
    return FALSE;
}

BOOL WINAPI LookupAccountNameW(LPCWSTR lpSystemName, LPCWSTR lpAccountName, PSID Sid, LPDWORD cbSid,
                               LPWSTR ReferencedDomainName, LPDWORD cchReferencedDomainName, PSID_NAME_USE peUse)
{
    if (!lpAccountName || !cchReferencedDomainName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char *a = adv_w2a(lpAccountName);
    char d[64];
    DWORD dn = sizeof d;
    BOOL ok = a && LookupAccountNameA(NULL, a, Sid, cbSid, d, &dn, peUse);
    adv_free(a);
    if (!ok) {
        if (GetLastError() == ERROR_INSUFFICIENT_BUFFER)
            *cchReferencedDomainName = dn;
        return FALSE;
    }
    if (!ReferencedDomainName || *cchReferencedDomainName < dn + 1) {
        *cchReferencedDomainName = dn + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    adv_a2w_buf(d, dn + 1, ReferencedDomainName, *cchReferencedDomainName);
    *cchReferencedDomainName = dn;
    return TRUE;
}

/* S-1-5-32-544 style text */
static int sid_to_text(const SID *s, char *out, int n)
{
    u64 auth = 0;
    for (int i = 0; i < 6; i++)
        auth = (auth << 8) | s->IdentifierAuthority.Value[i];
    int l = rtl_snprintf(out, n, "S-%u-%u", s->Revision, (u32)auth);
    for (int i = 0; i < s->SubAuthorityCount && l < n; i++)
        l += rtl_snprintf(out + l, n - l, "-%u", s->SubAuthority[i]);
    return l;
}

BOOL WINAPI ConvertSidToStringSidA(PSID Sid, LPSTR *StringSid)
{
    if (!IsValidSid(Sid) || !StringSid) {
        SetLastError(ERROR_INVALID_SID_);
        return FALSE;
    }
    char buf[192];
    int l = sid_to_text(Sid, buf, sizeof buf);
    char *out = LocalAlloc(LMEM_FIXED, l + 1);
    if (!out)
        return FALSE;
    memcpy(out, buf, l + 1);
    *StringSid = out;
    return TRUE;
}

BOOL WINAPI ConvertSidToStringSidW(PSID Sid, LPWSTR *StringSid)
{
    if (!IsValidSid(Sid) || !StringSid) {
        SetLastError(ERROR_INVALID_SID_);
        return FALSE;
    }
    char buf[192];
    int l = sid_to_text(Sid, buf, sizeof buf);
    WCHAR *out = LocalAlloc(LMEM_FIXED, (l + 1) * 2);
    if (!out)
        return FALSE;
    adv_a2w_buf(buf, l + 1, out, l + 1);
    *StringSid = out;
    return TRUE;
}

static DWORD parse_num(const char **pp, int *ok)
{
    const char *p = *pp;
    DWORD v = 0;
    int any = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p++ - '0');
        any = 1;
    }
    *ok = any;
    *pp = p;
    return v;
}

BOOL WINAPI ConvertStringSidToSidA(LPCSTR StringSid, PSID *Sid)
{
    static const struct { const char *abbr; int idx; } abbrs[] = {
        { "WD", KS_EVERYONE }, { "BA", KS_ADMINS }, { "BU", KS_USERS }, { "IU", KS_INTERACTIVE },
        { "AU", KS_AUTH_USERS }, { "SY", 7 }, { "LS", 8 }, { "NS", 9 }, { "BG", 12 }, { "CO", 3 }, { "CG", 4 },
        { "HI", KS_HIGH_IL },
    };
    if (!StringSid || !Sid) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    BYTE buf[MAXSID];
    SID *s = (SID *)buf;
    int done = 0;
    for (u32 i = 0; i < sizeof abbrs / sizeof abbrs[0]; i++)
        if (!adv_stricmp(StringSid, abbrs[i].abbr)) {
            make_sid(&known[abbrs[i].idx], buf);
            done = 1;
        }
    if (!done) {
        const char *p = StringSid;
        int ok;
        if ((p[0] != 'S' && p[0] != 's') || p[1] != '-')
            goto bad;
        p += 2;
        DWORD rev = parse_num(&p, &ok);
        if (!ok || rev != 1 || *p++ != '-')
            goto bad;
        DWORD auth = parse_num(&p, &ok);
        if (!ok)
            goto bad;
        memset(buf, 0, sizeof buf);
        s->Revision = 1;
        s->IdentifierAuthority.Value[2] = (BYTE)(auth >> 24);
        s->IdentifierAuthority.Value[3] = (BYTE)(auth >> 16);
        s->IdentifierAuthority.Value[4] = (BYTE)(auth >> 8);
        s->IdentifierAuthority.Value[5] = (BYTE)auth;
        while (*p == '-') {
            p++;
            if (s->SubAuthorityCount >= SID_MAX_SUB_AUTHORITIES)
                goto bad;
            s->SubAuthority[s->SubAuthorityCount++] = parse_num(&p, &ok);
            if (!ok)
                goto bad;
        }
        if (*p)
            goto bad;
    }
    DWORD l = sid_len(s);
    void *out = LocalAlloc(LMEM_FIXED, l);
    if (!out)
        return FALSE;
    memcpy(out, buf, l);
    *Sid = out;
    return TRUE;
bad:
    SetLastError(ERROR_INVALID_SID_);
    return FALSE;
}

BOOL WINAPI ConvertStringSidToSidW(LPCWSTR StringSid, PSID *Sid)
{
    char *a = adv_w2a(StringSid);
    BOOL ok = a && ConvertStringSidToSidA(a, Sid);
    adv_free(a);
    return ok;
}

/* ------------------------------------------------------------------ privileges */
static const char *const privs[] = {
    NULL, NULL, "SeCreateTokenPrivilege", "SeAssignPrimaryTokenPrivilege", "SeLockMemoryPrivilege",
    "SeIncreaseQuotaPrivilege", "SeMachineAccountPrivilege", "SeTcbPrivilege", "SeSecurityPrivilege",
    "SeTakeOwnershipPrivilege", "SeLoadDriverPrivilege", "SeSystemProfilePrivilege", "SeSystemtimePrivilege",
    "SeProfileSingleProcessPrivilege", "SeIncreaseBasePriorityPrivilege", "SeCreatePagefilePrivilege",
    "SeCreatePermanentPrivilege", "SeBackupPrivilege", "SeRestorePrivilege", "SeShutdownPrivilege",
    "SeDebugPrivilege", "SeAuditPrivilege", "SeSystemEnvironmentPrivilege", "SeChangeNotifyPrivilege",
    "SeRemoteShutdownPrivilege", "SeUndockPrivilege", "SeSyncAgentPrivilege", "SeEnableDelegationPrivilege",
    "SeManageVolumePrivilege", "SeImpersonatePrivilege", "SeCreateGlobalPrivilege",
};
#define NPRIVS ((int)(sizeof privs / sizeof privs[0]))

BOOL WINAPI LookupPrivilegeValueA(LPCSTR lpSystemName, LPCSTR lpName, PLUID lpLuid)
{
    if (!lpName || !lpLuid) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    for (int i = 2; i < NPRIVS; i++)
        if (!adv_stricmp(privs[i], lpName)) {
            lpLuid->LowPart = i;
            lpLuid->HighPart = 0;
            return TRUE;
        }
    SetLastError(ERROR_NO_SUCH_PRIVILEGE_);
    return FALSE;
}

BOOL WINAPI LookupPrivilegeValueW(LPCWSTR lpSystemName, LPCWSTR lpName, PLUID lpLuid)
{
    char *a = adv_w2a(lpName);
    BOOL ok = LookupPrivilegeValueA(NULL, a, lpLuid);
    adv_free(a);
    return ok;
}

BOOL WINAPI LookupPrivilegeNameA(LPCSTR lpSystemName, PLUID lpLuid, LPSTR lpName, LPDWORD cchName)
{
    if (!lpLuid || !cchName || lpLuid->HighPart || lpLuid->LowPart < 2 || (int)lpLuid->LowPart >= NPRIVS) {
        SetLastError(ERROR_NO_SUCH_PRIVILEGE_);
        return FALSE;
    }
    const char *n = privs[lpLuid->LowPart];
    DWORD l = adv_strlen(n);
    if (!lpName || *cchName < l + 1) {
        *cchName = l + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(lpName, n, l + 1);
    *cchName = l;
    return TRUE;
}

BOOL WINAPI LookupPrivilegeNameW(LPCWSTR lpSystemName, PLUID lpLuid, LPWSTR lpName, LPDWORD cchName)
{
    char n[64];
    DWORD l = sizeof n;
    if (!cchName || !LookupPrivilegeNameA(NULL, lpLuid, n, &l))
        return FALSE;
    if (!lpName || *cchName < l + 1) {
        *cchName = l + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    adv_a2w_buf(n, l + 1, lpName, *cchName);
    *cchName = l;
    return TRUE;
}

BOOL WINAPI LookupPrivilegeDisplayNameA(LPCSTR lpSystemName, LPCSTR lpName, LPSTR lpDisplayName,
                                        LPDWORD cchDisplayName, LPDWORD lpLanguageId)
{
    LUID l;
    if (!LookupPrivilegeValueA(NULL, lpName, &l) || !cchDisplayName)
        return FALSE;
    DWORD n = adv_strlen(lpName);
    if (!lpDisplayName || *cchDisplayName < n + 1) {
        *cchDisplayName = n + 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(lpDisplayName, lpName, n + 1);
    *cchDisplayName = n;
    if (lpLanguageId)
        *lpLanguageId = 0x0409;
    return TRUE;
}

/* ------------------------------------------------------------------ tokens */
/* a token is an ordinary kernel event object, so CloseHandle works on it */
static HANDLE new_token(void)
{
    return CreateEventA(NULL, TRUE, FALSE, NULL);
}

static LONG impersonating;

BOOL WINAPI OpenProcessToken(HANDLE ProcessHandle, DWORD DesiredAccess, PHANDLE TokenHandle)
{
    if (!TokenHandle) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *TokenHandle = new_token();
    return *TokenHandle != NULL;
}

BOOL WINAPI OpenThreadToken(HANDLE ThreadHandle, DWORD DesiredAccess, BOOL OpenAsSelf, PHANDLE TokenHandle)
{
    if (!TokenHandle) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!impersonating) {
        *TokenHandle = NULL;
        SetLastError(ERROR_NO_TOKEN_);
        return FALSE;
    }
    *TokenHandle = new_token();
    return *TokenHandle != NULL;
}

BOOL WINAPI DuplicateToken(HANDLE ExistingTokenHandle, SECURITY_IMPERSONATION_LEVEL ImpersonationLevel,
                           PHANDLE DuplicateTokenHandle)
{
    return OpenProcessToken(NULL, 0, DuplicateTokenHandle);
}

BOOL WINAPI DuplicateTokenEx(HANDLE hExistingToken, DWORD dwDesiredAccess, LPSECURITY_ATTRIBUTES lpTokenAttributes,
                             SECURITY_IMPERSONATION_LEVEL ImpersonationLevel, TOKEN_TYPE TokenType,
                             PHANDLE phNewToken)
{
    return OpenProcessToken(NULL, 0, phNewToken);
}

BOOL WINAPI ImpersonateSelf(SECURITY_IMPERSONATION_LEVEL ImpersonationLevel)
{
    impersonating = 1;
    return TRUE;
}

BOOL WINAPI RevertToSelf(void)
{
    impersonating = 0;
    return TRUE;
}

BOOL WINAPI ImpersonateLoggedOnUser(HANDLE hToken)
{
    impersonating = 1;
    return TRUE;
}

BOOL WINAPI ImpersonateAnonymousToken(HANDLE ThreadHandle) { return TRUE; }

BOOL WINAPI SetThreadToken(PHANDLE Thread, HANDLE Token)
{
    impersonating = Token != NULL;
    return TRUE;
}

BOOL WINAPI AdjustTokenPrivileges(HANDLE TokenHandle, BOOL DisableAllPrivileges, PTOKEN_PRIVILEGES NewState,
                                  DWORD BufferLength, PTOKEN_PRIVILEGES PreviousState, PDWORD ReturnLength)
{
    DWORD n = NewState ? NewState->PrivilegeCount : 0;
    DWORD need = sizeof(DWORD) + n * sizeof(LUID_AND_ATTRIBUTES);
    if (PreviousState) {
        if (BufferLength < need) {
            if (ReturnLength)
                *ReturnLength = need;
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        PreviousState->PrivilegeCount = n;
        for (DWORD i = 0; i < n; i++) {
            PreviousState->Privileges[i].Luid = NewState->Privileges[i].Luid;
            PreviousState->Privileges[i].Attributes = SE_PRIVILEGE_ENABLED;
        }
    }
    if (ReturnLength)
        *ReturnLength = PreviousState ? need : 0;
    SetLastError(ERROR_SUCCESS);    /* callers test for ERROR_NOT_ALL_ASSIGNED */
    return TRUE;
}

BOOL WINAPI PrivilegeCheck(HANDLE ClientToken, PPRIVILEGE_SET RequiredPrivileges, LPBOOL pfResult)
{
    if (pfResult)
        *pfResult = TRUE;
    return TRUE;
}

BOOL WINAPI SetTokenInformation(HANDLE TokenHandle, TOKEN_INFORMATION_CLASS TokenInformationClass,
                                LPVOID TokenInformation, DWORD TokenInformationLength)
{
    return TRUE;
}

/* token information blocks are laid out as Windows lays them out: the fixed
 * part first, then the SIDs it points to, all inside the caller's buffer */
static BOOL token_out(void *tmp, DWORD len, LPVOID out, DWORD cap, PDWORD ret)
{
    if (ret)
        *ret = len;
    if (!out || cap < len) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(out, tmp, len);
    return TRUE;
}

/* rebase pointers that were computed against tmp onto the caller's buffer */
#define REBASE(p, tmp, out) ((void *)((BYTE *)(out) + ((BYTE *)(p) - (BYTE *)(tmp))))

BOOL WINAPI GetTokenInformation(HANDLE TokenHandle, TOKEN_INFORMATION_CLASS TokenInformationClass,
                                LPVOID TokenInformation, DWORD TokenInformationLength, PDWORD ReturnLength)
{
    BYTE tmp[1024];
    memset(tmp, 0, sizeof tmp);
    BYTE *out = TokenInformation;
    DWORD len = 0;
    if (!TokenHandle) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    switch ((int)TokenInformationClass) {
    case TokenUser:
    case TokenOwner:
    case TokenPrimaryGroup: {
        /* all three are one pointer followed by a SID */
        DWORD sl = make_sid(&known[TokenInformationClass == TokenPrimaryGroup ? KS_USERS : KS_USER], tmp + 8);
        len = 8 + sl;
        if (TokenInformationLength >= len && out)
            *(void **)tmp = out + 8;
        if (TokenInformationClass == TokenUser)
            ((TOKEN_USER *)tmp)->User.Attributes = 0;
        break;
    }
    case TokenGroups: {
        static const int groups[] = { KS_EVERYONE, KS_USERS, KS_ADMINS, KS_INTERACTIVE, KS_AUTH_USERS };
        const int ng = sizeof groups / sizeof groups[0];
        TOKEN_GROUPS *tg = (TOKEN_GROUPS *)tmp;
        tg->GroupCount = ng;
        DWORD off = sizeof(DWORD) + ng * sizeof(SID_AND_ATTRIBUTES);
        for (int i = 0; i < ng; i++) {
            DWORD sl = make_sid(&known[groups[i]], tmp + off);
            tg->Groups[i].Sid = out + off;
            tg->Groups[i].Attributes = SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED;
            off += sl;
        }
        len = off;
        break;
    }
    case TokenPrivileges: {
        TOKEN_PRIVILEGES *tp = (TOKEN_PRIVILEGES *)tmp;
        tp->PrivilegeCount = NPRIVS - 2;
        for (int i = 2; i < NPRIVS; i++) {
            tp->Privileges[i - 2].Luid.LowPart = i;
            tp->Privileges[i - 2].Luid.HighPart = 0;
            tp->Privileges[i - 2].Attributes = SE_PRIVILEGE_ENABLED | SE_PRIVILEGE_ENABLED_BY_DEFAULT;
        }
        len = sizeof(DWORD) + (NPRIVS - 2) * sizeof(LUID_AND_ATTRIBUTES);
        break;
    }
    case TokenDefaultDacl:
        len = sizeof(TOKEN_DEFAULT_DACL);       /* a NULL DACL: no restrictions */
        break;
    case TokenSource: {
        TOKEN_SOURCE *ts = (TOKEN_SOURCE *)tmp;
        memcpy(ts->SourceName, "Infinity", 8);
        ts->SourceIdentifier.LowPart = 995;
        len = sizeof(TOKEN_SOURCE);
        break;
    }
    case TokenType:
        *(DWORD *)tmp = impersonating ? TokenImpersonation : TokenPrimary;
        len = 4;
        break;
    case TokenImpersonationLevel:
        *(DWORD *)tmp = SecurityImpersonation;
        len = 4;
        break;
    case TokenStatistics: {
        TOKEN_STATISTICS *st = (TOKEN_STATISTICS *)tmp;
        st->TokenId.LowPart = 1000;
        st->AuthenticationId.LowPart = 999;
        st->TokenType = TokenPrimary;
        st->ImpersonationLevel = SecurityImpersonation;
        st->GroupCount = 5;
        st->PrivilegeCount = NPRIVS - 2;
        len = sizeof(TOKEN_STATISTICS);
        break;
    }
    case 12:    /* TokenSessionId */
        len = 4;
        break;
    case 18:    /* TokenElevationType: TokenElevationTypeDefault */
        *(DWORD *)tmp = 1;
        len = 4;
        break;
    case 20:    /* TokenElevation: elevated */
        *(DWORD *)tmp = 1;
        len = 4;
        break;
    case 25: {  /* TokenIntegrityLevel: TOKEN_MANDATORY_LABEL */
        DWORD sl = make_sid(&known[KS_HIGH_IL], tmp + 8);
        *(void **)tmp = out + 8;
        ((DWORD *)tmp)[1] = SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED;
        len = 8 + sl;
        break;
    }
    default:
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return token_out(tmp, len, TokenInformation, TokenInformationLength, ReturnLength);
}

BOOL WINAPI CheckTokenMembership(HANDLE TokenHandle, PSID SidToCheck, PBOOL IsMember)
{
    if (!IsMember || !IsValidSid(SidToCheck)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int i = find_known(SidToCheck);
    *IsMember = i == KS_USER || i == KS_EVERYONE || i == KS_USERS || i == KS_ADMINS || i == KS_INTERACTIVE ||
                i == KS_AUTH_USERS || i == 2 /* LOCAL */;
    return TRUE;
}

BOOL WINAPI AccessCheck(PSECURITY_DESCRIPTOR pSecurityDescriptor, HANDLE ClientToken, DWORD DesiredAccess,
                        PGENERIC_MAPPING GenericMapping, PPRIVILEGE_SET PrivilegeSet, LPDWORD PrivilegeSetLength,
                        LPDWORD GrantedAccess, LPBOOL AccessStatus)
{
    DWORD a = DesiredAccess;
    if (GenericMapping)
        MapGenericMask(&a, GenericMapping);
    if (GrantedAccess)
        *GrantedAccess = a;
    if (AccessStatus)
        *AccessStatus = TRUE;
    if (PrivilegeSetLength && PrivilegeSet && *PrivilegeSetLength >= sizeof(PRIVILEGE_SET)) {
        PrivilegeSet->PrivilegeCount = 0;
        PrivilegeSet->Control = 0;
    }
    return TRUE;
}

VOID WINAPI MapGenericMask(PDWORD AccessMask, PGENERIC_MAPPING GenericMapping)
{
    DWORD m = *AccessMask;
    if (m & GENERIC_READ) m |= GenericMapping->GenericRead;
    if (m & GENERIC_WRITE) m |= GenericMapping->GenericWrite;
    if (m & GENERIC_EXECUTE) m |= GenericMapping->GenericExecute;
    if (m & GENERIC_ALL) m |= GenericMapping->GenericAll;
    *AccessMask = m & ~(GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE | GENERIC_ALL);
}

BOOL WINAPI AreAllAccessesGranted(DWORD GrantedAccess, DWORD DesiredAccess)
{
    return (GrantedAccess & DesiredAccess) == DesiredAccess;
}

BOOL WINAPI AreAnyAccessesGranted(DWORD GrantedAccess, DWORD DesiredAccess) { return (GrantedAccess & DesiredAccess) != 0; }

/* ------------------------------------------------------------------ ACLs */
BOOL WINAPI InitializeAcl(PACL pAcl, DWORD nAclLength, DWORD dwAclRevision)
{
    if (!pAcl || nAclLength < sizeof(ACL) || nAclLength > 0xFFFF ||
        (dwAclRevision != ACL_REVISION && dwAclRevision != ACL_REVISION_DS)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    pAcl->AclRevision = (BYTE)dwAclRevision;
    pAcl->Sbz1 = 0;
    pAcl->AclSize = (WORD)(nAclLength & ~3u);
    pAcl->AceCount = 0;
    pAcl->Sbz2 = 0;
    return TRUE;
}

static BYTE *ace_at(PACL acl, DWORD idx)
{
    BYTE *p = (BYTE *)(acl + 1);
    for (DWORD i = 0; i < idx; i++)
        p += ((ACE_HEADER *)p)->AceSize;
    return p;
}

static DWORD acl_used(PACL acl) { return ace_at(acl, acl->AceCount) - (BYTE *)acl; }

BOOL WINAPI IsValidAcl(PACL pAcl)
{
    if (!pAcl || pAcl->AclSize < sizeof(ACL) || (pAcl->AclRevision < ACL_REVISION2 || pAcl->AclRevision > ACL_REVISION4))
        return FALSE;
    BYTE *p = (BYTE *)(pAcl + 1), *end = (BYTE *)pAcl + pAcl->AclSize;
    for (DWORD i = 0; i < pAcl->AceCount; i++) {
        if (p + sizeof(ACE_HEADER) > end)
            return FALSE;
        WORD s = ((ACE_HEADER *)p)->AceSize;
        if (s < sizeof(ACE_HEADER) || p + s > end)
            return FALSE;
        p += s;
    }
    return TRUE;
}

static BOOL add_ace(PACL acl, BYTE type, BYTE flags, DWORD mask, PSID sid)
{
    if (!acl || !IsValidSid(sid)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DWORD sl = sid_len(sid), size = sizeof(ACE_HEADER) + 4 + sl;
    DWORD used = acl_used(acl);
    if (used + size > acl->AclSize) {
        SetLastError(ERROR_ALLOTTED_SPACE_EXCEEDED_);
        return FALSE;
    }
    BYTE *p = (BYTE *)acl + used;
    ACE_HEADER *h = (ACE_HEADER *)p;
    h->AceType = type;
    h->AceFlags = flags;
    h->AceSize = (WORD)size;
    *(DWORD *)(p + 4) = mask;
    memcpy(p + 8, sid, sl);
    acl->AceCount++;
    return TRUE;
}

BOOL WINAPI AddAccessAllowedAce(PACL pAcl, DWORD dwAceRevision, DWORD AccessMask, PSID pSid)
{
    return add_ace(pAcl, ACCESS_ALLOWED_ACE_TYPE, 0, AccessMask, pSid);
}

BOOL WINAPI AddAccessAllowedAceEx(PACL pAcl, DWORD dwAceRevision, DWORD AceFlags, DWORD AccessMask, PSID pSid)
{
    return add_ace(pAcl, ACCESS_ALLOWED_ACE_TYPE, (BYTE)AceFlags, AccessMask, pSid);
}

BOOL WINAPI AddAccessDeniedAce(PACL pAcl, DWORD dwAceRevision, DWORD AccessMask, PSID pSid)
{
    return add_ace(pAcl, ACCESS_DENIED_ACE_TYPE, 0, AccessMask, pSid);
}

BOOL WINAPI AddAccessDeniedAceEx(PACL pAcl, DWORD dwAceRevision, DWORD AceFlags, DWORD AccessMask, PSID pSid)
{
    return add_ace(pAcl, ACCESS_DENIED_ACE_TYPE, (BYTE)AceFlags, AccessMask, pSid);
}

BOOL WINAPI AddAuditAccessAce(PACL pAcl, DWORD dwAceRevision, DWORD dwAccessMask, PSID pSid, BOOL bAuditSuccess,
                              BOOL bAuditFailure)
{
    BYTE f = (bAuditSuccess ? SUCCESSFUL_ACCESS_ACE_FLAG : 0) | (bAuditFailure ? FAILED_ACCESS_ACE_FLAG : 0);
    return add_ace(pAcl, SYSTEM_AUDIT_ACE_TYPE, f, dwAccessMask, pSid);
}

BOOL WINAPI AddAce(PACL pAcl, DWORD dwAceRevision, DWORD dwStartingAceIndex, LPVOID pAceList, DWORD nAceListLength)
{
    if (!pAcl || !pAceList) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DWORD used = acl_used(pAcl);
    if (used + nAceListLength > pAcl->AclSize) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    DWORD count = 0;
    for (BYTE *p = pAceList; p < (BYTE *)pAceList + nAceListLength; p += ((ACE_HEADER *)p)->AceSize) {
        if (((ACE_HEADER *)p)->AceSize < sizeof(ACE_HEADER))
            break;
        count++;
    }
    DWORD idx = dwStartingAceIndex > pAcl->AceCount ? pAcl->AceCount : dwStartingAceIndex;
    BYTE *at = ace_at(pAcl, idx);
    memmove(at + nAceListLength, at, (BYTE *)pAcl + used - at);
    memcpy(at, pAceList, nAceListLength);
    pAcl->AceCount += count;
    return TRUE;
}

BOOL WINAPI GetAce(PACL pAcl, DWORD dwAceIndex, LPVOID *pAce)
{
    if (!pAcl || !pAce || dwAceIndex >= pAcl->AceCount) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *pAce = ace_at(pAcl, dwAceIndex);
    return TRUE;
}

BOOL WINAPI DeleteAce(PACL pAcl, DWORD dwAceIndex)
{
    if (!pAcl || dwAceIndex >= pAcl->AceCount) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    BYTE *at = ace_at(pAcl, dwAceIndex);
    WORD s = ((ACE_HEADER *)at)->AceSize;
    DWORD used = acl_used(pAcl);
    memmove(at, at + s, (BYTE *)pAcl + used - at - s);
    pAcl->AceCount--;
    return TRUE;
}

BOOL WINAPI GetAclInformation(PACL pAcl, LPVOID pAclInformation, DWORD nAclInformationLength,
                              ACL_INFORMATION_CLASS dwAclInformationClass)
{
    if (!pAcl || !pAclInformation) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (dwAclInformationClass == AclRevisionInformation && nAclInformationLength >= sizeof(ACL_REVISION_INFORMATION)) {
        ((ACL_REVISION_INFORMATION *)pAclInformation)->AclRevision = pAcl->AclRevision;
        return TRUE;
    }
    if (dwAclInformationClass == AclSizeInformation && nAclInformationLength >= sizeof(ACL_SIZE_INFORMATION)) {
        ACL_SIZE_INFORMATION *si = pAclInformation;
        si->AceCount = pAcl->AceCount;
        si->AclBytesInUse = acl_used(pAcl);
        si->AclBytesFree = pAcl->AclSize - si->AclBytesInUse;
        return TRUE;
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* SetEntriesInAcl: GRANT/SET entries become allowed ACEs, DENY entries
 * denied ACEs; trustees must be given as SIDs or as names we know */
static PSID trustee_sid(TRUSTEE_A *t, BYTE *buf)
{
    if (t->TrusteeForm == TRUSTEE_IS_SID)
        return IsValidSid((PSID)t->ptstrName) ? (PSID)t->ptstrName : NULL;
    if (t->TrusteeForm == TRUSTEE_IS_NAME && t->ptstrName) {
        DWORD sl = MAXSID, dl = 64;
        char dom[64];
        SID_NAME_USE use;
        if (!adv_stricmp(t->ptstrName, "CURRENT_USER")) {
            make_sid(&known[KS_USER], buf);
            return buf;
        }
        if (LookupAccountNameA(NULL, t->ptstrName, buf, &sl, dom, &dl, &use))
            return buf;
    }
    return NULL;
}

DWORD WINAPI SetEntriesInAclA(ULONG cCountOfExplicitEntries, PEXPLICIT_ACCESS_A pListOfExplicitEntries, PACL OldAcl,
                              PACL *NewAcl)
{
    if (!NewAcl)
        return ERROR_INVALID_PARAMETER;
    DWORD size = sizeof(ACL) + (OldAcl ? acl_used(OldAcl) - sizeof(ACL) : 0) +
                 cCountOfExplicitEntries * (sizeof(ACE_HEADER) + 4 + MAXSID);
    PACL acl = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, size);
    if (!acl)
        return ERROR_NOT_ENOUGH_MEMORY;
    InitializeAcl(acl, size, ACL_REVISION);
    for (ULONG i = 0; i < cCountOfExplicitEntries; i++) {
        EXPLICIT_ACCESS_A *e = &pListOfExplicitEntries[i];
        BYTE buf[MAXSID];
        PSID sid = trustee_sid(&e->Trustee, buf);
        if (!sid)
            continue;
        if (e->grfAccessMode == GRANT_ACCESS || e->grfAccessMode == SET_ACCESS)
            add_ace(acl, ACCESS_ALLOWED_ACE_TYPE, (BYTE)e->grfInheritance, e->grfAccessPermissions, sid);
        else if (e->grfAccessMode == DENY_ACCESS)
            add_ace(acl, ACCESS_DENIED_ACE_TYPE, (BYTE)e->grfInheritance, e->grfAccessPermissions, sid);
    }
    if (OldAcl) {
        for (DWORD i = 0; i < OldAcl->AceCount; i++) {
            BYTE *a = ace_at(OldAcl, i);
            AddAce(acl, ACL_REVISION, MAXDWORD, a, ((ACE_HEADER *)a)->AceSize);
        }
    }
    *NewAcl = acl;
    return ERROR_SUCCESS;
}

DWORD WINAPI SetEntriesInAclW(ULONG cCountOfExplicitEntries, PEXPLICIT_ACCESS_W pListOfExplicitEntries, PACL OldAcl,
                              PACL *NewAcl)
{
    EXPLICIT_ACCESS_A *a = adv_zalloc(sizeof *a * (cCountOfExplicitEntries ? cCountOfExplicitEntries : 1));
    char **names = adv_zalloc(sizeof(char *) * (cCountOfExplicitEntries ? cCountOfExplicitEntries : 1));
    if (!a || !names) {
        adv_free(a);
        adv_free(names);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    for (ULONG i = 0; i < cCountOfExplicitEntries; i++) {
        EXPLICIT_ACCESS_W *w = &pListOfExplicitEntries[i];
        a[i].grfAccessPermissions = w->grfAccessPermissions;
        a[i].grfAccessMode = w->grfAccessMode;
        a[i].grfInheritance = w->grfInheritance;
        a[i].Trustee.TrusteeForm = w->Trustee.TrusteeForm;
        a[i].Trustee.TrusteeType = w->Trustee.TrusteeType;
        if (w->Trustee.TrusteeForm == TRUSTEE_IS_NAME)
            a[i].Trustee.ptstrName = names[i] = adv_w2a(w->Trustee.ptstrName);
        else
            a[i].Trustee.ptstrName = (LPSTR)w->Trustee.ptstrName;
    }
    DWORD r = SetEntriesInAclA(cCountOfExplicitEntries, a, OldAcl, NewAcl);
    for (ULONG i = 0; i < cCountOfExplicitEntries; i++)
        adv_free(names[i]);
    adv_free(names);
    adv_free(a);
    return r;
}

/* ------------------------------------------------------------------ security descriptors */
typedef struct {
    BYTE Revision, Sbz1;
    WORD Control;
    DWORD Owner, Group, Sacl, Dacl;
} SD_REL;

BOOL WINAPI InitializeSecurityDescriptor(PSECURITY_DESCRIPTOR pSecurityDescriptor, DWORD dwRevision)
{
    if (!pSecurityDescriptor || dwRevision != SECURITY_DESCRIPTOR_REVISION) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    memset(pSecurityDescriptor, 0, sizeof(SECURITY_DESCRIPTOR));
    ((SECURITY_DESCRIPTOR *)pSecurityDescriptor)->Revision = SECURITY_DESCRIPTOR_REVISION;
    return TRUE;
}

BOOL WINAPI IsValidSecurityDescriptor(PSECURITY_DESCRIPTOR pSecurityDescriptor)
{
    return pSecurityDescriptor && ((SECURITY_DESCRIPTOR *)pSecurityDescriptor)->Revision == SECURITY_DESCRIPTOR_REVISION;
}

static int sd_rel(PSECURITY_DESCRIPTOR sd) { return (((SECURITY_DESCRIPTOR *)sd)->Control & SE_SELF_RELATIVE) != 0; }

static void *sd_part(PSECURITY_DESCRIPTOR sd, int which)
{
    if (sd_rel(sd)) {
        SD_REL *r = sd;
        DWORD off = which == 0 ? r->Owner : which == 1 ? r->Group : which == 2 ? r->Sacl : r->Dacl;
        return off ? (BYTE *)sd + off : NULL;
    }
    SECURITY_DESCRIPTOR *a = sd;
    return which == 0 ? (void *)a->Owner : which == 1 ? (void *)a->Group : which == 2 ? (void *)a->Sacl
                                                                                       : (void *)a->Dacl;
}

static BOOL sd_set(PSECURITY_DESCRIPTOR sd, int which, void *p)
{
    if (!IsValidSecurityDescriptor(sd) || sd_rel(sd)) {
        SetLastError(ERROR_INVALID_SECURITY_DESCR);
        return FALSE;
    }
    SECURITY_DESCRIPTOR *a = sd;
    if (which == 0) a->Owner = p;
    else if (which == 1) a->Group = p;
    else if (which == 2) a->Sacl = p;
    else a->Dacl = p;
    return TRUE;
}

BOOL WINAPI SetSecurityDescriptorOwner(PSECURITY_DESCRIPTOR pSecurityDescriptor, PSID pOwner, BOOL bOwnerDefaulted)
{
    if (!sd_set(pSecurityDescriptor, 0, pOwner))
        return FALSE;
    SECURITY_DESCRIPTOR *a = pSecurityDescriptor;
    a->Control = (a->Control & ~SE_OWNER_DEFAULTED) | (bOwnerDefaulted ? SE_OWNER_DEFAULTED : 0);
    return TRUE;
}

BOOL WINAPI SetSecurityDescriptorGroup(PSECURITY_DESCRIPTOR pSecurityDescriptor, PSID pGroup, BOOL bGroupDefaulted)
{
    if (!sd_set(pSecurityDescriptor, 1, pGroup))
        return FALSE;
    SECURITY_DESCRIPTOR *a = pSecurityDescriptor;
    a->Control = (a->Control & ~SE_GROUP_DEFAULTED) | (bGroupDefaulted ? SE_GROUP_DEFAULTED : 0);
    return TRUE;
}

BOOL WINAPI SetSecurityDescriptorSacl(PSECURITY_DESCRIPTOR pSecurityDescriptor, BOOL bSaclPresent, PACL pSacl,
                                      BOOL bSaclDefaulted)
{
    if (!sd_set(pSecurityDescriptor, 2, bSaclPresent ? pSacl : NULL))
        return FALSE;
    SECURITY_DESCRIPTOR *a = pSecurityDescriptor;
    a->Control &= ~(SE_SACL_PRESENT | SE_SACL_DEFAULTED);
    if (bSaclPresent)
        a->Control |= SE_SACL_PRESENT | (bSaclDefaulted ? SE_SACL_DEFAULTED : 0);
    return TRUE;
}

BOOL WINAPI SetSecurityDescriptorDacl(PSECURITY_DESCRIPTOR pSecurityDescriptor, BOOL bDaclPresent, PACL pDacl,
                                      BOOL bDaclDefaulted)
{
    if (!sd_set(pSecurityDescriptor, 3, bDaclPresent ? pDacl : NULL))
        return FALSE;
    SECURITY_DESCRIPTOR *a = pSecurityDescriptor;
    a->Control &= ~(SE_DACL_PRESENT | SE_DACL_DEFAULTED);
    if (bDaclPresent)
        a->Control |= SE_DACL_PRESENT | (bDaclDefaulted ? SE_DACL_DEFAULTED : 0);
    return TRUE;
}

BOOL WINAPI GetSecurityDescriptorOwner(PSECURITY_DESCRIPTOR pSecurityDescriptor, PSID *pOwner,
                                       LPBOOL lpbOwnerDefaulted)
{
    if (!IsValidSecurityDescriptor(pSecurityDescriptor) || !pOwner)
        return FALSE;
    *pOwner = sd_part(pSecurityDescriptor, 0);
    if (lpbOwnerDefaulted)
        *lpbOwnerDefaulted = (((SECURITY_DESCRIPTOR *)pSecurityDescriptor)->Control & SE_OWNER_DEFAULTED) != 0;
    return TRUE;
}

BOOL WINAPI GetSecurityDescriptorGroup(PSECURITY_DESCRIPTOR pSecurityDescriptor, PSID *pGroup,
                                       LPBOOL lpbGroupDefaulted)
{
    if (!IsValidSecurityDescriptor(pSecurityDescriptor) || !pGroup)
        return FALSE;
    *pGroup = sd_part(pSecurityDescriptor, 1);
    if (lpbGroupDefaulted)
        *lpbGroupDefaulted = (((SECURITY_DESCRIPTOR *)pSecurityDescriptor)->Control & SE_GROUP_DEFAULTED) != 0;
    return TRUE;
}

BOOL WINAPI GetSecurityDescriptorDacl(PSECURITY_DESCRIPTOR pSecurityDescriptor, LPBOOL lpbDaclPresent, PACL *pDacl,
                                      LPBOOL lpbDaclDefaulted)
{
    if (!IsValidSecurityDescriptor(pSecurityDescriptor) || !lpbDaclPresent || !pDacl)
        return FALSE;
    WORD c = ((SECURITY_DESCRIPTOR *)pSecurityDescriptor)->Control;
    *lpbDaclPresent = (c & SE_DACL_PRESENT) != 0;
    *pDacl = *lpbDaclPresent ? sd_part(pSecurityDescriptor, 3) : NULL;
    if (lpbDaclDefaulted)
        *lpbDaclDefaulted = (c & SE_DACL_DEFAULTED) != 0;
    return TRUE;
}

BOOL WINAPI GetSecurityDescriptorSacl(PSECURITY_DESCRIPTOR pSecurityDescriptor, LPBOOL lpbSaclPresent, PACL *pSacl,
                                      LPBOOL lpbSaclDefaulted)
{
    if (!IsValidSecurityDescriptor(pSecurityDescriptor) || !lpbSaclPresent || !pSacl)
        return FALSE;
    WORD c = ((SECURITY_DESCRIPTOR *)pSecurityDescriptor)->Control;
    *lpbSaclPresent = (c & SE_SACL_PRESENT) != 0;
    *pSacl = *lpbSaclPresent ? sd_part(pSecurityDescriptor, 2) : NULL;
    if (lpbSaclDefaulted)
        *lpbSaclDefaulted = (c & SE_SACL_DEFAULTED) != 0;
    return TRUE;
}

BOOL WINAPI GetSecurityDescriptorControl(PSECURITY_DESCRIPTOR pSecurityDescriptor, PSECURITY_DESCRIPTOR_CONTROL pControl,
                                         LPDWORD lpdwRevision)
{
    if (!IsValidSecurityDescriptor(pSecurityDescriptor) || !pControl || !lpdwRevision)
        return FALSE;
    *pControl = ((SECURITY_DESCRIPTOR *)pSecurityDescriptor)->Control;
    *lpdwRevision = ((SECURITY_DESCRIPTOR *)pSecurityDescriptor)->Revision;
    return TRUE;
}

static DWORD part_len(void *p, int which)
{
    if (!p)
        return 0;
    return which < 2 ? GetLengthSid(p) : ((ACL *)p)->AclSize;
}

DWORD WINAPI GetSecurityDescriptorLength(PSECURITY_DESCRIPTOR pSecurityDescriptor)
{
    if (!IsValidSecurityDescriptor(pSecurityDescriptor))
        return 0;
    DWORD len = sd_rel(pSecurityDescriptor) ? sizeof(SD_REL) : sizeof(SECURITY_DESCRIPTOR);
    if (sd_rel(pSecurityDescriptor)) {
        for (int w = 0; w < 4; w++) {
            void *p = sd_part(pSecurityDescriptor, w);
            if (p) {
                DWORD end = (BYTE *)p - (BYTE *)pSecurityDescriptor + part_len(p, w);
                if (end > len)
                    len = end;
            }
        }
        return len;
    }
    for (int w = 0; w < 4; w++)
        len += part_len(sd_part(pSecurityDescriptor, w), w);
    return len;
}

BOOL WINAPI MakeSelfRelativeSD(PSECURITY_DESCRIPTOR pAbsoluteSecurityDescriptor,
                               PSECURITY_DESCRIPTOR pSelfRelativeSecurityDescriptor, LPDWORD lpdwBufferLength)
{
    if (!IsValidSecurityDescriptor(pAbsoluteSecurityDescriptor) || !lpdwBufferLength ||
        sd_rel(pAbsoluteSecurityDescriptor)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DWORD need = sizeof(SD_REL);
    for (int w = 0; w < 4; w++)
        need += part_len(sd_part(pAbsoluteSecurityDescriptor, w), w);
    if (!pSelfRelativeSecurityDescriptor || *lpdwBufferLength < need) {
        *lpdwBufferLength = need;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    SD_REL *r = pSelfRelativeSecurityDescriptor;
    memset(r, 0, sizeof *r);
    r->Revision = SECURITY_DESCRIPTOR_REVISION;
    r->Control = ((SECURITY_DESCRIPTOR *)pAbsoluteSecurityDescriptor)->Control | SE_SELF_RELATIVE;
    DWORD off = sizeof *r;
    DWORD *slots[4] = { &r->Owner, &r->Group, &r->Sacl, &r->Dacl };
    for (int w = 0; w < 4; w++) {
        void *p = sd_part(pAbsoluteSecurityDescriptor, w);
        DWORD l = part_len(p, w);
        if (p && l) {
            memcpy((BYTE *)r + off, p, l);
            *slots[w] = off;
            off += l;
        }
    }
    *lpdwBufferLength = need;
    return TRUE;
}

/* "owned by the user, group Users, no DACL" as a self-relative descriptor */
static DWORD build_default_sd(BYTE *buf)
{
    SD_REL *r = (SD_REL *)buf;
    memset(r, 0, sizeof *r);
    r->Revision = SECURITY_DESCRIPTOR_REVISION;
    r->Control = SE_SELF_RELATIVE;
    DWORD off = sizeof *r;
    r->Owner = off;
    off += make_sid(&known[KS_USER], buf + off);
    r->Group = off;
    off += make_sid(&known[KS_USERS], buf + off);
    return off;
}

static DWORD sec_info(SECURITY_INFORMATION si, PSID *owner, PSID *group, PACL *dacl, PACL *sacl,
                      PSECURITY_DESCRIPTOR *psd)
{
    BYTE tmp[128];
    DWORD len = build_default_sd(tmp);
    BYTE *sd = LocalAlloc(LMEM_FIXED, len);
    if (!sd)
        return ERROR_NOT_ENOUGH_MEMORY;
    memcpy(sd, tmp, len);
    SD_REL *r = (SD_REL *)sd;
    if (owner) *owner = (si & OWNER_SECURITY_INFORMATION) ? sd + r->Owner : NULL;
    if (group) *group = (si & GROUP_SECURITY_INFORMATION) ? sd + r->Group : NULL;
    if (dacl) *dacl = NULL;
    if (sacl) *sacl = NULL;
    if (psd)
        *psd = sd;
    else if (!owner && !group)
        LocalFree(sd);
    /* without a descriptor to free, a caller asking for the owner keeps the block (as Windows) */
    return ERROR_SUCCESS;
}

DWORD WINAPI GetSecurityInfo(HANDLE handle, SE_OBJECT_TYPE ObjectType, SECURITY_INFORMATION SecurityInfo,
                             PSID *ppsidOwner, PSID *ppsidGroup, PACL *ppDacl, PACL *ppSacl,
                             PSECURITY_DESCRIPTOR *ppSecurityDescriptor)
{
    return sec_info(SecurityInfo, ppsidOwner, ppsidGroup, ppDacl, ppSacl, ppSecurityDescriptor);
}

DWORD WINAPI GetNamedSecurityInfoA(LPCSTR pObjectName, SE_OBJECT_TYPE ObjectType, SECURITY_INFORMATION SecurityInfo,
                                   PSID *ppsidOwner, PSID *ppsidGroup, PACL *ppDacl, PACL *ppSacl,
                                   PSECURITY_DESCRIPTOR *ppSecurityDescriptor)
{
    if (!pObjectName)
        return ERROR_INVALID_PARAMETER;
    if (ObjectType == SE_FILE_OBJECT && GetFileAttributesA(pObjectName) == INVALID_FILE_ATTRIBUTES)
        return GetLastError();
    return sec_info(SecurityInfo, ppsidOwner, ppsidGroup, ppDacl, ppSacl, ppSecurityDescriptor);
}

DWORD WINAPI GetNamedSecurityInfoW(LPCWSTR pObjectName, SE_OBJECT_TYPE ObjectType, SECURITY_INFORMATION SecurityInfo,
                                   PSID *ppsidOwner, PSID *ppsidGroup, PACL *ppDacl, PACL *ppSacl,
                                   PSECURITY_DESCRIPTOR *ppSecurityDescriptor)
{
    char *a = adv_w2a(pObjectName);
    DWORD r = a ? GetNamedSecurityInfoA(a, ObjectType, SecurityInfo, ppsidOwner, ppsidGroup, ppDacl, ppSacl,
                                        ppSecurityDescriptor)
                : ERROR_INVALID_PARAMETER;
    adv_free(a);
    return r;
}

DWORD WINAPI SetSecurityInfo(HANDLE handle, SE_OBJECT_TYPE ObjectType, SECURITY_INFORMATION SecurityInfo,
                             PSID psidOwner, PSID psidGroup, PACL pDacl, PACL pSacl)
{
    return ERROR_SUCCESS;
}

DWORD WINAPI SetNamedSecurityInfoA(LPSTR pObjectName, SE_OBJECT_TYPE ObjectType, SECURITY_INFORMATION SecurityInfo,
                                   PSID psidOwner, PSID psidGroup, PACL pDacl, PACL pSacl)
{
    return ERROR_SUCCESS;
}

DWORD WINAPI SetNamedSecurityInfoW(LPWSTR pObjectName, SE_OBJECT_TYPE ObjectType, SECURITY_INFORMATION SecurityInfo,
                                   PSID psidOwner, PSID psidGroup, PACL pDacl, PACL pSacl)
{
    return ERROR_SUCCESS;
}

BOOL WINAPI GetFileSecurityA(LPCSTR lpFileName, SECURITY_INFORMATION RequestedInformation,
                             PSECURITY_DESCRIPTOR pSecurityDescriptor, DWORD nLength, LPDWORD lpnLengthNeeded)
{
    if (!lpFileName || !lpnLengthNeeded) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (GetFileAttributesA(lpFileName) == INVALID_FILE_ATTRIBUTES)
        return FALSE;
    BYTE tmp[128];
    DWORD len = build_default_sd(tmp);
    *lpnLengthNeeded = len;
    if (!pSecurityDescriptor || nLength < len) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(pSecurityDescriptor, tmp, len);
    return TRUE;
}

BOOL WINAPI GetFileSecurityW(LPCWSTR lpFileName, SECURITY_INFORMATION RequestedInformation,
                             PSECURITY_DESCRIPTOR pSecurityDescriptor, DWORD nLength, LPDWORD lpnLengthNeeded)
{
    char *a = adv_w2a(lpFileName);
    BOOL ok = GetFileSecurityA(a, RequestedInformation, pSecurityDescriptor, nLength, lpnLengthNeeded);
    adv_free(a);
    return ok;
}

BOOL WINAPI SetFileSecurityA(LPCSTR lpFileName, SECURITY_INFORMATION SecurityInformation,
                             PSECURITY_DESCRIPTOR pSecurityDescriptor)
{
    return lpFileName && GetFileAttributesA(lpFileName) != INVALID_FILE_ATTRIBUTES;
}

BOOL WINAPI SetFileSecurityW(LPCWSTR lpFileName, SECURITY_INFORMATION SecurityInformation,
                             PSECURITY_DESCRIPTOR pSecurityDescriptor)
{
    char *a = adv_w2a(lpFileName);
    BOOL ok = SetFileSecurityA(a, SecurityInformation, pSecurityDescriptor);
    adv_free(a);
    return ok;
}

BOOL WINAPI GetKernelObjectSecurity(HANDLE Handle, SECURITY_INFORMATION RequestedInformation,
                                    PSECURITY_DESCRIPTOR pSecurityDescriptor, DWORD nLength, LPDWORD lpnLengthNeeded)
{
    BYTE tmp[128];
    DWORD len = build_default_sd(tmp);
    if (lpnLengthNeeded)
        *lpnLengthNeeded = len;
    if (!pSecurityDescriptor || nLength < len) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(pSecurityDescriptor, tmp, len);
    return TRUE;
}

BOOL WINAPI SetKernelObjectSecurity(HANDLE Handle, SECURITY_INFORMATION SecurityInformation,
                                    PSECURITY_DESCRIPTOR SecurityDescriptor)
{
    return TRUE;
}

BOOL WINAPI AllocateLocallyUniqueId(PLUID Luid)
{
    static LONG next = 0x10000;
    if (!Luid)
        return FALSE;
    Luid->LowPart = (DWORD)InterlockedIncrement(&next);
    Luid->HighPart = 0;
    return TRUE;
}
