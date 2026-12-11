#pragma once
// ferrum_emulator.h - эмулятор устройства для самопроверки транспорта без железа. Только для тестов.
//
// Поведение взято из документации Ferrum (docs.xferrum.dev, книга целиком через print.html, 2026-12-11) и из
// mak-suite/protocol/KM_API.md + наших замеров MAKCU (basics/comport_way/README.md). Это модель, а не устройство:
// задержек, темпа и очеловечивания нет. Чего документация не говорит, эмулятор делает простейшим образом (помечено "?").
//
// Ferrum: эхо включено по умолчанию и снова включается при закрытии порта; эхо = строка + \r\n, результат + \r\n,
// приглашение ">>> "; при выключенном эхе - только результат + \r\n; неверная строка молча выбрасывается; неизвестные
// km.* / device.* - эхо и ничего; несколько команд через ';' - эхо один раз, результат последней.
// MAKCU: запрос - всегда эхо + результат + приглашение; мутация молчит (эхо выкл.) или эхо + приглашение; ошибка -
// эхо + ERR + приглашение при любом эхе; события кнопок - двоичные DE AD 03 00 53 01 id state.

#include "ferrum_km_transport.h"

#include <cctype>
#include <map>
#include <random>

namespace ferrum_ref {

class EmuPort : public IPort {
public:
    enum class Kind { Ferrum, FerrumLegacy, Makcu };
    struct Config {
        Kind kind = Kind::Ferrum;
        bool echoStripped = false;  // ? эхо очищенной строки (без пробелов) вместо исходной
        size_t maxChunk = 0;        // read() отдаёт куски случайной длины 1..maxChunk (0 - всё сразу)
        unsigned seed = 1;
    };
    // Что видит Output PC (игровой ПК): инжект + рука после блокировок и масштаба.
    struct Output {
        int64_t injX = 0, injY = 0, injWheel = 0;
        int64_t physX = 0, physY = 0, physWheel = 0;
        uint8_t buttons = 0;  // инжект | (рука без заблокированных)
        uint64_t moveCmds = 0, clicks[5] = {0, 0, 0, 0, 0};
    };

    explicit EmuPort(Config c) : cfg_(c), rng_(c.seed) {}

    bool open(std::string& error) override {
        std::lock_guard<std::mutex> g(m_);
        if (failOpen_ > 0) {
            --failOpen_;
            error = "emu: порт пропал";
            return false;
        }
        connected_ = true;
        out_.clear();
        line_.clear();
        if (cfg_.kind != Kind::Makcu) echo_ = true;  // Ferrum: закрытие порта включает эхо
        ++opens_;
        return true;
    }
    void close() override {
        std::lock_guard<std::mutex> g(m_);
        connected_ = false;
    }
    bool write(const char* data, size_t n) override {
        std::lock_guard<std::mutex> g(m_);
        if (!connected_) return false;
        for (size_t i = 0; i < n; ++i) {
            const char c = data[i];
            if (c == '\r' || c == '\n') {
                if (!line_.empty()) processLine(line_);
                line_.clear();
            } else {
                line_ += c;
            }
        }
        return true;
    }
    int read(char* data, size_t cap) override {
        std::lock_guard<std::mutex> g(m_);
        if (dropNow_) {
            dropNow_ = false;
            connected_ = false;
            return -1;
        }
        if (!connected_) return -1;
        size_t k = std::min(cap, out_.size());
        if (cfg_.maxChunk && k > 0) k = std::min(k, static_cast<size_t>(1 + rng_() % cfg_.maxChunk));
        std::memcpy(data, out_.data(), k);
        out_.erase(0, k);
        return static_cast<int>(k);
    }
    std::string name() const override { return "EMU"; }

