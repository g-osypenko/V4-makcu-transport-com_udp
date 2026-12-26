// pad_test.cpp - живые тесты геймпада на medius 3.6.0 (протокол 12, native). Окно, старт по клику, Esc - выход.
//   g++ -std=c++17 -O2 -Wall -Wextra pad_test.cpp -lgdi32 -lwinmm -static -o pad_test.exe
//   pad_test.exe --inject [COM5]   геймпад лежит, руки убрать (~65 с): стики, триггеры, кнопки, задержка, темп, отпускание
//   pad_test.exe --both [COM5]     темп, задержка и отпускание без рук (~50 с), затем тест с рукой
//   pad_test.exe --soak МИН [--rate 1000] [COM5]   долгий прогон без руки: круг правым стиком NOW + RT/RB + чтение CATCH
//   pad_test.exe --aim [COM5]      все контролы сразу (без рук, ~20 с), BACK/START/LS/RS рукой, помощь в наводке вслепую (~3.5 мин)
//   pad_test.exe --hand [COM5]     рука (~75 с): чтение CATCH против Windows, LOCK, сложение с рукой
// Мера "Windows" - XInputGetState. У medius +y = вниз, у XInput +y = вверх: ось Y переворачивается при записи.
// Пока открыт Steam, тест не начинается: раскладка рабочего стола превращает стик и кнопки в мышь и клавиши.
#include "medius_native.h"
#include <mmsystem.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
using namespace mn;

struct XPad { WORD b; BYTE lt, rt; SHORT lx, ly, rx, ry; };
struct XState { DWORD packet; XPad g; };
typedef DWORD(WINAPI* XGet)(DWORD, XState*);
struct S { int64_t t; int v[6]; unsigned b; };   // v: lx ly rx ry (вниз +) lt rt

static Link L;
static std::mutex gm, tm;
static std::vector<S> W, N;                      // Windows и CATCH
static std::atomic<int> slot{-1};
static std::atomic<bool> quit{false}, clicked{false}, done{false};
static std::wstring hint = L"", sub = L"";
static std::vector<std::wstring> lines;
static HWND wnd;
static std::atomic<bool> aimOn{false}, aimIn{false}; static std::atomic<int> aimX{0}, aimY{0};   // сцена наводки: цель относительно прицела, px
static std::atomic<uint64_t> padPk{0}; static uint64_t evLost = 0; static int evSeq = -1;

static std::wstring wide(const char* s) { int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0); std::wstring w(size_t(n), 0); MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n); w.pop_back(); return w; }
static void out(const char* f, ...) { char b[700]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("%s\n", b);
    std::lock_guard<std::mutex> g(tm); lines.push_back(wide(b)); if (lines.size() > 17) lines.erase(lines.begin()); }
static void say(const char* h, const char* s = "") { std::lock_guard<std::mutex> g(tm); hint = wide(h); sub = wide(s); }
static void wait(int ms) { const int64_t t = qpc(); while (!quit && ticksToMs(qpc() - t) < ms) Sleep(1); }
static void waitUntil(int64_t t) { while (qpc() < t && !quit) { if (ticksToMs(t - qpc()) > 3) Sleep(1); else YieldProcessor(); } }
static int64_t msTicks(double ms) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return int64_t(ms * double(q.QuadPart) / 1000.0); }
static bool running(const wchar_t* n) { HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); PROCESSENTRY32W e{}; e.dwSize = sizeof e; bool r = false;
    for (BOOL k = Process32FirstW(s, &e); k; k = Process32NextW(s, &e)) r = r || !_wcsicmp(e.szExeFile, n);
    CloseHandle(s); return r; }

static void xthread() {
    HMODULE d = LoadLibraryA("xinput1_4.dll"); if (!d) return;
    XGet get = reinterpret_cast<XGet>(reinterpret_cast<void*>(GetProcAddress(d, "XInputGetState")));
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    DWORD last = 0; int64_t scan = 0;
    while (!quit) {
        XState x{};
        if (slot < 0) { if (ticksToMs(qpc() - scan) < 500) { Sleep(20); continue; } scan = qpc();
            for (DWORD i = 0; i < 4 && slot < 0; ++i) if (!get(i, &x)) { slot = int(i); last = x.packet - 1; }
            continue; }
        if (get(DWORD(slot.load()), &x)) { slot = -1; continue; }
        const int64_t t = qpc();
        if (x.packet != last) { last = x.packet; const XPad& g = x.g;
            std::lock_guard<std::mutex> k(gm); W.push_back({t, {g.lx, -int(g.ly), g.rx, -int(g.ry), g.lt, g.rt}, g.b}); }
        for (int i = 0; i < 40; ++i) YieldProcessor();
    }
}
static void onEvent(uint8_t ty, uint8_t sq, const uint8_t* p, size_t n, int64_t at) {
    if (ty == T_TRAFFIC_EVENT && n >= 12 && p[5] == C_VEND_INTR && p[8] == 1) ++padPk;
    if (ty == T_PAD_EVENT || ty == T_USAGE_EVENT || ty == T_TRAFFIC_EVENT) { if (evSeq >= 0) evLost += uint8_t(sq - evSeq - 1); evSeq = sq; }
    if (ty == T_PAD_EVENT && n >= 19 && p[5] == C_PAD_AXIS) { S s{}; s.t = at; for (int i = 0; i < 4; ++i) s.v[i] = int16_t(rd16(p + 7 + 2 * i)); s.v[4] = rd16(p + 15); s.v[5] = rd16(p + 17);
        std::lock_guard<std::mutex> k(gm); s.b = N.empty() ? 0 : N.back().b; N.push_back(s); }
    else if (ty == T_USAGE_EVENT && n >= 8 && p[5] == C_PAD_BTN) { unsigned b = 0; for (int i = 0; i < p[7] && size_t(8 + 3 * i + 2) < n; ++i) { const unsigned id = rd16(p + 9 + 3 * i); if (id < 32) b |= 1u << id; }
        std::lock_guard<std::mutex> k(gm); S s = N.empty() ? S{} : N.back(); s.t = at; s.b = b; N.push_back(s); }
}
static S lastW() { std::lock_guard<std::mutex> k(gm); return W.empty() ? S{} : W.back(); }
static size_t sizeW() { std::lock_guard<std::mutex> k(gm); return W.size(); }
static size_t sizeN() { std::lock_guard<std::mutex> k(gm); return N.size(); }
static std::vector<S> cut(const std::vector<S>& v, size_t a) { std::lock_guard<std::mutex> k(gm); return std::vector<S>(v.begin() + ptrdiff_t(std::min(a, v.size())), v.end()); }
template <class F> static double until(int64_t t0, int maxMs, F ok) {   // мс от t0 до первого отчёта Windows, где ok()
    size_t i = 0; { std::lock_guard<std::mutex> k(gm); i = W.size(); while (i && W[i - 1].t >= t0) --i; }
    while (!quit && ticksToMs(qpc() - t0) < maxMs) { { std::lock_guard<std::mutex> k(gm); for (; i < W.size(); ++i) if (ok(W[i])) return ticksToMs(W[i].t - t0); } YieldProcessor(); }
    return -1;
}
static double pct(std::vector<double> v, double p) { if (v.empty()) return -1; std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, size_t(double(v.size()) * p))]; }
static int clampS(int v) { return std::max(-32768, std::min(32767, v)); }
struct St { unsigned drops = 0, link = 0, host = 0, relay = 0, session = 0, emits = 0, merges = 0; bool ok = false; };
static St stats() { St s; auto r = L.query(5); if (r.size() >= 41) { s.emits = rd32(&r[1]); s.drops = rd16(&r[5]); s.merges = rd16(&r[7]); s.link = rd32(&r[17]); s.host = rd32(&r[21]); s.relay = rd32(&r[25]); s.session = rd16(&r[29]); s.ok = true; } return s; }
static void padAlive(const char* when) { auto h = L.query(1); auto r = L.query(4); out("[%s] геймпад на плате %d, инжект %d, период отчётов %u мкс, Windows слот %d", when, h.size() >= 3 ? !!(rd16(&h[1]) & 0x800) : -1, h.size() >= 3 ? !!(rd16(&h[1]) & 8) : -1, r.size() >= 6 ? rd16(&r[1]) : 0, slot.load()); }

