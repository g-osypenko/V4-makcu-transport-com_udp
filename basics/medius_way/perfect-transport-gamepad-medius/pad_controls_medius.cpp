// pad_controls_medius.cpp - живая самопроверка эталона medius_pad_transport.h. Мера "Windows" - XInputGetState (только в тестах).
//
//   pad_controls_medius.exe [--port COM5] режим
//     --check         только чтение, окна нет: версия, геймпад, состояние руки 2 с, счётчики. Ничего не нажимает
//     --auto          РУКИ УБРАТЬ, ~40 с: стики, триггеры, 14 кнопок через tap(), круг двумя стиками 1000/с, сторож стика, отпускание
//     --hand          ГЕЙМПАД В РУКИ, ~80 с: чтение руки, output() против Windows при масштабах, With / Against, Vector, замок кнопки
//     --extra         ГЕЙМПАД В РУКИ, ~15 с: счётчик нажатий A, замок кнопки (входит и в --hand)
//     --all           --auto, затем --hand
//     --rumble        добавка к --extra / --hand / --all: шаг с вибрацией (на геймпаде она должна быть включена)
//     --reconnect     ~40 с: держим A и правый стик, по надписи ВЫДЕРНУТЬ USB2 на 3-5 с и вернуть
//     --soak МИН      РУКИ УБРАТЬ: круг правым стиком 1000/с + RB tap раз в секунду, строка в минуту
//
// Старт по клику в окно (ждёт 300 с), Esc - выход. Пока открыт Steam, тест ждёт: его раскладка превращает стик в мышь.
// Код выхода: 0 - всё сошлось, 1 - есть несовпадения, 2 - ключи, 3 - есть незачётные шаги (рука не работала), 4 - прервано.
// GUIDE не жмём: откроет Game Bar.
#include "medius_pad_transport.h"

#include <mmsystem.h>
#include <tlhelp32.h>

#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
using namespace medius_pad;

struct XPad { WORD b; BYTE lt, rt; SHORT lx, ly, rx, ry; };
struct XState { DWORD packet; XPad g; };
typedef DWORD(WINAPI* XGet)(DWORD, XState*);
struct S { int64_t t; State s; };  // оси как у эталона (y вниз), триггеры Windows 0..255

static const struct { Button b; WORD x; const char* n; } kButtons[] = {{Button::A, 0x1000, "A"}, {Button::B, 0x2000, "B"},
    {Button::X, 0x4000, "X"}, {Button::Y, 0x8000, "Y"}, {Button::Back, 0x20, "BACK"}, {Button::Start, 0x10, "START"},
    {Button::LeftStick, 0x40, "LS"}, {Button::RightStick, 0x80, "RS"}, {Button::LeftShoulder, 0x100, "LB"}, {Button::RightShoulder, 0x200, "RB"},
    {Button::Up, 1, "UP"}, {Button::Down, 2, "DOWN"}, {Button::Left, 4, "LEFT"}, {Button::Right, 8, "RIGHT"}};

static Transport tx;
static std::mutex gm, tm;
static std::vector<S> W, O, H;  // Windows; output() эталона; рука
static std::atomic<int> slot{-1};
static std::atomic<bool> quit{false}, clicked{false};
static std::wstring hint, sub;
static std::vector<std::wstring> lines;
static HWND wnd;
static int bad = 0, idle = 0;
static bool rumbleStep = false;

static int64_t qpc() { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }
static double freqMs() { static const double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart) / 1000; }(); return f; }
static double msOf(int64_t t) { return double(t) / freqMs(); }
static int64_t ticks(double ms) { return int64_t(ms * freqMs()); }
static std::wstring wide(const char* s) { std::wstring w(1024, 0); w.resize(size_t(std::max(1, MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], 1024)) - 1)); return w; }
static void out(const char* f, ...) {
    char b[700]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("%s\n", b);
    std::lock_guard<std::mutex> g(tm); lines.push_back(wide(b)); if (lines.size() > 17) lines.erase(lines.begin());
}
static void say(const char* h, const char* s = "") { std::lock_guard<std::mutex> g(tm); hint = wide(h); sub = wide(s); }
static void wait(double ms) { const int64_t t = qpc(); while (!quit && msOf(qpc() - t) < ms) Sleep(1); }
static void waitUntil(int64_t t) { while (qpc() < t && !quit) { if (msOf(t - qpc()) > 3) Sleep(1); else YieldProcessor(); } }
static double pct(std::vector<double> v, double p) { if (v.empty()) return -1; std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, size_t(double(v.size()) * p))]; }
static void verdict(bool ok, const char* f, ...) {
    char b[600]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    if (!ok) ++bad;
    out("%s %s", ok ? "[+]" : "[-] НЕ СОШЛОСЬ:", b);
}

