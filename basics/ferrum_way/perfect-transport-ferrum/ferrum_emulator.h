#pragma once
// ferrum_emulator.h - эмулятор устройства для самопроверки транспорта без железа. Только для тестов.
//
// Поведение взято из документации Ferrum (docs.xferrum.dev, книга целиком через print.html, 2026-12-11) и из
// mak-suite/protocol/KM_API.md + наших замеров MAKCU (basics/comport_way/README.md). Это модель, а не устройство:
// задержек, темпа и очеловечивания нет. Чего документация не говорит, эмулятор делает простейшим образом (помечено "?").
//
// Ferrum: эхо включено по умолчанию и снова включается при закрытии порта; эхо = строка + \r\n, результат + \r\n,
// приглашение ">>> "; при выключенном эхе - только результат + \r\n; неверная строка молча выбрасывается; неизвестные
// km.* / device.* - эхо и ничего; несколько команд через ';' - эхо один раз, результат последней; km.echo(0) действует
// сразу - эха самой этой команды нет; km.catch_xy(ms) - сумма за последние ms (скользящее окно, чтение не обнуляет);
// ferrum.move_multiplier (0..1) умножает инжект, дробь копится.
// Ferrum Legacy (порт CP210x без приложения): эха нет вовсе ("No command echoing occurs when directly connecting with the
// Ferrum board"), km.echo в списке команд нет; мутации без ответа; запрос - результат (+ ">>> "?); km.<кнопка>() - 0..3
// (1 рука, 2 программа, 3 обе).
// Замеры на настоящем Ferrum (2026-12-27, ../README.md §5.2), уже учтены: km.<кнопка>() видит только руку; закрытие порта не
// сбрасывает кнопки и блокировки; масштаб действует на следующий же отчёт руки; km.axes видит руку под блокировкой.
// mouse_proxy (2026-12-27, книга, Mouse Proxy API): слот раз в 125 мкс, окно 3..240 слотов; fetch отдаёт слоты новее последнего
// modify, modify с другим числом кадров игнорируется, ушедшие слоты пропускаются; пока прокси работает, km.move / click,
// блокировки, масштаб и отклики km.axes / km.buttons не действуют; закрытие порта прокси не останавливает; stop и повторный
// start выбрасывают окно. Склейки слотов в отчёт по темпу мыши нет: каждый слот уходит сам.
// MAKCU: запрос - всегда эхо + результат + приглашение; мутация молчит (эхо выкл.) или эхо + приглашение; ошибка -
// эхо + ERR + приглашение при любом эхе; события кнопок - двоичные DE AD 03 00 53 01 id state.

#include "ferrum_km_transport.h"

#include <cctype>
#include <chrono>
#include <map>
#include <random>

namespace km_ref {

class EmuPort : public IPort {
public:
    enum class Kind { Ferrum, FerrumLegacy, Makcu };
    struct Config {
        Kind kind = Kind::Ferrum;
        bool echoStripped = false;  // ? эхо очищенной строки (без пробелов) вместо исходной
        size_t maxChunk = 0;        // read() отдаёт куски случайной длины 1..maxChunk (0 - всё сразу)
        unsigned seed = 1;
        uint32_t bytesPerSec = 0;   // что порт сообщает транспорту (Legacy 115200 -> 11520); сам эмулятор не тормозит
        bool hasMouse = true;       // km.has_mouse(); нет мыши - инжект выбрасывается
        bool scaleResetsCarry = false;  // ? смена масштаба обнуляет дробный остаток оси (так делает medius; у Ferrum не описано)
        double scaleLagMs = 0;          // ? масштаб начинает действовать через столько после команды (запрос отвечает сразу)
        bool oldApp = false;            // ? старое приложение: масштаба, km.axes, ferrum.output и mouse_proxy ещё нет
        bool mouseReported = true;  // мышь уже прислала отчёт; нет - инжект выбрасывается до первого physMove/physButtons
    };
    // Что видит Output PC (игровой ПК): инжект + рука после блокировок и масштаба.
    struct Output {
        int64_t injX = 0, injY = 0, injWheel = 0;
        int64_t physX = 0, physY = 0, physWheel = 0;
        uint8_t buttons = 0;  // инжект | (рука без заблокированных)
        uint64_t moveCmds = 0, clicks[5] = {0, 0, 0, 0, 0};
    };

