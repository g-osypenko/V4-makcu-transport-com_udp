#pragma once
// board_emulator.h - эмулятор простой платы (Arduino 32U4, Pico, ESP32) с km.* для самопроверки транспорта без железа.
//
// В отличие от ferrum_emulator.h здесь есть время: линия UART с её скоростью, буфер приёма, цена команды, опрос мыши по USB.
// Числа - из исходников ядер (2026-12-24, ссылки в ../README.md §3): приём 64 байта у AVR, 256 у Pico и ESP32; опрос HID 1 мс у
// AVR и ESP32, 10 мс у Pico по умолчанию; Mouse.move у AVR молча режет шаг до +-127; без DTR плата со своим USB не отвечает.
// Это модель: на настоящей плате не сверялась.

#include "km_transport.h"
#include "../firmware/km_board/km_core.h"

namespace km_ref {

class BoardEmu : public IPort {
public:
    struct Config {
        bool firmware = false;           // настоящий разбор km_core.h (наш km_board.ino); иначе - "чужой скетч" ниже
        bool nativeUsb = true;           // USB платы: лишнее не теряется, запись ждёт; false - UART: лишнее теряется
        uint32_t baud = 115200;          // линия UART
        int rxCap = 256;                 // буфер приёма, байт
        double hidMs = 1;                // опрос мыши по USB
        double cmdMs = 0.03;             // разбор одной команды
        double replyMs = 0.5;            // путь ответа до ПК
        bool needDtr = true, lines = true;  // без DTR молчит; lines - поднял ли его транспорт
        double bootMs = 0;               // загрузка после каждого открытия порта (Uno: ~1600)
        std::string banner;              // что печатает при старте
        std::string version = "km.emu";  // ответ на km.version(); пусто - не отвечает ни на что
        std::string ack;                 // ответ на каждую мутацию
        std::string unknown;             // ответ на незнакомую команду
        bool echo = false, prompt = false;
        bool buttonQuery = true, locks = false;
        int debugEvery = 0;              // раз в N команд печатает отладочную строку
    };
    struct Result {
        int64_t x = 0, y = 0, wheel = 0;  // пришло в ПК отчётами
        uint64_t reports = 0, moveCmds = 0, commands = 0, overflow = 0, clipped = 0, boots = 0;
        int maxStep = 0;
        uint8_t buttons = 0;
        double maxLagMs = 0;  // от прихода байта в плату до выполнения команды, наибольшее
    };

    explicit BoardEmu(Config c) : cfg_(std::move(c)), core_(&BoardEmu::coreReply, this) {}

    bool open(std::string& error) override {
        std::lock_guard<std::mutex> g(m_);
        if (failOpen_ > 0) {
            --failOpen_;
            error = "emu: порт пропал";
            return false;
        }
        open_ = true;
        boot();
        return true;
    }
    void close() override {
        std::lock_guard<std::mutex> g(m_);
        if (open_) advance(nowMs());
        open_ = false;
    }
    bool write(const char* d, size_t n) override { return writeSome(d, n) == static_cast<int>(n); }
    int writeSome(const char* d, size_t n) override {
        std::lock_guard<std::mutex> g(m_);
        if (!open_) return -1;
        const double now = nowMs();
        advance(now);
        if (stuck_) return 0;
        if (!cfg_.nativeUsb) {
            const double byteMs = 10000.0 / cfg_.baud;
            for (size_t i = 0; i < n; ++i) {
                wireT_ = std::max(wireT_, now) + byteMs;
                wire_.push_back({wireT_, d[i]});
            }
            return static_cast<int>(n);
        }
        const size_t room = static_cast<size_t>(cfg_.rxCap) - std::min(static_cast<size_t>(cfg_.rxCap), fifo_.size());
        const size_t k = std::min(room, n);
        for (size_t i = 0; i < k; ++i) fifo_.push_back({now, d[i]});
        return static_cast<int>(k);
    }
    int read(char* d, size_t cap) override {
        std::lock_guard<std::mutex> g(m_);
        if (!open_) return -1;
        const double now = nowMs();
        advance(now);
        if (drop_) {
            drop_ = false;
            open_ = false;
            return -1;
        }
        size_t k = 0;
        while (k < cap && !out_.empty() && out_.front().t <= now) {
            d[k++] = out_.front().c;
            out_.pop_front();
        }
        return static_cast<int>(k);
    }
    std::string name() const override { return "BOARD"; }
    uint32_t bytesPerSec() const override { return cfg_.nativeUsb ? 0 : cfg_.baud / 10; }

