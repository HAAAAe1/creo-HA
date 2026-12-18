/* h_local.inc —— 本地扩展模块（小说阅读器），已随仓库分发

   由 h_main.c 以 #include 的方式嵌进来（需编译宏 /DH_LOCAL_EXT），和主源码同一个编译单元，
   所以可以直接用 HLog / HMsg / g_plugin_dir 这些 static 符号。

   内容：底部浮动 txt 阅读器。入口是全局热键 Ctrl+Alt+R，
        功能区按钮见 user_initialize 里 HReadHotInit 那段（H_Aux「操作手册」）。

   makefile 里通过 LOCALDEF=/DH_LOCAL_EXT 启用本模块；
   默认 LOCALDEF 为空时编出的 H.dll 不含此功能。
*/

#define CMD_AUX          "H_Aux"   /* 命令名取中性词，别在消息文件里露出用途 */

/* ==================== 阅读器（本地扩展，随仓库分发） ====================

   形态：Win32 普通窗口 + Creo 主窗口当 owner。
     - 不要用 ProUIDialog：那套只认固定控件，做不了大段文字滚动。
     - 不要自己跑消息循环：这是个「非模态」窗口，靠 Creo 的消息泵派发，
       所以可以一边看图一边看书。
     - ★ 绝不能在这里 PostQuitMessage，会把 Creo 自己的消息循环干掉
       （WM_DESTROY 里直接 return 0）。
     - owner 设成 Creo 主框架 ⇒ 切到别的程序时它跟着沉下去，不会被同事
       从侧面看到一直浮在最上面。

   排版：自己算折行。用 GetTextExtentExPointW 一次问出「这一行能塞几个字」，
   比逐字量快一个数量级；整本预折行存成数组，滚动只是改一个下标。
   进度：按文件路径存行号，存在 %APPDATA%\H\manual.dat。 */

typedef struct
{
    int s;          /* 该行在 text 里的起始下标 */
    int n;          /* 字符数 */
} HRLine;

/* 目录里的一条：章节在全文里的字符偏移 + 显示名 */
typedef struct
{
    int     off;
    wchar_t name[64];
} HRChap;

typedef struct
{
    HWND      hwnd;
    HDC       mdc;          /* 双缓冲 */
    HBITMAP   mbmp;
    HFONT     font;
    int       dpi;
    int       pt;           /* 字号（磅） */
    int       lineh;
    int       pad;
    int       x0;           /* 正文左边距 */
    int       tsw;          /* 行首假时间戳那一列的宽度 */
    int       rightw;       /* 右侧信息栏宽度（页码 / 目录） */
    int       wantlines;    /* 面板固定显示几行 */
    wchar_t  *text;         /* 全文，\r\n 已统一成 \n */
    int       tlen;
    HRLine   *ln;
    int       nln;
    int       maxln;
    int       top;          /* 顶行下标 */
    int       perpage;
    wchar_t   path[MAX_PATH];
    RECT      save_rc;      /* 上次窗口位置 */
    int       has_rc;
    HWND      creo;         /* Creo 主窗口：面板贴在它底部跟着走 */
    int       user_off;     /* 用户自己收起来的，别自动弹回来 */
    int       keepopen;     /* 用户意图：面板该显示；定时器据此把它顶回最上面 */
    int       raise;        /* 下一次定时器把它抬到最上层 */
    int       keytimer;     /* W/S 键轮询定时器是否在跑 */
    HRChap   *ch;           /* 章节表 */
    int       nch;
    int       maxch;
    HWND      toc;          /* 目录弹出窗 */
} HRead;

static HRead g_rd;

/* ---------- 状态文件 ---------- */

static int HReadStateFile(wchar_t *out, size_t cap)
{
    wchar_t dir[MAX_PATH];

    if (GetEnvironmentVariableW(L"APPDATA", dir, MAX_PATH) <= 0)
        return 0;
    wcscat_s(dir, MAX_PATH, L"\\H");
    CreateDirectoryW(dir, NULL);
    swprintf_s(out, cap, L"%s\\manual.dat", dir);
    return 1;
}

/* 读状态文件：!rect 是窗口位置，其余每行 "路径|行号" */
static void HReadLoadState(void)
{
    wchar_t   f[MAX_PATH];
    HANDLE    h;
    DWORD     sz, got, i, start;
    char     *buf;
    char     *p, *q;

    if (!HReadStateFile(f, MAX_PATH))
        return;
    h = CreateFileW(f, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0 || sz > 1024 * 1024)
    {
        CloseHandle(h);
        return;
    }
    buf = (char *)malloc(sz + 1);
    if (buf == NULL)
    {
        CloseHandle(h);
        return;
    }
    ReadFile(h, buf, sz, &got, NULL);
    CloseHandle(h);
    buf[got] = '\0';

    p = buf;
    while (*p != '\0')
    {
        q = p;
        while (*q != '\0' && *q != '\n')
            q++;
        if ((q - p) > 8 && strncmp(p, "!rect ", 6) == 0)
        {
            int a, b, c, d;

            if (sscanf(p + 6, "%d %d %d %d", &a, &b, &c, &d) == 4
                && c > 100 && d > 100)
            {
                g_rd.save_rc.left   = a;
                g_rd.save_rc.top    = b;
                g_rd.save_rc.right  = a + c;
                g_rd.save_rc.bottom = b + d;
                g_rd.has_rc = 1;
            }
        }
        p = (*q == '\0') ? q : q + 1;
    }
    free(buf);
    (void)i; (void)start;
}

/* 取某个路径上次读到第几行，没有就返回 -1 */
static int HReadLookupPos(const wchar_t *path)
{
    wchar_t   f[MAX_PATH];
    HANDLE    h;
    DWORD     sz, got;
    char     *buf;
    char     *p, *q, *bar;
    wchar_t   wpath[MAX_PATH * 2];
    char      upath[MAX_PATH * 4];
    int       n;

    if (!HReadStateFile(f, MAX_PATH))
        return -1;
    h = CreateFileW(f, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0 || sz > 1024 * 1024)
    {
        CloseHandle(h);
        return -1;
    }
    buf = (char *)malloc(sz + 1);
    if (buf == NULL)
    {
        CloseHandle(h);
        return -1;
    }
    ReadFile(h, buf, sz, &got, NULL);
    CloseHandle(h);
    buf[got] = '\0';

    wcsncpy_s(wpath, MAX_PATH * 2, path, _TRUNCATE);
    if (WideCharToMultiByte(CP_UTF8, 0, wpath, -1, upath,
                            (int)sizeof(upath), NULL, NULL) <= 0)
    {
        free(buf);
        return -1;
    }

    n = -1;
    p = buf;
    while (*p != '\0')
    {
        q = p;
        while (*q != '\0' && *q != '\n')
            q++;
        if (*p != '!')
        {
            bar = q;
            while (bar > p && *bar != '|')
                bar--;
            if (*bar == '|')
            {
                *bar = '\0';
                if (strcmp(p, upath) == 0)
                {
                    n = atoi(bar + 1);
                    break;
                }
            }
        }
        p = (*q == '\0') ? q : q + 1;
    }
    free(buf);
    return n;
}

