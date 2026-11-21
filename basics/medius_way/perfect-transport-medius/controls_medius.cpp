// Проверка кнопок и блокировок эталона medius_transport.h (плата на прошивке medius, НЕ MAKCU).
//
//   controls_medius.exe [--port COM5] --clicks     эталон сам жмёт 5 кнопок по 5 раз (удержание 50 мс); РУКУ НЕ ТРОГАТЬ.
//                                                  Windows видит нажатия (GetAsyncKeyState), поток руки CATCH - нет.
//   controls_medius.exe [--port COM5] --locks      часть 1: ВОДИТЬ КРУГАМИ - свобода / блок X / блок Y / блок X+Y / свобода
//                                                  по 3 с; часть 2: ЖАТЬ ЛЕВУЮ КНОПКУ - свобода / левая заблокирована /
//                                                  свобода по 4 с. Сравнивает руку (CATCH) с тем, что дошло до Windows.
//   controls_medius.exe [--port COM5] --tail [--dur 300,1000,3000,10000] [--trials 2]
//                                                  хвост инжекта; РУКУ НЕ ТРОГАТЬ. Круг move() раз в 1 мс заданной
//                                                  длины, три конца: обычный move / move + stopMovement() / мимо
//                                                  рендерера (setImmediate). Хвост - от возврата последнего move() до
//                                                  последнего сообщения Raw Input с движением; задержка - сдвиг, при
//                                                  котором путь Windows ближе всего к отправленному.
//   controls_medius.exe [--port COM5] --reconnect [--wait 120]
//                                                  переподключение: эталон держит инжектированную side2 и блокировку X
//                                                  руки, курсор крутит круги. Владелец ВЫДЁРГИВАЕТ USB2 (средний) на
//                                                  3-5 с и вставляет обратно, мышь не трогает. Смотрит: когда Windows
//                                                  видит side2 отпущенной (плата сама отпускает через 1 с тишины) и снова
//                                                  нажатой (библиотека повторила после переподключения), когда пошло
//                                                  движение, потом 4 с ВОДИТЬ МЫШЬЮ: поток руки жив, X заблокирован.
//
// Окно, клик для старта, ClipCursor и Raw Input - из basics/track_bench.h (курсор заперт в окне: клики эталона
// попадают в окно теста). Надписи окна и сообщения в чате должны совпадать.
//
// Сборка (папка эталона, medius_capi.dll рядом):
//   g++ -std=c++17 -O2 -Wall -Wextra -I ..\..\..\medius\medius-capi\include -I .. controls_medius.cpp medius_capi.dll
//       -lwinmm -lgdi32 -static-libgcc -static-libstdc++ -o controls_medius.exe
#include "medius_transport.h"

#include <algorithm>
#include <cstring>
#include <vector>

// Прослойка для track_bench.h: часы QPC и имена из заголовков MAKCU (в неиспользуемых здесь шаблонах). К прошивке
// MAKCU отношения не имеет.
namespace makcu {
namespace detail {
struct Qpc {
    static int64_t freq() {
        static const int64_t f = [] {
            LARGE_INTEGER v;
            QueryPerformanceFrequency(&v);
            return static_cast<int64_t>(v.QuadPart);
        }();
        return f;
    }
    static int64_t now() {
        LARGE_INTEGER v;
        QueryPerformanceCounter(&v);
        return v.QuadPart;
    }
    static int64_t fromUs(double us) { return static_cast<int64_t>(std::llround(us * static_cast<double>(freq()) / 1e6)); }
    static double toUs(int64_t ticks) { return static_cast<double>(ticks) * 1e6 / static_cast<double>(freq()); }
};
}  // namespace detail
enum class LockTarget { X, Y, XPos, XNeg, YPos, YNeg };
enum class MouseButton { Left };
inline uint16_t lockBit(LockTarget t) { return static_cast<uint16_t>(1u << static_cast<int>(t)); }
}  // namespace makcu

#include "track_bench.h"

