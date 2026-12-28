// km_field_test: one-shot test for people who own a device we do not have (Ferrum, KMBox B / B+, Arduino, Pico, ESP32).
// Talks km.* text over a COM port, watches what really arrives in Windows (Raw Input) and writes one report file.
// About 5 minutes, never more than 10. No settings are saved in the device, nothing is sent anywhere. README.md has the details.
//
//   km_field_test.exe                 normal run: asks for the port, opens a window, writes km_report_*.txt
//   km_field_test.exe --portonly      questions and answers only: no window, the cursor is not touched
//   km_field_test.exe --port COM7 --lang en|ru --yes
//   km_field_test.exe --selftest [ferrum|legacy|makcu|board|kmbox|silent|away]     emulators, no hardware
//   km_field_test.exe --demo          the real window and Raw Input, an emulated Ferrum instead of the device
//
// Built with -DFERRUM_FULL this file is ferrum_test.exe: Ferrum only, about 8 minutes, the same stages plus those of
// ../ferrum_way/ferrum_test/ferrum_stages.h (partial pass of the hand, hand model, mouse_proxy, long load).
#include "../ferrum_way/perfect-transport-ferrum/ferrum_emulator.h"
#include "../km_way/perfect-transport-km/board_emulator.h"

#include <cstdarg>
#include <ctime>

using namespace km_ref;

namespace {

const char* const kToolVersion = "1";
#ifdef FERRUM_FULL
const bool kFull = true;
bool g_extra = false;  // --extra: mouse_proxy, the state after a closed port, the cable
const double kLimitMs = 18 * 60 * 1000.0;  // after this no new stage starts
#else
const bool kFull = false;
const double kLimitMs = 9 * 60 * 1000.0;
#endif

std::atomic<bool> g_stop{false};
std::atomic<bool> g_done{false};
bool g_ru = false, g_headless = false;
double g_scale = 1.0;  // selftest: shorter runs
int64_t g_t0 = 0;

const char* T(const char* en, const char* ru) { return g_ru ? ru : en; }
double nowMs() { return qpcToMs(qpcNow() - g_t0); }
bool over() { return g_stop.load() || nowMs() > kLimitMs; }

std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}
std::string narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}
std::string vfmt(const char* f, va_list a) {
    char b[4096];
    vsnprintf(b, sizeof b, f, a);
    return b;
}
std::string fmt(const char* f, ...) {
    va_list a;
    va_start(a, f);
    std::string s = vfmt(f, a);
    va_end(a);
    return s;
}

// ---- report -----------------------------------------------------------------------------------------------------------
FILE* g_rep = nullptr;
std::string g_repPath;
std::map<std::string, std::string> g_kv;  // the same facts for the selftest and the summary

void line(const std::string& s) {
    if (!g_rep) return;
    std::fwrite(s.data(), 1, s.size(), g_rep);
    std::fputc('\n', g_rep);
    std::fflush(g_rep);  // an interrupted run still leaves a useful file
}
void kv(const std::string& key, const char* f, ...) {
    va_list a;
    va_start(a, f);
    const std::string v = vfmt(f, a);
    va_end(a);
    g_kv[key] = v;
    line(key + " = " + v);
}
std::string get(const std::string& k) {
    const auto i = g_kv.find(k);
    return i == g_kv.end() ? "" : i->second;
}
void stage(const char* name) { line(fmt("\n[%s] t=%.1fs", name, nowMs() / 1000)); }
std::string esc(const std::string& s, size_t cap = 4000) {
    std::string o;
    for (size_t i = 0; i < s.size() && i < cap; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '\r') o += "\\r";
        else if (c == '\n') o += "\\n";
        else if (c == '\\') o += "\\\\";
        else if (c < 0x20 || c >= 0x7F) o += fmt("\\x%02X", c);
        else o += static_cast<char>(c);
    }
    if (s.size() > cap) o += fmt("...(%zu bytes)", s.size());
    return o;
}
void info(const char* f, ...) {
    va_list a;
    va_start(a, f);
    std::printf("%s\n", vfmt(f, a).c_str());
    va_end(a);
    std::fflush(stdout);
}

// ---- what Windows received --------------------------------------------------------------------------------------------
struct Ev {
    int64_t t;
    int dev, dx, dy, wheel;
    uint16_t btn;  // RI_MOUSE_* flags: button b goes down = 1 << 2b, up = 2 << 2b
};
std::mutex g_evM;
std::vector<Ev> g_ev;
std::vector<std::string> g_devNames;  // VID/PID and interface only: stays the same after a replug, holds no serial number

void pushEv(const Ev& e) {
    std::lock_guard<std::mutex> g(g_evM);
    if (g_ev.size() < 4000000) g_ev.push_back(e);
}
size_t evMark() {
    std::lock_guard<std::mutex> g(g_evM);
    return g_ev.size();
}
std::vector<Ev> evSince(size_t mark) {
    std::lock_guard<std::mutex> g(g_evM);
    return std::vector<Ev>(g_ev.begin() + static_cast<std::ptrdiff_t>(std::min(mark, g_ev.size())), g_ev.end());
}
int devIndex(const std::string& name) {
    std::lock_guard<std::mutex> g(g_evM);
    for (size_t i = 0; i < g_devNames.size(); ++i)
        if (g_devNames[i] == name) return static_cast<int>(i);
    g_devNames.push_back(name);
    return static_cast<int>(g_devNames.size() - 1);
}
std::string devName(int i) {
    std::lock_guard<std::mutex> g(g_evM);
    return i >= 0 && i < static_cast<int>(g_devNames.size()) ? g_devNames[static_cast<size_t>(i)] : "none";
}
int devOfHandle(HANDLE h) {  // UI thread only
    static std::map<HANDLE, int> known;
    const auto k = known.find(h);
    if (k != known.end()) return k->second;
    std::string n = "software (no device)";
    if (h) {
        char b[512] = {};
        UINT size = sizeof b - 1;
        n = "unknown";
        if (GetRawInputDeviceInfoA(h, RIDI_DEVICENAME, b, &size) != static_cast<UINT>(-1)) {
            const std::string s = b;  // \\?\HID#VID_046D&PID_C547&MI_00#8&....#{guid}
            const size_t p = s.find('#'), q = p == std::string::npos ? p : s.find('#', p + 1);
            if (q != std::string::npos) n = s.substr(p + 1, q - p - 1);
            if (n.find("VID") == std::string::npos) n = "non-USB mouse";  // Bluetooth ids can hold an address
        }
    }
    return known[h] = devIndex(n);
}

// ---- window -----------------------------------------------------------------------------------------------------------
enum Hand { kHandsOff = 0, kHandMove = 1, kHandClick = 2 };
std::atomic<int> g_hand{kHandsOff};
std::atomic<bool> g_clicked{false}, g_uiReady{false};
HWND g_hwnd = nullptr;
RECT g_clip{};
std::mutex g_txtM;
std::wstring g_big, g_small;
COLORREF g_color = RGB(200, 0, 0);

bool foreground() { return g_headless || GetForegroundWindow() == g_hwnd; }

void draw(HDC dc) {
    RECT r;
    GetClientRect(g_hwnd, &r);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, r.right, r.bottom);
    HGDIOBJ ob = SelectObject(mem, bmp);
    FillRect(mem, &r, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    static HFONT big = CreateFontW(42, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Segoe UI");
    static HFONT small = CreateFontW(24, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Segoe UI");
    std::wstring b, s;
    COLORREF c;
    {
        std::lock_guard<std::mutex> g(g_txtM);
        b = g_big;
        s = g_small;
        c = g_color;
    }
    SetBkMode(mem, TRANSPARENT);
    SelectObject(mem, big);
    SetTextColor(mem, c);
    RECT br{20, 70, r.right - 20, r.bottom / 2 + 50};
    DrawTextW(mem, b.c_str(), -1, &br, DT_CENTER | DT_WORDBREAK);
    SelectObject(mem, small);
    SetTextColor(mem, RGB(40, 40, 40));
    RECT sr{20, r.bottom / 2 + 60, r.right - 20, r.bottom - 10};
    DrawTextW(mem, s.c_str(), -1, &sr, DT_CENTER | DT_WORDBREAK);
    const std::wstring top = wide(fmt(kFull ? T("%d:%02d passed of about 8:00. Esc - stop", "Прошло %d:%02d, всего около 8:00. Esc - прервать")
                                            : T("%d:%02d passed. Esc - stop", "Прошло %d:%02d. Esc - прервать"),
        static_cast<int>(nowMs() / 60000), static_cast<int>(nowMs() / 1000) % 60));
    TextOutW(mem, 12, 10, top.c_str(), static_cast<int>(top.size()));
    BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, ob);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_INPUT: {
            RAWINPUT raw{};
            UINT size = sizeof raw;
            const int64_t now = qpcNow();
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
                raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                const auto& d = raw.data.mouse;
                const uint16_t f = d.usButtonFlags;
                pushEv({now, devOfHandle(raw.header.hDevice), static_cast<int>(d.lLastX), static_cast<int>(d.lLastY),
                    (f & RI_MOUSE_WHEEL) ? static_cast<int>(static_cast<short>(d.usButtonData)) : 0, static_cast<uint16_t>(f & 0x3FF)});
            }
            return DefWindowProcW(h, m, wp, lp);
        }
        case WM_TIMER:
            if (g_clicked.load() && foreground()) ClipCursor(&g_clip);  // Windows drops the limit when the active window changes
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            draw(BeginPaint(h, &ps));
            EndPaint(h, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN: g_clicked = true; return 0;
        case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_CONTEXTMENU:
        case WM_MOUSEWHEEL: return 0;
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_APPCOMMAND: return TRUE;  // otherwise the shell gets "browser back"
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) g_stop = true;
            return 0;
        case WM_CLOSE: g_stop = true; return 0;
        default: return DefWindowProcW(h, m, wp, lp);
    }
}

void uiThread() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"KmFieldTest";
    wc.hCursor = LoadCursor(nullptr, IDC_CROSS);
    RegisterClassW(&wc);
    const int w = 940, h = 480;
    g_hwnd = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"km field test", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h, nullptr, nullptr, wc.hInstance, nullptr);
    RECT c;
    GetClientRect(g_hwnd, &c);
    POINT a{20, 40}, b{c.right - 20, c.bottom - 20};
    ClientToScreen(g_hwnd, &a);
    ClientToScreen(g_hwnd, &b);
    g_clip = RECT{a.x, a.y, b.x, b.y};
    ShowWindow(g_hwnd, SW_SHOWNORMAL);  // the first call obeys the shortcut (minimized, hidden), the second one obeys us
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_hwnd);
    SetTimer(g_hwnd, 1, 100, nullptr);
    RAWINPUTDEVICE rid{0x01, 0x02, RIDEV_INPUTSINK, g_hwnd};
    RegisterRawInputDevices(&rid, 1, sizeof rid);
    g_uiReady = true;
    MSG msg;
    while (!g_done.load()) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
    }
    ClipCursor(nullptr);
    DestroyWindow(g_hwnd);
}

