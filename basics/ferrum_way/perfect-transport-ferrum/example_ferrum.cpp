// example_ferrum.cpp - самопроверка ferrum_km_transport.h на настоящем порту. Только запросы и включение/выключение
// блокировок на 0.2 с; курсор не двигает, кнопки не жмёт.
//
//   example_ferrum.exe --check [--port COM5] [--baud 4000000] [--noecho]
//
// На MAKCU V4 (наша плата): COM5, 4 000 000 бод. На Ferrum Software API: его порт, 3 000 000 бод.
// Признаки верного прогона: диалект определился, km.echo() вернулся как был, блокировки встали и снялись (запрос = 1, потом 0),
// "потеряно 0", "неожиданных 0". На MAKCU поток движения руки - "нет у этого устройства" (так и должно быть).

#include "ferrum_km_transport.h"

#include <cstdio>
#include <cstdlib>

using namespace ferrum_ref;

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::string port = "COM5";
    uint32_t baud = 4000000;
    bool check = false;
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--check") check = true;
        else if (a == "--port" && i + 1 < argc) port = argv[++i];
        else if (a == "--baud" && i + 1 < argc) baud = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--noecho") opt.echo = false;
        else {
            std::printf("неизвестный ключ %s\n", a.c_str());
            return 2;
        }
    }
    if (!check) {
        std::printf("example_ferrum.exe --check [--port COM5] [--baud 4000000] [--noecho]\n");
        return 2;
    }
    Transport tx;
    std::string err;
    const int64_t t0 = qpcNow();
    if (!tx.open(port, baud, err, opt)) {
        std::printf("open: %s\n", err.c_str());
        return 1;
    }
    std::printf("порт %s, %u бод, открыт за %.1f мс\n", port.c_str(), baud, qpcToMs(qpcNow() - t0));
    std::printf("диалект: %s; km.version() = '%s'", dialectName(tx.dialect()), tx.version().c_str());
    if (!tx.ferrumVersion().empty()) std::printf("; ferrum.version() = %s", tx.ferrumVersion().c_str());
    std::printf("\n");

    auto q = [&](const char* cmd) {
        std::string r;
        const int64_t s = qpcNow();
        const bool ok = tx.query(cmd, r);
        std::printf("  %-28s -> %s (%.2f мс)\n", cmd, ok ? ("'" + r + "'").c_str() : ("НЕТ: " + tx.stats().lastError).c_str(),
                    qpcToMs(qpcNow() - s));
        return r;
    };
    std::printf("запросы:\n");
    q("km.echo()");
    q("km.buttons()");
    q("km.left()");
    q("km.lock_ml()");
    q("km.lock_mx()");
    q("km.lock_mx+()");
    q("km.lock_mw()");
    if (tx.dialect() == Dialect::Makcu) {
        q("km.device()");
        q("km.screen()");
    } else if (tx.dialect() == Dialect::Ferrum) {
        q("km.has_mouse()");
        q("ferrum.mouse_rendering()");
        q("ferrum.settings_locked()");
        q("ferrum.no_button_release()");
        q("ferrum.no_baseline_frame()");
        q("ferrum.move_multiplier()");
        for (const auto& w : tx.readinessWarnings()) std::printf("ВНИМАНИЕ: %s\n", w.c_str());
    }
    bool hm = false;
    if (tx.hasMouse(hm)) std::printf("мышь за устройством: %s\n", hm ? "есть" : "НЕТ");

    std::printf("блокировки (0.2 с, рука может быть на мыши - физическое движение X вправо на это время не пройдёт):\n");
    tx.setButtonLock(Button::Side2, true);
    tx.setLock(Axis::X, Dir::Pos, true);
    tx.waitIdle();
    const std::string a1 = q("km.lock_ms2()"), b1 = q("km.lock_mx+()"), c1 = q("km.lock_mx-()");
    Sleep(200);
    tx.unlockAll();
    tx.waitIdle();
    const std::string a0 = q("km.lock_ms2()"), b0 = q("km.lock_mx+()");
    const bool locksOk = a1 == "1" && b1 == "1" && c1 == "0" && a0 == "0" && b0 == "0";
    std::printf("  блокировки: %s\n", locksOk ? "встали и снялись" : "НЕ ТАК (см. ответы выше)");

    std::printf("поток руки: %s\n", tx.startPhysical() ? "включён" : "движения руки нет у этого устройства (кнопки - да)");
    tx.waitIdle();
    tx.stopPhysical();
    tx.unlockAll();
    tx.waitIdle();

    // барьеры подряд: время ответа порта
    for (int i = 0; i < 200; ++i) tx.waitIdle();
    const Stats s = tx.stats();
    std::printf("итог: отправлено %llu, эхо %llu, потеряно %llu, ERR %llu, неожиданных %llu, обрывов %llu; эхо: ср %.3f, p50 %.2f, "
                "p99 %.2f, макс %.3f мс%s%s\n",
                (unsigned long long)s.sent, (unsigned long long)s.echoed, (unsigned long long)s.lost, (unsigned long long)s.errors,
                (unsigned long long)s.unexpected, (unsigned long long)s.disconnects, s.echoAvgMs, s.echoP50Ms, s.echoP99Ms, s.echoMaxMs,
                s.lastUnexpected.empty() ? "" : ("\n  последняя неожиданная строка: " + s.lastUnexpected).c_str(),
                s.lastError.empty() ? "" : ("\n  последняя ошибка: " + s.lastError).c_str());
    tx.close();
    const bool ok = locksOk && s.lost == 0 && s.unexpected == 0 && s.disconnects == 0;
    std::printf("%s\n", ok ? "OK" : "ЕСТЬ ЗАМЕЧАНИЯ");
    return ok ? 0 : 1;
}
