// Поиск по документу через выделение области экрана.
// Один файл, без установки и без прав администратора.
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <allheaders.h>
#include <tesseract/baseapi.h>
using std::wstring; using std::string; using std::vector;

static const wchar_t* TITLE = L"Поиск по документу";
static const double MIN_SCORE = 0.40;
static const size_t MAX_RESULTS = 5;
enum { WM_CLICK = WM_APP + 1, WM_TEXT, WM_TRAY };

// ───────── ресурсы и строки ─────────
static std::pair<const char*, size_t> resource(int id) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    return {(const char*)LockResource(LoadResource(nullptr, r)), SizeofResource(nullptr, r)};
}
static wstring wide(const char* s, int n) {
    int k = MultiByteToWideChar(CP_UTF8, 0, s, n, nullptr, 0);
    wstring w(k, 0);
    MultiByteToWideChar(CP_UTF8, 0, s, n, &w[0], k);
    return w;
}
static vector<wstring> split(const wstring& s, wchar_t c) {
    vector<wstring> r(1);
    for (wchar_t x : s) if (x == c) r.emplace_back(); else r.back() += x;
    return r;
}
static wstring squeeze(const wstring& s) {
    wstring r;
    for (wchar_t c : s)
        if (c <= 32) { if (!r.empty() && r.back() != ' ') r += L' '; } else r += c;
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r;
}

// ───────── поиск ─────────
struct Block { wstring question; vector<wstring> variants; };   // variants[0] — верный
static vector<Block> blocks;
typedef std::set<wstring> Grams;
static vector<Grams> heads, full;
static std::map<wstring, double> idf;
static double unknownW;

static wstring normalize(wstring s) {
    CharLowerBuffW(&s[0], (DWORD)s.size());
    static const wstring a = L"abcehkmoptxyё0", b = L"авсенкмортхуео";
    wstring r;
    for (wchar_t c : s) {
        size_t i = a.find(c);
        if (i != wstring::npos) c = b[i];
        if (IsCharAlphaNumericW(c)) r += c;
        else if (!r.empty() && r.back() != ' ') r += L' ';
    }
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r;
}
static Grams grams(const wstring& t) {
    wstring s = L"  " + normalize(t) + L" ";
    Grams g;
    for (size_t i = 0; i + 3 <= s.size(); i++) g.insert(s.substr(i, 3));
    return g;
}
static double weight(const Grams& g, const Grams* only = nullptr) {
    double w = 0;
    for (auto& x : g) if (!only || only->count(x)) {
        auto it = idf.find(x);
        w += it == idf.end() ? unknownW : it->second;
    }
    return w;
}
static void loadDocument() {
    auto r = resource(10);
    for (auto& line : split(wide(r.first, (int)r.second), L'\n')) {
        auto f = split(line, L'\t');
        if (f.size() < 2) continue;
        blocks.push_back({f[0], vector<wstring>(f.begin() + 1, f.end())});
        wstring all = f[0];
        for (size_t i = 1; i < f.size(); i++) all += L" " + f[i];
        heads.push_back(grams(f[0]));
        full.push_back(grams(all));
    }
    std::map<wstring, int> df;
    for (auto& g : full) for (auto& x : g) df[x]++;
    double n = (double)blocks.size();
    for (auto& x : df) idf[x.first] = log(1 + n / x.second);
    unknownW = log(1 + n);
}
struct Hit { double score, rank; size_t block; };
static vector<Hit> search(const wstring& query) {
    vector<Hit> r;
    if (normalize(query).size() < 2) return r;
    Grams q = grams(query);
    double total = weight(q);
    for (size_t i = 0; i < full.size(); i++) {
        double inBlock = weight(q, &full[i]) / total;
        double inQuery = weight(q, &heads[i]) / weight(heads[i]);
        double s = std::max(inBlock, heads[i].size() > 12 ? 0.95 * inQuery : 0);
        if (s >= MIN_SCORE) r.push_back({s, s + 0.25 * (inBlock + inQuery), i});
    }
    std::stable_sort(r.begin(), r.end(), [](const Hit& a, const Hit& b) { return a.rank > b.rank; });
    if (r.size() > MAX_RESULTS) r.resize(MAX_RESULTS);
    return r;
}

// ───────── распознавание (Tesseract внутри exe) ─────────
struct Gray { int w = 0, h = 0; vector<unsigned char> px; };

