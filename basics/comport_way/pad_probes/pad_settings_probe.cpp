// pad_settings_probe.cpp - пошаговая запись настроек 0x3E / 0x1D (интерполяция платы) с печатью сырых ответов.
//
// Зачем (2026-11-30, V4.165): транспорт геймпада setSmoothing(0) на 4165 вернул «НЕ применилось» (на 4126/4133 работало).
// Проба делает ровно ту же документированную последовательность, что writeImage() транспорта (mak-suite
// protocol/DEVICE_SETTINGS.md): INFO, READ x5 по 96, BEGIN (ревизия, раздел 1), WRITE x5, APPLY; при ошибке DISCARD.
// SAVE не шлётся: в NOR ничего не пишется, перезагрузка платы возвращает сохранённое. Каждый ответ печатается в hex.
//
// Запуск: pad_settings_probe.exe [--port COM5] [--interp 0|1|2] [--dry]
//   --interp N - записать интерполяцию N (0 Off, 1 Fixed, 2 Auto) в смещение 4 образа; остальные байты как прочитаны.
//   --dry      - только INFO и READ, ничего не писать.
// Порт читается без ожидания (правило CLAUDE.md §3 п. 8). Ввод геймпада не шлёт.
// Сборка: g++ -std=c++17 -O2 -Wall -Wextra pad_settings_probe.cpp -static -o pad_settings_probe.exe
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

HANDLE g_h = INVALID_HANDLE_VALUE;
std::vector<uint8_t> g_rx;
int64_t g_freq = 0;
int64_t nowTicks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