static int bad = 0;
static void inject(bool brief) {
    const char* H = "РУКИ УБРАТЬ: геймпад лежит, ничего не трогай";
    say(H, "покой"); wait(1500);
    const S r0 = lastW(); const St s0 = stats();
    out("покой в Windows: L %d,%d R %d,%d, триггеры %d %d, кнопки %04X", r0.v[0], r0.v[1], r0.v[2], r0.v[3], r0.v[4], r0.v[5], r0.b);
    if (!brief) {
    for (int side = 0; side < 2; ++side) {
        say(H, side ? "левый стик" : "правый стик");
        const uint8_t m = side ? M_LSTICK : M_RSTICK; const int o = side ? 0 : 2;
        const int P[][2] = {{12000, 0}, {-12000, 0}, {0, 12000}, {0, -12000}, {5000, -7000}, {65535, 0}, {-65535, -65535}, {0, 0}};
        for (auto& p : P) {
            const int ex = clampS(r0.v[o] + p[0]), ey = clampS(r0.v[o + 1] + p[1]);
            const int64_t t = qpc(); L.stick(m, p[0], p[1], true);
            const double ms = until(t, 300, [&](const S& s) { return abs(s.v[o] - ex) <= 2 && abs(s.v[o + 1] - ey) <= 2; });
            wait(120); const S w = lastW(); if (ms < 0) ++bad;
            out("%s стик %6d,%6d -> Windows %6d,%6d  %s %.2f мс", side ? "левый " : "правый", p[0], p[1], w.v[o], w.v[o + 1], ms < 0 ? "НЕ СОШЛОСЬ" : "верно, через", ms);
            if (quit) return;
        }
    }
    say(H, "триггеры");
    for (int side = 0; side < 2; ++side) for (int v : {65535, 32768, 8192, 0}) {
        const int ex = std::min(255, r0.v[4 + side] + v / 257);
        const int64_t t = qpc(); L.trigger(uint8_t(M_LT + side), v, true);
        const double ms = until(t, 300, [&](const S& s) { return abs(s.v[4 + side] - ex) <= 1; }); wait(100); if (ms < 0) ++bad;
        out("%s %5d -> Windows %3d (ждали %3d)  %s %.2f мс", side ? "RT" : "LT", v, lastW().v[4 + side], ex, ms < 0 ? "НЕ СОШЛОСЬ" : "верно, через", ms);
    }
    say(H, "кнопки");
    const struct { int id; unsigned x; const char* n; } B[] = {{0, 0x1000, "A"}, {1, 0x2000, "B"}, {2, 0x4000, "X"}, {3, 0x8000, "Y"}, {4, 0x20, "BACK"}, {6, 0x10, "START"}, {7, 0x40, "LS"}, {8, 0x80, "RS"}, {9, 0x100, "LB"}, {10, 0x200, "RB"}, {11, 1, "UP"}, {12, 2, "DOWN"}, {13, 4, "LEFT"}, {14, 8, "RIGHT"}};
    std::string okn; std::vector<double> dn, up;
    for (auto& b : B) { int64_t t = qpc(); L.button(uint16_t(b.id), 1); const double a = until(t, 300, [&](const S& s) { return (s.b ^ r0.b) == b.x; }); wait(80);
        t = qpc(); const int64_t rel = t; L.button(uint16_t(b.id), 0); const double c = until(rel, 300, [&](const S& s) { return s.b == r0.b; }); wait(60);
        if (a < 0 || c < 0) { ++bad; out("кнопка %s: НЕ СОШЛОСЬ (нажатие %.2f, отпускание %.2f)", b.n, a, c); } else { okn += std::string(" ") + b.n; dn.push_back(a); up.push_back(c); }
        if (quit) return; }
    out("кнопки верно (%zu из 14):%s; нажатие медиана %.2f, отпускание %.2f мс (GUIDE не жмём: откроет Game Bar)", dn.size(), okn.c_str(), pct(dn, .5), pct(up, .5));
    { const size_t a = sizeW(); for (int i = 0; i < 20; ++i) { L.button(0, 1); L.button(0, 0); wait(25); } wait(60); int d = 0; unsigned pb = r0.b; for (auto& s : cut(W, a)) { if ((s.b & 0x1000) && !(pb & 0x1000)) ++d; pb = s.b; }
      out("нажатие и отпускание без паузы, 20 раз: Windows увидел %d%s", d, d == 20 ? "" : "  <- ПОТЕРИ"); if (d != 20) ++bad; }
    }
    say(H, "задержка, 300 ступенек");
    for (int now = 1; now >= 0; --now) { std::vector<double> l; int miss = 0; for (int i = 0; i < 300 && !quit; ++i) { const int v = (i & 1) ? 6000 + i : -6000 - i, ex = r0.v[2] + v; const int64_t t = qpc(); L.stick(M_RSTICK, v, 0, now != 0);
            const double ms = until(t, 60, [&](const S& s) { return abs(s.v[2] - ex) <= 2; }); if (ms < 0) ++miss; else l.push_back(ms); waitUntil(t + msTicks(12.0 + (i * 37 % 10) * 0.1)); }
        out("задержка до точного значения, %s: медиана %.2f, p95 %.2f, p99 %.2f, макс %.2f мс, не дошло %d", now ? "NOW" : "SPREAD (по умолчанию)", pct(l, .5), pct(l, .95), pct(l, .99), pct(l, 1), miss); if (miss && now) ++bad; }
    L.stick(M_RSTICK, 0, 0, true); wait(200);
    for (int hz : {125, 250, 500, 1000}) for (int now = 1; now >= 0; --now) {
        char t2[80]; snprintf(t2, sizeof t2, "круг правым стиком, %d команд/с, %s", hz, now ? "NOW" : "SPREAD"); say(H, t2);
        const int total = hz * 4; std::vector<std::pair<int, int>> sent2; std::vector<int64_t> ts; const size_t a = sizeW(); const St q0 = stats(); const int64_t t0 = qpc() + msTicks(2);
        for (int i = 0; i < total && !quit; ++i) { waitUntil(t0 + msTicks(1000.0 * i / hz)); const double ph = 6.283185 * i / hz; const int x = int(lround(14000 * cos(ph))), y = int(lround(14000 * sin(ph)));
            sent2.push_back({r0.v[2] + x, r0.v[3] + y}); ts.push_back(qpc()); L.stick(M_RSTICK, x, y, now != 0); }
        wait(60); const auto w = cut(W, a); const St q1 = stats(); L.stick(M_RSTICK, 0, 0, true); wait(150);
        size_t j = 0; int hit = 0; std::vector<double> lag, gap, step;
        for (size_t i = 0; i < sent2.size(); ++i) for (size_t k = j; k < w.size() && ticksToMs(w[k].t - ts[i]) < 30; ++k) if (w[k].t >= ts[i] && abs(w[k].v[2] - sent2[i].first) <= 2 && abs(w[k].v[3] - sent2[i].second) <= 2) { ++hit; lag.push_back(ticksToMs(w[k].t - ts[i])); j = k; break; }
        for (size_t k = 1; k < w.size(); ++k) { gap.push_back(ticksToMs(w[k].t - w[k - 1].t)); const double st = hypot(w[k].v[2] - w[k - 1].v[2], w[k].v[3] - w[k - 1].v[3]); if (st > 0) step.push_back(st); }
        out("%4d/с %-6s: Windows %4.0f отчётов/с, дошло точно %.1f %%, отставание %.2f / p99 %.2f мс, разных положений %.0f/с, шаг медиана %.0f p99 %.0f, пауза макс %.1f мс, drops +%u",
            hz, now ? "NOW" : "SPREAD", double(w.size()) / 4.06, 100.0 * hit / std::max(1, total), pct(lag, .5), pct(lag, .99), double(step.size()) / 4.06, pct(step, .5), pct(step, .99), pct(gap, 1), q1.drops - q0.drops + q1.link - q0.link + q1.host - q0.host + q1.relay - q0.relay);
        if (quit) return; }
    say(H, "отпускание: RESET и тишина");
    { L.stick(M_RSTICK, 15000, 0, true); L.button(0, 1); wait(200); const int64_t t = qpc(); L.reset(); const double ms = until(t, 500, [&](const S& s) { return abs(s.v[2] - r0.v[2]) <= 2 && s.b == r0.b; }); out("RESET отпустил стик и A через %.2f мс%s", ms, ms < 0 ? "  <- НЕ ОТПУСТИЛ" : ""); if (ms < 0) ++bad; }
    { wait(200); L.keepalive = false; L.stick(M_RSTICK, 15000, 0, true); L.button(0, 1); const int64_t t = qpc(); wait(150); const S h = lastW(); const bool held = abs(h.v[2] - clampS(r0.v[2] + 15000)) <= 2 && (h.b & 0x1000);
      const double ms = until(t + msTicks(150), 3000, [&](const S& s) { return abs(s.v[2] - r0.v[2]) <= 2 && s.b == r0.b; }); L.keepalive = true;
      out("связь замолчала (держали: %s): плата сама отпустила через %.0f мс (по доке 1000)%s", held ? "да" : "НЕТ", ms < 0 ? -1.0 : ms + 150, !held || ms < 0 ? "  <- НЕ ТАК" : ""); if (!held || ms < 0) ++bad; }
    const St s1 = stats(); out("счётчики платы за тест: tx_drops +%u, link +%u, host +%u, relay +%u, слито +%u, инжект-отчётов +%u", s1.drops - s0.drops, s1.link - s0.link, s1.host - s0.host, s1.relay - s0.relay, s1.merges - s0.merges, s1.emits - s0.emits);
}

