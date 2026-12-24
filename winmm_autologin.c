/*
 * winmm.dll  -  MHF auto-login, runs INSIDE mhf.exe (no separate program, nothing to keep open).
 *
 * mhf.exe imports WINMM.dll, so Windows loads this file (placed next to mhf.exe) when the game starts, before the launcher
 * window appears.  It passes every winmm call on to the real system winmm.dll, and starts one small thread that
 *   - waits for the launcher's edit controls (name box, which may be a drop-down, and the password box),
 *   - writes the saved name + password into them, once each (same method as f5_overlay.py; you press Login),
 *   - remembers what you typed: when the launcher closes, the last name + password it showed are saved.
 * It runs in the game's own process, so the game being Administrator does not matter.
 *
 * Config: mhf_autologin.ini next to this dll (created on the first start).  Password is stored encrypted (Windows DPAPI,
 * "dpapi:..."), the same format mhf_autologin.py uses, so both can share the file.  You may type a plain password into the
 * ini once; it is converted the next time a login is saved.  Nothing is logged unless log = 1.
 *
 * Remove the feature: delete winmm.dll from the game folder.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#include <stdarg.h>


/* no C runtime on purpose: only kernel32 / user32 / crypt32, so it loads on any Windows and under Wine */
#define strlen lstrlenA
#define strcpy lstrcpyA
#define strcat lstrcatA
#define strcmp lstrcmpA
#define _stricmp lstrcmpiA
static char *my_strchr(const char *s, int c) { for (; *s; s++) if (*s == (char)c) return (char *)s; return 0; }
static char *my_strrchr(const char *s, int c) { const char *r = 0; for (; *s; s++) if (*s == (char)c) r = s; return (char *)r; }
static int starts(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static char *my_strstr(const char *h, const char *n) { for (; *h; h++) if (starts(h, n)) return (char *)h; return 0; }
static void my_copy(void *d, const void *s, int n) { char *a = d; const char *b = s; while (n-- > 0) *a++ = *b++; }
static int my_atoi(const char *s) { int v = 0, neg = 0; if (*s == '-') { neg = 1; s++; } while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0'; return neg ? -v : v; }
#define snprintf_(b, n, ...) wsprintfA(b, __VA_ARGS__)

#include "winmm_stubs.inc"          /* g_tbl, g_names, NEXP and the exported jump stubs */

static char g_ini[MAX_PATH], g_logf[MAX_PATH];
static int g_log;

/* ------------------------------------------------------------------ small helpers */
static void logf_(const char *fmt, ...)
{
    if (!g_log) return;
    char b[400], t[480];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b, fmt, ap);
    va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    wsprintfA(t, "%02d:%02d:%02d %s\r\n", st.wHour, st.wMinute, st.wSecond, b);
    HANDLE h = CreateFileA(g_logf, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(h, t, (DWORD)strlen(t), &w, NULL); CloseHandle(h); }
}

static void cfg(const char *sec, const char *key, const char *def, char *out, int n)
{
    GetPrivateProfileStringA(sec, key, def, out, n, g_ini);
    for (char *p = out; *p; p++)                                   /* "value ; comment" */
        if (*p == ';' && p > out && (p[-1] == ' ' || p[-1] == '\t')) { *p = 0; break; }
    for (int i = (int)strlen(out); i > 0 && (out[i - 1] == ' ' || out[i - 1] == '\t'); i--) out[i - 1] = 0;
}

static int cfg_flag(const char *key, int def)
{
    char v[32];
    cfg("autologin", key, def ? "true" : "false", v, sizeof v);
    return !(_stricmp(v, "false") == 0 || _stricmp(v, "0") == 0 || _stricmp(v, "no") == 0 || _stricmp(v, "off") == 0 || !*v);
}

static int cfg_num(const char *key, int def)
{
    char v[32], d[32];
    wsprintfA(d, "%d", def);
    cfg("autologin", key, d, v, sizeof v);
    return my_atoi(v);
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64enc(const BYTE *in, int n, char *out)
{
    int o = 0;
    for (int i = 0; i < n; i += 3) {
        unsigned v = in[i] << 16 | (i + 1 < n ? in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = B64[v >> 18 & 63];
        out[o++] = B64[v >> 12 & 63];
        out[o++] = i + 1 < n ? B64[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? B64[v & 63] : '=';
    }
    out[o] = 0;
}

static int b64dec(const char *in, BYTE *out, int max)
{
    int o = 0; unsigned v = 0; int bits = 0;
    for (; *in && *in != '='; in++) {
        const char *p = my_strchr(B64, *in);
        if (!p || !*in) continue;
        v = v << 6 | (unsigned)(p - B64);
        bits += 6;
        if (bits >= 8) { bits -= 8; if (o < max) out[o++] = (BYTE)(v >> bits & 255); }
    }
    return o;
}

/* stored value -> plain UTF-8 text ("dpapi:<base64>", "plain:<base64>", or text typed by hand) */
static int unprotect(const char *s, char *out, int n)
{
    out[0] = 0;
    if (starts(s, "dpapi:")) {
        BYTE raw[2048];
        int len = b64dec(s + 6, raw, sizeof raw);
        DATA_BLOB in = { (DWORD)len, raw }, o = { 0, NULL };
        if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL, 0, &o)) return 0;
        int m = (int)o.cbData < n - 1 ? (int)o.cbData : n - 1;
        my_copy(out, o.pbData, m); out[m] = 0;
        LocalFree(o.pbData);
        return 1;
    }
    if (starts(s, "plain:")) {
        int len = b64dec(s + 6, (BYTE *)out, n - 1);
        out[len] = 0;
        return 1;
    }
    lstrcpynA(out, s, n);
    return 1;
}

static void protect(const char *text, char *out, int n)
{
    DATA_BLOB in = { (DWORD)strlen(text), (BYTE *)text }, o = { 0, NULL };
    if (CryptProtectData(&in, L"mhf_autologin", NULL, NULL, NULL, 0, &o) && o.cbData < 1400 && (int)(o.cbData * 4 / 3 + 12) < n) {
        strcpy(out, "dpapi:");
        b64enc(o.pbData, (int)o.cbData, out + 6);
        LocalFree(o.pbData);
        return;
    }
    strcpy(out, "plain:");
    b64enc((const BYTE *)text, (int)strlen(text), out + 6);
}

static void set_creds(const char *user, const char *pass)
{
    char v[3000];
    protect(pass, v, sizeof v);
    WritePrivateProfileStringA("credentials", "user", user, g_ini);
    WritePrivateProfileStringA("credentials", "password", v, g_ini);
}

static int get_creds(char *user, int un, char *pass, int pn)
{
    char v[3000];
    cfg("credentials", "user", "", user, un);
    cfg("credentials", "password", "", v, sizeof v);
    if (!user[0] || !v[0] || !unprotect(v, pass, pn) || !pass[0]) return 0;
    if (!starts(v, "dpapi:")) set_creds(user, pass);               /* typed by hand in the ini: store it encrypted from now on */
    return 1;
}

static void make_default_ini(void)
{
    if (GetFileAttributesA(g_ini) != INVALID_FILE_ATTRIBUTES) return;
    static const char txt[] ="; mhf_autologin - settings for the winmm.dll that sits next to mhf.exe.  Edit while the game is closed.\r\n"
          "; The password is stored encrypted for your Windows account (you may type a plain one here once).\r\n"
          "[autologin]\r\n"
          "enabled = true\r\n"
          "remember = true\r\n"
          "exe = mhf.exe\r\n"
          "delay = 1\r\n"
          "window_wait = 120\r\n"
          "user_field = 0\r\n"
          "log = false\r\n"
          "[credentials]\r\n"
          "user =\r\n"
          "password =\r\n";
    HANDLE h = CreateFileA(g_ini, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(h, txt, (DWORD)(sizeof txt - 1), &w, NULL); CloseHandle(h); }
}

/* ------------------------------------------------------------------ launcher edit controls (same idea as the overlay) */
typedef struct { HWND h, inner; int pw, top, left, w, ok; char cls[48]; } Ctl;
#define MAXC 24
static Ctl g_c[MAXC];
static int g_nc;

static BOOL CALLBACK enum_child(HWND h, LPARAM lp)
{
    (void)lp;
    char c[64];
    GetClassNameA(h, c, sizeof c);
    char low[64]; int i = 0;
    for (; c[i] && i < 63; i++) low[i] = (char)((c[i] >= 'A' && c[i] <= 'Z') ? c[i] + 32 : c[i]);
    low[i] = 0;
    if ((my_strstr(low, "edit") || my_strstr(low, "textbox")) && g_nc < MAXC) {
        LONG st = GetWindowLongA(h, GWL_STYLE);
        RECT r; GetWindowRect(h, &r);
        HWND par = GetParent(h); char pc[64] = "";
        if (par) GetClassNameA(par, pc, sizeof pc);
        Ctl *k = &g_c[g_nc++];
        k->inner = h;
        k->h = (par && !_stricmp(pc, "ComboBox")) ? par : h;
        k->pw = (st & ES_PASSWORD) != 0;
        k->top = r.top; k->left = r.left; k->w = r.right - r.left;
        k->ok = IsWindowVisible(h) && IsWindowEnabled(h) && !(st & ES_READONLY) && k->w > 20;
        wsprintfA(k->cls, "%s%s", c, k->h != h ? "(in ComboBox)" : "");
    }
    return TRUE;
}

static BOOL CALLBACK enum_top(HWND h, LPARAM lp)
{
    (void)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) EnumChildWindows(h, enum_child, 0);
    return TRUE;
}

static void collect(void)
{
    g_nc = 0;
    EnumWindows(enum_top, 0);
    for (int i = 1; i < g_nc; i++) {                               /* top to bottom, then left to right */
        Ctl t = g_c[i]; int j = i - 1;
        while (j >= 0 && (g_c[j].top > t.top || (g_c[j].top == t.top && g_c[j].left > t.left))) { g_c[j + 1] = g_c[j]; j--; }
        g_c[j + 1] = t;
    }
}

static void pick(int user_field, Ctl **u, Ctl **p)
{
    *u = *p = NULL;
    for (int i = 0; i < g_nc; i++) if (g_c[i].ok && g_c[i].pw) { *p = &g_c[i]; break; }
    if (user_field > 0) { if (user_field <= g_nc) *u = &g_c[user_field - 1]; return; }
    if (*p) {
        for (int i = 0; i < g_nc; i++)
            if (g_c[i].ok && !g_c[i].pw && g_c[i].top < (*p)->top && (!*u || g_c[i].top > (*u)->top)) *u = &g_c[i];
    }
}

static int set_text_u8(HWND h, const char *utf8)
{
    WCHAR w[512];
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 512);
    DWORD_PTR res = 0;
    return SendMessageTimeoutW(h, WM_SETTEXT, 0, (LPARAM)w, SMTO_ABORTIFHUNG, 3000, &res) != 0;
}