static void xthread() {
    HMODULE d = LoadLibraryA("xinput1_4.dll"); if (!d) return;
    const XGet get = reinterpret_cast<XGet>(reinterpret_cast<void*>(GetProcAddress(d, "XInputGetState")));
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    DWORD last = 0;
    while (!quit) {
        XState x{};
        if (slot < 0) {
            for (DWORD i = 0; i < 4 && slot < 0; ++i) if (!get(i, &x)) { slot = int(i); last = x.packet - 1; }
            if (slot < 0) Sleep(200);
            continue;
        }
        if (get(DWORD(slot.load()), &x)) { slot = -1; continue; }
        if (x.packet != last) {
            last = x.packet; S s{qpc(), {}};
            s.s.axis = {x.g.lx, -int(x.g.ly), x.g.rx, -int(x.g.ry), x.g.lt, x.g.rt};
            for (auto& k : kButtons) if (x.g.b & k.x) s.s.buttons |= bit(k.b);
            std::lock_guard<std::mutex> k(gm); W.push_back(s);
        }
        for (int i = 0; i < 40; ++i) YieldProcessor();
    }
}
static S lastW() { std::lock_guard<std::mutex> g(gm); return W.empty() ? S{} : W.back(); }
static size_t size(const std::vector<S>& v) { std::lock_guard<std::mutex> g(gm); return v.size(); }
static std::vector<S> cut(const std::vector<S>& v, size_t a) { std::lock_guard<std::mutex> g(gm); return std::vector<S>(v.begin() + ptrdiff_t(std::min(a, v.size())), v.end()); }
template <class F> static double until(int64_t t0, double maxMs, F ok) {  // мс от t0 до первого отчёта Windows, где ok()
    size_t i; { std::lock_guard<std::mutex> g(gm); i = W.size(); while (i && W[i - 1].t >= t0) --i; }
    while (!quit && msOf(qpc() - t0) < maxMs) {
        { std::lock_guard<std::mutex> g(gm); for (; i < W.size(); ++i) if (ok(W[i].s)) return msOf(W[i].t - t0); }
        YieldProcessor();
    }
    return -1;
}
static bool sameSticks(const State& a, const State& b, int tol = 2) { for (size_t i = 0; i < 4; ++i) if (abs(a.axis[i] - b.axis[i]) > tol) return false; return true; }
static bool sameTriggers(const State& w, const State& o) { return abs(w.axis[4] - o.axis[4] / 257) <= 1 && abs(w.axis[5] - o.axis[5] / 257) <= 1; }
static bool same(const State& w, const State& o) { return sameSticks(w, o) && sameTriggers(w, o) && (w.buttons | bit(Button::Guide)) == (o.buttons | bit(Button::Guide)); }
static unsigned losses(const MediusStats& a, const MediusStats& b) { return unsigned(uint16_t(b.tx_drops - a.tx_drops)) + (b.link_rx_drops - a.link_rx_drops) + (b.host_rx_drops - a.host_rx_drops); }

