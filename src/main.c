/*
 * 开机启动控制 (startup-manager)
 * 纯 C + Win32 API，运行于 Windows 10/11 (x64)。
 *
 * 标签一：软件开机启动管理 —— 列出所有已安装软件和启动项，先显示开机启动的。
 * 标签二：开机启动进程管理 —— 列出服务、启动项、开机/登录计划任务、正在运行的进程。
 *
 * 编译：见 build.bat（MSVC，源文件为 UTF-8，需要 /utf-8）。
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WINVER 0x0A00
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <tlhelp32.h>
#include <taskschd.h>
#include <appmodel.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

#ifndef SERVICE_USERSERVICE_INSTANCE
#define SERVICE_USERSERVICE_INSTANCE 0x00000080
#endif

static const GUID MY_CLSID_TaskScheduler = {0x0f87369f, 0xa4e5, 0x4cfc, {0xbd, 0x3e, 0x73, 0xe6, 0x15, 0x45, 0x72, 0xdd}};
static const GUID MY_IID_ITaskService    = {0x2faba4c7, 0x4da9, 0x4013, {0x96, 0x97, 0x20, 0xcc, 0x3f, 0xd4, 0x0f, 0x85}};
static const GUID MY_IID_IExecAction     = {0x4c3d624d, 0xfd6b, 0x49a3, {0xb9, 0xb7, 0x09, 0xcb, 0x3c, 0xd3, 0xf0, 0x47}};

#define APP_TITLE   L"软件与进程开机启动控制"
#define IDC_TAB     100
#define IDC_LV0     101
#define IDC_LV1     102
#define IDC_SEARCH  103
#define IDC_REFRESH 104
#define IDC_STATUS  105
#define IDC_HINT    106
#define IDC_LV2     107
#define IDC_BG      108
#define IDC_LOG     109
#define IDC_QUIT    110
#define IDT_POLL    1
#define WM_APP_TOGGLE (WM_APP + 1)
#define WM_APP_LOAD   (WM_APP + 2)
#define WM_APP_TRAY   (WM_APP + 3)
#define WM_APP_SHOW   (WM_APP + 4)
#define NTABS 3

/* ------------------------------------------------------------------ */
/* 注册表位置                                                          */
/* ------------------------------------------------------------------ */
static const WCHAR *RUN_KEY   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR *RUN32_KEY = L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR *AP_RUN    = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
static const WCHAR *AP_RUN32  = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32";
static const WCHAR *AP_FOLDER = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";

/* ------------------------------------------------------------------ */
/* 数据结构                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    WCHAR *name, *cmd, *exe, *src, *apVal;
    HKEY apRoot;
    const WCHAR *apSub;
    BOOL on;
} Startup;

enum { K_APP = 0, K_STARTUP, K_SERVICE, K_TASK, K_PROCESS, K_GROUP };

typedef struct {
    int kind;
    WCHAR *name;  /* 名称 */
    WCHAR *c2;    /* 标签一：发行商；标签二：类型 */
    WCHAR *c3;    /* 标签一：启动方式；标签二：运行状态 */
    WCHAR *path;  /* 启动命令 / 程序路径 */
    WCHAR *note;  /* 说明（标签二） */
    WCHAR *key;   /* 软件：猜测的主程序；服务：服务名；任务：任务路径 */
    WCHAR *dir;   /* 软件安装目录 */
    int st;       /* g_st 中的启动项序号，-1 表示没有 */
    BOOL on;      /* 是否开机启动 */
    int lock;     /* 0 可改，1 谨慎（取消时确认），2 不可更改 */
    int aux;      /* 服务：是否运行中；任务：触发器 1=开机 2=登录；软件组：进程数 */
    int grp;      /* 标签三：2 = 没有窗口只在后台运行，3 = 有窗口 */
} Row;

typedef struct { Row *r; int n, cap; } Rows;

typedef struct { const WCHAR *exe; const WCHAR *desc; int lock; int on; } ProcInfo;

static HINSTANCE g_inst;
static HWND g_hwnd, g_tab, g_lv[NTABS], g_search, g_refresh, g_status, g_hint, g_bg, g_logBtn, g_quitBtn;
static HFONT g_font;
static int g_dpi = 96;
static int g_cur = 0;
static BOOL g_loaded[NTABS], g_dirty[NTABS];
static BOOL g_populating;
static BOOL g_trayMode, g_uiLoaded, g_trayAdded, g_balloonShown;
static UINT g_msgTaskbarCreated;
static Startup *g_st;
static int g_nst, g_cst;
static Rows g_rows[NTABS];
static ITaskService *g_ts;
static WCHAR g_windir[MAX_PATH], g_pf[MAX_PATH], g_pf86[MAX_PATH], g_selfExe[MAX_PATH];

/* ------------------------------------------------------------------ */
/* 常见进程说明                                                        */
/* lock: 2 不可更改，1 谨慎，0 可改；on: 是否属于开机就会运行的        */
/* ------------------------------------------------------------------ */
static const ProcInfo PROC_INFO[] = {
    {L"[System Process]", L"系统空闲进程", 2, 1},
    {L"System", L"Windows 内核", 2, 1},
    {L"Registry", L"注册表", 2, 1},
    {L"Secure System", L"安全内核（基于虚拟化的安全）", 2, 1},
    {L"Memory Compression", L"内存压缩", 2, 1},
    {L"smss.exe", L"会话管理器", 2, 1},
    {L"csrss.exe", L"客户端/服务器运行时子系统", 2, 1},
    {L"wininit.exe", L"Windows 启动初始化", 2, 1},
    {L"services.exe", L"服务控制管理器", 2, 1},
    {L"lsass.exe", L"本地安全认证（登录和密码验证）", 2, 1},
    {L"LsaIso.exe", L"凭据隔离", 2, 1},
    {L"winlogon.exe", L"Windows 登录", 2, 1},
    {L"svchost.exe", L"服务宿主，运行各种 Windows 服务", 2, 1},
    {L"fontdrvhost.exe", L"字体驱动宿主", 2, 1},
    {L"dwm.exe", L"桌面窗口管理器（负责画面显示）", 2, 1},
    {L"explorer.exe", L"资源管理器（桌面、任务栏、开始菜单）", 2, 1},
    {L"sihost.exe", L"Shell 基础宿主", 2, 1},
    {L"taskhostw.exe", L"计划任务宿主", 2, 1},
    {L"ctfmon.exe", L"输入法与文字服务", 2, 1},
    {L"StartMenuExperienceHost.exe", L"开始菜单", 2, 1},
    {L"ShellExperienceHost.exe", L"系统界面（通知中心、日历等）", 2, 1},
    {L"ShellHost.exe", L"系统界面宿主", 2, 1},
    {L"SearchHost.exe", L"Windows 搜索界面", 2, 1},
    {L"TextInputHost.exe", L"输入面板 / 触摸键盘", 2, 1},
    {L"MsMpEng.exe", L"Microsoft Defender 杀毒引擎", 2, 1},
    {L"MpDefenderCoreService.exe", L"Microsoft Defender 核心服务", 2, 1},
    {L"NisSrv.exe", L"Microsoft Defender 网络检查", 2, 1},
    {L"SecurityHealthService.exe", L"Windows 安全中心服务", 2, 1},
    {L"SecurityHealthSystray.exe", L"Windows 安全中心托盘图标", 1, 1},
    {L"WUDFHost.exe", L"驱动程序框架宿主", 2, 1},
    {L"RuntimeBroker.exe", L"应用权限代理", 2, 0},
    {L"smartscreen.exe", L"SmartScreen 安全筛选", 2, 0},
    {L"audiodg.exe", L"音频引擎", 2, 0},
    {L"conhost.exe", L"控制台窗口宿主", 2, 0},
    {L"dllhost.exe", L"COM 组件宿主", 2, 0},
    {L"WmiPrvSE.exe", L"WMI 提供程序宿主", 2, 0},
    {L"SearchProtocolHost.exe", L"搜索索引协议宿主", 2, 0},
    {L"SearchFilterHost.exe", L"搜索索引筛选宿主", 2, 0},
    {L"SearchIndexer.exe", L"Windows 搜索索引", 2, 1},
    {L"backgroundTaskHost.exe", L"后台任务宿主", 2, 0},
    {L"ApplicationFrameHost.exe", L"应用窗口框架", 2, 0},
    {L"SystemSettings.exe", L"Windows 设置", 2, 0},
    {L"LockApp.exe", L"锁屏界面", 2, 0},
    {L"Taskmgr.exe", L"任务管理器", 2, 0},
    {L"dasHost.exe", L"设备关联框架", 2, 0},
    {L"spoolsv.exe", L"打印后台处理", 2, 1},
    {L"WidgetService.exe", L"小组件服务", 2, 0},
    {L"Widgets.exe", L"小组件", 2, 0},
    {L"StartupManager.exe", L"本程序（开机启动控制）", 2, 0},
    {L"OneDrive.exe", L"OneDrive 云盘同步", 0, 0},
    {L"msedge.exe", L"Microsoft Edge 浏览器", 0, 0},
    {L"Teams.exe", L"Microsoft Teams", 0, 0},
    {L"ms-teams.exe", L"Microsoft Teams", 0, 0},
    {L"PhoneExperienceHost.exe", L"手机连接", 0, 0},
};

/* 不能取消开机启动的关键系统服务 */
static const WCHAR *CRIT_SVC[] = {
    L"RpcSs", L"RpcEptMapper", L"DcomLaunch", L"LSM", L"BrokerInfrastructure", L"Power",
    L"PlugPlay", L"SamSs", L"EventLog", L"Winmgmt", L"CryptSvc", L"Dhcp", L"Dnscache",
    L"nsi", L"mpssvc", L"BFE", L"ProfSvc", L"UserManager", L"Schedule", L"SystemEventsBroker",
    L"CoreMessagingRegistrar", L"AudioSrv", L"AudioEndpointBuilder", L"StateRepository",
    L"TimeBrokerSvc", L"gpsvc", L"WinDefend", L"SecurityHealthService", L"wscsvc", L"Themes",
    L"FontCache", L"LanmanWorkstation", L"netprofm", L"NlaSvc", L"Wcmsvc", L"EventSystem",
    L"SENS", L"ShellHWDetection", L"Appinfo", L"KeyIso", L"VaultSvc", L"WdNisSvc", L"Sense",
    L"sppsvc", L"TrustedInstaller", L"msiserver", L"DeviceInstall", L"DsmSvc", L"AppXSvc",
    L"ClipSVC", L"TokenBroker", L"StorSvc", L"DispBrokerDesktopSvc", L"WpnService", L"camsvc",
    L"TextInputManagementService", L"webthreatdefsvc", L"Netman", L"WinHttpAutoProxySvc",
    L"Wlansvc", L"MDCoreSvc", L"SgrmBroker", L"mpsdrv", L"InstallService", L"LicenseManager",
    L"CDPSvc", L"Audiosrv", L"SysMain", L"Spooler", L"WSearch",
};

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */
static int S(int v) { return MulDiv(v, g_dpi, 96); }

static WCHAR *Dup(const WCHAR *s)
{
    size_t n;
    WCHAR *d;
    if (!s) s = L"";
    n = wcslen(s) + 1;
    d = (WCHAR *)malloc(n * sizeof(WCHAR));
    if (d) memcpy(d, s, n * sizeof(WCHAR));
    return d;
}

static WCHAR *Fmt(const WCHAR *fmt, ...)
{
    WCHAR buf[4096];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, 4096, _TRUNCATE, fmt, ap);
    va_end(ap);
    return Dup(buf);
}

static void SetStr(WCHAR **f, WCHAR *v) { free(*f); *f = v; }

static BOOL ContainsI(const WCHAR *h, const WCHAR *n)
{
    size_t ln = wcslen(n);
    if (!ln) return TRUE;
    if (!h) return FALSE;
    for (; *h; h++)
        if (!_wcsnicmp(h, n, ln)) return TRUE;
    return FALSE;
}

static BOOL IsUnder(const WCHAR *path, const WCHAR *dir)
{
    size_t n;
    if (!path || !dir) return FALSE;
    n = wcslen(dir);
    if (!n || _wcsnicmp(path, dir, n)) return FALSE;
    return path[n] == 0 || path[n] == L'\\' || dir[n - 1] == L'\\';
}

static BOOL FileExists(const WCHAR *p)
{
    DWORD a;
    if (!p || !p[0]) return FALSE;
    a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static WCHAR *RegStr(HKEY k, const WCHAR *name)
{
    DWORD cb = 0, flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
    int i;
    if (RegGetValueW(k, NULL, name, flags, NULL, NULL, &cb) != ERROR_SUCCESS) return NULL;
    for (i = 0; i < 3; i++) {
        DWORD c = cb + 64;
        WCHAR *b = (WCHAR *)malloc(c);
        LONG r;
        if (!b) return NULL;
        r = RegGetValueW(k, NULL, name, flags, NULL, b, &c);
        if (r == ERROR_SUCCESS) {
            if (!b[0]) { free(b); return NULL; }
            return b;
        }
        free(b);
        if (r != ERROR_MORE_DATA) return NULL;
        cb = c;
    }
    return NULL;
}

static DWORD RegDword(HKEY k, const WCHAR *name, DWORD def)
{
    DWORD v = 0, cb = sizeof(v);
    if (RegGetValueW(k, NULL, name, RRF_RT_REG_DWORD, NULL, &v, &cb) != ERROR_SUCCESS) return def;
    return v;
}

static void ErrBox(const WCHAR *what, DWORD err)
{
    WCHAR msg[512] = L"";
    WCHAR *full;
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err, 0, msg, 512, NULL);
    full = Fmt(L"%ls\n\n错误代码 %lu：%ls", what, err, msg);
    MessageBoxW(g_hwnd, full, APP_TITLE, MB_OK | MB_ICONERROR);
    free(full);
}

/* 从命令行中取出程序路径 */
static WCHAR *CmdToExe(const WCHAR *cmd)
{
    WCHAR raw[MAX_PATH * 2], out[MAX_PATH * 2];
    const WCHAR *p = cmd;
    size_t n = 0, i;
    if (!cmd) return NULL;
    while (*p == L' ') p++;
    if (*p == L'"') {
        const WCHAR *q;
        p++;
        q = wcschr(p, L'"');
        n = q ? (size_t)(q - p) : wcslen(p);
    } else {
        size_t len = wcslen(p);
        for (i = 0; i + 4 <= len; i++) {
            if (!_wcsnicmp(p + i, L".exe", 4) && (p[i + 4] == 0 || p[i + 4] == L' ' || p[i + 4] == L'"' || p[i + 4] == L',')) {
                n = i + 4;
                break;
            }
        }
        if (!n) {
            const WCHAR *sp = wcschr(p, L' ');
            n = sp ? (size_t)(sp - p) : len;
        }
    }
    if (n >= MAX_PATH * 2) n = MAX_PATH * 2 - 1;
    wmemcpy(raw, p, n);
    raw[n] = 0;
    if (!raw[0]) return NULL;
    ExpandEnvironmentStringsW(raw, out, MAX_PATH * 2);
    if (!wcschr(out, L'\\')) {
        WCHAR found[MAX_PATH];
        if (SearchPathW(NULL, out, NULL, MAX_PATH, found, NULL)) return Dup(found);
    }
    return Dup(out);
}

static const ProcInfo *FindInfo(const WCHAR *exeOrName)
{
    const WCHAR *f;
    size_t i;
    if (!exeOrName || !exeOrName[0]) return NULL;
    f = PathFindFileNameW(exeOrName);
    for (i = 0; i < sizeof(PROC_INFO) / sizeof(PROC_INFO[0]); i++)
        if (!_wcsicmp(f, PROC_INFO[i].exe)) return &PROC_INFO[i];
    return NULL;
}

static BOOL IsCritSvc(const WCHAR *name)
{
    size_t i;
    for (i = 0; i < sizeof(CRIT_SVC) / sizeof(CRIT_SVC[0]); i++)
        if (!_wcsicmp(name, CRIT_SVC[i])) return TRUE;
    return FALSE;
}

/* 给说明加上前缀 */
static WCHAR *MkNote(int lock, WCHAR *text)
{
    WCHAR *r = Fmt(L"%ls%ls", lock == 2 ? L"【不可更改】" : lock == 1 ? L"【谨慎】" : L"", text ? text : L"");
    free(text);
    return r;
}

/* ------------------------------------------------------------------ */
/* Rows                                                                */
/* ------------------------------------------------------------------ */
static Row *AddRow(Rows *rs)
{
    Row *r;
    if (rs->n == rs->cap) {
        int nc = rs->cap ? rs->cap * 2 : 128;
        Row *nr = (Row *)realloc(rs->r, nc * sizeof(Row));
        if (!nr) return NULL;
        rs->r = nr;
        rs->cap = nc;
    }
    r = &rs->r[rs->n++];
    memset(r, 0, sizeof(*r));
    r->st = -1;
    return r;
}