namespace {

using namespace bench;
using medius_ref::Button;

std::string g_port;

const int kVk[5] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
const char* const kBtnName[5] = {"левая", "правая", "средняя", "side1", "side2"};

// Состояние кнопок в Windows (опрос раз в 1 мс): фронты нажатия и длительности удержания.
struct WinButtons {
    bool down[5] = {};
    int64_t since[5] = {};
    int presses[5] = {};
    std::vector<double> holdMs[5];
    void poll() {
        const int64_t now = Q::now();
        for (int b = 0; b < 5; ++b) {
            const bool d = (GetAsyncKeyState(kVk[b]) & 0x8000) != 0;
            if (d && !down[b]) {
                ++presses[b];
                since[b] = now;
            } else if (!d && down[b]) {
                holdMs[b].push_back(Q::toUs(now - since[b]) / 1000.0);
            }
            down[b] = d;
        }
    }
};

// Фронты нажатия по потоку руки (CATCH).
struct PhysButtons {
    uint8_t last = 0;
    int presses[5] = {};
    void poll(const medius_ref::Transport& tx) {
        const uint8_t m = tx.physicalButtons();
        for (int b = 0; b < 5; ++b) {
            if ((m & (1u << b)) && !(last & (1u << b))) ++presses[b];
        }
        last = m;
    }
};

bool openTx(medius_ref::Transport& tx) {
    std::string err;
    if (!tx.open(g_port, err)) {
        std::printf("[-] %s\n", err.c_str());
        return false;
    }
    std::printf("[+] %s\n", tx.info().c_str());
    if (!tx.startPhysical()) {
        std::printf("[-] поток руки (CATCH) не включился\n");
        return false;
    }
    return true;
}

int runClicks() {
    medius_ref::Transport tx;
    if (!openTx(tx)) return 1;
    say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"тест кликает сам: 5 кнопок по 5 раз; Esc - досрочно");
    sleepMs(1000.0);
    WinButtons win;
    PhysButtons phys;
    const int kRepeat = 5;
    const double kHoldMs = 50.0, kGapMs = 250.0;
    int sent[5] = {};
    bool fail = false;
    auto idle = [&](double ms) {
        const int64_t end = Q::now() + Q::fromUs(ms * 1000.0);
        while (Q::now() < end && !g_stop.load()) {
            win.poll();
            phys.poll(tx);
            sleepMs(1.0);
        }
    };
    for (int b = 0; b < 5 && !g_stop.load(); ++b) {
        for (int r = 0; r < kRepeat && !g_stop.load(); ++r) {
            if (!tx.press(static_cast<Button>(b))) fail = true;
            idle(kHoldMs);
            if (!tx.release(static_cast<Button>(b))) fail = true;
            ++sent[b];
            idle(kGapMs);
        }
    }
    idle(200.0);
    tx.close();
    say(L"ГОТОВО");
    std::printf("кнопка   | отправлено | Windows нажатий | удержание в Windows, мс (мин/макс) | CATCH нажатий | итог\n");
    int bad = 0;
    for (int b = 0; b < 5; ++b) {
        double mn = 0, mx = 0;
        if (!win.holdMs[b].empty()) {
            mn = *std::min_element(win.holdMs[b].begin(), win.holdMs[b].end());
            mx = *std::max_element(win.holdMs[b].begin(), win.holdMs[b].end());
        }
        const bool ok = win.presses[b] == sent[b] && phys.presses[b] == 0;
        bad += ok ? 0 : 1;
        std::printf("%-8s | %10d | %15d | %15.1f / %-15.1f | %13d | %s\n", kBtnName[b], sent[b], win.presses[b], mn, mx, phys.presses[b],
            ok ? "OK" : (phys.presses[b] ? "CATCH видел нажатия - трогали мышь?" : "НЕ СОВПАЛО"));
    }
    if (fail) std::printf("[-] библиотека вернула ошибку на press/release: %s\n", medius_ref::statusName(tx.stats().lastError));
    std::printf("итог: %s\n", bad == 0 && !fail ? "все клики дошли до Windows, поток руки их не видел (инжект, не рука)" : "есть расхождения");
    return bad == 0 && !fail ? 0 : 3;
}

// Сумма |dx|, |dy| сообщений Raw Input на [a, z).
std::pair<int64_t, int64_t> rawL1(int64_t a, int64_t z) {
    const size_t n = g_rawN.load(std::memory_order_acquire);
    int64_t x = 0, y = 0;
    for (size_t i = 0; i < n; ++i) {
        if (g_raw[i].t >= a && g_raw[i].t < z) {
            x += std::abs(g_raw[i].dx);
            y += std::abs(g_raw[i].dy);
        }
    }
    return {x, y};
}

