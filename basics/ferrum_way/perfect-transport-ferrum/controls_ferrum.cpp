// controls_ferrum.cpp - живой стенд эталона ferrum_km_transport.h (Ferrum или MAKCU V4 через km.*).
//
//   controls_ferrum.exe [--port COM5] [--baud 4000000] --clicks
//        эталон сам жмёт 5 кнопок по 5 раз (tap, удержание 50 мс). РУКУ НЕ ТРОГАТЬ.
//        Сверка: нажатия в Windows (GetAsyncKeyState) = отправленным; поток кнопок руки их не видит.
//   controls_ferrum.exe ... --locks
//        часть 1: ВОДИТЬ КРУГАМИ - свободно / X / Y / только X вправо / свободно, по 3 с (Raw Input по направлениям);
//        часть 2: ЖАТЬ ЛЕВУЮ, МЫШЬ НЕ ДВИГАТЬ - свободно / левая заблокирована / свободно, по 4 с
//        (нажатия руки - по потоку кнопок устройства, против Windows). Состояние блокировок сверяется запросами.
//   controls_ferrum.exe ... --move [--dur 300,1000,3000] [--trials 1]
//        km.move раз в 1 мс кругами заданной длины. РУКУ НЕ ТРОГАТЬ. Путь в Windows = отправленному, хвост, эхо.
//        НА MAKCU km.move ИДЁТ ЧЕРЕЗ ИНТЕРПОЛЯТОР ПЛАТЫ: на 4126 этим путём мышь отваливалась (CLAUDE.md §3,
//        2026-11-27, за 17 с и за 306 с). Прогоны короткие; если мышь пропала - переподключить плату целиком.
//   controls_ferrum.exe ... --soak 600 [--mouseoff]
//        km.move раз в 1 мс кругами столько секунд без остановки. РУКУ НЕ ТРОГАТЬ. Строка раз в 10 с. Мышь пропала (move идут,
//        Raw Input молчит 2 с) - ещё 30 с ждём возврата под той же нагрузкой, потом конец с кодом 3. Путь сверяется каждую
//        секунду: строка "путь разошёлся" - когда и на сколько. --mouseoff: после клика ВЫКЛЮЧИТЬ МЫШЬ (10 с на это) -
//        так видно, теряет ли отсчёты сама плата или сдвинули мышь.
//   controls_ferrum.exe ... --reconnect [--wait 120]
//        эталон держит side2 и блокировку X, крутит круги; владелец ВЫДЁРГИВАЕТ USB2 (средний) на 3-5 с и вставляет.
//        Смотрит: транспорт открыл порт сам, side2 и блокировка X повторены, движение пошло. Потом 4 с ВОДИТЬ.
//
// Окно, клик для старта, ClipCursor и Raw Input - из basics/track_bench.h. Надписи окна = сообщения в чате.
//
// Сборка (папка эталона):
//   g++ -std=c++17 -O2 -Wall -Wextra -I ..\.. controls_ferrum.cpp -lwinmm -lgdi32 -static -o controls_ferrum.exe
#include "ferrum_km_transport.h"

#include <algorithm>
#include <cstring>
#include <vector>

// Прослойка для track_bench.h: часы QPC и имена из заголовков MAKCU (в неиспользуемых здесь шаблонах).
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
using ferrum_ref::Axis;
using ferrum_ref::Button;
using ferrum_ref::Dir;

std::string g_port = "COM5";
uint32_t g_baud = 4000000;

const int kVk[5] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
const char* const kBtnName[5] = {"левая", "правая", "средняя", "side1", "side2"};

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

// Нажатия руки по потоку кнопок устройства (Ferrum: km.<байт>, MAKCU: двоичные 0x53).
struct PhysPresses {
    std::atomic<int> presses[5];
    std::atomic<uint8_t> last{0};
    std::atomic<uint64_t> events{0};
    PhysPresses() {
        for (auto& p : presses) p = 0;
    }
    void on(uint8_t m) {
        const uint8_t l = last.exchange(m);
        ++events;
        for (int b = 0; b < 5; ++b)
            if ((m & (1u << b)) && !(l & (1u << b))) ++presses[b];
    }
};