void say(Hand hand, const char* big, const char* small) {
    {
        std::lock_guard<std::mutex> g(g_txtM);
        g_big = wide(big);
        g_small = wide(small);
        g_color = hand == kHandsOff ? RGB(200, 0, 0) : RGB(0, 120, 30);
    }
    g_hand = hand;
}
bool g_away = false;  // ferrum_test: the part that needs nobody
void sayHandsOff(const char* small) {
    say(kHandsOff, g_away ? T("YOU CAN GO AND HAVE SOME TEA\nDO NOT TOUCH THE MOUSE", "МОЖНО ИДТИ ПИТЬ ЧАЙ\nМЫШЬ НЕ ТРОГАЙТЕ")
                          : T("DO NOT TOUCH THE MOUSE", "НЕ ТРОГАЙТЕ МЫШЬ"), small);
}

// ---- raw port: no assumptions about the answers -----------------------------------------------------------------------
using Factory = std::function<std::unique_ptr<IPort>(uint32_t baud, bool lines)>;

struct Raw {
    Factory make;
    uint32_t baud = 0;
    bool lines = false;
    std::unique_ptr<IPort> p;
    std::string rx;           // everything since the last clear
    int64_t firstRx = 0, lastRx = 0;
    bool dead = false;        // the port returned an error: the cable is out
    uint64_t rxBytes = 0, writeFails = 0;

    bool open(std::string& err) {
        close();
        p = make(baud, lines);
        if (!p->open(err)) {
            p.reset();
            return false;
        }
        dead = false;
        clear();
        return true;
    }
    void close() {
        if (p) p->close();
        p.reset();
    }
    void clear() {
        pump();
        rx.clear();
        firstRx = lastRx = 0;
    }
    void pump() {
        if (!p || dead) return;
        char b[4096];
        for (int k = 0; k < 16; ++k) {
            const int n = p->read(b, sizeof b);
            if (n < 0) dead = true;
            if (n <= 0) return;
            lastRx = qpcNow();
            if (!firstRx) firstRx = lastRx;
            rxBytes += static_cast<uint64_t>(n);
            if (rx.size() < 2000000) rx.append(b, static_cast<size_t>(n));
        }
    }
    bool write(const std::string& s) {
        if (!p || dead) return false;
        size_t at = 0;
        const int64_t t0 = qpcNow();
        while (at < s.size()) {
            const int n = p->writeSome(s.data() + at, s.size() - at);
            if (n < 0) {
                dead = true;
                return false;
            }
            at += static_cast<size_t>(n);
            if (at < s.size() && qpcToMs(qpcNow() - t0) > 400) {
                ++writeFails;
                return false;
            }
        }
        return true;
    }
    bool cmd(const std::string& s) { return write(s + "\r\n"); }
    // Reads until quietMs of silence after the last byte; gives up after firstMs without any byte, or after maxMs.
    void collect(double firstMs, double quietMs, double maxMs) {
        const int64_t t0 = qpcNow();
        while (!g_stop.load() && !dead) {
            pump();
            const int64_t n = qpcNow();
            if (qpcToMs(n - t0) > maxMs) return;
            if (rx.empty() ? qpcToMs(n - t0) > firstMs : qpcToMs(n - lastRx) > quietMs) return;
            Sleep(0);
        }
    }
    std::string ask(const std::string& s, double firstMs = 200, double quietMs = 35, double maxMs = 1500) {
        clear();
        cmd(s);
        collect(firstMs, quietMs, maxMs);
        return rx;
    }
};

struct Ctx {
    PortInfo info;
    Raw raw;
    std::function<bool(Transport&, std::string&)> openTx;
    std::function<void()> unplug;  // selftest: pulls the emulated cable
    std::vector<std::pair<uint32_t, bool>> tries;
    bool answers = false;          // km.version() gets something back
    int injDev = -1, handDev = -1;
    bool worked[5] = {};
    int held = -1;                 // the button we hold now
    bool locked = false;
};

const char* const kBtn[5] = {"left", "right", "middle", "side1", "side2"};

void waitMs(Ctx& c, double ms) {
    const int64_t t0 = qpcNow();
    while (!g_stop.load() && qpcToMs(qpcNow() - t0) < ms) {
        c.raw.pump();
        Sleep(1);
    }
}
// Buttons and long moves only while our window is active: clicks must not land in other programs.
bool guard(Ctx& c) {
    if (foreground()) return !over();
    std::wstring b, s;
    COLORREF col;
    {
        std::lock_guard<std::mutex> g(g_txtM);
        b = g_big; s = g_small; col = g_color;
        g_big = wide(T("CLICK THIS WINDOW", "КЛИКНИТЕ В ЭТО ОКНО"));
        g_small = wide(T("It lost focus, the test is waiting", "Оно потеряло фокус, тест ждёт"));
    }
    line(fmt("note: window lost focus at t=%.1fs", nowMs() / 1000));
    while (!foreground() && !over()) waitMs(c, 20);
    {
        std::lock_guard<std::mutex> g(g_txtM);
        g_big = b; g_small = s; g_color = col;
    }
    waitMs(c, 700);
    return !over();
}

// Everything we pressed or locked is undone here; called at every exit.
void letGo(Ctx& c) {
    if ((!c.raw.p || c.raw.dead) && (c.held >= 0 || c.locked)) {  // the port is closed, but something is still pressed or locked
        std::string err;
        if (c.raw.open(err) && c.raw.lines) Sleep(1500);
    }
    if (c.raw.p && !c.raw.dead) {
        if (c.held >= 0) c.raw.cmd(std::string("km.") + kBtn[c.held] + "(0)");
        if (c.locked && kFull)  // the proxy first: while it runs the other mouse commands do nothing
            for (const char* s : {"mouse_proxy.stop()", "km.echo(1)", "km.scale_mx(1)", "km.scale_my(1)", "km.lock_my(0)", "ferrum.output(0)"}) {
                c.raw.cmd(s);
                Sleep(5);
            }
        if (c.locked)
            for (const char* s : {"km.lock_mx(0)", "km.lock_mx+(0)", "km.lock_ml(0)", "km.axes(0)", "km.buttons(0)"}) {
                c.raw.cmd(s);
                Sleep(5);
            }
        Sleep(60);
        c.raw.pump();
        c.held = -1;
        c.locked = false;
    }
}

double pct(std::vector<double> v, double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size())))];
}

// ---- 1. port: which speed and line state gets an answer ---------------------------------------------------------------
bool hasAnswer(std::string s) {
    for (size_t p; (p = s.find("km.version()")) != std::string::npos;) s.erase(p, 12);
    size_t good = 0, alnum = 0;
    for (char ch : s) {
        const unsigned char u = static_cast<unsigned char>(ch);
        good += (u >= 0x20 && u < 0x7F) || u == '\r' || u == '\n' || u == '\t';
        alnum += std::isalnum(u) != 0;
    }
    return alnum > 0 && good * 10 >= s.size() * 9;  // garbage from a wrong speed does not count
}

void stagePort(Ctx& c) {
    stage("port");
    for (const auto& t : c.tries) {
        if (over()) return;
        c.raw.baud = t.first;
        c.raw.lines = t.second;
        std::string err;
        const std::string who = fmt("try baud=%u dtr=%d", t.first, t.second ? 1 : 0);
        if (!c.raw.open(err)) {
            line(who + ": open failed: " + err);
            kv("port.open_error", "%s", err.c_str());
            if (err.find("CreateFile") != std::string::npos) return;  // busy or gone: other speeds will not help
            continue;
        }
        if (t.second) {
            waitMs(c, 500);  // DTR restarts some boards, others print a banner
            c.raw.collect(0, 150, 2000);
            if (!c.raw.rx.empty()) line(who + ": printed by itself: " + esc(c.raw.rx, 600));
        }
        for (int k = 0; k < (t.second ? 4 : 2) && !over(); ++k) {
            const int64_t t0 = qpcNow();
            const std::string a = c.raw.ask("km.version()", t.second ? 600 : 250);
            if (!a.empty()) line(who + ": km.version() -> \"" + esc(a, 300) + "\"");
            if (!hasAnswer(a)) continue;
            const double ms = qpcToMs(c.raw.firstRx - t0);
            if (!hasAnswer(c.raw.ask("km.version()", 300))) continue;  // a boot message is not an answer
            c.answers = true;
            kv("port.baud", "%u", t.first);
            kv("port.dtr", "%d", t.second ? 1 : 0);
            kv("port.version_raw", "%s", esc(c.raw.rx, 300).c_str());
            kv("port.first_answer_ms", "%.2f", ms);
            return;
        }
        line(who + ": no answer");
    }
    kv("port.answers", "0");
}

// ---- 2. questions: exact bytes of the answers ------------------------------------------------------------------------
void askLog(Ctx& c, const std::string& s, const char* end = "\r\n") {
    c.raw.clear();
    const int64_t t0 = qpcNow();
    c.raw.write(s + end);
    c.raw.collect(150, 35, 1500);
    if (c.raw.rx.empty()) line(fmt("> %s%s -> (nothing)", s.c_str(), esc(end).c_str()));
    else
        line(fmt("> %s%s -> %.2f..%.2f ms \"", s.c_str(), esc(end).c_str(), qpcToMs(c.raw.firstRx - t0), qpcToMs(c.raw.lastRx - t0)) +
             esc(c.raw.rx) + "\"");
}

void stageDialog(Ctx& c) {
    if (!c.answers || over()) return;
    stage("dialog");
    askLog(c, "km.version()");
    askLog(c, "km.version()", "\n");
    askLog(c, "km.version()", "\r");
    c.raw.ask("");  // a device that waits for \n must not glue the next line to the last one
    static const char* const queries[] = {"km.echo()", "ferrum.version()", "help(km)", "km.help()", "km.device()", "km.has_mouse()",
        "device.VID()", "device.PID()", "km.left()", "km.right()", "km.middle()", "km.side1()", "km.side2()", "km.lock_ml()", "km.lock_mr()",
        "km.lock_mm()", "km.lock_ms1()", "km.lock_ms2()", "km.lock_mx()", "km.lock_mx+()", "km.lock_mx-()", "km.lock_my()", "km.lock_mw()",
        "km.buttons()", "km.axes()", "km.catch_xy(100)", "km.screen()", "km.getpos()", "ferrum.mouse_rendering()",
        "ferrum.move_multiplier()", "ferrum.no_button_release()", "ferrum.no_baseline_frame()", "ferrum.settings_locked()",
        "km.move(0,0)", "km.nosuchcommand()", "km.lock_mx()"};
    for (const char* q : queries) {
        if (over()) return;
        askLog(c, q);
    }
    // Echo on / off. MAKCU keeps it in its settings, so the old value goes back.
    const std::string before = c.raw.ask("km.echo()");
    std::string digits;
    for (size_t i = before.rfind("()") == std::string::npos ? 0 : before.rfind("()") + 2; i < before.size(); ++i)
        if (std::isalnum(static_cast<unsigned char>(before[i]))) digits += before[i];
    if (digits == "0" || digits == "1") {
        kv("dialog.echo_was", "%s", digits.c_str());
        for (const char* e : {"km.echo(0)", "km.echo(1)"}) {
            askLog(c, e);
            for (const char* q : {"km.echo()", "km.version()", "km.move(0,0)", "km.nosuchcommand()"}) askLog(c, q);
        }
        askLog(c, "km.echo(" + digits + ")");
    } else {
        kv("dialog.echo_was", "not supported");
    }
}