bool openPort(const std::string& name) {
    const std::string path = "\\\\.\\" + name;
    g_h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (g_h == INVALID_HANDLE_VALUE) return false;
    SetupComm(g_h, 16384, 4096);
    COMMTIMEOUTS t{};
    t.ReadIntervalTimeout = MAXDWORD;
    t.WriteTotalTimeoutConstant = 200;
    SetCommTimeouts(g_h, &t);
    DCB d{};
    d.DCBlength = sizeof(d);
    GetCommState(g_h, &d);
    d.BaudRate = 4000000;
    d.ByteSize = 8;
    d.Parity = NOPARITY;
    d.StopBits = ONESTOPBIT;
    d.fBinary = TRUE;
    d.fOutxCtsFlow = d.fOutxDsrFlow = FALSE;
    d.fDtrControl = DTR_CONTROL_DISABLE;
    d.fRtsControl = RTS_CONTROL_DISABLE;
    d.fOutX = d.fInX = FALSE;
    d.fAbortOnError = FALSE;
    if (!SetCommState(g_h, &d)) return false;
    PurgeComm(g_h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return true;
}
void pump() {
    uint8_t b[2048];
    DWORD n = 0;
    while (ReadFile(g_h, b, sizeof(b), &n, nullptr) && n > 0) g_rx.insert(g_rx.end(), b, b + n);
}
bool nextFrame(uint8_t& op, std::vector<uint8_t>& pl) {
    size_t i = 0;
    for (; i + 5 <= g_rx.size(); ++i) {
        if (g_rx[i] != 0xDE || g_rx[i + 1] != 0xAD) continue;
        const size_t len = g_rx[i + 2] | (static_cast<size_t>(g_rx[i + 3]) << 8);
        if (len > 1024) continue;
        if (i + 5 + len > g_rx.size()) break;
        op = g_rx[i + 4];
        pl.assign(g_rx.begin() + static_cast<std::ptrdiff_t>(i + 5), g_rx.begin() + static_cast<std::ptrdiff_t>(i + 5 + len));
        g_rx.erase(g_rx.begin(), g_rx.begin() + static_cast<std::ptrdiff_t>(i + 5 + len));
        return true;
    }
    g_rx.erase(g_rx.begin(), g_rx.begin() + static_cast<std::ptrdiff_t>(i));
    return false;
}
std::string hex(const std::vector<uint8_t>& v, size_t max = 24) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < v.size() && i < max; ++i) {
        std::snprintf(b, sizeof(b), "%02X ", v[i]);
        s += b;
    }
    if (v.size() > max) s += "...";
    return s;
}
// Запрос 0x3E с полезной нагрузкой; ждёт первый ответ с тем же опкодом; печатает запрос и ответ.
bool ask(const char* what, const std::vector<uint8_t>& payload, std::vector<uint8_t>& reply, double timeoutMs = 300.0) {
    std::vector<uint8_t> req = {0xDE, 0xAD, static_cast<uint8_t>(payload.size()), static_cast<uint8_t>(payload.size() >> 8), 0x3E};
    req.insert(req.end(), payload.begin(), payload.end());
    DWORD done = 0;
    pump();
    g_rx.clear();
    if (!WriteFile(g_h, req.data(), static_cast<DWORD>(req.size()), &done, nullptr) || done != req.size()) {
        std::printf("  %-10s запись в порт не удалась\n", what);
        return false;
    }
    const int64_t t0 = nowTicks(), end = t0 + static_cast<int64_t>(timeoutMs * 1e-3 * static_cast<double>(g_freq));
    uint8_t op = 0;
    for (;;) {
        while (nextFrame(op, reply)) {
            if (op == 0x3E) {
                const double ms = static_cast<double>(nowTicks() - t0) * 1e3 / static_cast<double>(g_freq);
                std::printf("  %-10s -> [%zu] %s (%.1f мс)  | запрос: %s\n", what, reply.size(), hex(reply).c_str(), ms, hex(payload, 10).c_str());
                return true;
            }
            std::printf("  %-10s (чужой кадр 0x%02X: %s)\n", what, op, hex(reply).c_str());
        }
        if (nowTicks() >= end) {
            std::printf("  %-10s -> НЕТ ОТВЕТА за %.0f мс | запрос: %s\n", what, timeoutMs, hex(payload, 10).c_str());
            return false;
        }
        pump();
        Sleep(0);
    }
}
uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_freq = f.QuadPart;
    std::string port = "COM5";
    int interp = -1;
    bool dry = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--port" && i + 1 < argc) port = argv[++i];
        else if (a == "--interp" && i + 1 < argc) interp = std::atoi(argv[++i]);
        else if (a == "--dry") dry = true;
        else {
            std::printf("pad_settings_probe.exe [--port COM5] [--interp 0|1|2] [--dry]\n");
            return 2;
        }
    }
    if (!dry && (interp < 0 || interp > 2)) {
        std::printf("[-] нужно --interp 0|1|2 или --dry\n");
        return 2;
    }
    if (!openPort(port)) {
        std::printf("[-] %s не открылся: %lu\n", port.c_str(), GetLastError());
        return 1;
    }
    Sleep(200);
    std::vector<uint8_t> r;
    std::printf("== INFO ==\n");
    if (!ask("INFO", {0x1D, 0x00}, r) || r.size() < 14) return 3;
    const uint32_t rev = le32(&r[8]);
    const unsigned imgLen = r[12] | r[13] << 8;
    std::printf("  версия %u, разделы %02X, виды %02X, состояние сохранения %u, ревизия %u, образ %u байт\n", r[3], r[4], r[5], r[6], rev, imgLen);
    std::vector<uint8_t> img(imgLen);
    std::printf("== READ ==\n");
    for (unsigned off = 0; off < imgLen; off += 96) {
        const unsigned len = std::min(96u, imgLen - off);
        if (!ask("READ", {0x1D, 0x01, static_cast<uint8_t>(rev), static_cast<uint8_t>(rev >> 8), static_cast<uint8_t>(rev >> 16),
                          static_cast<uint8_t>(rev >> 24), static_cast<uint8_t>(off), static_cast<uint8_t>(off >> 8), static_cast<uint8_t>(len)},
                 r) ||
            r.size() != 9 + len || r[2] != 0)
            return 3;
        std::copy(r.begin() + 9, r.end(), img.begin() + off);
    }
    std::printf("  интерполяция %u, буфер %u мс\n", le32(&img[4]), le32(&img[8]));
    if (dry) return 0;
    img[4] = static_cast<uint8_t>(interp);
    img[5] = img[6] = img[7] = 0;
    std::printf("== BEGIN (раздел 1) ==\n");
    if (!ask("BEGIN", {0x1D, 0x02, static_cast<uint8_t>(rev), static_cast<uint8_t>(rev >> 8), static_cast<uint8_t>(rev >> 16), static_cast<uint8_t>(rev >> 24), 0x01}, r))
        return 3;
    if (r.size() != 7 || r[2] != 0) {
        std::printf("[-] BEGIN отклонён (статус %u, длина %zu)\n", r.size() > 2 ? r[2] : 255, r.size());
        return 3;
    }
    const uint8_t tk[4] = {r[3], r[4], r[5], r[6]};
    bool ok = true;
    std::printf("== WRITE ==\n");
    for (unsigned off = 0; off < imgLen && ok; off += 96) {
        const unsigned len = std::min(96u, imgLen - off);
        std::vector<uint8_t> w = {0x1D, 0x03, tk[0], tk[1], tk[2], tk[3], static_cast<uint8_t>(off), static_cast<uint8_t>(off >> 8)};
        w.insert(w.end(), img.begin() + off, img.begin() + off + len);
        ok = ask("WRITE", w, r) && r.size() >= 3 && r[2] == 0;
    }
    if (ok) {
        std::printf("== APPLY ==\n");
        ok = ask("APPLY", {0x1D, 0x04, tk[0], tk[1], tk[2], tk[3]}, r, 1000.0) && r.size() >= 3 && r[2] == 0;
    }
    if (!ok) {
        std::printf("== DISCARD ==\n");
        ask("DISCARD", {0x1D, 0x06, tk[0], tk[1], tk[2], tk[3]}, r);
        std::printf("[-] запись не применена\n");
        return 3;
    }
    std::printf("== проверка (INFO + READ первых 12 байт) ==\n");
    if (ask("INFO", {0x1D, 0x00}, r) && r.size() >= 14) {
        const uint32_t rev2 = le32(&r[8]);
        if (ask("READ", {0x1D, 0x01, static_cast<uint8_t>(rev2), static_cast<uint8_t>(rev2 >> 8), static_cast<uint8_t>(rev2 >> 16),
                         static_cast<uint8_t>(rev2 >> 24), 0, 0, 12},
                r) &&
            r.size() == 21)
            std::printf("[+] на плате: интерполяция %u, буфер %u мс (ревизия %u -> %u)\n", le32(&r[13]), le32(&r[17]), rev, rev2);
    }
    CloseHandle(g_h);
    return 0;
}
