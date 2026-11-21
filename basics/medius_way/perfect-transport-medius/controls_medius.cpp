// Проверка кнопок и блокировок эталона medius_transport.h (плата на прошивке medius, НЕ MAKCU).
//
//   controls_medius.exe [--port COM5] --clicks     эталон сам жмёт 5 кнопок по 5 раз (удержание 50 мс); РУКУ НЕ ТРОГАТЬ.
//                                                  Windows видит нажатия (GetAsyncKeyState), поток руки CATCH - нет.
//   controls_medius.exe [--port COM5] --locks      часть 1: ВОДИТЬ КРУГАМИ - свобода / блок X / блок Y / блок X+Y / свобода
//                                                  по 3 с; часть 2: ЖАТЬ ЛЕВУЮ КНОПКУ - свобода / левая заблокирована /
//                                                  свобода по 4 с. Сравнивает руку (CATCH) с тем, что дошло до Windows.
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

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool clicks = false, locks = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) g_port = argv[++i];
        else if (std::strcmp(argv[i], "--clicks") == 0) clicks = true;
        else if (std::strcmp(argv[i], "--locks") == 0) locks = true;
        else clicks = locks = false;
    }
    if (clicks == locks) {
        std::printf("controls_medius.exe [--port COM5] --clicks | --locks\n");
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
        rc = clicks ? runClicks() : runLocks();
    }
    g_cleanDone = true;
    Sleep(800);
    g_stop = true;
    ui.join();
    timeEndPeriod(1);
    return rc;
}