static void get_text_u8(HWND h, char *out, int n)
{
    WCHAR w[512]; DWORD_PTR res = 0;
    w[0] = 0; out[0] = 0;
    if (!SendMessageTimeoutW(h, WM_GETTEXT, 512, (LPARAM)w, SMTO_ABORTIFHUNG, 1000, &res)) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL);
}

/* ------------------------------------------------------------------ the worker thread */
static DWORD WINAPI worker(LPVOID arg)
{
    (void)arg;
    make_default_ini();                                            /* file work happens here, never inside DllMain */
    g_log = cfg_flag("log", 0);
    char exes[200], me[MAX_PATH];
    cfg("autologin", "exe", "mhf.exe", exes, sizeof exes);
    GetModuleFileNameA(NULL, me, sizeof me);
    const char *base = my_strrchr(me, '\\') ? my_strrchr(me, '\\') + 1 : me;
    int match = 0;
    for (char *t = exes; *t;) {
        char *e = t;
        while (*e && *e != ',') e++;
        char save = *e; *e = 0;
        char *q = t;
        while (*q == ' ') q++;
        for (int i = (int)strlen(q); i > 0 && q[i - 1] == ' '; i--) q[i - 1] = 0;
        if (!_stricmp(q, base)) match = 1;
        if (!save) break;
        t = e + 1;
    }
    if (!match || !cfg_flag("enabled", 1)) return 0;
    logf_("started in %s", base);

    int delay = cfg_num("delay", 1), wait = cfg_num("window_wait", 120), ufield = cfg_num("user_field", 0);
    int remember = cfg_flag("remember", 1);
    char suser[256], spass[256];
    int have = get_creds(suser, sizeof suser, spass, sizeof spass);
    Sleep(delay * 1000);

    DWORD t0 = GetTickCount();
    int was_up = 0, u_done = 0, p_done = 0, u_tries = 0;
    char snap_u[256] = "", snap_p[256] = "";
    for (;;) {
        Sleep(60);
        collect();
        Ctl *u, *p;
        pick(ufield, &u, &p);
        if (u && p) {
            if (!was_up) {
                was_up = 1; u_done = p_done = 0; u_tries = 0;
                logf_("launcher found: %d edit control(s)", g_nc);
                for (int i = 0; i < g_nc; i++)
                    logf_("  #%d class=%s x=%d y=%d w=%d password=%d usable=%d", i + 1, g_c[i].cls, g_c[i].left, g_c[i].top, g_c[i].w, g_c[i].pw, g_c[i].ok);
            }
            if (have) {
                if (!u_done) {
                    char cur[256];
                    if (u_tries < 3) {
                        set_text_u8(u->h, suser); u_tries++;
                        Sleep(150);
                        get_text_u8(u->h, cur, sizeof cur);
                        if (!_stricmp(cur, suser)) { u_done = 1; logf_("name field filled"); }
                    } else { u_done = 1; logf_("name field: gave up after 3 tries"); }
                } else if (!p_done) {
                    set_text_u8(p->h, spass);                      /* ONCE: the launcher reacts to every write */
                    p_done = 1;
                    logf_("password field written");
                }
            }
            if (remember) {                                        /* same process: even a password box hands its text back */
                char tu[256], tp[256];
                get_text_u8(u->h, tu, sizeof tu);
                get_text_u8(p->h, tp, sizeof tp);
                if (tu[0] && tp[0]) { strcpy(snap_u, tu); strcpy(snap_p, tp); }
            }
        } else if (was_up) {
            was_up = 0;
            logf_("launcher closed");
            if (remember && snap_u[0] && snap_p[0] && (!have || strcmp(snap_u, suser) || strcmp(snap_p, spass))) {
                set_creds(snap_u, snap_p);
                logf_("remembered the login for '%s'", snap_u);
            }
            break;                                                 /* done for this process */
        } else if ((int)((GetTickCount() - t0) / 1000) > wait) {
            logf_("no launcher appeared within %d s - stopping", wait);
            break;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ proxy plumbing */
static HMODULE g_real;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID res)
{
    (void)res;
    if (why == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        WCHAR sys[MAX_PATH];
        UINT n = GetSystemDirectoryW(sys, MAX_PATH);               /* 32-bit process on 64-bit Windows: SysWOW64 */
        if (n && n < MAX_PATH - 12) {
            lstrcatW(sys, L"\\winmm.dll");
            g_real = LoadLibraryW(sys);
        }
        if (g_real) for (int i = 0; i < NEXP; i++) g_tbl[i] = (void *)GetProcAddress(g_real, g_names[i]);
        GetModuleFileNameA(inst, g_ini, MAX_PATH);
        char *s = my_strrchr(g_ini, '\\');
        if (s) *s = 0;
        wsprintfA(g_logf, "%s\\mhf_autologin.log", g_ini);
        strcat(g_ini, "\\mhf_autologin.ini");
        HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
