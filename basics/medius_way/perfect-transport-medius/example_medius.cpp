// Самопроверка эталона medius_transport.h (плата на прошивке medius, НЕ MAKCU).
//
//   example_medius.exe [--port COM5] --check [--watch S]
//     --check     открыть плату, показать версию, health, настройки Options, счётчики STATS, включить поток руки
//                 на S секунд (по умолчанию 3) и показать, что он насчитал; закрыть с возвратом платы. Курсор не
//                 двигается, кнопки не нажимаются, настройки не пишутся.
//
// Сборка (папка эталона, medius_capi.dll рядом; DLL - из medius\target\release после cargo build -p medius-capi):
//   g++ -std=c++17 -O2 -Wall -Wextra -I ..\..\..\medius\medius-capi\include example_medius.cpp medius_capi.dll
//       -static-libgcc -static-libstdc++ -o example_medius.exe
#include "medius_transport.h"

#include <cstring>

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::string port;
    bool check = false;
    double watchS = 3.0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = argv[++i];
        else if (std::strcmp(argv[i], "--check") == 0) check = true;
        else if (std::strcmp(argv[i], "--watch") == 0 && i + 1 < argc) watchS = std::atof(argv[++i]);
        else {
            check = false;
            break;
        }
    }
    if (!check) {
        std::printf("example_medius.exe [--port COM5] --check [--watch S]\n");
        return 2;
    }
    medius_ref::Transport tx;
    std::string err;
    if (!tx.open(port, err)) {
        std::printf("[-] %s\n", err.c_str());
        return 1;
    }
    std::printf("[+] %s\n", tx.info().c_str());
    MediusHealth h{};
    if (tx.health(h)) {
        std::printf("[+] связь чипов %s, мышь %s, клон %s, частота уверена %s, клавиатура %s, инжект %s, блокировки %s, CATCH %s\n",
            h.link_up ? "да" : "НЕТ", h.mouse_attached ? "да" : "НЕТ", h.clone_configured ? "да" : "НЕТ", h.rate_confident ? "да" : "нет",
            h.kbd_attached ? "да" : "нет", h.injection_active ? "да" : "нет", h.lock_on ? "да" : "нет", h.catch_on ? "да" : "нет");
    } else {
        std::printf("[-] HEALTH не прочитан\n");
    }
    MediusDevice* d = tx.handle();
    MediusRenderStatus rs{};
    MediusSpreadStatus sp{};
    MediusEmitPaceStatus ep{};
    if (medius_device_query_render(d, &rs) == MEDIUS_STATUS_OK && medius_device_query_spread(d, &sp) == MEDIUS_STATUS_OK &&
        medius_device_query_emit_pace(d, &ep) == MEDIUS_STATUS_OK) {
        static const char* const kRender[] = {"Off", "Stock", "De-spiked", "Unsmoothed"};
        const int rm = static_cast<int>(rs.mode);
        std::printf("[+] Render %s (%s), профиль мыши %s; Spread %u %%; Emit режим %d, %u Гц\n", rm >= 0 && rm < 4 ? kRender[rm] : "?",
            rs.full ? "инжект и рука" : "только инжект", rs.ready ? "выучен" : "НЕ выучен (до него инжект идёт ровным потоком)", sp.percent,
            static_cast<int>(ep.mode), ep.resolved_hz);
    }
    MediusStats bs{};
    if (tx.boardStats(bs)) {
        std::printf("[+] STATS с включения: tx_drops %u, link_rx_drops %u, host_rx_drops %u, relay_drops %u, сбросов USB %u, перечислений %u, "
                    "перезапусков host-чипа %u\n",
            bs.tx_drops, bs.link_rx_drops, bs.host_rx_drops, bs.relay_drops, bs.reset_count, bs.config_count, bs.host_restarts);
    }
    if (!tx.startPhysical()) {
        std::printf("[-] поток руки (CATCH) не включился: %s\n", medius_ref::statusName(tx.stats().lastError));
    } else {
        std::printf("[+] поток руки включён на %.0f с (можно подвигать мышью и понажимать кнопки - покажет; можно не трогать)\n", watchS);
        Sleep(static_cast<DWORD>(watchS * 1000.0));
        const auto p = tx.physical();
        std::printf("[+] рука: событий %llu, сумма %+lld,%+lld, поток жив %s, потеряно %llu; физ. кнопок событий %llu, маска сейчас %02X\n",
            static_cast<unsigned long long>(p.samples), static_cast<long long>(p.x), static_cast<long long>(p.y), p.live ? "да" : "НЕТ",
            static_cast<unsigned long long>(p.dropped), static_cast<unsigned long long>(tx.stats().physButtonEvents), tx.physicalButtons());
    }
    const auto s = tx.stats();
    std::printf("[+] библиотека: кадров %llu/%llu, CRC-отбросов %llu, переподключений %llu, перезапусков чипа %llu\n",
        static_cast<unsigned long long>(s.framesTx), static_cast<unsigned long long>(s.framesRx), static_cast<unsigned long long>(s.crcDrops),
        static_cast<unsigned long long>(s.reconnects), static_cast<unsigned long long>(s.restarts));
    tx.close();
    std::printf("[+] закрыто, плата в обычном пропуске\n");
    return 0;
}