    explicit EmuPort(Config c) : cfg_(c), rng_(c.seed) {
        if (cfg_.kind == Kind::FerrumLegacy) echo_ = false;
        mouseReported_ = cfg_.mouseReported;
    }
    uint32_t bytesPerSec() const override { return cfg_.bytesPerSec; }
    uint64_t bytesWritten() {
        std::lock_guard<std::mutex> g(m_);
        return bytesWritten_;
    }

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
        if (cfg_.kind == Kind::Ferrum) echo_ = true;  // Ferrum: закрытие порта включает эхо (Legacy эха не имеет)
        outputOn_ = false;                            // ferrum.output: "disabled when the port is closed"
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
        bytesWritten_ += n;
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
        catchLog_.push_back({nowUs(), dx, dy, false});
        mouseReported_ = true;
        if (proxyWin_) {
            proxyAdvance();
            pendX_ += dx;
            pendY_ += dy;
            pendW_ += w;
            return;
        }
        if (axesCb_ && cfg_.kind == Kind::Ferrum)
            out_ += "Axes(" + std::to_string(dx) + ", " + std::to_string(dy) + ", " + std::to_string(w) + ")\r\n>>> ";
        const int64_t x = out_phys(0, dx), y = out_phys(1, dy), s = out_phys(2, w);
        emitOutput(x, y, s);
    }
    // Рука нажала / отпустила кнопки (маска бит 0 левая ... бит 4 Side2).
    void physButtons(uint8_t mask) {
        std::lock_guard<std::mutex> g(m_);
        const uint8_t changed = static_cast<uint8_t>(mask ^ physBtn_);
        physBtn_ = mask;
        mouseReported_ = true;
        if (proxyWin_) return;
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
        for (auto& a : liveScale_) a[0] = a[1] = 1.0;
        lateScale_.clear();
        axesCb_ = buttonsCb_ = false;
        if (cfg_.kind == Kind::Ferrum) echo_ = true;
    }
    // API Tweaks (Ferrum App, хранятся): так их выставил бы пользователь в приложении.
    void setMoveMultiplier(double v) {
        std::lock_guard<std::mutex> g(m_);
        moveMul_ = v;
    }
    void setSettingsLocked(bool on) {
        std::lock_guard<std::mutex> g(m_);
        settingsLocked_ = on;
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
        proxyAdvance();
        Output o = outp_;
        o.buttons = proxyWin_ ? proxyBtn_ : static_cast<uint8_t>(swBtn_ | (physBtn_ & ~btnLock_));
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
    int proxyWindow() {  // 0 - прокси выключен
        std::lock_guard<std::mutex> g(m_);
        return proxyWin_;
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
    int64_t out_phys(int axis, int v) {
        if (!v) return 0;
        const int d = v > 0 ? 0 : 1;
        if (axLock_[axis][d]) return 0;
        for (; !lateScale_.empty() && lateScale_.front().us <= nowUs(); lateScale_.pop_front()) applyScale(lateScale_.front());
        double& acc = frac_[axis];
        acc += v * liveScale_[axis][d];
        const int64_t whole = static_cast<int64_t>(acc);  // к нулю
        acc -= static_cast<double>(whole);
        (axis == 0 ? outp_.physX : axis == 1 ? outp_.physY : outp_.physWheel) += whole;
        return whole;
    }
    // ferrum.output: кадр, который "получил игровой ПК" (одна строка на кадр, без склейки по 1 мс)
    void emitOutput(int64_t x, int64_t y, int64_t s) {
        if (!outputOn_ || cfg_.kind != Kind::Ferrum || (!x && !y && !s)) return;
        const uint8_t b = static_cast<uint8_t>(swBtn_ | (physBtn_ & ~btnLock_));
        out_ += "MouseOutput(" + std::to_string(outSeq_) + ", [(" + std::to_string(outFrame_) + ", " + std::to_string(x) + ", " +
                std::to_string(y) + ", " + std::to_string(s) + ", " + std::to_string(b) + ")])\r\n>>> ";
        outSeq_ = (outSeq_ + 1) % 256;
        outFrame_ += 8;
    }

    struct LateScale {
        int64_t us;
        int axis, dir;  // dir -1 - оба направления
        double v;
    };
    void applyScale(const LateScale& s) {
        if (cfg_.scaleResetsCarry) frac_[s.axis] = 0;
        if (s.dir != 1) liveScale_[s.axis][0] = s.v;
        if (s.dir != 0) liveScale_[s.axis][1] = s.v;
    }
    std::deque<LateScale> lateScale_;
    double liveScale_[3][2] = {{1, 1}, {1, 1}, {1, 1}};

    // ---- mouse_proxy
    struct Slot {
        uint64_t n;
        int x, y, w;
        uint8_t b;
    };
    void proxyAdvance() {  // добавить слоты до текущего момента, просроченные отдать игровому ПК
        if (!proxyWin_) return;
        const int64_t now = nowUs();
        while (slotUs_ + 125 <= now) {
            slotUs_ += 125;
            slots_.push_back({slotN_++, pendX_, pendY_, pendW_, physBtn_});
            pendX_ = pendY_ = pendW_ = 0;
            if (slots_.size() <= static_cast<size_t>(proxyWin_)) continue;
            const Slot s = slots_.front();
            slots_.pop_front();
            outp_.physX += s.x;
            outp_.physY += s.y;
            outp_.physWheel += s.w;
            proxyBtn_ = s.b;
            if (outputOn_ && (s.x || s.y || s.w)) {
                out_ += "MouseOutput(" + std::to_string(outSeq_) + ", [(" + std::to_string(outFrame_) + ", " + std::to_string(s.x) + ", " +
                        std::to_string(s.y) + ", " + std::to_string(s.w) + ", " + std::to_string(s.b) + ")])\r\n>>> ";
                outSeq_ = (outSeq_ + 1) % 256;
                outFrame_ += 8;
            }
        }
    }
    int proxyCmd(const std::string& name, const std::vector<std::string>& a, std::string& r) {
        long v = 0;
        proxyAdvance();
        if (name == "mouse_proxy.start") {
            if (a.size() != 1 || !toInt(a[0], v) || v < 3 || v > 240 || (!mouseReported_ && !noBaseline_)) return 0;
            proxyWin_ = static_cast<int>(v);
            slots_.clear();
            slotUs_ = nowUs();
            pendX_ = pendY_ = pendW_ = 0;
            proxyBtn_ = physBtn_;
            doneN_ = slotN_;
            fetchCount_ = 0;
        } else if (name == "mouse_proxy.stop") {
            proxyWin_ = 0;
            slots_.clear();
        } else if (name == "mouse_proxy.fetch") {
            r = "[ ";
            fetchCount_ = 0;
            for (const Slot& s : slots_) {
                if (s.n < doneN_) continue;
                if (!fetchCount_++) fetchFirst_ = s.n;
                r += std::string(r.size() > 2 ? ", " : "") + "(" + std::to_string(s.x) + ", " + std::to_string(s.y) + ", " + std::to_string(s.w) +
                     ", " + std::to_string(s.b) + ")";
            }
            r += " ]";
            return 1;
        } else if (name == "mouse_proxy.modify") {
            if (!proxyWin_ || !fetchCount_ || a.size() != 1) return 0;
            std::vector<long> n;
            const char* c = a[0].c_str();
            while (*c) {
                char* e = nullptr;
                if (*c == '-' || std::isdigit(static_cast<unsigned char>(*c))) {
                    n.push_back(std::strtol(c, &e, 10));
                    c = e;
                } else {
                    ++c;
                }
            }
            if (n.size() != fetchCount_ * 4) return 0;
            for (Slot& s : slots_) {
                if (s.n < fetchFirst_ || s.n >= fetchFirst_ + fetchCount_) continue;
                const size_t k = static_cast<size_t>(s.n - fetchFirst_) * 4;
                s.x = static_cast<int>(n[k]), s.y = static_cast<int>(n[k + 1]), s.w = static_cast<int>(n[k + 2]);
                s.b = static_cast<uint8_t>(n[k + 3] & 31);
            }
            doneN_ = fetchFirst_ + fetchCount_;
            fetchCount_ = 0;
        }
        return 0;
    }

    // Разбор "имя(арг1,арг2)" -> имя и аргументы; false - строка неверная.
    static bool splitCmd(const std::string& s, std::string& name, std::vector<std::string>& args) {
        const size_t lp = s.find('(');
        if (lp == std::string::npos || lp == 0 || s.back() != ')') return false;
        if (s.compare(0, lp, "mouse_proxy.modify") == 0) {  // список кадров: один аргумент как есть
            name = s.substr(0, lp);
            args.assign(1, s.substr(lp + 1, s.size() - lp - 2));
            return true;
        }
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
        // Legacy: эха нет; запрос - результат и приглашение (? приглашение у запросов документация не уточняет)
        if (cfg_.kind == Kind::FerrumLegacy) {
            if (hasResult) out_ += result + "\r\n>>> ";
            return;
        }
        // Ferrum: эхо по состоянию после выполнения - "km.echo(0) takes effect immediately, so nothing is sent back for it"
        if (echo_) {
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
        if (cfg_.oldApp && (name.rfind("mouse_proxy.", 0) == 0 || name.rfind("km.scale_", 0) == 0 || name.rfind("km.ax", 0) == 0 ||
                            name == "km.catch_xy" || name == "ferrum.output"))
            return 0;
        if (name.rfind("mouse_proxy.", 0) == 0 && !makcu && !legacy) return proxyCmd(name, a, r);
        if (name == "km.echo") {
            if (legacy) return 0;  // в Legacy команды нет: молча
            const bool was = echo_;
            const int rc = boolArg(echo_);
            if (rc == 0 && makcu && echo_ && !was) echoJustEnabled_ = true;
            return rc;
        }
        if (name == "km.move" || (name == "m" && !makcu && !legacy)) {  // m - псевдоним km.move (Aliases)
            long x, y;
            if (a.size() != 2 || !toInt(a[0], x) || !toInt(a[1], y)) return -1;
            ++outp_.moveCmds;
            // Ferrum: без мыши или до её первого отчёта инжект молча выбрасывается (эхо при этом есть)
            if (!makcu && (!cfg_.hasMouse || (!mouseReported_ && !noBaseline_))) return 0;
            if (proxyWin_) return 0;
            int64_t ix = x, iy = y;
            if (!makcu && !legacy && moveMul_ != 1.0) {  // Move Multiplier: дробь копится, (0,0) не отправляется
                mulAccX_ += x * moveMul_;
                mulAccY_ += y * moveMul_;
                ix = static_cast<int64_t>(mulAccX_);
                iy = static_cast<int64_t>(mulAccY_);
                mulAccX_ -= static_cast<double>(ix);
                mulAccY_ -= static_cast<double>(iy);
            }
            outp_.injX += ix;
            outp_.injY += iy;
            if (ix || iy) catchLog_.push_back({nowUs(), static_cast<int>(ix), static_cast<int>(iy), true});
            emitOutput(ix, iy, 0);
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
                if (legacy && a.empty()) {  // Legacy: 0 нет, 1 рука, 2 программа, 3 обе
                    r = std::to_string(((physBtn_ >> b) & 1) | (down ? 2 : 0));
                    return 1;
                }
                if (!makcu && a.empty()) {  // замер на Ferrum 2026-12-27: под нажатием программы отвечает 0
                    r = std::to_string((physBtn_ >> b) & 1);
                    return 1;
                }
                const int rc = boolArg(down);
                if (rc == 0) swBtn_ = static_cast<uint8_t>(down ? (swBtn_ | (1u << b)) : (swBtn_ & ~(1u << b)));
                return rc;
            }
        if (name == "km.click") {
            long n;
            if (makcu || a.size() != 1 || !toInt(a[0], n) || n < 0 || n > 4) return -1;
            ++outp_.clicks[n];
            swBtn_ = static_cast<uint8_t>(swBtn_ & ~(1u << n));  // клик перебивает действующее нажатие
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
                const LateScale ls{nowUs() + static_cast<int64_t>(cfg_.scaleLagMs * 1000), ax, d, v};
                if (cfg_.scaleLagMs > 0) lateScale_.push_back(ls);
                else applyScale(ls);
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
            // сумма за последние ms (до 1000, без аргумента 1000); true в любом регистре - с инжектом
            long ms = 1000;
            if (!a.empty() && !a[0].empty() && !toInt(a[0], ms)) return 0;
            ms = std::max(0L, std::min(1000L, ms));
            std::string sw = a.size() >= 2 ? a[1] : std::string();
            for (auto& ch : sw) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            const bool withSw = sw == "true";
            const int64_t from = nowUs() - ms * 1000;
            while (!catchLog_.empty() && catchLog_.front().us < nowUs() - 1000000) catchLog_.pop_front();
            int64_t x = 0, y = 0;
            for (const auto& e : catchLog_)
                if (e.us >= from && (withSw || !e.sw)) {
                    x += e.dx;
                    y += e.dy;
                }
            r = "(" + std::to_string(x) + ", " + std::to_string(y) + ")";
            return 1;
        }
        if (name == "km.has_mouse" || name == "km.has_keyboard" || name == "km.has_controller") {
            if (makcu) return -1;
            r = name == "km.has_mouse" && cfg_.hasMouse ? "1" : "0";
            return 1;
        }
        if (name == "ferrum.output" && !makcu && !legacy) return boolArg(outputOn_);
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
            if (!a.empty() && settingsLocked_) return 0;  // Lock Settings from Software: запись молча игнорируется
            const int rc = boolArg(on);
            if (rc == 0) rendering_ = on ? 1 : 0;
            return rc;
        }
        if (name == "ferrum.move_multiplier" && !makcu && !legacy) {
            if (a.empty()) {
                r = fmt1(moveMul_);
                return 1;
            }
            double v;
            if (!settingsLocked_ && a.size() == 1 && toDouble(a[0], v) && v >= 0 && v <= 1) moveMul_ = v;
            return 0;
        }
        if ((name == "ferrum.no_button_release" || name == "ferrum.no_baseline_frame") && !makcu && !legacy) {
            bool& t = name == "ferrum.no_button_release" ? noButtonRelease_ : noBaseline_;
            if (!a.empty() && settingsLocked_) return 0;
            return boolArg(t);
        }
        if (name == "ferrum.settings_locked" && !makcu && !legacy && a.empty()) {
            r = settingsLocked_ ? "1" : "0";
            return 1;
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
    bool echo_ = true, echoJustEnabled_ = false;
    uint8_t swBtn_ = 0, physBtn_ = 0, btnLock_ = 0;
    bool axLock_[3][2] = {};
    double scale_[3][2] = {{1, 1}, {1, 1}, {1, 1}};
    double frac_[3] = {0, 0, 0};
    bool axesCb_ = false, buttonsCb_ = false;
    int rendering_ = 1;
    double moveMul_ = 1.0, mulAccX_ = 0, mulAccY_ = 0;
    bool outputOn_ = false, mouseReported_ = true;
    int outSeq_ = 0;
    int64_t outFrame_ = 8000;
    uint64_t bytesWritten_ = 0;
    bool noButtonRelease_ = false, noBaseline_ = false, settingsLocked_ = false;
    int proxyWin_ = 0, pendX_ = 0, pendY_ = 0, pendW_ = 0;
    int64_t slotUs_ = 0;
    uint64_t slotN_ = 0, doneN_ = 0, fetchFirst_ = 0;
    size_t fetchCount_ = 0;
    uint8_t proxyBtn_ = 0;
    std::deque<Slot> slots_;
    struct CatchEv {
        int64_t us;
        int dx, dy;
        bool sw;
    };
    std::deque<CatchEv> catchLog_;
    static int64_t nowUs() {
        return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    Output outp_;
};

}  // namespace km_ref