// ---- без рук ---------------------------------------------------------------------------------------------------
static void autoTest() {
    const char* H0 = "РУКИ УБРАТЬ: геймпад лежит, ничего не трогай";
    say(H0, "покой"); wait(1200);
    MediusStats q0{}, q1{}; tx.boardStats(q0);
    const State r = tx.hand();
    verdict(same(lastW().s, r), "покой: рука по плате L %d,%d R %d,%d, Windows то же", r.axis[0], r.axis[1], r.axis[2], r.axis[3]);
    for (Stick s : {Stick::Right, Stick::Left}) {
        say(H0, s == Stick::Left ? "левый стик" : "правый стик");
        const int P[][2] = {{12000, 0}, {-12000, 0}, {0, 12000}, {0, -12000}, {5000, -7000}, {65535, 0}, {-65535, -65535}, {0, 0}};
        std::vector<double> l; int n = 0;
        for (auto& p : P) {
            const int64_t t = qpc(); const bool sent = tx.setStick(s, p[0], p[1]); const State want = tx.output();
            const double ms = until(t, 300, [&](const State& w) { return same(w, want); }); wait(60);
            if (sent && ms >= 0 && same(lastW().s, tx.output())) { ++n; l.push_back(ms); }
            else out("    %d,%d: ждали %d,%d, Windows %d,%d", p[0], p[1], want.x(s), want.y(s), lastW().s.x(s), lastW().s.y(s));
        }
        verdict(n == 8, "%s стик: положений %d из 8, задержка медиана %.2f, макс %.2f мс", s == Stick::Left ? "левый" : "правый", n, pct(l, .5), pct(l, 1));
    }
    say(H0, "триггеры");
    for (Trigger g : {Trigger::Left, Trigger::Right}) {
        int n = 0; std::vector<double> l;
        for (int v : {65535, 32768, 8192, 0}) { const int64_t t = qpc(); tx.setTrigger(g, v); const State want = tx.output(); const double ms = until(t, 300, [&](const State& w) { return same(w, want); }); if (ms >= 0) { ++n; l.push_back(ms); } wait(50); }
        verdict(n == 4, "%s: значений %d из 4, задержка медиана %.2f мс", g == Trigger::Left ? "LT" : "RT", n, pct(l, .5));
    }
    say(H0, "кнопки: tap() 50 мс");
    std::vector<double> dn, hold; std::string miss;
    for (auto& k : kButtons) {
        const int64_t t = qpc(); tx.tap(k.b, 50);
        const double a = until(t, 300, [&](const State& w) { return w.buttons == (r.buttons | bit(k.b)); });
        const double z = a < 0 ? -1 : until(t + ticks(a) + 1, 300, [&](const State& w) { return w.buttons == r.buttons; });
        if (z < 0) miss += std::string(" ") + k.n; else { dn.push_back(a); hold.push_back(z); }
        wait(60); if (quit) return;
    }
    verdict(miss.empty() && pct(hold, 0) > 47 && pct(hold, 1) < 56, "кнопки: %zu из 14%s%s; нажатие %.2f мс, длительность в Windows %.1f-%.1f мс (задано 50)", dn.size(), miss.empty() ? "" : ", нет:", miss.c_str(), pct(dn, .5), pct(hold, 0), pct(hold, 1));
    say(H0, "оба стика кругом, 1000 тактов/с, 5 с");
    {
        std::vector<S> sent; const size_t a = size(W); const int64_t t0 = qpc() + ticks(3);
        for (int i = 0; i < 5000 && !quit; ++i) {
            waitUntil(t0 + ticks(i)); const double ph = 6.283185307 * i / 1000; const int64_t t = qpc();
            const int c = int(lround(14000 * cos(ph))), s = int(lround(14000 * sin(ph)));
            tx.setRightStick(c, s); tx.setLeftStick(-s, c); sent.push_back({t, tx.output()});
        }
        wait(40); const auto w = cut(W, a); tx.releaseStick(Stick::Left); tx.releaseStick(Stick::Right);
        size_t j = 0; int hit = 0; std::vector<double> l, gap;
        for (auto& c : sent) for (size_t k = j; k < w.size() && msOf(w[k].t - c.t) < 20; ++k) if (w[k].t >= c.t && sameSticks(w[k].s, c.s)) { ++hit; l.push_back(msOf(w[k].t - c.t)); j = k; break; }
        for (size_t k = 1; k < w.size(); ++k) gap.push_back(msOf(w[k].t - w[k - 1].t));
        verdict(hit > 4900, "круг двумя стиками: дошло точно %.2f %%, задержка %.2f / p99 %.2f мс, Windows %.0f отчётов/с, пауза макс %.1f мс, вызов макс %.0f мкс", 100.0 * hit / 5000, pct(l, .5), pct(l, .99), double(w.size()) / 5.04, pct(gap, 1), tx.stats().maxCallUs);
        wait(100);
    }
    say(H0, "сторож стика и отпускание");
    {
        tx.setStickTimeoutMs(100); const int64_t t = qpc(); tx.setRightStick(9000, 0);
        const double on = until(t, 300, [&](const State& w) { return w.axis[2] > 8000; }), off = on < 0 ? -1 : until(t + ticks(on) + 1, 1000, [&](const State& w) { return sameSticks(w, r); });
        tx.setStickTimeoutMs(0); verdict(off > 0 && on + off > 98 && on + off < 115, "сторож 100 мс: стик отпущен через %.1f мс", on + off);
        tx.setRightStick(15000, 0); tx.setTrigger(Trigger::Right, 65535); tx.press(Button::A); wait(200);
        const bool held = lastW().s.down(Button::A) && lastW().s.axis[2] > 14000 && lastW().s.axis[5] == 255;
        const int64_t t2 = qpc(); const bool ok = tx.releaseAll(); const double ms = until(t2, 500, [&](const State& w) { return same(w, r); });
        verdict(held && ok && ms >= 0, "releaseAll(): держали %s, плата подтвердила %s, Windows чист через %.2f мс", held ? "да" : "НЕТ", ok ? "да" : "НЕТ", ms);
    }
    tx.boardStats(q1); const auto st = tx.stats();
    verdict(losses(q0, q1) == 0 && !st.errors, "потери платы +%u, команд %llu, ошибок %llu, битых кадров от платы %llu", losses(q0, q1), (unsigned long long)st.commands, (unsigned long long)st.errors, (unsigned long long)st.crcDrops);
}