/* 覆盖写：!rect + 当前这本 */
static void HReadSavePos(void)
{
    wchar_t   f[MAX_PATH];
    wchar_t   fnew[MAX_PATH];
    char      cur[MAX_PATH * 4];
    char      newbuf[MAX_PATH * 8];
    HANDLE    h;
    DWORD     sz = 0, got = 0, wr;
    char     *buf = NULL;
    char     *p, *q, *bar;
    int       n;
    RECT      rc;

    if (!HReadStateFile(f, MAX_PATH))
        return;
    swprintf_s(fnew, MAX_PATH, L"%s.new", f);

    if (g_rd.path[0] == L'\0' || WideCharToMultiByte(CP_UTF8, 0, g_rd.path, -1, cur,
                                                     (int)sizeof(cur), NULL, NULL) <= 0)
        cur[0] = '\0';

    n = 0;
    n += sprintf_s(newbuf + n, sizeof(newbuf) - n, "!rect ");
    if (g_rd.hwnd != NULL && GetWindowRect(g_rd.hwnd, &rc))
        n += sprintf_s(newbuf + n, sizeof(newbuf) - n, "%ld %ld %ld %ld\n",
                       (long)rc.left, (long)rc.top,
                       (long)(rc.right - rc.left), (long)(rc.bottom - rc.top));
    else if (g_rd.has_rc)
        n += sprintf_s(newbuf + n, sizeof(newbuf) - n, "%ld %ld %ld %ld\n",
                       (long)g_rd.save_rc.left, (long)g_rd.save_rc.top,
                       (long)(g_rd.save_rc.right - g_rd.save_rc.left),
                       (long)(g_rd.save_rc.bottom - g_rd.save_rc.top));
    else
        n += sprintf_s(newbuf + n, sizeof(newbuf) - n, "100 100 460 600\n");

    if (cur[0] != '\0')
        n += sprintf_s(newbuf + n, sizeof(newbuf) - n, "%s|%d\n", cur, g_rd.top);

    /* 把老记录（最多 30 条、跳过同一本的）接在后面 */
    h = CreateFileW(f, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE)
    {
        sz = GetFileSize(h, NULL);
        if (sz != INVALID_FILE_SIZE && sz > 0 && sz < 1024 * 1024)
        {
            buf = (char *)malloc(sz + 1);
            if (buf != NULL)
            {
                ReadFile(h, buf, sz, &got, NULL);
                buf[got] = '\0';
                p = buf;
                while (*p != '\0' && n < (int)sizeof(newbuf) - 800)
                {
                    q = p;
                    while (*q != '\0' && *q != '\n')
                        q++;
                    if (*p != '!')
                    {
                        bar = q;
                        while (bar > p && *bar != '|')
                            bar--;
                        if (*bar == '|' && cur[0] != '\0')
                        {
                            char keep = *bar;

                            *bar = '\0';
                            if (strcmp(p, cur) != 0)
                                n += sprintf_s(newbuf + n, sizeof(newbuf) - n,
                                               "%s|%s\n", p, bar + 1);
                            *bar = keep;
                        }
                    }
                    p = (*q == '\0') ? q : q + 1;
                    if (((p - buf) > 0) && (n > (int)sizeof(newbuf) - 1600))
                        break;
                }
                free(buf);
            }
        }
        CloseHandle(h);
    }

    h = CreateFileW(fnew, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    WriteFile(h, newbuf, (DWORD)n, &wr, NULL);
    CloseHandle(h);
    MoveFileExW(fnew, f, MOVEFILE_REPLACE_EXISTING);
}

/* ---------- 读文件 + 编码识别 ---------- */

static void HReadFree(void)
{
    if (g_rd.text != NULL)
    {
        free(g_rd.text);
        g_rd.text = NULL;
    }
    if (g_rd.ch != NULL)
    {
        free(g_rd.ch);
        g_rd.ch = NULL;
    }
    g_rd.nch  = 0;
    g_rd.maxch = 0;
    g_rd.tlen = 0;
    g_rd.nln  = 0;
    g_rd.top  = 0;
}

static int HReadLoadFile(const wchar_t *path)
{
    HANDLE    h;
    DWORD     sz, got = 0;
    char     *raw;
    wchar_t  *w = NULL;
    int       wn = 0, i, cp;
    UINT      ucp;

    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0)
    {
        CloseHandle(h);
        return -2;
    }
    if (sz > 40u * 1024u * 1024u)
    {
        CloseHandle(h);
        return -3;
    }
    raw = (char *)malloc(sz + 8);
    if (raw == NULL)
    {
        CloseHandle(h);
        return -4;
    }
    ReadFile(h, raw, sz, &got, NULL);
    CloseHandle(h);
    raw[got]     = '\0';
    raw[got + 1] = '\0';

    if (got >= 3 && (unsigned char)raw[0] == 0xEF
        && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF)
    {
        wn = MultiByteToWideChar(CP_UTF8, 0, raw + 3, (int)(got - 3), NULL, 0);
        if (wn > 0)
        {
            w = (wchar_t *)malloc((wn + 1) * sizeof(wchar_t));
            if (w != NULL)
                MultiByteToWideChar(CP_UTF8, 0, raw + 3, (int)(got - 3), w, wn);
        }
    }
    else if (got >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE)
    {
        wn = (int)((got - 2) / 2);
        w = (wchar_t *)malloc((wn + 1) * sizeof(wchar_t));
        if (w != NULL)
            memcpy(w, raw + 2, (size_t)wn * 2);
    }
    else
    {
        /* 先当成严格 UTF-8 试；失败就按 GB18030(936) —— 网上下的 txt 八成是它 */
        cp = CP_UTF8;
        wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw, (int)got, NULL, 0);
        if (wn <= 0)
        {
            cp = 936;
            wn = MultiByteToWideChar(936, 0, raw, (int)got, NULL, 0);
        }
        if (wn > 0)
        {
            w = (wchar_t *)malloc((wn + 1) * sizeof(wchar_t));
            if (w != NULL)
                MultiByteToWideChar(cp, (cp == CP_UTF8) ? 0 : 0, raw, (int)got, w, wn);
        }
    }
    free(raw);
    if (w == NULL || wn <= 0)
    {
        if (w != NULL)
            free(w);
        return -5;
    }
    w[wn] = L'\0';

    /* 统一换行、把制表符换成空格 */
    for (i = 0; i < wn; i++)
    {
        if (w[i] == L'\r')
            w[i] = L'\n';
        else if (w[i] == L'\t')
            w[i] = L' ';
    }
    /* \r\n 变成 \n\n，压一下 */
    {
        int s = 0, d = 0;

        while (s < wn)
        {
            if (w[s] == L'\n' && s + 1 < wn && w[s + 1] == L'\n'
                && (s > 0 && w[s - 1] == L'\n'))
            {
                s++;
                continue;
            }
            w[d++] = w[s++];
        }
        wn = d;
        w[wn] = L'\0';
    }

    HReadFree();
    g_rd.text = w;
    g_rd.tlen = wn;
    ucp = 0;
    (void)ucp;
    return 0;
}

/* ---------- 折行 ---------- */

static int HReadIsTail(wchar_t c)
{
    return (c == L'，' || c == L'。' || c == L'、' || c == L'；' || c == L'：'
            || c == L'！' || c == L'？' || c == L'）' || c == L'》'
            || c == L'」' || c == L'』' || c == L',' || c == L'.'
            || c == L';' || c == L'!' || c == L'?' || c == L')');
}

static void HReadAddLine(int s, int n)
{
    if (g_rd.nln >= g_rd.maxln)
    {
        int     cap = (g_rd.maxln == 0) ? 4096 : g_rd.maxln * 2;
        HRLine *p   = (HRLine *)realloc(g_rd.ln, (size_t)cap * sizeof(HRLine));

        if (p == NULL)
            return;
        g_rd.ln    = p;
        g_rd.maxln = cap;
    }
    g_rd.ln[g_rd.nln].s = s;
    g_rd.ln[g_rd.nln].n = n;
    g_rd.nln++;
}

/* 每一行用不同的折行宽度 —— 行尾参差不齐，看起来才像一条条独立消息，
   而不是一大块两端对齐的正文。比例是「可用宽度的百分比」。 */
static int HReadLineW(RECT *rc)
{
    static const int pct[] = { 58, 88, 42, 76, 50, 82, 64, 92 };
    const int n = (int)(sizeof(pct) / sizeof(pct[0]));
    int avail, w;

    avail = rc->right - g_rd.rightw - g_rd.x0 - g_rd.tsw - g_rd.pad;
    if (avail < 60)
        avail = 60;
    w = avail * pct[g_rd.nln % n] / 100;
    if (w < 60)
        w = 60;
    return w;
}

/* ★ 折行的性能关键：
   原来每折一行就调一次 GetTextExtentExPointW，一本 600 万字的长篇要折出
   20 万行 ⇒ 20 万次 GDI 测量，换书要干等 20~60 秒。
   现在只用 GDI 量两次单字宽度（全角 / 半角），之后纯算术累加：
   整本折行从几十秒降到百毫秒级，视觉效果完全一样。
   ★ 半角宽取 ASCII 里最宽的几个字（M/W/@/%/&/0），估出来只会偏宽不会偏窄，
     所以绝不会撑出面板，最多行尾多留一两个字 —— 反正行宽本来就参差不齐。 */
static int g_rd_cw = 0;         /* 全角字宽 */
static int g_rd_hw = 0;         /* 半角字宽（取最宽的那个） */

static void HReadMeasureChars(void)
{
    static const wchar_t *narrow = L"MW@%&0";
    SIZE sz;
    int  i;

    if (g_rd.mdc == NULL)
        return;
    SelectObject(g_rd.mdc, g_rd.font);

    g_rd_cw = 0;
    g_rd_hw = 0;
    if (GetTextExtentPoint32W(g_rd.mdc, L"国", 1, &sz) && sz.cx > 0)
        g_rd_cw = sz.cx;
    for (i = 0; narrow[i] != L'\0'; i++)
    {
        if (GetTextExtentPoint32W(g_rd.mdc, narrow + i, 1, &sz) && sz.cx > g_rd_hw)
            g_rd_hw = sz.cx;
    }
    if (g_rd_cw <= 0)
        g_rd_cw = (g_rd_hw > 0) ? (g_rd_hw * 2) : 12;
    if (g_rd_hw <= 0)
        g_rd_hw = (g_rd_cw + 1) / 2;
}

/* ★ 分界为什么取 0x2000 而不是「CJK 区起点」0x2E80：
   中文小说里大量出现 —— 、…… 、“” 这些中文标点，它们的码位在 U+2010~U+206F
   这一带（比 0x2E80 小），但在中文字体里**是按全角画的**。按半角算会估窄，
   行尾就会顶出去。0x2000 以下才是真正的半角区（ASCII / 拉丁 / 希腊 / 西里尔
   / 间隔号 ·），其余一律按全角 —— 宁可估宽，绝不让字跑出面板。 */
static int HReadCharW(wchar_t c)
{
    return (c < 0x2000) ? g_rd_hw : g_rd_cw;
}

