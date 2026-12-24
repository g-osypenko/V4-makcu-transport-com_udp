#pragma once
// ferrum_km_transport.h - эталон транспорта Ferrum по COM (текстовый KM API), ревизия 1.
//
// Ferrum (docs.xferrum.dev) - отдельное устройство, НЕ прошивка MAKCU. Его KM API - текстовый диалект KMBox:
// "km.move(10,10)\r\n", приглашение ">>> ". Тот же код работает с текстовым km.* платы MAKCU V4: так проверяется
// правильность транспорта (разбор, эхо, кнопки, блокировки), пока самого Ferrum нет. Что есть только у Ferrum
// (поток руки km.axes, km.catch_xy, km.click, чтение ferrum.mouse_rendering), на MAKCU возвращает false и в порт не уходит.
// Решения владельца 2026-12-11: масштаб руки (km.scale_*, частичный пропуск) не делаем - проверить можно только на самом
// Ferrum; сглаживатель (ABCurves, ferrum.mouse_rendering) не выключаем - эталон его только читает. Подробно: ../README.md.
//
// Устройство:
// - весь ввод-вывод порта - в одном рабочем потоке; порт читается без ожидания (ReadIntervalTimeout = MAXDWORD, остальные
//   тайм-ауты чтения 0) - правило проекта после синих экранов CH343 (CLAUDE.md §3 п. 8);
// - по умолчанию эхо включено: каждая команда подтверждается своим эхом, так видно потерю, ERR (MAKCU) и время ответа.
//   Команды идут конвейером, без ожидания ответа; больше Options::maxInFlight без эха - move() складывает смещения;
// - блокировки, потоки руки и монитор доставки хранятся и повторяются после переподключения порта; нажатые кнопки -
//   только на MAKCU (Ferrum порт их не сбрасывает, а пользователь мог снять нажатие сам - Options::replayButtons);
// - запись не быстрее линии (Legacy 115200 ~11.5 КБ/с): сверх предела move() складывает смещения;
// - Ferrum без эха: за запросом идёт проверочный km.version() - запрос без результата не крадёт чужой ответ;
// - close() отпускает кнопки, снимает блокировки, выключает потоки, возвращает эхо. Ferrum сам при закрытии порта сбрасывает
//   ТОЛЬКО эхо: кнопки и блокировки остались бы (docs: Serial Port / Misc).
// - Legacy API (CP210x без Ferrum App): эха нет, km.echo нет - эхо не настраивается и не отслеживается.
// Сверено с документацией через MCP ferrum-docs 2026-12-20 (README §5.1).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ferrum_ref {

enum class Button : int { Left = 0, Right = 1, Middle = 2, Side1 = 3, Side2 = 4 };  // Side1 - задняя, Side2 - передняя
enum class Axis : int { X = 0, Y = 1, Wheel = 2 };
enum class Dir : int { Both = 0, Pos = 1, Neg = 2 };  // Pos: вправо / вниз / колесо вверх
enum class Dialect : int { Unknown = 0, Ferrum, FerrumLegacy, Makcu };

inline const char* dialectName(Dialect d) {
    switch (d) {
        case Dialect::Ferrum: return "Ferrum (Software API)";
        case Dialect::FerrumLegacy: return "Ferrum (Legacy API)";
        case Dialect::Makcu: return "MAKCU (km.*)";
        default: return "unknown";
    }
}

inline int64_t qpcNow() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
inline double qpcToMs(int64_t d) {
    static const double f = [] {
        LARGE_INTEGER x;
        QueryPerformanceFrequency(&x);
        return static_cast<double>(x.QuadPart);
    }();
    return static_cast<double>(d) * 1000.0 / f;
}
inline int64_t msToQpc(double ms) {
    static const double f = [] {
        LARGE_INTEGER x;
        QueryPerformanceFrequency(&x);
        return static_cast<double>(x.QuadPart);
    }();
    return static_cast<int64_t>(ms * f / 1000.0);
}

// ---- порт: поток байтов. SerialPort - настоящий COM, в тестах - эмулятор (ferrum_emulator.h) ------------------------
class IPort {
public:
    virtual ~IPort() = default;
    virtual bool open(std::string& error) = 0;
    virtual void close() = 0;
    virtual bool write(const char* data, size_t n) = 0;  // false - ошибка порта
    virtual int read(char* data, size_t cap) = 0;        // не ждёт: 0 - данных нет, -1 - ошибка порта
    virtual std::string name() const = 0;
    virtual uint32_t bytesPerSec() const { return 0; }    // пропускная способность линии в байт/с (0 - не ограничена)
};

class SerialPort : public IPort {
public:
    SerialPort(std::string port, uint32_t baud) : port_(std::move(port)), baud_(baud) {}
    ~SerialPort() override { close(); }

    bool open(std::string& error) override {
        close();
        const std::string path = "\\\\.\\" + port_;
        h_ = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) {
            error = "CreateFile(" + port_ + ") failed, error " + std::to_string(GetLastError()) + " (порт занят или его нет)";
            return false;
        }
        SetupComm(h_, 65536, 16384);
        // ЧТЕНИЕ ТОЛЬКО БЕЗ ОЖИДАНИЯ (правило проекта, CLAUDE.md §3 п. 8): тайм-ауты чтения не ставить.
        COMMTIMEOUTS t{};
        t.ReadIntervalTimeout = MAXDWORD;
        t.ReadTotalTimeoutMultiplier = 0;
        t.ReadTotalTimeoutConstant = 0;
        t.WriteTotalTimeoutConstant = 200;
        SetCommTimeouts(h_, &t);
        DCB dcb{};
        dcb.DCBlength = sizeof(dcb);
        if (!GetCommState(h_, &dcb)) {
            error = "GetCommState failed";
            close();
            return false;
        }
        dcb.BaudRate = baud_;
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE;
        dcb.fParity = FALSE;
        dcb.fOutxCtsFlow = FALSE;
        dcb.fOutxDsrFlow = FALSE;
        dcb.fDtrControl = DTR_CONTROL_DISABLE;  // DTR/RTS не трогаем: на MAKCU они могут перезапустить чип
        dcb.fRtsControl = RTS_CONTROL_DISABLE;
        dcb.fDsrSensitivity = FALSE;
        dcb.fOutX = FALSE;
        dcb.fInX = FALSE;
        dcb.fErrorChar = FALSE;
        dcb.fNull = FALSE;
        dcb.fAbortOnError = FALSE;
        if (!SetCommState(h_, &dcb)) {
            error = "SetCommState(" + std::to_string(baud_) + ") failed";
            close();
            return false;
        }
        PurgeComm(h_, PURGE_RXCLEAR | PURGE_TXCLEAR);
        return true;
    }
    void close() override {
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
    }
    bool write(const char* data, size_t n) override {
        if (h_ == INVALID_HANDLE_VALUE) return false;
        DWORD done = 0;
        return WriteFile(h_, data, static_cast<DWORD>(n), &done, nullptr) && done == n;
    }
    int read(char* data, size_t cap) override {
        if (h_ == INVALID_HANDLE_VALUE) return -1;
        DWORD got = 0;
        if (!ReadFile(h_, data, static_cast<DWORD>(cap), &got, nullptr)) return -1;
        return static_cast<int>(got);
    }
    std::string name() const override { return port_; }
    // 8N1: 10 бит на байт. Для виртуального порта (Ferrum App, usbser MAKCU) скорость условная, но 3-4 Мбод = 300-400 КБ/с
    // и так не достигаются; ограничение нужно Legacy на 115200 (~11.5 КБ/с, ~680 km.move/с).
    uint32_t bytesPerSec() const override { return baud_ / 10; }