// Счётчик нажатий, замок кнопки (~15 с); с --rumble ещё вибрация
static void extraTest() {
    say("НАЖМИ И ОТПУСТИ КНОПКУ A 5 РАЗ", "7 секунд; нижняя кнопка справа");
    { const size_t a = size(W), h0 = size(H); const uint32_t p0 = tx.pressCount(Button::A); bool prev = lastW().s.down(Button::A); wait(7000); int edges = 0; for (auto& s : cut(W, a)) { edges += s.s.down(Button::A) && !prev; prev = s.s.down(Button::A); }
      const uint32_t n = tx.pressCount(Button::A) - p0; if (!edges && !n) { ++idle; out("[?] счётчик нажатий: A не видели ни Windows, ни плата (событий %zu) - не зачёт", size(H) - h0); } else verdict(int(n) == edges, "счётчик нажатий A: pressCount %u, Windows %d", n, edges); }
    if (quit) return;
    say("НАЖМИ A НЕСКОЛЬКО РАЗ", "5 секунд; кнопка A заблокирована: Windows не должна её увидеть");
    // Команда доходит до Windows за 1-2 мс: отчёты с A раньше 10 мс после замка - ещё старое состояние, позже - протечка
    { const bool was = tx.buttonDown(Button::A); const size_t a = size(W); const uint32_t p0 = tx.pressCount(Button::A); const int64_t tl = qpc(); tx.setButtonLock(Button::A, true); wait(5000); const uint32_t n = tx.pressCount(Button::A) - p0; int leak = 0, early = 0;
      for (auto& s : cut(W, a)) if (s.s.down(Button::A)) { const double ms = msOf(s.t - tl); if (ms < 10) ++early; else { ++leak; if (leak <= 8) out("    отчёт с A через %.1f мс после замка", ms); } }
      if (early || was) out("    в момент замка A была нажата: %s; отчётов с A в первые 10 мс: %d", was ? "да" : "нет", early);
      wait(300); tx.setButtonLock(Button::A, false);
      if (!n) { ++idle; out("[?] замок кнопки: A не нажимали - не зачёт"); } else verdict(!leak, "замок кнопки A: плата видела нажатий %u, Windows - отчётов с A %d", n, leak); }
    if (!rumbleStep) { say("МОЖНО ОТПУСТИТЬ"); wait(500); return; }
    say("ДЕРЖИ ГЕЙМПАД: СЕЙЧАС ВИБРАЦИЯ 1 СЕКУНДУ", "если почувствовал - нажми A, если нет - B (жду 10 с)");
    { const uint32_t a = tx.pressCount(Button::A), b = tx.pressCount(Button::B); wait(800); const bool s = tx.setRumble(40000, 40000); wait(1000); tx.releaseRumble(); const int64_t t = qpc(); while (!quit && msOf(qpc() - t) < 10000 && tx.pressCount(Button::A) == a && tx.pressCount(Button::B) == b) Sleep(10);
      if (tx.pressCount(Button::A) > a) verdict(s, "вибрация: рука почувствовала"); else if (tx.pressCount(Button::B) > b) verdict(false, "вибрация: рука НЕ почувствовала"); else { ++idle; out("[?] вибрация: ответа не было - не зачёт"); } }
    say("МОЖНО ОТПУСТИТЬ"); wait(500);
}