static void FreeRows(Rows *rs)
{
    int i;
    for (i = 0; i < rs->n; i++) {
        Row *r = &rs->r[i];
        free(r->name); free(r->c2); free(r->c3); free(r->path);
        free(r->note); free(r->key); free(r->dir);
    }
    free(rs->r);
    memset(rs, 0, sizeof(*rs));
}

/* ------------------------------------------------------------------ */
/* 启动项（注册表 Run 键 + 启动文件夹），启用/禁用方式与任务管理器相同 */
/* ------------------------------------------------------------------ */
static BOOL ReadApproved(HKEY root, const WCHAR *sub, const WCHAR *val)
{
    HKEY k;
    BYTE d[16];
    DWORD cb = sizeof(d), ty = 0;
    BOOL on = TRUE;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return TRUE;
    if (RegQueryValueExW(k, val, NULL, &ty, d, &cb) == ERROR_SUCCESS && ty == REG_BINARY && cb >= 1)
        on = !(d[0] & 1);
    RegCloseKey(k);
    return on;
}

static LONG WriteApproved(HKEY root, const WCHAR *sub, const WCHAR *val, BOOL on)
{
    HKEY k;
    BYTE d[12] = {0};
    LONG r;
    d[0] = on ? 2 : 3;
    if (!on) {
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        memcpy(d + 4, &ft, 8);
    }
    r = RegCreateKeyExW(root, sub, 0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &k, NULL);
    if (r != ERROR_SUCCESS) return r;
    r = RegSetValueExW(k, val, 0, REG_BINARY, d, sizeof(d));
    RegCloseKey(k);
    return r;
}

static void PushStartup(const WCHAR *name, const WCHAR *cmd, const WCHAR *exe, const WCHAR *src,
                        HKEY apRoot, const WCHAR *apSub, const WCHAR *apVal)
{
    Startup *s;
    if (g_nst == g_cst) {
        int nc = g_cst ? g_cst * 2 : 32;
        Startup *ns = (Startup *)realloc(g_st, nc * sizeof(Startup));
        if (!ns) return;
        g_st = ns;
        g_cst = nc;
    }
    s = &g_st[g_nst++];
    s->name = Dup(name);
    s->cmd = Dup(cmd);
    s->exe = exe ? Dup(exe) : NULL;
    s->src = Dup(src);
    s->apRoot = apRoot;
    s->apSub = apSub;
    s->apVal = Dup(apVal);
    s->on = ReadApproved(apRoot, apSub, apVal);
}

static void FreeStartups(void)
{
    int i;
    for (i = 0; i < g_nst; i++) {
        free(g_st[i].name); free(g_st[i].cmd); free(g_st[i].exe);
        free(g_st[i].src); free(g_st[i].apVal);
    }
    free(g_st);
    g_st = NULL;
    g_nst = g_cst = 0;
}

static void LoadRun(HKEY root, const WCHAR *sub, HKEY apRoot, const WCHAR *apSub, const WCHAR *src)
{
    HKEY k;
    DWORD i;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return;
    for (i = 0; i < 4096; i++) {
        WCHAR nm[512];
        DWORD nl = 512, ty = 0;
        WCHAR *v, *e;
        LONG r = RegEnumValueW(k, i, nm, &nl, NULL, &ty, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS || !nm[0]) continue;
        if (ty != REG_SZ && ty != REG_EXPAND_SZ) continue;
        v = RegStr(k, nm);
        if (!v) continue;
        e = CmdToExe(v);
        PushStartup(nm, v, e, src, apRoot, apSub, nm);
        free(v);
        free(e);
    }
    RegCloseKey(k);
}

static BOOL ResolveLnk(const WCHAR *lnk, WCHAR *target, WCHAR *args)
{
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    BOOL ok = FALSE;
    target[0] = args[0] = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl))) {
        if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf))) {
            if (SUCCEEDED(IPersistFile_Load(pf, lnk, STGM_READ))) {
                if (SUCCEEDED(IShellLinkW_GetPath(sl, target, MAX_PATH, NULL, 0)) && target[0]) ok = TRUE;
                IShellLinkW_GetArguments(sl, args, 1024);
            }
            IPersistFile_Release(pf);
        }
        IShellLinkW_Release(sl);
    }
    return ok;
}

static void LoadFolder(int csidl, HKEY apRoot, const WCHAR *src)
{
    WCHAR dir[MAX_PATH], pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    if (FAILED(SHGetFolderPathW(NULL, csidl, NULL, 0, dir))) return;
    PathCombineW(pat, dir, L"*");
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        WCHAR full[MAX_PATH], disp[MAX_PATH];
        WCHAR *cmd, *exe;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) continue;
        if (!_wcsicmp(fd.cFileName, L"desktop.ini")) continue;
        PathCombineW(full, dir, fd.cFileName);
        lstrcpynW(disp, fd.cFileName, MAX_PATH);
        PathRemoveExtensionW(disp);
        if (!_wcsicmp(PathFindExtensionW(fd.cFileName), L".lnk")) {
            WCHAR target[MAX_PATH], args[1024];
            if (ResolveLnk(full, target, args)) {
                cmd = args[0] ? Fmt(L"\"%ls\" %ls", target, args) : Fmt(L"\"%ls\"", target);
                exe = Dup(target);
            } else {
                cmd = Dup(full);
                exe = NULL;
            }
        } else {
            cmd = Dup(full);
            exe = Dup(full);
        }
        PushStartup(disp, cmd, exe, src, apRoot, AP_FOLDER, fd.cFileName);
        free(cmd);
        free(exe);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void LoadStartups(void)
{
    FreeStartups();
    LoadRun(HKEY_CURRENT_USER, RUN_KEY, HKEY_CURRENT_USER, AP_RUN, L"注册表（当前用户）");
    LoadRun(HKEY_LOCAL_MACHINE, RUN_KEY, HKEY_LOCAL_MACHINE, AP_RUN, L"注册表（所有用户）");
    LoadRun(HKEY_LOCAL_MACHINE, RUN32_KEY, HKEY_LOCAL_MACHINE, AP_RUN32, L"注册表（所有用户，32位）");
    LoadFolder(CSIDL_STARTUP, HKEY_CURRENT_USER, L"启动文件夹（当前用户）");
    LoadFolder(CSIDL_COMMON_STARTUP, HKEY_LOCAL_MACHINE, L"启动文件夹（所有用户）");
}

static BOOL SetStartup(int i, BOOL on)
{
    LONG r = WriteApproved(g_st[i].apRoot, g_st[i].apSub, g_st[i].apVal, on);
    if (r != ERROR_SUCCESS) {
        ErrBox(L"无法修改开机启动设置。", (DWORD)r);
        return FALSE;
    }
    g_st[i].on = on;
    return TRUE;
}

/* 新增一个开机启动项（当前用户 Run 键） */
static int AddRun(const WCHAR *name, const WCHAR *exe)
{
    HKEY k;
    WCHAR base[200], vn[256], cmd[MAX_PATH + 8];
    LONG r;
    int i;
    r = RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_READ | KEY_SET_VALUE, NULL, &k, NULL);
    if (r != ERROR_SUCCESS) {
        ErrBox(L"无法写入开机启动项。", (DWORD)r);
        return -1;
    }
    lstrcpynW(base, name && name[0] ? name : PathFindFileNameW(exe), 200);
    for (i = 0; base[i]; i++)
        if (base[i] == L'\\') base[i] = L'_';
    lstrcpynW(vn, base, 256);
    for (i = 2; i < 20 && RegQueryValueExW(k, vn, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; i++)
        swprintf_s(vn, 256, L"%ls (%d)", base, i);
    swprintf_s(cmd, MAX_PATH + 8, L"\"%ls\"", exe);
    r = RegSetValueExW(k, vn, 0, REG_SZ, (const BYTE *)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(WCHAR)));
    RegCloseKey(k);
    if (r != ERROR_SUCCESS) {
        ErrBox(L"无法写入开机启动项。", (DWORD)r);
        return -1;
    }
    WriteApproved(HKEY_CURRENT_USER, AP_RUN, vn, TRUE);
    PushStartup(vn, cmd, exe, L"注册表（当前用户）", HKEY_CURRENT_USER, AP_RUN, vn);
    return g_nst - 1;
}

/* ------------------------------------------------------------------ */
/* 标签一：已安装软件                                                  */
/* ------------------------------------------------------------------ */
static BOOL BadInstallDir(const WCHAR *d)
{
    WCHAR t[MAX_PATH];
    if (!d || wcslen(d) < 4) return TRUE;
    lstrcpynW(t, d, MAX_PATH);
    PathRemoveBackslashW(t);
    return PathIsRootW(t) || IsUnder(t, g_windir) || !_wcsicmp(t, g_pf) || !_wcsicmp(t, g_pf86);
}

static BOOL BadExeName(const WCHAR *f)
{
    static const WCHAR *bad[] = {L"unins", L"uninst", L"setup", L"install", L"update", L"crash",
                                 L"report", L"helper", L"elevat", L"repair", L"remove"};
    WCHAR low[MAX_PATH];
    size_t i;
    lstrcpynW(low, f, MAX_PATH);
    CharLowerW(low);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        if (wcsstr(low, bad[i])) return TRUE;
    return FALSE;
}

static WCHAR *GuessExe(const WCHAR *icon, const WCHAR *dir)
{
    if (icon) {
        WCHAR t[MAX_PATH * 2], e[MAX_PATH * 2];
        const WCHAR *p = icon;
        WCHAR *c;
        size_t n;
        if (*p == L'"') p++;
        lstrcpynW(t, p, MAX_PATH * 2);
        c = wcsrchr(t, L',');
        if (c) {
            WCHAR *q = c + 1;
            while (*q == L' ' || *q == L'-') q++;
            if (!*q || iswdigit(*q)) *c = 0;
        }
        n = wcslen(t);
        while (n && (t[n - 1] == L'"' || t[n - 1] == L' ')) t[--n] = 0;
        ExpandEnvironmentStringsW(t, e, MAX_PATH * 2);
        n = wcslen(e);
        if (n > 4 && !_wcsicmp(e + n - 4, L".exe") && !BadExeName(PathFindFileNameW(e)) &&
            !IsUnder(e, g_windir) && FileExists(e))
            return Dup(e);
    }
    if (dir && !BadInstallDir(dir)) {
        WCHAR pat[MAX_PATH], best[MAX_PATH] = L"";
        ULONGLONG bestSize = 0;
        WIN32_FIND_DATAW fd;
        HANDLE h;
        PathCombineW(pat, dir, L"*.exe");
        h = FindFirstFileW(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                ULONGLONG sz = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                if (BadExeName(fd.cFileName)) continue;
                if (sz > bestSize) {
                    bestSize = sz;
                    PathCombineW(best, dir, fd.cFileName);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (best[0]) return Dup(best);
    }
    return NULL;
}

static void LoadUninstall(HKEY root, const WCHAR *sub, REGSAM sam, Rows *rs)
{
    HKEY k;
    DWORD i;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | sam, &k) != ERROR_SUCCESS) return;
    for (i = 0; i < 100000; i++) {
        WCHAR kn[256];
        DWORD kl = 256;
        HKEY a;
        WCHAR *name, *rel, *parent;
        int j, dup = 0;
        LONG r = RegEnumKeyExW(k, i, kn, &kl, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        if (RegOpenKeyExW(k, kn, 0, KEY_READ | sam, &a) != ERROR_SUCCESS) continue;
        name = RegStr(a, L"DisplayName");
        rel = RegStr(a, L"ReleaseType");
        parent = RegStr(a, L"ParentKeyName");
        if (!name || RegDword(a, L"SystemComponent", 0) == 1 || parent ||
            (rel && (ContainsI(rel, L"Update") || ContainsI(rel, L"Hotfix")))) {
            free(name); free(rel); free(parent);
            RegCloseKey(a);
            continue;
        }
        free(rel);
        free(parent);
        for (j = 0; j < rs->n; j++)
            if (!_wcsicmp(rs->r[j].name, name)) { dup = 1; break; }
        if (!dup) {
            Row *row = AddRow(rs);
            if (row) {
                WCHAR *icon = RegStr(a, L"DisplayIcon");
                WCHAR *pub = RegStr(a, L"Publisher");
                row->kind = K_APP;
                row->name = name;
                name = NULL;
                row->c2 = Dup(pub);
                row->dir = RegStr(a, L"InstallLocation");
                if (row->dir) {
                    size_t n = wcslen(row->dir);
                    while (n && (row->dir[n - 1] == L'"' || row->dir[n - 1] == L' ')) row->dir[--n] = 0;
                    if (row->dir[0] == L'"') memmove(row->dir, row->dir + 1, n * sizeof(WCHAR));
                }
                row->key = GuessExe(icon, row->dir);
                free(icon);
                free(pub);
            }
        }
        free(name);
        RegCloseKey(a);
    }
    RegCloseKey(k);
}

static void FillApp(Row *r)
{
    r->on = r->st >= 0 && g_st[r->st].on;
    SetStr(&r->c3, Dup(r->st >= 0 ? g_st[r->st].src : L""));
    SetStr(&r->path, Dup(r->st >= 0 ? g_st[r->st].cmd
                         : r->key ? r->key
                         : (r->dir && r->dir[0]) ? r->dir
                         : L"（未找到主程序，勾选时可以手动选择）"));
}

static void BuildApps(void)
{
    Rows *rs = &g_rows[0];
    BOOL *used;
    int i, j, nApps;
    FreeRows(rs);
    LoadUninstall(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY, rs);
    LoadUninstall(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY, rs);
    LoadUninstall(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, rs);
    used = (BOOL *)calloc(g_nst + 1, sizeof(BOOL));
    nApps = rs->n;
    for (i = 0; i < nApps; i++) {
        Row *r = &rs->r[i];
        for (j = 0; j < g_nst; j++) {
            if (used[j] || !g_st[j].exe) continue;
            if ((r->key && !_wcsicmp(r->key, g_st[j].exe)) ||
                (!BadInstallDir(r->dir) && IsUnder(g_st[j].exe, r->dir))) {
                r->st = j;
                used[j] = TRUE;
                break;
            }
        }
    }
    for (j = 0; j < g_nst; j++) {
        Row *r;
        if (used[j]) continue;
        r = AddRow(rs);
        if (!r) break;
        r->kind = K_STARTUP;
        r->name = Dup(g_st[j].name);
        r->c2 = Dup(L"");
        r->key = g_st[j].exe ? Dup(g_st[j].exe) : NULL;
        r->st = j;
    }
    free(used);
    for (i = 0; i < rs->n; i++) FillApp(&rs->r[i]);
}

/* ------------------------------------------------------------------ */
/* 标签二：服务、启动项、计划任务、进程                                */
/* ------------------------------------------------------------------ */
typedef struct { DWORD pid; WCHAR name[MAX_PATH]; WCHAR path[MAX_PATH]; BOOL used; } Proc;

static WCHAR *SvcStatus(BOOL running, DWORD start, BOOL delayed)
{
    const WCHAR *s = start == SERVICE_AUTO_START ? (delayed ? L"自动（延迟）" : L"自动")
                   : start == SERVICE_DEMAND_START ? L"手动"
                   : start == SERVICE_DISABLED ? L"已禁用"
                   : L"系统启动";
    return Fmt(L"%ls · %ls", running ? L"正在运行" : L"已停止", s);
}

static WCHAR *TaskStatus(BOOL on, int trig)
{
    return Fmt(L"%ls · %ls", on ? L"已启用" : L"已禁用",
               (trig & 1) && (trig & 2) ? L"开机和登录时" : (trig & 1) ? L"开机时" : L"登录时");
}

/* 服务的启动方式存在 HKLM\SYSTEM\CurrentControlSet\Services\<服务名>\Start（2 自动，3 手动）。
   受保护的服务改不了启动方式时，可以直接改这里，重启电脑后生效。 */
static const WCHAR *MANUAL_KEY = L"Software\\StartupManager\\ManualServices";

static HKEY OpenSvcKey(const WCHAR *name, REGSAM sam)
{
    WCHAR path[400];
    HKEY k;
    swprintf_s(path, 400, L"SYSTEM\\CurrentControlSet\\Services\\%ls", name);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, sam | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return NULL;
    return k;
}

static BOOL RegSvcStart(const WCHAR *name, DWORD *start)
{
    HKEY k = OpenSvcKey(name, KEY_QUERY_VALUE);
    DWORD v = 0, cb = sizeof(v);
    BOOL ok;
    if (!k) return FALSE;
    ok = RegQueryValueExW(k, L"Start", NULL, NULL, (BYTE *)&v, &cb) == ERROR_SUCCESS;
    RegCloseKey(k);
    if (ok) *start = v;
    return ok;
}

static LONG RegSvcSetStart(const WCHAR *name, DWORD start)
{
    HKEY k = OpenSvcKey(name, KEY_SET_VALUE);
    LONG r;
    if (!k) return ERROR_ACCESS_DENIED;
    r = RegSetValueExW(k, L"Start", 0, REG_DWORD, (const BYTE *)&start, sizeof(start));
    RegCloseKey(k);
    return r;
}

static BOOL RegSvcWritable(const WCHAR *name)
{
    HKEY k = OpenSvcKey(name, KEY_SET_VALUE);
    if (!k) return FALSE;
    RegCloseKey(k);
    return TRUE;
}

/* 记住用户改成“手动”的受保护服务；软件更新后被改回“自动”时自动改回来 */
static void RememberManual(const WCHAR *name, BOOL manual)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, MANUAL_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (manual) {
        DWORD one = 1;
        RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
    } else {
        RegDeleteValueW(k, name);
    }
    RegCloseKey(k);
}