static void HReadRewrap(void)
{
    RECT  rc;
    int   lw, i, p, pend, fit;

    if (g_rd.hwnd == NULL || g_rd.mdc == NULL)
        return;
    GetClientRect(g_rd.hwnd, &rc);

    g_rd.nln = 0;
    SelectObject(g_rd.mdc, g_rd.font);
    SetTextCharacterExtra(g_rd.mdc, 0);
    HReadMeasureChars();

    if (g_rd.text == NULL || g_rd.tlen <= 0)
    {
        HReadAddLine(0, 0);
    }
    else
    {
        i = 0;
        while (i < g_rd.tlen)
        {
            pend = i;
            while (pend < g_rd.tlen && g_rd.text[pend] != L'\n')
                pend++;
            /* 行首空格不要 */
            while (i < pend && (g_rd.text[i] == L' ' || g_rd.text[i] == 0x3000))
                i++;
            if (pend == i)
            {
                /* 空行直接跳过：这条窄带只有几行，浪费不起 */
                i = pend + 1;
                continue;
            }
            p = i;
            while (p < pend)
            {
                int q   = p;
                int acc = 0;

                lw = HReadLineW(&rc);
                while (q < pend)
                {
                    int cw = HReadCharW(g_rd.text[q]);

                    if (q > p && acc + cw > lw)
                        break;
                    acc += cw;
                    q++;
                }
                if (q == p)
                    q = p + 1;              /* 兜底：单个字比整行还宽也得分出去 */
                fit = q - p;
                /* 不让标点跑到行首：少塞一个字，把标点挤到下一行 */
                if (fit > 1 && (p + fit) < pend && HReadIsTail(g_rd.text[p + fit]))
                    fit--;
                HReadAddLine(p, fit);
                p += fit;
            }
            i = pend + 1;
        }
        if (g_rd.nln == 0)
            HReadAddLine(0, 0);
    }
}

/* ---------- 目录：从正文里认出章节标题 ----------
   网上下的 txt 九成长这样：
       第0001章 沦陷的鬼故事
       第一章 沦陷的鬼故事
       第12节 xxx / 楔子 / 序章 / 番外1
   只认「独立成行、短、形如章节头」的行，不去碰正文里出现的「第三章」这种词。 */

static int HReadIsChapLine(const wchar_t *s, int n)
{
    int i;

    if (n <= 0 || n > 40)
        return 0;

    /* 第X章 / 第X节 / 第X回 / 第X卷 / 第X话 ... */
    if (s[0] == L'第')
    {
        for (i = 1; i < n && i <= 7; i++)
        {
            wchar_t c = s[i];

            if (c == L'章' || c == L'节' || c == L'回' || c == L'卷'
                || c == L'集' || c == L'篇' || c == L'部' || c == L'话'
                || c == L'幕' || c == L'折')
                return (i > 1) ? 1 : 0;     /* 「第章」不算 */
            if (!((c >= L'0' && c <= L'9')
                  || (c >= 0x4E00 && c <= 0x9FA5)))
                return 0;
        }
        return 0;
    }

    /* 常见固定标题 */
    {
        static const wchar_t *kw[] = {
            L"序章", L"序言", L"楔子", L"引子", L"前言", L"后记",
            L"尾声", L"终章", L"番外", L"完本", L"正文", L"目录"
        };
        int k;

        for (k = 0; k < (int)(sizeof(kw) / sizeof(kw[0])); k++)
        {
            int len = (int)wcslen(kw[k]);

            if (n >= len && wcsncmp(s, kw[k], (size_t)len) == 0)
                return 1;
        }
    }

    /* Chapter 12 / CHAPTER 3 */
    if ((n >= 7 && _wcsnicmp(s, L"Chapter", 7) == 0)
        || (n >= 3 && ((s[0] == L'C' || s[0] == L'c') && s[1] == L'h')))
        return 1;

    /* 纯数字 + 分隔符开头的短行：1. xxx / 001、xxx */
    {
        int d = 0;

        while (d < n && d < 5 && s[d] >= L'0' && s[d] <= L'9')
            d++;
        if (d > 0 && d < n && (s[d] == L'.' || s[d] == L'、'
                               || s[d] == L'．' || s[d] == L' ' || s[d] == L'：'))
            return 1;
    }
    return 0;
}

static void HReadAddChap(int off, const wchar_t *s, int n)
{
    int i;

    if (g_rd.nch >= g_rd.maxch)
    {
        int     cap = (g_rd.maxch == 0) ? 256 : g_rd.maxch * 2;
        HRChap *p   = (HRChap *)realloc(g_rd.ch, (size_t)cap * sizeof(HRChap));

        if (p == NULL)
            return;
        g_rd.ch    = p;
        g_rd.maxch = cap;
    }
    if (n > 63)
        n = 63;
    for (i = 0; i < n; i++)
        g_rd.ch[g_rd.nch].name[i] = s[i];
    g_rd.ch[g_rd.nch].name[n] = L'\0';
    g_rd.ch[g_rd.nch].off    = off;
    g_rd.nch++;
}

static void HReadBuildToc(void)
{
    int i, e, n;

    g_rd.nch = 0;
    if (g_rd.text == NULL || g_rd.tlen <= 0)
        return;

    i = 0;
    while (i < g_rd.tlen)
    {
        e = i;
        while (e < g_rd.tlen && g_rd.text[e] != L'\n')
            e++;
        n = e - i;
        while (n > 0 && (g_rd.text[i + n - 1] == L' ' || g_rd.text[i + n - 1] == 0x3000))
            n--;
        if (HReadIsChapLine(g_rd.text + i, n))
            HReadAddChap(i, g_rd.text + i, n);
        if (g_rd.nch >= 4000)
            break;
        i = e + 1;
    }
    HLog("HReadBuildToc: %d chapters\n", g_rd.nch);
}

/* 给一个字符偏移，找到它所在的折行下标（二分） */
static int HReadLineOfOff(int off)
{
    int lo = 0, hi = g_rd.nln - 1, mid, best = 0;

    if (hi < 0)
        return 0;
    while (lo <= hi)
    {
        mid = (lo + hi) / 2;
        if (g_rd.ln[mid].s <= off)
        {
            best = mid;
            lo   = mid + 1;
        }
        else
        {
            hi = mid - 1;
        }
    }
    return best;
}

/* ---------- 外观：装成 Creo 自己的消息区 ----------
   ★ 下面这些数值全是拿用户截图**逐像素量出来的**，不是猜的：
     - 消息区底色         RGB(238, 241, 242)   （原来我用 250,250,250，白一块特别扎眼）
     - 消息文字色         RGB(75, 75, 75)      （原来是 48,48,48，比 Creo 的黑一档）
     - 消息区上方分隔线   RGB(125, 136, 138)
     - 每条消息前的圆点   RGB(18, 98, 132)，直径 6@96dpi
     - 圆点 / 时间戳 / 正文 三条左沿要和上面那条 Creo 消息对齐，
       否则一眼就是两套排版。实测（168dpi）：圆点 198、时间戳 220、正文 276；
       代码里 x0=127@96dpi（=时间戳左沿），箭头回退 15，时间戳列宽 32。 */
#define HREAD_BG   RGB(238, 241, 242)
#define HREAD_FG   RGB(75, 75, 75)
#define HREAD_DIM  RGB(75, 75, 75)
#define HREAD_FAINT RGB(150, 150, 150)
#define HREAD_SEP  RGB(125, 136, 138)
#define HREAD_ICON RGB(21, 101, 192)
#define HREAD_DOT  RGB(18, 98, 132)

static HBRUSH g_rd_brbg  = NULL;
static HBRUSH g_rd_brdot = NULL;

static HBRUSH HReadBgBrush(void)
{
    if (g_rd_brbg == NULL)
        g_rd_brbg = CreateSolidBrush(HREAD_BG);
    return g_rd_brbg;
}

static HBRUSH HReadDotBrush(void)
{
    if (g_rd_brdot == NULL)
        g_rd_brdot = CreateSolidBrush(HREAD_DOT);
    return g_rd_brdot;
}

/* ---------- 画 ---------- */