// ---- рука ------------------------------------------------------------------------------------------------------
// Каждый отчёт Windows против output(), посчитанного на события руки за 8 мс до него: лучшая ошибка правого стика.
static void compare(const char* name, size_t a, size_t o0, size_t h0) {
    const auto w = cut(W, a), o = cut(O, o0 ? o0 - 1 : 0), h = cut(H, h0); std::vector<double> e; double way = 0; size_t j = 0;
    for (auto& s : w) {
        while (j + 1 < o.size() && o[j + 1].t <= s.t + ticks(1)) ++j;
        if (o.empty() || o[j].t > s.t + ticks(1)) continue;
        double best = 1e9;
        for (size_t k = j + 1; k-- > 0;) { best = std::min(best, hypot(o[k].s.axis[2] - s.s.axis[2], o[k].s.axis[3] - s.s.axis[3])); if (msOf(s.t - o[k].t) > 8) break; }
        e.push_back(best);
    }
    for (size_t i = 1; i < h.size(); ++i) way += hypot(h[i].s.axis[2] - h[i - 1].s.axis[2], h[i].s.axis[3] - h[i - 1].s.axis[3]);
    if (way < 200000 || h.size() < 200) { ++idle; out("[?] %s: МАЛО ДВИЖЕНИЯ - не зачёт", name); return; }
    verdict(pct(e, .5) <= 3 && pct(e, .95) <= 60, "%s: ошибка output() медиана %.0f, p95 %.0f, p99 %.0f (событий руки %zu)", name, pct(e, .5), pct(e, .95), pct(e, .99), h.size());
}
static void handTest() {
    say("ВОДИ ОБА СТИКА, ЖМИ ТРИГГЕРЫ И КНОПКИ", "12 секунд; кнопку Xbox/Home не трогай");
    {
        const size_t a = size(W), o0 = size(O); wait(12000); const auto w = cut(W, a), o = cut(O, o0 ? o0 - 1 : 0); size_t j = 0; int hit = 0; std::string seen; uint64_t m = 0;
        for (auto& s : w) { while (j + 1 < o.size() && msOf(s.t - o[j + 1].t) > 25) ++j; for (size_t k = j; k < o.size() && msOf(o[k].t - s.t) < 10; ++k) if (same(s.s, o[k].s)) { ++hit; break; } m |= s.s.buttons; }
        for (auto& k : kButtons) if (m & bit(k.b)) seen += std::string(" ") + k.n;
        if (w.size() < 500) { ++idle; out("[?] чтение руки: Windows видел мало отчётов (%zu) - не зачёт", w.size()); }
        else verdict(hit * 100.0 / double(w.size()) > 98, "чтение руки: совпало %.2f %% из %zu отчётов Windows; кнопки:%s; потеряно событий %llu", 100.0 * hit / double(w.size()), w.size(), seen.empty() ? " не жали" : seen.c_str(), (unsigned long long)tx.hand().dropped);
    }
    const char* C = "КРУТИ ПРАВЫЙ СТИК КРУГАМИ БЕЗ ОСТАНОВКИ";
    say(C, "приготовься"); wait(2000);
    auto phase = [&](const char* n, auto setup) { if (quit) return; say(C, n); setup(); wait(400); const size_t a = size(W), o = size(O), h = size(H); wait(4000); compare(n, a, o, h); };
    const Stick R = Stick::Right;
    phase("рука 50 %", [&] { tx.setStickScale(R, Dir::Both, 50); });
    phase("рука заблокирована + инжект 9000,-5000", [&] { tx.setStickScale(R, Dir::Both, 0); tx.setRightStick(9000, -5000); });
    phase("сложение: рука 100 % + 6000,0", [&] { tx.setStickScale(R, Dir::Both, 100); tx.setRightStick(6000, 0); });
    phase("против инжекта 40 %, по осям", [&] { tx.setRightStick(6000, 4000); tx.setStickScale(R, Dir::Against, 40); });
    phase("против 40 % и по инжекту 130 %, Vector", [&] { tx.setBearing(20, true); tx.setStickScale(R, Dir::With, 130); });
    tx.releaseAll(); tx.unlockAll(); if (quit) return;
    extraTest();
}

// ---- обрыв USB2 -------------------------------------------------------------------------------------------------
static void reconnectTest() {
    say("РУКИ УБРАТЬ ОТ ГЕЙМПАДА", "держу A и правый стик"); wait(1000); const State r = tx.hand(); const auto s0 = tx.stats();
    tx.setRightStick(8000, 0); tx.press(Button::A); wait(500);
    auto held = [&](const State& w) { return w.down(Button::A) && abs(w.axis[2] - r.axis[2] - 8000) < 300; };
    verdict(held(lastW().s), "до обрыва: A и стик 8000 в Windows");
    say("ВЫДЕРНИ КАБЕЛЬ USB2 (СРЕДНИЙ), СЧИТАЙ ДО 4, ВСТАВЬ ОБРАТНО", "жду до 60 секунд");
    int64_t t = qpc(); while (!quit && tx.stats().linkLosses == s0.linkLosses && msOf(qpc() - t) < 60000) Sleep(1);
    if (tx.stats().linkLosses == s0.linkLosses) { ++idle; out("[?] обрыва не было - не зачёт"); tx.releaseAll(); return; }
    t = qpc(); out("связь пропала; геймпад в Windows %s", slot >= 0 ? "есть" : "ПРОПАЛ");
    const double rel = until(t - ticks(300), 3000, [&](const State& w) { return sameSticks(w, r) && !w.down(Button::A); });
    verdict(rel >= 0, "без связи плата отпустила сама (%.0f мс от обнаружения)", rel - 300);
    const bool lost = tx.press(Button::B); verdict(!lost, "нажатие B без связи: эталон ответил false");
    while (!quit && !tx.connected() && msOf(qpc() - t) < 60000) Sleep(1);
    verdict(tx.connected(), "связь вернулась через %.1f с", msOf(qpc() - t) / 1000); say("НИЧЕГО НЕ ТРОГАЙ", "проверяю возврат состояния");
    const double back = until(qpc() - ticks(500), 5000, held); wait(300);
    verdict(back >= 0, "A и стик снова в Windows"); verdict(!lastW().s.down(Button::B), "B, не ушедшая при обрыве, не нажалась потом");
    const int64_t z = qpc(); const bool ok = tx.releaseAll(); verdict(ok && until(z, 500, [&](const State& w) { return same(w, r); }) >= 0, "releaseAll() после обрыва; геймпад на плате %s", tx.padPresent() ? "есть" : "НЕТ");
}

