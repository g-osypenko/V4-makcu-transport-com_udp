// medius_native.h - минимальный клиент протокола medius 12 (прошивка 3.6.0) напрямую по COM, без medius_capi.dll.
// Нужен, пока библиотеки 3.6.0 нет: 3.5.1 открывает только протокол 11. Источник форматов - llms-full.txt (дока 3.6.0),
// раздел Native API. К прошивке MAKCU отношения не имеет.
// Порт: 6 Мбод, 8N1. Кадр: A5 TYPE SEQ LEN(u16) PAYLOAD CRC16(CCITT, 0x1021, init FFFF, по TYPE..PAYLOAD).
// Чтение порта без ожидания (ReadIntervalTimeout = MAXDWORD): правило проекта после синих экранов CH343.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mn {

inline int64_t qpc() { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }
inline double ticksToMs(int64_t t) {
    static const double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return 1000.0 / double(q.QuadPart); }();
    return double(t) * f;
}
inline uint16_t crc16(const uint8_t* p, size_t n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c = uint16_t(c ^ (uint16_t(*p++) << 8));
        for (int i = 0; i < 8; ++i) c = (c & 0x8000) ? uint16_t((c << 1) ^ 0x1021) : uint16_t(c << 1);
    }
    return c;
}
inline uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
inline uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
inline uint64_t rd64(const uint8_t* p) { return uint64_t(rd32(p)) | (uint64_t(rd32(p + 4)) << 32); }

enum : uint8_t { T_MOVE = 0x01, T_INJECT = 0x03, T_RESET = 0x04, T_QUERY = 0x05, T_RESP = 0x06, T_LOG = 0x08, T_LOCK = 0x0A,
                 T_CATCH = 0x0B, T_USAGE_EVENT = 0x0F, T_OPTION = 0x11, T_TRAFFIC_EVENT = 0x16, T_PAD_EVENT = 0x20 };
enum : uint8_t { C_VEND_INTR = 6, C_EMIT = 9, C_PAD_BTN = 12, C_PAD_AXIS = 13 };
enum : uint8_t { M_LSTICK = 3, M_RSTICK = 4, M_LT = 5, M_RT = 6 };
enum : uint8_t { AX_LX = 0, AX_LY = 1, AX_RX = 2, AX_RY = 3, AX_LT = 4, AX_RT = 5 };
enum : uint8_t { DIR_BOTH = 0, DIR_POS = 1, DIR_NEG = 2, DIR_WITH = 3, DIR_AGAINST = 4 };

class Link {
public:
    // Вызывается из потока чтения на каждый кадр, кроме RESP на свой запрос: type, seq, payload, len, время приёма (QPC)
    std::function<void(uint8_t, uint8_t, const uint8_t*, size_t, int64_t)> onEvent;

    ~Link() { close(); }

    bool open(const std::string& port, std::string& err) {
        h_ = CreateFileA(("\\\\.\\" + port).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            err = port + ": не открылся, ошибка " + std::to_string(e) + (e == 5 ? " (порт занят: дашборд в браузере или другая программа)" : "");
            return false;
        }
        SetupComm(h_, 1 << 16, 1 << 16);
        DCB d{}; d.DCBlength = sizeof d;
        GetCommState(h_, &d);
        d.BaudRate = 6000000; d.ByteSize = 8; d.Parity = NOPARITY; d.StopBits = ONESTOPBIT;
        d.fBinary = TRUE; d.fParity = FALSE; d.fOutxCtsFlow = d.fOutxDsrFlow = FALSE; d.fOutX = d.fInX = FALSE;
        d.fDtrControl = DTR_CONTROL_ENABLE; d.fRtsControl = RTS_CONTROL_ENABLE;
        if (!SetCommState(h_, &d)) { err = "SetCommState 6 Мбод: ошибка " + std::to_string(GetLastError()); CloseHandle(h_); h_ = INVALID_HANDLE_VALUE; return false; }
        COMMTIMEOUTS t{}; t.ReadIntervalTimeout = MAXDWORD; t.WriteTotalTimeoutConstant = 200;
        SetCommTimeouts(h_, &t);
        PurgeComm(h_, PURGE_RXCLEAR | PURGE_TXCLEAR);
        run_ = true;
        rx_ = std::thread([this] { readLoop(); });
        // Плата после 1000 мс тишины сбрасывает всё: инжект, блокировки, подписки. Любой кадр сбрасывает таймер.
        ka_ = std::thread([this] { while (run_) { if (keepalive && ticksToMs(qpc() - lastSent_) > 250) send(T_QUERY, {1}, 0xFF); Sleep(50); } });
        return true;
    }
    void close() {
        if (h_ == INVALID_HANDLE_VALUE) return;
        run_ = false;
        if (ka_.joinable()) ka_.join();
        if (rx_.joinable()) rx_.join();
        CloseHandle(h_); h_ = INVALID_HANDLE_VALUE;
    }
    bool dead() const { return dead_; }