static void HReadPaint(HWND h)
{
    PAINTSTRUCT ps;
    HDC         dc;
    RECT        rc, sr;
    wchar_t     buf[96];
    int         k, y, bottom, page, pages;
    int         nowmin;
    SYSTEMTIME  st;

    dc = BeginPaint(h, &ps);
    if (dc == NULL)
        return;
    GetClientRect(h, &rc);

    if (g_rd.mdc != NULL)
    {
        FillRect(g_rd.mdc, &rc, HReadBgBrush());
        SelectObject(g_rd.mdc, g_rd.font);
        SetBkMode(g_rd.mdc, TRANSPARENT);
        SetTextColor(g_rd.mdc, HREAD_FG);

        /* 正文：每行前面挂一个灰色时间戳，行宽还各不相同 —— 这样看起来是
           Creo 连续推了几条消息，而不是一整块连续文字。
           ★ 行尾参差不齐是关键：真消息不会每条都正好顶到同一个 x。 */
        GetLocalTime(&st);
        nowmin = st.wHour * 60 + st.wMinute;
        y = g_rd.pad;
        for (k = 0; k < g_rd.perpage; k++)
        {
            int idx = g_rd.top + k;
            int tm;

            if (idx >= g_rd.nln)
                break;

            /* 越往下时间越新，跟真消息日志一样 */
            tm = (nowmin - (g_rd.perpage - 1 - k) + 1440) % 1440;

            /* 行首那颗圆点：Creo 每条消息前面都有，位置和大小照截图量的 */
            {
                int dsz = MulDiv(6, g_rd.dpi, 96);
                int dx  = g_rd.x0 - MulDiv(15, g_rd.dpi, 96);
                int dy  = y + (g_rd.lineh - dsz) / 2;
                HBRUSH ob = (HBRUSH)SelectObject(g_rd.mdc, HReadDotBrush());
                HPEN   op = (HPEN)SelectObject(g_rd.mdc,
                                               GetStockObject(NULL_PEN));

                Ellipse(g_rd.mdc, dx, dy, dx + dsz, dy + dsz);
                SelectObject(g_rd.mdc, ob);
                SelectObject(g_rd.mdc, op);
            }

            SetTextColor(g_rd.mdc, HREAD_DIM);
            swprintf_s(buf, 96, L"%02d:%02d", tm / 60, tm % 60);
            TextOutW(g_rd.mdc, g_rd.x0, y, buf, (int)wcslen(buf));

            SetTextColor(g_rd.mdc, HREAD_FG);
            if (g_rd.ln[idx].n > 0)
            {
                TextOutW(g_rd.mdc, g_rd.x0 + g_rd.tsw, y,
                         g_rd.text + g_rd.ln[idx].s, g_rd.ln[idx].n);
            }
            y += g_rd.lineh;
        }

        /* 右边信息栏：页码 + 目录。做成很淡的灰字、不画分隔线，
           免得看起来像个界面控件 */
        if (g_rd.rightw > 0)
        {
            pages = (g_rd.perpage > 0)
                    ? ((g_rd.nln + g_rd.perpage - 1) / g_rd.perpage) : 1;
            page  = (g_rd.perpage > 0) ? (g_rd.top / g_rd.perpage + 1) : 1;
            if (page > pages)
                page = pages;
            swprintf_s(buf, 96, L"%d / %d", page, pages);

            SetTextColor(g_rd.mdc, HREAD_FAINT);
            {
                SIZE sz;

                GetTextExtentPoint32W(g_rd.mdc, buf, (int)wcslen(buf), &sz);
                TextOutW(g_rd.mdc, rc.right - g_rd.pad - sz.cx, g_rd.pad + 1,
                         buf, (int)wcslen(buf));
            }
            if (g_rd.nch > 0)
            {
                const wchar_t *toc = L"目录";
                SIZE sz;

                GetTextExtentPoint32W(g_rd.mdc, toc, 2, &sz);
                TextOutW(g_rd.mdc, rc.right - g_rd.pad - sz.cx,
                         g_rd.pad + g_rd.lineh, toc, 2);
            }
        }

        /* 还没选书的时候别让窗口空白，给一行提示 */
        if (g_rd.tlen <= 0)
        {
            const wchar_t *tip = L"中键选择 txt 文件";
            SIZE tsz;

            SetTextColor(g_rd.mdc, HREAD_DIM);
            GetTextExtentPoint32W(g_rd.mdc, tip, (int)wcslen(tip), &tsz);
            TextOutW(g_rd.mdc, (rc.right - tsz.cx) / 2, g_rd.pad, tip,
                     (int)wcslen(tip));
        }

        /* 上下都不画分隔线：让它彻底融进 Creo 自己的消息区，
           连边界都看不出来 */
        BitBlt(dc, 0, 0, rc.right, rc.bottom, g_rd.mdc, 0, 0, SRCCOPY);
        (void)sr;
        (void)bottom;
    }
    EndPaint(h, &ps);
}

/* ---------- 字体 / 缓冲 ---------- */

static void HReadBuildFont(void)
{
    if (g_rd.font != NULL)
        DeleteObject(g_rd.font);
    g_rd.font = CreateFontW(-MulDiv(g_rd.pt, g_rd.dpi, 72), 0, 0, 0, FW_NORMAL,
                            FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                            L"Microsoft YaHei");
    if (g_rd.font == NULL)
        g_rd.font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    g_rd.lineh = MulDiv(g_rd.pt * 17, g_rd.dpi, 72 * 10);

    if (g_rd.mdc != NULL)
        SelectObject(g_rd.mdc, g_rd.font);
}

static void HReadBuildBuf(HWND h)
{
    HDC     dc;
    RECT    rc;

    dc = GetDC(h);
    GetClientRect(h, &rc);
    if (g_rd.mbmp != NULL)
    {
        DeleteObject(g_rd.mbmp);
        g_rd.mbmp = NULL;
    }
    if (g_rd.mdc != NULL)
    {
        DeleteDC(g_rd.mdc);
        g_rd.mdc = NULL;
    }
    g_rd.mdc  = CreateCompatibleDC(dc);
    g_rd.mbmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    if (g_rd.mdc != NULL && g_rd.mbmp != NULL)
    {
        SelectObject(g_rd.mdc, g_rd.mbmp);
        SelectObject(g_rd.mdc, g_rd.font);
    }
    ReleaseDC(h, dc);
}

/* ---------- 滚动 ---------- */

static void HReadClamp(void)
{
    int maxTop = g_rd.nln - 1;

    if (maxTop < 0)
        maxTop = 0;
    if (g_rd.top > maxTop)
        g_rd.top = maxTop;
    if (g_rd.top < 0)
        g_rd.top = 0;
    SetScrollRange(g_rd.hwnd, SB_VERT, 0, maxTop, TRUE);
    SetScrollPos(g_rd.hwnd, SB_VERT, g_rd.top, TRUE);
}

static void HReadScroll(int delta)
{
    g_rd.top += delta;
    HReadClamp();
    InvalidateRect(g_rd.hwnd, NULL, FALSE);
}

/* ---------- 打开文件 ---------- */

static void HReadOpenDialog(HWND owner);

static int HReadLoadAndShow(const wchar_t *path)
{
    int   rc, pos;
    DWORD t0, t1, t2, t3;

    t0 = GetTickCount();
    rc = HReadLoadFile(path);
    if (rc != 0)
        return rc;
    wcsncpy_s(g_rd.path, MAX_PATH, path, _TRUNCATE);
    t1 = GetTickCount();
    HReadBuildToc();
    t2 = GetTickCount();
    HReadRewrap();
    t3 = GetTickCount();
    pos = HReadLookupPos(path);
    g_rd.top = (pos > 0) ? pos : 0;
    HReadClamp();
    InvalidateRect(g_rd.hwnd, NULL, FALSE);
    HLog("HReadLoadAndShow: %d 字 / %d 行 / %d 章  读盘 %lu ms、分章 %lu ms、折行 %lu ms\n",
         g_rd.tlen, g_rd.nln, g_rd.nch,
         (unsigned long)(t1 - t0), (unsigned long)(t2 - t1),
         (unsigned long)(t3 - t2));
    return 0;
}

/* ---------- 目录弹窗：贴在面板上方，自绘，绝不抢焦点 ----------
   ★ 为什么不用 LISTBOX、也不 SetFocus：
     列表框想收滚轮/键盘就非得抢焦点；一抢焦点，Creo 会把挂在它名下的面板
     当成「附属窗失去激活」顺手压下去 —— 实测点一下「目录」整条面板直接消失。
     所以这里全程 WS_EX_NOACTIVATE：不 SetFocus、不 SetForegroundWindow，
     自己画、自己处理点击，靠 400ms 定时器看「光标有没有离开」来收起。 */

#define HREAD_TOC_CLASS L"H_ManualToc"

typedef struct
{
    int top;        /* 第一行对应的 item 下标 */
    int nitems;
    int rows;       /* 一屏几行 */
    int itemh;      /* 行高 */
    int hdrh;       /* 顶部「数字跳转」行的高度 */
    int hot;        /* 鼠标悬停的 item（-1 = 没有） */
    int pressed;
    int moved;
    int press_y;
    int press_top;
    wchar_t buf[12];/* 用户敲的章节号（字符串，便于退格） */
    int     nbuf;
} HToc;

static HToc g_toc;

/* ---------- 数字跳转的键盘输入 ----------
   ★ 上一版用的是线程级 WH_KEYBOARD 钩子，实测让 Creo 整体变卡：
     钩子挂在 UI 线程上，**每条键盘消息都要同步回调本 DLL**，等于给 Creo 的
     消息循环加了外部负担。这里整个拆掉，改成**只在目录弹窗开着时**跑的 20ms
     轮询（GetAsyncKeyState + 自己边沿检测），窗口一关立刻 KillTimer。
   ★ 不打开目录时连定时器都不存在 ⇒ 对 Creo 的性能影响为零。
   ★ 为什么不用 EDIT 控件：EDIT 收字符必须有焦点，一抢焦点 Creo 标题栏变灰、
     面板还会被压下去（前面踩过）。所以只能这样"偷看"键状态。
   ★ 代价：轮询吞不掉按键，敲的数字同时也送到 Creo。目录弹窗只存在几百毫秒，
     且 Creo 图形区没有文本输入焦点，实际没有副作用。 */
#define HTOC_KEY_TIMER 3
#define HTOC_POLL_MS   20

static BYTE g_toc_kprev[256];

static const int g_toc_keys[] = {
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9',
    VK_NUMPAD0, VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD4,
    VK_NUMPAD5, VK_NUMPAD6, VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9,
    VK_BACK, VK_RETURN, VK_ESCAPE
};

#define HTOC_NKEYS ((int)(sizeof(g_toc_keys) / sizeof(g_toc_keys[0])))

static void HTocJumpNumber(void);
static void HReadTocClose(void);

/* 打开弹窗时把当前键状态记为"已按下"，免得刚好按着键就误触发 */
static void HTocKeyReset(void)
{
    int i, k;

    ZeroMemory(g_toc_kprev, sizeof(g_toc_kprev));
    for (i = 0; i < HTOC_NKEYS; i++)
    {
        k = g_toc_keys[i];
        g_toc_kprev[k] = (GetAsyncKeyState(k) & 0x8000) ? 1 : 0;
    }
}