static void soakTest(double minutes) {
    char s2[120]; snprintf(s2, sizeof s2, "долгий прогон %.0f мин; Esc - выход", minutes); say("ГЕЙМПАД НЕ ТРОГАТЬ, STEAM НЕ ОТКРЫВАТЬ", s2); wait(1000);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); MediusStats p{}; tx.boardStats(p); const auto b0 = tx.stats();
    const int64_t t0 = qpc(); std::deque<S> q; std::vector<S> pool; uint64_t sentN = 0, hitN = 0, wn = 0; double mGap = 0, mLag = 0; int64_t prev = 0; int minW = 1 << 30; { std::lock_guard<std::mutex> g(gm); W.clear(); }
    for (int64_t i = 0, sec = 0; sec < int64_t(minutes * 60) && !quit; ++sec) {
        for (int k = 0; k < 1000 && !quit; ++k, ++i) { waitUntil(t0 + ticks(double(i))); const double ph = 6.283185307 * k / 1000; const int64_t a = qpc(); tx.setRightStick(int(lround(14000 * cos(ph))), int(lround(14000 * sin(ph)))); q.push_back({a, tx.output()}); if (k == 200) tx.tap(Button::RightShoulder, 60); }
        std::vector<S> w; { std::lock_guard<std::mutex> g(gm); w.swap(W); if (O.size() > 100000) O.clear(); if (H.size() > 100000) H.clear(); if (!w.empty()) W.push_back(w.back()); }
        if (sec && !w.empty()) w.erase(w.begin());
        for (auto& x : w) { if (prev) mGap = std::max(mGap, msOf(x.t - prev)); prev = x.t; }
        wn += w.size(); if (sec) minW = std::min(minW, int(w.size())); pool.insert(pool.end(), w.begin(), w.end()); size_t j = 0;
        while (!q.empty() && msOf(qpc() - q.front().t) > 40) { ++sentN; for (size_t k = j; k < pool.size() && msOf(pool[k].t - q.front().t) < 30; ++k) if (pool[k].t >= q.front().t && sameSticks(pool[k].s, q.front().s)) { ++hitN; mLag = std::max(mLag, msOf(pool[k].t - q.front().t)); j = k; break; } q.pop_front(); }
        if (pool.size() > 400) pool.erase(pool.begin(), pool.end() - 200);
        if (w.size() < 500 && sec) verdict(false, "%lld-я с: Windows %zu отчётов, плата отвечает %d, геймпад на плате %d", (long long)sec, w.size(), int(tx.connected()), int(tx.padPresent()));
        if (sec % 60 == 59) { MediusStats n{}; tx.boardStats(n); const auto s = tx.stats(); out("%4lld мин: Windows мин %d/с, дошло %.2f %%, задержка макс %.2f, пауза макс %.1f мс, потери платы +%u, ошибок %llu, геймпад пропадал %llu", (long long)(sec + 1) / 60, minW, 100.0 * double(hitN) / double(std::max<uint64_t>(1, sentN)), mLag, mGap, losses(p, n), (unsigned long long)s.errors, (unsigned long long)s.padLosses); mGap = mLag = 0; minW = 1 << 30; }
    }
    MediusStats n{}; tx.boardStats(n); const auto s = tx.stats(); const bool ok = tx.releaseAll();
    verdict(ok && losses(p, n) == 0 && s.errors == b0.errors && s.padLosses == b0.padLosses && s.linkLosses == b0.linkLosses, "итог %.1f мин: Windows в среднем %.1f/с, дошло %.2f %%, потери платы +%u, отпущено %s", msOf(qpc() - t0) / 60000, double(wn) * 1000 / msOf(qpc() - t0), 100.0 * double(hitN) / double(std::max<uint64_t>(1, sentN)), losses(p, n), ok ? "да" : "НЕТ");
}