void stageLatency(Ctx& c) {
    if (!c.answers || over()) return;
    stage("latency");
    const size_t want = c.raw.ask("km.version()").size();
    std::vector<double> first, full;
    int lost = 0;
    const int64_t end = qpcNow() + msToQpc(5000 * g_scale);
    for (int i = 0; i < 300 && qpcNow() < end && !over(); ++i) {
        c.raw.clear();
        const int64_t t0 = qpcNow();
        c.raw.cmd("km.version()");
        while (c.raw.rx.size() < want && qpcToMs(qpcNow() - t0) < 200 && !c.raw.dead) c.raw.pump();
        if (c.raw.rx.size() < want) {
            ++lost;
            continue;
        }
        first.push_back(qpcToMs(c.raw.firstRx - t0));
        full.push_back(qpcToMs(c.raw.lastRx - t0));
    }
    kv("latency.queries", "%zu", first.size() + static_cast<size_t>(lost));
    kv("latency.lost", "%d", lost);
    kv("latency.first_byte_ms", "min %.2f p50 %.2f p99 %.2f max %.2f", pct(first, 0), pct(first, 0.5), pct(first, 0.99), pct(first, 1));
    kv("latency.full_answer_ms", "min %.2f p50 %.2f p99 %.2f max %.2f", pct(full, 0), pct(full, 0.5), pct(full, 0.99), pct(full, 1));
}

// ---- 3. where the movement comes out ---------------------------------------------------------------------------------
struct Sum {
    int64_t x = 0, y = 0, wheel = 0, xp = 0, xn = 0, yp = 0, yn = 0;
    size_t reports = 0;
    int maxStep = 0;
    int64_t first = 0, last = 0;
    std::vector<double> gaps;
};
Sum sumOf(const std::vector<Ev>& ev, int dev) {
    Sum s;
    for (const Ev& e : ev) {
        if (dev >= 0 && e.dev != dev) continue;
        s.wheel += e.wheel;
        if (!e.dx && !e.dy) continue;
        if (s.last) s.gaps.push_back(qpcToMs(e.t - s.last));
        if (!s.first) s.first = e.t;
        s.last = e.t;
        ++s.reports;
        s.x += e.dx;
        s.y += e.dy;
        (e.dx > 0 ? s.xp : s.xn) += std::abs(e.dx);
        (e.dy > 0 ? s.yp : s.yn) += std::abs(e.dy);
        s.maxStep = std::max(s.maxStep, std::max(std::abs(e.dx), std::abs(e.dy)));
    }
    return s;
}

// +40 and -40: the mouse that did exactly this is the device's mouse.
int probeOnce(Ctx& c) {
    const size_t m0 = evMark();
    c.raw.cmd("km.move(40,0)");
    waitMs(c, 350);
    const size_t m1 = evMark();
    c.raw.cmd("km.move(-40,0)");
    waitMs(c, 350);
    std::vector<Ev> a = evSince(m0), b = evSince(m1);
    a.resize(std::min(a.size(), m1 - m0));
    int n;
    {
        std::lock_guard<std::mutex> g(g_evM);
        n = static_cast<int>(g_devNames.size());
    }
    for (int d = 0; d < n; ++d)
        if (sumOf(a, d).x >= 5 && sumOf(b, d).x <= -5) return d;
    return -1;
}

bool stageFind(Ctx& c) {
    if (over()) return false;
    stage("find_mouse");
    say(kHandMove, T("MOVE YOUR MOUSE IN CIRCLES", "ВОДИТЕ МЫШЬЮ КРУГАМИ"), T("3 seconds", "3 секунды"));
    size_t m = evMark();
    // Up to 15 s for the hand to start, then 2.5 s of movement. Ferrum drops commands until the real mouse has moved once.
    const double t0 = nowMs();
    while (evMark() - m < 20 && nowMs() - t0 < (g_headless ? 1500 : 15000) && !over()) waitMs(c, 20);
    waitMs(c, 2500 * g_scale);
    {
        std::map<int, size_t> n;
        for (const Ev& e : evSince(m)) ++n[e.dev];
        size_t best = 0;
        for (const auto& i : n) {
            line(fmt("hand: mouse '%s' sent %zu reports", devName(i.first).c_str(), i.second));
            if (i.second > best) {
                best = i.second;
                c.handDev = i.first;
            }
        }
        const Sum s = sumOf(evSince(m), c.handDev);
        if (c.handDev >= 0) kv("find.hand_report_gap_ms", "p50 %.3f", pct(s.gaps, 0.5));
    }
    sayHandsOff(T("Looking for the device's mouse", "Ищем мышь устройства"));
    waitMs(c, 1200);

    if (c.answers) {
        c.injDev = probeOnce(c);
    } else {  // a write-only sketch: try every speed and look at the cursor
        for (const auto& t : c.tries) {
            if (over() || c.injDev >= 0) break;
            c.raw.baud = t.first;
            c.raw.lines = t.second;
            std::string err;
            if (!c.raw.open(err)) continue;
            waitMs(c, t.second ? 2000 : 100);
            c.injDev = probeOnce(c);
            if (c.injDev >= 0) {
                kv("port.baud", "%u", t.first);
                kv("port.dtr", "%d", t.second ? 1 : 0);
            }
        }
    }
    const double w0 = nowMs();
    bool asked = false;
    while (c.answers && c.injDev < 0 && !over() && nowMs() - w0 < (g_headless ? 1000 : 60000)) {
        asked = true;
        say(kHandsOff, T("PLUG THE DEVICE'S MOUSE CABLE INTO THIS PC", "ВОТКНИТЕ КАБЕЛЬ МЫШИ УСТРОЙСТВА В ЭТОТ ПК"),
            T("Both device cables must be in this PC, your mouse in the device.\nThen do not touch the mouse. Waiting up to 60 seconds.",
                "Оба кабеля устройства - в этот ПК, ваша мышь - в устройство.\nПотом мышь не трогайте. Ждём до 60 секунд."));
        waitMs(c, 1500);
        c.injDev = probeOnce(c);
    }
    kv("find.moves_cursor_here", "%d", c.injDev >= 0 ? 1 : 0);
    kv("find.cable_asked", "%d", asked ? 1 : 0);
    kv("find.device_mouse", "%s", devName(c.injDev).c_str());
    kv("find.hand_mouse", "%s", devName(c.handDev).c_str());
    kv("find.hand_goes_through_device", "%d", c.injDev >= 0 && c.injDev == c.handDev ? 1 : 0);
    return c.injDev >= 0;
}

// Waits until the device's mouse has been silent for quietMs.
void settle(Ctx& c, double quietMs, double maxMs) {
    const double t0 = nowMs();
    size_t seen = evMark();
    double last = nowMs();
    while (!over() && nowMs() - t0 < maxMs) {
        waitMs(c, 10);
        const size_t n = evMark();
        if (n != seen && sumOf(evSince(seen), c.injDev).reports) last = nowMs();
        seen = n;
        if (nowMs() - last > quietMs) return;
    }
}

// ---- 4. single commands -----------------------------------------------------------------------------------------------
void stageSteps(Ctx& c) {
    if (over()) return;
    stage("single_moves");
    line("reports: ms after the command:dx,dy");
    sayHandsOff(T("Single moves", "Одиночные движения"));
    struct Item {
        std::string name, bytes;
        int x, y, wheel;
    };
    std::vector<Item> items;
    for (int v : {1, -10, 100, -127, 128, -200, 1000, -1000}) items.push_back({fmt("x%+d", v), fmt("km.move(%d,0)\r\n", v), v, 0, 0});
    items.push_back({"y+60", "km.move(0,60)\r\n", 0, 60, 0});
    items.push_back({"y-60", "km.move(0,-60)\r\n", 0, -60, 0});
    std::string burst;
    for (int i = 0; i < 20; ++i) burst += "km.move(5,0)\r\n";
    items.push_back({"burst20x5", burst, 100, 0, 0});
    items.push_back({"spaces", "km.move( -50 , 0 )\r\n", -50, 0, 0});
    items.push_back({"semicolon", "km.move(10,0);km.move(10,0)\r\n", 20, 0, 0});
    items.push_back({"wheel+1", "km.wheel(1)\r\n", 0, 0, 1});
    items.push_back({"wheel-1", "km.wheel(-1)\r\n", 0, 0, -1});
    for (const Item& it : items) {
        if (!guard(c)) return;
        c.raw.clear();
        const size_t m = evMark();
        const int64_t t0 = qpcNow();
        c.raw.write(it.bytes);
        waitMs(c, 150);
        settle(c, 120, 900);
        const std::vector<Ev> ev = evSince(m);
        const Sum s = sumOf(ev, c.injDev);
        std::string list;
        int k = 0;
        for (const Ev& e : ev)
            if (e.dev == c.injDev && (e.dx || e.dy || e.wheel) && k++ < 60)
                list += e.wheel ? fmt(" %.1f:wheel%+d", qpcToMs(e.t - t0), e.wheel) : fmt(" %.1f:%d,%d", qpcToMs(e.t - t0), e.dx, e.dy);
        kv("step." + it.name, "asked %d,%d got %lld,%lld wheel %lld in %zu reports, first %.2f ms, last %.2f ms", it.x, it.y, (long long)s.x,
            (long long)s.y, (long long)s.wheel, s.reports, s.reports ? qpcToMs(s.first - t0) : -1, s.reports ? qpcToMs(s.last - t0) : -1);
        line("  reports:" + list);
        if (!c.raw.rx.empty()) line("  answer: \"" + esc(c.raw.rx, 200) + "\"");
    }
}

// ---- 5. command rate --------------------------------------------------------------------------------------------------
void reportFlow(const std::string& key, const std::vector<Ev>& ev, int dev, int64_t sentX, int64_t sentY, int64_t t0, int64_t tEnd) {
    const Sum s = sumOf(ev, dev);
    const double span = s.reports > 1 ? qpcToMs(s.last - s.first) : 0;
    size_t long10 = 0;
    for (double g : s.gaps) long10 += g > 10;
    kv(key + ".path", "sent %lld,%lld got %lld,%lld", (long long)sentX, (long long)sentY, (long long)s.x, (long long)s.y);
    kv(key + ".path_missing", "%lld,%lld", (long long)(sentX - s.x), (long long)(sentY - s.y));
    kv(key + ".reports_per_s", "%.0f", span > 0 ? static_cast<double>(s.reports - 1) * 1000 / span : 0);
    kv(key + ".gap_ms", "p50 %.3f p99 %.2f max %.2f, over 10 ms: %zu", pct(s.gaps, 0.5), pct(s.gaps, 0.99), pct(s.gaps, 1), long10);
    kv(key + ".first_report_ms", "%.2f", s.reports ? qpcToMs(s.first - t0) : -1);
    kv(key + ".tail_ms", "%.2f", s.reports ? qpcToMs(s.last - tEnd) : -1);
    kv(key + ".max_step", "%d", s.maxStep);
}