static void LogLine(const WCHAR *fmt, ...);

static void EnforceManual(void)
{
    HKEY k;
    DWORD i;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, MANUAL_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    for (i = 0; i < 500; i++) {
        WCHAR nm[300];
        DWORD nl = 300, start = 0;
        LONG r = RegEnumValueW(k, i, nm, &nl, NULL, NULL, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        if (RegSvcStart(nm, &start) && start == SERVICE_AUTO_START) {
            r = RegSvcSetStart(nm, SERVICE_DEMAND_START);
            LogLine(r == ERROR_SUCCESS ? L"服务 %ls 的启动方式被改回了“自动”（可能是软件更新），已重新改为“手动”"
                                       : L"服务 %ls 的启动方式被改回了“自动”，改回“手动”失败", nm);
        }
    }
    RegCloseKey(k);
}

static void LoadServices(Rows *rs, DWORD **pids, int *npids)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE | SC_MANAGER_CONNECT);
    DWORD need = 0, cnt = 0, resume = 0, i;
    BYTE *buf;
    ENUM_SERVICE_STATUS_PROCESSW *es;
    *pids = NULL;
    *npids = 0;
    if (!scm) return;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, NULL, 0, &need, &cnt, &resume, NULL);
    buf = (BYTE *)malloc(need + 4096);
    resume = 0;
    if (!buf || !EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, buf, need + 4096, &need, &cnt, &resume, NULL)) {
        free(buf);
        CloseServiceHandle(scm);
        return;
    }
    es = (ENUM_SERVICE_STATUS_PROCESSW *)buf;
    *pids = (DWORD *)calloc(cnt + 1, sizeof(DWORD));
    for (i = 0; i < cnt; i++) {
        SERVICE_STATUS_PROCESS *ss = &es[i].ServiceStatusProcess;
        SC_HANDLE h;
        QUERY_SERVICE_CONFIGW *qc = NULL;
        WCHAR *desc = NULL;
        BOOL delayed = FALSE, running, isSys, userInst, prot = FALSE;
        DWORD start = SERVICE_DEMAND_START;
        WCHAR *bin = NULL, *text;
        Row *r;
        if (ss->dwProcessId && *pids) (*pids)[(*npids)++] = ss->dwProcessId;
        h = OpenServiceW(scm, es[i].lpServiceName, SERVICE_QUERY_CONFIG);
        if (h) {
            DWORD n2 = 0;
            QueryServiceConfigW(h, NULL, 0, &n2);
            if (n2) {
                qc = (QUERY_SERVICE_CONFIGW *)malloc(n2);
                if (qc && QueryServiceConfigW(h, qc, n2, &n2)) {
                    start = qc->dwStartType;
                    bin = Dup(qc->lpBinaryPathName);
                }
            }
            n2 = 0;
            QueryServiceConfig2W(h, SERVICE_CONFIG_DESCRIPTION, NULL, 0, &n2);
            if (n2) {
                SERVICE_DESCRIPTIONW *sd = (SERVICE_DESCRIPTIONW *)malloc(n2);
                if (sd && QueryServiceConfig2W(h, SERVICE_CONFIG_DESCRIPTION, (BYTE *)sd, n2, &n2) && sd->lpDescription)
                    desc = Dup(sd->lpDescription);
                free(sd);
            }
            if (start == SERVICE_AUTO_START) {
                SERVICE_DELAYED_AUTO_START_INFO di = {0};
                DWORD n3 = 0;
                if (QueryServiceConfig2W(h, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, (BYTE *)&di, sizeof(di), &n3))
                    delayed = di.fDelayedAutostart;
            }
            CloseServiceHandle(h);
        }
        free(qc);
        if (desc && wcslen(desc) > 160) { desc[157] = desc[158] = desc[159] = L'.'; desc[160] = 0; }
        running = ss->dwCurrentState != SERVICE_STOPPED;
        isSys = bin && (ContainsI(bin, L"\\Windows\\") || IsUnder(bin, g_windir) || IsUnder(bin + (bin[0] == L'"'), g_windir));
        userInst = (ss->dwServiceType & SERVICE_USERSERVICE_INSTANCE) != 0;
        r = AddRow(rs);
        if (!r) { free(bin); free(desc); break; }
        r->kind = K_SERVICE;
        r->name = Dup(es[i].lpDisplayName && es[i].lpDisplayName[0] ? es[i].lpDisplayName : es[i].lpServiceName);
        r->key = Dup(es[i].lpServiceName);
        r->c2 = Dup(isSys ? L"系统服务" : L"第三方服务");
        r->on = start == SERVICE_AUTO_START || start == SERVICE_BOOT_START || start == SERVICE_SYSTEM_START;
        r->aux = running;
        r->c3 = SvcStatus(running, start, delayed);
        r->path = bin ? bin : Dup(L"");
        /* 先试一下能不能修改：受保护的服务（比如应用商店应用自带的服务）管理员也改不了 */
        {
            SC_HANDLE hc = OpenServiceW(scm, es[i].lpServiceName, SERVICE_CHANGE_CONFIG);
            if (hc) CloseServiceHandle(hc);
            else if (GetLastError() == ERROR_ACCESS_DENIED) prot = TRUE;
        }
        if (userInst) {
            r->lock = 2;
            text = Fmt(L"按登录用户自动创建的服务实例，不能单独更改。%ls", desc ? desc : L"");
        } else if (prot && !isSys && RegSvcWritable(es[i].lpServiceName)) {
            /* 受保护、但注册表可以改：直接改注册表里的启动方式，重启后生效 */
            DWORD rs2 = start;
            RegSvcStart(es[i].lpServiceName, &rs2);
            r->grp = 1;
            r->lock = 0;
            r->on = rs2 == SERVICE_AUTO_START || rs2 == SERVICE_BOOT_START || rs2 == SERVICE_SYSTEM_START;
            SetStr(&r->c3, SvcStatus(running, rs2, rs2 == SERVICE_AUTO_START && delayed));
            text = Fmt(L"受 Windows 保护的服务，程序会直接修改注册表里的启动方式（重启电脑后生效）。改成手动后，软件需要时会自己启动它；软件更新后如果被改回自动，程序会自动改回手动。%ls",
                       desc ? desc : L"");
        } else if (prot && bin && ContainsI(bin, L"\\WindowsApps\\")) {
            r->lock = 2;
            text = Fmt(L"应用商店应用自带的服务，受 Windows 保护，管理员也不能修改它的启动方式；只有卸载这个应用才能去掉它。%ls",
                       desc ? desc : L"");
        } else if (prot) {
            r->lock = 2;
            text = Fmt(L"受 Windows 保护的服务，管理员也不能修改它的启动方式。%ls", desc ? desc : L"");
        } else if (IsCritSvc(es[i].lpServiceName)) {
            r->lock = 2;
            text = Fmt(L"系统关键服务，%ls。%ls", r->on ? L"必须开机启动，不能取消" : L"由系统按需启动，请保持默认",
                       desc ? desc : L"");
        } else if (isSys) {
            r->lock = 1;
            text = Fmt(L"Windows 系统服务，%ls。%ls",
                       r->on ? L"不建议取消开机启动" : L"由系统按需启动，一般不需要改", desc ? desc : L"");
        } else {
            r->lock = 0;
            text = Fmt(L"第三方服务，可以按需要设置（取消勾选 = 改为手动启动）。%ls", desc ? desc : L"");
        }
        r->note = MkNote(r->lock, text);
        free(desc);
    }
    free(buf);
    CloseServiceHandle(scm);
}

static ITaskService *TaskSvc(void)
{
    VARIANT e;
    if (g_ts) return g_ts;
    if (FAILED(CoCreateInstance(&MY_CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER, &MY_IID_ITaskService, (void **)&g_ts))) {
        g_ts = NULL;
        return NULL;
    }
    VariantInit(&e);
    if (FAILED(ITaskService_Connect(g_ts, e, e, e, e))) {
        ITaskService_Release(g_ts);
        g_ts = NULL;
    }
    return g_ts;
}

static void TaskWalk(ITaskFolder *f, Rows *rs, int depth)
{
    IRegisteredTaskCollection *tc = NULL;
    ITaskFolderCollection *fc = NULL;
    if (depth > 12) return;
    if (SUCCEEDED(ITaskFolder_GetTasks(f, TASK_ENUM_HIDDEN, &tc)) && tc) {
        LONG n = 0, i;
        IRegisteredTaskCollection_get_Count(tc, &n);
        for (i = 1; i <= n; i++) {
            VARIANT v;
            IRegisteredTask *t = NULL;
            ITaskDefinition *d = NULL;
            int trig = 0;
            WCHAR *cmd = NULL;
            VariantInit(&v);
            v.vt = VT_I4;
            v.lVal = i;
            if (FAILED(IRegisteredTaskCollection_get_Item(tc, v, &t)) || !t) continue;
            if (SUCCEEDED(IRegisteredTask_get_Definition(t, &d)) && d) {
                ITriggerCollection *trc = NULL;
                if (SUCCEEDED(ITaskDefinition_get_Triggers(d, &trc)) && trc) {
                    long tn = 0, j;
                    ITriggerCollection_get_Count(trc, &tn);
                    for (j = 1; j <= tn; j++) {
                        ITrigger *tr = NULL;
                        if (SUCCEEDED(ITriggerCollection_get_Item(trc, j, &tr)) && tr) {
                            TASK_TRIGGER_TYPE2 ty;
                            if (SUCCEEDED(ITrigger_get_Type(tr, &ty))) {
                                if (ty == TASK_TRIGGER_BOOT) trig |= 1;
                                else if (ty == TASK_TRIGGER_LOGON) trig |= 2;
                            }
                            ITrigger_Release(tr);
                        }
                    }
                    ITriggerCollection_Release(trc);
                }
                if (trig) {
                    IActionCollection *ac = NULL;
                    if (SUCCEEDED(ITaskDefinition_get_Actions(d, &ac)) && ac) {
                        long an = 0;
                        IAction *a = NULL;
                        IActionCollection_get_Count(ac, &an);
                        if (an >= 1 && SUCCEEDED(IActionCollection_get_Item(ac, 1, &a)) && a) {
                            TASK_ACTION_TYPE at;
                            if (SUCCEEDED(IAction_get_Type(a, &at)) && at == TASK_ACTION_EXEC) {
                                IExecAction *ea = NULL;
                                if (SUCCEEDED(IAction_QueryInterface(a, &MY_IID_IExecAction, (void **)&ea)) && ea) {
                                    BSTR bp = NULL, ba = NULL;
                                    WCHAR ex[MAX_PATH * 2] = L"";
                                    IExecAction_get_Path(ea, &bp);
                                    IExecAction_get_Arguments(ea, &ba);
                                    if (bp) ExpandEnvironmentStringsW(bp, ex, MAX_PATH * 2);
                                    cmd = (ba && ba[0]) ? Fmt(L"%ls %ls", ex, ba) : Dup(ex);
                                    SysFreeString(bp);
                                    SysFreeString(ba);
                                    IExecAction_Release(ea);
                                }
                            } else {
                                cmd = Dup(L"（系统组件处理程序）");
                            }
                            IAction_Release(a);
                        }
                        IActionCollection_Release(ac);
                    }
                }
                ITaskDefinition_Release(d);
            }
            if (trig) {
                BSTR nm = NULL, pth = NULL;
                VARIANT_BOOL en = VARIANT_FALSE;
                Row *r;
                IRegisteredTask_get_Name(t, &nm);
                IRegisteredTask_get_Path(t, &pth);
                IRegisteredTask_get_Enabled(t, &en);
                r = AddRow(rs);
                if (r) {
                    BOOL ms = pth && !_wcsnicmp(pth, L"\\Microsoft\\", 11);
                    r->kind = K_TASK;
                    r->name = Dup(nm);
                    r->key = Dup(pth);
                    r->c2 = Dup(ms ? L"系统计划任务" : L"计划任务");
                    r->on = en != VARIANT_FALSE;
                    r->aux = trig;
                    r->c3 = TaskStatus(r->on, trig);
                    r->path = cmd ? cmd : Dup(L"");
                    cmd = NULL;
                    r->lock = ms ? 1 : 0;
                    r->note = MkNote(r->lock, Fmt(L"%ls（任务位置：%ls）",
                        ms ? L"Windows 系统计划任务，不建议关闭" : L"在开机或登录时运行的计划任务，可以按需要关闭",
                        pth ? pth : L""));
                }
                SysFreeString(nm);
                SysFreeString(pth);
            }
            free(cmd);
            IRegisteredTask_Release(t);
        }
        IRegisteredTaskCollection_Release(tc);
    }
    if (SUCCEEDED(ITaskFolder_GetFolders(f, 0, &fc)) && fc) {
        LONG n = 0, i;
        ITaskFolderCollection_get_Count(fc, &n);
        for (i = 1; i <= n; i++) {
            VARIANT v;
            ITaskFolder *sub = NULL;
            VariantInit(&v);
            v.vt = VT_I4;
            v.lVal = i;
            if (SUCCEEDED(ITaskFolderCollection_get_Item(fc, v, &sub)) && sub) {
                TaskWalk(sub, rs, depth + 1);
                ITaskFolder_Release(sub);
            }
        }
        ITaskFolderCollection_Release(fc);
    }
}

static void LoadTasks(Rows *rs)
{
    ITaskService *ts = TaskSvc();
    ITaskFolder *root = NULL;
    BSTR p;
    if (!ts) return;
    p = SysAllocString(L"\\");
    if (SUCCEEDED(ITaskService_GetFolder(ts, p, &root)) && root) {
        TaskWalk(root, rs, 0);
        ITaskFolder_Release(root);
    }
    SysFreeString(p);
}

static void BuildProcs(void)
{
    Rows *rs = &g_rows[1];
    Proc *pr = NULL;
    int np = 0, cap = 0, i, j, npids = 0;
    DWORD *pids = NULL;
    HANDLE snap;
    FreeRows(rs);

    /* 正在运行的进程 */
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                HANDLE h;
                if (np == cap) {
                    int nc = cap ? cap * 2 : 256;
                    Proc *n2 = (Proc *)realloc(pr, nc * sizeof(Proc));
                    if (!n2) break;
                    pr = n2;
                    cap = nc;
                }
                memset(&pr[np], 0, sizeof(Proc));
                pr[np].pid = pe.th32ProcessID;
                lstrcpynW(pr[np].name, pe.szExeFile, MAX_PATH);
                h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (h) {
                    DWORD sz = MAX_PATH;
                    if (!QueryFullProcessImageNameW(h, 0, pr[np].path, &sz)) pr[np].path[0] = 0;
                    CloseHandle(h);
                }
                np++;
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    /* 1. 服务 */
    LoadServices(rs, &pids, &npids);
    for (i = 0; i < np; i++)
        for (j = 0; j < npids; j++)
            if (pr[i].pid == pids[j]) { pr[i].used = TRUE; break; }
    free(pids);

    /* 2. 启动项 */
    for (j = 0; j < g_nst; j++) {
        Startup *s = &g_st[j];
        const ProcInfo *pi = FindInfo(s->exe);
        BOOL running = FALSE;
        Row *r;
        for (i = 0; i < np; i++) {
            if (s->exe && pr[i].path[0] && !_wcsicmp(pr[i].path, s->exe)) {
                pr[i].used = TRUE;
                running = TRUE;
            }
        }
        r = AddRow(rs);
        if (!r) break;
        r->kind = K_STARTUP;
        r->name = Dup(s->name);
        r->c2 = Dup(L"启动项");
        r->c3 = Dup(running ? L"正在运行" : L"未运行");
        r->path = Dup(s->cmd);
        r->st = j;
        r->on = s->on;
        r->lock = pi ? (pi->lock == 2 ? 1 : pi->lock) : 0;
        r->note = MkNote(r->lock, pi ? Fmt(L"%ls。开机启动项（来源：%ls）。", pi->desc, s->src)
                                     : Fmt(L"开机启动项（来源：%ls）。可以按需要开启或关闭，不影响系统运行。", s->src));
    }

    /* 3. 计划任务（开机/登录时触发） */
    LoadTasks(rs);

    /* 4. 其他正在运行的进程（同一程序只显示一行） */
    for (i = 0; i < np; i++) {
        const ProcInfo *pi;
        int count = 1;
        Row *r;
        const WCHAR *key;
        if (pr[i].used) continue;
        key = pr[i].path[0] ? pr[i].path : pr[i].name;
        for (j = i + 1; j < np; j++) {
            const WCHAR *k2;
            if (pr[j].used) continue;
            k2 = pr[j].path[0] ? pr[j].path : pr[j].name;
            if (!_wcsicmp(key, k2)) { pr[j].used = TRUE; count++; }
        }
        pr[i].used = TRUE;
        pi = FindInfo(pr[i].name);
        r = AddRow(rs);
        if (!r) break;
        r->kind = K_PROCESS;
        r->name = Dup(pr[i].name);
        r->c2 = Dup(L"进程");
        r->c3 = count > 1 ? Fmt(L"正在运行（%d 个）", count) : Fmt(L"正在运行（PID %lu）", pr[i].pid);
        r->path = Dup(pr[i].path);
        if (pi && pi->lock) {
            r->lock = pi->lock;
            r->on = pi->on;
            r->note = MkNote(r->lock, Fmt(L"%ls。%ls", pi->desc,
                pi->lock == 1 ? L"系统组件，不建议更改"
                : pi->on ? L"系统核心进程，开机必须启动，不能设为不启动"
                         : L"由系统在需要时自动启动，不能设置开机启动"));
        } else if (g_selfExe[0] && pr[i].path[0] && !_wcsicmp(pr[i].path, g_selfExe)) {
            r->lock = 2;
            r->note = MkNote(2, Dup(L"本程序。"));
        } else if (!pr[i].path[0]) {
            r->lock = 2;
            r->note = MkNote(2, Dup(L"受保护的进程，无法读取程序位置，不能设置。"));
        } else if (IsUnder(pr[i].path, g_windir)) {
            r->lock = 2;
            r->note = MkNote(2, Dup(L"Windows 系统组件，由系统在需要时自动运行，不需要也不能设置开机启动。"));
        } else if (ContainsI(pr[i].path, L"\\WindowsApps\\") || ContainsI(pr[i].path, L"\\SystemApps\\")) {
            r->lock = 2;
            r->note = MkNote(2, Dup(L"Microsoft Store 应用，开机启动请到“设置 > 应用 > 启动”里管理。"));
        } else {
            r->lock = 0;
            r->note = pi ? Fmt(L"%ls。目前不是开机启动，勾选后会加入开机启动（当前用户）。", pi->desc)
                         : Dup(L"正在运行的程序，目前不是开机启动。勾选后会加入开机启动（当前用户）。");
        }
    }
    free(pr);
}