private:
    std::string port_;
    uint32_t baud_;
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

struct Options {
    bool echo = true;          // эхо каждой команды: подтверждение, потери, ERR, время ответа
    int maxInFlight = 48;      // команд без эха; дальше move() складывает смещения в ещё не отправленную команду
    int queryTimeoutMs = 200;  // ответ на запрос
    int lostMs = 500;          // эхо не пришло за это время - команда потеряна
    int reconnectMs = 500;     // период попыток открыть порт после обрыва
    // Повторять нажатые кнопки после переподключения: -1 авто (MAKCU - да; Ferrum - нет: закрытие порта сбрасывает у него
    // только эхо, кнопки остаются, а пользователь мог снять нажатие физической кнопкой - Hardware Override; повтор нажал бы
    // её снова). Блокировки и потоки повторяются всегда (повтор безвреден).
    int replayButtons = -1;
    // Предел записи в порт, байт/с: -1 авто (90 % от IPort::bytesPerSec()), 0 - без предела. Сверх предела move()
    // складывает смещения в ещё не отправленную команду: путь не теряется, команды укрупняются.
    int maxBytesPerSec = -1;
};

// Что реально получил игровой ПК (Ferrum ferrum.output, бета): рука + инжект после блокировок, масштаба, mouse_proxy.
struct OutputTotals {
    bool on = false;
    int64_t x = 0, y = 0, wheel = 0;
    uint8_t buttons = 0;  // кнопки последнего кадра
    uint64_t lines = 0, frames = 0, seqGaps = 0;  // seqGaps - потерянные строки (номер пропущен)
};

struct Physical {
    int64_t x = 0, y = 0, wheel = 0;  // сумма km.axes (рука ДО масштаба, без инжекта - так в документации Ferrum)
    uint64_t moveEvents = 0;
    uint8_t buttons = 0;  // бит 0 левая ... бит 4 Side2
    uint64_t buttonEvents = 0;
};

struct Stats {
    uint64_t sent = 0, echoed = 0, lost = 0, errors = 0;  // errors - ERR (MAKCU) на мутации
    uint64_t queries = 0, queryFailed = 0, queryTimeouts = 0, queryNoResult = 0;  // queryNoResult: эхо есть, результата нет
    uint64_t moves = 0, movesMerged = 0, movesDropped = 0;
    uint64_t untrackedEcho = 0, unexpected = 0, binaryFrames = 0, callbacks = 0;
    uint64_t disconnects = 0, reconnects = 0, bytesOut = 0, bytesIn = 0;
    uint64_t paced = 0;  // сколько раз запись отложена пределом байт/с
    double echoAvgMs = 0, echoP50Ms = 0, echoP99Ms = 0, echoMaxMs = 0;
    size_t inFlight = 0, outbox = 0;
    std::string lastError, lastUnexpected;
};

class Transport {
public:
    using MoveFn = std::function<void(int dx, int dy, int wheel)>;
    using ButtonsFn = std::function<void(uint8_t mask)>;
    using LineFn = std::function<void(const std::string& name, const std::string& args)>;
    using BinaryFn = std::function<void(uint8_t op, const std::string& payload)>;

    Transport() { wake_ = CreateEventA(nullptr, FALSE, FALSE, nullptr); }
    ~Transport() {
        close();
        if (wake_) CloseHandle(wake_);
    }
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    // ---- открыть / закрыть ---------------------------------------------------------------------------------------
    // Ferrum Software API - 3 000 000 бод; MAKCU V4 - 4 000 000 (наша плата, COM5).
    bool open(const std::string& port, uint32_t baud, std::string& error, const Options& o = Options()) {
        return open(std::unique_ptr<IPort>(new SerialPort(port, baud)), error, o);
    }
    bool open(std::unique_ptr<IPort> port, std::string& error, const Options& o = Options()) {
        close();
        opt_ = o;
        if (!port->open(error)) return false;
        {
            std::lock_guard<std::mutex> g(m_);
            const uint32_t line = port->bytesPerSec();
            port_ = std::move(port);
            resetStateLocked();
            connected_ = true;
            rateBps_ = opt_.maxBytesPerSec < 0 ? line * 0.9 : static_cast<double>(opt_.maxBytesPerSec);
            burstBytes_ = std::max(256.0, rateBps_ * 0.02);  // запас ~20 мс
            tokens_ = burstBytes_;
            tokensQpc_ = qpcNow();
        }
        timeBeginPeriod(1);
        stop_ = false;
        worker_ = std::thread(&Transport::loop, this);

        std::string v;
        bool got = false;
        for (int i = 0; i < 3 && !got; ++i) got = query("km.version()", v, 300);
        if (!got) {
            error = "нет ответа на km.version() (порт " + port_->name() + ", скорость?)";
            shutdown();
            return false;
        }
        Dialect d = Dialect::Unknown;
        if (v.find("Ferrum") != std::string::npos) d = Dialect::Ferrum;
        else if (v.rfind("kmbox:", 0) == 0) d = Dialect::FerrumLegacy;
        else if (v.find("MAKCU") != std::string::npos || v.find("MAKXD") != std::string::npos) d = Dialect::Makcu;
        if (d == Dialect::Unknown) {
            error = "неизвестное устройство: km.version() = '" + v + "'";
            shutdown();
            return false;
        }
        std::string e;
        if (d == Dialect::FerrumLegacy) {
            // Legacy (порт CP210x без Ferrum App): эха нет вовсе, km.echo в списке команд нет (docs.xferrum.dev, Command
            // Echoing). Мутации не подтверждаются, запросы приходят одним результатом.
            {
                std::lock_guard<std::mutex> g(m_);
                dialect_ = d;
                version_ = v;
                prevEcho_ = -1;
                echoTracked_ = false;
            }
            return true;
        }
        int prevEcho = -1;
        if (query("km.echo()", e, 300)) prevEcho = (e == "1") ? 1 : (e == "0" ? 0 : -1);
        enqueue(opt_.echo ? "km.echo(1)" : "km.echo(0)", false, nullptr, true);
        {
            std::lock_guard<std::mutex> g(m_);
            dialect_ = d;
            version_ = v;
            prevEcho_ = prevEcho;
            echoTracked_ = opt_.echo;
        }
        if (!query("km.echo()", e, 300) || e != (opt_.echo ? "1" : "0")) {
            error = "km.echo(" + std::string(opt_.echo ? "1" : "0") + ") не встал, km.echo() = '" + e + "'";
            shutdown();
            return false;
        }
        if (d == Dialect::Ferrum) {
            std::string fv;
            if (query("ferrum.version()", fv, 300)) {
                std::lock_guard<std::mutex> g(m_);
                ferrumVersion_ = fv;
            }
        }
        return true;
    }