bool openTx(ferrum_ref::Transport& tx, PhysPresses* pp) {
    std::string err;
    if (!tx.open(g_port, g_baud, err)) {
        std::printf("[-] %s\n", err.c_str());
        return false;
    }
    std::printf("[+] %s %u бод: %s, km.version() = '%s'%s%s\n", g_port.c_str(), g_baud, ferrum_ref::dialectName(tx.dialect()),
        tx.version().c_str(), tx.ferrumVersion().empty() ? "" : ", ferrum.version() = ", tx.ferrumVersion().c_str());
    bool hm = false;
    if (tx.hasMouse(hm)) std::printf("[%c] мышь за устройством: %s\n", hm ? '+' : '-', hm ? "есть" : "НЕТ");
    if (pp) {
        const bool motion = tx.startPhysical(nullptr, [pp](uint8_t m) { pp->on(m); });
        std::string r;
        const bool on = tx.query("km.buttons()", r) && r == "1";
        std::printf("[%c] поток кнопок руки %s; поток движения руки %s\n", on ? '+' : '-', on ? "включён" : "НЕ включился",
            motion ? "включён" : "нет у этого устройства");
    }
    return true;
}

void printTxStats(const ferrum_ref::Transport& tx) {
    const auto s = tx.stats();
    std::printf("транспорт: отправлено %llu, эхо %llu, потеряно %llu, ERR %llu, неожиданных %llu, обрывов %llu, переподключений %llu; "
                "move %llu (слито %llu, выброшено %llu); эхо ср %.2f, p99 %.2f, макс %.2f мс%s%s\n",
        (unsigned long long)s.sent, (unsigned long long)s.echoed, (unsigned long long)s.lost, (unsigned long long)s.errors,
        (unsigned long long)s.unexpected, (unsigned long long)s.disconnects, (unsigned long long)s.reconnects, (unsigned long long)s.moves,
        (unsigned long long)s.movesMerged, (unsigned long long)s.movesDropped, s.echoAvgMs, s.echoP99Ms, s.echoMaxMs,
        s.lastUnexpected.empty() ? "" : ("\n  неожиданная строка: " + s.lastUnexpected).c_str(),
        s.lastError.empty() ? "" : ("\n  последняя ошибка: " + s.lastError).c_str());
}

// ---- --clicks ----------------------------------------------------------------------------------
int runClicks() {
    ferrum_ref::Transport tx;
    PhysPresses pp;
    if (!openTx(tx, &pp)) return 1;
    say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"тест кликает сам: 5 кнопок по 5 раз, удержание 50 мс; Esc - досрочно");
    sleepMs(1000.0);
    WinButtons win;
    const int kRepeat = 5;
    const double kHoldMs = 50.0, kGapMs = 250.0;
    int sent[5] = {};
    bool fail = false;
    auto idle = [&](double ms) {
        const int64_t end = Q::now() + Q::fromUs(ms * 1000.0);
        while (Q::now() < end && !g_stop.load()) {
            win.poll();
            sleepMs(1.0);
        }
    };
    const int phys0[5] = {pp.presses[0], pp.presses[1], pp.presses[2], pp.presses[3], pp.presses[4]};
    for (int b = 0; b < 5 && !g_stop.load(); ++b) {
        for (int r = 0; r < kRepeat && !g_stop.load(); ++r) {
            if (!tx.tap(static_cast<Button>(b), static_cast<int>(kHoldMs))) fail = true;
            ++sent[b];
            idle(kHoldMs + kGapMs);
        }
    }
    idle(200.0);
    say(L"ГОТОВО");
    std::printf("кнопка   | отправлено | Windows нажатий | удержание в Windows, мс (мин/макс) | рука (поток) нажатий | итог\n");
    int bad = 0;
    for (int b = 0; b < 5; ++b) {
        double mn = 0, mx = 0;
        if (!win.holdMs[b].empty()) {
            mn = *std::min_element(win.holdMs[b].begin(), win.holdMs[b].end());
            mx = *std::max_element(win.holdMs[b].begin(), win.holdMs[b].end());
        }
        const int ph = pp.presses[b] - phys0[b];
        const bool ok = win.presses[b] == sent[b] && ph == 0;
        bad += ok ? 0 : 1;
        std::printf("%-8s | %10d | %15d | %15.1f / %-15.1f | %20d | %s\n", kBtnName[b], sent[b], win.presses[b], mn, mx, ph,
            ok ? "OK" : (ph ? "поток руки видел нажатия - трогали мышь? или устройство шлёт и инжект" : "НЕ СОВПАЛО"));
    }
    printTxStats(tx);
    const auto s = tx.stats();
    tx.close();
    const bool ok = bad == 0 && !fail && s.lost == 0 && s.errors == 0;
    std::printf("итог: %s\n", ok ? "все клики дошли до Windows с заданным удержанием, поток руки их не видел" : "есть расхождения");
    return ok ? 0 : 3;
}