    // ---- рычаги теста -----------------------------------------------------------------------------------------------
    // Рука двинула мышь (один отчёт).
    void physMove(int dx, int dy, int w = 0) {
        std::lock_guard<std::mutex> g(m_);
        catchPhysX_ += dx;
        catchPhysY_ += dy;
        if (axesCb_ && cfg_.kind == Kind::Ferrum)
            out_ += "Axes(" + std::to_string(dx) + ", " + std::to_string(dy) + ", " + std::to_string(w) + ")\r\n>>> ";
        out_phys(0, dx);
        out_phys(1, dy);
        out_phys(2, w);
    }
    // Рука нажала / отпустила кнопки (маска бит 0 левая ... бит 4 Side2).
    void physButtons(uint8_t mask) {
        std::lock_guard<std::mutex> g(m_);
        const uint8_t changed = static_cast<uint8_t>(mask ^ physBtn_);
        physBtn_ = mask;
        if (!buttonsCb_ || !changed) return;
        if (cfg_.kind == Kind::Makcu) {
            for (int b = 0; b < 5; ++b)
                if (changed & (1u << b)) {
                    const char f[8] = {'\xDE', '\xAD', 3, 0, 0x53, 1, static_cast<char>(b), static_cast<char>((mask >> b) & 1)};
                    out_.append(f, 8);
                }
        } else {
            out_ += "km.";
            out_ += static_cast<char>(mask);
            out_ += "\r\n>>> ";
        }
    }
    void dropConnection(int failOpens = 0) {  // следующий read() - ошибка; затем failOpens неудачных open()
        std::lock_guard<std::mutex> g(m_);
        dropNow_ = true;
        failOpen_ = failOpens;
    }
    void resetDevice() {  // устройство перезапустилось: кнопки, блокировки, масштаб, потоки - по умолчанию
        std::lock_guard<std::mutex> g(m_);
        swBtn_ = btnLock_ = 0;
        for (auto& a : axLock_) a[0] = a[1] = false;
        for (auto& a : scale_) a[0] = a[1] = 1.0;
        axesCb_ = buttonsCb_ = false;
        if (cfg_.kind != Kind::Makcu) echo_ = true;
    }
    void setEchoOverride(const std::string& s) {  // следующие эхо - этим текстом (устройство повторяет не буква в букву)
        std::lock_guard<std::mutex> g(m_);
        echoOverride_ = s;
    }
    void discardNextLines(int n) {  // молча выбросить n строк (как Ferrum выбрасывает неверные)
        std::lock_guard<std::mutex> g(m_);
        discard_ = n;
    }
    Output output() {
        std::lock_guard<std::mutex> g(m_);
        Output o = outp_;
        o.buttons = static_cast<uint8_t>(swBtn_ | (physBtn_ & ~btnLock_));
        return o;
    }
    uint8_t swButtons() {
        std::lock_guard<std::mutex> g(m_);
        return swBtn_;
    }
    uint8_t buttonLocks() {
        std::lock_guard<std::mutex> g(m_);
        return btnLock_;
    }
    bool axisLocked(int axis, int dirIdx) {
        std::lock_guard<std::mutex> g(m_);
        return axLock_[axis][dirIdx];
    }
    double scale(int axis, int dirIdx) {
        std::lock_guard<std::mutex> g(m_);
        return scale_[axis][dirIdx];
    }
    bool echo() {
        std::lock_guard<std::mutex> g(m_);
        return echo_;
    }
    bool axesCb() {
        std::lock_guard<std::mutex> g(m_);
        return axesCb_;
    }
    bool buttonsCb() {
        std::lock_guard<std::mutex> g(m_);
        return buttonsCb_;
    }
    int rendering() {
        std::lock_guard<std::mutex> g(m_);
        return rendering_;
    }
    int opens() {
        std::lock_guard<std::mutex> g(m_);
        return opens_;
    }
    uint64_t linesSeen() {
        std::lock_guard<std::mutex> g(m_);
        return linesSeen_;
    }
    void setEchoPersisted(bool on) {  // MAKCU: эхо хранится в настройках
        std::lock_guard<std::mutex> g(m_);
        echo_ = on;
    }

private:
    static bool allowedChar(char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || std::strchr("+-_.,()[];=", c) != nullptr;
    }
    void out_phys(int axis, int v) {
        if (!v) return;
        const int d = v > 0 ? 0 : 1;
        if (axLock_[axis][d]) return;
        double& acc = frac_[axis];
        acc += v * scale_[axis][d];
        const int64_t whole = static_cast<int64_t>(acc);  // к нулю
        acc -= static_cast<double>(whole);
        (axis == 0 ? outp_.physX : axis == 1 ? outp_.physY : outp_.physWheel) += whole;
    }