/* ------------------------------------------------------------------ */
/* 标签三：软件退出清理                                               */
/* 勾选的软件，主程序退出后，自动结束它留下的其余进程                  */
/* ------------------------------------------------------------------ */
static const WCHAR *CLEAN_KEY = L"Software\\StartupManager\\ExitCleanup";
static const WCHAR *BG_TASK_NAME = L"StartupManager_Background";

typedef struct {
    WCHAR *dir, *mainExe, *name;
    BOOL running;               /* 上次检查时主程序是否在运行 */
    DWORD pending;              /* 主程序退出的时刻，0 表示没有等待清理 */
    DWORD *tpid;                /* 主程序启动过的子进程（PID + 创建时间） */
    ULONGLONG *tct;
    int nt, ct;
    int passes;                 /* 已经清理了几轮（退出后清理两轮） */
} Rule;

static Rule *g_rules;
static int g_nrules, g_crules;

typedef struct {
    DWORD pid, ppid;
    ULONGLONG ct;
    BOOL win;
    WCHAR name[MAX_PATH];
    WCHAR path[MAX_PATH];
    WCHAR pkg[MAX_PATH];   /* 应用商店应用：所属安装包的文件夹（比如 Claude 的后台任务进程） */
} PInfo;

static WCHAR g_roots[24][MAX_PATH];
static int g_nroots;
static NOTIFYICONDATAW g_nid;
static WCHAR g_logPath[MAX_PATH];

/* 清理记录：%LOCALAPPDATA%\StartupManager\清理记录.txt */
static void InitLog(void)
{
    WCHAR dir[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, dir))) return;
    PathAppendW(dir, L"StartupManager");
    CreateDirectoryW(dir, NULL);
    PathCombineW(g_logPath, dir, L"清理记录.txt");
}

static void LogLine(const WCHAR *fmt, ...)
{
    WCHAR buf[2048], line[2200];
    char u8[6600];
    SYSTEMTIME st;
    va_list ap;
    HANDLE h;
    int n;
    DWORD wr;
    if (!g_logPath[0]) return;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, 2048, _TRUNCATE, fmt, ap);
    va_end(ap);
    GetLocalTime(&st);
    swprintf_s(line, 2200, L"%04d-%02d-%02d %02d:%02d:%02d  %ls\r\n",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, buf);
    n = WideCharToMultiByte(CP_UTF8, 0, line, -1, u8, sizeof(u8), NULL, NULL);
    if (n <= 1) return;
    h = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (GetFileSize(h, NULL) == 0) {
        static const BYTE bom[3] = {0xEF, 0xBB, 0xBF};
        WriteFile(h, bom, 3, &wr, NULL);
    }
    WriteFile(h, u8, (DWORD)(n - 1), &wr, NULL);
    CloseHandle(h);
}

static void ErrText(DWORD err, WCHAR *out, int cch)
{
    size_t n;
    out[0] = 0;
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err, 0, out, cch, NULL);
    n = wcslen(out);
    while (n && (out[n - 1] == L'\r' || out[n - 1] == L'\n' || out[n - 1] == L' ')) out[--n] = 0;
}

/* 管理员的“调试”权限：可以结束以系统身份运行的第三方进程 */
static void EnableDebugPriv(void)
{
    HANDLE tok;
    TOKEN_PRIVILEGES tp;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(NULL, SE_DEBUG_NAME, &tp.Privileges[0].Luid))
        AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), NULL, NULL);
    CloseHandle(tok);
}

static void InitRoots(void)
{
    static const WCHAR *ev[] = {
        L"%ProgramFiles%", L"%ProgramFiles(x86)%", L"%ProgramData%", L"%LOCALAPPDATA%", L"%APPDATA%",
        L"%LOCALAPPDATA%\\Programs", L"%USERPROFILE%", L"%CommonProgramFiles%", L"%CommonProgramFiles(x86)%",
        L"%USERPROFILE%\\Desktop", L"%USERPROFILE%\\Downloads", L"%USERPROFILE%\\Documents", L"%PUBLIC%",
        L"%LOCALAPPDATA%\\Temp", L"%SystemDrive%\\Users", L"%ProgramFiles%\\WindowsApps"};
    size_t i;
    g_nroots = 0;
    for (i = 0; i < sizeof(ev) / sizeof(ev[0]) && g_nroots < 24; i++) {
        WCHAR t[MAX_PATH];
        ExpandEnvironmentStringsW(ev[i], t, MAX_PATH);
        if (wcschr(t, L'%')) continue;
        PathRemoveBackslashW(t);
        lstrcpynW(g_roots[g_nroots++], t, MAX_PATH);
    }
}

/* 是不是不能当作“软件文件夹”的公共目录 */
static BOOL IsRootDir(const WCHAR *d)
{
    WCHAR t[MAX_PATH];
    int i;
    lstrcpynW(t, d, MAX_PATH);
    PathRemoveBackslashW(t);
    if (wcslen(t) <= 3 || PathIsRootW(t)) return TRUE;
    if (IsUnder(t, g_windir)) return TRUE;
    for (i = 0; i < g_nroots; i++)
        if (!_wcsicmp(t, g_roots[i])) return TRUE;
    return FALSE;
}

static BOOL GenericDirName(const WCHAR *n)
{
    static const WCHAR *g[] = {L"bin", L"bin64", L"bin32", L"x64", L"x86", L"amd64", L"win64", L"win32",
                               L"app", L"application", L"current", L"program", L"resources", L"runtime", L"lib"};
    size_t i;
    if (iswdigit(n[0]) || !_wcsnicmp(n, L"app-", 4)) return TRUE;
    for (i = 0; i < sizeof(g) / sizeof(g[0]); i++)
        if (!_wcsicmp(n, g[i])) return TRUE;
    return FALSE;
}

/* 没有安装信息时，按程序所在文件夹推断软件文件夹 */
static void FallbackDir(const WCHAR *path, WCHAR *out)
{
    int i;
    lstrcpynW(out, path, MAX_PATH);
    PathRemoveFileSpecW(out);
    for (i = 0; i < 4; i++) {
        WCHAR parent[MAX_PATH];
        lstrcpynW(parent, out, MAX_PATH);
        if (!PathRemoveFileSpecW(parent) || IsRootDir(parent)) break;
        if (!GenericDirName(PathFindFileNameW(out))) break;
        lstrcpynW(out, parent, MAX_PATH);
    }
}

static int Snap(PInfo **out)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PInfo *p = NULL;
    int n = 0, cap = 0;
    PROCESSENTRY32W pe;
    *out = NULL;
    if (snap == INVALID_HANDLE_VALUE) return 0;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            HANDLE h;
            if (n == cap) {
                int nc = cap ? cap * 2 : 256;
                PInfo *q = (PInfo *)realloc(p, nc * sizeof(PInfo));
                if (!q) break;
                p = q;
                cap = nc;
            }
            memset(&p[n], 0, sizeof(PInfo));
            p[n].pid = pe.th32ProcessID;
            p[n].ppid = pe.th32ParentProcessID;
            lstrcpynW(p[n].name, pe.szExeFile, MAX_PATH);
            h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (h) {
                DWORD sz = MAX_PATH;
                FILETIME c, e, k, u;
                if (!QueryFullProcessImageNameW(h, 0, p[n].path, &sz)) p[n].path[0] = 0;
                {
                    /* 有些进程是 Windows 的宿主程序（在 C:\Windows 里），但属于某个应用商店应用 */
                    WCHAR full[PACKAGE_FULL_NAME_MAX_LENGTH + 1];
                    UINT32 fl = PACKAGE_FULL_NAME_MAX_LENGTH + 1, pl = MAX_PATH;
                    if (GetPackageFullName(h, &fl, full) == ERROR_SUCCESS &&
                        GetPackagePathByFullName(full, &pl, p[n].pkg) == ERROR_SUCCESS)
                        PathRemoveBackslashW(p[n].pkg);
                    else
                        p[n].pkg[0] = 0;
                }
                if (GetProcessTimes(h, &c, &e, &k, &u))
                    p[n].ct = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
                CloseHandle(h);
            }
            n++;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    *out = p;
    return n;
}

static int SvcPids(DWORD **out)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE | SC_MANAGER_CONNECT);
    DWORD need = 0, cnt = 0, res = 0, i;
    BYTE *b;
    int n = 0;
    *out = NULL;
    if (!scm) return 0;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, NULL, 0, &need, &cnt, &res, NULL);
    b = (BYTE *)malloc(need + 4096);
    res = 0;
    if (b && EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, b, need + 4096, &need, &cnt, &res, NULL)) {
        ENUM_SERVICE_STATUS_PROCESSW *es = (ENUM_SERVICE_STATUS_PROCESSW *)b;
        *out = (DWORD *)malloc((cnt + 1) * sizeof(DWORD));
        if (*out)
            for (i = 0; i < cnt; i++)
                if (es[i].ServiceStatusProcess.dwProcessId) (*out)[n++] = es[i].ServiceStatusProcess.dwProcessId;
    }
    free(b);
    CloseServiceHandle(scm);
    return n;
}

typedef struct { PInfo *p; int n; } WinCtx;
static BOOL CALLBACK WinEnum(HWND h, LPARAM lp)
{
    WinCtx *c = (WinCtx *)lp;
    DWORD pid = 0;
    int i;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || GetWindowTextLengthW(h) == 0) return TRUE;
    GetWindowThreadProcessId(h, &pid);
    for (i = 0; i < c->n; i++)
        if (c->p[i].pid == pid) c->p[i].win = TRUE;
    return TRUE;
}

/* 允许结束的进程：除了 Windows 自身（C:\Windows 里的程序）和本程序，全部可以。
   服务和应用商店应用也包括在内。 */
static BOOL Killable(const PInfo *p, const DWORD *svc, int nsvc)
{
    (void)svc;
    (void)nsvc;
    if (p->pid <= 4 || p->pid == GetCurrentProcessId() || !p->path[0]) return FALSE;
    if (g_selfExe[0] && !_wcsicmp(p->path, g_selfExe)) return FALSE;
    /* C:\Windows 里的程序：只有属于某个（非 Windows 自带的）应用商店应用时才算这个软件的进程 */
    if (IsUnder(p->path, g_windir)) return p->pkg[0] && !IsUnder(p->pkg, g_windir);
    return TRUE;
}

static BOOL IsSvcPid(DWORD pid, const DWORD *svc, int nsvc)
{
    int i;
    for (i = 0; i < nsvc; i++)
        if (svc[i] == pid) return TRUE;
    return FALSE;
}

/* 用“停止服务”的正常方式停止这个进程里运行的服务，等它退出；成功返回 TRUE。
   不强制结束服务进程：强制结束会被 Windows 当成服务崩溃，可能被自动重启。 */
static BOOL StopSvcsInPid(DWORD pid, const WCHAR *exe)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE | SC_MANAGER_CONNECT);
    DWORD need = 0, cnt = 0, res = 0, i;
    BYTE *b;
    HANDLE h;
    BOOL gone = FALSE, sent = FALSE;
    WCHAR et[300];
    if (!scm) {
        ErrText(GetLastError(), et, 300);
        LogLine(L"    无法打开服务管理器：%ls", et);
        return FALSE;
    }
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, NULL, 0, &need, &cnt, &res, NULL);
    b = (BYTE *)malloc(need + 4096);
    res = 0;
    if (b && EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, b, need + 4096, &need, &cnt, &res, NULL)) {
        ENUM_SERVICE_STATUS_PROCESSW *es = (ENUM_SERVICE_STATUS_PROCESSW *)b;
        for (i = 0; i < cnt; i++) {
            SC_HANDLE sv;
            SERVICE_STATUS ss;
            DWORD err;
            if (es[i].ServiceStatusProcess.dwProcessId != pid) continue;
            sv = OpenServiceW(scm, es[i].lpServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS);
            if (!sv) {
                err = GetLastError();
                ErrText(err, et, 300);
                LogLine(L"    停止服务 %ls（%ls，PID %lu）失败：无法打开服务，错误 %lu %ls", es[i].lpServiceName, exe, pid, err, et);
                continue;
            }
            if (ControlService(sv, SERVICE_CONTROL_STOP, &ss)) {
                sent = TRUE;
                LogLine(L"    已发送停止命令：服务 %ls（%ls，PID %lu）", es[i].lpServiceName, exe, pid);
            } else {
                err = GetLastError();
                ErrText(err, et, 300);
                LogLine(L"    停止服务 %ls（%ls，PID %lu）失败：错误 %lu %ls", es[i].lpServiceName, exe, pid, err, et);
            }
            CloseServiceHandle(sv);
        }
    }
    free(b);
    CloseServiceHandle(scm);
    if (!sent) return FALSE;
    h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return TRUE;
    gone = WaitForSingleObject(h, 10000) == WAIT_OBJECT_0;
    CloseHandle(h);
    LogLine(gone ? L"    %ls（PID %lu）已退出" : L"    %ls（PID %lu）10 秒内没有退出", exe, pid);
    return gone;
}

/* 应用包的文件夹名带版本号（WindowsApps\名称_版本_架构__发行商ID），更新或重装后会变。
   这里取出“名称|发行商ID”，用来认出同一个软件。 */
static BOOL PkgId(const WCHAR *path, WCHAR *out, int cch)
{
    const WCHAR *p, *seg, *end, *u1, *u2;
    WCHAR buf[MAX_PATH];
    size_t n;
    if (!path) return FALSE;
    for (p = path; *p; p++)
        if (!_wcsnicmp(p, L"\\WindowsApps\\", 13)) break;
    if (!*p) return FALSE;
    seg = p + 13;
    end = wcschr(seg, L'\\');
    n = end ? (size_t)(end - seg) : wcslen(seg);
    if (!n || n >= MAX_PATH) return FALSE;
    wmemcpy(buf, seg, n);
    buf[n] = 0;
    u1 = wcschr(buf, L'_');
    u2 = wcsrchr(buf, L'_');
    if (!u1 || !u2 || u1 == u2 || !u2[1]) return FALSE;
    swprintf_s(out, cch, L"%.*ls|%ls", (int)(u1 - buf), buf, u2 + 1);
    return TRUE;
}

/* 两个软件文件夹是不是同一个软件（应用包忽略版本号） */
static BOOL SameDir(const WCHAR *a, const WCHAR *b)
{
    WCHAR ka[MAX_PATH], kb[MAX_PATH];
    if (PkgId(a, ka, MAX_PATH) && PkgId(b, kb, MAX_PATH)) return !_wcsicmp(ka, kb);
    return !_wcsicmp(a, b);
}