void stageRates(Ctx& c) {
    if (over()) return;
    stage("rates");
    line("km.move(+-2,+-1) without flow control; path_missing is what never reached Windows");
    int dir = 1;
    for (int rate : {125, 250, 500, 1000}) {
        if (!guard(c)) return;
        sayHandsOff(fmt(T("Speed test: %d commands per second", "Тест темпа: %d команд в секунду"), rate).c_str());
        waitMs(c, 400);
        const std::string cmd = fmt("km.move(%d,%d)\r\n", 2 * dir, dir), key = fmt("rate%d", rate);
        c.raw.clear();
        const uint64_t rx0 = c.raw.rxBytes, wf0 = c.raw.writeFails;
        const size_t m = evMark();
        const int64_t period = msToQpc(1000.0 / rate), t0 = qpcNow(), end = t0 + msToQpc(5000 * g_scale);
        int64_t next = t0, n = 0, late = 0, tLast = t0;
        while (qpcNow() < end && !over() && !c.raw.dead) {
            if (qpcNow() < next) {
                c.raw.pump();
                YieldProcessor();
                continue;
            }
            tLast = qpcNow();
            if (c.raw.write(cmd)) ++n;
            next += period;
            if (qpcNow() - next > msToQpc(20)) {  // the port held us: do not catch up with a burst
                ++late;
                next = qpcNow();
            }
        }
        settle(c, 300, 5000);
        kv(key + ".commands", "%lld in %.0f ms (%.0f/s), port stalls %lld, write errors %llu, answer bytes %llu", (long long)n,
            qpcToMs(tLast - t0), static_cast<double>(n) * 1000 / std::max(1.0, qpcToMs(tLast - t0)), (long long)late,
            (unsigned long long)(c.raw.writeFails - wf0), (unsigned long long)(c.raw.rxBytes - rx0));
        reportFlow(key, evSince(m), c.injDev, n * 2 * dir, n * dir, t0, tLast);
        dir = -dir;
        if (c.answers) {  // is the device still with us
            std::string a;
            const double a0 = nowMs();
            for (int k = 0; k < 6 && !over() && !hasAnswer(a); ++k) a = c.raw.ask("km.version()", 500);
            kv(key + ".alive_after", "%d (%.0f ms)", hasAnswer(a) ? 1 : 0, nowMs() - a0);
            if (!hasAnswer(a)) return;
        }
    }
}

// ---- 6. buttons -------------------------------------------------------------------------------------------------------
int64_t waitBtn(Ctx& c, size_t mark, uint16_t flag, double ms) {
    const int64_t t0 = qpcNow();
    while (!g_stop.load()) {
        for (const Ev& e : evSince(mark))
            if (e.dev == c.injDev && (e.btn & flag)) return e.t;
        if (qpcToMs(qpcNow() - t0) > ms) break;
        waitMs(c, 1);
    }
    return 0;
}

void stageButtons(Ctx& c) {
    if (over()) return;
    stage("buttons");
    sayHandsOff(T("The device clicks by itself inside this window", "Устройство само нажимает кнопки в этом окне"));
    waitMs(c, 500);
    for (int b = 0; b < 5; ++b) {
        const std::string n = std::string("km.") + kBtn[b];
        const uint16_t dn = static_cast<uint16_t>(1u << (2 * b)), up = static_cast<uint16_t>(2u << (2 * b));
        for (int r = 0; r < 2; ++r) {
            if (!guard(c)) return;
            const size_t m = evMark();
            c.held = b;
            const int64_t t0 = qpcNow();
            c.raw.cmd(n + "(1)");
            const int64_t td = waitBtn(c, m, dn, 300);
            const std::string q = c.answers ? c.raw.ask(n + "()", 100) : "";
            while (qpcToMs(qpcNow() - t0) < 120) waitMs(c, 1);
            const int64_t t1 = qpcNow();
            c.raw.cmd(n + "(0)");
            const int64_t tu = td ? waitBtn(c, m, up, 500) : 0;
            if (!td) waitMs(c, 100);
            c.held = -1;
            if (td) c.worked[b] = true;
            kv(fmt("button.%s.%d", kBtn[b], r + 1), "down %.2f ms, up %.2f ms after its command (-1: not seen)", td ? qpcToMs(td - t0) : -1,
                tu ? qpcToMs(tu - t1) : -1);
            if (r == 0 && !q.empty()) line("  " + n + "() while pressed -> \"" + esc(q, 200) + "\"");
            waitMs(c, 150);
        }
    }
    auto pulse = [&](const char* key, const std::string& bytes, int b) {
        if (!guard(c)) return;
        const uint16_t dn = static_cast<uint16_t>(1u << (2 * b)), up = static_cast<uint16_t>(2u << (2 * b));
        const size_t m = evMark();
        c.raw.clear();
        c.raw.write(bytes);
        const int64_t td = waitBtn(c, m, dn, 400), tu = td ? waitBtn(c, m, up, 500) : 0;
        kv(key, "pressed %d, held %.1f ms, answer \"%s\"", td ? 1 : 0, td && tu ? qpcToMs(tu - td) : -1, esc(c.raw.rx, 120).c_str());
        waitMs(c, 200);
    };
    pulse("button.press_release_together", "km.left(1)\r\nkm.left(0)\r\n", 0);
    pulse("button.km_click_0", "km.click(0)\r\n", 0);
}

// ---- 7. silence and a closed port -------------------------------------------------------------------------------------
std::string stateLine(Ctx& c, const std::string& b) {
    std::string s;
    for (const std::string& q : {std::string("km.echo()"), b + "()", std::string("km.lock_mx()")})
        s += q + " -> \"" + esc(c.raw.ask(q), 120) + "\"  ";
    return s;
}

int holdButton(const Ctx& c) {
    for (int b : {2, 4, 3, 1, 0})
        if (c.worked[b]) return b;
    return -1;
}

void stageSilence(Ctx& c) {
    const int b = holdButton(c);
    if (over() || b < 0) return;
    stage("silence");
    const std::string n = std::string("km.") + kBtn[b];
    const uint16_t dn = static_cast<uint16_t>(1u << (2 * b)), up = static_cast<uint16_t>(2u << (2 * b));
    kv("silence.button", "%s", kBtn[b]);
    auto hold = [&](const char* key, bool closePort) {
        if (!guard(c)) return;
        size_t m = evMark();
        c.held = b;
        c.raw.cmd(n + "(1)");
        if (closePort) {
            c.locked = true;
            c.raw.cmd("km.lock_mx(1)");
        }
        const int64_t td = waitBtn(c, m, dn, 500);
        if (closePort) {
            waitMs(c, 50);
            c.raw.close();
        }
        const int64_t t0 = qpcNow();
        const int64_t tu = td ? waitBtn(c, m, up, 3000) : 0;
        kv(key, "%s", !td ? "button was not pressed" : tu ? fmt("released by the device after %.0f ms", qpcToMs(tu - t0)).c_str()
                                                         : "still pressed after 3 s");
        if (closePort) {
            m = evMark();
            std::string err;
            if (!c.raw.open(err)) {
                kv("silence.reopen", "failed: %s", err.c_str());
                return;
            }
            waitMs(c, c.raw.lines ? 1500 : 50);
            kv("silence.released_on_reopen", "%d", waitBtn(c, m, up, 1) ? 1 : 0);
            if (!c.raw.rx.empty()) line("printed after reopen: \"" + esc(c.raw.rx, 300) + "\"");
            if (c.answers) kv("silence.state_after_reopen", "%s", stateLine(c, n).c_str());
        }
        letGo(c);
        waitMs(c, 250);
    };
    sayHandsOff(T("A button is held, the port is silent", "Кнопка нажата, порт молчит"));
    hold("silence.port_open", false);
    sayHandsOff(T("A button is held, the port is closed", "Кнопка нажата, порт закрыт"));
    hold("silence.port_closed", true);
}

// ---- 8. our transport on this device ----------------------------------------------------------------------------------
void stageTransport(Ctx& c) {
    if (!guard(c)) return;
    stage("transport");
    line("km_transport.h: 1000 move() per second");
    sayHandsOff(T("Our transport: 1000 moves per second", "Наш транспорт: 1000 движений в секунду"));
    c.raw.close();
    waitMs(c, 200);
    {
        Transport tx;
        std::string err;
        const double o0 = nowMs();
        if (!c.openTx(tx, err)) {
            kv("transport.open", "failed: %s", err.c_str());
        } else {
            kv("transport.open", "ok in %.0f ms", nowMs() - o0);
            kv("transport.dialect", "%d (1 Ferrum, 2 Ferrum Legacy, 3 MAKCU, 4 generic)", static_cast<int>(tx.dialect()));
            kv("transport.version", "%s", esc(tx.version()).c_str());
            const Caps cp = tx.caps();
            kv("transport.caps", "silent %d, button query %d, axis lock %d dir %d, button lock %d, buttons stream %d, axes stream %d", tx.silent(),
                cp.buttonQuery, cp.axisLock, cp.axisLockDir, cp.buttonLock, cp.buttonsStream, cp.axesStream);
            const size_t m = evMark();
            const int64_t t0 = qpcNow(), end = t0 + msToQpc(8000 * g_scale), period = msToQpc(1);
            int64_t next = t0, n = 0, tLast = t0, refused = 0;
            while (qpcNow() < end && !over()) {
                if (qpcNow() < next) {
                    if (next - qpcNow() > msToQpc(0.3)) Sleep(0);
                    continue;
                }
                tLast = qpcNow();
                tx.move(2, 1) ? ++n : ++refused;
                next += period;
            }
            settle(c, 400, 5000);
            kv("transport.moves", "%lld accepted, %lld refused", (long long)n, (long long)refused);
            reportFlow("transport", evSince(m), c.injDev, n * 2, n, t0, tLast);
            for (int b = 0; b < 5; ++b) {
                if (!c.worked[b] || !guard(c)) continue;
                const uint16_t dn = static_cast<uint16_t>(1u << (2 * b)), up = static_cast<uint16_t>(2u << (2 * b));
                const size_t k = evMark();
                tx.tap(static_cast<Button>(b), 60);
                const int64_t td = waitBtn(c, k, dn, 500), tu = td ? waitBtn(c, k, up, 600) : 0;
                kv(std::string("transport.tap60.") + kBtn[b], "%.1f ms (-1: not seen)", td && tu ? qpcToMs(tu - td) : -1);
                waitMs(c, 150);
            }
            const Stats s = tx.stats();
            kv("transport.stats", "sent %llu echoed %llu lost %llu ERR %llu unexpected %llu merged %llu dropped %llu disconnects %llu checks %llu "
                "checks lost %llu window %d", (unsigned long long)s.sent, (unsigned long long)s.echoed, (unsigned long long)s.lost,
                (unsigned long long)s.errors, (unsigned long long)s.unexpected, (unsigned long long)s.movesMerged,
                (unsigned long long)s.movesDropped, (unsigned long long)s.disconnects, (unsigned long long)s.checks,
                (unsigned long long)s.checksLost, s.commandWindow);
            kv("transport.echo_ms", "avg %.2f p50 %.2f p99 %.2f max %.2f, rtt %.2f", s.echoAvgMs, s.echoP50Ms, s.echoP99Ms, s.echoMaxMs, s.rttMs);
            if (!s.lastUnexpected.empty()) kv("transport.last_unexpected", "%s", esc(s.lastUnexpected, 300).c_str());
            if (!s.lastError.empty()) kv("transport.last_error", "%s", esc(s.lastError, 300).c_str());
            tx.close();
        }
    }
    waitMs(c, 200);
    std::string err;
    if (!c.raw.open(err)) kv("transport.reopen", "failed: %s", err.c_str());
    waitMs(c, c.raw.lines ? 1500 : 50);
}