    // Разбор "имя(арг1,арг2)" -> имя и аргументы; false - строка неверная.
    static bool splitCmd(const std::string& s, std::string& name, std::vector<std::string>& args) {
        const size_t lp = s.find('(');
        if (lp == std::string::npos || lp == 0 || s.back() != ')') return false;
        if (s.find('(', lp + 1) != std::string::npos || s.find(')') != s.size() - 1) return false;
        name = s.substr(0, lp);
        args.clear();
        const std::string a = s.substr(lp + 1, s.size() - lp - 2);
        if (a.empty()) return true;
        size_t st = 0;
        for (;;) {
            const size_t c = a.find(',', st);
            args.push_back(a.substr(st, c == std::string::npos ? std::string::npos : c - st));
            if (c == std::string::npos) break;
            st = c + 1;
        }
        return true;
    }
    static bool toInt(const std::string& s, long& v) {
        if (s.empty()) return false;
        char* e = nullptr;
        v = std::strtol(s.c_str(), &e, 10);
        return e && *e == 0;
    }
    static bool toDouble(const std::string& s, double& v) {
        if (s.empty()) return false;
        char* e = nullptr;
        v = std::strtod(s.c_str(), &e);
        return e && *e == 0;
    }
    static std::string fmt1(double v) {
        char b[32];
        std::snprintf(b, sizeof b, "%.1f", v);
        if (std::fabs(v * 10 - std::round(v * 10)) > 1e-9) std::snprintf(b, sizeof b, "%g", v);
        return b;
    }

    void processLine(const std::string& raw) {
        ++linesSeen_;
        if (discard_ > 0) {
            --discard_;
            return;
        }
        const bool makcu = cfg_.kind == Kind::Makcu;
        std::string s;
        for (char c : raw)
            if (makcu ? (c != ' ' && c != '\t') : allowedChar(c)) s += c;
        std::string echoText = !echoOverride_.empty() ? echoOverride_ : cfg_.echoStripped ? s : raw;
        // Ferrum: несколько команд через ';'
        std::vector<std::string> parts;
        if (!makcu) {
            size_t st = 0;
            for (;;) {
                const size_t c = s.find(';', st);
                parts.push_back(s.substr(st, c == std::string::npos ? std::string::npos : c - st));
                if (c == std::string::npos) break;
                st = c + 1;
            }
        } else {
            parts.push_back(s);
        }
        std::string name;
        std::vector<std::string> args;
        for (const auto& p : parts)
            if (!splitCmd(p, name, args)) {
                if (makcu) out_ += echoText + "\r\nERR\r\n>>> ";
                return;  // Ferrum: неверная строка молча выбрасывается
            }
        bool hasResult = false, err = false;
        std::string result;
        for (const auto& p : parts) {
            splitCmd(p, name, args);
            std::string r;
            const int rc = exec(name, args, r);  // 0 - мутация, 1 - результат, -1 - ошибка/не поддержано
            if (rc == 1) {
                hasResult = true;
                result = r;
            } else if (rc < 0) {
                err = true;
            }
        }
        if (makcu) {
            if (err) out_ += echoText + "\r\nERR\r\n>>> ";
            // MAKCU 4165 (замер 2026-12-11): при выключенном эхе запрос - без эха, только результат и приглашение.
            else if (hasResult) out_ += (echo_ ? echoText + "\r\n" : std::string()) + result + "\r\n>>> ";
            else if (echo_ || echoJustEnabled_) out_ += echoText + "\r\n>>> ";
            echoJustEnabled_ = false;
            return;
        }
        // Ferrum: эхо определяется состоянием на момент приёма строки (? документация не уточняет для km.echo)
        const bool echoNow = echo_ || echoWasOn_;
        echoWasOn_ = false;
        if (echoNow) {
            out_ += echoText + "\r\n";
            if (hasResult) out_ += result + "\r\n";
            out_ += ">>> ";
        } else if (hasResult) {
            out_ += result + "\r\n";
        }
    }