/* path 是否在软件文件夹 dir 里（应用包忽略版本号） */
static BOOL UnderDir(const WCHAR *path, const WCHAR *dir)
{
    WCHAR ka[MAX_PATH], kb[MAX_PATH];
    if (PkgId(dir, kb, MAX_PATH)) return PkgId(path, ka, MAX_PATH) && !_wcsicmp(ka, kb);
    return IsUnder(path, dir);
}

static Rule *RuleFind(const WCHAR *dir)
{
    int i;
    for (i = 0; i < g_nrules; i++)
        if (SameDir(g_rules[i].dir, dir)) return &g_rules[i];
    return NULL;
}

static Rule *RuleAdd(const WCHAR *dir, const WCHAR *mainExe, const WCHAR *name)
{
    Rule *r;
    if (g_nrules == g_crules) {
        int nc = g_crules ? g_crules * 2 : 8;
        Rule *nr = (Rule *)realloc(g_rules, nc * sizeof(Rule));
        if (!nr) return NULL;
        g_rules = nr;
        g_crules = nc;
    }
    r = &g_rules[g_nrules++];
    memset(r, 0, sizeof(*r));
    r->dir = Dup(dir);
    r->mainExe = Dup(mainExe);
    r->name = Dup(name);
    return r;
}

static void RuleFree(Rule *r)
{
    free(r->dir); free(r->mainExe); free(r->name); free(r->tpid); free(r->tct);
}

static void LoadRules(void)
{
    HKEY k;
    DWORD i;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, CLEAN_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    for (i = 0; i < 1000; i++) {
        WCHAR nm[MAX_PATH];
        DWORD nl = MAX_PATH, ty = 0;
        WCHAR *v, *bar;
        LONG r = RegEnumValueW(k, i, nm, &nl, NULL, &ty, NULL, NULL);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS || ty != REG_SZ || !nm[0]) continue;
        v = RegStr(k, nm);
        if (!v) continue;
        bar = wcschr(v, L'|');
        if (bar) {
            *bar = 0;
            RuleAdd(nm, v, bar + 1);
        }
        free(v);
    }
    RegCloseKey(k);
}

static BOOL SaveRule(const WCHAR *dir, const WCHAR *mainExe, const WCHAR *name)
{
    HKEY k;
    WCHAR *v;
    LONG r = RegCreateKeyExW(HKEY_CURRENT_USER, CLEAN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL);
    if (r != ERROR_SUCCESS) { ErrBox(L"无法保存设置。", (DWORD)r); return FALSE; }
    v = Fmt(L"%ls|%ls", mainExe, name);
    r = RegSetValueExW(k, dir, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof(WCHAR)));
    free(v);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS) { ErrBox(L"无法保存设置。", (DWORD)r); return FALSE; }
    return TRUE;
}

/* 删除这个软件的所有规则（同一个应用包的旧版本规则也一起删掉） */
static void DeleteRule(const WCHAR *dir)
{
    HKEY k = NULL;
    int i;
    RegOpenKeyExW(HKEY_CURRENT_USER, CLEAN_KEY, 0, KEY_SET_VALUE, &k);
    for (i = 0; i < g_nrules;) {
        if (!SameDir(g_rules[i].dir, dir)) { i++; continue; }
        if (k) RegDeleteValueW(k, g_rules[i].dir);
        RuleFree(&g_rules[i]);
        memmove(&g_rules[i], &g_rules[i + 1], (g_nrules - i - 1) * sizeof(Rule));
        g_nrules--;
    }
    if (k) {
        RegDeleteValueW(k, dir);
        RegCloseKey(k);
    }
}

static BOOL InDir(const PInfo *p, const WCHAR *dir)
{
    return UnderDir(p->path, dir) || (p->pkg[0] && UnderDir(p->pkg, dir));
}

static BOOL IsMainProc(const Rule *r, const PInfo *p)
{
    return !_wcsicmp(p->name, r->mainExe) && InDir(p, r->dir);
}

static BOOL RuleMainRunning(const Rule *r, const PInfo *P, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (IsMainProc(r, &P[i])) return TRUE;
    return FALSE;
}

/* 记录主程序启动的所有子孙进程（不管它们在哪个文件夹） */
static void RuleTrack(Rule *r, const PInfo *P, int n)
{
    char *in = (char *)calloc(n + 1, 1);
    int i, j, k, changed = 1;
    if (!in) return;
    for (i = 0; i < n; i++)
        if (IsMainProc(r, &P[i])) in[i] = 1;
    while (changed) {
        changed = 0;
        for (i = 0; i < n; i++) {
            if (in[i] || !P[i].ct) continue;
            for (j = 0; j < n; j++) {
                if (in[j] && P[j].pid == P[i].ppid && P[j].ct && P[j].ct <= P[i].ct) {
                    in[i] = 1;
                    changed = 1;
                    break;
                }
            }
        }
    }
    /* 去掉已经结束的 */
    for (i = 0, k = 0; i < r->nt; i++) {
        BOOL alive = FALSE;
        for (j = 0; j < n; j++)
            if (P[j].pid == r->tpid[i] && P[j].ct == r->tct[i]) { alive = TRUE; break; }
        if (alive) { r->tpid[k] = r->tpid[i]; r->tct[k] = r->tct[i]; k++; }
    }
    r->nt = k;
    for (i = 0; i < n; i++) {
        BOOL have = FALSE;
        if (!in[i] || IsMainProc(r, &P[i])) continue;
        for (j = 0; j < r->nt; j++)
            if (r->tpid[j] == P[i].pid && r->tct[j] == P[i].ct) { have = TRUE; break; }
        if (have) continue;
        if (r->nt == r->ct) {
            int nc = r->ct ? r->ct * 2 : 32;
            DWORD *np = (DWORD *)realloc(r->tpid, nc * sizeof(DWORD));
            ULONGLONG *nct;
            if (!np) break;
            r->tpid = np;
            nct = (ULONGLONG *)realloc(r->tct, nc * sizeof(ULONGLONG));
            if (!nct) break;
            r->tct = nct;
            r->ct = nc;
        }
        r->tpid[r->nt] = P[i].pid;
        r->tct[r->nt] = P[i].ct;
        r->nt++;
    }
    free(in);
}

static BOOL RuleHit(const Rule *r, const PInfo *p)
{
    int j;
    if (InDir(p, r->dir)) return TRUE;
    for (j = 0; j < r->nt; j++)
        if (r->tpid[j] == p->pid && r->tct[j] == p->ct) return TRUE;
    return FALSE;
}

static int RuleLeftovers(const Rule *r, const PInfo *P, int n)
{
    DWORD *svc = NULL;
    int ns = SvcPids(&svc), i, c = 0;
    for (i = 0; i < n; i++)
        if (RuleHit(r, &P[i]) && Killable(&P[i], svc, ns)) c++;
    free(svc);
    return c;
}

/* 结束残留进程，返回结束的个数；*fail 返回结束不了的个数 */
static int RuleClean(Rule *r, const PInfo *P, int n, WCHAR *names, int cch, int *fail)
{
    DWORD *svc = NULL;
    int ns = SvcPids(&svc), i, killed = 0, bad = 0;
    names[0] = 0;
    for (i = 0; i < n; i++) {
        BOOL done = FALSE;
        if (!RuleHit(r, &P[i]) || !Killable(&P[i], svc, ns)) continue;
        if (IsSvcPid(P[i].pid, svc, ns)) {
            done = StopSvcsInPid(P[i].pid, P[i].name);
        } else {
            HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, P[i].pid);
            WCHAR et[300];
            if (!h) {
                DWORD err = GetLastError();
                ErrText(err, et, 300);
                LogLine(L"    结束 %ls（PID %lu）失败：无法打开进程，错误 %lu %ls", P[i].name, P[i].pid, err, et);
            } else {
                done = TerminateProcess(h, 1);
                if (done) {
                    LogLine(L"    已结束 %ls（PID %lu）", P[i].name, P[i].pid);
                } else {
                    DWORD err = GetLastError();
                    ErrText(err, et, 300);
                    LogLine(L"    结束 %ls（PID %lu）失败：错误 %lu %ls", P[i].name, P[i].pid, err, et);
                }
                CloseHandle(h);
            }
        }
        if (done) {
            killed++;
            if (!ContainsI(names, P[i].name) && wcslen(names) + wcslen(P[i].name) + 2 < (size_t)cch) {
                if (names[0]) wcscat_s(names, cch, L"、");
                wcscat_s(names, cch, P[i].name);
            }
        } else {
            bad++;
        }
    }
    free(svc);
    r->nt = 0;
    if (fail) *fail = bad;
    return killed;
}

/* 按用户要求不在任务栏右下角显示图标：程序只作为后台进程运行 */
#define NO_TRAY_ICON 1

static void TrayAdd(void)
{
    if (NO_TRAY_ICON || g_trayAdded) return;
    memset(&g_nid, 0, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    if (FAILED(LoadIconMetric(g_inst, MAKEINTRESOURCEW(1), LIM_SMALL, &g_nid.hIcon)))
        g_nid.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    lstrcpynW(g_nid.szTip, APP_TITLE L"（正在监视软件退出）", 128);
    if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
        g_nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
        g_trayAdded = TRUE;
    }
}

static void TrayRemove(void)
{
    if (!g_trayAdded) return;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_trayAdded = FALSE;
}

static void Notify(const WCHAR *title, const WCHAR *text)
{
    NOTIFYICONDATAW n;
    TrayAdd();
    if (!g_trayAdded) return;
    n = g_nid;
    n.uFlags = NIF_INFO;
    lstrcpynW(n.szInfoTitle, title, 64);
    lstrcpynW(n.szInfo, text, 256);
    n.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

/* 删掉“主程序是服务”的规则：服务会被软件自己停下又重启，被当成“退出”就会误杀正在用的软件 */
static void DropServiceRules(void)
{
    SC_HANDLE scm;
    DWORD need = 0, cnt = 0, res = 0, i;
    BYTE *b;
    int j;
    if (!g_nrules) return;
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE | SC_MANAGER_CONNECT);
    if (!scm) return;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, NULL, 0, &need, &cnt, &res, NULL);
    b = (BYTE *)malloc(need + 4096);
    res = 0;
    if (b && EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, b, need + 4096, &need, &cnt, &res, NULL)) {
        ENUM_SERVICE_STATUS_PROCESSW *es = (ENUM_SERVICE_STATUS_PROCESSW *)b;
        for (i = 0; i < cnt; i++) {
            SC_HANDLE h = OpenServiceW(scm, es[i].lpServiceName, SERVICE_QUERY_CONFIG);
            DWORD n2 = 0;
            QUERY_SERVICE_CONFIGW *qc;
            WCHAR *exe = NULL;
            if (!h) continue;
            QueryServiceConfigW(h, NULL, 0, &n2);
            qc = n2 ? (QUERY_SERVICE_CONFIGW *)malloc(n2) : NULL;
            if (qc && QueryServiceConfigW(h, qc, n2, &n2) && qc->lpBinaryPathName) exe = CmdToExe(qc->lpBinaryPathName);
            free(qc);
            CloseServiceHandle(h);
            if (!exe) continue;
            for (j = 0; j < g_nrules;) {
                Rule *r = &g_rules[j];
                if (!_wcsicmp(PathFindFileNameW(exe), r->mainExe) && UnderDir(exe, r->dir)) {
                    HKEY k;
                    LogLine(L"删除了一条有问题的规则：“%ls”的主程序 %ls 是一个服务（会被软件自己停下又重启），用它当主程序会误把正在用的软件关掉",
                            r->name, r->mainExe);
                    if (RegOpenKeyExW(HKEY_CURRENT_USER, CLEAN_KEY, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
                        RegDeleteValueW(k, r->dir);
                        RegCloseKey(k);
                    }
                    RuleFree(r);
                    memmove(&g_rules[j], &g_rules[j + 1], (g_nrules - j - 1) * sizeof(Rule));
                    g_nrules--;
                } else {
                    j++;
                }
            }
            free(exe);
        }
    }
    free(b);
    CloseServiceHandle(scm);
}

/* 这个软件现在是不是还在用：有窗口开着，或者同一个软件的另一条规则的主程序还在运行 */
static BOOL SoftwareInUse(const Rule *r, PInfo *P, int n)
{
    WinCtx wc;
    int i;
    for (i = 0; i < g_nrules; i++)
        if (&g_rules[i] != r && SameDir(g_rules[i].dir, r->dir) && RuleMainRunning(&g_rules[i], P, n)) return TRUE;
    wc.p = P;
    wc.n = n;
    for (i = 0; i < n; i++) P[i].win = FALSE;
    EnumWindows(WinEnum, (LPARAM)&wc);
    for (i = 0; i < n; i++)
        if (P[i].win && InDir(&P[i], r->dir)) return TRUE;
    return FALSE;
}

/* 每 2 秒检查一次 */
static void Poll(void)
{
    PInfo *P = NULL;
    int n, i;
    if (!g_nrules) return;
    n = Snap(&P);
    if (!n) { free(P); return; }
    for (i = 0; i < g_nrules; i++) {
        Rule *r = &g_rules[i];
        if (RuleMainRunning(r, P, n)) {
            r->running = TRUE;
            r->pending = 0;
            r->passes = 0;
            RuleTrack(r, P, n);
        } else if (r->running) {
            r->running = FALSE;
            r->pending = GetTickCount();
            if (!r->pending) r->pending = 1;
            r->passes = 0;
            LogLine(L"“%ls”的主程序 %ls 已退出，3 秒后清理残留进程", r->name, r->mainExe);
        } else if (r->pending && GetTickCount() - r->pending >= 3000 && SoftwareInUse(r, P, n)) {
            LogLine(L"“%ls”还有窗口开着（软件还在使用中），这次不清理", r->name);
            r->pending = 0;
            r->passes = 0;
        } else if (r->pending && GetTickCount() - r->pending >= 3000) {
            WCHAR names[300];
            int fail = 0, k;
            LogLine(L"第 %d 轮清理“%ls”：", r->passes + 1, r->name);
            k = RuleClean(r, P, n, names, 300, &fail);
            LogLine(L"    本轮结束 %d 个，失败 %d 个", k, fail);
            r->passes++;
            /* 清理两轮：第二轮隔 3 秒，把又冒出来的进程也清掉 */
            if (r->passes < 2) {
                r->pending = GetTickCount();
                if (!r->pending) r->pending = 1;
            } else {
                r->pending = 0;
                r->passes = 0;
            }
            if (k > 0 || fail > 0) {
                WCHAR *m = fail ? Fmt(L"“%ls”已退出：结束了 %d 个残留进程，%d 个结束不了。打开本程序，点“清理记录”可以查看原因。", r->name, k, fail)
                                : Fmt(L"“%ls”已退出，已结束 %d 个残留进程：%ls", r->name, k, names);
                Notify(L"退出清理", m);
                free(m);
                g_dirty[2] = TRUE;
            }
        }
    }
    free(P);
}

/* 开机登录后在后台运行本程序（计划任务，管理员权限） */
static BOOL BgTaskExists(void)
{
    ITaskService *ts = TaskSvc();
    ITaskFolder *root = NULL;
    IRegisteredTask *t = NULL;
    BOOL ok = FALSE;
    BSTR rp, tp;
    if (!ts) return FALSE;
    rp = SysAllocString(L"\\");
    tp = SysAllocString(BG_TASK_NAME);
    if (SUCCEEDED(ITaskService_GetFolder(ts, rp, &root)) && root) {
        if (SUCCEEDED(ITaskFolder_GetTask(root, tp, &t)) && t) {
            ok = TRUE;
            IRegisteredTask_Release(t);
        }
        ITaskFolder_Release(root);
    }
    SysFreeString(rp);
    SysFreeString(tp);
    return ok;
}

static void XmlEsc(const WCHAR *s, WCHAR *out, int cch)
{
    int o = 0;
    for (; *s && o < cch - 7; s++) {
        const WCHAR *rep = *s == L'&' ? L"&amp;" : *s == L'<' ? L"&lt;" : *s == L'>' ? L"&gt;" : NULL;
        if (rep) { while (*rep) out[o++] = *rep++; }
        else out[o++] = *s;
    }
    out[o] = 0;
}