int runLocks() {
    medius_ref::Transport tx;
    if (!openTx(tx)) return 1;
    // Рука по CATCH: |dx|, |dy| с отметкой времени (колбэк из потока приёма).
    std::mutex cm;
    std::vector<std::pair<int64_t, std::pair<int, int>>> cat;
    cat.reserve(1 << 18);
    tx.stopPhysical();
    tx.startPhysical([&](int dx, int dy, int64_t q) {
        std::lock_guard<std::mutex> g(cm);
        cat.push_back({q, {dx, dy}});
    });
    auto catL1 = [&](int64_t a, int64_t z) {
        std::lock_guard<std::mutex> g(cm);
        int64_t x = 0, y = 0;
        for (const auto& e : cat) {
            if (e.first >= a && e.first < z) {
                x += std::abs(e.second.first);
                y += std::abs(e.second.second);
            }
        }
        return std::pair<int64_t, int64_t>{x, y};
    };
    struct Phase {
        const wchar_t* small;
        const char* name;
        bool lx, ly;
        int64_t a = 0, z = 0;
        bool focusLost = false;
    };
    Phase axes[] = {
        {L"свободно", "свободно", false, false},
        {L"X заблокирован: курсор ходит только вверх-вниз", "блок X", true, false},
        {L"Y заблокирован: курсор ходит только влево-вправо", "блок Y", false, true},
        {L"X и Y заблокированы: курсор стоит", "блок X+Y", true, true},
        {L"свободно", "свободно", false, false},
    };
    say(L"ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ", L"подготовка");
    sleepMs(1500.0);
    for (auto& p : axes) {
        if (g_stop.load()) break;
        say(L"ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ", p.small);
        tx.setLock(medius_ref::Axis::X, medius_ref::Dir::Both, p.lx);
        tx.setLock(medius_ref::Axis::Y, medius_ref::Dir::Both, p.ly);
        p.a = Q::now() + Q::fromUs(150000.0);  // запас на команду и хвост предыдущей фазы
        p.z = Q::now() + Q::fromUs(3000000.0);
        while (Q::now() < p.z && !g_stop.load()) {
            if (!foreground()) p.focusLost = true;
            sleepMs(5.0);
        }
    }
    tx.setLock(medius_ref::Axis::X, medius_ref::Dir::Both, false);
    tx.setLock(medius_ref::Axis::Y, medius_ref::Dir::Both, false);

    // Часть 2: левая кнопка.
    struct BPhase {
        const wchar_t* small;
        const char* name;
        bool locked;
        int win = 0, phys = 0;
    };
    BPhase bph[] = {
        {L"свободно: нажатия доходят", "свободно", false},
        {L"левая заблокирована: нажатия НЕ доходят", "левая заблокирована", true},
        {L"свободно: нажатия доходят", "свободно", false},
    };
    WinButtons win;
    PhysButtons phys;
    for (auto& p : bph) {
        if (g_stop.load()) break;
        say(L"ЖМИТЕ ЛЕВУЮ КНОПКУ МЫШИ, МЫШЬ НЕ ДВИГАЙТЕ", p.small);
        tx.setButtonLock(Button::Left, p.locked);
        const int w0 = win.presses[0], c0 = phys.presses[0];
        const int64_t z = Q::now() + Q::fromUs(4000000.0);
        while (Q::now() < z && !g_stop.load()) {
            win.poll();
            phys.poll(tx);
            sleepMs(1.0);
        }
        p.win = win.presses[0] - w0;
        p.phys = phys.presses[0] - c0;
    }
    tx.setButtonLock(Button::Left, false);
    tx.close();
    say(L"ГОТОВО");

    std::printf("часть 1, оси  | рука CATCH |X|,|Y| | дошло до Windows |X|,|Y| | доля X, %% | доля Y, %% | ждём        | замечания\n");
    int bad = 0;
    for (const auto& p : axes) {
        if (!p.z) continue;
        const auto c = catL1(p.a, p.z);
        const auto r = rawL1(p.a, p.z);
        const double sx = c.first ? 100.0 * static_cast<double>(r.first) / static_cast<double>(c.first) : 0.0;
        const double sy = c.second ? 100.0 * static_cast<double>(r.second) / static_cast<double>(c.second) : 0.0;
        const bool enough = c.first > 300 && c.second > 300;
        const bool ok = enough && (p.lx ? sx < 1.0 : sx > 95.0) && (p.ly ? sy < 1.0 : sy > 95.0);
        if (enough && !ok) ++bad;
        std::printf("%-13s | %9lld,%-9lld | %13lld,%-13lld | %9.1f | %9.1f | X %s, Y %s | %s%s\n", p.name, static_cast<long long>(c.first),
            static_cast<long long>(c.second), static_cast<long long>(r.first), static_cast<long long>(r.second), sx, sy, p.lx ? "0" : "100",
            p.ly ? "0" : "100", enough ? (ok ? "OK" : "НЕ СОВПАЛО") : "мало движения руки - не зачётно",
            p.focusLost ? "; окно теряло фокус" : "");
    }
    std::printf("часть 2, кнопка      | нажатий рукой (CATCH) | дошло до Windows | ждём | итог\n");
    for (const auto& p : bph) {
        const bool enough = p.phys > 0;
        const bool ok = enough && (p.locked ? p.win == 0 : p.win == p.phys);
        if (enough && !ok) ++bad;
        std::printf("%-20s | %21d | %16d | %s | %s\n", p.name, p.phys, p.win, p.locked ? "0" : "столько же", enough ? (ok ? "OK" : "НЕ СОВПАЛО") : "нажатий не было - не зачётно");
    }
    std::printf("итог: %s\n", bad ? "есть расхождения" : "расхождений нет (смотри «не зачётно»)");
    return bad ? 3 : 0;
}

// ---- --tail ------------------------------------------------------------------------------
std::vector<int> g_tailDur = {300, 1000, 3000, 10000};
int g_tailTrials = 2;

const char* renderName(uint8_t m) {
    switch (m) {
    case MEDIUS_RENDER_MODE_OFF: return "Off";
    case MEDIUS_RENDER_MODE_STOCK: return "Stock";
    case MEDIUS_RENDER_MODE_DESPIKED: return "De-spiked";
    case MEDIUS_RENDER_MODE_UNSMOOTHED: return "Unsmoothed";
    default: return "?";
    }
}