// ---- 9. the hand and the locks ----------------------------------------------------------------------------------------
void parseAxes(const std::string& rx, Sum& s) {
    for (size_t p = 0; (p = rx.find("Axes(", p)) != std::string::npos; p += 5) {
        int x = 0, y = 0, w = 0;
        if (std::sscanf(rx.c_str() + p, "Axes(%d, %d, %d", &x, &y, &w) < 2 && std::sscanf(rx.c_str() + p, "Axes(%d,%d,%d", &x, &y, &w) < 2) continue;
        ++s.reports;
        s.x += x;
        s.y += y;
        s.wheel += w;
        (x > 0 ? s.xp : s.xn) += std::abs(x);
        (y > 0 ? s.yp : s.yn) += std::abs(y);
    }
}

void stageHand(Ctx& c) {
    if (over() || c.injDev < 0 || !c.raw.p) return;
    stage("hand");
    if (c.injDev != c.handDev) {
        kv("hand.skipped", "the hand mouse does not go through the device");
        return;
    }
    c.locked = true;  // letGo() clears locks and streams
    struct Phase {
        const char *key, *on, *off, *en, *ru;
        bool inject;
    };
    const Phase ph[] = {
        {"hand.free", "", "", "Free movement", "Свободное движение", false},
        {"hand.lock_x", "km.lock_mx(1)", "km.lock_mx(0)", "Left-right may be blocked, keep moving", "Влево-вправо может не идти, продолжайте", false},
        {"hand.lock_x_right", "km.lock_mx+(1)", "km.lock_mx+(0)", "Right may be blocked, keep moving", "Вправо может не идти, продолжайте", false},
        {"hand.with_injection", "", "", "The device moves too, keep moving", "Устройство тоже двигает, продолжайте", true},
    };
    say(kHandMove, T("MOVE YOUR MOUSE IN CIRCLES, DO NOT STOP", "ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ"), T("Get ready", "Приготовьтесь"));
    c.raw.clear();
    c.raw.cmd("km.axes(1)");
    waitMs(c, 1500);
    line("answer to km.axes(1) and the first bytes: \"" + esc(c.raw.rx, 600) + "\"");
    for (const Phase& p : ph) {
        if (!guard(c)) return;
        say(kHandMove, T("MOVE YOUR MOUSE IN CIRCLES, DO NOT STOP", "ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ"), T(p.en, p.ru));
        if (*p.on) c.raw.cmd(p.on);
        waitMs(c, 300);
        c.raw.clear();
        const size_t m = evMark();
        const double t0 = nowMs();
        int64_t inj = 0;
        double next = t0;
        while (nowMs() - t0 < 4000 * g_scale && !over()) {
            if (p.inject && nowMs() >= next) {
                c.raw.cmd("km.move(2,0)");
                inj += 2;
                next += 4;
            }
            waitMs(c, 1);
        }
        const Sum w = sumOf(evSince(m), c.injDev);
        Sum a;
        parseAxes(c.raw.rx, a);
        kv(std::string(p.key) + ".windows", "x+ %lld x- %lld y+ %lld y- %lld, net %lld,%lld, %zu reports, gap p50 %.3f max %.1f ms", (long long)w.xp,
            (long long)w.xn, (long long)w.yp, (long long)w.yn, (long long)w.x, (long long)w.y, w.reports, pct(w.gaps, 0.5), pct(w.gaps, 1));
        kv(std::string(p.key) + ".km_axes", "x+ %lld x- %lld y+ %lld y- %lld, net %lld,%lld, %zu lines", (long long)a.xp, (long long)a.xn,
            (long long)a.yp, (long long)a.yn, (long long)a.x, (long long)a.y, a.reports);
        if (p.inject) kv(std::string(p.key) + ".injected_x", "%lld", (long long)inj);
        if (*p.off) c.raw.cmd(p.off);
    }
    c.raw.cmd("km.axes(0)");
    for (int k = 0; k < 2; ++k) {
        if (!guard(c)) return;
        say(kHandClick, T("CLICK THE LEFT BUTTON SEVERAL TIMES", "НЕСКОЛЬКО РАЗ НАЖМИТЕ ЛЕВУЮ КНОПКУ"),
            k ? T("Clicks may be blocked, keep clicking", "Нажатия могут не проходить, продолжайте") : T("Do not move the mouse", "Мышь не двигайте"));
        c.raw.cmd("km.buttons(1)");
        if (k) c.raw.cmd("km.lock_ml(1)");
        waitMs(c, 300);
        c.raw.clear();
        const size_t m = evMark();
        waitMs(c, 4000 * std::max(0.5, g_scale));
        int n = 0;
        for (const Ev& e : evSince(m)) n += e.dev == c.injDev && (e.btn & 1);
        kv(k ? "hand.clicks_locked" : "hand.clicks_free", "windows saw %d, km.buttons bytes \"%s\"", n, esc(c.raw.rx, 300).c_str());
        if (k) c.raw.cmd("km.lock_ml(0)");
    }
    letGo(c);
}

// ---- 10. the cable ----------------------------------------------------------------------------------------------------
void stageCable(Ctx& c) {
    if (over() || nowMs() > kLimitMs - 90000 || !c.raw.p || c.raw.dead) return;  // needs up to 1.5 minutes
    stage("cable");
    const int b = holdButton(c);
    const std::string n = b >= 0 ? std::string("km.") + kBtn[b] : "km.left";
    const size_t m = evMark();
    if (!guard(c)) return;
    say(kHandsOff, T("UNPLUG THE COM CABLE NOW", "ВЫДЕРНИТЕ КАБЕЛЬ COM-ПОРТА"),
        T("The USB cable that gives the COM port (on Arduino - its only cable).\nDo not want to? Wait 25 seconds, this step will be skipped.",
            "USB-кабель, который даёт COM-порт (у Arduino - единственный).\nНе хотите - подождите 25 секунд, шаг пропустится."));
    if (b >= 0) {
        c.held = b;
        c.raw.cmd(n + "(1)");
    }
    const double t0 = nowMs();
    double lastAsk = t0;
    while (!c.raw.dead && nowMs() - t0 < 25000 && !over()) {
        if (c.unplug && nowMs() - t0 > 500) {
            c.unplug();
            c.unplug = nullptr;
        }
        if (nowMs() - lastAsk > 200) {  // keeps boards with a silence watchdog from letting go too early
            c.raw.cmd("km.version()");
            lastAsk = nowMs();
        }
        waitMs(c, 5);
    }
    if (!c.raw.dead) {
        kv("cable.done", "0");
        letGo(c);
        return;
    }
    const int64_t tOut = qpcNow();
    kv("cable.done", "1");
    c.raw.close();
    say(kHandsOff, T("PLUG THE CABLE BACK IN", "ВОТКНИТЕ КАБЕЛЬ ОБРАТНО"), T("Count to three first. Same USB port of the PC.",
        "Сначала сосчитайте до трёх. В тот же USB-порт ПК."));
    const int64_t tu = b >= 0 ? waitBtn(c, m, static_cast<uint16_t>(2u << (2 * b)), 2500) : 0;
    kv("cable.button_without_cable", "%s", b < 0 ? "not tested" : tu ? fmt("released %.0f ms after the port was lost", qpcToMs(tu - tOut)).c_str()
                                                                    : "no release seen in 2.5 s");
    bool back = false;
    std::string err;
    while (!back && qpcToMs(qpcNow() - tOut) < 60000 && !g_stop.load()) {
        back = c.raw.open(err);
        if (!back) waitMs(c, 100);
    }
    if (!back) {
        kv("cable.back", "0 (%s) - the COM number may have changed", err.c_str());
        info("%s", T("The port did not come back. If a mouse button seems stuck, replug the device completely.",
            "Порт не вернулся. Если кнопка мыши залипла, переподключите устройство целиком."));
        return;
    }
    const int64_t tIn = qpcNow();
    kv("cable.back", "1, port was away %.0f ms", qpcToMs(tIn - tOut));
    if (c.answers) {
        std::string a, boot;
        while (qpcToMs(qpcNow() - tIn) < 8000 && !g_stop.load() && !hasAnswer(a)) {
            a = c.raw.ask("km.version()", 200);
            if (!hasAnswer(a)) boot += a;
        }
        kv("cable.first_answer_after_ms", "%.0f", hasAnswer(a) ? qpcToMs(qpcNow() - tIn) : -1);
        if (!boot.empty()) line("printed before the answer: \"" + esc(boot, 400) + "\"");
        kv("cable.state_after", "%s", stateLine(c, n).c_str());
    }
    letGo(c);
    sayHandsOff(T("Checking movement after the cable", "Проверяем движение после кабеля"));
    waitMs(c, 1500);
    if (c.injDev >= 0) kv("cable.moves_again", "%d", probeOnce(c) >= 0 ? 1 : 0);
}

#ifdef FERRUM_FULL
#include "../ferrum_way/ferrum_test/ferrum_stages.h"
#endif