static BOOL BgTaskSet(BOOL on)
{
    ITaskService *ts = TaskSvc();
    ITaskFolder *root = NULL;
    BSTR rp, bn;
    HRESULT hr = E_FAIL;
    if (!ts) { ErrBox(L"无法连接任务计划程序。", ERROR_SERVICE_NOT_ACTIVE); return FALSE; }
    rp = SysAllocString(L"\\");
    bn = SysAllocString(BG_TASK_NAME);
    if (SUCCEEDED(ITaskService_GetFolder(ts, rp, &root)) && root) {
        if (on) {
            WCHAR user[256], uesc[512], pesc[MAX_PATH * 2];
            WCHAR *xml;
            BSTR bx;
            VARIANT e;
            IRegisteredTask *t = NULL;
            ExpandEnvironmentStringsW(L"%USERDOMAIN%\\%USERNAME%", user, 256);
            XmlEsc(user, uesc, 512);
            XmlEsc(g_selfExe, pesc, MAX_PATH * 2);
            xml = Fmt(L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>"
                      L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
                      L"<RegistrationInfo><Description>软件与进程开机启动控制：登录后在后台运行，软件退出时清理残留进程</Description></RegistrationInfo>"
                      L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>%ls</UserId></LogonTrigger></Triggers>"
                      L"<Principals><Principal id=\"Author\"><UserId>%ls</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>"
                      L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
                      L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>7</Priority></Settings>"
                      L"<Actions Context=\"Author\"><Exec><Command>%ls</Command><Arguments>/tray</Arguments></Exec></Actions></Task>",
                      uesc, uesc, pesc);
            bx = SysAllocString(xml);
            VariantInit(&e);
            hr = ITaskFolder_RegisterTask(root, bn, bx, TASK_CREATE_OR_UPDATE, e, e, TASK_LOGON_INTERACTIVE_TOKEN, e, &t);
            if (t) IRegisteredTask_Release(t);
            SysFreeString(bx);
            free(xml);
        } else {
            hr = ITaskFolder_DeleteTask(root, bn, 0);
        }
        ITaskFolder_Release(root);
    }
    SysFreeString(rp);
    SysFreeString(bn);
    if (FAILED(hr)) {
        ErrBox(on ? L"无法设置开机后台运行。" : L"无法取消开机后台运行。",
               (DWORD)(HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : hr));
        return FALSE;
    }
    return TRUE;
}

typedef struct { WCHAR dir[MAX_PATH]; WCHAR name[260]; int alive; } Grp;

static WCHAR *GroupNote(const Row *r)
{
    if (r->on)
        return Fmt(L"已开启：%ls 退出后，自动结束这个软件文件夹里的其余进程（包括服务），以及它启动过的子进程。", r->c2);
    if (r->grp == 2)
        return Dup(L"这个软件没有窗口，只有进程在后台运行，可能是软件退出后留下的。勾选后选择它的主程序，可以马上结束这些进程，以后也会自动清理。");
    return Fmt(L"勾选后：%ls 退出时，会自动结束这个软件留在后台的其余进程。", r->c2);
}

static void BuildGroups(void)
{
    Rows *rs = &g_rows[2], apps;
    PInfo *P = NULL;
    DWORD *svc = NULL;
    Grp *G = NULL;
    int *gi;
    int n, ns, i, j, ng = 0, cg = 0;
    WinCtx wc;

    FreeRows(rs);
    memset(&apps, 0, sizeof(apps));
    LoadUninstall(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY, &apps);
    LoadUninstall(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY, &apps);
    LoadUninstall(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, &apps);
    n = Snap(&P);
    ns = SvcPids(&svc);
    wc.p = P;
    wc.n = n;
    EnumWindows(WinEnum, (LPARAM)&wc);
    gi = (int *)malloc((n + 1) * sizeof(int));
    if (!gi) { free(P); free(svc); FreeRows(&apps); return; }

    /* 1. 每个进程归到一个软件文件夹 */
    for (i = 0; i < n; i++) {
        WCHAR dir[MAX_PATH] = L"", name[260] = L"";
        gi[i] = -1;
        if (!Killable(&P[i], svc, ns)) continue;
        for (j = 0; j < g_nrules; j++) {
            if (InDir(&P[i], g_rules[j].dir)) {
                lstrcpynW(dir, g_rules[j].dir, MAX_PATH);
                lstrcpynW(name, g_rules[j].name, 260);
                break;
            }
        }
        if (!dir[0] && P[i].pkg[0]) {
            lstrcpynW(dir, P[i].pkg, MAX_PATH);
            lstrcpynW(name, PathFindFileNameW(P[i].pkg), 260);
        }
        if (!dir[0]) {
            size_t best = 0;
            for (j = 0; j < apps.n; j++) {
                WCHAR d[MAX_PATH];
                if (!apps.r[j].dir || !apps.r[j].dir[0]) continue;
                lstrcpynW(d, apps.r[j].dir, MAX_PATH);
                PathRemoveBackslashW(d);
                if (BadInstallDir(d) || IsRootDir(d) || ContainsI(d, L"\\Common Files")) continue;
                if (IsUnder(P[i].path, d) && wcslen(d) > best) {
                    best = wcslen(d);
                    lstrcpynW(dir, d, MAX_PATH);
                    lstrcpynW(name, apps.r[j].name, 260);
                }
            }
        }
        if (!dir[0]) {
            FallbackDir(P[i].path, dir);
            lstrcpynW(name, PathFindFileNameW(dir), 260);
        }
        if (IsRootDir(dir)) {
            lstrcpynW(dir, P[i].path, MAX_PATH);
            lstrcpynW(name, P[i].name, 260);
        }
        for (j = 0; j < ng; j++)
            if (!_wcsicmp(G[j].dir, dir)) break;
        if (j == ng) {
            if (ng == cg) {
                int nc = cg ? cg * 2 : 64;
                Grp *g2 = (Grp *)realloc(G, nc * sizeof(Grp));
                if (!g2) continue;
                G = g2;
                cg = nc;
            }
            memset(&G[ng], 0, sizeof(Grp));
            lstrcpynW(G[ng].dir, dir, MAX_PATH);
            lstrcpynW(G[ng].name, name, 260);
            G[ng].alive = 1;
            ng++;
        }
        gi[i] = j;
    }

    /* 2. 嵌套的文件夹合并到外层 */
    for (j = 0; j < ng; j++) {
        int best = -1, k;
        size_t bl = 0;
        if (RuleFind(G[j].dir)) continue;
        for (k = 0; k < ng; k++) {
            size_t l;
            if (k == j || !G[k].alive) continue;
            l = wcslen(G[k].dir);
            if (l < wcslen(G[j].dir) && IsUnder(G[j].dir, G[k].dir) && (best < 0 || l < bl)) {
                best = k;
                bl = l;
            }
        }
        if (best >= 0) {
            for (i = 0; i < n; i++)
                if (gi[i] == j) gi[i] = best;
            G[j].alive = 0;
        }
    }

    /* 3. 生成列表 */
    for (j = 0; j < ng; j++) {
        WCHAR exes[1024] = L"|", picks[1024] = L"|", sum[400] = L"", mainExe[MAX_PATH] = L"";
        int cnt = 0, bestScore = -1, nsv = 0;
        BOOL anyWin = FALSE;
        Rule *ru;
        Row *r;
        if (!G[j].alive) continue;
        for (i = 0; i < n; i++) {
            WCHAR tag[MAX_PATH + 2];
            int root = 1, k, sc;
            BOOL isv;
            if (gi[i] != j) continue;
            cnt++;
            if (P[i].win) anyWin = TRUE;
            isv = IsSvcPid(P[i].pid, svc, ns);
            if (isv) nsv++;
            swprintf_s(tag, MAX_PATH + 2, L"|%ls|", P[i].name);
            if (!ContainsI(exes, tag) && wcslen(exes) + wcslen(P[i].name) + 2 < 1024) {
                wcscat_s(exes, 1024, P[i].name);
                wcscat_s(exes, 1024, L"|");
            }
            /* 服务一直在后台运行、不会“退出”，不能当主程序 */
            if (!isv && !ContainsI(picks, tag) && wcslen(picks) + wcslen(P[i].name) + 2 < 1024) {
                wcscat_s(picks, 1024, P[i].name);
                wcscat_s(picks, 1024, L"|");
            }
            for (k = 0; k < n; k++)
                if (gi[k] == j && P[k].pid == P[i].ppid && P[k].ct && P[k].ct <= P[i].ct) { root = 0; break; }
            sc = isv ? -1 : root * 2 + (P[i].win ? 4 : 0);
            if (sc > bestScore) {
                bestScore = sc;
                lstrcpynW(mainExe, P[i].name, MAX_PATH);
            }
        }
        if (!cnt) continue;
        if (!mainExe[0]) lstrcpynW(mainExe, L"—", MAX_PATH);
        {
            WCHAR tmp[1024], *ctx = NULL, *tok;
            lstrcpynW(tmp, exes, 1024);
            tok = wcstok_s(tmp, L"|", &ctx);
            while (tok) {
                int c = 0;
                WCHAR part[MAX_PATH + 16];
                for (i = 0; i < n; i++)
                    if (gi[i] == j && !_wcsicmp(P[i].name, tok)) c++;
                swprintf_s(part, MAX_PATH + 16, L"%ls%ls ×%d", sum[0] ? L"、" : L"", tok, c);
                if (wcslen(sum) + wcslen(part) < 380) wcscat_s(sum, 400, part);
                tok = wcstok_s(NULL, L"|", &ctx);
            }
        }
        ru = RuleFind(G[j].dir);
        r = AddRow(rs);
        if (!r) break;
        r->kind = K_GROUP;
        r->name = Dup(G[j].name);
        r->key = Dup(G[j].dir);
        r->path = Dup(G[j].dir);
        r->dir = Dup(picks);
        r->aux = cnt;
        r->on = ru != NULL;
        r->grp = anyWin ? 3 : 2;
        r->c2 = Dup(ru ? ru->mainExe : mainExe);
        r->c3 = nsv ? Fmt(L"%d 个（含 %d 个服务）：%ls", cnt, nsv, sum) : Fmt(L"%d 个：%ls", cnt, sum);
        r->note = GroupNote(r);
        /* 应用商店应用的文件夹名带版本号，只显示前面的包名 */
        if (ContainsI(G[j].dir, L"\\WindowsApps\\") && wcschr(r->name, L'_')) *wcschr(r->name, L'_') = 0;
    }

    /* 4. 已开启、但现在没有运行的软件 */
    for (j = 0; j < g_nrules; j++) {
        Row *r;
        BOOL found = FALSE;
        for (i = 0; i < rs->n; i++)
            if (SameDir(rs->r[i].key, g_rules[j].dir)) { found = TRUE; break; }
        if (found) continue;
        r = AddRow(rs);
        if (!r) break;
        r->kind = K_GROUP;
        r->name = Dup(g_rules[j].name);
        r->key = Dup(g_rules[j].dir);
        r->path = Dup(g_rules[j].dir);
        r->dir = Dup(L"|");
        r->on = TRUE;
        r->grp = 3;
        r->c2 = Dup(g_rules[j].mainExe);
        r->c3 = Dup(L"未运行");
        r->note = GroupNote(r);
    }
    free(gi);
    free(G);
    free(P);
    free(svc);
    FreeRows(&apps);
}

static BOOL Browse(const WCHAR *name, const WCHAR *dir, WCHAR *out);

/* 勾选时选择主程序 */
static BOOL PickMain(Row *r, WCHAR *out)
{
    WCHAR tmp[1024], *ctx = NULL, *tok;
    WCHAR names[32][MAX_PATH];
    int cnt = 0, cmd, i;
    HMENU m;
    POINT pt;
    lstrcpynW(out, r->c2 ? r->c2 : L"", MAX_PATH);
    lstrcpynW(tmp, r->dir ? r->dir : L"", 1024);
    tok = wcstok_s(tmp, L"|", &ctx);
    while (tok && cnt < 32) {
        lstrcpynW(names[cnt++], tok, MAX_PATH);
        tok = wcstok_s(NULL, L"|", &ctx);
    }
    /* 有窗口、只有一个程序时，不用选 */
    if (cnt == 1 && r->grp != 2) {
        lstrcpynW(out, names[0], MAX_PATH);
        return TRUE;
    }
    m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0,
                r->grp == 2 ? L"这个软件的窗口已经关了。请选择它的主程序（平时打开的那个）："
                            : L"请选择主程序（它退出时，结束其余进程）：");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    for (i = 0; i < cnt; i++) {
        AppendMenuW(m, MF_STRING, 100 + i, names[i]);
        if (r->grp != 2 && !_wcsicmp(names[i], out)) SetMenuDefaultItem(m, 100 + i, FALSE);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 99, L"浏览，选择其他程序…");
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, NULL);
    DestroyMenu(m);
    if (cmd == 99) {
        WCHAR pick[MAX_PATH], dir[MAX_PATH];
        DWORD a;
        lstrcpynW(dir, r->key ? r->key : L"", MAX_PATH);
        a = GetFileAttributesW(dir);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) PathRemoveFileSpecW(dir);
        if (!Browse(r->name, dir, pick)) return FALSE;
        if (!IsUnder(pick, r->key)) {
            MessageBoxW(g_hwnd, L"请选择这个软件文件夹里的程序。", APP_TITLE, MB_OK | MB_ICONINFORMATION);
            return FALSE;
        }
        lstrcpynW(out, PathFindFileNameW(pick), MAX_PATH);
        return TRUE;
    }
    if (cmd < 100 || cmd >= 100 + cnt) return FALSE;
    lstrcpynW(out, names[cmd - 100], MAX_PATH);
    return TRUE;
}