    // Возвращает плату в исходное: кнопки, блокировки, потоки, эхо. Потом закрывает порт.
    void close() {
        if (!worker_.joinable()) return;
        bool live;
        {
            std::lock_guard<std::mutex> g(m_);
            live = connected_;
            if (live) {
                scheduled_.clear();
                for (int b = 0; b < 5; ++b)
                    if (held_ & (1u << b)) setButtonLocked(static_cast<Button>(b), false);
                unlockAllLocked();
                if (axesOn_) enqueueLocked("km.axes(0)", false, nullptr, false), axesOn_ = false;
                if (buttonsOn_) enqueueLocked("km.buttons(0)", false, nullptr, false), buttonsOn_ = false;
                if (output_.on) enqueueLocked("ferrum.output(0)", false, nullptr, false), output_.on = false;
            }
        }
        if (live) {
            std::string e;
            waitIdle(500);  // барьер: всё выше обработано
            int prev;
            {
                std::lock_guard<std::mutex> g(m_);
                prev = prevEcho_;
            }
            // MAKCU хранит эхо в настройках: вернуть как было. Ferrum сам включает эхо при закрытии порта.
            if (prev >= 0 && prev != (opt_.echo ? 1 : 0)) {
                {
                    std::lock_guard<std::mutex> g(m_);
                    echoTracked_ = false;
                }
                enqueue(prev ? "km.echo(1)" : "km.echo(0)", false, nullptr, true);
                query("km.echo()", e, 500);
            }
        }
        shutdown();
    }

    bool isOpen() const {
        std::lock_guard<std::mutex> g(m_);
        return port_ != nullptr;
    }
    bool connected() const {
        std::lock_guard<std::mutex> g(m_);
        return connected_;
    }
    Dialect dialect() const {
        std::lock_guard<std::mutex> g(m_);
        return dialect_;
    }
    std::string version() const {
        std::lock_guard<std::mutex> g(m_);
        return version_;
    }
    std::string ferrumVersion() const {
        std::lock_guard<std::mutex> g(m_);
        return ferrumVersion_;
    }

    // ---- движение --------------------------------------------------------------------------------------------------
    // km.move: относительное смещение. Ответа нет; с эхом - подтверждение приёма. Темп задаёт вызывающий (раз в 1 мс).
    bool move(int dx, int dy) {
        if (!dx && !dy) return true;
        std::lock_guard<std::mutex> g(m_);
        if (!port_) return false;
        ++stats_.moves;
        if (!connected_) {
            ++stats_.movesDropped;
            return false;
        }
        if (!outbox_.empty() && outbox_.back().kind == Out::Move) {
            outbox_.back().dx += dx;
            outbox_.back().dy += dy;
            ++stats_.movesMerged;
        } else {
            Out o;
            o.kind = Out::Move;
            o.dx = dx;
            o.dy = dy;
            outbox_.push_back(o);
        }
        SetEvent(wake_);
        return true;
    }
    // Колесо: Ferrum режет до -128..127 и советует только ±1; большие значения делятся на команды по 127.
    bool wheel(int n) {
        std::lock_guard<std::mutex> g(m_);
        if (!connected_) return false;
        while (n) {
            int s = std::max(-127, std::min(127, n));
            enqueueLocked("km.wheel(" + std::to_string(s) + ")", false, nullptr, false);
            n -= s;
        }
        return true;
    }

    // ---- кнопки ------------------------------------------------------------------------------------------------------
    // Ferrum: отпускание держится 40-75 мс (случайно), потом кнопка возвращается к физическому состоянию. MAKCU - сразу.
    bool setButton(Button b, bool down) {
        std::lock_guard<std::mutex> g(m_);
        setButtonLocked(b, down);
        return connected_;
    }
    bool press(Button b) { return setButton(b, true); }
    bool release(Button b) { return setButton(b, false); }
    void releaseAllButtons() {
        std::lock_guard<std::mutex> g(m_);
        for (int b = 0; b < 5; ++b)
            if (held_ & (1u << b)) setButtonLocked(static_cast<Button>(b), false);
    }
    uint8_t heldButtons() const {
        std::lock_guard<std::mutex> g(m_);
        return held_;
    }
    // Нажать и отпустить через holdMs (отпускание - в рабочем потоке, вызов не ждёт).
    bool tap(Button b, int holdMs) {
        std::lock_guard<std::mutex> g(m_);
        if (!connected_) return false;
        setButtonLocked(b, true);
        scheduled_.push_back({qpcNow() + msToQpc(std::max(1, holdMs)), b});
        return true;
    }
    // Ferrum: km.click(n) - нажатие 75-125 мс (случайно, решает устройство). MAKCU: tap(b, 100).
    bool click(Button b) {
        Dialect d = dialect();
        if (d == Dialect::Makcu) return tap(b, 100);
        std::lock_guard<std::mutex> g(m_);
        if (!connected_) return false;
        // "The click command will override any presses or releases in place": после клика кнопка вернётся к руке, наше
        // нажатие (и отложенное отпускание tap) больше не действует - забыть его, чтобы не нажать снова при переподключении.
        const uint8_t bit = static_cast<uint8_t>(1u << static_cast<int>(b));
        held_ = static_cast<uint8_t>(held_ & ~bit);
        scheduled_.erase(std::remove_if(scheduled_.begin(), scheduled_.end(), [&](const Sched& s) { return s.b == b; }),
                         scheduled_.end());
        enqueueLocked("km.click(" + std::to_string(static_cast<int>(b)) + ")", false, nullptr, false);
        return true;
    }

    // ---- блокировки физического ввода (инжект проходит) -----------------------------------------------------------------
    bool setButtonLock(Button b, bool locked) {
        std::lock_guard<std::mutex> g(m_);
        const uint8_t bit = static_cast<uint8_t>(1u << static_cast<int>(b));
        buttonLocks_ = locked ? (buttonLocks_ | bit) : (buttonLocks_ & ~bit);
        enqueueLocked(std::string("km.lock_") + kLockBtn[static_cast<int>(b)] + (locked ? "(1)" : "(0)"), false, nullptr, false);
        return connected_;
    }
    // Ось и направление. Ferrum Legacy умеет только X / Y целиком.
    bool setLock(Axis a, Dir d, bool locked) {
        std::lock_guard<std::mutex> g(m_);
        if (dialect_ == Dialect::FerrumLegacy && (a == Axis::Wheel || d != Dir::Both)) return false;
        const int ai = static_cast<int>(a);
        if (d == Dir::Both || d == Dir::Pos) axisLock_[ai][0] = locked;
        if (d == Dir::Both || d == Dir::Neg) axisLock_[ai][1] = locked;
        enqueueLocked(std::string("km.lock_") + kAxis[ai] + kDirSuffix[static_cast<int>(d)] + (locked ? "(1)" : "(0)"), false,
                      nullptr, false);
        return connected_;
    }
    // Масштаба руки (km.scale_*) в эталоне нет - решение владельца 2026-12-11 (проверить можно только на самом Ferrum).
    // Снять все блокировки (кнопки и оси).
    bool unlockAll() {
        std::lock_guard<std::mutex> g(m_);
        unlockAllLocked();
        return connected_;
    }