// ---- --locks -----------------------------------------------------------------------------------
struct DirSums {
    int64_t xp = 0, xn = 0, yp = 0, yn = 0;
};
DirSums rawDirs(int64_t a, int64_t z) {
    const Track tr = buildTrack(a, z);
    DirSums s;
    for (size_t i = 0; i < tr.t.size(); ++i) {
        (tr.dx[i] > 0 ? s.xp : s.xn) += std::abs(tr.dx[i]);
        (tr.dy[i] > 0 ? s.yp : s.yn) += std::abs(tr.dy[i]);
    }
    return s;
}

int runLocks() {
    ferrum_ref::Transport tx;
    PhysPresses pp;
    if (!openTx(tx, &pp)) return 1;
    struct Phase {
        const wchar_t* small;
        const char* name;
        int kind;  // 0 свободно, 1 X, 2 Y, 3 только X вправо
        int64_t a = 0, z = 0;
        bool focusLost = false;
        std::string q;
    };
    Phase axes[] = {
        {L"свободно", "свободно", 0, 0, 0, false, ""},
        {L"X заблокирован: курсор ходит только вверх-вниз", "блок X", 1, 0, 0, false, ""},
        {L"Y заблокирован: курсор ходит только влево-вправо", "блок Y", 2, 0, 0, false, ""},
        {L"заблокировано только X вправо: вправо курсор не идёт", "блок X вправо", 3, 0, 0, false, ""},
        {L"свободно", "свободно", 0, 0, 0, false, ""},
    };
    say(L"ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ", L"подготовка");
    sleepMs(1500.0);
    for (auto& p : axes) {
        if (g_stop.load()) break;
        say(L"ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ", p.small);
        tx.unlockAll();
        if (p.kind == 1) tx.setLock(Axis::X, Dir::Both, true);
        if (p.kind == 2) tx.setLock(Axis::Y, Dir::Both, true);
        if (p.kind == 3) tx.setLock(Axis::X, Dir::Pos, true);
        std::string r1, r2, r3;
        tx.query("km.lock_mx+()", r1);
        tx.query("km.lock_mx-()", r2);
        tx.query("km.lock_my()", r3);
        p.q = "mx+ " + r1 + ", mx- " + r2 + ", my " + r3;
        p.a = Q::now() + Q::fromUs(150000.0);  // запас на команду и хвост предыдущей фазы
        p.z = Q::now() + Q::fromUs(3000000.0);
        while (Q::now() < p.z && !g_stop.load()) {
            if (!foreground()) p.focusLost = true;
            sleepMs(5.0);
        }
    }
    tx.unlockAll();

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
    for (auto& p : bph) {
        if (g_stop.load()) break;
        say(L"ЖМИТЕ ЛЕВУЮ КНОПКУ МЫШИ, МЫШЬ НЕ ДВИГАЙТЕ", p.small);
        tx.setButtonLock(Button::Left, p.locked);
        tx.waitIdle();
        win.poll();
        const int w0 = win.presses[0], c0 = pp.presses[0];
        const int64_t z = Q::now() + Q::fromUs(4000000.0);
        while (Q::now() < z && !g_stop.load()) {
            win.poll();
            sleepMs(1.0);
        }
        p.win = win.presses[0] - w0;
        p.phys = pp.presses[0] - c0;
    }
    tx.setButtonLock(Button::Left, false);
    say(L"ГОТОВО");

    std::printf("часть 1, оси     | Windows X+, X-, Y+, Y-        | запросы блокировок        | итог\n");
    int bad = 0;
    for (const auto& p : axes) {
        if (!p.z) continue;
        const DirSums s = rawDirs(p.a, p.z);
        const int64_t x = s.xp + s.xn, y = s.yp + s.yn;
        bool enough = false, ok = false;
        switch (p.kind) {
        case 0: enough = x > 300 && y > 300; ok = enough; break;
        case 1: enough = y > 300; ok = enough && x * 100 < y; break;
        case 2: enough = x > 300; ok = enough && y * 100 < x; break;
        case 3: enough = s.xn > 150 && y > 300; ok = enough && s.xp * 50 < s.xn; break;
        }
        if (enough && !ok) ++bad;
        std::printf("%-16s | %6lld %6lld %6lld %6lld | %-25s | %s%s\n", p.name, (long long)s.xp, (long long)s.xn, (long long)s.yp,
            (long long)s.yn, p.q.c_str(), enough ? (ok ? "OK" : "НЕ СОВПАЛО") : "мало движения руки - не зачётно",
            p.focusLost ? "; окно теряло фокус" : "");
    }
    std::printf("часть 2, кнопка      | нажатий рукой (поток) | дошло до Windows | итог\n");
    for (const auto& p : bph) {
        const bool enough = p.phys > 0;
        const bool ok = enough && (p.locked ? p.win == 0 : p.win == p.phys);
        if (enough && !ok) ++bad;
        std::printf("%-20s | %21d | %16d | %s\n", p.name, p.phys, p.win,
            enough ? (ok ? "OK" : "НЕ СОВПАЛО") : "поток руки нажатий не видел - не жали или поток кнопок не работает");
    }
    printTxStats(tx);
    tx.close();
    std::printf("итог: %s\n", bad ? "есть расхождения" : "расхождений нет (смотри «не зачётно»)");
    return bad ? 3 : 0;
}