    // ---- рычаги теста
    Result result() {
        std::lock_guard<std::mutex> g(m_);
        if (open_) advance(nowMs());
        Result r = r_;
        return r;
    }
    void dropPort(int failOpens) {  // выдернули кабель: следующий read() - ошибка, затем failOpens неудачных открытий
        std::lock_guard<std::mutex> g(m_);
        drop_ = true;
        failOpen_ = failOpens;
    }
    void hang(bool on) {  // плата зависла: порт жив, но ничего не читает и не отвечает
        std::lock_guard<std::mutex> g(m_);
        advance(nowMs());
        hung_ = on;
        if (!on) devT_ = nowMs();
    }
    void stick(bool on) {  // USB не принимает данные совсем
        std::lock_guard<std::mutex> g(m_);
        stuck_ = on;
    }
    void setCmdMs(double ms) {
        std::lock_guard<std::mutex> g(m_);
        cfg_.cmdMs = ms;
    }
    bool locked(int axis) {
        std::lock_guard<std::mutex> g(m_);
        return lock_[axis];
    }

private:
    struct Ev {
        double t;
        char c;
    };
    static double nowMs() { return qpcToMs(qpcNow()); }

    void boot() {
        ++r_.boots;
        fifo_.clear();
        wire_.clear();
        out_.clear();
        line_.clear();
        core_.reset();
        r_.buttons = 0;
        lock_[0] = lock_[1] = false;
        const double now = nowMs();
        devT_ = nextSlot_ = now;
        wireT_ = now;
        bootUntil_ = now + cfg_.bootMs;
        if (!cfg_.banner.empty()) send(cfg_.banner, bootUntil_);
    }
    void send(const std::string& s, double t) {
        if (cfg_.needDtr && !cfg_.lines) return;
        const double byteMs = cfg_.nativeUsb ? 0 : 10000.0 / cfg_.baud;
        double at = std::max(t + cfg_.replyMs, out_.empty() ? 0 : out_.back().t);
        for (char c : s) out_.push_back({at += byteMs, c});
    }
    void sendLine(const std::string& s) { send(s + "\r\n", devT_); }
    static void coreReply(void* ctx, const char* line) { static_cast<BoardEmu*>(ctx)->sendLine(line); }

    void report(int x, int y, int w, uint8_t b) {
        ++r_.reports;
        r_.x += x;
        r_.y += y;
        r_.wheel += w;
        r_.buttons = b;
        r_.maxStep = std::max(r_.maxStep, std::max(std::abs(x), std::abs(y)));
    }
    // Блокирующая отправка, как SendReport: ждать, пока ПК заберёт прошлый отчёт.
    void blockForSlot() {
        devT_ = std::max(devT_, nextSlot_);
        nextSlot_ = devT_ + cfg_.hidMs;
    }

    void advance(double now) {
        if (hung_) return;
        while (devT_ < now) {
            while (!wire_.empty() && wire_.front().t <= devT_) {
                if (wire_.front().t < bootUntil_) {  // загрузчик съедает
                } else if (static_cast<int>(fifo_.size()) >= cfg_.rxCap) {
                    ++r_.overflow;
                } else {
                    fifo_.push_back(wire_.front());
                }
                wire_.pop_front();
            }
            if (devT_ < bootUntil_) {
                fifo_.clear();
                devT_ = std::min(now, bootUntil_);
                continue;
            }
            if (cfg_.firmware) {
                core_.tick(static_cast<uint32_t>(devT_), cfg_.lines);
                KmReport r;
                if (core_.hasReport() && devT_ >= nextSlot_ && core_.takeReport(r)) {
                    nextSlot_ = devT_ + cfg_.hidMs;
                    report(r.x, r.y, r.wheel, r.buttons);
                }
            }
            if (fifo_.empty() || (cfg_.firmware && core_.busy())) {
                double next = now;
                if (!wire_.empty()) next = std::min(next, wire_.front().t);
                if (cfg_.firmware) next = std::min(next, core_.hasReport() ? std::max(nextSlot_, devT_ + 0.01) : devT_ + 5);
                devT_ = std::max(next, devT_ + 0.001);
                continue;
            }
            const Ev e = fifo_.front();
            fifo_.pop_front();
            devT_ += 0.001;
            if (e.c == '\n') r_.maxLagMs = std::max(r_.maxLagMs, devT_ - e.t);
            if (cfg_.firmware) {
                if (e.c == '\n') {
                    ++r_.commands;
                    devT_ += cfg_.cmdMs;
                }
                core_.feed(e.c, static_cast<uint32_t>(devT_));
            } else if (e.c == '\r' || e.c == '\n') {
                if (!line_.empty()) sketch(line_);
                line_.clear();
            } else {
                line_ += e.c;
            }
        }
    }