// ---- the whole run ----------------------------------------------------------------------------------------------------
void runTalk(Ctx& c) {
    stagePort(c);
    info(c.answers ? T("[+] The device answers.", "[+] Устройство отвечает.")
                   : T("[-] No answer to km.version(). Trying blind in the window.", "[-] На km.version() ответа нет. Попробуем вслепую в окне."));
    stageDialog(c);
    stageLatency(c);
#ifdef FERRUM_FULL
    stageScaleFormat(c);
#endif
}
void runLive(Ctx& c) {
    if (stageFind(c)) {
#ifdef FERRUM_FULL
        runFerrum(c);
        return;
#endif
        stageSteps(c);
        stageRates(c);
        stageButtons(c);
        stageSilence(c);
        stageTransport(c);
        stageHand(c);
        stageCable(c);
    } else {
        line("The device does not move the cursor on this PC: moves, buttons and locks were not tested");
    }
}
void finish(Ctx& c) {
    letGo(c);
    c.raw.close();
    stage("end");
    kv("end.stopped_by_user", "%d", g_stop.load() ? 1 : 0);
    kv("end.time_limit", "%d", nowMs() > kLimitMs ? 1 : 0);
    kv("end.seconds", "%.0f", nowMs() / 1000);
#ifdef FERRUM_FULL
    stageSummary();
#endif
}

// ---- console ----------------------------------------------------------------------------------------------------------
std::string readLine(const char* prompt) {
    std::printf("%s", prompt);
    std::fflush(stdout);
    wchar_t b[512];
    DWORD n = 0;
    std::string s;
    if (ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), b, 511, &n, nullptr)) {
        s = narrow(std::wstring(b, n));
    } else {
        char a[512];
        if (std::fgets(a, sizeof a, stdin)) s = a;
    }
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

// "service, enumerator" of a COM port: which driver runs it. No serial numbers.
std::string portDriver(const std::string& port) {
    HMODULE lib = LoadLibraryA("setupapi.dll");
    std::string out = "?";
    if (!lib) return out;
    auto sym = [&](const char* n) { return reinterpret_cast<void*>(GetProcAddress(lib, n)); };
    const auto getDevs = reinterpret_cast<HDEVINFO(WINAPI*)(const GUID*, PCSTR, HWND, DWORD)>(sym("SetupDiGetClassDevsA"));
    const auto next = reinterpret_cast<BOOL(WINAPI*)(HDEVINFO, DWORD, PSP_DEVINFO_DATA)>(sym("SetupDiEnumDeviceInfo"));
    const auto prop = reinterpret_cast<BOOL(WINAPI*)(HDEVINFO, PSP_DEVINFO_DATA, DWORD, PDWORD, PBYTE, DWORD, PDWORD)>(
        sym("SetupDiGetDeviceRegistryPropertyA"));
    const auto destroy = reinterpret_cast<BOOL(WINAPI*)(HDEVINFO)>(sym("SetupDiDestroyDeviceInfoList"));
    const GUID ports = {0x4D36E978, 0xE325, 0x11CE, {0xBF, 0xC1, 0x08, 0x00, 0x2B, 0xE1, 0x03, 0x18}};
    if (getDevs && next && prop && destroy) {
        HDEVINFO set = getDevs(&ports, nullptr, nullptr, DIGCF_PRESENT);
        SP_DEVINFO_DATA d{};
        d.cbSize = sizeof d;
        for (DWORD k = 0; set != INVALID_HANDLE_VALUE && next(set, k, &d); ++k) {
            auto text = [&](DWORD p) {
                char b[256] = {};
                prop(set, &d, p, nullptr, reinterpret_cast<BYTE*>(b), sizeof b - 1, nullptr);
                return std::string(b);
            };
            const std::string name = text(SPDRP_FRIENDLYNAME);
            if (name.find("(" + port + ")") == std::string::npos) continue;
            out = "'" + name + "', driver " + text(SPDRP_SERVICE) + ", bus " + text(SPDRP_ENUMERATOR_NAME);
        }
        if (set != INVALID_HANDLE_VALUE) destroy(set);
    }
    FreeLibrary(lib);
    return out;
}

std::vector<std::pair<uint32_t, bool>> triesFor(const PortInfo& i) {
    std::vector<std::pair<uint32_t, bool>> t;
    if (i.nativeUsb) return {{115200, true}};
    std::vector<uint32_t> b = i.bauds;
    for (uint32_t v : {115200u, 4000000u, 921600u, 3000000u, 1000000u, 2000000u, 460800u, 9600u})
        if (std::find(b.begin(), b.end(), v) == b.end()) b.push_back(v);
    if (kFull && i.vid != 0x10C4) std::stable_partition(b.begin(), b.end(), [](uint32_t v) { return v == 3000000; });  // the port of Ferrum App
    for (uint32_t v : b) t.push_back({v, false});
    if (!i.linesOff)
        for (uint32_t v : {115200u, 9600u, 921600u}) t.push_back({v, true});
    return t;
}

bool openReport() {
    char exe[MAX_PATH] = {}, tmp[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH - 1);
    std::string dir = exe;
    dir.resize(dir.find_last_of("\\/") + 1);
    char name[64];
    const std::time_t t = std::time(nullptr);
    std::strftime(name, sizeof name, kFull ? "ferrum_report_%Y%m%d_%H%M%S.txt" : "km_report_%Y%m%d_%H%M%S.txt", std::localtime(&t));
    g_repPath = dir + name;
    g_rep = std::fopen(g_repPath.c_str(), "wb");
    if (!g_rep && GetTempPathA(MAX_PATH - 1, tmp)) {
        g_repPath = std::string(tmp) + name;
        g_rep = std::fopen(g_repPath.c_str(), "wb");
    }
#ifdef FERRUM_FULL
    std::string dat = g_repPath;
    dat.replace(dat.rfind("ferrum_report_"), 14, "ferrum_data_");
    g_dat = std::fopen(dat.c_str(), "wb");
#endif
    return g_rep != nullptr;
}

BOOL WINAPI onConsole(DWORD) {
    g_stop = true;  // the main thread releases buttons and locks; Windows gives us up to 5 s
    for (int i = 0; i < 40 && !g_done.load(); ++i) Sleep(100);
    return FALSE;
}

// The window and the click that starts the test. false - nobody clicked.
bool startWindow(std::thread& ui) {
    ui = std::thread(uiThread);
    while (!g_uiReady.load()) Sleep(10);
    say(kHandsOff, T("CLICK HERE TO START", "КЛИКНИТЕ СЮДА, ЧТОБЫ НАЧАТЬ"),
        T("The device will move the cursor and click, only inside this window.\nFollow the big text. Esc stops the test.",
            "Устройство будет двигать курсор и нажимать кнопки, только в этом окне.\nДелайте то, что написано крупно. Esc прерывает тест."));
    const double w0 = nowMs();
    while (!(g_clicked.load() && foreground()) && !g_stop.load() && nowMs() - w0 < 300000) Sleep(20);
    g_t0 += msToQpc(nowMs() - w0);  // waiting for the click does not count
    if (!g_clicked.load()) line("The window was not clicked");
    return g_clicked.load() && !g_stop.load();
}

// --demo: what the emulated device sends becomes real Windows input.
void sendReal(int dx, int dy, int wheel, uint16_t f) {
    static const DWORD flag[6] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEDOWN,
        MOUSEEVENTF_MIDDLEUP};
    auto put = [](LONG x, LONG y, DWORD data, DWORD fl) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dx = x;
        in.mi.dy = y;
        in.mi.mouseData = data;
        in.mi.dwFlags = fl;
        SendInput(1, &in, sizeof in);
    };
    if (dx || dy) put(dx, dy, 0, MOUSEEVENTF_MOVE);
    if (wheel) put(0, 0, static_cast<DWORD>(wheel), MOUSEEVENTF_WHEEL);
    for (int i = 0; i < 10; ++i)
        if (f & (1u << i)) i < 6 ? put(0, 0, 0, flag[i]) : put(0, 0, i < 8 ? XBUTTON1 : XBUTTON2, i % 2 ? MOUSEEVENTF_XUP : MOUSEEVENTF_XDOWN);
}

// ---- selftest: the same run on emulated devices -----------------------------------------------------------------------
int g_bad = 0, g_checks = 0;
void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) ++g_bad;
    if (!ok) std::printf("  [-] %s\n", what.c_str());
}
bool starts(const std::string& k, const char* v) { return get(k).rfind(v, 0) == 0; }