// ---- --move ------------------------------------------------------------------------------------
std::vector<int> g_moveDur = {300, 1000, 3000};
int g_moveTrials = 1;

struct CircleGen {
    double phase = 0.0, fx = 0.0, fy = 0.0;
    void step(int64_t& ix, int64_t& iy) {
        const double r = 120.0, w = 2.0 * 3.14159265358979 / 300.0;
        fx += -r * w * std::sin(phase);
        fy += r * w * std::cos(phase);
        phase += w;
        ix = std::llround(fx);
        iy = std::llround(fy);
        fx -= static_cast<double>(ix);
        fy -= static_cast<double>(iy);
    }
};

int runMove() {
    ferrum_ref::Transport tx;
    if (!openTx(tx, nullptr)) return 1;
    if (tx.dialect() == ferrum_ref::Dialect::Makcu)
        std::printf("[!] MAKCU: km.move идёт через интерполятор платы - путь размазан, хвост длиннее; на 4126 этим путём мышь отваливалась\n");
    say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"курсор будет описывать круги; Esc - досрочно");
    sleepMs(1500.0);
    std::printf("длит., мс | отправлено X,Y | Windows X,Y | move / сообщений с движением | первый отчёт, мс | хвост, мс | макс. промежуток, мс | фокус | путь\n");
    int bad = 0;
    for (int dur : g_moveDur) {
        for (int trial = 0; trial < g_moveTrials && !g_stop.load(); ++trial) {
            CircleGen c;
            int64_t sx = 0, sy = 0, tFirst = 0;
            size_t calls = 0;
            bool focus = true;
            const int64_t tA = Q::now();
            int64_t due = tA;
            for (int tick = 0; tick < dur && !g_stop.load(); ++tick) {
                spinUntil(due);
                due += Q::fromUs(1000.0);
                int64_t ix, iy;
                c.step(ix, iy);
                if (!ix && !iy) continue;
                if (tx.move(static_cast<int>(ix), static_cast<int>(iy))) {
                    sx += ix;
                    sy += iy;
                    ++calls;
                    if (!tFirst) tFirst = Q::now();
                }
                if ((tick & 63) == 0 && !foreground()) focus = false;
            }
            const int64_t tEnd = Q::now();
            tx.waitIdle(1000);
            sleepMs(500.0);
            if (!foreground()) focus = false;
            const Track tr = buildTrack(tA, Q::now());
            int64_t firstT = 0, lastT = 0, prevT = 0;
            size_t msgs = 0;
            double maxGap = 0.0;
            for (size_t i = 0; i < tr.t.size(); ++i) {
                if (!tr.dx[i] && !tr.dy[i]) continue;
                ++msgs;
                if (!firstT) firstT = tr.t[i];
                if (prevT) maxGap = std::max(maxGap, Q::toUs(tr.t[i] - prevT) / 1000.0);
                prevT = lastT = tr.t[i];
            }
            const bool pathOk = tr.cx.back() == sx && tr.cy.back() == sy;
            if (focus && !pathOk) ++bad;
            std::printf("%9d | %+6lld,%+6lld | %+6lld,%+6lld | %7zu / %-7zu | %6.2f | %7.2f | %6.2f | %s | %s\n", dur, (long long)sx, (long long)sy,
                (long long)tr.cx.back(), (long long)tr.cy.back(), calls, msgs, (firstT && tFirst) ? Q::toUs(firstT - tFirst) / 1000.0 : -1.0,
                lastT ? Q::toUs(lastT - tEnd) / 1000.0 : -1.0, maxGap, focus ? "да" : "НЕТ - не зачётно",
                pathOk ? "точный" : "НЕ СОВПАЛ (мышь трогали? потеря?)");
            sleepMs(300.0);
        }
    }
    say(L"ГОТОВО");
    printTxStats(tx);
    const auto s = tx.stats();
    tx.close();
    const bool ok = bad == 0 && s.lost == 0 && s.errors == 0 && s.disconnects == 0;
    std::printf("итог: %s\n", ok ? "путь точный, потерь и ERR нет" : "есть расхождения");
    return ok ? 0 : 3;
}