static bool readModel(const char* name, vector<char>* out) {
    int id = strstr(name, "rus.traineddata") ? 11 : strstr(name, "eng.traineddata") ? 12 : 0;
    if (!id) return false;
    auto r = resource(id);
    out->assign(r.first, r.first + r.second);
    return true;
}
struct Ocr {
    tesseract::TessBaseAPI api;
    bool ok;
    Ocr() {
        ok = api.Init("./", 0, "rus+eng", tesseract::OEM_LSTM_ONLY, nullptr, 0,
                      nullptr, nullptr, false, readModel) == 0;
        api.SetVariable("debug_file", "NUL");
        api.SetPageSegMode(tesseract::PSM_SINGLE_BLOCK);
    }
    wstring read(Gray g) {
        if (!ok) return L"";
        double mean = 0; int lo = 255, hi = 0;
        for (int v : g.px) { mean += v; lo = std::min(lo, v); hi = std::max(hi, v); }
        bool dark = mean / g.px.size() < 110;                 // тёмная тема
        for (auto& v : g.px) {
            int x = hi > lo ? (v - lo) * 255 / (hi - lo) : v;
            v = (unsigned char)(dark ? 255 - x : x);
        }
        PIX* p = pixCreate(g.w, g.h, 8);
        for (int y = 0; y < g.h; y++) for (int x = 0; x < g.w; x++)
            pixSetPixel(p, x, y, g.px[(size_t)y * g.w + x]);
        float k = std::min(2.5f, 6000.f / std::max(g.w, g.h));
        PIX* big = pixScale(p, k, k);                          // экранный текст мелкий
        PIX* fin = pixAddBorder(big, 20, g.px[0]);
        api.SetImage(fin);
        api.SetSourceResolution(240);
        char* t = api.GetUTF8Text();
        wstring r = t ? wide(t, (int)strlen(t)) : L"";
        delete[] t;
        pixDestroy(&p); pixDestroy(&big); pixDestroy(&fin);
        return r;
    }
};

#ifndef TESTMODE
// ───────── состояние ─────────
static HINSTANCE inst;
static HWND popup, edit, selector;
static HFONT fNormal, fBold, fAnswer, fSmall;
static HBRUSH bEdit;
static WNDPROC editProc;
static int dpi = 96;
static vector<Hit> hits;
static size_t pos;
static wstring query, status;
static std::mutex mtx;
static std::condition_variable wake;
static Gray jobImage; static int jobNo; static bool hasJob;

static const COLORREF BG = RGB(31, 35, 40), PANEL = RGB(43, 49, 56), FG = RGB(240, 243, 246),
    DIM = RGB(154, 164, 175), ACCENT = RGB(47, 129, 247), GREEN = RGB(28, 74, 46),
    GREENFG = RGB(160, 240, 185);
static int S(int v) { return MulDiv(v, dpi, 96); }

struct Btn { int id; const wchar_t* text; RECT r; bool visible, enabled; };
enum { B_SELECT, B_CLOSE, B_EXIT, B_PREV, B_NEXT };
static Btn btns[] = {{B_SELECT, L"Выделить область"}, {B_CLOSE, L"×"}, {B_EXIT, L"Выход"},
                     {B_PREV, L"‹"}, {B_NEXT, L"›"}};
static int hot = -1;

static void worker() {
    Ocr ocr;
    for (;;) {
        Gray g; int no;
        {
            std::unique_lock<std::mutex> l(mtx);
            wake.wait(l, [] { return hasJob; });
            g = std::move(jobImage); no = jobNo; hasJob = false;
        }
        auto* text = new wstring(ocr.ok ? ocr.read(std::move(g)) : L"");
        if (!PostMessageW(popup, WM_TEXT, no, (LPARAM)text)) delete text;
    }
}