double median(std::vector<double> v) {
    if (v.empty()) return -1.0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

int runTail() {
    medius_ref::Transport tx;
    std::string err;
    if (!tx.open(g_port, err)) {
        std::printf("[-] %s\n", err.c_str());
        return 1;
    }
    std::printf("[+] %s\n", tx.info().c_str());
    {
        MediusDevice* d = tx.handle();
        MediusRenderStatus r{};
        MediusSpreadStatus s{};
        bool riding = false;
        uint32_t rideMs = 0;
        const bool okR = medius_device_query_render(d, &r) == MEDIUS_STATUS_OK;
        const bool okS = medius_device_query_spread(d, &s) == MEDIUS_STATUS_OK;
        const bool okM = medius_device_query_movement_riding(d, &riding, &rideMs) == MEDIUS_STATUS_OK;
        std::printf("[+] Render %s%s, профиль %s; Spread %u %% (span %u мкс); Movement riding %s\n", okR ? renderName(r.mode) : "?",
            okR ? (r.full ? " (и рука)" : " (только инжект)") : "", okR ? (r.ready ? "выучен" : "НЕ выучен - рендерер ещё не работает") : "?",
            okS ? s.percent : 0u, okS ? s.span_us : 0u, okM ? (riding ? ("вкл, окно " + std::to_string(rideMs) + " мс").c_str() : "выкл") : "?");
    }
    say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"курсор будет описывать круги; Esc - досрочно");
    sleepMs(1500.0);

    struct Variant {
        const char* name;
        bool stop, immediate;
        std::vector<double> tails, delays;
        int pathBad = 0, runs = 0;
    };
    Variant vars[] = {{"move", false, false, {}, {}, 0, 0}, {"move+stop", true, false, {}, {}, 0, 0}, {"now", false, true, {}, {}, 0, 0}};
    std::printf("вариант   | длит., мс | отправлено X,Y | Windows X,Y | записей / сообщений | первый отчёт, мс | задержка, мс | "
                "хвост, мс / сообщений после | макс. промежуток, мс | фокус\n");
    int moveErr = 0;
    for (int dur : g_tailDur) {
        for (int trial = 0; trial < g_tailTrials && !g_stop.load(); ++trial) {
            for (auto& v : vars) {
                if (g_stop.load()) break;
                tx.setImmediate(v.immediate);
                // Отправленное: время возврата move() и сумма с начала.
                std::vector<int64_t> st;
                std::vector<int64_t> sx, sy;
                st.reserve(static_cast<size_t>(dur) + 4);
                sx.reserve(static_cast<size_t>(dur) + 4);
                sy.reserve(static_cast<size_t>(dur) + 4);
                double phase = 0.0, fx = 0.0, fy = 0.0;
                int64_t cx = 0, cy = 0, pendX = 0, pendY = 0;
                bool focus = true;
                const int64_t tA = Q::now();
                int64_t due = tA;
                for (int tick = 0; tick < dur && !g_stop.load(); ++tick) {
                    spinUntil(due);
                    due += Q::fromUs(1000.0);
                    const double r = 120.0, w = 2.0 * 3.14159265358979 / 300.0;
                    fx += -r * w * std::sin(phase);
                    fy += r * w * std::cos(phase);
                    phase += w;
                    const int64_t ix = std::llround(fx), iy = std::llround(fy);
                    fx -= static_cast<double>(ix);
                    fy -= static_cast<double>(iy);
                    pendX += ix;
                    pendY += iy;
                    if (!pendX && !pendY) continue;
                    if (tx.move(static_cast<int32_t>(pendX), static_cast<int32_t>(pendY))) {
                        cx += pendX;
                        cy += pendY;
                        pendX = pendY = 0;
                        st.push_back(Q::now());
                        sx.push_back(cx);
                        sy.push_back(cy);
                    } else {
                        ++moveErr;
                    }
                    if ((tick & 63) == 0 && !foreground()) focus = false;
                }
                if (st.empty()) continue;
                const int64_t tEnd = st.back();
                if (v.stop) tx.stopMovement();
                sleepMs(400.0);
                if (!foreground()) focus = false;
                const Track tr = buildTrack(tA, Q::now());
                // Хвост, первый отчёт, промежутки.
                int64_t firstT = 0, lastT = 0, prevT = 0;
                size_t after = 0, msgs = 0;
                double maxGap = 0.0;
                for (size_t i = 0; i < tr.t.size(); ++i) {
                    if (!tr.dx[i] && !tr.dy[i]) continue;
                    ++msgs;
                    if (!firstT) firstT = tr.t[i];
                    if (prevT) maxGap = std::max(maxGap, Q::toUs(tr.t[i] - prevT) / 1000.0);
                    prevT = lastT = tr.t[i];
                    if (tr.t[i] > tEnd) ++after;
                }
                const double tail = lastT ? Q::toUs(lastT - tEnd) / 1000.0 : -1.0;
                // Задержка: сдвиг d (0..20 мс, шаг 0.25), при котором сумма |Windows(t) - отправлено(t - d)| по сообщениям
                // минимальна.
                double bestD = -1.0, bestE = 1e300;
                for (double d = 0.0; d <= 20.0; d += 0.25) {
                    const int64_t dq = Q::fromUs(d * 1000.0);
                    double e = 0.0;
                    for (size_t i = 0; i < tr.t.size(); ++i) {
                        const int64_t at = tr.t[i] - dq;
                        const size_t k = static_cast<size_t>(std::upper_bound(st.begin(), st.end(), at) - st.begin());
                        const int64_t ex = k ? sx[k - 1] : 0, ey = k ? sy[k - 1] : 0;
                        e += static_cast<double>(std::llabs(tr.cx[i + 1] - ex) + std::llabs(tr.cy[i + 1] - ey));
                    }
                    if (e < bestE) {
                        bestE = e;
                        bestD = d;
                    }
                }
                const bool pathOk = tr.cx.back() == cx && tr.cy.back() == cy;
                ++v.runs;
                if (!pathOk) ++v.pathBad;
                // stopMovement() выбрасывает недоставленное (замер 2026-11-21: ~5 мс движения) - расхождение ожидаемо.
                char note[96] = "";
                if (!pathOk) {
                    std::snprintf(note, sizeof(note), v.stop ? "  отброшено stopMovement %+lld,%+lld" : "  <-- путь не совпал (мышь трогали?) %+lld,%+lld",
                        static_cast<long long>(cx - tr.cx.back()), static_cast<long long>(cy - tr.cy.back()));
                }
                if (focus) {
                    v.tails.push_back(tail);
                    v.delays.push_back(bestD);
                }
                std::printf("%-9s | %9d | %+5lld,%+5lld | %+5lld,%+5lld | %7zu / %-7zu | %6.2f | %5.2f | %6.2f / %zu | %6.2f | %s%s\n", v.name, dur,
                    static_cast<long long>(cx), static_cast<long long>(cy), static_cast<long long>(tr.cx.back()),
                    static_cast<long long>(tr.cy.back()), st.size(), msgs, firstT ? Q::toUs(firstT - st.front()) / 1000.0 : -1.0, bestD, tail,
                    after, maxGap, focus ? "да" : "НЕТ - не зачётно", note);
            }
        }
    }
    tx.setImmediate(false);
    const auto s = tx.stats();
    tx.close();
    say(L"ГОТОВО");
    std::printf("итог по вариантам (только прогоны с окном в фокусе):\n");
    for (const auto& v : vars) {
        const double mx = v.tails.empty() ? -1.0 : *std::max_element(v.tails.begin(), v.tails.end());
        std::printf("  %-9s: хвост медиана %.2f мс, max %.2f мс; задержка медиана %.2f мс; путь %s %d из %d\n", v.name, median(v.tails), mx,
            median(v.delays), v.stop ? "короче отправленного (выброшено)" : "не совпал", v.pathBad, v.runs);
    }
    std::printf("move(): %llu, ошибок %d, самый долгий вызов %.0f мкс; библиотека: CRC-отбросов %llu, переподключений %llu, перезапусков чипа %llu\n",
        static_cast<unsigned long long>(s.moves), moveErr, s.maxCallUs, static_cast<unsigned long long>(s.crcDrops),
        static_cast<unsigned long long>(s.reconnects), static_cast<unsigned long long>(s.restarts));
    return moveErr ? 3 : 0;
}