// ---- --soak ------------------------------------------------------------------------------------
int g_soakS = 0;
bool g_mouseOff = false;

std::string wallClock() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[16];
    std::snprintf(b, sizeof b, "%02d:%02d:%02d", t.wHour, t.wMinute, t.wSecond);
    return b;
}

int runSoak() {
    ferrum_ref::Transport tx;
    if (!openTx(tx, nullptr)) return 1;
    if (g_mouseOff) {
        say(L"ВЫКЛЮЧИТЕ МЫШЬ ПЕРЕКЛЮЧАТЕЛЕМ СНИЗУ", L"10 с на это; ресивер не вынимать, до надписи ГОТОВО не включать");
        sleepMs(10000.0);
    }
    say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"долгий прогон: курсор описывает круги; Esc - досрочно");
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    sleepMs(1500.0);
    std::printf("прогон %d с, начало %s%s\n", g_soakS, wallClock().c_str(), g_mouseOff ? ", мышь выключена" : "");
    std::printf("время    |    с | move/с | Raw/с | пауза Raw, мс | потеряно |  ERR | обрывов | эхо p99 / макс, мс | фокус\n");
    CircleGen c;
    int64_t sx = 0, sy = 0, offX = 0, offY = 0;
    int drifts = 0;
    const int64_t x0 = g_rawSumX.load(), y0 = g_rawSumY.load();
    uint64_t accepted = 0, prevAcc = 0, prevRaw = g_rawTotal.load(), rowAcc = 0, rowRaw = prevRaw;
    const uint64_t raw0 = prevRaw;
    double worstGap = 0, rowGap = 0;
    int gaps50 = 0, silent = 0, sec = 0, losses = 0, unfocused = 0;
    bool lost = false, focusRow = true;
    int64_t lostAt = 0;
    g_rawLastT.store(0);
    g_rawMaxGap.store(0);
    const int64_t t0 = Q::now();
    int64_t due = t0;
    for (int64_t tick = 0; !g_stop.load(); ++tick) {
        if (!lost && tick >= static_cast<int64_t>(g_soakS) * 1000) break;
        spinUntil(due);
        due += Q::fromUs(1000.0);
        int64_t ix, iy;
        c.step(ix, iy);
        if ((ix || iy) && tx.move(static_cast<int>(ix), static_cast<int>(iy))) {
            sx += ix;
            sy += iy;
            ++accepted;
        }
        if (tick % 1000 != 999) continue;
        ++sec;
        const uint64_t raw = g_rawTotal.load();
        const double gap = Q::toUs(g_rawMaxGap.exchange(0)) / 1000.0;
        rowGap = std::max(rowGap, gap);
        worstGap = std::max(worstGap, gap);
        if (gap > 50) {
            ++gaps50;
            std::printf("[!] %s, %d с: пауза Raw Input %.1f мс\n", wallClock().c_str(), sec, gap);
        }
        if (!foreground()) focusRow = false, ++unfocused;
        // Хвост ~3 мс по ~2.5 отсчёта: расхождение до ~10 - ещё не дошедшее движение, больше 20 - событие.
        const int64_t ox = g_rawSumX.load() - x0 - sx, oy = g_rawSumY.load() - y0 - sy;
        if (std::llabs(ox - offX) > 20 || std::llabs(oy - offY) > 20) {
            ++drifts;
            std::printf("[!] %s, %d с: путь разошёлся за секунду на %+lld,%+lld (всего %+lld,%+lld), Raw за секунду %llu\n", wallClock().c_str(),
                        sec, (long long)(ox - offX), (long long)(oy - offY), (long long)ox, (long long)oy, (unsigned long long)(raw - prevRaw));
            offX = ox;
            offY = oy;
        }
        if (raw == prevRaw && accepted - prevAcc >= 100) ++silent;
        else silent = 0;
        if (!lost && silent >= 2) {
            lost = true;
            lostAt = Q::now();
            ++losses;
            std::printf("[!] %s, %d с: МЫШЬ ПРОПАЛА - move идут, Raw Input молчит 2 с; связь %s, ERR %llu\n", wallClock().c_str(), sec,
                        tx.connected() ? "жива" : "НЕТ", (unsigned long long)tx.stats().errors);
            say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"мышь пропала, 30 с ждём возврата");
        } else if (lost && raw != prevRaw) {
            lost = false;
            std::printf("[+] %s, %d с: мышь вернулась через %.0f с\n", wallClock().c_str(), sec, Q::toUs(Q::now() - lostAt) / 1e6);
            say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"долгий прогон: курсор описывает круги; Esc - досрочно");
        } else if (lost && Q::toUs(Q::now() - lostAt) > 30e6) {
            std::printf("[-] %s: за 30 с мышь не вернулась\n", wallClock().c_str());
            break;
        }
        prevRaw = raw;
        prevAcc = accepted;
        if (sec % 10 == 0) {
            const auto st = tx.stats();
            std::printf("%s | %4d | %6.0f | %5.0f | %13.1f | %8llu | %4llu | %7llu | %8.2f / %-7.2f | %s\n", wallClock().c_str(), sec,
                        static_cast<double>(accepted - rowAcc) / 10, static_cast<double>(raw - rowRaw) / 10, rowGap, (unsigned long long)st.lost,
                        (unsigned long long)st.errors, (unsigned long long)st.disconnects, st.echoP99Ms, st.echoMaxMs,
                        focusRow ? "да" : "НЕТ (Raw прорежен)");
            rowAcc = accepted;
            rowRaw = raw;
            rowGap = 0;
            focusRow = true;
        }
    }
    const double ran = Q::toUs(Q::now() - t0) / 1e6;
    tx.waitIdle(1000);
    sleepMs(500.0);
    const int64_t wx = g_rawSumX.load() - x0, wy = g_rawSumY.load() - y0;
    const bool pathOk = wx == sx && wy == sy;
    SetThreadExecutionState(ES_CONTINUOUS);
    say(L"ГОТОВО");
    std::printf("прошло %.0f с%s; move %llu, Raw %llu (%.0f/с); путь отправлено %+lld,%+lld, Windows %+lld,%+lld - %s\n", ran,
                ran + 1 < g_soakS ? " (остановлен раньше)" : "", (unsigned long long)accepted, (unsigned long long)(g_rawTotal.load() - raw0),
                static_cast<double>(g_rawTotal.load() - raw0) / ran, (long long)sx, (long long)sy, (long long)wx, (long long)wy,
                pathOk ? "точный" : "НЕ СОВПАЛ (мышь трогали? потеря?)");
    std::printf("мышь пропадала %d раз; наибольшая пауза Raw %.1f мс, пауз > 50 мс %d; секунд без фокуса %d; секунд с расхождением пути %d\n", losses, worstGap, gaps50, unfocused, drifts);
    printTxStats(tx);
    const auto st = tx.stats();
    tx.close();
    const bool ok = !losses && pathOk && !st.lost && !st.errors && !st.disconnects && ran + 1 >= g_soakS;
    std::printf("итог: %s\n", ok ? "весь прогон чистый" : "есть замечания");
    return ok ? 0 : 3;
}