    bool send(uint8_t type, const std::vector<uint8_t>& pl, uint8_t seq = 0) {
        uint8_t f[600]; const size_t n = pl.size();
        f[0] = 0xA5; f[1] = type; f[2] = seq; f[3] = uint8_t(n); f[4] = uint8_t(n >> 8);
        if (n) memcpy(f + 5, pl.data(), n);
        const uint16_t c = crc16(f + 1, 4 + n);
        f[5 + n] = uint8_t(c); f[6 + n] = uint8_t(c >> 8);
        std::lock_guard<std::mutex> g(wm_);
        DWORD w = 0;
        if (!WriteFile(h_, f, DWORD(n + 7), &w, nullptr) || w != n + 7) { ++writeFail; if (GetLastError() != ERROR_SUCCESS) dead_ = true; return false; }
        ++sent; lastSent_ = qpc();
        return true;
    }

    // QUERY -> RESP. Пустой вектор - нет ответа за timeoutMs. Первый байт ответа = what.
    std::vector<uint8_t> query(uint8_t what, int id = -1, int timeoutMs = 300, double* rttMs = nullptr) {
        std::lock_guard<std::mutex> q(qm_);
        qseq_ = uint8_t(qseq_ >= 254 ? 1 : qseq_ + 1);
        { std::lock_guard<std::mutex> g(rm_); want_ = qseq_; got_ = false; }
        std::vector<uint8_t> pl{what}; if (id >= 0) pl.push_back(uint8_t(id));
        const int64_t t0 = qpc();
        if (!send(T_QUERY, pl, qseq_)) return {};
        while (ticksToMs(qpc() - t0) < timeoutMs) {
            { std::lock_guard<std::mutex> g(rm_); if (got_) { if (rttMs) *rttMs = ticksToMs(gotAt_ - t0); want_ = 0; return resp_; } }
            SwitchToThread();
        }
        std::lock_guard<std::mutex> g(rm_); want_ = 0;
        return {};
    }

    static void put32(std::vector<uint8_t>& v, int32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(uint32_t(x) >> (8 * i))); }
    // +x вправо, +y ВНИЗ; прибавляется к руке; 0,0 - вернуть стик руке. now: без размазывания SPREAD
    bool stick(uint8_t motion, int x, int y, bool now) { std::vector<uint8_t> p{motion}; put32(p, x); put32(p, y); p.push_back(now ? 1 : 0); return send(T_MOVE, p); }
    bool trigger(uint8_t motion, int v, bool now) { std::vector<uint8_t> p{motion}; put32(p, v); p.push_back(now ? 1 : 0); return send(T_MOVE, p); }
    bool button(uint16_t id, uint8_t action) { return send(T_INJECT, {C_PAD_BTN, uint8_t(id), uint8_t(id >> 8), action}); }  // 1 нажать, 0 отпустить
    bool scale(uint8_t cls, uint16_t id, uint8_t dir, int16_t pct) { return send(T_LOCK, {cls, uint8_t(id), uint8_t(id >> 8), dir, uint8_t(pct), uint8_t(uint16_t(pct) >> 8)}); }
    bool subscribe(uint8_t cls, bool on, uint8_t snaplen = 0) { return send(T_CATCH, {cls, 0xFF, 0xFF, 0, uint8_t(on ? 1 : 0), snaplen}); }
    bool reset() { return send(T_RESET, {0}); }

    std::atomic<bool> keepalive{true};
    std::atomic<uint64_t> sent{0}, writeFail{0}, crcBad{0}, frames{0}, hellos{0};

private:
    void readLoop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        HANDLE tm = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
        std::vector<uint8_t> b; b.reserve(1 << 16);
        uint8_t tmp[4096];
        while (run_) {
            DWORD n = 0;
            if (!ReadFile(h_, tmp, sizeof tmp, &n, nullptr)) { dead_ = true; Sleep(5); continue; }
            if (!n) {
                if (tm) { LARGE_INTEGER due; due.QuadPart = -2000; SetWaitableTimer(tm, &due, 0, nullptr, nullptr, FALSE); WaitForSingleObject(tm, 5); }
                else Sleep(1);
                continue;
            }
            const int64_t at = qpc();
            b.insert(b.end(), tmp, tmp + n);
            size_t i = 0;
            while (b.size() - i >= 7) {
                if (b[i] != 0xA5) { ++i; continue; }
                const size_t len = rd16(&b[i + 3]);
                if (len > 512) { ++i; continue; }
                if (b.size() - i < len + 7) break;
                if (crc16(&b[i + 1], 4 + len) != rd16(&b[i + 5 + len])) { ++crcBad; ++i; continue; }
                handle(b[i + 1], b[i + 2], &b[i + 5], len, at);
                i += len + 7;
            }
            b.erase(b.begin(), b.begin() + ptrdiff_t(i));
        }
        if (tm) CloseHandle(tm);
    }
    void handle(uint8_t type, uint8_t seq, const uint8_t* p, size_t n, int64_t at) {
        ++frames;
        if (type == T_RESP) {
            if (seq == 0) { ++hellos; return; }
            std::lock_guard<std::mutex> g(rm_);
            if (seq == want_) { resp_.assign(p, p + n); gotAt_ = at; got_ = true; }
            return;
        }
        if (onEvent) onEvent(type, seq, p, n, at);
    }
    HANDLE h_ = INVALID_HANDLE_VALUE;
    std::thread rx_, ka_;
    std::atomic<int64_t> lastSent_{0};
    std::atomic<bool> run_{false}, dead_{false};
    std::mutex wm_, qm_, rm_;
    std::vector<uint8_t> resp_;
    uint8_t want_ = 0, qseq_ = 0;
    bool got_ = false;
    int64_t gotAt_ = 0;
};

}  // namespace mn
