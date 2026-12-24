// stop_test.cpp - сколько движения доходит до Windows после команды "стоп" (UDP-эталон).
// Опыт владельца 2026-12-24: задано 50 единиц, когда выполнено 20 (Windows получила 20) - стоп. Меряем: сколько единиц
// пришло после стопа и сколько мс они шли. "Стоп" = перестать звать move() и, где указано, tx.stopMovement().
//
// Способы: поток      - move(1,0) раз в мс, стоп без вызова stopMovement()
//          поток+stop - то же, плюс stopMovement()
//          залп+stop  - 50 раз move(1,0) подряд без паузы, затем stopMovement() на 20-й единице
//          одним 50   - один move(50,0), затем stopMovement() на 20-й единице
//
// Сборка: g++ -std=c++17 -O2 -Wall -Wextra -I ..\perfect-transport-udp stop_test.cpp -lws2_32 -lwinmm -lgdi32 -static -o stop_test.exe
// Запуск: stop_test.exe [--host auto|IP|MAC] [--periods 4000,3000] [--n 20] [--units 50] [--at 20]     мышь НЕ ТРОГАТЬ
#include "makcu_udp_batch_transport.h"
#include "makcu_udp_discover.h"

#include "../../track_bench.h"

using namespace bench;

namespace {
struct Way {
    const char* name;
    int mode;  // 0 - по 1 в мс, 1 - 50 вызовов подряд, 2 - один move(50)
    bool stop;
};
const Way kWays[] = {{"поток", 0, false}, {"поток+stop", 0, true}, {"залп+stop", 1, true}, {"одним 50", 2, true}};

struct Res {
    int sent, atStop, dropped, after;
    double ms;
    bool ok;
};

double med(std::vector<double> v) {
    if (v.empty()) return -1.0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::string host = "auto";
    uint16_t port = 8080;
    std::vector<int> periods{4000, 3000};
    int n = 20, units = 50, at = 20;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--host") host = argv[i + 1];
        else if (a == "--periods") periods.clear(), parseList(argv[i + 1], periods);
        else if (a == "--n") n = std::atoi(argv[i + 1]);
        else if (a == "--units") units = std::atoi(argv[i + 1]);
        else if (a == "--at") at = std::atoi(argv[i + 1]);
        else return 2;
    }
    std::string err;
    if (!makcu::resolveUdpHost(host, port, err)) {
        std::printf("[-] %s\n", err.c_str());
        return 1;
    }
    SetConsoleCtrlHandler(onCtrl, TRUE);
    timeBeginPeriod(1);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    std::thread ui(uiThread);
    while (!g_ui.ready.load()) Sleep(5);
    say(L"КЛИКНИТЕ В ЭТО ОКНО", L"тест начнётся по клику");
    int rc = 0;
    if (!waitClick(300.0)) {
        std::printf("[-] клика в окно теста не было, тест не запускался\n");
        rc = 1;
    }
    if (!rc) {
        makcu::UdpBatchTransport tx;
        if (!tx.open(host, port, err)) {
            std::printf("[-] плата не открылась: %s\n", err.c_str());
            rc = 1;
        }
        if (!rc) say(L"НЕ ТРОГАЙТЕ МЫШЬ", L"короткие рывки вправо-влево, около минуты");
        sleepMs(1500.0);
        std::printf("задано %d единиц, стоп, когда Windows получила %d; по %d повторов\n", units, at, n);
        std::printf("период | способ | зачётных | отдано эталону к стопу | выброшено stop | ДОШЛО ПОСЛЕ СТОПА, единиц: медиана (мин-макс) | шло, мс: медиана (макс) | всего дошло из %d\n", units);
        int dir = 1;
        for (size_t p = 0; p < periods.size() && !rc && !g_stop.load(); ++p) {
            tx.setCommandPeriodUs(periods[p]);
            std::vector<Res> res[4];
            for (int k = 0; k < n * 4 && !g_stop.load(); ++k) {
                const int w = k % 4;  // способы вперемешку: условия одинаковые
                const Way& way = kWays[w];
                const int64_t base = g_rawSumX.load();
                auto got = [&] { return static_cast<int>((g_rawSumX.load() - base) * dir); };
                int sent = 0;
                const int64_t t0 = Q::now(), giveUp = t0 + Q::fromUs(500000.0);
                if (way.mode == 2) {
                    if (tx.move(static_cast<int16_t>(units * dir), 0)) sent = units;
                } else if (way.mode == 1) {
                    while (sent < units && Q::now() < giveUp)
                        if (tx.move(static_cast<int16_t>(dir), 0)) ++sent;
                }
                int64_t due = t0;
                while (got() < at && Q::now() < giveUp && !g_stop.load()) {
                    if (way.mode == 0 && sent < units && Q::now() >= due) {
                        if (tx.move(static_cast<int16_t>(dir), 0)) ++sent;
                        due += Q::fromUs(1000.0);
                    }
                    YieldProcessor();
                }
                const int64_t tStop = Q::now();
                const int atStop = got();
                int32_t dx = 0, dy = 0;
                if (way.stop) tx.stopMovement(&dx, &dy);
                sleepMs(250.0);
                const int total = got();
                const int64_t last = g_rawLastT.load();
                const int dropped = dx * dir;
                res[w].push_back(Res{sent, atStop, dropped, total - atStop,
                    total > atStop ? Q::toUs(last - tStop) / 1000.0 : 0.0, atStop >= at && total == sent - dropped});
                dir = -dir;
                if (!tx.healthy()) {
                    std::printf("[!] связь с платой пропала\n");
                    rc = 3;
                    break;
                }
            }
            for (int w = 0; w < 4; ++w) {
                std::vector<double> s, d, a, m, t;
                for (const Res& r : res[w]) {
                    if (!r.ok) continue;
                    s.push_back(r.sent);
                    d.push_back(r.dropped);
                    a.push_back(r.after);
                    m.push_back(r.ms);
                    t.push_back(r.atStop + r.after);
                }
                if (a.empty()) {
                    std::printf("%d | %s | 0 из %zu\n", periods[p], kWays[w].name, res[w].size());
                    continue;
                }
                std::printf("%d | %s | %zu из %zu | %.0f | %.0f | %.0f (%.0f-%.0f) | %.2f (%.2f) | %.0f\n", periods[p], kWays[w].name,
                    a.size(), res[w].size(), med(s), med(d), med(a), *std::min_element(a.begin(), a.end()),
                    *std::max_element(a.begin(), a.end()), med(m), *std::max_element(m.begin(), m.end()), med(t));
            }
            std::fflush(stdout);
        }
        std::printf("%s\n", tx.statsLine().c_str());
        tx.close();
        say(L"ГОТОВО");
        sleepMs(1500.0);
    }
    g_stop = true;
    ui.join();
    timeEndPeriod(1);
    return rc;
}