    // "Чужой скетч": разбирает строку и сразу зовёт блокирующую Mouse.move / press.
    void sketch(const std::string& s) {
        ++r_.commands;
        devT_ += cfg_.cmdMs;
        if (cfg_.echo) sendLine(s);
        if (cfg_.debugEvery && r_.commands % static_cast<uint64_t>(cfg_.debugEvery) == 0) sendLine("dbg loop " + std::to_string(r_.commands));
        bool mutation = true, known = true;
        int a = 0, b = 0;
        char tail = 0;
        static const char* names[5] = {"left", "right", "middle", "side1", "side2"};
        if (std::sscanf(s.c_str(), "km.move(%d,%d%c", &a, &b, &tail) == 3 && tail == ')') {
            ++r_.moveCmds;
            const int x = std::max(-127, std::min(127, a)), y = std::max(-127, std::min(127, b));
            if (x != a || y != b) ++r_.clipped;
            blockForSlot();
            report(x, y, 0, r_.buttons);
        } else if (std::sscanf(s.c_str(), "km.wheel(%d%c", &a, &tail) == 2 && tail == ')') {
            blockForSlot();
            report(0, 0, a, r_.buttons);
        } else if (cfg_.locks && std::sscanf(s.c_str(), "km.lock_m%c(%d)", &tail, &a) == 2 && (tail == 'x' || tail == 'y')) {
            lock_[tail == 'y'] = a != 0;
        } else if (cfg_.locks && (s == "km.lock_mx()" || s == "km.lock_my()")) {
            mutation = false;
            sendLine(lock_[s[9] == 'y'] ? "1" : "0");
        } else if (s == "km.version()" && !cfg_.version.empty()) {
            mutation = false;
            sendLine(cfg_.version);
        } else {
            known = false;
            for (int i = 0; i < 5; ++i) {
                const std::string n = std::string("km.") + names[i];
                const uint8_t bit = static_cast<uint8_t>(1u << i);
                if (s == n + "()" && cfg_.buttonQuery && !cfg_.version.empty()) {
                    known = true;
                    mutation = false;
                    sendLine((r_.buttons & bit) ? "1" : "0");
                } else if (s == n + "(1)" || s == n + "(0)") {
                    known = true;
                    blockForSlot();
                    report(0, 0, 0, static_cast<uint8_t>(s[s.size() - 2] == '1' ? (r_.buttons | bit) : (r_.buttons & ~bit)));
                }
            }
        }
        if (!known) {
            if (!cfg_.unknown.empty()) sendLine(cfg_.unknown);
        } else if (mutation && !cfg_.ack.empty()) {
            sendLine(cfg_.ack);
        }
        if (cfg_.prompt) send(">>> ", devT_);
    }

    std::mutex m_;
    Config cfg_;
    KmCore core_;
    bool open_ = false, drop_ = false, hung_ = false, stuck_ = false;
    int failOpen_ = 0;
    bool lock_[2] = {};
    std::deque<Ev> wire_, fifo_, out_;
    std::string line_;
    double devT_ = 0, nextSlot_ = 0, wireT_ = 0, bootUntil_ = 0;
    Result r_;
};

// Транспорт владеет портом, эмулятор остаётся у теста.
class BorrowPort : public IPort {
public:
    explicit BorrowPort(IPort& p) : p_(p) {}
    bool open(std::string& e) override { return p_.open(e); }
    void close() override { p_.close(); }
    bool write(const char* d, size_t n) override { return p_.write(d, n); }
    int writeSome(const char* d, size_t n) override { return p_.writeSome(d, n); }
    int read(char* d, size_t c) override { return p_.read(d, c); }
    std::string name() const override { return p_.name(); }
    uint32_t bytesPerSec() const override { return p_.bytesPerSec(); }

private:
    IPort& p_;
};

}  // namespace km_ref
