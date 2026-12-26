// pad_info.cpp - что плата medius 3.6.0 знает о геймпаде. Только запросы и подписка на 3 с, ввод не шлёт, окна нет.
//   g++ -std=c++17 -O2 -Wall -Wextra pad_info.cpp -static -o pad_info.exe      запуск: pad_info.exe [COM5]
#include "medius_native.h"
#include <cstdio>
#include <algorithm>
#include <map>
using namespace mn;
int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8); setvbuf(stdout, nullptr, _IONBF, 0);
    const uint8_t t[] = {0x01,0x00,0x06,0x00,0x00,0x64,0x00,0x00,0x00,0x00};
    if (crc16(t, sizeof t) != 0x9E6D) { puts("CRC не сходится с примером из доки"); return 1; }
    Link L; std::string err;
    struct Ep { uint64_t n = 0; std::vector<uint32_t> ts; std::vector<uint8_t> last; };
    std::mutex m; std::map<uint32_t, Ep> eps; int lastSeq = -1; uint64_t seqLost = 0; uint64_t axisEv = 0, btnEv = 0; int16_t ax[4]{}; uint16_t tr[2]{};
    L.onEvent = [&](uint8_t ty, uint8_t sq, const uint8_t* p, size_t n, int64_t) {
        std::lock_guard<std::mutex> g(m);
        if (ty == T_TRAFFIC_EVENT || ty == T_PAD_EVENT || ty == T_USAGE_EVENT) { if (lastSeq >= 0) seqLost += uint8_t(sq - lastSeq - 1); lastSeq = sq; }
        if (ty == T_TRAFFIC_EVENT && n >= 12) {
            Ep& e = eps[(uint32_t(p[5]) << 24) | (uint32_t(rd16(p + 6)) << 8) | p[8]];
            ++e.n; e.ts.push_back(rd32(p)); e.last.assign(p + 12, p + n);
        } else if (ty == T_PAD_EVENT && n >= 19 && p[5] == C_PAD_AXIS) {
            ++axisEv; for (int i = 0; i < 4; ++i) ax[i] = int16_t(rd16(p + 7 + 2 * i)); tr[0] = rd16(p + 15); tr[1] = rd16(p + 17);
        } else if (ty == T_USAGE_EVENT && n >= 8 && p[5] == C_PAD_BTN) { ++btnEv; printf("кнопки: событие dir %u, зажато %u\n", p[6], p[7]); }
        else if (ty == T_LOG) printf("LOG: %.*s\n", int(n), reinterpret_cast<const char*>(p));
    };
    if (!L.open(argc > 1 ? argv[1] : "COM5", err)) { puts(err.c_str()); return 1; }
    std::vector<uint8_t> r; double rtt = 0;
    for (int i = 0; i < 5 && r.empty(); ++i) r = L.query(0, -1, 250, &rtt);
    if (r.size() < 11) { puts("нет ответа на VERSION"); return 1; }
    printf("прошивка %u.%u.%u, протокол %u, имя %.*s, ответ за %.2f мс\n", r[2], r[3], r[4], r[1], int(r.size() - 11), reinterpret_cast<char*>(&r[11]), rtt);
    if (r[1] != 12) { puts("протокол не 12: дальше не идём"); return 1; }
    r = L.query(1); if (r.size() >= 3) { const unsigned f = rd16(&r[1]);
        printf("HEALTH %04X: связь чипов %d, мышь %d, клон настроен %d, инжект %d, темп выучен %d, блокировки %d, геймпад %d\n", f, f & 1, !!(f & 2), !!(f & 4), !!(f & 8), !!(f & 16), !!(f & 32), !!(f & 0x800)); }
    r = L.query(2); if (r.size() >= 11) printf("устройство %04X:%04X, вид %u (3 = геймпад), «%.*s»\n", rd16(&r[1]), rd16(&r[3]), r[10], int(r.size() - 11), reinterpret_cast<char*>(r.data() + 11));
    r = L.query(3); if (r.size() >= 21) printf("CAPS: pad_kind %u (2 = XINPUT), кнопки %016llX, оси %02X, датчики %02X, пальцы %02X, выходы %04X, HID-интерфейсов %u\n", r[7], (unsigned long long)rd64(&r[8]), r[16], r[17], r[18], rd16(&r[19]), r[3]);
    r = L.query(4); if (r.size() >= 6) printf("RATE: родной период %u мкс, опрос клона %u мкс, уверенно %d, шлёт по изменению %d\n", rd16(&r[1]), rd16(&r[3]), r[5] & 1, !!(r[5] & 2));
    for (int id : {1, 2, 3, 4, 5, 6, 7}) { r = L.query(9, id); printf("OPTION %d:", id); for (size_t i = 1; i < r.size(); ++i) printf(" %02X", r[i]); puts(""); }
    auto stats = [&] { auto s = L.query(5); if (s.size() >= 41) printf("STATS: инжект-отчётов %u, tx_drops %u, слито %u, link_rx_drops %u, host_rx_drops %u, relay_drops %u, reset %u, config %u, session %u, рестартов host %u\n",
        rd32(&s[1]), rd16(&s[5]), rd16(&s[7]), rd32(&s[17]), rd32(&s[21]), rd32(&s[25]), rd16(&s[13]), rd16(&s[15]), rd16(&s[29]), rd16(&s[31])); };
    stats();
    L.subscribe(C_PAD_AXIS, true); L.subscribe(C_PAD_BTN, true); L.subscribe(C_VEND_INTR, true); L.subscribe(C_EMIT, true);
    Sleep(3000);
    L.send(T_CATCH, {0xFF, 0xFF, 0xFF, 0, 0, 0});
    Sleep(50);
    { std::lock_guard<std::mutex> g(m);
      printf("за 3 с: событий осей %llu, кнопок %llu; стики L %d,%d R %d,%d, триггеры %u %u\n", (unsigned long long)axisEv, (unsigned long long)btnEv, ax[0], ax[1], ax[2], ax[3], tr[0], tr[1]);
      for (auto& kv : eps) { auto& e = kv.second; std::vector<uint32_t> d; for (size_t i = 1; i < e.ts.size(); ++i) d.push_back(e.ts[i] - e.ts[i - 1]); std::sort(d.begin(), d.end());
        printf("  %s endpoint %u %s: %.0f пакетов/с", (kv.first >> 24) == C_EMIT ? "EMIT (клон -> ПК)" : "VEND_INTR (геймпад)", (kv.first >> 8) & 0xFFFF, (kv.first & 0xFF) == 1 ? "IN" : "OUT", double(e.n) / 3.0);
        if (!d.empty()) printf(", промежуток медиана %u p99 %u макс %u мкс", d[d.size() / 2], d[d.size() * 99 / 100], d.back());
        printf(", последний:"); for (uint8_t b : e.last) printf(" %02X", b); puts(""); } }
    stats();
    L.reset(); Sleep(20);
    printf("потеряно событий по SEQ %llu; кадров принято %llu, битых CRC %llu, hello %llu\n", (unsigned long long)seqLost, (unsigned long long)L.frames, (unsigned long long)L.crcBad, (unsigned long long)L.hellos);
}