static void HTocKeyDown(int vk)
{
    HWND th = g_rd.toc;

    if (th == NULL || !IsWindow(th))
        return;

    if (vk >= '0' && vk <= '9')
    {
        if (g_toc.nbuf < 9)
        {
            g_toc.buf[g_toc.nbuf++] = (wchar_t)vk;
            g_toc.buf[g_toc.nbuf]   = 0;
            InvalidateRect(th, NULL, FALSE);
        }
        return;
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
    {
        if (g_toc.nbuf < 9)
        {
            g_toc.buf[g_toc.nbuf++] = (wchar_t)(L'0' + (vk - VK_NUMPAD0));
            g_toc.buf[g_toc.nbuf]   = 0;
            InvalidateRect(th, NULL, FALSE);
        }
        return;
    }
    if (vk == VK_BACK)
    {
        if (g_toc.nbuf > 0)
        {
            g_toc.buf[--g_toc.nbuf] = 0;
            InvalidateRect(th, NULL, FALSE);
        }
        return;
    }
    if (vk == VK_RETURN)
    {
        if (g_toc.nbuf > 0)
            HTocJumpNumber();
        return;
    }
    if (vk == VK_ESCAPE)
    {
        if (g_toc.nbuf > 0)
        {
            g_toc.nbuf   = 0;
            g_toc.buf[0] = 0;
            InvalidateRect(th, NULL, FALSE);
        }
        else
        {
            HReadTocClose();
        }
    }
}

static void HTocPollKeys(void)
{
    int i, k, down;

    if (g_rd.toc == NULL || !IsWindow(g_rd.toc))
        return;
    for (i = 0; i < HTOC_NKEYS; i++)
    {
        k    = g_toc_keys[i];
        down = (GetAsyncKeyState(k) & 0x8000) ? 1 : 0;
        if (down && !g_toc_kprev[k])
        {
            g_toc_kprev[k] = 1;
            HTocKeyDown(k);
            if (g_rd.toc == NULL || !IsWindow(g_rd.toc))
                return;             /* 刚才回车跳走了，弹窗已销毁 */
        }
        else
        {
            g_toc_kprev[k] = (BYTE)down;
        }
    }
}

static void HReadTocClose(void)
{
    HWND t = g_rd.toc;

    if (t != NULL && IsWindow(t))
        KillTimer(t, HTOC_KEY_TIMER);   /* 轮询定时器跟着弹窗一起停 */
    g_rd.toc = NULL;
    if (t != NULL && IsWindow(t))
    {
        HLog("HReadTocClose\n");
        DestroyWindow(t);
        g_rd.raise = 1;             /* 目录一关，把面板重新顶上来 */
    }
}

/* 敲完数字回车：按目录序号（等于列表里显示的编号）跳过去 */
static void HTocJumpNumber(void)
{
    int n, i;

    if (g_rd.toc == NULL || !IsWindow(g_rd.toc))
        return;
    n = _wtoi(g_toc.buf);
    if (n <= 0)
        return;
    if (g_rd.nch <= 0)
    {
        HLog("HTocJumpNumber: no chapters\n");
        return;
    }
    if (n > g_rd.nch)               /* 超了就落到最后一章 */
    {
        HLog("HTocJumpNumber: %d > %d, clamp\n", n, g_rd.nch);
        n = g_rd.nch;
    }
    i = n - 1;
    HReadTocClose();
    g_rd.top = HReadLineOfOff(g_rd.ch[i].off);
    HReadClamp();
    HReadSavePos();
    InvalidateRect(g_rd.hwnd, NULL, FALSE);
    HLog("HReadToc: number jump to chapter %d\n", n);
}

static void HReadTocJump(int idx)
{
    HWND creo;

    if (idx == 0)                       /* 第 0 项 = 换一本书 */
    {
        creo = (g_rd.creo != NULL) ? g_rd.creo : g_rd.hwnd;
        HReadTocClose();
        HReadOpenDialog(creo);
        return;
    }
    idx--;
    if (idx < 0 || idx >= g_rd.nch || g_rd.hwnd == NULL)
        return;
    HReadTocClose();
    g_rd.top = HReadLineOfOff(g_rd.ch[idx].off);
    HReadClamp();
    HReadSavePos();
    InvalidateRect(g_rd.hwnd, NULL, FALSE);
    HLog("HReadToc: jump to chapter %d\n", idx + 1);
}

static void HReadTocItemText(int i, wchar_t *buf, size_t cap)
{
    if (i == 0)
        wcscpy_s(buf, cap, L"【换一本书…】");
    else if (g_rd.nch == 0)
        wcscpy_s(buf, cap, L"（这本书没认出章节）");
    else
        swprintf_s(buf, cap, L"%d. %s", i, g_rd.ch[i - 1].name);
}

static void HReadTocSetTop(int top)
{
    int maxTop = g_toc.nitems - g_toc.rows;

    if (maxTop < 0)
        maxTop = 0;
    if (top > maxTop)
        top = maxTop;
    if (top < 0)
        top = 0;
    if (top != g_toc.top)
    {
        g_toc.top = top;
        InvalidateRect(g_rd.toc, NULL, FALSE);
    }
}

/* 隐藏的消息窗口：跟随定时器、W/S 轮询定时器都挂在它上面。
   提前声明，因为下面的按键轮询要引用它。 */
static HWND g_rd_hotwnd = NULL;

/* ---------- W / S 键上下操控（面板不抢焦点，所以只能轮询） ----------
   ★ 为什么不用钩子：上一版用 WH_KEYBOARD 钩子把 Creo 整体拖卡了，已彻底废弃。
     这里沿用目录数字输入那套：**只在面板可见时**跑一个 30ms 定时器，
     用 GetAsyncKeyState 做边沿检测；面板一收起来立刻 KillTimer。
   ★ 按键不会被吞掉（轮询做不到），W/S 也会送到 Creo。图形区没有文本焦点，
     Creo 对单个字母不响应，实测无副作用。
   ★ 按住不放：先停 400ms，之后每 70ms 走一行，长按可以连续读。
   ★ 目录开着的时候 W/S 改成滚目录列表，省得手指在鼠标键之间来回换。 */
#define HREAD_KEY_TIMER 4
#define HREAD_KEY_MS    30
#define HREAD_KEY_DELAY 400
#define HREAD_KEY_REPEAT 70

typedef struct
{
    int   down;
    DWORD t0;           /* 按下的时刻 */
    DWORD tlast;        /* 上次触发的时刻 */
} HReadKey;

static HReadKey g_rd_key[256];

static void HReadKeyFire(int vk)
{
    if (g_rd.toc != NULL && IsWindow(g_rd.toc))
    {
        HReadTocSetTop((vk == 'W') ? (g_toc.top - 1) : (g_toc.top + 1));
        return;
    }
    HReadScroll((vk == 'W') ? -1 : 1);
}

/* 开始轮询前，把"现在已经按住"的键当作已按下，避免一开面板就跳一行 */
static void HReadKeyReset(void)
{
    static const int keys[] = { 'W', 'S' };
    int   i;
    DWORD now = GetTickCount();

    ZeroMemory(g_rd_key, sizeof(g_rd_key));
    for (i = 0; i < (int)(sizeof(keys) / sizeof(keys[0])); i++)
    {
        int k = keys[i];

        if (GetAsyncKeyState(k) & 0x8000)
        {
            g_rd_key[k].down  = 1;
            g_rd_key[k].t0    = now;
            g_rd_key[k].tlast = now;
        }
    }
}

static void HReadPollKeys(void)
{
    static const int keys[] = { 'W', 'S' };
    DWORD now = GetTickCount();
    int   i, mod;

    if (g_rd.hwnd == NULL || !IsWindow(g_rd.hwnd)
        || !IsWindowVisible(g_rd.hwnd))
        return;

    /* 带 Ctrl/Alt/Shift 的是 Creo 的快捷键，别抢：只更新状态、不动作 */
    mod = ((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_MENU)
            | GetAsyncKeyState(VK_SHIFT)) & 0x8000) ? 1 : 0;

    for (i = 0; i < (int)(sizeof(keys) / sizeof(keys[0])); i++)
    {
        int k      = keys[i];
        int isdown = (GetAsyncKeyState(k) & 0x8000) ? 1 : 0;

        if (!isdown)
        {
            g_rd_key[k].down = 0;
            continue;
        }
        if (!g_rd_key[k].down)
        {
            g_rd_key[k].down  = 1;
            g_rd_key[k].t0    = now;
            g_rd_key[k].tlast = now;
            if (!mod)
                HReadKeyFire(k);
        }
        else if (!mod && now - g_rd_key[k].t0 > HREAD_KEY_DELAY
                 && now - g_rd_key[k].tlast > HREAD_KEY_REPEAT)
        {
            g_rd_key[k].tlast = now;
            HReadKeyFire(k);
        }
    }
}

/* 面板可见才跑定时器；一收起就停，平常对 Creo 零负担 */
static void HReadKeyTimerSync(void)
{
    int want = (g_rd.keepopen && g_rd.hwnd != NULL && IsWindow(g_rd.hwnd)
                && IsWindowVisible(g_rd.hwnd)) ? 1 : 0;

    if (want && !g_rd.keytimer && g_rd_hotwnd != NULL)
    {
        HReadKeyReset();
        SetTimer(g_rd_hotwnd, HREAD_KEY_TIMER, HREAD_KEY_MS, NULL);
        g_rd.keytimer = 1;
        HLog("HReadKeyTimerSync: poll on (W/S)\n");
    }
    else if (!want && g_rd.keytimer)
    {
        if (g_rd_hotwnd != NULL)
            KillTimer(g_rd_hotwnd, HREAD_KEY_TIMER);
        g_rd.keytimer = 0;
        HLog("HReadKeyTimerSync: poll off\n");
    }
}