// Пары "Windows + то, что было у руки за 0..6 мс до этого": ошибка модели f(рука) = Windows, берём лучшую по задержке
template <class F> static void fit(const char* name, size_t a, size_t b, F f) {
    const auto w = cut(W, a), n = cut(N, b ? b - 1 : 0); std::vector<double> e; double mv = 0; size_t j = 0;
    for (auto& s : w) { while (j + 1 < n.size() && n[j + 1].t <= s.t + msTicks(1)) ++j; if (n.empty() || n[j].t > s.t + msTicks(1)) continue;
        double best = 1e9; for (size_t k = j + 1; k-- > 0;) { int x = n[k].v[2], y = n[k].v[3]; f(x, y); best = std::min(best, hypot(clampS(x) - s.v[2], clampS(y) - s.v[3])); if (ticksToMs(s.t - n[k].t) > 8) break; }
        if (best < 1e9) e.push_back(best); }
    for (size_t i = 1; i < n.size(); ++i) mv += hypot(n[i].v[2] - n[i - 1].v[2], n[i].v[3] - n[i - 1].v[3]);
    const bool idle = mv < 200000 || n.size() < 200; const double m = pct(e, .5), p = pct(e, .95);
    out("%-34s рука %5zu событий, Windows %5zu; ошибка модели медиана %.0f, p95 %.0f  %s", name, n.size(), w.size(), m, p, idle ? "МАЛО ДВИЖЕНИЯ - не зачёт" : (m <= 3 && p <= 60 ? "верно" : "НЕ СОШЛОСЬ"));
    if (!idle && !(m <= 3 && p <= 60)) ++bad;
}
static void hand() {
    L.subscribe(C_PAD_AXIS, true); L.subscribe(C_PAD_BTN, true); wait(300);
    say("ВОДИ ОБА СТИКА, ЖМИ ТРИГГЕРЫ И ВСЕ КНОПКИ", "15 секунд; кнопку Xbox/Home не трогай"); 
    { const size_t a = sizeW(), b = sizeN(); const St s0 = stats(); const uint64_t l0 = evLost; wait(15000); const auto w = cut(W, a), n = cut(N, b ? b - 1 : 0); const St s1 = stats();
      static const unsigned X[15] = {0x1000, 0x2000, 0x4000, 0x8000, 0x20, 0, 0x10, 0x40, 0x80, 0x100, 0x200, 1, 2, 4, 8}; static const char* NM[15] = {"A", "B", "X", "Y", "BACK", "", "START", "LS", "RS", "LB", "RB", "UP", "DOWN", "LEFT", "RIGHT"};
      size_t j = 0; int ok = 0; S pv{}; std::vector<double> d; unsigned seenN = 0, seenW = 0;
      for (auto& s : n) seenN |= s.b;
      for (auto& s : w) { unsigned eb = 0; bool hit = false; for (int i = 0; i < 15; ++i) if (s.b & X[i]) { eb |= 1u << i; seenW |= 1u << i; }
          while (j + 1 < n.size() && ticksToMs(s.t - n[j + 1].t) > 25) ++j;
          for (size_t k = j; k < n.size() && ticksToMs(n[k].t - s.t) < 10 && !hit; ++k) { const S& q = n[k]; bool same = (q.b & ~32u) == eb; for (int i = 0; i < 4; ++i) same = same && abs(q.v[i] - s.v[i]) <= 2; for (int i = 4; i < 6; ++i) same = same && abs(q.v[i] / 257 - s.v[i]) <= 1; if (same) { hit = true; if (memcmp(s.v, pv.v, sizeof s.v)) d.push_back(ticksToMs(s.t - q.t)); } }
          pv = s;
          ok += hit; }
      std::string bn, miss; for (int i = 0; i < 15; ++i) if (X[i]) { if ((seenN >> i & 1) && (seenW >> i & 1)) bn += std::string(" ") + NM[i]; else if ((seenN ^ seenW) >> i & 1) miss += std::string(" ") + NM[i]; }
      out("чтение: CATCH %zu событий, Windows %zu; отчётов Windows, совпавших с CATCH: %.2f %%", n.size(), w.size(), 100.0 * ok / std::max<size_t>(1, w.size()));
      out("Windows видит значение позже CATCH на %.2f мс (p5 %.2f, p95 %.2f); потеряно событий по SEQ %llu; drops +%u", pct(d, .5), pct(d, .05), pct(d, .95), (unsigned long long)(evLost - l0), s1.drops - s0.drops + s1.link - s0.link + s1.host - s0.host);
      out("кнопки руки, видны и плате, и Windows:%s%s%s", bn.empty() ? " не жали" : bn.c_str(), miss.empty() ? "" : "; РАСХОДЯТСЯ:", miss.c_str());
      if (w.size() > 500 && ok * 100.0 / double(w.size()) < 98) ++bad; }
    const char* C = "КРУТИ ПРАВЫЙ СТИК КРУГАМИ БЕЗ ОСТАНОВКИ";
    auto phase = [&](const char* what, auto setup, auto f) { if (quit) return; say(C, what); setup(); wait(400); const size_t a = sizeW(), b = sizeN(); wait(5000); fit(what, a, b, f); };
    auto lock = [](uint8_t d, int p) { L.scale(C_PAD_AXIS, AX_RX, d, int16_t(p)); L.scale(C_PAD_AXIS, AX_RY, d, int16_t(p)); };
    say(C, "приготовься"); wait(2500);
    phase("без вмешательства", [] {}, [](int&, int&) {});
    phase("рука 50 %", [&] { lock(DIR_BOTH, 50); }, [](int& x, int& y) { x = x / 2; y = y / 2; });
    phase("рука 25 %", [&] { lock(DIR_BOTH, 25); }, [](int& x, int& y) { x = x / 4; y = y / 4; });
    phase("рука заблокирована", [&] { lock(DIR_BOTH, 0); }, [](int& x, int& y) { x = y = 0; });
    phase("блок + инжект 9000,-5000", [&] { L.stick(M_RSTICK, 9000, -5000, true); }, [](int& x, int& y) { x = 9000; y = -5000; });
    phase("рука 100 % + инжект 6000,0", [&] { lock(DIR_BOTH, 100); L.stick(M_RSTICK, 6000, 0, true); }, [](int& x, int&) { x += 6000; });
    phase("рука 50 % + инжект 6000,0", [&] { lock(DIR_BOTH, 50); }, [](int& x, int& y) { x = x / 2 + 6000; y /= 2; });
    phase("против инжекта X: 40 %", [&] { lock(DIR_BOTH, 100); L.scale(C_PAD_AXIS, AX_RX, DIR_AGAINST, 40); }, [](int& x, int&) { x = (x < 0 ? int(x * 0.4) : x) + 6000; });
    phase("по инжекту X: 150 %", [&] { lock(DIR_BOTH, 100); L.scale(C_PAD_AXIS, AX_RX, DIR_WITH, 150); }, [](int& x, int&) { x = (x > 0 ? int(x * 1.5) : x) + 6000; });
    L.reset(); say("МОЖНО ОТПУСТИТЬ", ""); wait(300);
}
static const char* clk() { static char b[16]; SYSTEMTIME t; GetLocalTime(&t); snprintf(b, sizeof b, "%02d:%02d:%02d", t.wHour, t.wMinute, t.wSecond); return b; }
// Отказ = секунда, где Windows или сам геймпад дали < 500 отчётов. Нагрузка при отказе не меняется: видно, встаёт ли само.
static void soak(double minutes, int hz) {
    char s2[160]; snprintf(s2, sizeof s2, "долгий прогон %.0f мин, %d команд/с; Esc - выход", minutes, hz); say("ГЕЙМПАД НЕ ТРОГАТЬ, STEAM НЕ ОТКРЫВАТЬ", s2);
    L.subscribe(C_PAD_AXIS, true); L.subscribe(C_PAD_BTN, true); L.subscribe(C_VEND_INTR, true, 1); wait(1200);
    const St s0 = stats(); St pr = s0; const int64_t t0 = qpc(); const int secs = int(minutes * 60); bool down = false; double downAt = 0; int fails = 0; uint64_t pk = padPk; size_t li = 0;
    { std::lock_guard<std::mutex> k(gm); W.clear(); N.clear(); }
    double mGap = 0, mLag = 0; std::vector<double> lagM; int minW = 1 << 30, minP = 1 << 30; uint64_t sentM = 0, hitM = 0, hitAll = 0, sentAll = 0; int64_t prevT = 0; int64_t i = 0; int64_t secT = qpc(); double stall = 0, wr = 0, stallAll = 0; int stalls = 0; uint64_t wAll = 0, pAll = 0; int64_t lastTick = 0; const uint64_t pk0 = padPk; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); std::vector<std::pair<int64_t, std::pair<int, int>>> q;
    out("%s старт: %d команд/с NOW, RT и RB раз в секунду", clk(), hz);
    for (int sec = 0; sec < secs && !quit; ++sec) {
        for (int k = 0; k < hz && !quit; ++k, ++i) { waitUntil(t0 + msTicks(1000.0 * double(i) / hz)); const double ph = 6.283185307 * double(i % hz) / hz; const int x = int(lround(14000 * cos(ph))), y = int(lround(14000 * sin(ph)));
            const int64_t a = qpc(); if (lastTick) { const double g = ticksToMs(a - lastTick); stall = std::max(stall, g); if (g > 20) { ++stalls; stallAll = std::max(stallAll, g); out("%s наш поток отправки стоял %.0f мс (из них запись в порт до %.0f мс)", clk(), g, wr); } } lastTick = a;
            q.push_back({a, {x, y}}); L.stick(M_RSTICK, x, y, true); wr = ticksToMs(qpc() - a);
            if (k == hz / 4) { L.trigger(M_RT, 65535, true); L.button(10, 1); } if (k == hz / 2) { L.trigger(M_RT, 0, true); L.button(10, 0); } }
        std::vector<S> w; { std::lock_guard<std::mutex> g(gm); w.assign(W.begin(), W.end()); S last = W.empty() ? S{} : W.back(); W.clear(); if (!w.empty()) W.push_back(last); if (N.size() > 5000) N.erase(N.begin(), N.end() - 1); }
        if (sec && !w.empty()) w.erase(w.begin());   // первый - хвост прошлой секунды
        for (auto& a : w) { if (prevT) mGap = std::max(mGap, ticksToMs(a.t - prevT)); prevT = a.t; }
        // значение дошло, если встретилось в Windows в течение 30 мс; последние 40 мс секунды переносятся на следующую
        static std::vector<S> pool; pool.insert(pool.end(), w.begin(), w.end()); size_t j = 0; li = 0;
        for (; li < q.size() && ticksToMs(qpc() - q[li].first) > 40; ++li) { ++sentM; for (size_t k = j; k < pool.size() && ticksToMs(pool[k].t - q[li].first) < 30; ++k) if (pool[k].t >= q[li].first && abs(pool[k].v[2] - q[li].second.first) <= 2 && abs(pool[k].v[3] - q[li].second.second) <= 2) { ++hitM; const double l = ticksToMs(pool[k].t - q[li].first); lagM.push_back(l); mLag = std::max(mLag, l); j = k; break; } }
        q.erase(q.begin(), q.begin() + ptrdiff_t(li)); while (!pool.empty() && ticksToMs(qpc() - pool.front().t) > 90 && pool.size() > 400) pool.erase(pool.begin(), pool.begin() + ptrdiff_t(pool.size() - 200));
        const int64_t nowT = qpc(); const double span = ticksToMs(nowT - secT) / 1000; secT = nowT; const uint64_t pkN = padPk; wAll += w.size(); const int nw = int(double(w.size()) / span), np = int(double(pkN - pk) / span); pk = pkN; pAll = pkN - pk0; minW = std::min(minW, nw); minP = std::min(minP, np); const double el = ticksToMs(qpc() - t0) / 1000;
        const bool d = sec > 0 && (nw < hz / 2 || nw < 500 || np < 500);
        if (d && !down) { ++fails; downAt = el; auto h = L.query(1); const unsigned f = h.size() >= 3 ? rd16(&h[1]) : 0; out("%s ОТКАЗ на %.0f-й с: Windows %d отчётов/с, геймпад -> плата %d/с, HEALTH %s%04X (геймпад %d, связь чипов %d)", clk(), el, nw, np, h.empty() ? "НЕТ ОТВЕТА " : "", f, !!(f & 0x800), f & 1); }
        if (!d && down) { out("%s ВЕРНУЛСЯ сам через %.0f с", clk(), el - downAt); L.subscribe(C_PAD_AXIS, true); L.subscribe(C_VEND_INTR, true, 1); }
        if (d && sec % 5 == 0) { L.subscribe(C_PAD_AXIS, true); L.subscribe(C_VEND_INTR, true, 1); }
        down = d;
        if (sec % 60 == 59 || sec + 1 == secs) { const St s1 = stats(); out("%s %4d с: Windows мин %d/с, геймпад мин %d/с, дошло %.3f %% (нет %llu), отставание %.2f / p99 %.2f / макс %.2f мс, пауза Windows макс %.1f мс, наш такт макс %.1f мс, drops +%u, session +%u", clk(), sec + 1, minW, minP, 100.0 * double(hitM) / double(std::max<uint64_t>(1, sentM)), (unsigned long long)(sentM - hitM), pct(lagM, .5), pct(lagM, .99), mLag, mGap, stall, s1.drops - pr.drops + s1.link - pr.link + s1.host - pr.host + s1.relay - pr.relay, s1.session - pr.session);
            hitAll += hitM; sentAll += sentM; pr = s1; hitM = sentM = 0; lagM.clear(); mGap = mLag = stall = 0; minW = minP = 1 << 30; }
    }
    const St s1 = stats(); out("итог: отказов %d%s, прошло %.1f мин, дошло %llu из %llu, событий потеряно %llu, drops +%u, отчётов добавила плата %u; в среднем Windows %.1f/с, геймпад %.1f/с; остановок нашего потока > 20 мс: %d, макс %.0f мс", fails, down ? " (последний не вернулся)" : "", ticksToMs(qpc() - t0) / 60000, (unsigned long long)hitAll, (unsigned long long)sentAll, (unsigned long long)evLost, s1.drops - s0.drops + s1.link - s0.link + s1.host - s0.host + s1.relay - s0.relay, s1.emits - s0.emits, double(wAll) * 1000 / ticksToMs(qpc() - t0), double(pAll) * 1000 / ticksToMs(qpc() - t0), stalls, stallAll);
    bad += fails;
}
// ---- тест 4: оба стика, оба триггера и кнопки одновременно
static void combo() {
    const char* H = "РУКИ УБРАТЬ: геймпад лежит, ничего не трогай";
    static const struct { int id; unsigned x; } B[] = {{0, 0x1000}, {1, 0x2000}, {2, 0x4000}, {3, 0x8000}, {4, 0x20}, {6, 0x10}, {7, 0x40}, {8, 0x80}, {9, 0x100}, {10, 0x200}, {11, 1}, {12, 2}, {13, 4}, {14, 8}};
    say(H, "покой"); wait(1200); const S r0 = lastW(); if (r0.v[0] || r0.v[1] || r0.v[2] || r0.v[3] || r0.v[4] || r0.v[5] || r0.b) out("внимание: в покое не нули, сравнение с учётом их неточно");
    for (int hz : {250, 500, 1000}) {
        char t2[120]; snprintf(t2, sizeof t2, "всё сразу: оба стика, оба триггера, кнопки; %d команд/с", hz * 4); say(H, t2);
        struct C { int64_t t; int v[6]; }; std::vector<C> c; const int total = hz * 5; const size_t a = sizeW(); const St q0 = stats(); const int64_t t0 = qpc() + msTicks(3); int presses = 0, cur = -1; double slip = 0; int64_t bt = t0;
        std::vector<std::pair<unsigned, int64_t>> dn;
        for (int i = 0; i < total && !quit; ++i) {
            const int64_t due = t0 + msTicks(1000.0 * i / hz); waitUntil(due); slip = std::max(slip, ticksToMs(qpc() - due));
            const double ph = 6.283185307 * (i % 1000) / 1000.0; C k{}; k.t = qpc();
            k.v[0] = int(lround(13000 * cos(ph))); k.v[1] = int(lround(13000 * sin(ph))); k.v[2] = int(lround(-9000 * cos(ph))); k.v[3] = int(lround(20000 * sin(ph))); k.v[4] = 255 - i % 256; k.v[5] = i % 256;
            L.stick(M_LSTICK, k.v[0], k.v[1], true); L.stick(M_RSTICK, k.v[2], k.v[3], true); L.trigger(M_LT, k.v[4] * 257, true); L.trigger(M_RT, k.v[5] * 257, true); c.push_back(k);
            const double be = ticksToMs(qpc() - bt); if (cur < 0 && be >= 0) { cur = presses % 14; dn.push_back({B[cur].x, qpc()}); L.button(uint16_t(B[cur].id), 1); ++presses; bt = qpc(); } else if (cur >= 0 && be >= 50) { L.button(uint16_t(B[cur].id), 0); cur = -1; bt = qpc() + msTicks(50); }
        }
        if (cur >= 0) L.button(uint16_t(B[cur].id), 0);
        wait(60); const auto w = cut(W, a); const St q1 = stats(); L.stick(M_LSTICK, 0, 0, true); L.stick(M_RSTICK, 0, 0, true); L.trigger(M_LT, 0, true); L.trigger(M_RT, 0, true); wait(150);
        const char* N3[4] = {"левый", "правый", "LT", "RT"}; std::string res; double worst = 100;
        for (int g = 0; g < 4; ++g) { size_t j = 0; int hit = 0; std::vector<double> lag; const int o = g < 2 ? g * 2 : g + 2, m = g < 2 ? 2 : 1, tol = g < 2 ? 2 : 0;
            for (auto& k : c) { while (j < w.size() && w[j].t < k.t) ++j; for (size_t q = j; q < w.size() && ticksToMs(w[q].t - k.t) < 15; ++q) { bool e = true; for (int z = 0; z < m; ++z) e = e && abs(w[q].v[o + z] - k.v[o + z]) <= tol; if (e) { ++hit; lag.push_back(ticksToMs(w[q].t - k.t)); break; } } }
            const double pc = 100.0 * hit / std::max<size_t>(1, c.size()); worst = std::min(worst, pc); char b[90]; snprintf(b, sizeof b, " %s %.1f %% (%.2f мс)", N3[g], pc, pct(lag, .5)); res += b; }
        int same = 0, known = 0; size_t j = 0;   // оба стика одной посылки в одном отчёте
        for (auto& x : w) { while (j + 1 < c.size() && c[j + 1].t <= x.t) ++j; for (size_t q = j + 1; q-- > 0 && ticksToMs(x.t - c[q].t) < 15;) if (abs(x.v[2] - c[q].v[2]) <= 2 && abs(x.v[3] - c[q].v[3]) <= 2) { ++known; same += abs(x.v[0] - c[q].v[0]) <= 2 && abs(x.v[1] - c[q].v[1]) <= 2; break; } }
        int edges = 0; std::vector<double> bl; unsigned pb = r0.b; size_t bi = 0; for (auto& x : w) { const unsigned up = x.b & ~pb; if (up) { edges += __builtin_popcount(up); if (bi < dn.size() && up == dn[bi].first) bl.push_back(ticksToMs(x.t - dn[bi].second)); ++bi; } pb = x.b; }
        out("%4d команд/с, дошло точно:%s", hz * 4, res.c_str());
        out("      оба стика в одном отчёте %.1f %%; кнопки %d из %d, по порядку %zu, %.2f мс; Windows %.0f отчётов/с; наше опоздание макс %.1f мс; drops +%u", 100.0 * same / std::max(1, known), edges, presses, bl.size(), pct(bl, .5), double(w.size()) / (ticksToMs(w.empty() ? 1 : w.back().t - w.front().t) / 1000), slip, q1.drops - q0.drops + q1.link - q0.link + q1.host - q0.host + q1.relay - q0.relay);
        if (edges != presses || (hz <= 500 && worst < 98)) { ++bad; out("      <- НЕ СОШЛОСЬ"); }
        if (quit) return;
    }
}
// ---- тест 5: кнопки, которые рукой ещё не проверены
static void fourButtons() {
    static const struct { int id; unsigned x; const char* h; const char* n; } B[] = {{4, 0x20, "НАЖМИ И ОТПУСТИ: BACK (левая маленькая кнопка)", "BACK"}, {6, 0x10, "НАЖМИ И ОТПУСТИ: START (правая маленькая кнопка)", "START"}, {7, 0x40, "НАЖМИ И ОТПУСТИ: ЛЕВЫЙ СТИК ВНУТРЬ", "LS"}, {8, 0x80, "НАЖМИ И ОТПУСТИ: ПРАВЫЙ СТИК ВНУТРЬ", "RS"}};
    for (auto& b : B) { say(b.h, "жду до 15 секунд"); const size_t a = sizeW(), n0 = sizeN(); const int64_t t = qpc(); double np = -1, nr = -1, wp = -1, wr = -1;
        while (!quit && ticksToMs(qpc() - t) < 15000 && (nr < 0 || wr < 0)) { np = nr = wp = wr = -1; for (auto& s : cut(N, n0)) { const bool d = s.b >> b.id & 1; if (d && np < 0) np = ticksToMs(s.t - t); if (!d && np >= 0 && nr < 0) nr = ticksToMs(s.t - t); } for (auto& s : cut(W, a)) { const bool d = s.b & b.x; if (d && wp < 0) wp = ticksToMs(s.t - t); if (!d && wp >= 0 && wr < 0) wr = ticksToMs(s.t - t); } Sleep(15); }
        const bool ok = nr >= 0 && wr >= 0; if (!ok) ++bad; out("%s рукой: плата %s, Windows %s; Windows позже платы на %.2f мс, держал %.0f мс", b.n, nr >= 0 ? "видит" : "НЕ ВИДИТ", wr >= 0 ? "видит" : "НЕ ВИДИТ", ok ? wp - np : -1.0, ok ? wr - wp : -1.0); if (quit) return; }
}
// ---- тест 2: помощь в наводке. "Игра": скорость прицела = 900 px/с * (стик)^1.3, стик - то, что получил Windows
static const double AV = 900, AP = 1.3, AR = 32;
static void axisLock(uint8_t d, int p) { L.scale(C_PAD_AXIS, AX_RX, d, int16_t(p)); L.scale(C_PAD_AXIS, AX_RY, d, int16_t(p)); }
struct Var { const char* n; bool inj; int hand, against; };
static void aimRun(const Var& v, int no, int of, double secs, bool score) {
    char s2[120]; if (score) snprintf(s2, sizeof s2, "вариант %d из %d; круг иногда прыгает - догоняй", no, of); else snprintf(s2, sizeof s2, "разминка, не считается");
    say("ДЕРЖИ ПЕРЕКРЕСТИЕ В КРУГЕ ПРАВЫМ СТИКОМ", s2);
    static const double J[][2] = {{0, 0}, {330, -70}, {-60, 60}, {-360, -40}, {40, 80}, {300, 20}};
    double ax = 0, ay = 0; bool near_ = false, seek = true; double seekT = 0, inSince = -1; int jumpNo = 0; std::vector<double> acq, err; double effort = 0, fight = 0, nearN = 0, in = 0, inNear = 0, all = 0, injMag = 0; int missed = 0; int64_t prev = qpc(); const int64_t t0 = prev;
    aimOn = true; int lx = 0, ly = 0;
    for (int64_t k = 0; !quit; ++k) {
        waitUntil(t0 + msTicks(double(k))); const int64_t nowT = qpc(); const double t = ticksToMs(nowT - t0) / 1000, dt = ticksToMs(nowT - prev) / 1000; prev = nowT; if (t > secs) break;
        const int j = int(t / 4.0) % 6; if (j != jumpNo) { if (seek && score) ++missed; jumpNo = j; seek = true; seekT = t; inSince = -1; }
        const double tx = J[j][0] + 200 * sin(6.283 * t / 5.5) + 40 * sin(6.283 * t / 1.9), ty = J[j][1] + 50 * sin(6.283 * t / 3.7);
        const S w = lastW(); const double wm = std::min(1.0, hypot(w.v[2], w.v[3]) / 32767.0); if (wm > 0) { const double sp = AV * pow(wm, AP) * dt, h = hypot(w.v[2], w.v[3]); ax += sp * w.v[2] / h; ay += sp * w.v[3] / h; }
        const double ex = tx - ax, ey = ty - ay, d = hypot(ex, ey); aimX = int(ex); aimY = int(ey); aimIn = d < AR;
        if (v.inj) { const bool nn = near_ ? d < 220 : d < 160; if (nn != near_) { near_ = nn; axisLock(DIR_BOTH, nn ? v.hand : 100); if (nn && v.against != 100) axisLock(DIR_AGAINST, v.against); }
            int x = 0, y = 0; if (near_ && d > 1) { const double sp = std::min(330.0, 6 * d), m = 32767 * pow(sp / AV, 1 / AP); x = int(m * ex / d); y = int(m * ey / d); }
            if (near_ || lx || ly) L.stick(M_RSTICK, x, y, true);
            lx = x; ly = y; }
        else near_ = d < 160;
        if (seek) { if (d < AR) { if (inSince < 0) inSince = t; if (t - inSince > 0.15) { seek = false; acq.push_back((inSince - seekT) * 1000); } } else inSince = -1; }
        S n{}; { std::lock_guard<std::mutex> g(gm); if (!N.empty()) n = N.back(); }
        if (t > 1) { all += dt; if (d < AR) in += dt; effort += hypot(n.v[2], n.v[3]) / 32767 * dt; if (!seek) { nearN += dt; if (d < AR) inNear += dt; err.push_back(d); if (double(n.v[2]) * lx + double(n.v[3]) * ly < 0) fight += dt; injMag += hypot(lx, ly) / 32767 * dt; } }
    }
    aimOn = false; L.stick(M_RSTICK, 0, 0, true); axisLock(DIR_BOTH, 100);
    if (!score || quit) return;
    const char* mark = "не оценён"; say("КАК ОЩУЩАЛОСЬ?   A - хорошо    X - средне    B - мешало", "нажми одну кнопку на геймпаде (жду 20 с)"); wait(300);
    { const size_t a = sizeW(); const int64_t t = qpc(); bool got = false; while (!quit && !got && ticksToMs(qpc() - t) < 20000) { for (auto& s : cut(W, a)) if (s.b & 0x7000) { mark = s.b & 0x1000 ? "ХОРОШО" : s.b & 0x4000 ? "средне" : "МЕШАЛО"; got = true; break; } Sleep(20); } wait(300); }
    const double eff = effort / std::max(.001, all);
    printf("%d. %-34s | в круге %5.1f %% | удержание после захвата %5.1f %% | ошибка медиана %3.0f px, p90 %3.0f | захват после прыжка %4.0f мс (не успел %d) | рука %4.1f %%, инжект %4.1f %%, спор %4.1f %% | %s%s\n", no, v.n, 100 * in / all, 100 * inNear / std::max(.001, nearN), pct(err, .5), pct(err, .9), pct(acq, .5), missed, 100 * eff, 100 * injMag / std::max(.001, nearN), 100 * fight / std::max(.001, nearN), mark, eff < 0.03 ? "  РУКА ПОЧТИ НЕ ШЛА - не зачёт" : "");
}
static void aimTest() {
    aimRun({"разминка", false, 100, 100}, 0, 0, 12, false);
    static const Var V[] = {{"без помощи", false, 100, 100}, {"сложение: рука 100 % + инжект", true, 100, 100}, {"против инжекта 40 %", true, 100, 40}, {"рука 50 % + инжект", true, 50, 100}, {"рука заблокирована у цели", true, 0, 100}, {"без помощи (повтор)", false, 100, 100}};
    for (int i = 0; i < 6 && !quit; ++i) { say("ПРИГОТОВЬСЯ", "следующий вариант через 2 секунды"); wait(2000); aimRun(V[i], i + 1, 6, 25, true); }
}
static bool aimMode = false;
static double soakMin = 0; static int soakHz = 1000;
static bool ask(const char* h, const char* s) { clicked = false; say(h, s); const int64_t t = qpc(); while (!quit && !clicked && ticksToMs(qpc() - t) < 300000) Sleep(10); return clicked && !quit; }
static void worker(bool isHand, bool both) {
    if (running(L"steam.exe")) { say("ЗАКРОЙ STEAM: ПОЛНОСТЬЮ, ЧЕРЕЗ ТРЕЙ -> ВЫХОД", "иначе стик и кнопки поедут мышью и клавишами. Тест ждёт сам"); while (!quit && running(L"steam.exe")) Sleep(300); }
    const char *HAND = "ВОЗЬМИ ГЕЙМПАД В РУКИ И КЛИКНИ МЫШЬЮ СЮДА", *HS = "дальше делай то, что написано крупно; ~70 с";
    if (!ask(isHand ? HAND : "ПОЛОЖИ ГЕЙМПАД, РУКИ УБРАТЬ, КЛИКНИ МЫШЬЮ СЮДА", isHand ? HS : aimMode ? "сначала ~20 с без рук; Esc - выход" : soakMin > 0 ? "дальше долгий прогон: геймпад не трогай; Esc - выход" : "~50-65 с, геймпад не трогай; Esc - выход")) { if (!quit) puts("клика не было 300 с"); quit = true; PostMessageW(wnd, WM_CLOSE, 0, 0); return; }
    if (slot < 0) { puts("Windows не видит геймпад (XInput)"); ++bad; }
    else { padAlive("до"); if (soakMin > 0) soak(soakMin, soakHz); else if (isHand) hand(); else if (aimMode) { combo(); if (!quit) { WinExec("powershell -NoProfile -ExecutionPolicy Bypass -File ..\\..\\beep.ps1 -Count 2", SW_HIDE); if (ask(HAND, "дальше 4 кнопки по подсказке, потом наводка, ~4 минуты")) { L.subscribe(C_PAD_AXIS, true); L.subscribe(C_PAD_BTN, true); wait(300); fourButtons(); if (!quit) aimTest(); } } }
        else { inject(both); if (both && !quit) { WinExec("powershell -NoProfile -ExecutionPolicy Bypass -File ..\\..\\beep.ps1 -Count 2", SW_HIDE); if (ask(HAND, HS)) hand(); else out("тест с рукой не начат"); } } if (!quit) padAlive("после"); }
    L.reset(); Sleep(30);
    out("%s; несовпадений %d; кадров отправлено %llu, битых CRC %llu", quit ? "ПРЕРВАНО" : "ГОТОВО", bad, (unsigned long long)L.sent, (unsigned long long)L.crcBad);
    done = true; say("ГОТОВО, спасибо", "окно закроется само"); if (!quit) wait(6000); PostMessageW(wnd, WM_CLOSE, 0, 0);
}
static void paint(HDC dc, RECT r) {
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))); SetBkMode(dc, TRANSPARENT);
    static HFONT big = CreateFontW(34, 0, 0, 0, 700, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"), mid = CreateFontW(22, 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"), sm = CreateFontW(16, 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Consolas");
    std::lock_guard<std::mutex> g(tm);
    RECT q{20, 14, r.right - 20, 60}; SelectObject(dc, big); SetTextColor(dc, RGB(255, 210, 60)); DrawTextW(dc, hint.c_str(), -1, &q, DT_CENTER | DT_SINGLELINE);
    q = {20, 58, r.right - 20, 90}; SelectObject(dc, mid); SetTextColor(dc, RGB(210, 210, 210)); DrawTextW(dc, sub.c_str(), -1, &q, DT_CENTER | DT_SINGLELINE);
    if (aimOn) { const int cx = r.right / 2, cy = 390; SelectObject(dc, GetStockObject(NULL_BRUSH)); SelectObject(dc, GetStockObject(DC_PEN)); SetDCPenColor(dc, aimIn ? RGB(80, 230, 100) : RGB(255, 90, 90));
        for (int k = 29; k <= 32; ++k) Ellipse(dc, cx + aimX - k, cy + aimY - k, cx + aimX + k, cy + aimY + k);
        SetDCPenColor(dc, RGB(255, 255, 255)); for (int k = -1; k <= 1; ++k) { MoveToEx(dc, cx - 14, cy + k, nullptr); LineTo(dc, cx + 15, cy + k); MoveToEx(dc, cx + k, cy - 14, nullptr); LineTo(dc, cx + k, cy + 15); } return; }
    S w{}, n{}; { std::lock_guard<std::mutex> k(gm); if (!W.empty()) w = W.back(); if (!N.empty()) n = N.back(); }
    SelectObject(dc, GetStockObject(NULL_BRUSH)); SelectObject(dc, GetStockObject(DC_PEN));
    for (int i = 0; i < 2; ++i) { const int cx = r.right / 2 + (i ? 150 : -150), cy = 205, R = 95; SetDCPenColor(dc, RGB(90, 90, 90)); Ellipse(dc, cx - R, cy - R, cx + R, cy + R);
        auto dot = [&](const S& s, COLORREF c, int d) { const int x = cx + s.v[2 * i] * R / 32768, y = cy + s.v[2 * i + 1] * R / 32768; SetDCPenColor(dc, c); for (int k = d - 3; k <= d; ++k) Ellipse(dc, x - k, y - k, x + k, y + k); };
        dot(n, RGB(80, 160, 255), 12); dot(w, RGB(255, 140, 40), 6); }
    SelectObject(dc, sm); SetTextColor(dc, RGB(150, 150, 150)); q = {20, 304, r.right - 20, 324}; DrawTextW(dc, L"оранжевая точка - что получает Windows, синяя - рука по данным платы (только в тесте с рукой)", -1, &q, DT_CENTER | DT_SINGLELINE);
    int y = 332; SetTextColor(dc, RGB(200, 220, 200)); for (auto& s : lines) { TextOutW(dc, 16, y, s.c_str(), int(s.size())); y += 18; }
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_LBUTTONDOWN) { clicked = true; return 0; }
    if (m == WM_KEYDOWN && w == VK_ESCAPE) { quit = true; return 0; }
    if (m == WM_CLOSE) { quit = true; DestroyWindow(h); return 0; }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    if (m == WM_TIMER) { InvalidateRect(h, nullptr, FALSE); return 0; }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) { PAINTSTRUCT p; HDC d = BeginPaint(h, &p); RECT r; GetClientRect(h, &r); HDC c = CreateCompatibleDC(d); HBITMAP b = CreateCompatibleBitmap(d, r.right, r.bottom); HGDIOBJ o = SelectObject(c, b); paint(c, r); BitBlt(d, 0, 0, r.right, r.bottom, c, 0, 0, SRCCOPY); SelectObject(c, o); DeleteObject(b); DeleteDC(c); EndPaint(h, &p); return 0; }
    return DefWindowProcW(h, m, w, l);
}
int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8); setvbuf(stdout, nullptr, _IONBF, 0); SetProcessDPIAware();
    timeBeginPeriod(1);   // без этого Sleep(1) спит до 15.6 мс, и команды уходят пачками (первый прогон 2026-12-26)
   
    bool isHand = false, isInj = false, both = false; std::string port = "COM5"; for (int i = 1; i < argc; ++i) { const std::string a = argv[i]; if (a == "--hand") isHand = true; else if (a == "--inject") isInj = true; else if (a == "--soak" && i + 1 < argc) { isInj = true; soakMin = atof(argv[++i]); } else if (a == "--aim") isInj = aimMode = true; else if (a == "--rate" && i + 1 < argc) soakHz = std::max(1, atoi(argv[++i])); else if (a == "--both") isInj = both = true; else port = a; }
    if (isHand == isInj) { puts("pad_test.exe --inject | --both | --hand [COM5]"); return 2; }
    W.reserve(1 << 18); N.reserve(1 << 18);
    std::string err; L.onEvent = onEvent; if (!L.open(port, err)) { puts(err.c_str()); return 1; }
    std::vector<uint8_t> v; for (int i = 0; i < 5 && v.empty(); ++i) v = L.query(0, -1, 250);
    if (v.size() < 5 || v[1] != 12) { puts("плата не ответила протоколом 12"); return 1; }
    printf("medius %u.%u.%u, протокол %u\n", v[2], v[3], v[4], v[1]);
    WNDCLASSW c{}; c.lpfnWndProc = proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = L"padtest"; c.hCursor = LoadCursor(nullptr, IDC_ARROW); RegisterClassW(&c);
    wnd = CreateWindowExW(soakMin > 0 ? 0 : WS_EX_TOPMOST, L"padtest", L"medius 3.6.0: тест геймпада", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, 120, 80, 1240, 690, nullptr, nullptr, c.hInstance, nullptr);
    SetForegroundWindow(wnd); SetTimer(wnd, 1, 10, nullptr);
    std::thread x(xthread), k(worker, isHand, both); MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    quit = true; k.join(); x.join(); L.reset(); Sleep(30); L.close(); return bad ? 1 : 0;
}