static BOOL ApplyGroup(Row *r, BOOL want)
{
    if (!want) {
        DeleteRule(r->key);
        return TRUE;
    }
    {
        WCHAR mainExe[MAX_PATH];
        PInfo *P = NULL;
        int n, left;
        Rule *nr;
        if (!PickMain(r, mainExe)) return FALSE;
        if (!SaveRule(r->key, mainExe, r->name)) return FALSE;
        RuleAdd(r->key, mainExe, r->name);
        SetStr(&r->c2, Dup(mainExe));
        TrayAdd();
        if (!BgTaskExists()) {
            if (MessageBoxW(g_hwnd,
                    L"退出清理需要本程序在后台运行。\n\n"
                    L"要让本程序在开机登录后自动在后台运行吗？（推荐）\n\n"
                    L"选“否”的话，每次重启电脑后要手动打开一次本程序，退出清理才会生效。",
                    APP_TITLE, MB_YESNO | MB_ICONQUESTION) == IDYES) {
                if (BgTaskSet(TRUE)) SendMessageW(g_bg, BM_SETCHECK, BST_CHECKED, 0);
            }
        }
        n = Snap(&P);
        nr = RuleFind(r->key);
        if (nr && n && !RuleMainRunning(nr, P, n)) {
            left = RuleLeftovers(nr, P, n);
            if (left > 0) {
                WCHAR *m = Fmt(L"“%ls”的主程序 %ls 现在没有运行，但还有 %d 个相关进程留在后台。\n\n要现在就结束它们吗？",
                               r->name, mainExe, left);
                if (MessageBoxW(g_hwnd, m, APP_TITLE, MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    WCHAR names[300];
                    int fail = 0, k;
                    WCHAR *m2;
                    LogLine(L"手动清理“%ls”：", r->name);
                    k = RuleClean(nr, P, n, names, 300, &fail);
                    LogLine(L"    结束 %d 个，失败 %d 个", k, fail);
                    m2 = fail ? Fmt(L"已结束 %d 个残留进程，%d 个结束不了。\n\n原因请点“清理记录”按钮查看。", k, fail)
                              : Fmt(L"已结束 %d 个残留进程：%ls", k, names);
                    MessageBoxW(g_hwnd, m2, APP_TITLE, MB_OK | MB_ICONINFORMATION);
                    free(m2);
                    SetStr(&r->c3, Dup(L"已清理残留进程"));
                }
                free(m);
            }
        } else if (nr && n) {
            nr->running = TRUE;
            RuleTrack(nr, P, n);
        }
        free(P);
    }
    return TRUE;
}

static void ShowMain(void)
{
    ShowWindow(g_hwnd, IsIconic(g_hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_hwnd);
    if (!g_uiLoaded) {
        g_uiLoaded = TRUE;
        PostMessageW(g_hwnd, WM_APP_LOAD, 0, 0);
    }
}

/* ------------------------------------------------------------------ */
/* 修改操作                                                            */
/* ------------------------------------------------------------------ */
static BOOL SetSvc(const WCHAR *name, BOOL on, BOOL regmode)
{
    SC_HANDLE scm, h;
    BOOL ok;
    if (regmode) {
        LONG r = RegSvcSetStart(name, on ? SERVICE_AUTO_START : SERVICE_DEMAND_START);
        if (r != ERROR_SUCCESS) {
            ErrBox(L"无法修改注册表里这个服务的启动方式。", (DWORD)r);
            return FALSE;
        }
        RememberManual(name, !on);
        LogLine(L"服务 %ls 的启动方式已在注册表里改为“%ls”", name, on ? L"自动" : L"手动");
        MessageBoxW(g_hwnd, on ? L"已改为开机自动启动，重启电脑后生效。"
                               : L"已改为手动启动，重启电脑后生效。\n\n以后开机时它不会自己启动，软件需要时会自己把它启动起来。软件更新后如果被改回自动，本程序会自动改回手动。",
                    APP_TITLE, MB_OK | MB_ICONINFORMATION);
        return TRUE;
    }
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) { ErrBox(L"无法打开服务管理器。", GetLastError()); return FALSE; }
    h = OpenServiceW(scm, name, SERVICE_CHANGE_CONFIG);
    if (!h) {
        ErrBox(L"无法修改这个服务（可能受系统保护）。", GetLastError());
        CloseServiceHandle(scm);
        return FALSE;
    }
    ok = ChangeServiceConfigW(h, SERVICE_NO_CHANGE, on ? SERVICE_AUTO_START : SERVICE_DEMAND_START,
                              SERVICE_NO_CHANGE, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    if (!ok) ErrBox(L"无法修改这个服务的启动类型（可能受系统保护）。", GetLastError());
    CloseServiceHandle(h);
    CloseServiceHandle(scm);
    return ok;
}

static BOOL SetTask(const WCHAR *path, BOOL on)
{
    ITaskService *ts = TaskSvc();
    ITaskFolder *root = NULL;
    IRegisteredTask *t = NULL;
    BSTR rp, tp;
    HRESULT hr = E_FAIL;
    if (!ts) { ErrBox(L"无法连接任务计划程序。", ERROR_SERVICE_NOT_ACTIVE); return FALSE; }
    rp = SysAllocString(L"\\");
    tp = SysAllocString(path);
    if (SUCCEEDED(ITaskService_GetFolder(ts, rp, &root)) && root) {
        hr = ITaskFolder_GetTask(root, tp, &t);
        if (SUCCEEDED(hr) && t) {
            hr = IRegisteredTask_put_Enabled(t, on ? VARIANT_TRUE : VARIANT_FALSE);
            IRegisteredTask_Release(t);
        }
        ITaskFolder_Release(root);
    }
    SysFreeString(rp);
    SysFreeString(tp);
    if (FAILED(hr)) {
        ErrBox(L"无法修改这个计划任务（可能受系统保护）。", (DWORD)(HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : hr));
        return FALSE;
    }
    return TRUE;
}

static BOOL Browse(const WCHAR *name, const WCHAR *dir, WCHAR *out)
{
    OPENFILENAMEW of;
    WCHAR title[300];
    memset(&of, 0, sizeof(of));
    out[0] = 0;
    swprintf_s(title, 300, L"请选择“%ls”的主程序", name ? name : L"");
    of.lStructSize = sizeof(of);
    of.hwndOwner = g_hwnd;
    of.lpstrFilter = L"程序 (*.exe)\0*.exe\0所有文件 (*.*)\0*.*\0";
    of.lpstrFile = out;
    of.nMaxFile = MAX_PATH;
    of.lpstrInitialDir = (dir && dir[0]) ? dir : g_pf;
    of.lpstrTitle = title;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&of);
}

static BOOL Apply(Row *r, BOOL want)
{
    if (r->lock == 2) {
        WCHAR *m = Fmt(L"“%ls”不能更改。\n\n%ls", r->name, r->note ? r->note : L"");
        MessageBoxW(g_hwnd, m, APP_TITLE, MB_OK | MB_ICONINFORMATION);
        free(m);
        return FALSE;
    }
    if (r->lock == 1 && !want) {
        WCHAR *m = Fmt(L"“%ls”是 Windows 系统项目。\n\n%ls\n\n确定仍要取消开机启动吗？", r->name, r->note ? r->note : L"");
        int a = MessageBoxW(g_hwnd, m, APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        free(m);
        if (a != IDYES) return FALSE;
    }
    switch (r->kind) {
    case K_SERVICE:
        return SetSvc(r->key, want, r->grp == 1);
    case K_TASK:
        return SetTask(r->key, want);
    case K_GROUP:
        return ApplyGroup(r, want);
    default:
        if (r->st >= 0) return SetStartup(r->st, want);
        if (!want) return TRUE;
        {
            WCHAR pick[MAX_PATH];
            const WCHAR *exe = r->kind == K_PROCESS ? r->path : r->key;
            int idx;
            if (!FileExists(exe)) {
                if (!Browse(r->name, r->dir, pick)) return FALSE;
                exe = pick;
            }
            idx = AddRun(r->name, exe);
            if (idx < 0) return FALSE;
            r->st = idx;
            if (r->kind == K_APP) {
                SetStr(&r->key, Dup(exe));
            } else if (r->kind == K_PROCESS) {
                SetStr(&r->note, Dup(L"已加入开机启动（注册表，当前用户）。取消勾选即可关闭。"));
            }
        }
        return TRUE;
    }
}

/* ------------------------------------------------------------------ */
/* 界面                                                                */
/* ------------------------------------------------------------------ */
static const WCHAR *COLS0[] = {L"软件名称", L"状态", L"发行商", L"启动方式", L"启动命令 / 程序位置"};
static const int W0[] = {270, 90, 180, 170, 460};
static const WCHAR *COLS1[] = {L"名称", L"类型", L"运行状态", L"程序路径", L"说明"};
static const int W1[] = {240, 95, 170, 330, 560};
static const WCHAR *COLS2[] = {L"软件", L"主程序", L"当前相关进程", L"软件文件夹", L"说明"};
static const int W2[] = {230, 150, 330, 330, 520};

static Rows *g_sortRows;
static int CmpRows(const void *a, const void *b)
{
    const Row *x = &g_sortRows->r[*(const int *)a];
    const Row *y = &g_sortRows->r[*(const int *)b];
    if (x->on != y->on) return x->on ? -1 : 1;
    if (g_sortRows == &g_rows[2] && !x->on && x->grp != y->grp) return x->grp - y->grp;
    if (g_sortRows == &g_rows[1]) {
        /* 标签二：可以更改的在前，【谨慎】其次，【不可更改】最后 */
        if (x->lock != y->lock) return x->lock - y->lock;
        if (x->kind != y->kind) return x->kind - y->kind;
    }
    return lstrcmpiW(x->name, y->name);
}

static const WCHAR *Col(int t, Row *r, int c)
{
    if (t == 0) {
        switch (c) {
        case 0: return r->name;
        case 1: return r->on ? L"开机启动" : r->st >= 0 ? L"已禁用" : L"不启动";
        case 2: return r->c2;
        case 3: return r->c3;
        default: return r->path;
        }
    }
    switch (c) {
    case 0: return r->name;
    case 1: return r->c2;
    case 2: return r->c3;
    case 3: return r->path;
    default: return r->note;
    }
}

static void SetGroupTitle(HWND lv, int id, const WCHAR *t)
{
    LVGROUP g;
    memset(&g, 0, sizeof(g));
    g.cbSize = sizeof(g);
    g.mask = LVGF_HEADER;
    g.pszHeader = (LPWSTR)t;
    ListView_SetGroupInfo(lv, id, &g);
}

static int GroupId(int t, const Row *r)
{
    if (r->on) return 1;
    return t == 2 ? (r->grp == 2 ? 2 : 3) : 2;
}

static void UpdateGroups(int t)
{
    HWND lv = g_lv[t];
    int n = ListView_GetItemCount(lv), i, cnt[4] = {0};
    WCHAR b[160];
    for (i = 0; i < n; i++) {
        LVITEMW it;
        memset(&it, 0, sizeof(it));
        it.mask = LVIF_PARAM;
        it.iItem = i;
        if (ListView_GetItem(lv, &it)) cnt[GroupId(t, &g_rows[t].r[it.lParam])]++;
    }
    if (t == 2) {
        swprintf_s(b, 160, L"已开启退出清理（%d）", cnt[1]);
        SetGroupTitle(lv, 1, b);
        swprintf_s(b, 160, L"没有窗口、只在后台运行 —— 可能是软件退出后留下的残留进程（%d）", cnt[2]);
        SetGroupTitle(lv, 2, b);
        swprintf_s(b, 160, L"正在运行、有窗口（%d）", cnt[3]);
        SetGroupTitle(lv, 3, b);
    } else {
        swprintf_s(b, 160, L"开机启动（%d）", cnt[1]);
        SetGroupTitle(lv, 1, b);
        swprintf_s(b, 160, L"开机不启动（%d）", cnt[2]);
        SetGroupTitle(lv, 2, b);
    }
}

static void UpdateStatus(void)
{
    Rows *rs = &g_rows[g_cur];
    int on = 0, k[6] = {0}, i;
    WCHAR b[600];
    for (i = 0; i < rs->n; i++) {
        if (rs->r[i].on) on++;
        k[rs->r[i].kind]++;
    }
    if (g_cur == 0)
        swprintf_s(b, 600, L"共 %d 项（已安装软件 %d，其他启动项 %d）：开机启动 %d 项，开机不启动 %d 项。双击一行可查看详情。",
                   rs->n, k[K_APP], k[K_STARTUP], on, rs->n - on);
    else if (g_cur == 1)
        swprintf_s(b, 600, L"共 %d 项（服务 %d，启动项 %d，计划任务 %d，进程 %d）：开机启动 %d 项。标有【不可更改】的是系统必需项目。双击一行可查看详情。",
                   rs->n, k[K_SERVICE], k[K_STARTUP], k[K_TASK], k[K_PROCESS], on);
    else
    {
        int bgOnly = 0;
        for (i = 0; i < rs->n; i++)
            if (!rs->r[i].on && rs->r[i].grp == 2) bgOnly++;
        swprintf_s(b, 600, L"共 %d 个软件：已开启退出清理 %d 个，没有窗口只在后台运行 %d 个。%lsWindows 自身的核心进程不会被结束。",
                   rs->n, on, bgOnly, g_nrules ? L"关闭窗口后程序会在后台继续监视（再次双击程序即可打开）。" : L"");
    }
    SendMessageW(g_status, SB_SETTEXTW, 0, (LPARAM)b);
}

static void Populate(int t)
{
    HWND lv = g_lv[t];
    Rows *rs = &g_rows[t];
    WCHAR q[200];
    int *idx, n = 0, i, c;
    GetWindowTextW(g_search, q, 200);
    idx = (int *)malloc((rs->n + 1) * sizeof(int));
    if (!idx) return;
    for (i = 0; i < rs->n; i++) {
        Row *r = &rs->r[i];
        if (ContainsI(r->name, q) || ContainsI(r->c2, q) || ContainsI(r->c3, q) || ContainsI(r->path, q) || ContainsI(r->note, q))
            idx[n++] = i;
    }
    g_sortRows = rs;
    qsort(idx, n, sizeof(int), CmpRows);
    g_populating = TRUE;
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(lv);
    for (i = 0; i < n; i++) {
        Row *r = &rs->r[idx[i]];
        LVITEMW it;
        int pos;
        memset(&it, 0, sizeof(it));
        it.mask = LVIF_TEXT | LVIF_PARAM | LVIF_GROUPID;
        it.iItem = i;
        it.pszText = (LPWSTR)Col(t, r, 0);
        it.lParam = idx[i];
        it.iGroupId = GroupId(t, r);
        pos = ListView_InsertItem(lv, &it);
        if (pos < 0) continue;
        for (c = 1; c < 5; c++) ListView_SetItemText(lv, pos, c, (LPWSTR)Col(t, r, c));
        ListView_SetCheckState(lv, pos, r->on);
    }
    UpdateGroups(t);
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(lv, NULL, TRUE);
    g_populating = FALSE;
    free(idx);
    UpdateStatus();
}

static void Load(int t)
{
    HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    SendMessageW(g_status, SB_SETTEXTW, 0, (LPARAM)(t == 0 ? L"正在读取已安装的软件…"
                                                    : t == 1 ? L"正在读取服务、计划任务和进程…"
                                                    : L"正在读取正在运行的软件…"));
    UpdateWindow(g_status);
    if (t == 0) BuildApps();
    else if (t == 1) BuildProcs();
    else {
        BuildGroups();
        SendMessageW(g_bg, BM_SETCHECK, BgTaskExists() ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    g_loaded[t] = TRUE;
    g_dirty[t] = FALSE;
    SetCursor(old);
}

static void Layout(void);

static void SwitchTab(int t)
{
    int u;
    g_cur = t;
    for (u = 0; u < NTABS; u++) ShowWindow(g_lv[u], u == t ? SW_SHOW : SW_HIDE);
    ShowWindow(g_bg, t == 2 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_logBtn, t == 2 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_quitBtn, t == 2 ? SW_SHOW : SW_HIDE);
    SetWindowTextW(g_hint, t == 0 ? L"勾选 = 开机启动，取消勾选 = 开机不启动。开机启动的软件排在前面。"
                         : t == 1 ? L"包括系统服务、启动项、开机/登录时运行的计划任务和正在运行的进程。请先看“说明”列。"
                         : L"“没有窗口、只在后台运行”一组就是可能有残留进程的软件。勾选后会结束残留进程，以后自动清理。");
    Layout();
    if (!g_loaded[t] || g_dirty[t]) Load(t);
    Populate(t);
}

static void RefreshAll(void)
{
    HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    int u;
    LoadStartups();
    for (u = 0; u < NTABS; u++) g_loaded[u] = FALSE;
    Load(g_cur);
    Populate(g_cur);
    SetCursor(old);
}

static void OnToggle(int t, int i)
{
    HWND lv = g_lv[t];
    LVITEMW it;
    Row *r;
    BOOL want;
    int c, u;
    memset(&it, 0, sizeof(it));
    it.mask = LVIF_PARAM;
    it.iItem = i;
    if (!ListView_GetItem(lv, &it) || it.lParam < 0 || it.lParam >= g_rows[t].n) return;
    r = &g_rows[t].r[it.lParam];
    want = ListView_GetCheckState(lv, i) ? TRUE : FALSE;
    if (want == r->on) return;
    if (!Apply(r, want)) {
        g_populating = TRUE;
        ListView_SetCheckState(lv, i, r->on);
        g_populating = FALSE;
        return;
    }
    r->on = want;
    if (r->kind == K_SERVICE) {
        SetStr(&r->c3, SvcStatus(r->aux, want ? SERVICE_AUTO_START : SERVICE_DEMAND_START, FALSE));
    } else if (r->kind == K_TASK) {
        SetStr(&r->c3, TaskStatus(want, r->aux));
    } else if (r->kind == K_GROUP) {
        SetStr(&r->note, GroupNote(r));
    } else if (t == 0) {
        FillApp(r);
    }
    memset(&it, 0, sizeof(it));
    it.mask = LVIF_GROUPID;
    it.iItem = i;
    it.iGroupId = GroupId(t, r);
    ListView_SetItem(lv, &it);
    for (c = 0; c < 5; c++) ListView_SetItemText(lv, i, c, (LPWSTR)Col(t, r, c));
    UpdateGroups(t);
    UpdateStatus();
    if (t != 2)
        for (u = 0; u < 2; u++)
            if (u != t) g_dirty[u] = TRUE;
}

static void RowExe(Row *r, WCHAR *out)
{
    WCHAR *e = NULL;
    out[0] = 0;
    if (r->st >= 0 && g_st[r->st].exe) e = Dup(g_st[r->st].exe);
    else if (r->kind == K_APP && r->key) e = Dup(r->key);
    else if (r->kind == K_PROCESS) e = Dup(r->path);
    else if (r->path && r->path[0]) e = CmdToExe(r->path);
    if (e) { lstrcpynW(out, e, MAX_PATH); free(e); }
}

static void ShowDetails(int t, int i)
{
    LVITEMW it;
    Row *r;
    WCHAR exe[MAX_PATH];
    WCHAR *m;
    BOOL can;
    memset(&it, 0, sizeof(it));
    it.mask = LVIF_PARAM;
    it.iItem = i;
    if (!ListView_GetItem(g_lv[t], &it)) return;
    r = &g_rows[t].r[it.lParam];
    if (t == 2) {
        DWORD a = GetFileAttributesW(r->path);
        BOOL isDir = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
        can = a != INVALID_FILE_ATTRIBUTES;
        m = Fmt(L"软件：%ls\n主程序：%ls\n当前相关进程：%ls\n软件文件夹：%ls\n\n说明：%ls%ls",
                r->name, r->c2 ? r->c2 : L"", r->c3 ? r->c3 : L"", r->path ? r->path : L"",
                r->note ? r->note : L"", can ? L"\n\n要打开这个文件夹吗？" : L"");
        if (MessageBoxW(g_hwnd, m, APP_TITLE, can ? (MB_YESNO | MB_ICONINFORMATION) : (MB_OK | MB_ICONINFORMATION)) == IDYES) {
            if (isDir) {
                ShellExecuteW(g_hwnd, L"open", r->path, NULL, NULL, SW_SHOWNORMAL);
            } else {
                WCHAR *args = Fmt(L"/select,\"%ls\"", r->path);
                ShellExecuteW(g_hwnd, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
                free(args);
            }
        }
        free(m);
        return;
    }
    RowExe(r, exe);
    can = FileExists(exe);
    if (t == 0)
        m = Fmt(L"名称：%ls\n状态：%ls\n发行商：%ls\n启动方式：%ls\n启动命令 / 程序：%ls\n安装位置：%ls%ls",
                r->name, Col(0, r, 1), r->c2 ? r->c2 : L"", r->c3 ? r->c3 : L"", r->path ? r->path : L"",
                r->dir ? r->dir : L"", can ? L"\n\n要打开程序所在的文件夹吗？" : L"");
    else
        m = Fmt(L"名称：%ls\n类型：%ls\n状态：%ls\n程序路径：%ls\n\n说明：%ls%ls",
                r->name, r->c2 ? r->c2 : L"", r->c3 ? r->c3 : L"", r->path ? r->path : L"",
                r->note ? r->note : L"", can ? L"\n\n要打开程序所在的文件夹吗？" : L"");
    if (MessageBoxW(g_hwnd, m, APP_TITLE, can ? (MB_YESNO | MB_ICONINFORMATION) : (MB_OK | MB_ICONINFORMATION)) == IDYES) {
        WCHAR *args = Fmt(L"/select,\"%ls\"", exe);
        ShellExecuteW(g_hwnd, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
        free(args);
    }
    free(m);
}

static void MakeFont(void)
{
    NONCLIENTMETRICSW m;
    HWND kids[11];
    int i;
    memset(&m, 0, sizeof(m));
    m.cbSize = sizeof(m);
    if (g_font) DeleteObject(g_font);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(m), &m, 0, g_dpi))
        g_font = CreateFontIndirectW(&m.lfMessageFont);
    else
        g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    kids[0] = g_tab; kids[1] = g_lv[0]; kids[2] = g_lv[1]; kids[3] = g_lv[2]; kids[4] = g_search;
    kids[5] = g_refresh; kids[6] = g_status; kids[7] = g_hint; kids[8] = g_bg;
    kids[9] = g_logBtn; kids[10] = g_quitBtn;
    for (i = 0; i < 11; i++)
        if (kids[i]) SendMessageW(kids[i], WM_SETFONT, (WPARAM)g_font, TRUE);
}

static void Layout(void)
{
    RECT rc, sr, d;
    int m = S(8), sh, p = S(6), eh = S(28), top, hx, hr, u;
    if (!g_tab) return;
    SendMessageW(g_status, WM_SIZE, 0, 0);
    GetWindowRect(g_status, &sr);
    sh = sr.bottom - sr.top;
    GetClientRect(g_hwnd, &rc);
    rc.bottom -= sh;
    /* 顶部工具行：搜索框、刷新按钮、提示文字（标签三还有“开机后台运行”勾选框） */
    MoveWindow(g_search, m, m, S(260), eh, TRUE);
    MoveWindow(g_refresh, m + S(268), m, S(90), eh, TRUE);
    hx = m + S(372);
    hr = rc.right - m;
    if (g_cur == 2) {
        MoveWindow(g_logBtn, m + S(366), m, S(90), eh, TRUE);
        MoveWindow(g_quitBtn, m + S(464), m, S(90), eh, TRUE);
        hx = m + S(568);
    }
    if (g_cur == 2) {
        int bw = S(300);
        MoveWindow(g_bg, hr - bw, m, bw, eh, TRUE);
        hr -= bw + S(10);
    }
    MoveWindow(g_hint, hx, m + S(6), hr > hx ? hr - hx : 0, eh - S(6), TRUE);
    top = m + eh + S(8);
    /* 标签页和列表 */
    MoveWindow(g_tab, m, top, rc.right - 2 * m, rc.bottom - top - m, TRUE);
    SetRect(&d, m, top, rc.right - m, rc.bottom - m);
    TabCtrl_AdjustRect(g_tab, FALSE, &d);
    d.left += p; d.top += p; d.right -= p; d.bottom -= p;
    for (u = 0; u < NTABS; u++)
        MoveWindow(g_lv[u], d.left, d.top, d.right - d.left, d.bottom - d.top, TRUE);
}

static HWND MakeListView(int id, const WCHAR **cols, const int *w, const WCHAR *g1, const WCHAR *g2, const WCHAR *g3)
{
    HWND lv = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                              WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL,
                              0, 0, 0, 0, g_hwnd, (HMENU)(INT_PTR)id, g_inst, NULL);
    LVCOLUMNW c;
    LVGROUP g;
    int i;
    ListView_SetExtendedListViewStyle(lv, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    SetWindowTheme(lv, L"Explorer", NULL);
    for (i = 0; i < 5; i++) {
        memset(&c, 0, sizeof(c));
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = (LPWSTR)cols[i];
        c.cx = S(w[i]);
        ListView_InsertColumn(lv, i, &c);
    }
    ListView_EnableGroupView(lv, TRUE);
    for (i = 1; i <= (g3 ? 3 : 2); i++) {
        memset(&g, 0, sizeof(g));
        g.cbSize = sizeof(g);
        g.mask = LVGF_HEADER | LVGF_GROUPID | LVGF_STATE;
        g.pszHeader = (LPWSTR)(i == 1 ? g1 : i == 2 ? g2 : g3);
        g.iGroupId = i;
        g.stateMask = LVGS_COLLAPSIBLE;
        g.state = LVGS_COLLAPSIBLE;
        ListView_InsertGroup(lv, -1, &g);
    }
    return lv;
}

static void TrayMenu(HWND hwnd)
{
    HMENU m = CreatePopupMenu();
    POINT pt;
    int c;
    AppendMenuW(m, MF_STRING, 1, L"打开主界面");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 3, L"查看清理记录");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 2, L"退出（停止监视）");
    SetMenuDefaultItem(m, 1, FALSE);
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    c = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (c == 1) ShowMain();
    else if (c == 3) {
        if (GetFileAttributesW(g_logPath) == INVALID_FILE_ATTRIBUTES) LogLine(L"（还没有清理记录）");
        WCHAR *q = Fmt(L"\"%ls\"", g_logPath);
        ShellExecuteW(hwnd, L"open", L"notepad.exe", q, NULL, SW_SHOWNORMAL);
        free(q);
    }
    else if (c == 2) DestroyWindow(hwnd);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        TCITEMW ti;
        g_hwnd = hwnd;
        g_dpi = GetDpiForWindow(hwnd);
        g_tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP,
                                0, 0, 0, 0, hwnd, (HMENU)IDC_TAB, g_inst, NULL);
        memset(&ti, 0, sizeof(ti));
        ti.mask = TCIF_TEXT;
        ti.pszText = L"  软件开机启动管理  ";
        TabCtrl_InsertItem(g_tab, 0, &ti);
        ti.pszText = L"  开机启动进程管理  ";
        TabCtrl_InsertItem(g_tab, 1, &ti);
        ti.pszText = L"  软件退出清理  ";
        TabCtrl_InsertItem(g_tab, 2, &ti);
        g_search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                   0, 0, 0, 0, hwnd, (HMENU)IDC_SEARCH, g_inst, NULL);
        SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"搜索名称、路径或说明");
        g_refresh = CreateWindowExW(0, L"BUTTON", L"刷新", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                    0, 0, 0, 0, hwnd, (HMENU)IDC_REFRESH, g_inst, NULL);
        g_hint = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX,
                                 0, 0, 0, 0, hwnd, (HMENU)IDC_HINT, g_inst, NULL);
        g_logBtn = CreateWindowExW(0, L"BUTTON", L"清理记录", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                                   0, 0, 0, 0, hwnd, (HMENU)IDC_LOG, g_inst, NULL);
        g_quitBtn = CreateWindowExW(0, L"BUTTON", L"退出后台", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                                    0, 0, 0, 0, hwnd, (HMENU)IDC_QUIT, g_inst, NULL);
        g_bg = CreateWindowExW(0, L"BUTTON", L"开机后自动在后台运行（退出清理需要）",
                               WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
                               0, 0, 0, 0, hwnd, (HMENU)IDC_BG, g_inst, NULL);
        g_lv[0] = MakeListView(IDC_LV0, COLS0, W0, L"开机启动", L"开机不启动", NULL);
        g_lv[1] = MakeListView(IDC_LV1, COLS1, W1, L"开机启动", L"开机不启动", NULL);
        g_lv[2] = MakeListView(IDC_LV2, COLS2, W2, L"已开启退出清理", L"没有窗口、只在后台运行", L"正在运行、有窗口");
        g_status = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                                   0, 0, 0, 0, hwnd, (HMENU)IDC_STATUS, g_inst, NULL);
        /* 后创建的子窗口在下层；把标签页控件压到最底层，否则它会盖住列表 */
        SetWindowPos(g_tab, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        MakeFont();
        return 0;
    }
    case WM_APP_LOAD:
        LoadStartups();
        SwitchTab(g_cur);
        SetFocus(g_lv[g_cur]);
        return 0;
    case WM_APP_SHOW:
        ShowMain();
        return 0;
    case WM_APP_TRAY:
        switch (LOWORD(lp)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case WM_LBUTTONDBLCLK:
            ShowMain();
            break;
        case WM_CONTEXTMENU:
            TrayMenu(hwnd);
            break;
        }
        return 0;
    case WM_TIMER:
        if (wp == IDT_POLL) {
            static int ticks;
            Poll();
            if (++ticks >= 300) {  /* 每 10 分钟检查一次 */
                ticks = 0;
                EnforceManual();
            }
        }
        return 0;
    case WM_CLOSE:
        if (g_nrules > 0) {
            HKEY k;
            DWORD shown = 0, cb = sizeof(shown);
            if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\StartupManager", 0, NULL, 0, KEY_READ | KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
                RegQueryValueExW(k, L"HideTipShown", NULL, NULL, (BYTE *)&shown, &cb);
                if (!shown) {
                    DWORD one = 1;
                    MessageBoxW(hwnd, L"窗口关闭后，程序会作为后台进程继续运行，监视软件退出并清理残留进程。\n\n"
                                      L"要再次打开窗口，双击本程序即可。\n"
                                      L"要彻底退出，打开窗口后在“软件退出清理”页点“退出后台”。\n\n（这个提示只显示一次。）",
                                APP_TITLE, MB_OK | MB_ICONINFORMATION);
                    RegSetValueExW(k, L"HideTipShown", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
                }
                RegCloseKey(k);
            }
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        break;
    case WM_SIZE:
        Layout();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = S(760);
        mm->ptMinTrackSize.y = S(420);
        return 0;
    }
    case WM_DPICHANGED: {
        int old = g_dpi, t, c;
        RECT *r = (RECT *)lp;
        g_dpi = HIWORD(wp);
        MakeFont();
        for (t = 0; t < NTABS; t++)
            for (c = 0; c < 5; c++)
                ListView_SetColumnWidth(g_lv[t], c, MulDiv(ListView_GetColumnWidth(g_lv[t], c), g_dpi, old));
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        if ((HWND)lp == g_hint || (HWND)lp == g_bg) {
            HDC dc = (HDC)wp;
            SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
            SetTextColor(dc, GetSysColor((HWND)lp == g_hint ? COLOR_GRAYTEXT : COLOR_BTNTEXT));
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_REFRESH && HIWORD(wp) == BN_CLICKED) {
            RefreshAll();
            return 0;
        }
        if (LOWORD(wp) == IDC_LOG && HIWORD(wp) == BN_CLICKED) {
            WCHAR *q;
            if (GetFileAttributesW(g_logPath) == INVALID_FILE_ATTRIBUTES) LogLine(L"（还没有清理记录）");
            q = Fmt(L"\"%ls\"", g_logPath);
            ShellExecuteW(hwnd, L"open", L"notepad.exe", q, NULL, SW_SHOWNORMAL);
            free(q);
            return 0;
        }
        if (LOWORD(wp) == IDC_QUIT && HIWORD(wp) == BN_CLICKED) {
            if (MessageBoxW(hwnd, L"退出后，软件退出清理会停止工作，直到下次开机（已勾选“开机后自动在后台运行”时）或你再次打开本程序。\n\n确定要退出吗？",
                            APP_TITLE, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES)
                DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wp) == IDC_BG && HIWORD(wp) == BN_CLICKED) {
            BOOL want = SendMessageW(g_bg, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (!BgTaskSet(want)) SendMessageW(g_bg, BM_SETCHECK, want ? BST_UNCHECKED : BST_CHECKED, 0);
            g_dirty[1] = TRUE;
            return 0;
        }
        if (LOWORD(wp) == IDC_SEARCH && HIWORD(wp) == EN_CHANGE) {
            if (g_loaded[g_cur]) Populate(g_cur);
            return 0;
        }
        break;
    case WM_NOTIFY: {
        NMHDR *nh = (NMHDR *)lp;
        int t;
        if (nh->hwndFrom == g_tab && nh->code == TCN_SELCHANGE) {
            SwitchTab(TabCtrl_GetCurSel(g_tab));
            return 0;
        }
        for (t = 0; t < NTABS; t++) {
            if (nh->hwndFrom != g_lv[t]) continue;
            if (nh->code == LVN_ITEMCHANGED) {
                NMLISTVIEW *nm = (NMLISTVIEW *)lp;
                if (!g_populating && (nm->uChanged & LVIF_STATE)) {
                    UINT o = (nm->uOldState & LVIS_STATEIMAGEMASK) >> 12;
                    UINT n = (nm->uNewState & LVIS_STATEIMAGEMASK) >> 12;
                    if (o && n && o != n) PostMessageW(hwnd, WM_APP_TOGGLE, (WPARAM)t, (LPARAM)nm->iItem);
                }
            } else if (nh->code == NM_DBLCLK) {
                NMITEMACTIVATE *a = (NMITEMACTIVATE *)lp;
                if (a->iItem >= 0) ShowDetails(t, a->iItem);
            }
        }
        break;
    }
    case WM_APP_TOGGLE:
        OnToggle((int)wp, (int)lp);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, IDT_POLL);
        TrayRemove();
        if (g_ts) { ITaskService_Release(g_ts); g_ts = NULL; }
        PostQuitMessage(0);
        return 0;
    default:
        if (g_msgTaskbarCreated && msg == g_msgTaskbarCreated) {
            /* 资源管理器重启后重新添加托盘图标 */
            if (g_trayAdded) {
                g_trayAdded = FALSE;
                TrayAdd();
            }
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdLine, int nShow)
{
    WNDCLASSEXW wc;
    INITCOMMONCONTROLSEX ic;
    MSG msg;
    HWND hwnd;
    HANDLE mutex;
    MONITORINFO mi;
    int w, h, u;
    (void)hPrev;
    g_inst = hInst;
    g_trayMode = cmdLine && ContainsI(cmdLine, L"/tray");

    /* 只运行一个实例：已经在运行（比如在托盘里）就把它的窗口显示出来 */
    mutex = CreateMutexW(NULL, TRUE, L"Local\\StartupManager_SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"StartupManagerWnd", NULL);
        if (other && !g_trayMode) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(other, WM_APP_SHOW, 0, 0);
        }
        CloseHandle(mutex);
        return 0;
    }

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ic.dwSize = sizeof(ic);
    ic.dwICC = ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&ic);

    GetWindowsDirectoryW(g_windir, MAX_PATH);
    ExpandEnvironmentStringsW(L"%ProgramFiles%", g_pf, MAX_PATH);
    ExpandEnvironmentStringsW(L"%ProgramFiles(x86)%", g_pf86, MAX_PATH);
    GetModuleFileNameW(NULL, g_selfExe, MAX_PATH);
    InitRoots();
    InitLog();
    EnableDebugPriv();
    LoadRules();
    DropServiceRules();

    if (g_trayMode && g_nrules == 0) {
        /* 后台模式但没有需要监视的软件，直接退出 */
        CoUninitialize();
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"StartupManagerWnd";
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);

    hwnd = CreateWindowExW(0, wc.lpszClassName, APP_TITLE, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           CW_USEDEFAULT, CW_USEDEFAULT, 1200, 740, NULL, NULL, hInst, NULL);
    if (!hwnd) return 1;
    w = S(1200);
    h = S(740);
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
        int mw = mi.rcWork.right - mi.rcWork.left, mh = mi.rcWork.bottom - mi.rcWork.top;
        if (w > mw) w = mw;
        if (h > mh) h = mh;
        SetWindowPos(hwnd, NULL, mi.rcWork.left + (mw - w) / 2, mi.rcWork.top + (mh - h) / 2, w, h, SWP_NOZORDER);
    }

    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (g_msgTaskbarCreated) ChangeWindowMessageFilterEx(hwnd, g_msgTaskbarCreated, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(hwnd, WM_APP_SHOW, MSGFLT_ALLOW, NULL);
    SetTimer(hwnd, IDT_POLL, 2000, NULL);
    EnforceManual();
    /* 已设置开机后台运行：更新成当前这个程序的位置（换版本、挪位置后也不会失效） */
    if (!g_trayMode && BgTaskExists()) BgTaskSet(TRUE);
    if (g_nrules > 0) TrayAdd();
    Poll();

    if (!g_trayMode) {
        ShowWindow(hwnd, nShow);
        UpdateWindow(hwnd);
        g_uiLoaded = TRUE;
        PostMessageW(hwnd, WM_APP_LOAD, 0, 0);
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsWindowVisible(hwnd) && IsDialogMessageW(hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    for (u = 0; u < NTABS; u++) FreeRows(&g_rows[u]);
    FreeStartups();
    for (u = 0; u < g_nrules; u++) RuleFree(&g_rules[u]);
    free(g_rules);
    CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return (int)msg.wParam;
}