void selftest(const std::string& kind) {
    std::printf("%s\n", kind.c_str());
    g_kv.clear();
    {
        std::lock_guard<std::mutex> g(g_evM);
        g_ev.clear();
        g_devNames.clear();
    }
    g_t0 = qpcNow();
    g_hand = kHandsOff;
    const int dMouse = devIndex("VID_EMU&PID_DEVICE"), dHand = devIndex("VID_EMU&PID_HAND");
    std::unique_ptr<EmuPort> emu;
    std::unique_ptr<BoardEmu> board;
    IPort* port = nullptr;
    const bool demo = kind == "demo", away = kind == "away";  // the mouse cable is in another PC
    const bool full = kFull && (kind.rfind("ferrum", 0) == 0 || demo);
    if (away || demo || kind.rfind("ferrum", 0) == 0 || kind == "legacy" || kind == "makcu") {
        EmuPort::Config k;
        k.scaleResetsCarry = kind == "ferrum_carry";
        k.oldApp = kind == "ferrum_old";
        if (kind == "ferrum_delays") k.scaleLagMs = 3;
        k.kind = away || demo || kind.rfind("ferrum", 0) == 0 ? EmuPort::Kind::Ferrum : kind == "legacy" ? EmuPort::Kind::FerrumLegacy : EmuPort::Kind::Makcu;
        k.mouseReported = demo;
        emu.reset(new EmuPort(k));
        port = emu.get();
    } else {
        BoardEmu::Config k;
        k.firmware = kind == "board";
        if (kind == "kmbox") {  // MicroPython-like prompt on a real UART
            k.nativeUsb = false;
            k.needDtr = false;
            k.echo = k.prompt = k.locks = true;
            k.version = "kmbox: 2.0.0 Aug 31 2020 21:49:51";
            k.unknown = "AttributeError: 'module' object has no attribute";
        }
        if (kind == "silent") k.version.clear();
        board.reset(new BoardEmu(k));
        port = board.get();
    }
    std::atomic<bool> run{true};
    std::thread world([&] {  // the emulated PC input and the emulated hand
        int64_t x = 0, y = 0, w = 0;
        uint8_t btn = 0, handBtn = 0;
        std::deque<Ev> lateInj, lateHand;  // "ferrum_delays": 7 ms for the injection, 1 ms for the hand
        int64_t injX = 0, injY = 0;
        double phase = 0;
        for (uint64_t tick = 0; run.load(); ++tick) {
            const int hand = demo && !full ? 0 : g_hand.load();  // in the short demo the hand is real
            const int hx = hand == kHandMove ? static_cast<int>(std::lround(6 * std::cos(phase))) : 0;
            const int hy = hand == kHandMove ? static_cast<int>(std::lround(6 * std::sin(phase))) : 0;
            phase += 0.02;
            const uint8_t hb = hand == kHandClick && tick % 400 < 80 ? 1 : 0;
            int64_t nx, ny, nw;
            uint8_t nb;
            if (emu) {
                if (hx || hy) emu->physMove(hx, hy);
                if (hb != handBtn) emu->physButtons(hb);
                const auto o = emu->output();
                nx = o.injX + o.physX, ny = o.injY + o.physY, nw = o.injWheel + o.physWheel, nb = o.buttons;
                if (kind == "ferrum_delays") {
                    const int ix = static_cast<int>(o.injX - injX), iy = static_cast<int>(o.injY - injY);
                    const int px = static_cast<int>(nx - x) - ix, py = static_cast<int>(ny - y) - iy;
                    const int64_t now = qpcNow();
                    if (ix || iy) lateInj.push_back({now + msToQpc(7), dMouse, ix, iy, 0, 0});
                    if (px || py) lateHand.push_back({now + msToQpc(1), dMouse, px, py, 0, 0});
                    injX = o.injX, injY = o.injY, x = nx, y = ny;
                    for (std::deque<Ev>* q : {&lateHand, &lateInj})
                        for (; !q->empty() && q->front().t <= now; q->pop_front()) pushEv({now, dMouse, q->front().dx, q->front().dy, 0, 0});
                }
            } else {
                if (hx || hy) pushEv({qpcNow(), dHand, hx, hy, 0, 0});
                const auto o = board->result();
                nx = o.x, ny = o.y, nw = o.wheel, nb = o.buttons;
            }
            handBtn = hb;
            uint16_t f = 0;
            for (int b = 0; b < 5; ++b)
                if ((nb ^ btn) & (1u << b)) f = static_cast<uint16_t>(f | ((nb & (1u << b) ? 1u : 2u) << (2 * b)));
            if (demo) {
                if (nx != x || ny != y || nw != w || f) sendReal(static_cast<int>(nx - x), static_cast<int>(ny - y), static_cast<int>(nw - w) * 120, f);
            } else if (!away && (nx != x || ny != y || nw != w || f))
                pushEv({qpcNow(), dMouse, static_cast<int>(nx - x), static_cast<int>(ny - y), static_cast<int>(nw - w) * 120, f});
            x = nx, y = ny, w = nw, btn = nb;
            const int64_t t = qpcNow();
            while (qpcToMs(qpcNow() - t) < 0.5) Sleep(0);
        }
    });
    Ctx c;
    c.raw.make = [port](uint32_t, bool) { return std::unique_ptr<IPort>(new BorrowPort(*port)); };
    c.openTx = [port](Transport& tx, std::string& err) {
        Options o;
        o.allowSilent = true;
        return tx.open(std::unique_ptr<IPort>(new BorrowPort(*port)), err, o);
    };
    c.unplug = [&] { emu ? emu->dropConnection(5) : board->dropPort(5); };
    c.tries = {{115200, false}};
    runTalk(c);
    std::thread ui;
    if (!demo || startWindow(ui)) runLive(c);
    finish(c);
    g_done = demo;
    if (ui.joinable()) ui.join();
    run = false;
    world.join();
#ifdef FERRUM_FULL
    if (full) {
        const bool old = kind == "ferrum_old";
        auto after = [&](const std::string& k, const char* word) {  // the number after a word
            const std::string v = get(k);
            const size_t p = v.find(word);
            return p == std::string::npos ? 1e9 : std::atof(v.c_str() + p + std::strlen(word));
        };
        auto nearTo = [&](const std::string& k, const char* word, double want, double tol) {
            check(std::fabs(after(k, word) - want) <= tol, k + ": " + get(k));
        };
        for (const char* q : {"rate1000", "transport", "load_long"}) check(get(std::string(q) + ".path_missing") == "0,0", std::string(q) + ": " + get(std::string(q) + ".path"));
        for (const char* q : {"tail.300ms.1", "tail.3000ms.5"}) check(get(std::string(q) + ".path_missing") == "0,0", std::string(q) + ": " + get(std::string(q) + ".path"));
        check(starts("scale.supported", old ? "0" : "1"), "scale found: " + get("scale.supported"));
        check(starts("load_long.mouse_lost", "no"), "load_long: " + get("load_long.mouse_lost"));
        if (old) {
            check(starts("scale.km_axes_works", "0") && (!g_extra || get("proxy.window80").rfind("fetch gives nothing", 0) == 0) && starts("monitor.output", "nothing"), "old app");
        } else {
            for (const auto& v : {std::make_pair("75", 75.0), {"50", 50}, {"33", 33}, {"25", 25}, {"10", 10}, {"5", 5}, {"0", 0}, {"150", 150}, {"200", 200}})
                for (const char* d : {"x+ ", "x- ", "y+ ", "y- "}) nearTo(std::string("scale.") + v.first, d, v.second, demo ? 5 : 2.5);
            nearTo("scale.right50_rest100", "x+ ", 50, 4), nearTo("scale.right50_rest100", "x- ", 100, 4);
            nearTo("scale.left25_down0_rest100", "x- ", 25, 4), nearTo("scale.left25_down0_rest100", "y+ ", 0, 1), nearTo("scale.left25_down0_rest100", "y- ", 100, 4);
            for (const char* q : {"live.period200", "live.period40", "live.period16", "live.period8", "live.ramp", "against.against30_with100",
                     "against.against50_with150"})
                nearTo(q, "model error ", 0, 12);
            for (const char* q : {"live.period40", "live.period8", "live.ramp"}) nearTo(q, "drift ", 0, 12);
            check(get("live.period8").find(kind == "ferrum_carry" ? "dropped" : "kept") != std::string::npos, "fraction rule: " + get("live.period8"));
            nearTo("against.against30_with100", "against ", 30, 4), nearTo("against.against30_with100", "with ", 100, 4);
            nearTo("load_hand.model", "error ", 0, 15);
            nearTo("monitor.output_vs_windows", "error ", 0, 12);
            nearTo("monitor.catch_xy_vs_windows", "difference ", 0, 40);
            if (g_extra) nearTo("proxy.window80", "late ", 0, 2);
            if (g_extra) check(after("proxy.invert_x", "error ") * 5 < after("proxy.invert_x", "hand, "), "invert: " + get("proxy.invert_x"));
            nearTo("load_hand.path_missing", "", 0, 40);
            if (g_extra) check(get("proxy.inject.path_missing") == "0,0", "proxy inject: " + get("proxy.inject.path"));
            if (g_extra) check(starts("proxy.moves_after_stop", "1"), "after the proxy");
            if (!demo) {  // the analysis finds the delays the emulator has
                const bool d = kind == "ferrum_delays";
                nearTo("scale.hand_delay_ms", "", d ? 1 : 0, 0.8);
                nearTo("tail.3000ms.5.delay_ms", "", d ? 7 : 0, 0.8);
                nearTo("live.ramp", "lag ", d ? 3 : 0, 1);
                nearTo("live.period16", "lag ", d ? 3 : 0, 1);
                nearTo("against.against30_with100", "injection delay ", d ? 7 : 0, 1);
                nearTo("load_hand.model", "injection delay ", d ? 7 : 0, 1.5);
            }
            if (g_extra) check(get("persist.after_port_closed").find("(0.5, 0.5)") != std::string::npos, "persist: " + get("persist.after_port_closed"));
        }
        bool clean = !emu->proxyWindow() && !emu->buttonLocks() && !emu->swButtons() && !emu->axesCb();
        for (int a = 0; a < 2; ++a)
            for (int d = 0; d < 2; ++d) clean = clean && !emu->axisLocked(a, d) && emu->scale(a, d) == 1.0;
        check(clean, "device left clean");
        if (g_extra) check(starts("cable.back", "1"), "cable: " + get("cable.back"));
        check(get("end.stopped_by_user") == "0" && get("end.time_limit") == "0", "ran to the end");
        return;
    }
#endif
    if (demo) {
        check(starts("find.device_mouse", "software"), "the emulated mouse was found");
        for (const char* r : {"rate125", "rate250", "rate500", "rate1000", "transport"})
            check(get(std::string(r) + ".path_missing") == "0,0", std::string(r) + ": " + get(std::string(r) + ".path"));
        for (const char* b : kBtn) check(get(std::string("button.") + b + ".1").rfind("down -1", 0) != 0 && !get(std::string("button.") + b + ".1").empty(), std::string("button ") + b);
        return;
    }

    if (away) {
        const auto o = emu->output();
        check(c.answers && starts("find.moves_cursor_here", "0"), "nothing moves here");
        check(o.injX == 0 && o.moveCmds < 20 && !o.clicks[0] && get("button.left.1").empty() && get("rate125.path").empty(),
            "no clicks and no long moves on the other PC");
        return;
    }
    const bool silent = kind == "silent";
    check(c.answers == !silent, "answers");
    check(starts("find.moves_cursor_here", "1"), "cursor found");
    check(starts("find.hand_goes_through_device", emu ? "1" : "0"), "hand path: " + get("find.hand_goes_through_device"));
    check(starts("step.x+100", "asked 100,0 got 100,0"), "step 100: " + get("step.x+100"));
    check(starts("step.burst20x5", "asked 100,0 got 100,0"), "burst: " + get("step.burst20x5"));
    check(get("step.wheel+1").find("wheel 120") != std::string::npos, "wheel: " + get("step.wheel+1"));
    const bool clips = kind == "kmbox" || silent;  // a sketch with plain Mouse.move cuts long steps: the tool has to show it
    check(starts("step.x+1000", clips ? "asked 1000,0 got 127,0" : "asked 1000,0 got 1000,0"), "step 1000: " + get("step.x+1000"));
    for (const char* r : {"rate125", "rate250", "rate500"}) check(get(std::string(r) + ".path_missing") == "0,0", std::string(r) + ": " + get(std::string(r) + ".path"));
    if (kind != "kmbox") check(get("rate1000.path_missing") == "0,0", "rate1000: " + get("rate1000.path"));  // 115200 cannot carry it
    for (const char* b : kBtn) check(get(std::string("button.") + b + ".1").find("-1.00") == std::string::npos && !get(std::string("button.") + b + ".1").empty(), std::string("button ") + b + ": " + get(std::string("button.") + b + ".1"));
    check(starts("silence.port_open", kind == "board" ? "released" : "still"), "silence: " + get("silence.port_open"));
    check(starts("transport.open", "ok"), "transport: " + get("transport.open"));
    check(get("transport.path_missing") == "0,0", "transport path: " + get("transport.path"));
    if (emu) {
        check(get("hand.lock_x.windows").rfind("x+ 0 x- 0 y+ ", 0) == 0, "lock x: " + get("hand.lock_x.windows"));
        check(!starts("hand.clicks_free", "windows saw 0"), "clicks free: " + get("hand.clicks_free"));
        check(starts("hand.clicks_locked", "windows saw 0"), "clicks locked: " + get("hand.clicks_locked"));
        check((get("hand.free.km_axes").find(" 0 lines") == std::string::npos) == (kind == "ferrum"), "axes: " + get("hand.free.km_axes"));
        check(!emu->axisLocked(0, 0) && !emu->axisLocked(0, 1) && !emu->buttonLocks() && !emu->swButtons(), "device left clean");
    } else {
        check(!board->result().buttons && !board->locked(0), "device left clean");
    }
    check(starts("cable.done", "1") && starts("cable.back", "1") && starts("cable.moves_again", "1"), "cable: " + get("cable.back"));
    check(get("end.stopped_by_user") == "0" && get("end.time_limit") == "0", "ran to the end");
}