    // Возвращает 0 - мутация выполнена, 1 - есть результат r, -1 - ошибка / не поддерживается (Ferrum: игнор).
    int exec(const std::string& name, const std::vector<std::string>& a, std::string& r) {
        const bool makcu = cfg_.kind == Kind::Makcu;
        const bool legacy = cfg_.kind == Kind::FerrumLegacy;
        auto boolArg = [&](bool& target) -> int {
            if (a.empty()) {
                r = target ? "1" : "0";
                return 1;
            }
            long v;
            if (a.size() != 1 || !toInt(a[0], v)) return -1;
            if (makcu && v != 0 && v != 1) return -1;
            target = v != 0;
            return 0;
        };
        if (name == "km.version" && a.empty()) {
            r = makcu ? "km.MAKCU" : legacy ? "kmbox: 2.0.0 Aug 31 2020 21:49:51" : "kmbox: Ferrum";
            return 1;
        }
        if (name == "km.echo") {
            const bool was = echo_;
            const int rc = boolArg(echo_);
            if (rc == 0 && !makcu) echoWasOn_ = was;  // эхо самой km.echo(0) ещё выходит
            if (rc == 0 && makcu && echo_ && !was) echoJustEnabled_ = true;
            return rc;
        }
        if (name == "km.move") {
            long x, y;
            if (a.size() != 2 || !toInt(a[0], x) || !toInt(a[1], y)) return -1;
            outp_.injX += x;
            outp_.injY += y;
            ++outp_.moveCmds;
            return 0;
        }
        if (name == "km.wheel") {
            long w;
            if (a.size() != 1 || !toInt(a[0], w)) return -1;
            if (!makcu) w = std::max(-128L, std::min(127L, w));
            outp_.injWheel += w;
            return 0;
        }
        static const char* btn[5] = {"km.left", "km.right", "km.middle", "km.side1", "km.side2"};
        for (int b = 0; b < 5; ++b)
            if (name == btn[b]) {
                bool down = (swBtn_ >> b) & 1;
                const int rc = boolArg(down);
                if (rc == 0) swBtn_ = static_cast<uint8_t>(down ? (swBtn_ | (1u << b)) : (swBtn_ & ~(1u << b)));
                return rc;
            }
        if (name == "km.click") {
            long n;
            if (makcu || a.size() != 1 || !toInt(a[0], n) || n < 0 || n > 4) return -1;
            ++outp_.clicks[n];
            return 0;
        }
        static const char* lockBtn[5] = {"km.lock_ml", "km.lock_mr", "km.lock_mm", "km.lock_ms1", "km.lock_ms2"};
        for (int b = 0; b < 5; ++b)
            if (name == lockBtn[b]) {
                bool l = (btnLock_ >> b) & 1;
                const int rc = boolArg(l);
                if (rc == 0) btnLock_ = static_cast<uint8_t>(l ? (btnLock_ | (1u << b)) : (btnLock_ & ~(1u << b)));
                return rc;
            }
        static const char* axes[3] = {"mx", "my", "mw"};
        for (int ax = 0; ax < 3; ++ax) {
            const std::string base = std::string("km.lock_") + axes[ax];
            if (name == base || name == base + "+" || name == base + "-") {
                if (legacy && (ax == 2 || name != base)) return -1;
                const int d = name == base ? -1 : (name.back() == '+' ? 0 : 1);
                if (a.empty()) {
                    r = (d < 0 ? (axLock_[ax][0] || axLock_[ax][1]) : axLock_[ax][d]) ? "1" : "0";
                    return 1;
                }
                long v;
                if (a.size() != 1 || !toInt(a[0], v)) return -1;
                if (d < 0) axLock_[ax][0] = axLock_[ax][1] = v != 0;
                else axLock_[ax][d] = v != 0;
                return 0;
            }
            const std::string sb = std::string("km.scale_") + axes[ax];
            if (name == sb || name == sb + "+" || name == sb + "-") {
                if (makcu || legacy) return -1;
                const int d = name == sb ? -1 : (name.back() == '+' ? 0 : 1);
                if (a.empty()) {
                    r = d < 0 ? "(" + fmt1(scale_[ax][0]) + ", " + fmt1(scale_[ax][1]) + ")" : fmt1(scale_[ax][d]);
                    return 1;
                }
                double v;
                if (a.size() != 1 || !toDouble(a[0], v) || v < 0 || v > 16) return 0;  // Ferrum: неверное значение игнорируется
                if (d < 0) scale_[ax][0] = scale_[ax][1] = v;
                else scale_[ax][d] = v;
                return 0;
            }
        }
        if (name == "km.buttons") return boolArg(buttonsCb_);
        if (name == "km.axes" || name == "km.axis") {
            if (makcu || legacy) return -1;
            return boolArg(axesCb_);
        }
        if (name == "km.catch_xy") {
            if (makcu || legacy) return -1;
            bool sw = a.size() >= 2 && (a[1] == "true" || a[1] == "True" || a[1] == "TRUE");
            int64_t x = catchPhysX_, y = catchPhysY_;
            if (sw) {
                x += outp_.injX - catchInjX_;
                y += outp_.injY - catchInjY_;
            }
            catchPhysX_ = catchPhysY_ = 0;
            catchInjX_ = outp_.injX;
            catchInjY_ = outp_.injY;
            r = "(" + std::to_string(x) + ", " + std::to_string(y) + ")";
            return 1;
        }
        if (name == "km.has_mouse" || name == "km.has_keyboard" || name == "km.has_controller") {
            if (makcu) return -1;
            r = name == "km.has_mouse" ? "1" : "0";
            return 1;
        }
        if (name == "km.screen" && makcu && a.empty()) {
            r = "km.screen(1920,1080)";
            return 1;
        }
        if (name == "km.device" && makcu && a.empty()) {
            r = "R:MK;M:8uf;K:8uf;C:0uf";
            return 1;
        }
        if (name == "ferrum.version" && !makcu && !legacy && a.empty()) {
            r = "v2.0.5";
            return 1;
        }
        if (name == "ferrum.mouse_rendering" && !makcu && !legacy) {
            bool on = rendering_ != 0;
            const int rc = boolArg(on);
            if (rc == 0) rendering_ = on ? 1 : 0;
            return rc;
        }
        return makcu ? -1 : 0;  // Ferrum: неизвестная команда - эхо и ничего (? для ferrum.* - так же)
    }

    std::mutex m_;
    Config cfg_;
    std::mt19937 rng_;
    std::string out_, line_, echoOverride_;
    bool connected_ = false, dropNow_ = false;
    int failOpen_ = 0, discard_ = 0, opens_ = 0;
    uint64_t linesSeen_ = 0;
    bool echo_ = true, echoWasOn_ = false, echoJustEnabled_ = false;
    uint8_t swBtn_ = 0, physBtn_ = 0, btnLock_ = 0;
    bool axLock_[3][2] = {};
    double scale_[3][2] = {{1, 1}, {1, 1}, {1, 1}};
    double frac_[3] = {0, 0, 0};
    bool axesCb_ = false, buttonsCb_ = false;
    int rendering_ = 1;
    int64_t catchPhysX_ = 0, catchPhysY_ = 0, catchInjX_ = 0, catchInjY_ = 0;
    Output outp_;
};

}  // namespace ferrum_ref