// ---- окно ------------------------------------------------------------------------------------------------------
static bool running(const wchar_t* n) { HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); PROCESSENTRY32W e{}; e.dwSize = sizeof e; bool r = false; for (BOOL k = Process32FirstW(s, &e); k; k = Process32NextW(s, &e)) r = r || !_wcsicmp(e.szExeFile, n); CloseHandle(s); return r; }
static bool ask(const char* h, const char* s) { clicked = false; say(h, s); const int64_t t = qpc(); while (!quit && !clicked && msOf(qpc() - t) < 300000) Sleep(10); return clicked && !quit; }
static void worker(std::string mode, double minutes) {
    if (running(L"steam.exe")) { say("ЗАКРОЙ STEAM: ПОЛНОСТЬЮ, ЧЕРЕЗ ТРЕЙ -> ВЫХОД", "тест ждёт сам"); while (!quit && running(L"steam.exe")) Sleep(300); }
    const char *LAY = "ПОЛОЖИ ГЕЙМПАД, РУКИ УБРАТЬ, КЛИКНИ МЫШЬЮ СЮДА", *TAKE = "ВОЗЬМИ ГЕЙМПАД В РУКИ И КЛИКНИ МЫШЬЮ СЮДА";
    bool started = false;
    if (mode != "--hand" && mode != "--extra") { if (ask(LAY, mode == "--soak" ? "дальше долгий прогон; Esc - выход" : "дальше делай то, что написано крупно; Esc - выход")) { started = true;
        if (slot < 0) verdict(false, "Windows не видит геймпад (XInput)"); else if (mode == "--soak") soakTest(minutes); else if (mode == "--reconnect") reconnectTest(); else autoTest(); } }
    if ((mode == "--hand" || mode == "--extra" || (mode == "--all" && started)) && !quit) {
        if (mode == "--all") WinExec("powershell -NoProfile -ExecutionPolicy Bypass -File ..\\..\\beep.ps1 -Count 2", SW_HIDE);
        if (ask(TAKE, "дальше делай то, что написано крупно, ~60 с; Esc - выход")) { started = true; if (slot < 0) verdict(false, "Windows не видит геймпад (XInput)"); else if (mode == "--extra") extraTest(); else handTest(); }
        else if (mode == "--all" && !quit) { ++idle; out("[?] часть с рукой не начата"); }
    }
    const bool cancelled = quit;
    const bool clean = tx.close(); if (started) verdict(clean, "close(): плата подтвердила, что инжекта нет");
    out("%s: несовпадений %d, незачётных шагов %d", !started ? "НЕ НАЧАТО (клика не было)" : cancelled ? "ПРЕРВАНО" : "ГОТОВО", bad, idle);
    if (cancelled || !started) bad = -1;
    say("ГОТОВО, спасибо", "окно закроется само"); if (!quit) wait(5000);
    PostMessageW(wnd, WM_CLOSE, 0, 0);
}
static void paint(HDC dc, RECT r) {
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))); SetBkMode(dc, TRANSPARENT);
    auto font = [](int h, int w, const wchar_t* n) { return CreateFontW(h, 0, 0, 0, w, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, n); };
    static HFONT big = font(34, 700, L"Segoe UI"), mid = font(22, 400, L"Segoe UI"), sm = font(16, 400, L"Consolas");
    RECT q{20, 14, r.right - 20, 60}; std::lock_guard<std::mutex> g(tm);
    SelectObject(dc, big); SetTextColor(dc, RGB(255, 210, 60)); DrawTextW(dc, hint.c_str(), -1, &q, DT_CENTER | DT_SINGLELINE);
    q = {20, 58, r.right - 20, 90}; SelectObject(dc, mid); SetTextColor(dc, RGB(210, 210, 210)); DrawTextW(dc, sub.c_str(), -1, &q, DT_CENTER | DT_SINGLELINE);
    const State w = lastW().s; State n; { std::lock_guard<std::mutex> k(gm); if (!H.empty()) n = H.back().s; }
    SelectObject(dc, GetStockObject(NULL_BRUSH)); SelectObject(dc, GetStockObject(DC_PEN));
    for (int i = 0; i < 2; ++i) {
        const int cx = r.right / 2 + (i ? 150 : -150), cy = 205, R = 95; SetDCPenColor(dc, RGB(90, 90, 90)); Ellipse(dc, cx - R, cy - R, cx + R, cy + R);
        auto dot = [&](const State& s, COLORREF c, int d) { const int x = cx + s.axis[size_t(2 * i)] * R / 32768, y = cy + s.axis[size_t(2 * i + 1)] * R / 32768; SetDCPenColor(dc, c); for (int k = d - 3; k <= d; ++k) Ellipse(dc, x - k, y - k, x + k, y + k); };
        dot(n, RGB(80, 160, 255), 12); dot(w, RGB(255, 140, 40), 6);
    }
    SelectObject(dc, sm); SetTextColor(dc, RGB(150, 150, 150)); q = {20, 304, r.right - 20, 324}; DrawTextW(dc, L"оранжевая точка - что получает Windows, синяя - рука по данным платы", -1, &q, DT_CENTER | DT_SINGLELINE);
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
static int check() {
    Sleep(2000); const auto h = tx.hand(); const auto s = tx.stats(); MediusHealth e{}; MediusStats b{}; MediusSpreadStatus sp{}; MediusRate rt{};
    printf("[%c] плата отвечает %s, геймпад на плате %s, поток руки живой %s\n", tx.connected() && tx.padPresent() && h.live ? '+' : '-', tx.connected() ? "да" : "НЕТ", tx.padPresent() ? "да" : "НЕТ", h.live ? "да" : "НЕТ");
    printf("[+] рука: L %d,%d R %d,%d LT %d RT %d, кнопки %llX, событий %llu, последнее %.0f мс назад\n", h.axis[0], h.axis[1], h.axis[2], h.axis[3], h.axis[4], h.axis[5], (unsigned long long)h.buttons, (unsigned long long)h.events, h.ageMs);
    const State o = tx.output(); printf("[%c] output() без инжекта = рука\n", o.axis == h.axis && o.buttons == h.buttons ? '+' : '-');
    if (tx.health(e) && tx.boardStats(b) && medius_device_query_spread(tx.handle(), &sp) == MEDIUS_STATUS_OK && medius_device_query_rate(tx.handle(), &rt) == MEDIUS_STATUS_OK)
        printf("[+] инжект %u, блокировки %u, tx_drops %u, link %u, host %u; Spread %u %%; период отчётов геймпада %u мкс, опрос клона %u мкс\n", e.injection_active, e.lock_on, b.tx_drops, b.link_rx_drops, b.host_rx_drops, sp.percent, rt.native_period_us, rt.poll_period_us);
    printf("[+] библиотека: кадров %llu / %llu, битых %llu, ошибок команд %llu\n", (unsigned long long)s.framesTx, (unsigned long long)s.framesRx, (unsigned long long)s.crcDrops, (unsigned long long)s.errors);
    const bool ok = tx.connected() && tx.padPresent() && h.live; const bool c = tx.close(); printf("[%c] закрыто, инжекта на плате нет: %s\n", c ? '+' : '-', c ? "да" : "НЕ ПОДТВЕРЖДЕНО"); return ok && c ? 0 : 1;
}
int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8); setvbuf(stdout, nullptr, _IONBF, 0); SetProcessDPIAware(); timeBeginPeriod(1);
    std::string port, mode; double minutes = 0;
    for (int i = 1; i < argc; ++i) { const std::string a = argv[i]; if (a == "--port" && i + 1 < argc) port = argv[++i]; else if (a == "--rumble") rumbleStep = true; else if (a == "--soak" && i + 1 < argc) { mode = a; minutes = atof(argv[++i]); } else if (a == "--check" || a == "--auto" || a == "--hand" || a == "--extra" || a == "--all" || a == "--reconnect") mode = a; else { mode.clear(); break; } }
    if (mode.empty() || (mode == "--soak" && minutes <= 0)) { puts("pad_controls_medius.exe [--port COM5] [--rumble] --check | --auto | --hand | --extra | --all | --reconnect | --soak МИН"); return 2; }
    W.reserve(1 << 18); O.reserve(1 << 18); H.reserve(1 << 18);
    tx.setHandCallback([](const State& h, const State& o) { const int64_t t = qpc(); std::lock_guard<std::mutex> g(gm); H.push_back({t, h}); O.push_back({t, o}); });
    std::string err; if (!tx.open(port, err)) { printf("[-] %s\n", err.c_str()); return 1; }
    printf("[+] %s\n", tx.info().c_str());
    if (mode == "--check") return check();
    WNDCLASSW c{}; c.lpfnWndProc = proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = L"padctl"; c.hCursor = LoadCursor(nullptr, IDC_ARROW); RegisterClassW(&c);
    wnd = CreateWindowExW(mode == "--soak" ? 0 : WS_EX_TOPMOST, L"padctl", L"medius: самопроверка транспорта геймпада", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, 120, 80, 1240, 690, nullptr, nullptr, c.hInstance, nullptr);
    SetForegroundWindow(wnd); SetTimer(wnd, 1, 16, nullptr);
    std::thread x(xthread), k(worker, mode, minutes); MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    quit = true; k.join(); x.join(); return bad < 0 ? 4 : bad ? 1 : idle ? 3 : 0;
}