// ───────── окошко ─────────
static void makeFonts() {
    for (HFONT f : {fNormal, fBold, fAnswer, fSmall}) if (f) DeleteObject(f);
    auto mk = [](int pt, int w) {
        return CreateFontW(-MulDiv(pt, dpi, 72), 0, 0, 0, w, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                           CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    fNormal = mk(10, FW_NORMAL); fBold = mk(10, FW_SEMIBOLD);
    fAnswer = mk(12, FW_BOLD); fSmall = mk(9, FW_NORMAL);
    SendMessageW(edit, WM_SETFONT, (WPARAM)fNormal, TRUE);
}
static int textHeight(HDC dc, HFONT f, const wstring& s, int w) {
    RECT r = {0, 0, w, 0};
    SelectObject(dc, f);
    DrawTextW(dc, s.c_str(), -1, &r, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX | DT_EDITCONTROL);
    return r.bottom;
}
static void drawText(HDC dc, HFONT f, COLORREF c, const wstring& s, RECT r, UINT fmt) {
    SelectObject(dc, f); SetTextColor(dc, c); SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s.c_str(), -1, &r, fmt | DT_NOPREFIX);
}
static void box(HDC dc, const RECT& r, COLORREF c) {
    SetDCBrushColor(dc, c); FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
// Раскладка и рисование в одном месте; dc==0 — только посчитать высоту.
static int layout(HDC paint) {
    HDC dc = paint ? paint : GetDC(popup);
    const int W = S(440), P = S(10), H = S(30), IW = W - 2 * P;
    auto set = [&](int i, int x, int y, int w, bool v = true, bool e = true) {
        btns[i].r = {x, y, x + w, y + H}; btns[i].visible = v; btns[i].enabled = e;
    };
    set(B_SELECT, P, P, S(170));
    set(B_CLOSE, W - P - S(32), P, S(32));
    set(B_EXIT, W - P - S(32) - S(6) - S(66), P, S(66));
    int y = P + H + S(8);
    RECT er = {P, y, W - P, y + H};
    if (paint) box(dc, er, PANEL);
    else MoveWindow(edit, P + S(6), y + S(6), IW - S(12), H - S(10), TRUE);
    y += H + S(10);
    bool found = !hits.empty();
    if (found) {
        const Block& b = blocks[hits[pos].block];
        int h = textHeight(dc, fBold, b.question, IW);
        if (paint) drawText(dc, fBold, FG, b.question, {P, y, W - P, y + h}, DT_WORDBREAK | DT_EDITCONTROL);
        y += h + S(10);
        h = textHeight(dc, fAnswer, b.variants[0], IW - S(20));
        RECT g = {P, y, W - P, y + h + S(18) + S(16)};
        if (paint) {
            box(dc, g, GREEN);
            drawText(dc, fSmall, GREENFG, L"Ответ", {P + S(10), y + S(5), W, y + S(24)}, DT_SINGLELINE);
            drawText(dc, fAnswer, FG, b.variants[0],
                     {P + S(10), y + S(24), W - P - S(10), g.bottom}, DT_WORDBREAK | DT_EDITCONTROL);
        }
        y = g.bottom + S(10);
        set(B_PREV, P, y, S(34), true, pos > 0);
        set(B_NEXT, P + S(40), y, S(34), true, pos + 1 < hits.size());
        wchar_t info[120];
        wsprintfW(info, L"вопрос № %d  ·  %d из %d  ·  совпадение %d%%", (int)hits[pos].block + 1,
                  (int)pos + 1, (int)hits.size(), (int)(hits[pos].score * 100 + .5));
        if (paint) drawText(dc, fSmall, DIM, info, {P + S(84), y, W - P, y + H},
                            DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        y += H;
    } else {
        btns[B_PREV].visible = btns[B_NEXT].visible = false;
        int h = textHeight(dc, fSmall, status, IW);
        if (paint) drawText(dc, fSmall, DIM, status, {P, y, W - P, y + h}, DT_WORDBREAK);
        y += h;
    }
    if (paint) {
        for (auto& b : btns) if (b.visible) {
            box(dc, b.r, b.id == B_SELECT || (b.id == hot && b.enabled) ? ACCENT : PANEL);
            drawText(dc, b.id == B_SELECT ? fBold : fNormal, b.enabled ? FG : RGB(91, 100, 110),
                     b.text, b.r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    } else ReleaseDC(popup, dc);
    return y + P;
}
static void place(int x, int y) {
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoW(MonitorFromPoint({x, y}, MONITOR_DEFAULTTONEAREST), &mi);
    int w = S(440), h = layout(nullptr);
    RECT a = mi.rcWork;
    x = std::max((int)a.left, std::min(x, (int)a.right - w));
    y = std::max((int)a.top, std::min(y, (int)a.bottom - h));
    SetWindowPos(popup, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
    InvalidateRect(popup, nullptr, FALSE);
}
static void refresh() { RECT r; GetWindowRect(popup, &r); place(r.left, r.top); }

static void showPopup() {
    if (selector) return;
    POINT p; GetCursorPos(&p);
    // масштаб монитора под курсором
    typedef HRESULT(WINAPI * Fn)(HMONITOR, int, UINT*, UINT*);
    static Fn fn = (Fn)(void*)GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor");
    UINT dx = 96, dy = 96;
    if (!fn || fn(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), 0, &dx, &dy) != S_OK) {
        HDC dc = GetDC(nullptr); dx = GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(nullptr, dc);
    }
    if ((int)dx != dpi || !fNormal) { dpi = dx; makeFonts(); }
    place(p.x + S(12), p.y + S(12));
    ShowWindow(popup, SW_SHOWNOACTIVATE);
}
static void runSearch(const wstring& text) {
    query = squeeze(text);
    SetWindowTextW(edit, query.c_str());
    hits = search(query); pos = 0;
    if (query.empty()) status = L"Текст не распознан. Выделите область чуть больше.";
    else if (hits.empty()) status = L"В документе похожего вопроса нет. Можно поправить текст в строке выше и нажать Enter.";
    refresh();
}

// ───────── выделение области ─────────
static HDC shotDC, darkDC, backDC;
static HBITMAP shotBmp, darkBmp, backBmp;
static unsigned char* shotBits;
static int VX, VY, VW, VH;
static bool dragging; static POINT from, to;

static HBITMAP dib(HDC dc, int w, int h, unsigned char** bits) {
    BITMAPINFO bi = {};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    return CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)bits, nullptr, 0);
}
static RECT selection() {
    RECT r = {std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
    RECT a = {0, 0, VW, VH}, o;
    IntersectRect(&o, &r, &a);
    return o;
}
static void endSelect(bool take) {
    HWND s = selector; selector = nullptr;
    ReleaseCapture(); dragging = false;
    RECT r = selection();
    int w = r.right - r.left, h = r.bottom - r.top;
    if (take) {
        Gray g; g.w = w; g.h = h; g.px.resize((size_t)w * h);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            unsigned char* p = shotBits + ((size_t)(y + r.top) * VW + x + r.left) * 4;
            g.px[(size_t)y * w + x] = (unsigned char)((p[2] * 299 + p[1] * 587 + p[0] * 114) / 1000);
        }
        std::lock_guard<std::mutex> l(mtx);
        jobImage = std::move(g); jobNo++; hasJob = true;
        wake.notify_one();
        hits.clear(); status = L"Распознаю текст…"; SetWindowTextW(edit, L"");
    }
    DestroyWindow(s);
    DeleteDC(shotDC); DeleteDC(darkDC); DeleteDC(backDC);
    DeleteObject(shotBmp); DeleteObject(darkBmp); DeleteObject(backBmp);
    refresh();
    ShowWindow(popup, SW_SHOWNOACTIVATE);
}
static LRESULT CALLBACK selectorProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps);
        BitBlt(backDC, 0, 0, VW, VH, darkDC, 0, 0, SRCCOPY);
        if (dragging) {
            RECT r = selection();
            BitBlt(backDC, r.left, r.top, r.right - r.left, r.bottom - r.top, shotDC, r.left, r.top, SRCCOPY);
            HPEN pen = CreatePen(PS_SOLID, 2, ACCENT);
            HGDIOBJ op = SelectObject(backDC, pen), ob = SelectObject(backDC, GetStockObject(NULL_BRUSH));
            Rectangle(backDC, r.left - 1, r.top - 1, r.right + 2, r.bottom + 2);
            SelectObject(backDC, op); SelectObject(backDC, ob); DeleteObject(pen);
        }
        BitBlt(dc, 0, 0, VW, VH, backDC, 0, 0, SRCCOPY);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN:
        from = to = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; dragging = true; SetCapture(w);
        return 0;
    case WM_MOUSEMOVE:
        if (dragging) { to = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; InvalidateRect(w, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONUP:
        if (dragging) {
            to = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT r = selection();
            if (r.right - r.left >= 10 && r.bottom - r.top >= 8) endSelect(true);
            else { dragging = false; ReleaseCapture(); InvalidateRect(w, nullptr, FALSE); }
        }
        return 0;
    case WM_RBUTTONUP: endSelect(false); return 0;
    case WM_KEYDOWN: if (wp == VK_ESCAPE) endSelect(false); return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
static void startSelect() {
    if (selector) return;
    ShowWindow(popup, SW_HIDE);
    Sleep(180);                                   // окошко должно исчезнуть с экрана
    VX = GetSystemMetrics(SM_XVIRTUALSCREEN); VY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    VW = GetSystemMetrics(SM_CXVIRTUALSCREEN); VH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    HDC scr = GetDC(nullptr);
    unsigned char *db, *bb;
    shotDC = CreateCompatibleDC(scr); darkDC = CreateCompatibleDC(scr); backDC = CreateCompatibleDC(scr);
    shotBmp = dib(scr, VW, VH, &shotBits); darkBmp = dib(scr, VW, VH, &db); backBmp = dib(scr, VW, VH, &bb);
    SelectObject(shotDC, shotBmp); SelectObject(darkDC, darkBmp); SelectObject(backDC, backBmp);
    BitBlt(shotDC, 0, 0, VW, VH, scr, VX, VY, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, scr);
    GdiFlush();
    for (size_t i = 0, n = (size_t)VW * VH * 4; i < n; i++) db[i] = (unsigned char)(shotBits[i] * 55 / 100);
    dragging = false;
    selector = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"ScreenSearchSelector", TITLE, WS_POPUP,
                               VX, VY, VW, VH, nullptr, nullptr, inst, nullptr);
    ShowWindow(selector, SW_SHOW);
    SetForegroundWindow(selector); SetFocus(selector);
}

// ───────── события ─────────
static LRESULT CALLBACK editHook(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_KEYDOWN && wp == VK_RETURN) {
        wchar_t t[4096]; GetWindowTextW(w, t, 4096);
        jobNo++;
        runSearch(t); return 0;
    }
    if (m == WM_KEYDOWN && wp == VK_ESCAPE) { ShowWindow(popup, SW_HIDE); return 0; }
    if (m == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
    if (m == WM_CHAR && wp == 1) { SendMessageW(w, EM_SETSEL, 0, -1); return 0; }   // Ctrl+A
    return CallWindowProcW(editProc, w, m, wp, lp);
}
static int hitTest(POINT p) {
    for (auto& b : btns) if (b.visible && PtInRect(&b.r, p)) return b.id;
    return -1;
}
static void press(int id) {
    if (id < 0 || !btns[id].enabled) return;
    if (id == B_SELECT) startSelect();
    if (id == B_CLOSE) ShowWindow(popup, SW_HIDE);
    if (id == B_EXIT) DestroyWindow(popup);
    if (id == B_PREV) { pos--; refresh(); }
    if (id == B_NEXT) { pos++; refresh(); }
}
static NOTIFYICONDATAW tray;
static bool rightDown;
static LRESULT CALLBACK popupProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CLICK: showPopup(); return 0;
    case WM_TEXT: {
        wstring* t = (wstring*)lp;
        if ((int)wp == jobNo) runSearch(*t);
        delete t;
        return 0;
    }
    case WM_TRAY:
        if (lp == WM_LBUTTONUP) showPopup();
        if (lp == WM_RBUTTONUP) {
            HMENU h = CreatePopupMenu();
            AppendMenuW(h, MF_STRING, 1, L"Открыть"); AppendMenuW(h, MF_STRING, 2, L"Выход");
            POINT p; GetCursorPos(&p); SetForegroundWindow(w);
            int c = TrackPopupMenu(h, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, w, nullptr);
            DestroyMenu(h);
            if (c == 1) showPopup();
            if (c == 2) DestroyWindow(w);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps);
        RECT r; GetClientRect(w, &r);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, r.right, r.bottom);
        HGDIOBJ ob = SelectObject(mem, bmp), of = SelectObject(mem, fNormal);
        box(mem, r, BG);
        layout(mem);
        SetDCBrushColor(mem, ACCENT); FrameRect(mem, &r, (HBRUSH)GetStockObject(DC_BRUSH));
        BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, of); SelectObject(mem, ob); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, FG); SetBkColor((HDC)wp, PANEL);
        return (LRESULT)bEdit;
    case WM_LBUTTONDOWN: {
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (hitTest(p) < 0) {                         // за пустое место окошко таскают
            ReleaseCapture(); SendMessageW(w, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        }
        return 0;
    }
    // правая кнопка по пустому месту окошка закрывает программу
    case WM_RBUTTONDOWN: rightDown = hitTest({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) < 0; return 0;
    case WM_RBUTTONUP:
        if (rightDown && hitTest({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) < 0) DestroyWindow(w);
        rightDown = false;
        return 0;
    case WM_LBUTTONUP: press(hitTest({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})); return 0;
    case WM_MOUSEMOVE: {
        int h = hitTest({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (h != hot) { hot = h; InvalidateRect(w, nullptr, FALSE); }
        TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, w, 0}; TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE: hot = -1; InvalidateRect(w, nullptr, FALSE); return 0;
    case WM_CLOSE: ShowWindow(w, SW_HIDE); return 0;
    case WM_DESTROY: Shell_NotifyIconW(NIM_DELETE, &tray); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
// Средняя кнопка открывает окошко; Ctrl + средняя работает как обычно.
static LRESULT CALLBACK mouseHook(int code, WPARAM wp, LPARAM lp) {
    static bool blocked;
    if (code == HC_ACTION) {
        if (wp == WM_MBUTTONDOWN && !(GetAsyncKeyState(VK_CONTROL) & 0x8000)) {
            blocked = true; PostMessageW(popup, WM_CLICK, 0, 0); return 1;
        }
        if (wp == WM_MBUTTONUP && blocked) { blocked = false; return 1; }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int) {
    inst = hi;
    CreateMutexW(nullptr, FALSE, L"Local\\ScreenSearchDocx");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"Программа уже запущена. Нажмите среднюю кнопку мыши.", TITLE, MB_ICONINFORMATION);
        return 0;
    }
    loadDocument();
    status = L"Вопросов в базе: " + std::to_wstring(blocks.size()) + L". Окошко открывается средней кнопкой мыши.";
    bEdit = CreateSolidBrush(PANEL);
    HICON icon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    WNDCLASSW c = {};
    c.hInstance = hi; c.hIcon = icon;
    c.lpfnWndProc = popupProc; c.lpszClassName = L"ScreenSearchPopup"; c.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&c);
    c.lpfnWndProc = selectorProc; c.lpszClassName = L"ScreenSearchSelector"; c.hCursor = LoadCursor(nullptr, IDC_CROSS);
    RegisterClassW(&c);
    popup = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"ScreenSearchPopup", TITLE,
                            WS_POPUP | WS_CLIPCHILDREN, 0, 0, 10, 10, nullptr, nullptr, hi, nullptr);
    edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, popup, nullptr, hi, nullptr);
    editProc = (WNDPROC)SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)editHook);
    tray.cbSize = sizeof tray; tray.hWnd = popup; tray.uID = 1; tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    tray.uCallbackMessage = WM_TRAY; tray.hIcon = icon; lstrcpyW(tray.szTip, TITLE);
    Shell_NotifyIconW(NIM_ADD, &tray);
    std::thread(worker).detach();
    HHOOK hook = SetWindowsHookExW(WH_MOUSE_LL, mouseHook, hi, 0);
    if (!hook) MessageBoxW(nullptr, L"Не удалось подключиться к средней кнопке мыши. Окошко можно открыть значком у часов.", TITLE, MB_ICONWARNING);
    showPopup();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    if (hook) UnhookWindowsHookEx(hook);
    ExitProcess(0);
}
#else
#include <cstdio>
// Проверка: файлы PGM из аргументов -> номер вопроса и совпадение.
int main() {
    loadDocument();
    Ocr o; printf("ocr %d blocks %d\n", (int)o.ok, (int)blocks.size());
    char name[300];
    while (fgets(name, 300, stdin)) {
        name[strcspn(name, "\r\n")] = 0;
        FILE* f = fopen(name, "rb"); if (!f) { printf("nofile\n"); continue; }
        Gray g; fscanf(f, "P5 %d %d 255", &g.w, &g.h); fgetc(f);
        g.px.resize(g.w * g.h); fread(g.px.data(), 1, g.px.size(), f); fclose(f);
        auto h = search(squeeze(o.read(g)));
        printf("%s %d %.2f\n", name, h.empty() ? -1 : (int)h[0].block, h.empty() ? 0. : h[0].score);
        fflush(stdout);
    }
}
#endif