    // ---- рука ----------------------------------------------------------------------------------------------------------
    // Ferrum: km.axes(1) - строка "Axes(x, y, wheel)" на каждый отчёт руки (до масштаба, без инжекта), km.buttons(1) -
    // "km.<байт>" при смене кнопок. MAKCU: движения руки нет (false), кнопки - двоичным событием 0x53 после km.buttons(1).
    bool startPhysical(MoveFn onMove = nullptr, ButtonsFn onButtons = nullptr) {
        std::lock_guard<std::mutex> g(m_);
        if (!connected_) return false;
        onMove_ = std::move(onMove);
        onButtons_ = std::move(onButtons);
        buttonsOn_ = true;
        enqueueLocked("km.buttons(1)", false, nullptr, false);
        if (dialect_ == Dialect::Makcu || dialect_ == Dialect::FerrumLegacy) return false;
        axesOn_ = true;
        enqueueLocked("km.axes(1)", false, nullptr, false);
        return true;
    }
    void stopPhysical() {
        std::lock_guard<std::mutex> g(m_);
        if (axesOn_) enqueueLocked("km.axes(0)", false, nullptr, false);
        if (buttonsOn_) enqueueLocked("km.buttons(0)", false, nullptr, false);
        axesOn_ = buttonsOn_ = false;
        onMove_ = nullptr;
        onButtons_ = nullptr;
    }
    Physical physical() const {
        std::lock_guard<std::mutex> g(m_);
        return phys_;
    }
    void resetPhysical() {
        std::lock_guard<std::mutex> g(m_);
        const uint8_t b = phys_.buttons;
        phys_ = Physical();
        phys_.buttons = b;
    }
    // Ferrum: сколько рука (и, если includeSoftware, инжект) сдвинула мышь за ПОСЛЕДНИЕ ms (до 1000) - окно назад от
    // момента запроса, устройство отвечает сразу; чтение ничего не обнуляет (два вызова подряд перекрываются).
    bool catchXY(int ms, bool includeSoftware, int& x, int& y) {
        if (dialect() != Dialect::Ferrum) return false;
        ms = std::max(1, std::min(1000, ms));
        std::string r;
        if (!query("km.catch_xy(" + std::to_string(ms) + (includeSoftware ? ",true)" : ")"), r)) return false;
        return parsePair(r, x, y);
    }
    bool hasMouse(bool& yes) {
        std::string r;
        if (dialect() == Dialect::Makcu) {
            if (!query("km.device()", r)) return false;  // "R:MK;M:8uf;..."
            const size_t semi = r.find(';');
            yes = r.rfind("R:", 0) == 0 && r.substr(0, semi).find('M') != std::string::npos;
            return true;
        }
        if (!query("km.has_mouse()", r)) return false;
        yes = r == "1";
        return true;
    }

    // ---- настройки Ferrum ----------------------------------------------------------------------------------------------
    // Очеловечивание ABCurves (сглаживатель движения, по умолчанию включено, +5-10 мс задержки). Только чтение: выключать
    // его эталон не будет (решение владельца 2026-12-11).
    bool rendering(bool& on) {
        if (dialect() != Dialect::Ferrum) return false;
        std::string r;
        if (!query("ferrum.mouse_rendering()", r) || (r != "0" && r != "1")) return false;
        on = r == "1";
        return true;
    }
    // API Tweaks пользователя (вкладка Ferrum App, хранятся в ней). Только чтение, эталон их не меняет.
    // Move Multiplier 0..1: КАЖДЫЙ km.move умножается на него (дробь копится, (0,0) не уходит). При значении != 1 путь
    // на Output PC не равен отправленному - вызывающему надо знать.
    bool moveMultiplier(double& v) {
        if (dialect() != Dialect::Ferrum) return false;
        std::string r;
        if (!query("ferrum.move_multiplier()", r)) return false;
        char* end = nullptr;
        v = std::strtod(r.c_str(), &end);
        return end && end != r.c_str() && *end == 0;
    }
    // No Button Release: km.<кнопка>(0) сразу возвращает кнопку к физической, а не держит отпущенной 40-75 мс.
    bool noButtonRelease(bool& on) { return readFlag("ferrum.no_button_release()", on); }
    // Allow Input Before First Device Report: выкл (по умолчанию) - инжект молча выбрасывается, пока мышь после
    // подключения не прислала ни одного отчёта (её не двигали).
    bool noBaselineFrame(bool& on) { return readFlag("ferrum.no_baseline_frame()", on); }
    // Lock Settings from Software: пользователь запретил программам менять настройки (запись молча игнорируется).
    bool settingsLocked(bool& on) { return readFlag("ferrum.settings_locked()", on); }

    // ---- доставка ------------------------------------------------------------------------------------------------------
    // Эхо Ferrum значит «строка разобрана», а не «выполнена»: инжект молча выбрасывается без мыши (has_mouse 0), до первого
    // отчёта мыши (no_baseline_frame 0), под чужим mouse_proxy; Move Multiplier его уменьшает. Здесь - что видно заранее.
    // Пусто - препятствий не видно. Только Ferrum (на MAKCU - пустой список: там мутации без мыши дают ERR, это видно в stats).
    std::vector<std::string> readinessWarnings() {
        std::vector<std::string> w;
        if (dialect() != Dialect::Ferrum) return w;
        bool b = false;
        if (hasMouse(b) && !b) w.push_back("km.has_mouse() = 0: устройства-мыши нет, km.move и кнопки выбрасываются");
        double mul = 1;
        if (moveMultiplier(mul) && mul != 1.0) w.push_back("Move Multiplier = " + std::to_string(mul) + ": каждый km.move умножается");
        if (noBaselineFrame(b) && !b)
            w.push_back("no_baseline_frame = 0: пока мышь после подключения не двигали, инжект выбрасывается (проверка - монитор доставки)");
        if (rendering(b) && b) w.push_back("mouse_rendering = 1: ABCurves, движение растягивается на 5-10 мс (не ошибка)");
        return w;
    }
    // Монитор доставки (Ferrum, ferrum.output - бета, «только для отладки»): строки MouseOutput с кадрами, которые игровой ПК
    // реально получил (рука + инжект после блокировок, масштаба и mouse_proxy). Закрытие порта выключает вывод - после
    // переподключения эталон включает снова. Сверка: x/y монитора против суммы своих move() плюс руки (km.axes).
    bool startOutputMonitor() {
        std::lock_guard<std::mutex> g(m_);
        if (!connected_ || dialect_ != Dialect::Ferrum) return false;
        output_ = OutputTotals();
        output_.on = true;
        outputSeq_ = -1;
        enqueueLocked("ferrum.output(1)", false, nullptr, false);
        return true;
    }
    void stopOutputMonitor() {
        std::lock_guard<std::mutex> g(m_);
        if (output_.on && connected_) enqueueLocked("ferrum.output(0)", false, nullptr, false);
        output_.on = false;
    }
    OutputTotals outputTotals() const {
        std::lock_guard<std::mutex> g(m_);
        return output_;
    }
    void resetOutputTotals() {
        std::lock_guard<std::mutex> g(m_);
        const bool on = output_.on;
        const uint8_t b = output_.buttons;
        output_ = OutputTotals();
        output_.on = on;
        output_.buttons = b;
    }