static void HReadTocPaint(HWND h)
{
    PAINTSTRUCT ps;
    HDC         dc;
    RECT        rc, hr;
    wchar_t     buf[112];
    int         i, y;

    dc = BeginPaint(h, &ps);
    if (dc == NULL)
        return;
    GetClientRect(h, &rc);
    FillRect(dc, &rc, HReadBgBrush());
    SelectObject(dc, g_rd.font);
    SetBkMode(dc, TRANSPARENT);

    /* 顶部一行：数字跳转。没敲数字时是浅灰提示，敲了就显示「→ 第 123 章」 */
    if (g_toc.nbuf == 0)
    {
        const wchar_t *hint = L"输入章节号，回车跳转";

        SetTextColor(dc, HREAD_FAINT);
        TextOutW(dc, MulDiv(8, g_rd.dpi, 96), MulDiv(3, g_rd.dpi, 96),
                 hint, (int)wcslen(hint));
    }
    else
    {
        swprintf_s(buf, 112, L"→ 第 %s 章   回车跳转，Esc 取消", g_toc.buf);
        SetTextColor(dc, RGB(16, 66, 122));
        TextOutW(dc, MulDiv(8, g_rd.dpi, 96), MulDiv(3, g_rd.dpi, 96),
                 buf, (int)wcslen(buf));
    }

    for (i = 0; i < g_toc.rows; i++)
    {
        int idx = g_toc.top + i;

        if (idx >= g_toc.nitems)
            break;
        y = g_toc.hdrh + i * g_toc.itemh;
        if (idx == g_toc.hot)
        {
            HBRUSH b = CreateSolidBrush(RGB(229, 241, 251));

            hr.left   = 1;
            hr.top    = y;
            hr.right  = rc.right - 1;
            hr.bottom = y + g_toc.itemh;
            FillRect(dc, &hr, b);
            DeleteObject(b);
            SetTextColor(dc, RGB(16, 66, 122));
        }
        else
        {
            SetTextColor(dc, (idx == 0) ? HREAD_DIM : HREAD_FG);
        }
        HReadTocItemText(idx, buf, 112);
        TextOutW(dc, MulDiv(8, g_rd.dpi, 96),
                 y + (g_toc.itemh - g_rd.lineh) / 2,
                 buf, (int)wcslen(buf));
    }

    /* 上下还有内容时，右边画个小三角提示 */
    SetTextColor(dc, HREAD_DIM);
    if (g_toc.top > 0)
        TextOutW(dc, rc.right - MulDiv(14, g_rd.dpi, 96), 1, L"▲", 1);
    if (g_toc.top + g_toc.rows < g_toc.nitems)
        TextOutW(dc, rc.right - MulDiv(14, g_rd.dpi, 96),
                 rc.bottom - g_rd.lineh - 1, L"▼", 1);

    EndPaint(h, &ps);
}

static LRESULT CALLBACK HReadTocProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_PAINT:
        HReadTocPaint(h);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_MOUSEWHEEL:
        HReadTocSetTop(g_toc.top - (GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA));
        return 0;

    case WM_MOUSEMOVE:
        {
            int y   = (int)(short)HIWORD(lp);
            int idx = (y >= g_toc.hdrh)
                      ? (g_toc.top + (y - g_toc.hdrh) / g_toc.itemh) : -1;

            if (g_toc.pressed)          /* 按住往上/下拖 = 滚动 */
            {
                int dy = y - g_toc.press_y;

                if (dy >= g_toc.itemh || dy <= -g_toc.itemh)
                {
                    int step = dy / g_toc.itemh;

                    HReadTocSetTop(g_toc.press_top - step);
                    g_toc.press_y += step * g_toc.itemh;
                    g_toc.moved = 1;
                }
                return 0;
            }
            if (idx >= 0 && idx < g_toc.nitems && idx != g_toc.hot)
            {
                g_toc.hot = idx;
                InvalidateRect(h, NULL, FALSE);
            }
            else if (idx < 0 && g_toc.hot != -1)
            {
                g_toc.hot = -1;
                InvalidateRect(h, NULL, FALSE);
            }
        }
        return 0;

    case WM_LBUTTONDOWN:
        g_toc.pressed   = 1;
        g_toc.moved     = 0;
        g_toc.press_y   = (int)(short)HIWORD(lp);
        g_toc.press_top = g_toc.top;
        return 0;

    case WM_LBUTTONUP:                  /* 单击一行就跳过去 */
        if (g_toc.pressed && !g_toc.moved)
        {
            int y   = (int)(short)HIWORD(lp);
            int idx = (y >= g_toc.hdrh)
                      ? (g_toc.top + (y - g_toc.hdrh) / g_toc.itemh) : -1;

            if (idx >= 0 && idx < g_toc.nitems)
            {
                HReadTocJump(idx);
                return 0;
            }
        }
        g_toc.pressed = 0;
        return 0;

    case WM_TIMER:                      /* 20ms 轮询数字键（只在弹窗活着时跑） */
        if ((UINT_PTR)wp == HTOC_KEY_TIMER)
        {
            KillTimer(h, HTOC_KEY_TIMER);   /* 单次：处理完再续，避免堆积 */
            HTocPollKeys();
            if (g_rd.toc != NULL && IsWindow(g_rd.toc))
                SetTimer(h, HTOC_KEY_TIMER, HTOC_POLL_MS, NULL);
            return 0;
        }
        return 0;

    case WM_DESTROY:
        KillTimer(h, HTOC_KEY_TIMER);
        if (g_rd.toc == h)
            g_rd.toc = NULL;
        return 0;

    default:
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void HReadTocOpen(void)
{
    HINSTANCE hi = GetModuleHandleW(NULL);
    RECT      rr;
    int       dpi = (g_rd.dpi > 0) ? g_rd.dpi : 96;
    int       w, h, n, xx, yy, i, sel = 0, toff;

    if (g_rd.hwnd == NULL || !IsWindow(g_rd.hwnd))
        return;
    if (g_rd.toc != NULL && IsWindow(g_rd.toc))
    {
        HReadTocClose();                /* 再点一次 = 收起 */
        return;
    }

    n = g_rd.nch + 1;                   /* +1 = 「换一本书」 */
    if (g_rd.nch == 0)
        n = 2;

    g_toc.itemh = g_rd.lineh + MulDiv(6, dpi, 96);
    g_toc.hdrh  = g_rd.lineh + MulDiv(8, dpi, 96);   /* 顶部数字跳转行 */
    w = MulDiv(340, dpi, 96);
    h = g_toc.hdrh + g_toc.itemh * ((n > 15) ? 15 : n) + MulDiv(4, dpi, 96);

    g_toc.rows = (h - g_toc.hdrh - MulDiv(4, dpi, 96)) / g_toc.itemh;
    if (g_toc.rows < 1)
        g_toc.rows = 1;
    g_toc.nitems  = n;
    g_toc.hot     = -1;
    g_toc.pressed = 0;
    g_toc.moved   = 0;
    g_toc.nbuf    = 0;
    g_toc.buf[0]  = 0;

    /* 打开时定位到「当前读到的那一章」 */
    toff = 0;
    if (g_rd.top >= 0 && g_rd.top < g_rd.nln)
        toff = g_rd.ln[g_rd.top].s;
    for (i = 0; i < g_rd.nch; i++)
    {
        if (g_rd.ch[i].off <= toff)
            sel = i + 1;
        else
            break;
    }
    g_toc.top = (sel > 2) ? (sel - 2) : 0;
    if (g_toc.top > n - g_toc.rows)
        g_toc.top = (n > g_toc.rows) ? (n - g_toc.rows) : 0;
    if (g_toc.top < 0)
        g_toc.top = 0;

    GetWindowRect(g_rd.hwnd, &rr);
    xx = rr.right - w - MulDiv(10, dpi, 96);
    yy = rr.top - h - MulDiv(6, dpi, 96);
    if (yy < MulDiv(4, dpi, 96))
        yy = MulDiv(4, dpi, 96);
    if (xx < 0)
        xx = 0;

    g_rd.toc = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                               HREAD_TOC_CLASS, L"",
                               WS_POPUP | WS_BORDER,
                               xx, yy, w, h,
                               (g_rd.creo != NULL) ? g_rd.creo : NULL,
                               NULL, hi, NULL);
    if (g_rd.toc == NULL)
    {
        HLog("HReadTocOpen: create failed %lu\n", (unsigned long)GetLastError());
        return;
    }
    ShowWindow(g_rd.toc, SW_SHOWNOACTIVATE);
    SetWindowPos(g_rd.toc, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    HTocKeyReset();                 /* 数字跳转：开始轮询（弹窗关掉就停） */
    SetTimer(g_rd.toc, HTOC_KEY_TIMER, HTOC_POLL_MS, NULL);
    HLog("HReadTocOpen: hwnd=%p items=%d top=%d rows=%d\n",
         (void *)g_rd.toc, n, g_toc.top, g_toc.rows);
}

/* 光标一离开「目录 + 面板」这块区域就收起（不依赖焦点） */
static void HReadTocAutoClose(void)
{
    POINT pt;
    RECT  a, b;

    if (g_rd.toc == NULL || !IsWindow(g_rd.toc))
        return;
    if (GetKeyState(VK_LBUTTON) & 0x8000)
        return;                         /* 正按着鼠标拖，别抢 */
    GetCursorPos(&pt);
    if (GetWindowRect(g_rd.toc, &a) && PtInRect(&a, pt))
        return;
    if (g_rd.hwnd != NULL && IsWindow(g_rd.hwnd)
        && GetWindowRect(g_rd.hwnd, &b) && PtInRect(&b, pt))
        return;
    HReadTocClose();
}
/* ---------- 窗口过程 ---------- */