// ---- --reconnect -------------------------------------------------------------------------
double g_reconnectWaitS = 120.0;

int runReconnect() {
    medius_ref::Transport tx;
    if (!openTx(tx)) return 1;
    // Рука по CATCH с отметкой времени (для фазы «водите» после переподключения).
    std::mutex cm;
    std::vector<std::pair<int64_t, std::pair<int, int>>> cat;
    cat.reserve(1 << 18);
    tx.stopPhysical();
    tx.startPhysical([&](int dx, int dy, int64_t q) {
        std::lock_guard<std::mutex> g(cm);
        cat.push_back({q, {dx, dy}});
    });
    const bool pressOk = tx.press(Button::Side2);
    const bool lockOk = tx.setLock(medius_ref::Axis::X, medius_ref::Dir::Both, true);
    std::printf("[+] side2 нажата инжектом: %s; блокировка X руки: %s\n", pressOk ? "да" : "НЕТ", lockOk ? "да" : "НЕТ");
    say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"подготовка: курсор крутит круги");

    // Журнал событий по времени.
    const int64_t t0 = Q::now();
    auto sec = [&](int64_t t) { return Q::toUs(t - t0) / 1e6; };
    auto side2Down = [] { return (GetAsyncKeyState(VK_XBUTTON2) & 0x8000) != 0; };
    int64_t tFirstErr = 0, tLastErr = 0, tReconn = 0, tFirstOkAfter = 0, tSide2Up = 0, tSide2DownAgain = 0, tRawAfter = 0;
    bool side2BeforeDown = false;
    uint64_t errors = 0, okBefore = 0, okAfter = 0;
    const uint64_t rc0 = tx.stats().reconnects, rs0 = tx.stats().restarts;
    MediusStatus firstErrStatus = MEDIUS_STATUS_OK;
    double maxCallDuringUs = 0.0;
    std::vector<int64_t> afterT;  // QPC возврата move() после переподключения
    std::vector<std::pair<int64_t, int64_t>> afterSum;
    int64_t afterX = 0, afterY = 0;

    double phase = 0.0, fx = 0.0, fy = 0.0;
    int64_t pendX = 0, pendY = 0;
    int64_t due = Q::now();
    int64_t prompted = 0;
    int64_t lastLog = Q::now();
    const int64_t giveUp = Q::now() + Q::fromUs(g_reconnectWaitS * 1e6);
    bool done = false;
    uint64_t tick = 0;
    while (!g_stop.load() && !done) {
        spinUntil(due);
        due += Q::fromUs(1000.0);
        if (Q::now() > due + Q::fromUs(50000.0)) due = Q::now();  // move висел (переподключение) - не догонять пачкой
        ++tick;
        const int64_t now = Q::now();
        if (!prompted && sec(now) > 2.0) {
            side2BeforeDown = side2Down();
            say(L"ВЫДЕРНИТЕ USB2 (СРЕДНИЙ) НА 3-5 С И ВСТАВЬТЕ ОБРАТНО", L"мышь не трогать; курсор крутит круги");
            std::printf("[ ] %.1f с: просьба выдернуть USB2; side2 в Windows сейчас %s\n", sec(now), side2BeforeDown ? "нажата" : "НЕ нажата");
            prompted = now;
        }
        const double r = 120.0, w = 2.0 * 3.14159265358979 / 300.0;
        fx += -r * w * std::sin(phase);
        fy += r * w * std::cos(phase);
        phase += w;
        const int64_t ix = std::llround(fx), iy = std::llround(fy);
        fx -= static_cast<double>(ix);
        fy -= static_cast<double>(iy);
        pendX += ix;
        pendY += iy;
        if (pendX || pendY) {
            const int64_t a = Q::now();
            const bool ok = tx.move(static_cast<int32_t>(pendX), static_cast<int32_t>(pendY));
            const int64_t z = Q::now();
            if (tFirstErr && !tFirstOkAfter) maxCallDuringUs = std::max(maxCallDuringUs, Q::toUs(z - a));
            if (ok) {
                if (tFirstErr) {
                    // Все удачные move после первой ошибки; в итог идут только те, что после последней ошибки.
                    if (tReconn && !tFirstOkAfter) tFirstOkAfter = z;
                    ++okAfter;
                    afterX += pendX;
                    afterY += pendY;
                    afterT.push_back(z);
                    afterSum.push_back({afterX, afterY});
                } else {
                    ++okBefore;
                }
            } else {
                ++errors;
                if (!tFirstErr) {
                    tFirstErr = z;
                    firstErrStatus = tx.stats().lastError;
                    std::printf("[ ] %.2f с: первая ошибка move: %s\n", sec(z), medius_ref::statusName(firstErrStatus));
                    say(L"USB2 ВЫДЕРНУТ - ВСТАВЬТЕ ЕГО ОБРАТНО", L"мышь не трогать");
                }
                tLastErr = z;
            }
            pendX = pendY = 0;  // при ошибке дельта пропадает: путь после переподключения считаем отдельно
        }
        // Состояние side2 в Windows.
        if (prompted) {
            const bool d = side2Down();
            if (!d && !tSide2Up && side2BeforeDown) {
                tSide2Up = now;
                std::printf("[ ] %.2f с: side2 в Windows отпущена (%s)\n", sec(now),
                    tFirstErr ? (std::to_string(static_cast<int>(Q::toUs(now - tFirstErr) / 1000.0)) + " мс после первой ошибки move").c_str()
                              : "ошибок move ещё не было");
            }
            if (d && tSide2Up && !tSide2DownAgain) {
                tSide2DownAgain = now;
                std::printf("[ ] %.2f с: side2 в Windows снова нажата\n", sec(now));
            }
        }
        if ((tick & 15) == 0 && !tReconn && prompted) {
            const auto s = tx.stats();
            if (s.reconnects > rc0) {
                tReconn = Q::now();
                std::printf("[ ] %.2f с: библиотека переподключилась (счётчик %llu), от первой ошибки move %.2f с\n", sec(tReconn),
                    static_cast<unsigned long long>(s.reconnects - rc0), tFirstErr ? Q::toUs(tReconn - tFirstErr) / 1e6 : -1.0);
                say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"переподключилось, проверка 5 с");
            }
        }
        if (now - lastLog > Q::fromUs(1e6)) {
            lastLog = now;
            const auto s = tx.stats();
            std::printf("    %.0f с: move ok до %llu / после %llu, ошибок %llu, side2 %s, переподключений %llu, Raw сообщений %zu\n", sec(now),
                static_cast<unsigned long long>(okBefore), static_cast<unsigned long long>(okAfter), static_cast<unsigned long long>(errors),
                side2Down() ? "нажата" : "отпущена", static_cast<unsigned long long>(s.reconnects - rc0), g_rawN.load());
        }
        if (tReconn && now - tReconn > Q::fromUs(5e6)) done = true;
        if (!tReconn && now > giveUp) {
            std::printf("[-] за %.0f с переподключения не было (%s)\n", g_reconnectWaitS, tFirstErr ? "USB2 выдернули, библиотека не вернулась" : "ошибок move не было - USB2 не выдергивали?");
            break;
        }
    }
    const int64_t tInjEnd = Q::now();
    sleepMs(300.0);
    // Движение в Windows после переподключения.
    double pathErr = -1.0;
    if (tReconn) {
        const Track tr = buildTrack(tReconn, Q::now());
        for (size_t i = 0; i < tr.t.size(); ++i) {
            if ((tr.dx[i] || tr.dy[i]) && tr.t[i] > tReconn) {
                tRawAfter = tr.t[i];
                break;
            }
        }
        // Путь после переподключения: удачные move после последней ошибки против Windows с момента первого из них.
        size_t k0 = 0;
        while (k0 < afterT.size() && afterT[k0] <= tLastErr) ++k0;
        if (k0 < afterT.size()) {
            const int64_t base = Q::fromUs(1.0);
            const Track t2 = buildTrack(afterT[k0] - base, Q::now());
            const int64_t bx = k0 ? afterSum[k0 - 1].first : 0, by = k0 ? afterSum[k0 - 1].second : 0;
            pathErr = static_cast<double>(std::llabs(t2.cx.back() - (afterSum.back().first - bx)) + std::llabs(t2.cy.back() - (afterSum.back().second - by)));
            if (k0) std::printf("[ ] удачных move между первой и последней ошибкой: %zu (в путь не входят)\n", k0);
        }
    }
    (void)tInjEnd;

    // Фаза руки: поток CATCH после переподключения и блокировка X.
    // Ждёт начала движения руки до 30 с (по Raw Input любого устройства или по CATCH), затем меряет 4 с. Так видно и
    // «не водили», и «водили, а поток CATCH после переподключения молчит».
    int64_t hA = 0, hZ = 0;
    bool handStarted = false;
    if (tReconn && !g_stop.load()) {
        say(L"ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ", L"X заблокирован: курсор должен ходить только вверх-вниз");
        Beep(1000, 180);
        Sleep(120);
        Beep(1000, 180);
        const size_t raw0 = g_rawN.load(std::memory_order_acquire);
        size_t cat0;
        {
            std::lock_guard<std::mutex> g(cm);
            cat0 = cat.size();
        }
        const int64_t until = Q::now() + Q::fromUs(30e6);
        while (Q::now() < until && !g_stop.load()) {
            const size_t rn = g_rawN.load(std::memory_order_acquire);
            size_t moving = 0;
            for (size_t i = raw0; i < rn; ++i) moving += (g_raw[i].dx || g_raw[i].dy) ? 1 : 0;
            size_t cn;
            {
                std::lock_guard<std::mutex> g(cm);
                cn = cat.size();
            }
            if (moving > 30 || cn - cat0 > 30) {
                handStarted = true;
                break;
            }
            sleepMs(10.0);
        }
        hA = Q::now();
        if (handStarted) sleepMs(4000.0);
        hZ = Q::now();
        std::printf("[ ] рука %s\n", handStarted ? "пошла, мерили 4 с" : "за 30 с не двигалась");
    }
    const bool side2End = side2Down();
    tx.release(Button::Side2);
    tx.setLock(medius_ref::Axis::X, medius_ref::Dir::Both, false);
    sleepMs(100.0);
    const bool side2AfterRelease = side2Down();
    const auto phys = tx.physical();
    const auto s = tx.stats();
    tx.close();
    say(L"ГОТОВО");

    auto ms = [&](int64_t a, int64_t b) { return (a && b) ? Q::toUs(b - a) / 1000.0 : -1.0; };
    std::printf("\nитог переподключения:\n");
    std::printf("  move до обрыва %llu, ошибок %llu (первая: %s), после переподключения %llu; самый долгий move во время обрыва %.1f мс\n",
        static_cast<unsigned long long>(okBefore), static_cast<unsigned long long>(errors), medius_ref::statusName(firstErrStatus),
        static_cast<unsigned long long>(okAfter), maxCallDuringUs / 1000.0);
    std::printf("  обрыв -> переподключение библиотеки: %.0f мс (это включает время, пока кабель был выдернут)\n", ms(tFirstErr, tReconn));
    std::printf("  последняя ошибка move -> переподключение: %.0f мс; переподключение -> первый удачный move: %.0f мс\n", ms(tLastErr, tReconn),
        ms(tReconn, tFirstOkAfter));
    std::printf("  переподключение -> первое движение в Windows: %.1f мс; путь после переподключения: расхождение %.0f отсчётов\n", ms(tReconn, tRawAfter), pathErr);
    std::printf("  side2 в Windows: до обрыва %s; отпущена через %.0f мс после первой ошибки; снова нажата через %.0f мс после переподключения; "
                "в конце %s; после release %s\n",
        side2BeforeDown ? "нажата" : "НЕ нажата", ms(tFirstErr, tSide2Up), ms(tReconn, tSide2DownAgain), side2End ? "нажата" : "НЕ нажата",
        side2AfterRelease ? "НЕ отпущена" : "отпущена");
    int64_t cx = 0, cy = 0, catN = 0;
    {
        std::lock_guard<std::mutex> g(cm);
        for (const auto& e : cat) {
            if (e.first >= hA && e.first < hZ) {
                cx += std::abs(e.second.first);
                cy += std::abs(e.second.second);
                ++catN;
            }
        }
    }
    const auto win = rawL1(hA, hZ);
    std::printf("  рука после переподключения: CATCH событий %lld, |X|,|Y| %lld,%lld; в Windows %lld,%lld; поток жив %s, потеряно %llu\n",
        static_cast<long long>(catN), static_cast<long long>(cx), static_cast<long long>(cy), static_cast<long long>(win.first),
        static_cast<long long>(win.second), phys.live ? "да" : "НЕТ", static_cast<unsigned long long>(phys.dropped));
    std::printf("  библиотека: переподключений %llu, перезапусков чипа %llu, CRC-отбросов %llu\n", static_cast<unsigned long long>(s.reconnects - rc0),
        static_cast<unsigned long long>(s.restarts - rs0), static_cast<unsigned long long>(s.crcDrops));

    const bool handOk = handStarted && catN > 100 && cy > 300;
    const bool lockHeld = handOk && win.first * 100 < cx && win.second * 100 > cy * 95;
    if (handStarted && catN == 0 && win.second > 300) {
        std::printf("  [!] рука шла (Windows Y %lld), а поток CATCH после переподключения молчит: подписка не восстановлена\n",
            static_cast<long long>(win.second));
    }
    const bool okAll = tReconn && side2BeforeDown && tSide2DownAgain && side2End && !side2AfterRelease && tRawAfter && pathErr >= 0 && pathErr <= 2;
    std::printf("итог: переподключение %s; side2 %s; движение %s; рука %s\n", tReconn ? "есть" : "НЕТ",
        (side2BeforeDown && tSide2DownAgain && side2End) ? "повторена после переподключения" : "НЕ повторена",
        (tRawAfter && pathErr >= 0 && pathErr <= 2) ? "идёт, путь точный" : "НЕ сошлось",
        !handStarted ? "не водили - не зачётно" : lockHeld ? "видна потоком, блокировка X повторена" : "НЕ СОШЛОСЬ (поток или блокировка X)");
    return okAll && (!handStarted || lockHeld) ? 0 : 3;
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    int modes = 0;
    bool clicks = false, locks = false, tail = false, bad = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) g_port = argv[++i];
        else if (std::strcmp(argv[i], "--clicks") == 0) clicks = true, ++modes;
        else if (std::strcmp(argv[i], "--locks") == 0) locks = true, ++modes;
        else if (std::strcmp(argv[i], "--tail") == 0) tail = true, ++modes;
        else if (std::strcmp(argv[i], "--reconnect") == 0) ++modes;
        else if (std::strcmp(argv[i], "--wait") == 0 && i + 1 < argc) g_reconnectWaitS = std::max(10.0, std::atof(argv[++i]));
        else if (std::strcmp(argv[i], "--trials") == 0 && i + 1 < argc) g_tailTrials = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--dur") == 0 && i + 1 < argc) {
            g_tailDur.clear();
            for (char* p = argv[++i]; *p;) {
                const int v = std::atoi(p);
                if (v > 0) g_tailDur.push_back(v);
                while (*p && *p != ',') ++p;
                if (*p == ',') ++p;
            }
            if (g_tailDur.empty()) bad = true;
        } else bad = true;
    }
    if (modes != 1 || bad) {
        std::printf("controls_medius.exe [--port COM5] --clicks | --locks | --tail [--dur 300,1000,3000,10000] [--trials 2] | --reconnect [--wait 120]\n");
        return 2;
    }
    SetConsoleCtrlHandler(onCtrl, TRUE);
    timeBeginPeriod(1);
    std::thread ui(uiThread);
    while (!g_ui.ready.load()) Sleep(5);
    say(L"КЛИКНИТЕ В ЭТО ОКНО", L"тест начнётся по клику");
    int rc = 1;
    if (!waitClick(300.0)) {
        std::printf("[-] клика в окно теста не было, тест не запускался\n");
    } else {
        // Отпустить кнопку после стартового клика, чтобы он не попал в замер.
        while ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) && !g_stop.load()) Sleep(5);
        rc = clicks ? runClicks() : locks ? runLocks() : tail ? runTail() : runReconnect();
    }
    g_cleanDone = true;
    Sleep(800);
    g_stop = true;
    ui.join();
    timeEndPeriod(1);
    return rc;
}