    // ---- общее ----------------------------------------------------------------------------------------------------------
    // Запрос: ждёт строку результата (без эха и приглашения). false - тайм-аут, ERR или обрыв (см. stats().lastError).
    bool query(const std::string& cmd, std::string& result, int timeoutMs = -1) {
        if (timeoutMs < 0) timeoutMs = opt_.queryTimeoutMs;
        auto q = std::make_shared<Query>();
        {
            std::lock_guard<std::mutex> g(m_);
            if (!connected_) return false;
            ++stats_.queries;
            enqueueLocked(cmd, true, q, false, timeoutMs);
            // Ferrum без эха: запрос без результата (команда не поддерживается) не даёт ни байта - конца ответа не видно.
            // Следом проверочный km.version() ("kmbox: Ferrum"): пришёл он первым - у запроса результата нет.
            if (dialect_ == Dialect::Ferrum && !echoTracked_ && normalize(cmd) != "km.version()") {
                enqueueLocked("km.version()", true, nullptr, false, timeoutMs);
                outbox_.back().sentinel = true;
            }
        }
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return q->done; });
        if (!q->done) {
            q->done = true;
            q->ok = false;
            ++stats_.queryTimeouts;
            stats_.lastError = "тайм-аут: " + cmd;
        }
        if (!q->ok) {
            ++stats_.queryFailed;
            if (!q->error.empty()) stats_.lastError = q->error + ": " + cmd;
            return false;
        }
        result = q->result;
        return true;
    }
    // Мутация как есть (своя команда). Ответ не ждёт.
    bool send(const std::string& cmd) {
        std::lock_guard<std::mutex> g(m_);
        if (!connected_) return false;
        enqueueLocked(cmd, false, nullptr, false);
        return true;
    }
    // Барьер: true, когда устройство обработало всё отправленное раньше. Legacy: km.echo нет - запрос блокировки X.
    bool waitIdle(int timeoutMs = 500) {
        std::string e;
        return query(dialect() == Dialect::FerrumLegacy ? "km.lock_mx()" : "km.echo()", e, timeoutMs);
    }
    // Прочие строки устройства: Keys(...), ControllerAxes(...), ControllerButtons(...), MouseOutput(...).
    void onLine(LineFn f) {
        std::lock_guard<std::mutex> g(m_);
        onLine_ = std::move(f);
    }
    // Двоичные кадры DE AD (MAKCU), кроме событий кнопок мыши.
    void onBinary(BinaryFn f) {
        std::lock_guard<std::mutex> g(m_);
        onBinary_ = std::move(f);
    }
    Stats stats() const {
        std::lock_guard<std::mutex> g(m_);
        Stats s = stats_;
        s.inFlight = pending_.size();
        s.outbox = outbox_.size();
        uint64_t n = 0;
        for (uint64_t c : hist_) n += c;
        n += histOver_;
        if (n) {
            s.echoAvgMs = echoSumMs_ / static_cast<double>(n);
            s.echoP50Ms = percentileLocked(n, 0.50);
            s.echoP99Ms = percentileLocked(n, 0.99);
        }
        return s;
    }