// Windows 11 ignores timeBeginPeriod(1) in a process without a visible window: every 1 ms wait becomes 15.6 ms.
void keepTimerExact() {
    struct {
        ULONG version, control, state;
    } p{1, 4, 0};  // PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION off
    using Fn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    if (const auto f = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation"))))
        f(GetCurrentProcess(), 4, &p, sizeof p);
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    g_ru = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
    std::string want, emuKind;
    bool portOnly = false, yes = false, self = false, demo = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--portonly") portOnly = true;
        else if (a == "--yes") yes = true;
        else if (a == "--port" && i + 1 < argc) want = argv[++i];
        else if (a == "--lang" && i + 1 < argc) g_ru = std::string(argv[++i]) == "ru";
        else if (a == "--demo") demo = true;
#ifdef FERRUM_FULL
        else if (a == "--extra") g_extra = true;
#endif
        else if (a == "--full-length") g_scale = 0.999;  // selftest as long as the real run
        else if (a == "--selftest") {
            self = true;
            if (i + 1 < argc) emuKind = argv[++i];
        } else {
            std::printf("unknown key %s, see README.md\n", a.c_str());
            return 2;
        }
    }
    timeBeginPeriod(1);
    keepTimerExact();
    g_t0 = qpcNow();
    if (demo) {
        if (!openReport()) return 1;
        SetConsoleCtrlHandler(onConsole, TRUE);
        g_scale = 0.5;
        selftest("demo");
        std::printf("%d checks, %d errors. Report: %s\n", g_checks, g_bad, g_repPath.c_str());
        std::fclose(g_rep);
        return g_bad ? 1 : 0;
    }
    if (self) {
        g_headless = true;
        if (g_scale == 1.0) g_scale = 0.3;
        if (!openReport()) return 1;
#ifdef FERRUM_FULL
        for (const char* k : {"ferrum", "ferrum_carry", "ferrum_delays", "ferrum_old", "away"})
#else
        for (const char* k : {"ferrum", "legacy", "makcu", "board", "kmbox", "silent", "away"})
#endif
            if (emuKind.empty() || emuKind == k) selftest(k);
        std::printf("%d checks, %d errors. Report: %s\n", g_checks, g_bad, g_repPath.c_str());
        std::fclose(g_rep);
        return g_bad ? 1 : 0;
    }

    info(kFull ? "ferrum test, version %s\n" : "km field test, version %s\n", kToolVersion);
    if (kFull)
        info("%s", T("Checks what Ferrum can do with your real mouse and how fast it is. About 8 minutes, never more than 20.\n"
                     "It saves no settings in Ferrum and sends nothing to the internet. The result is two text files,\n"
                     "you can read them before you send them: answers of Ferrum, timings, movement of the mouse, its USB model number.\n\n"
                     "Before you start:\n"
                     "  1. Start Ferrum App and leave it open. Close games and other programs that use Ferrum.\n"
                     "  2. Plug BOTH USB cables of Ferrum into THIS PC and your mouse into Ferrum.\n"
                     "  3. Below choose the COM port that Ferrum App made (not the CP210x one).\n",
            "Проверяет, что Ferrum умеет делать с настоящей мышью и как быстро. Около 8 минут, никогда не дольше 20.\n"
            "Настройки в Ferrum не сохраняет, в интернет ничего не отправляет. Итог - два текстовых файла,\n"
            "их можно прочитать до отправки: ответы Ferrum, задержки, движение мыши, номер её модели (USB).\n\n"
            "Перед началом:\n"
            "  1. Запустите Ferrum App и не закрывайте. Закройте игры и другие программы, которые работают с Ferrum.\n"
            "  2. Воткните ОБА USB-кабеля Ferrum в ЭТОТ ПК, а свою мышь - в Ferrum.\n"
            "  3. Ниже выберите COM-порт, который создала Ferrum App (не CP210x).\n"));
    else info("%s", T("Checks how your device moves the mouse and answers over its COM port. About 5 minutes.\n"
                 "It saves no settings in the device and sends nothing to the internet. The result is one text file,\n"
                 "you can read it before you send it: port type, answers of the device, timings, USB model numbers of mice.\n\n"
                 "Before you start:\n"
                 "  1. Close games and every program that uses the device (Ferrum App may stay open if it makes the COM port).\n"
                 "  2. Plug BOTH USB cables of the device into THIS PC and your mouse into the device.\n"
                 "     Arduino / Pico / ESP32: one cable, your mouse stays in the PC.\n",
        "Проверяет, как ваше устройство двигает мышь и отвечает через COM-порт. Около 5 минут.\n"
        "Настройки в устройстве не сохраняет, в интернет ничего не отправляет. Итог - один текстовый файл,\n"
        "его можно прочитать до отправки: тип порта, ответы устройства, задержки, номера моделей мышей (USB).\n\n"
        "Перед началом:\n"
        "  1. Закройте игры и все программы, которые работают с устройством (Ferrum App можно оставить, если порт создаёт она).\n"
        "  2. Воткните ОБА USB-кабеля устройства в ЭТОТ ПК, а свою мышь - в устройство.\n"
        "     Arduino / Pico / ESP32: кабель один, мышь остаётся в ПК.\n"));

    const std::vector<PortInfo> ports = listPorts();
    if (ports.empty()) {
        info("%s", T("[-] No COM ports found. Check the cable and the driver.\n    KMBox Net has no COM port, this test is not for it.",
            "[-] COM-портов нет. Проверьте кабель и драйвер.\n    У KMBox Net COM-порта нет, этот тест не для него."));
        if (!yes) readLine(T("Press Enter", "Нажмите Enter"));
        return 1;
    }
    int pick = -1, known = 0;
    for (size_t i = 0; i < ports.size(); ++i) {
        const PortInfo& p = ports[i];
        std::printf("  %zu) %-6s %s\n", i + 1, p.port.c_str(), p.known ? p.name.c_str() : p.vid ? fmt("USB %04X:%04X", p.vid, p.pid).c_str() : T("not USB", "не USB"));
        if (want.empty() ? p.known : _stricmp(p.port.c_str(), want.c_str()) == 0) {
            if (pick < 0) pick = static_cast<int>(i);
            ++known;
        }
    }
    std::string model;
    if (want.empty() && !yes) {
        const std::string s = readLine(known == 1 ? fmt(T("Number of the device's port [Enter = %d]: ", "Номер порта устройства [Enter = %d]: "), pick + 1).c_str()
                                                  : T("Number of the device's port: ", "Номер порта устройства: "));
        if (!s.empty()) pick = std::atoi(s.c_str()) - 1;
        else if (known != 1) pick = -1;
    }
    if (pick < 0 || pick >= static_cast<int>(ports.size())) {
        info("%s", T("[-] No such port", "[-] Такого порта нет"));
        if (!yes) readLine(T("Press Enter", "Нажмите Enter"));
        return 1;
    }
    if (!yes && kFull) model = readLine(T("Ferrum App version, and is Mouse Output Humanization on: ", "Версия Ferrum App и включена ли Mouse Output Humanization: "));
    else if (!yes) model = readLine(T("Device model and firmware, in your own words: ", "Модель устройства и прошивка, своими словами: "));
    if (!openReport()) {
        info("%s", T("[-] Cannot create the report file", "[-] Не удалось создать файл отчёта"));
        return 1;
    }
    SetConsoleCtrlHandler(onConsole, TRUE);
    Ctx c;
    c.info = ports[static_cast<size_t>(pick)];
    const PortInfo pi = c.info;
    c.tries = triesFor(pi);
    c.raw.make = [pi](uint32_t b, bool l) { return std::unique_ptr<IPort>(new SerialPort(pi.port, b, l, pi.nativeUsb)); };
    c.openTx = [&c, pi](Transport& tx, std::string& err) {
        Options o;
        o.allowSilent = true;
        o.lines = c.raw.lines ? 1 : 0;
        return tx.open(pi.port, c.raw.baud, err, o);
    };
    g_t0 = qpcNow();
    line(kFull ? "ferrum test report" : "km field test report");
    kv("tool.version", "%s, built %s", kToolVersion, __DATE__);
    kv("device.said_by_owner", "%s", model.c_str());
    {
        using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
        OSVERSIONINFOW v{};
        v.dwOSVersionInfoSize = sizeof v;
        if (const auto f = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion")))) f(&v);
        kv("pc.windows", "%lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    }
    kv("port.usb", "%04X:%04X (%s)", pi.vid, pi.pid, pi.known ? pi.name.c_str() : "unknown to us");
    kv("port.windows", "%s", portDriver(pi.port).c_str());
    info("%s", T("\nTalking to the device, about 20 seconds...", "\nРазговариваем с устройством, около 20 секунд..."));
    runTalk(c);
    const bool notApp = kFull && c.answers && get("port.version_raw").find("Ferrum") == std::string::npos;
    if (notApp)
        info("%s", T("[-] This is not the port of Ferrum App: the answer is not 'kmbox: Ferrum'. On the direct port half of the commands do not exist.\n"
                     "    Start Ferrum App and run the test again on the port it creates. If there is no other port, tell us, and send this file anyway.",
            "[-] Это не порт Ferrum App: ответ не 'kmbox: Ferrum'. На прямом порту половины команд нет.\n"
            "    Запустите Ferrum App и повторите тест на порту, который она создаёт. Если другого порта нет, скажите нам и всё равно пришлите файл."));
    const bool noPort = !g_kv["port.open_error"].empty() && !c.answers;
    if (noPort) {
        info(T("[-] Cannot open %s: another program uses it. Close it and run the test again.", "[-] %s не открывается: порт занят другой программой. Закройте её и запустите тест снова."),
            pi.port.c_str());
    } else if (!portOnly && !notApp && !g_stop.load()) {
        std::thread ui;
        if (startWindow(ui)) runLive(c);
        finish(c);
        g_done = true;
        ui.join();
    }
    if (!g_done.load()) finish(c);
    g_done = true;
    if (!yes) {
        const std::string note = readLine(T("\nDid you notice anything odd? Write it here or press Enter: ", "\nЗаметили что-то странное? Напишите или нажмите Enter: "));
        kv("owner.note", "%s", note.c_str());
    }
    std::fclose(g_rep);
#ifdef FERRUM_FULL
    if (g_dat) std::fclose(g_dat);
    info("%s", T("\nSend also the file ferrum_data_... with the same time in its name.", "\nПришлите и файл ferrum_data_... с тем же временем в имени."));
#endif
    info(T("\nDone. Please send this file:\n  %s", "\nГотово. Пришлите этот файл:\n  %s"), g_repPath.c_str());
    if (!yes) readLine(T("Press Enter to close", "Нажмите Enter, чтобы закрыть"));
    return 0;
}