// ---- --reconnect -------------------------------------------------------------------------------
double g_reconnectWaitS = 120.0;

int runReconnect() {
    ferrum_ref::Transport tx;
    if (!openTx(tx, nullptr)) return 1;
    tx.press(Button::Side2);
    tx.setLock(Axis::X, Dir::Both, true);
    tx.waitIdle();
    say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"подготовка: курсор крутит круги");
    const int64_t t0 = Q::now();
    auto sec = [&](int64_t t) { return Q::toUs(t - t0) / 1e6; };
    auto side2Down = [] { return (GetAsyncKeyState(VK_XBUTTON2) & 0x8000) != 0; };
    int64_t prompted = 0, tDisc = 0, tReconn = 0, tSide2Up = 0, tSide2Again = 0, tRawAfter = 0, lastLog = Q::now();
    bool side2Before = false;
    const int64_t giveUp = Q::now() + Q::fromUs(g_reconnectWaitS * 1e6);
    CircleGen c;
    int64_t due = Q::now();
    int64_t afterX = 0, afterY = 0, tAfter0 = 0;
    bool done = false;
    while (!g_stop.load() && !done) {
        spinUntil(due);
        due += Q::fromUs(1000.0);
        const int64_t now = Q::now();
        if (!prompted && sec(now) > 2.0) {
            side2Before = side2Down();
            say(L"ВЫДЕРНИТЕ USB2 (СРЕДНИЙ) НА 3-5 С И ВСТАВЬТЕ ОБРАТНО", L"мышь не трогать; курсор крутит круги");
            Beep(1000, 180);
            Sleep(120);
            Beep(1000, 180);
            std::printf("[ ] %.1f с: просьба выдернуть USB2; side2 в Windows %s\n", sec(now), side2Before ? "нажата" : "НЕ нажата");
            prompted = Q::now();
            due = prompted;
        }
        int64_t ix, iy;
        c.step(ix, iy);
        if (ix || iy) {
            const bool ok = tx.move(static_cast<int>(ix), static_cast<int>(iy));
            // Путь после переподключения: все удачные move после обрыва (до переподключения move() возвращает false).
            // Windows считается с момента переподключения: к нему движение до обрыва давно доехало. Окно с запасом
            // ("с 300 мс после") давало ложное расхождение: интерполятор MAKCU выдаёт движение с задержкой ~5.5 мс
            // (замер 2026-12-11: 14 отсчётов).
            if (ok && tDisc) {
                if (!tAfter0) tAfter0 = Q::now();
                afterX += ix;
                afterY += iy;
            }
        }
        const bool conn = tx.connected();
        if (prompted && !conn && !tDisc) {
            tDisc = now;
            std::printf("[ ] %.2f с: порт оборвался\n", sec(now));
            say(L"USB2 ВЫДЕРНУТ - ВСТАВЬТЕ ЕГО ОБРАТНО", L"мышь не трогать");
        }
        if (tDisc && conn && !tReconn) {
            tReconn = now;
            std::printf("[ ] %.2f с: транспорт переподключился, от обрыва %.2f с\n", sec(now), Q::toUs(now - tDisc) / 1e6);
            say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"переподключилось, проверка 5 с");
        }
        if (prompted) {
            const bool d = side2Down();
            if (!d && side2Before && !tSide2Up) {
                tSide2Up = now;
                std::printf("[ ] %.2f с: side2 в Windows отпущена%s\n", sec(now), tDisc ? " (после обрыва)" : " (обрыва ещё не было)");
            }
            if (d && tSide2Up && !tSide2Again) {
                tSide2Again = now;
                std::printf("[ ] %.2f с: side2 в Windows снова нажата\n", sec(now));
            }
        }
        if (now - lastLog > Q::fromUs(1e6)) {
            lastLog = now;
            const auto s = tx.stats();
            std::printf("    %.0f с: связь %s, move %llu (выброшено %llu), side2 %s, переподключений %llu, Raw %zu\n", sec(now), conn ? "есть" : "НЕТ",
                (unsigned long long)s.moves, (unsigned long long)s.movesDropped, side2Down() ? "нажата" : "отпущена",
                (unsigned long long)s.reconnects, g_rawN.load());
        }
        if (tReconn && now - tReconn > Q::fromUs(5e6)) done = true;
        if (!tReconn && now > giveUp) {
            std::printf("[-] за %.0f с переподключения не было (%s)\n", g_reconnectWaitS, tDisc ? "порт не вернулся" : "обрыва не было - USB2 не выдергивали?");
            break;
        }
    }
    tx.waitIdle(1000);
    sleepMs(500.0);
    double pathErr = -1.0;
    if (tReconn) {
        const Track tr = buildTrack(tReconn, Q::now());
        for (size_t i = 0; i < tr.t.size(); ++i)
            if (tr.dx[i] || tr.dy[i]) {
                tRawAfter = tr.t[i];
                break;
            }
        if (tAfter0) pathErr = static_cast<double>(std::llabs(tr.cx.back() - afterX) + std::llabs(tr.cy.back() - afterY));
    }
    // Рука: X заблокирован и после переподключения.
    int64_t hA = 0, hZ = 0;
    bool handStarted = false;
    if (tReconn && !g_stop.load()) {
        say(L"ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ", L"X заблокирован: курсор должен ходить только вверх-вниз");
        Beep(1000, 180);
        Sleep(120);
        Beep(1000, 180);
        const size_t raw0 = g_rawN.load(std::memory_order_acquire);
        const int64_t until = Q::now() + Q::fromUs(30e6);
        while (Q::now() < until && !g_stop.load()) {
            const size_t rn = g_rawN.load(std::memory_order_acquire);
            size_t moving = 0;
            for (size_t i = raw0; i < rn; ++i) moving += (g_raw[i].dy) ? 1 : 0;
            if (moving > 30) {
                handStarted = true;
                break;
            }
            sleepMs(10.0);
        }
        hA = Q::now();
        if (handStarted) sleepMs(4000.0);
        hZ = Q::now();
    }
    const bool side2End = side2Down();
    tx.release(Button::Side2);
    tx.setLock(Axis::X, Dir::Both, false);
    tx.waitIdle();
    sleepMs(150.0);
    const bool side2AfterRelease = side2Down();
    say(L"ГОТОВО");
    const DirSums h = rawDirs(hA, hZ);
    const int64_t hx = h.xp + h.xn, hy = h.yp + h.yn;
    auto ms = [&](int64_t a, int64_t b) { return (a && b) ? Q::toUs(b - a) / 1000.0 : -1.0; };
    std::printf("\nитог переподключения:\n");
    std::printf("  обрыв -> переподключение: %.0f мс (включая время без кабеля); переподключение -> первое движение в Windows: %.0f мс\n",
        ms(tDisc, tReconn), ms(tReconn, tRawAfter));
    std::printf("  путь после переподключения (все удачные move после обрыва против Windows с переподключения): расхождение %.0f отсчётов\n",
        pathErr);
    std::printf("  side2 в Windows: до обрыва %s; %s; в конце %s; после release %s\n", side2Before ? "нажата" : "НЕ нажата",
        tSide2Up ? ("отпущена при обрыве, снова нажата через " + std::to_string(static_cast<int>(ms(tReconn, tSide2Again))) +
                       " мс после переподключения").c_str()
                 : "без связи НЕ отпускалась (устройство держало инжект)",
        side2End ? "нажата" : "НЕ нажата", side2AfterRelease ? "НЕ отпущена" : "отпущена");
    std::printf("  рука после переподключения: Windows |X| %lld, |Y| %lld (%s)\n", (long long)hx, (long long)hy,
        !handStarted ? "не водили - не зачётно" : (hy > 300 && hx * 100 < hy) ? "X заблокирован - блокировка повторена" : "X НЕ заблокирован");
    printTxStats(tx);
    tx.close();
    const bool ok = tReconn && side2Before && side2End && !side2AfterRelease && tRawAfter && pathErr >= 0 && pathErr <= 2 &&
                    (!handStarted || (hy > 300 && hx * 100 < hy));
    std::printf("итог: %s\n", ok ? "переподключение, повтор side2 и блокировки X, движение - всё сошлось" : "есть расхождения (см. выше)");
    return ok ? 0 : 3;
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    int modes = 0, mode = 0;
    bool bad = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) g_port = argv[++i];
        else if (std::strcmp(argv[i], "--baud") == 0 && i + 1 < argc) g_baud = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (std::strcmp(argv[i], "--clicks") == 0) mode = 1, ++modes;
        else if (std::strcmp(argv[i], "--locks") == 0) mode = 2, ++modes;
        else if (std::strcmp(argv[i], "--move") == 0) mode = 3, ++modes;
        else if (std::strcmp(argv[i], "--reconnect") == 0) mode = 4, ++modes;
        else if (std::strcmp(argv[i], "--mouseoff") == 0) g_mouseOff = true;
        else if (std::strcmp(argv[i], "--soak") == 0 && i + 1 < argc) {
            mode = 5, ++modes;
            g_soakS = std::atoi(argv[++i]);
            if (g_soakS < 1) bad = true;
        }
        else if (std::strcmp(argv[i], "--wait") == 0 && i + 1 < argc) g_reconnectWaitS = std::max(10.0, std::atof(argv[++i]));
        else if (std::strcmp(argv[i], "--trials") == 0 && i + 1 < argc) g_moveTrials = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--dur") == 0 && i + 1 < argc) {
            g_moveDur.clear();
            for (char* p = argv[++i]; *p;) {
                const int v = std::atoi(p);
                if (v > 0) g_moveDur.push_back(std::min(v, 10000));
                while (*p && *p != ',') ++p;
                if (*p == ',') ++p;
            }
            if (g_moveDur.empty()) bad = true;
        } else bad = true;
    }
    if (modes != 1 || bad) {
        std::printf("controls_ferrum.exe [--port COM5] [--baud 4000000] --clicks | --locks | --move [--dur 300,1000,3000] [--trials 1] | "
                    "--soak 600 [--mouseoff] | --reconnect [--wait 120]\n");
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
        while ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) && !g_stop.load()) Sleep(5);
        rc = mode == 1 ? runClicks() : mode == 2 ? runLocks() : mode == 3 ? runMove() : mode == 5 ? runSoak() : runReconnect();
    }
    g_cleanDone = true;
    Sleep(800);
    g_stop = true;
    ui.join();
    timeEndPeriod(1);
    return rc;
}