private:
    static constexpr const char* kBtn[5] = {"left", "right", "middle", "side1", "side2"};
    static constexpr const char* kLockBtn[5] = {"ml", "mr", "mm", "ms1", "ms2"};
    static constexpr const char* kAxis[3] = {"mx", "my", "mw"};
    static constexpr const char* kDirSuffix[3] = {"", "+", "-"};
    static constexpr int kHistBins = 2000;  // по 0.05 мс, до 100 мс

    struct Query {
        bool done = false, ok = false;
        std::string result, error;
    };
    struct Out {
        enum Kind { Text, Move } kind = Text;
        std::string text;
        int dx = 0, dy = 0;
        bool isQuery = false, untracked = false, sentinel = false;
        int waitMs = 0;  // запрос: сколько вызывающий ждёт ответа
        std::shared_ptr<Query> q;
    };
    struct Pend {
        std::string norm;  // команда без пробелов: так сравнивается эхо
        bool isQuery = false, echoed = false;
        bool sentinel = false;  // проверочный km.version() после запроса Ferrum без эха
        std::shared_ptr<Query> q;
        int64_t sentQpc = 0, deadlineQpc = 0;
    };
    struct Sched {
        int64_t due;
        Button b;
    };

    static std::string normalize(const std::string& s) {
        std::string r;
        r.reserve(s.size());
        for (char c : s)
            if (c != ' ' && c != '\t' && c != '\'' && c != '"') r += c;
        return r;
    }
    bool readFlag(const char* cmd, bool& on) {
        if (dialect() != Dialect::Ferrum) return false;
        std::string r;
        if (!query(cmd, r) || (r != "0" && r != "1")) return false;
        on = r == "1";
        return true;
    }
    static bool parsePair(const std::string& r, int& x, int& y) {
        return std::sscanf(r.c_str(), " (%d , %d )", &x, &y) == 2;
    }
    static bool looksLikeCommand(const std::string& line) {
        static const char* prefixes[] = {"km.", "ferrum.", "device.", "mouse_proxy."};
        for (const char* p : prefixes)
            if (line.rfind(p, 0) == 0 && line.find('(') != std::string::npos) return true;
        return false;
    }

    void resetStateLocked() {
        outbox_.clear();
        pending_.clear();
        scheduled_.clear();
        rx_.clear();
        swallowSpace_ = false;
        stats_ = Stats();
        hist_.assign(kHistBins, 0);
        histOver_ = 0;
        echoSumMs_ = 0;
        dialect_ = Dialect::Unknown;
        version_.clear();
        ferrumVersion_.clear();
        echoTracked_ = false;
        prevEcho_ = -1;
        held_ = 0;
        buttonLocks_ = 0;
        for (auto& a : axisLock_) a[0] = a[1] = false;
        axesOn_ = buttonsOn_ = false;
        phys_ = Physical();
        output_ = OutputTotals();
        outputSeq_ = -1;
        lastEchoKind_ = LastNone;
        lastEchoText_.clear();
        lastEchoQuery_.reset();
    }

    void enqueue(const std::string& text, bool isQuery, std::shared_ptr<Query> q, bool untracked) {
        std::lock_guard<std::mutex> g(m_);
        enqueueLocked(text, isQuery, std::move(q), untracked);
    }
    void enqueueLocked(const std::string& text, bool isQuery, std::shared_ptr<Query> q, bool untracked, int waitMs = 0) {
        if (!port_) return;
        Out o;
        o.text = text;
        o.waitMs = waitMs;
        o.isQuery = isQuery;
        o.q = std::move(q);
        o.untracked = untracked;
        outbox_.push_back(std::move(o));
        SetEvent(wake_);
    }
    void setButtonLocked(Button b, bool down) {
        const uint8_t bit = static_cast<uint8_t>(1u << static_cast<int>(b));
        held_ = down ? (held_ | bit) : (held_ & ~bit);
        if (!down)
            scheduled_.erase(std::remove_if(scheduled_.begin(), scheduled_.end(), [&](const Sched& s) { return s.b == b; }),
                             scheduled_.end());
        if (connected_) enqueueLocked(std::string("km.") + kBtn[static_cast<int>(b)] + (down ? "(1)" : "(0)"), false, nullptr, false);
    }
    void unlockAllLocked() {
        for (int b = 0; b < 5; ++b)
            if (buttonLocks_ & (1u << b)) enqueueLocked(std::string("km.lock_") + kLockBtn[b] + "(0)", false, nullptr, false);
        buttonLocks_ = 0;
        for (int a = 0; a < 3; ++a) {
            if (axisLock_[a][0] || axisLock_[a][1]) enqueueLocked(std::string("km.lock_") + kAxis[a] + "(0)", false, nullptr, false);
            axisLock_[a][0] = axisLock_[a][1] = false;
        }
    }
    // Состояние, которое устройство теряет вместе с портом (или могло потерять): повторить после переподключения.
    void replayStateLocked() {
        if (dialect_ != Dialect::FerrumLegacy) enqueueLocked(opt_.echo ? "km.echo(1)" : "km.echo(0)", false, nullptr, true);
        const bool replayButtons = opt_.replayButtons < 0 ? dialect_ == Dialect::Makcu : opt_.replayButtons != 0;
        for (int b = 0; b < 5 && replayButtons; ++b)
            if (held_ & (1u << b)) enqueueLocked(std::string("km.") + kBtn[b] + "(1)", false, nullptr, false);
        for (int b = 0; b < 5; ++b)
            if (buttonLocks_ & (1u << b)) enqueueLocked(std::string("km.lock_") + kLockBtn[b] + "(1)", false, nullptr, false);
        for (int a = 0; a < 3; ++a) {
            if (axisLock_[a][0] && axisLock_[a][1]) enqueueLocked(std::string("km.lock_") + kAxis[a] + "(1)", false, nullptr, false);
            else if (axisLock_[a][0]) enqueueLocked(std::string("km.lock_") + kAxis[a] + "+(1)", false, nullptr, false);
            else if (axisLock_[a][1]) enqueueLocked(std::string("km.lock_") + kAxis[a] + "-(1)", false, nullptr, false);
        }
        if (buttonsOn_) enqueueLocked("km.buttons(1)", false, nullptr, false);
        if (axesOn_) enqueueLocked("km.axes(1)", false, nullptr, false);
        if (output_.on) {  // "The serial port's output is disabled when the port is closed"
            outputSeq_ = -1;
            enqueueLocked("ferrum.output(1)", false, nullptr, false);
        }
    }

    void failQueryLocked(const std::shared_ptr<Query>& q, const char* why) {
        if (!q || q->done) return;
        q->done = true;
        q->ok = false;
        q->error = why;
        cv_.notify_all();
    }
    void resolveQueryLocked(const std::shared_ptr<Query>& q, const std::string& r) {
        if (!q || q->done) return;
        q->done = true;
        if (r == "ERR") {
            q->ok = false;
            q->error = "ERR";
        } else {
            q->ok = true;
            q->result = r;
        }
        cv_.notify_all();
    }
    void addLatencyLocked(double ms) {
        echoSumMs_ += ms;
        stats_.echoMaxMs = std::max(stats_.echoMaxMs, ms);
        const int bin = static_cast<int>(ms / 0.05);
        if (bin >= 0 && bin < kHistBins) ++hist_[bin];
        else ++histOver_;
    }
    double percentileLocked(uint64_t n, double p) const {
        const uint64_t want = static_cast<uint64_t>(std::ceil(p * static_cast<double>(n)));
        uint64_t acc = 0;
        for (int i = 0; i < kHistBins; ++i) {
            acc += hist_[i];
            if (acc >= want) return (i + 1) * 0.05;
        }
        return stats_.echoMaxMs;
    }

    // ---- рабочий поток ---------------------------------------------------------------------------------------------------
    void loop() {
        std::vector<std::function<void()>> calls;
        char buf[8192];
        int64_t nextReconnect = 0;
        while (!stop_) {
            WaitForSingleObject(wake_, 1);
            calls.clear();
            std::string batch;
            {
                std::unique_lock<std::mutex> lk(m_);
                if (!connected_) {
                    const int64_t now = qpcNow();
                    if (now < nextReconnect) continue;
                    nextReconnect = now + msToQpc(opt_.reconnectMs);
                    std::string err;
                    lk.unlock();
                    port_->close();
                    const bool ok = port_->open(err);
                    lk.lock();
                    if (!ok) continue;
                    connected_ = true;
                    rx_.clear();
                    swallowSpace_ = false;
                    ++stats_.reconnects;
                    replayStateLocked();
                }
                lk.unlock();
                // чтение (без ожидания)
                bool ioError = false;
                std::string in;
                // до пустого ответа: порт может отдавать готовое кусками меньше буфера (ограничение - чтобы не застрять)
                for (int i = 0; i < 256; ++i) {
                    const int n = port_->read(buf, sizeof buf);
                    if (n < 0) {
                        ioError = true;
                        break;
                    }
                    if (n == 0) break;
                    in.append(buf, static_cast<size_t>(n));
                }
                lk.lock();
                if (!in.empty()) {
                    stats_.bytesIn += in.size();
                    rx_ += in;
                    parseLocked(calls);
                }
                if (ioError) {
                    disconnectLocked("ошибка чтения порта");
                    lk.unlock();
                    for (auto& c : calls) c();
                    continue;
                }
                const int64_t now = qpcNow();
                // отложенные отпускания (tap)
                for (size_t i = 0; i < scheduled_.size();) {
                    if (scheduled_[i].due <= now) {
                        const Button b = scheduled_[i].b;
                        scheduled_.erase(scheduled_.begin() + static_cast<long>(i));
                        setButtonLocked(b, false);
                    } else {
                        ++i;
                    }
                }
                // потерянные (эха нет дольше срока)
                while (!pending_.empty() && pending_.front().deadlineQpc <= now) {
                    Pend& p = pending_.front();
                    if (!p.echoed || p.isQuery) {
                        ++stats_.lost;
                        failQueryLocked(p.q, "нет ответа");
                    }
                    pending_.pop_front();
                }
                // отправка (не быстрее линии: сверх предела move() копит смещения в неотправленной команде)
                if (rateBps_ > 0) {
                    tokens_ = std::min(burstBytes_, tokens_ + rateBps_ * qpcToMs(now - tokensQpc_) / 1000.0);
                    tokensQpc_ = now;
                }
                while (!outbox_.empty()) {
                    Out& o = outbox_.front();
                    const bool tracked = o.isQuery || (echoTracked_ && !o.untracked);
                    if (tracked && static_cast<int>(pending_.size()) >= opt_.maxInFlight) break;
                    std::string text = o.kind == Out::Move ? "km.move(" + std::to_string(o.dx) + "," + std::to_string(o.dy) + ")" : o.text;
                    if (rateBps_ > 0) {
                        const double need = static_cast<double>(text.size() + 2);
                        if (tokens_ < std::min(need, burstBytes_)) {  // длиннее запаса - уходит, долг отрабатывается паузой
                            ++stats_.paced;
                            break;
                        }
                        tokens_ -= need;
                    }
                    if (tracked) {
                        Pend p;
                        p.norm = normalize(text);
                        p.isQuery = o.isQuery;
                        p.sentinel = o.sentinel;
                        p.q = o.q;
                        p.sentQpc = now;
                        p.deadlineQpc = now + msToQpc(o.isQuery ? std::max(opt_.lostMs, o.waitMs + 200) : opt_.lostMs);
                        pending_.push_back(std::move(p));
                    } else {
                        // эхо неотслеживаемой команды не путать с результатом запроса того же имени (km.echo(0) / km.echo())
                        recentUntracked_.push_back(normalize(text));
                        if (recentUntracked_.size() > 64) recentUntracked_.pop_front();
                    }
                    batch += text;
                    batch += "\r\n";
                    ++stats_.sent;
                    outbox_.pop_front();
                }
            }
            if (!batch.empty()) {
                const bool ok = port_->write(batch.data(), batch.size());
                std::lock_guard<std::mutex> g(m_);
                if (ok) stats_.bytesOut += batch.size();
                else disconnectLocked("ошибка записи в порт");
            }
            for (auto& c : calls) c();
        }
    }

    void disconnectLocked(const char* why) {
        if (!connected_) return;
        connected_ = false;
        ++stats_.disconnects;
        stats_.lastError = why;
        for (auto& p : pending_) failQueryLocked(p.q, "обрыв порта");
        pending_.clear();
        for (auto& o : outbox_) {
            if (o.kind == Out::Move) stats_.movesDropped += 1;
            failQueryLocked(o.q, "обрыв порта");
        }
        outbox_.clear();
        lastEchoKind_ = LastNone;
    }

    // Разбор входящего потока. Формы:
    //   ">>> "                    приглашение (без перевода строки) - пропускается
    //   "km.<байт < 0x20>\r\n"   Ferrum: кнопки руки (бит 0 левая ... бит 4 Side2); байт может быть \0, \n, \r
    //   DE AD len:u16 op ...      MAKCU: двоичный кадр (события кнопок 0x53)
    //   строка "...\r\n"          эхо, результат, ERR, Axes(...) и прочие отклики
    void parseLocked(std::vector<std::function<void()>>& calls) {
        size_t pos = 0;
        const size_t n = rx_.size();
        while (pos < n) {
            const unsigned char c0 = static_cast<unsigned char>(rx_[pos]);
            if (swallowSpace_) {
                swallowSpace_ = false;
                if (c0 == ' ') {
                    ++pos;
                    continue;
                }
            }
            if (c0 == '>') {
                if (n - pos < 3) break;
                if (rx_.compare(pos, 3, ">>>") == 0) {
                    pos += 3;
                    swallowSpace_ = true;
                    continue;
                }
            }
            if (c0 == 0xDE) {
                if (n - pos < 2) break;
                if (static_cast<unsigned char>(rx_[pos + 1]) == 0xAD) {
                    if (n - pos < 5) break;
                    const size_t len = static_cast<unsigned char>(rx_[pos + 2]) | (static_cast<size_t>(static_cast<unsigned char>(rx_[pos + 3])) << 8);
                    if (n - pos < 5 + len) break;
                    handleBinaryLocked(static_cast<uint8_t>(rx_[pos + 4]), rx_.substr(pos + 5, len), calls);
                    pos += 5 + len;
                    continue;
                }
            }
            if (c0 == 'k') {
                if (n - pos < 4) {
                    if (std::string("km.").compare(0, n - pos, rx_, pos, n - pos) == 0) break;
                } else if (rx_.compare(pos, 3, "km.") == 0 && static_cast<unsigned char>(rx_[pos + 3]) < 0x20) {
                    if (n - pos < 6) break;
                    if (rx_[pos + 4] == '\r' && rx_[pos + 5] == '\n') {
                        handleButtonsLocked(static_cast<uint8_t>(rx_[pos + 3]), calls);
                        pos += 6;
                        continue;
                    }
                }
            }
            const size_t nl = rx_.find('\n', pos);
            if (nl == std::string::npos) {
                if (n - pos > 4096) pos = n;  // мусор без конца строки
                break;
            }
            std::string line = rx_.substr(pos, nl - pos);
            pos = nl + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            size_t lead = 0;
            while (lead < line.size() && line[lead] == '\r') ++lead;
            if (lead) line.erase(0, lead);
            if (!line.empty()) handleLineLocked(line, calls);
        }
        rx_.erase(0, pos);
    }

    void handleButtonsLocked(uint8_t mask, std::vector<std::function<void()>>& calls) {
        ++stats_.callbacks;
        phys_.buttons = mask & 0x1F;
        ++phys_.buttonEvents;
        if (onButtons_) {
            auto f = onButtons_;
            calls.push_back([f, mask] { f(static_cast<uint8_t>(mask & 0x1F)); });
        }
    }

    void handleBinaryLocked(uint8_t op, const std::string& pl, std::vector<std::function<void()>>& calls) {
        ++stats_.binaryFrames;
        // MAKCU: DE AD 03 00 53 kind id state; kind 1 - мышь, id - номер кнопки; FF FF - переполнение (поток выключен)
        if (op == 0x53 && pl.size() == 3 && static_cast<uint8_t>(pl[0]) == 1) {
            const uint8_t id = static_cast<uint8_t>(pl[1]), st = static_cast<uint8_t>(pl[2]);
            if (id == 0xFF && st == 0xFF) {
                stats_.lastError = "MAKCU: переполнение потока кнопок (0x53 FF FF)";
                return;
            }
            if (id < 5) {
                const uint8_t bit = static_cast<uint8_t>(1u << id);
                handleButtonsLocked(st ? (phys_.buttons | bit) : (phys_.buttons & ~bit), calls);
            }
            return;
        }
        if (onBinary_) {
            auto f = onBinary_;
            calls.push_back([f, op, pl] { f(op, pl); });
        }
    }

    void handleLineLocked(const std::string& line, std::vector<std::function<void()>>& calls) {
        // 1. отклики устройства "Имя(аргументы)"
        const size_t lp = line.find('(');
        if (lp != std::string::npos && lp > 0 && line.back() == ')') {
            const std::string name = line.substr(0, lp);
            if (name == "Axes" || name == "Keys" || name == "ControllerAxes" || name == "ControllerButtons" || name == "MouseOutput") {
                ++stats_.callbacks;
                const std::string args = line.substr(lp + 1, line.size() - lp - 2);
                if (name == "Axes") {
                    int x = 0, y = 0, w = 0;
                    if (std::sscanf(args.c_str(), " %d , %d , %d", &x, &y, &w) == 3) {
                        phys_.x += x;
                        phys_.y += y;
                        phys_.wheel += w;
                        ++phys_.moveEvents;
                        if (onMove_) {
                            auto f = onMove_;
                            calls.push_back([f, x, y, w] { f(x, y, w); });
                        }
                    }
                    return;
                }
                if (name == "MouseOutput") parseOutputLocked(args);
                if (onLine_) {
                    auto f = onLine_;
                    calls.push_back([f, name, args] { f(name, args); });
                }
                return;
            }
        }
        const std::string norm = normalize(line);
        // 2. эхо отправленной команды (ищем среди первых неподтверждённых)
        int seen = 0;
        for (size_t i = 0; i < pending_.size() && seen < 16; ++i) {
            Pend& p = pending_[i];
            if (p.echoed) continue;
            ++seen;
            if (p.norm != norm) continue;
            // всё неподтверждённое до неё потеряно (устройство молча выбросило строку); запрос до неё с эхом, но без
            // результата - команда, которую устройство не знает (Ferrum: "accepted and ignored. It is echoed back"):
            // ответы идут по порядку, раз пришло эхо следующей, результата у него уже не будет
            for (size_t j = 0; j < i;) {
                if (!pending_[j].echoed) {
                    ++stats_.lost;
                    failQueryLocked(pending_[j].q, "эхо потеряно");
                    pending_.erase(pending_.begin() + static_cast<long>(j));
                    --i;
                } else if (pending_[j].isQuery) {
                    ++stats_.queryNoResult;
                    failQueryLocked(pending_[j].q, "нет результата (команда не поддерживается?)");
                    pending_.erase(pending_.begin() + static_cast<long>(j));
                    --i;
                } else {
                    ++j;
                }
            }
            Pend& m = pending_[i];
            ++stats_.echoed;
            addLatencyLocked(qpcToMs(qpcNow() - m.sentQpc));
            if (m.isQuery) {
                m.echoed = true;
                lastEchoKind_ = LastQuery;
                lastEchoQuery_ = m.q;
            } else {
                lastEchoKind_ = LastMutation;
                lastEchoText_ = line;
                pending_.erase(pending_.begin() + static_cast<long>(i));
            }
            return;
        }
        // 3. ERR (MAKCU): относится к последнему эху
        if (line == "ERR") {
            if (lastEchoKind_ == LastQuery && lastEchoQuery_ && !lastEchoQuery_->done) {
                eraseQueryLocked(lastEchoQuery_);
                failQueryLocked(lastEchoQuery_, "ERR");
            } else {
                ++stats_.errors;
                stats_.lastError = "ERR: " + (lastEchoKind_ == LastMutation ? lastEchoText_ : std::string("?"));
            }
            lastEchoKind_ = LastNone;
            return;
        }
        // 4. результат запроса: первый запрос с эхом, а без отслеживания эха - первый запрос. При выключенном эхе запрос
        //    приходит без эха и у Ferrum (документация), и у MAKCU 4165 (замер 2026-12-11, вопреки KM_API.md). Ответ вида
        //    "km.screen(1920,1080)" похож на команду: он - результат, если начинается с имени ожидаемого запроса.
        for (size_t i = 0; i < pending_.size(); ++i) {
            Pend& p = pending_[i];
            if (!p.isQuery) continue;
            if (p.sentinel) {  // ответ проверочного km.version(): запрос перед ним уже разобран
                if (line != version_) {
                    ++stats_.unexpected;
                    stats_.lastUnexpected = line;
                }
                pending_.erase(pending_.begin() + static_cast<long>(i));
                return;
            }
            if (!p.echoed && i + 1 < pending_.size() && pending_[i + 1].sentinel && line == version_) {
                // первым пришёл ответ проверочного: у запроса результата нет (Ferrum не знает команду)
                ++stats_.queryNoResult;
                failQueryLocked(p.q, "нет результата (команда не поддерживается?)");
                pending_.erase(pending_.begin() + static_cast<long>(i), pending_.begin() + static_cast<long>(i) + 2);
                return;
            }
            const size_t lp = p.norm.find('(');
            const bool sameName = lp != std::string::npos && norm.compare(0, lp + 1, p.norm, 0, lp + 1) == 0 &&
                                  std::find(recentUntracked_.begin(), recentUntracked_.end(), norm) == recentUntracked_.end();
            // Не похожая на команду строка - результат и при включённом эхе: если устройство повторило команду не
            // буква в букву (Ferrum не проверен на железе), запрос не должен ждать до тайм-аута.
            if (p.echoed || !looksLikeCommand(line) || (!echoTracked_ && sameName)) {
                if (!p.echoed) {
                    ++stats_.echoed;
                    addLatencyLocked(qpcToMs(qpcNow() - p.sentQpc));
                }
                auto q = p.q;
                pending_.erase(pending_.begin() + static_cast<long>(i));
                resolveQueryLocked(q, line);
                lastEchoKind_ = LastNone;
                return;
            }
            break;
        }
        // 5. эхо команды, которую не отслеживали (km.echo при настройке, мутации при выключенном эхе)
        if (looksLikeCommand(line)) {
            ++stats_.untrackedEcho;
            lastEchoKind_ = LastMutation;
            lastEchoText_ = line;
            return;
        }
        ++stats_.unexpected;
        stats_.lastUnexpected = line;
    }
    // "seq, [(frame, x, y, scroll, buttons), ...]" - seq 0..255 по кругу, пропуск = потерянная строка
    void parseOutputLocked(const std::string& args) {
        if (!output_.on) return;
        char* end = nullptr;
        const long seq = std::strtol(args.c_str(), &end, 10);
        if (end == args.c_str()) return;
        if (outputSeq_ >= 0) output_.seqGaps += static_cast<uint64_t>((seq - outputSeq_ - 1 + 256) % 256);
        outputSeq_ = static_cast<int>(seq);
        ++output_.lines;
        size_t pos = args.find('[');
        while (pos != std::string::npos) {
            pos = args.find('(', pos);
            if (pos == std::string::npos) break;
            long long frame = 0;
            int x = 0, y = 0, s = 0, b = 0;
            if (std::sscanf(args.c_str() + pos, "( %lld , %d , %d , %d , %d )", &frame, &x, &y, &s, &b) == 5) {
                output_.x += x;
                output_.y += y;
                output_.wheel += s;
                output_.buttons = static_cast<uint8_t>(b & 0x1F);
                ++output_.frames;
            }
            ++pos;
        }
    }
    void eraseQueryLocked(const std::shared_ptr<Query>& q) {
        for (size_t i = 0; i < pending_.size(); ++i)
            if (pending_[i].q == q) {
                pending_.erase(pending_.begin() + static_cast<long>(i));
                return;
            }
    }

    void shutdown() {
        stop_ = true;
        SetEvent(wake_);
        if (worker_.joinable()) {
            worker_.join();
            timeEndPeriod(1);
        }
        std::lock_guard<std::mutex> g(m_);
        for (auto& p : pending_) failQueryLocked(p.q, "закрыт");
        for (auto& o : outbox_) failQueryLocked(o.q, "закрыт");
        pending_.clear();
        outbox_.clear();
        if (port_) port_->close();
        port_.reset();
        connected_ = false;
    }

    enum LastEcho { LastNone, LastMutation, LastQuery };

    mutable std::mutex m_;
    std::condition_variable cv_;
    HANDLE wake_ = nullptr;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    Options opt_;
    std::unique_ptr<IPort> port_;
    bool connected_ = false;

    std::deque<Out> outbox_;
    std::deque<Pend> pending_;
    std::deque<std::string> recentUntracked_;
    std::vector<Sched> scheduled_;
    std::string rx_;
    bool swallowSpace_ = false;
    LastEcho lastEchoKind_ = LastNone;
    std::string lastEchoText_;
    std::shared_ptr<Query> lastEchoQuery_;

    Dialect dialect_ = Dialect::Unknown;
    std::string version_, ferrumVersion_;
    bool echoTracked_ = false;
    int prevEcho_ = -1;

    uint8_t held_ = 0, buttonLocks_ = 0;
    bool axisLock_[3][2] = {};
    bool axesOn_ = false, buttonsOn_ = false;
    Physical phys_;
    OutputTotals output_;
    int outputSeq_ = -1;
    double rateBps_ = 0, burstBytes_ = 0, tokens_ = 0;
    int64_t tokensQpc_ = 0;
    MoveFn onMove_;
    ButtonsFn onButtons_;
    LineFn onLine_;
    BinaryFn onBinary_;

    Stats stats_;
    std::vector<uint64_t> hist_ = std::vector<uint64_t>(kHistBins, 0);
    uint64_t histOver_ = 0;
    double echoSumMs_ = 0;
};

}  // namespace ferrum_ref
