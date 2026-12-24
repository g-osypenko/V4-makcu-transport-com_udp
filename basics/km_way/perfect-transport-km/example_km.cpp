// example_km.cpp - какие km.*-платы подключены и как они отвечают. Курсор не двигает, кнопки не жмёт.
//
//   example_km.exe --list                              COM-порты и что за ними (порты не открывает)
//   example_km.exe --check [--port auto] [--baud 0]    открыть, определить диалект и возможности, 200 контрольных запросов
//                  [--dtr 0|1] [--silent]
//
// MAKCU (наша плата): --check --port COM5. Верный прогон: последняя строка "OK", потеряно 0, обрывов 0.
// Сборка: g++ -std=c++17 -O2 -Wall -Wextra example_km.cpp -lwinmm -static -o example_km.exe

#include "km_transport.h"

using namespace km_ref;

static int list() {
    const auto ports = listPorts();
    if (ports.empty()) std::printf("COM-портов нет\n");
    for (const auto& p : ports) {
        std::printf("%-6s", p.port.c_str());
        if (p.vid) std::printf(" %04X:%04X", p.vid, p.pid);
        std::printf("  %s\n", p.known ? p.name.c_str() : "незнакомый (auto его пропустит, задавать --port)");
    }
    return ports.empty() ? 1 : 0;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::string port = "auto";
    uint32_t baud = 0;
    bool check = false;
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--list") return list();
        else if (a == "--check") check = true;
        else if (a == "--port" && i + 1 < argc) port = argv[++i];
        else if (a == "--baud" && i + 1 < argc) baud = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--dtr" && i + 1 < argc) opt.lines = std::atoi(argv[++i]) ? 1 : 0;
        else if (a == "--silent") opt.allowSilent = true;
        else {
            std::printf("неизвестный ключ %s\n", a.c_str());
            return 2;
        }
    }
    if (!check) {
        std::printf("example_km.exe --list | --check [--port auto|COM5] [--baud 0] [--dtr 0|1] [--silent]\n");
        return 2;
    }
    Transport tx;
    std::string err;
    const int64_t t0 = qpcNow();
    if (!tx.open(port, baud, err, opt)) {
        std::printf("не открыто: %s\n", err.c_str());
        return 1;
    }
    std::printf("%s, открыт за %.0f мс\n", tx.portDescription().c_str(), qpcToMs(qpcNow() - t0));
    std::printf("диалект: %s; km.version() = '%s'%s\n", dialectName(tx.dialect()), tx.version().c_str(), tx.silent() ? " - НЕ ОТВЕЧАЕТ, вслепую" : "");
    if (tx.dialect() == Dialect::Generic) {
        const Caps c = tx.caps();
        auto y = [](bool b) { return b ? "да" : "нет"; };
        std::printf("умеет: запрос кнопок %s, блокировка осей %s (по направлениям %s), блокировка кнопок %s, поток кнопок %s, поток руки %s\n",
                    y(c.buttonQuery), y(c.axisLock), y(c.axisLockDir), y(c.buttonLock), y(c.buttonsStream), y(c.axesStream));
    }
    for (const auto& w : tx.readinessWarnings()) std::printf("ВНИМАНИЕ: %s\n", w.c_str());
    int bad = 0;
    double sum = 0, worst = 0;
    for (int i = 0; i < 200; ++i) {
        const int64_t t = qpcNow();
        if (!tx.waitIdle(500)) ++bad;
        const double ms = qpcToMs(qpcNow() - t);
        sum += ms;
        worst = std::max(worst, ms);
    }
    const Stats s = tx.stats();
    std::printf("200 контрольных запросов: без ответа %d, ответ ср %.2f мс, макс %.2f мс\n", bad, sum / 200, worst);
    std::printf("отправлено %llu, потеряно %llu, ERR %llu, неожиданных %llu, обрывов %llu%s%s\n", (unsigned long long)s.sent,
                (unsigned long long)(s.lost + s.checksLost), (unsigned long long)s.errors, (unsigned long long)s.unexpected,
                (unsigned long long)s.disconnects, s.lastUnexpected.empty() ? "" : ("\n  последняя неожиданная строка: " + s.lastUnexpected).c_str(),
                s.lastError.empty() ? "" : ("\n  последняя ошибка: " + s.lastError).c_str());
    tx.close();
    const bool ok = !bad && !s.lost && !s.checksLost && !s.disconnects;
    std::printf("%s\n", ok ? "OK" : "ЕСТЬ ЗАМЕЧАНИЯ");
    return ok ? 0 : 1;
}