static LRESULT CALLBACK HReadProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CREATE:
        return 0;

    case WM_SIZE:
        if (g_rd.mdc != NULL)
        {
            RECT rc;

            GetClientRect(h, &rc);
            HReadBuildBuf(h);
            g_rd.x0     = MulDiv(127, g_rd.dpi, 96);
            g_rd.tsw    = MulDiv(32, g_rd.dpi, 96);
            g_rd.rightw = MulDiv(96,  g_rd.dpi, 96);
            g_rd.perpage = (rc.bottom - g_rd.pad * 2) / g_rd.lineh;
            if (g_rd.perpage < 1)
                g_rd.perpage = 1;
            if (g_rd.wantlines > 0 && g_rd.perpage > g_rd.wantlines)
                g_rd.perpage = g_rd.wantlines;
            HReadRewrap();
            HReadClamp();
        }
        return 0;

    case WM_PAINT:
        HReadPaint(h);
        return 0;

    case WM_ERASEBKGND:
        return 1;               /* 双缓冲自己画，别闪 */

    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = MulDiv(240, g_rd.dpi, 96);
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = MulDiv(180, g_rd.dpi, 96);
        return 0;

    case WM_MOUSEWHEEL:             /* 一格一行，别一下跳好几行看不全 */
        HReadScroll(-GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return 0;

    case WM_VSCROLL:
        switch (LOWORD(wp))
        {
        case SB_LINEUP:      HReadScroll(-1); break;
        case SB_LINEDOWN:    HReadScroll(1); break;
        case SB_PAGEUP:      HReadScroll(-(g_rd.perpage - 1)); break;
        case SB_PAGEDOWN:    HReadScroll(g_rd.perpage - 1); break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK:  g_rd.top = HIWORD(wp); HReadClamp();
                             InvalidateRect(h, NULL, FALSE); break;
        case SB_TOP:         HReadScroll(-g_rd.nln); break;
        case SB_BOTTOM:      HReadScroll(g_rd.nln); break;
        default: break;
        }
        return 0;

    case WM_LBUTTONDOWN:            /* 不抢焦点：左键点正文 = 下一页；点右侧信息栏 = 目录 */
        {
            RECT rc;
            int  mx = (int)(short)LOWORD(lp);
            int  inbar;

            GetClientRect(h, &rc);
            inbar = (g_rd.rightw > 0 && mx >= rc.right - g_rd.rightw);
            if (g_rd.toc != NULL && IsWindow(g_rd.toc))
            {
                HReadTocClose();        /* 目录开着：点哪儿都先收起 */
                if (inbar)
                    return 0;           /* 点的是「目录」本身 = 单纯收起 */
            }
            else if (inbar)
            {
                HReadTocOpen();
                return 0;
            }
        }
        HReadScroll((g_rd.perpage > 1) ? (g_rd.perpage - 1) : 1);
        return 0;

    case WM_RBUTTONDOWN:            /* 右键 = 上一页 */
        HReadScroll(-((g_rd.perpage > 1) ? (g_rd.perpage - 1) : 1));
        return 0;

    case WM_MBUTTONDOWN:            /* 中键 = 换一本 */
        HReadOpenDialog((g_rd.creo != NULL) ? g_rd.creo : h);
        return 0;

    case WM_KEYDOWN:
        switch (wp)
        {
        case VK_UP:    HReadScroll(-1); return 0;
        case VK_DOWN:  HReadScroll(1); return 0;
        case VK_PRIOR: HReadScroll(-(g_rd.perpage - 1)); return 0;
        case VK_NEXT:  HReadScroll(g_rd.perpage - 1); return 0;
        case VK_SPACE: HReadScroll(g_rd.perpage - 1); return 0;
        case VK_HOME:  HReadScroll(-g_rd.nln); return 0;
        case VK_END:   HReadScroll(g_rd.nln); return 0;
        case VK_ESCAPE:
            HReadSavePos();
            ShowWindow(h, SW_HIDE);
            return 0;
        case VK_OEM_PLUS:
        case VK_ADD:
            if (GetKeyState(VK_CONTROL) & 0x8000)
            {
                if (g_rd.pt < 36)
                {
                    g_rd.pt += 1;
                    HReadBuildFont();
                    HReadBuildBuf(h);
                    HReadRewrap();
                    HReadClamp();
                    InvalidateRect(h, NULL, FALSE);
                }
                return 0;
            }
            break;
        case VK_OEM_MINUS:
        case VK_SUBTRACT:
            if (GetKeyState(VK_CONTROL) & 0x8000)
            {
                if (g_rd.pt > 9)
                {
                    g_rd.pt -= 1;
                    HReadBuildFont();
                    HReadBuildBuf(h);
                    HReadRewrap();
                    HReadClamp();
                    InvalidateRect(h, NULL, FALSE);
                }
                return 0;
            }
            break;
        default:
            break;
        }
        if (wp == 'O' && (GetKeyState(VK_CONTROL) & 0x8000))
        {
            HReadOpenDialog(h);
            return 0;
        }
        return 0;

    case WM_CLOSE:
        HReadSavePos();
        ShowWindow(h, SW_HIDE);
        return 0;

    case WM_DESTROY:
        HReadSavePos();
        return 0;               /* ★ 千万不要 PostQuitMessage */

    default:
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void HReadOpenDialog(HWND owner)
{
    OPENFILENAMEW ofn;
    wchar_t       file[MAX_PATH * 2];
    int           rc;

    memset(file, 0, sizeof(file));
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = owner;
    ofn.lpstrFilter = L"文本文件\0*.txt\0所有文件\0*.*\0";
    ofn.lpstrFile   = file;
    ofn.nMaxFile    = MAX_PATH * 2;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    if (GetOpenFileNameW(&ofn) == 0)
        return;

    HReadSavePos();                     /* 先把上一本记下 */
    rc = HReadLoadAndShow(file);
    if (rc != 0)
    {
        MessageBoxW(owner,
                    (rc == -1) ? L"打不开这个文件。" :
                    (rc == -2) ? L"文件是空的。" :
                    (rc == -3) ? L"文件太大（超过 40 MB）。" :
                    (rc == -5) ? L"文件编码认不出来。" :
                                 L"读取失败。",
                    L"操作手册", MB_OK | MB_ICONINFORMATION);
        return;
    }
}

/* Creo 主窗口 = 前台窗口的顶层祖先，且必须属于本进程
   （本 DLL 跑在 Creo 进程里，pid 相同就是自己人） */
static HWND HReadCreoWnd(void)
{
    HWND  fg;
    HWND  root;
    DWORD pid = 0;

    fg = GetForegroundWindow();
    if (fg == NULL)
        return NULL;
    root = GetAncestor(fg, GA_ROOT);
    if (root == NULL)
        root = fg;
    GetWindowThreadProcessId(root, &pid);
    if (pid != GetCurrentProcessId())
        return NULL;
    return root;
}

/* 贴到 Creo 主窗口底部：整宽、固定高度、让开 Creo 自己的状态栏 */
static void HReadDock(void)
{
    RECT cr;
    int  dpi = (g_rd.dpi > 0) ? g_rd.dpi : 96;
    int  hh, bot;

    if (g_rd.hwnd == NULL || !IsWindow(g_rd.hwnd))
        return;
    if (g_rd.creo == NULL || !IsWindow(g_rd.creo))
        g_rd.creo = HReadCreoWnd();
    if (g_rd.creo == NULL || !GetWindowRect(g_rd.creo, &cr))
        return;

    hh  = g_rd.lineh * ((g_rd.wantlines > 0) ? g_rd.wantlines : 3)
          + g_rd.pad * 2 + 2;                   /* 三行正文，正好一条消息条 */
    if (hh < MulDiv(30, dpi, 96))
        hh = MulDiv(30, dpi, 96);
    bot = cr.bottom - MulDiv(42, dpi, 96);      /* 让开状态栏；用户要求再往上抬一点 */
    if (cr.bottom - cr.top < MulDiv(300, dpi, 96))
        return;                                  /* 窗口太矮就不动 */
    {
        RECT cur;

        /* 位置没变就别动：SetWindowPos 会连带触发 WM_SIZE → 重新折行 */
        if (GetWindowRect(g_rd.hwnd, &cur)
            && cur.left == cr.left && cur.top == bot - hh
            && cur.right == cr.right && cur.bottom == bot)
            return;
    }
    SetWindowPos(g_rd.hwnd, NULL, cr.left, bot - hh,
                 cr.right - cr.left, hh,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

/* ---------- 入口 ---------- */

static int HReadShow(void)
{
    static int  registered = 0;
    HINSTANCE   hi;
    WNDCLASSEXW wc;
    RECT        rc;
    HWND        owner;
    int         w, h, x, y;
    HDC         dc;

    hi = GetModuleHandleW(NULL);

    if (g_rd.hwnd != NULL && IsWindow(g_rd.hwnd))
    {
        g_rd.user_off = 0;
        g_rd.keepopen = 1;
        HReadDock();
        SetWindowPos(g_rd.hwnd, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(g_rd.hwnd, NULL, FALSE);
        HLog("HReadShow: re-show hwnd=%p\n", (void *)g_rd.hwnd);
        HReadKeyTimerSync();            /* 起来就开始收 W/S */
        return 1;
    }

    if (!registered)
    {
        HReadLoadState();
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = HReadProc;
        wc.hInstance     = hi;
        wc.hCursor       = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = HReadBgBrush();
        wc.lpszClassName = L"H_ManualDlg";
        if (RegisterClassExW(&wc) == 0
            && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        {
            HLog("HReadShow: RegisterClass failed %lu\n",
                 (unsigned long)GetLastError());
            return 0;
        }
        registered = 1;

        /* 目录弹窗的窗口类 */
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = HReadTocProc;
        wc.hInstance     = hi;
        wc.hbrBackground = HReadBgBrush();
        wc.hCursor       = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = HREAD_TOC_CLASS;
        RegisterClassExW(&wc);
    }

    dc = GetDC(NULL);
    g_rd.dpi = (dc != NULL) ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (dc != NULL)
        ReleaseDC(NULL, dc);
    if (g_rd.dpi <= 0)
        g_rd.dpi = 96;

    g_rd.pt        = 9;
    g_rd.pad       = MulDiv(5, g_rd.dpi, 96);
    g_rd.wantlines = 2;                 /* 三行：和原来两行差不多高，字多一倍 */
    HReadBuildFont();

    if (g_rd.has_rc)
    {
        rc = g_rd.save_rc;
        w  = rc.right - rc.left;
        h  = rc.bottom - rc.top;
        x  = rc.left;
        y  = rc.top;
        if (x < -50 || y < -50
            || x > GetSystemMetrics(SM_CXSCREEN) - 80
            || y > GetSystemMetrics(SM_CYSCREEN) - 80)
        {
            g_rd.has_rc = 0;
        }
    }
    if (!g_rd.has_rc)
    {
        w = MulDiv(460, g_rd.dpi, 96);
        h = MulDiv(600, g_rd.dpi, 96);
        x = GetSystemMetrics(SM_CXSCREEN) - w - MulDiv(60, g_rd.dpi, 96);
        y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    }

    owner = GetActiveWindow();
    if (owner == NULL)
        owner = GetForegroundWindow();   /* 热键唤起时本线程没有活动窗口 */
    if (owner != NULL)
    {
        HWND root = GetAncestor(owner, GA_ROOT);

        if (root != NULL)
            owner = root;
    }

    g_rd.creo = owner;

    /* ★ 无标题栏 + 不抢焦点 + 不进任务栏：看着就是 Creo 自己的一块面板 */
    g_rd.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                L"H_ManualDlg", L"",
                                WS_POPUP,
                                x, y, w, h, owner, NULL, hi, NULL);
    if (g_rd.hwnd == NULL)
    {
        HLog("HReadShow: CreateWindow failed %lu\n",
             (unsigned long)GetLastError());
        return 0;
    }

    HReadDock();
    HReadBuildBuf(g_rd.hwnd);
    {
        RECT cr;

        GetClientRect(g_rd.hwnd, &cr);
        g_rd.x0      = MulDiv(127, g_rd.dpi, 96);
        g_rd.tsw     = MulDiv(32, g_rd.dpi, 96);
        g_rd.rightw  = MulDiv(96, g_rd.dpi, 96);
        g_rd.perpage = (cr.bottom - g_rd.pad * 2) / g_rd.lineh;
        if (g_rd.perpage < 1)
            g_rd.perpage = 1;
        if (g_rd.perpage > g_rd.wantlines)
            g_rd.perpage = g_rd.wantlines;
    }
    ShowWindow(g_rd.hwnd, SW_SHOWNOACTIVATE);   /* 不抢焦点，Creo 仍是活动窗口 */
    SetWindowPos(g_rd.hwnd, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_rd.hwnd, NULL, TRUE);   /* 先刷一次，别留白 */
    HLog("HReadShow: created hwnd=%p creo=%p\n",
         (void *)g_rd.hwnd, (void *)g_rd.creo);
    HReadKeyTimerSync();                /* 起来就开始收 W/S */

    if (g_rd.path[0] != L'\0')
    {
        /* 上次那本还在就直接读回来 */
        if (HReadLoadAndShow(g_rd.path) == 0)
            return 1;
    }
    HReadOpenDialog((g_rd.creo != NULL) ? g_rd.creo : g_rd.hwnd);
    return 1;
}

static uiCmdAccessState HLocalAccess(uiCmdAccessMode access_mode)
{
    (void)access_mode;
    return ACCESS_AVAILABLE;
}

static int HLocalAct(uiCmdCmdId command, uiCmdValue *p_value,
                    void *p_push_command_data)
{
    static DWORD last_click = 0;
    DWORD        now;
    (void)command;
    (void)p_value;
    (void)p_push_command_data;

    /* ★ 防抖：某些情况下 Creo 一次点击会把 action 连发两遍，
       那就会「刚显示又被自己收起来」，看起来像点了没反应。 */
    now = GetTickCount();
    if (last_click != 0 && (now - last_click) < 400)
    {
        HLog("HLocalAct: debounce %lu ms\n", (unsigned long)(now - last_click));
        return 0;
    }
    last_click = now;

    /* 按钮是开关：看的是「用户意图」而不是 IsWindowVisible ——
       面板有可能被 Creo 的窗口压在下面，Win32 仍算 visible，
       那样第一次点击会变成「收一个本来就看不见的面板」，得点两次。 */
    if (g_rd.keepopen)
    {
        g_rd.keepopen = 0;
        g_rd.user_off = 1;
        HReadSavePos();
        if (g_rd.hwnd != NULL && IsWindow(g_rd.hwnd))
            ShowWindow(g_rd.hwnd, SW_HIDE);
        HReadKeyTimerSync();            /* 收起来就别再轮询 W/S 了 */
        HLog("HLocalAct: hide hwnd=%p\n", (void *)g_rd.hwnd);
        return 0;
    }
    g_rd.keepopen = 1;
    g_rd.user_off = 0;
    g_rd.raise    = 1;
    HLog("HLocalAct: show\n");
    HReadShow();
    return 0;
}

/* ---------- 跟随定时器（入口走功能区按钮，不用热键） ----------
   ★ 阅读器没打开时也需要一个不占界面、能收消息的窗口来跑 SetTimer：
     HWND_MESSAGE 窗口与 Creo 主窗口同属一个 UI 线程，Creo 自己的消息
     循环会把 WM_TIMER 分发过来，所以不用另起线程，也不用自己写消息循环。 */
#define HREAD_FOLLOW_TIMER 2

/* g_rd_hotwnd 的定义已上移到 W/S 按键轮询那一节之前 */

/* 每 400ms 跟一次：
   - Creo 动窗口 / 改大小 → 面板贴回底部
   - Creo 不在前台、或最小化 → 立刻收起来（别人接手电脑看不到）
   - 回到 Creo → 自己再露出来；但用户按热键主动收掉的不自动弹 */
static void HReadFollow(void)
{
    if (g_rd.hwnd == NULL || !IsWindow(g_rd.hwnd))
    {
        HReadKeyTimerSync();            /* 面板不存在 → 顺手关掉按键轮询 */
        return;
    }

    /* ★ 用户要它开着，但它被藏了或者被 Creo 的窗口压到下面去 → 顶回来。
       之前「点完目录回来要按两次操作手册」，就是面板被压到 Creo 主窗口底下，
       Win32 仍然报 visible，按钮那一下只是把它「收」进隐形状态。 */
    if (!IsWindowVisible(g_rd.hwnd))
    {
        if (!g_rd.keepopen)
        {
            HReadKeyTimerSync();        /* 收起来了 → 停掉 W/S 轮询 */
            return;
        }
        HLog("HReadFollow: re-show (was hidden)\n");
        ShowWindow(g_rd.hwnd, SW_SHOWNOACTIVATE);
        InvalidateRect(g_rd.hwnd, NULL, FALSE);
    }

    HReadDock();

    if (g_rd.keepopen && g_rd.raise && g_rd.toc == NULL)
    {
        g_rd.raise = 0;
        SetWindowPos(g_rd.hwnd, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        HLog("HReadFollow: raise\n");
    }

    HReadKeyTimerSync();                /* 可见就开始轮询 W/S，不可见就停 */
    HReadTocAutoClose();
}

static LRESULT CALLBACK HReadHotProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    if (msg == WM_TIMER && wp == HREAD_FOLLOW_TIMER)
    {
        HReadFollow();
        return 0;
    }
    if (msg == WM_TIMER && wp == HREAD_KEY_TIMER)
    {
        HReadPollKeys();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void HReadHotInit(void)
{
    static int done = 0;
    HINSTANCE  hi;
    WNDCLASSEXW wc;

    if (done)
        return;
    done = 1;

    hi = GetModuleHandleW(NULL);
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = HReadHotProc;
    wc.hInstance     = hi;
    wc.lpszClassName = L"H_ManualHot";
    if (RegisterClassExW(&wc) == 0
        && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        HLog("HReadHotInit: RegisterClass failed %lu\n",
             (unsigned long)GetLastError());
        return;
    }

    g_rd_hotwnd = CreateWindowExW(0, L"H_ManualHot", L"", 0,
                                  0, 0, 0, 0,
                                  HWND_MESSAGE, NULL, hi, NULL);
    if (g_rd_hotwnd == NULL)
    {
        HLog("HReadHotInit: CreateWindow failed %lu\n",
             (unsigned long)GetLastError());
        return;
    }

    SetTimer(g_rd_hotwnd, HREAD_FOLLOW_TIMER, 400, NULL);
}
