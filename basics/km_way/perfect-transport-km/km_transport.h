#pragma once
// km_transport.h - общий эталон текстового km.* по COM: MAKCU V4, Ferrum, KMBox-подобные и простые платы (Arduino 32U4, Pico,
// ESP32-S2/S3) с любой прошивкой, которая понимает "km.move(x,y)\r\n". Один заголовок, только WinAPI. Подробно: ../README.md.
// Вырос из эталона Ferrum (ревизия 1); basics/ferrum_way подключает этот файл, второй копии кода нет.
//
//   km_ref::Transport tx; std::string err;
//   tx.open("auto", 0, err);                  // сам найдёт порт, скорость и диалект; или tx.open("COM7", 0, err)
//   tx.move(5, -3); tx.tap(km_ref::Button::Left, 60); tx.close();
//
// Устройство:
// - весь ввод-вывод порта - в одном рабочем потоке; порт читается без ожидания (ReadIntervalTimeout = MAXDWORD, остальные
//   тайм-ауты чтения 0) - правило проекта после синих экранов CH343 (CLAUDE.md §3 п. 8);
// - диалект - по ответу km.version(): Ferrum, Ferrum Legacy, MAKCU; любой другой устойчивый ответ - Generic;
// - с эхом (MAKCU, Ferrum): каждая команда подтверждается своим эхом - видно потерю, ERR (MAKCU) и время ответа. Больше
//   Options::maxInFlight без эха - move() складывает смещения;
// - Generic: возможности проверяются запросами при открытии (caps()); чего нет - вызов вернёт false и в порт не уйдёт.
//   Подтверждение - контрольный km.version() вслед за командами: по нему видно, что плата всё разобрала и на сколько она
//   отстала. Отстаёт - без подтверждения уходит меньше команд, move() складывает смещения: команды реже и крупнее, путь цел. Шаг больше 127 делится на команды (стандартная
//   Mouse.move у Arduino лишнее молча отрезает);
// - плата, которая ни на что не отвечает: только запись вслепую (silent()), и только для известных плат или с allowSilent;
// - блокировки, потоки руки и монитор доставки хранятся и повторяются после переподключения порта; нажатые кнопки - на MAKCU
//   и Generic (Ferrum порт их не сбрасывает, а пользователь мог снять нажатие сам - Options::replayButtons);
// - запись не быстрее линии (115200 = ~11.5 КБ/с): сверх предела move() складывает смещения;
// - Ferrum без эха: за запросом идёт проверочный km.version() - запрос без результата не крадёт чужой ответ;
// - close() отпускает кнопки, снимает блокировки, выключает потоки, возвращает эхо. Ferrum сам при закрытии порта сбрасывает
//   ТОЛЬКО эхо: кнопки и блокировки остались бы (docs: Serial Port / Misc; замер на настоящем Ferrum 2026-12-27). Поэтому
//   open() на Ferrum сначала снимает то, что оставила упавшая программа (Options::resetOnOpen);
// - Ferrum: масштаб руки - setScale / setSensitivity (km.scale_*, с 2026-12-27). Рендерер ABCurves (ferrum.mouse_rendering)
//   только читаем - решение владельца. Документация и замеры: ../../ferrum_way/README.md §5.1, §5.2.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#include <setupapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace km_ref {

enum class Button : int { Left = 0, Right = 1, Middle = 2, Side1 = 3, Side2 = 4 };  // Side1 - задняя, Side2 - передняя
enum class Axis : int { X = 0, Y = 1, Wheel = 2 };
enum class Dir : int { Both = 0, Pos = 1, Neg = 2 };  // Pos: вправо / вниз / колесо вверх
enum class Dialect : int { Unknown = 0, Ferrum, FerrumLegacy, Makcu, Generic };

inline const char* dialectName(Dialect d) {
    switch (d) {
        case Dialect::Ferrum: return "Ferrum (Software API)";
        case Dialect::FerrumLegacy: return "Ferrum (Legacy API)";
        case Dialect::Makcu: return "MAKCU (km.*)";
        case Dialect::Generic: return "простая плата (km.*)";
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
    // Сколько байт принято (может быть меньше n: плата не успевает, USB придерживает запись), -1 - ошибка порта.
    virtual int writeSome(const char* data, size_t n) { return write(data, n) ? static_cast<int>(n) : -1; }
    virtual int read(char* data, size_t cap) = 0;        // не ждёт: 0 - данных нет, -1 - ошибка порта
    virtual std::string name() const = 0;
    virtual std::string describe() const { return name(); }
    virtual uint32_t bytesPerSec() const { return 0; }    // пропускная способность линии в байт/с (0 - не ограничена)
};

class SerialPort : public IPort {
public:
    // lines - поднять DTR и RTS: платы со своим USB (32U4, Pico, ESP32-S2/S3) без DTR не отвечают. Uno / Nano от этого
    // перезапускаются. nativeUsb - у порта нет настоящей линии, скорость ничего не ограничивает.
    SerialPort(std::string port, uint32_t baud, bool lines = false, bool nativeUsb = false)
        : port_(std::move(port)), baud_(baud), lines_(lines), native_(nativeUsb) {}
    ~SerialPort() override { close(); }

    bool open(std::string& error) override {
        close();
        if (baud_ == 1200) {
            error = "1200 бод нельзя: на этой скорости Arduino 32U4 и Pico уходят в загрузчик";
            return false;
        }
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
        if (lines_) {  // DTR раньше RTS: обратный порядок на платах ESP32 с автосбросом - перезапуск
            EscapeCommFunction(h_, SETDTR);
            EscapeCommFunction(h_, SETRTS);
        }
        PurgeComm(h_, PURGE_RXCLEAR | PURGE_TXCLEAR);
        return true;
    }
    void close() override {
        if (h_ != INVALID_HANDLE_VALUE && lines_) {
            EscapeCommFunction(h_, CLRRTS);
            EscapeCommFunction(h_, CLRDTR);
        }
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
    }
    bool write(const char* data, size_t n) override {
        if (h_ == INVALID_HANDLE_VALUE) return false;
        DWORD done = 0;
        return WriteFile(h_, data, static_cast<DWORD>(n), &done, nullptr) && done == n;
    }
    int writeSome(const char* data, size_t n) override {
        if (h_ == INVALID_HANDLE_VALUE) return -1;
        DWORD done = 0;
        if (!WriteFile(h_, data, static_cast<DWORD>(n), &done, nullptr)) return -1;
        return static_cast<int>(done);  // меньше n - вышел тайм-аут записи
    }
    int read(char* data, size_t cap) override {
        if (h_ == INVALID_HANDLE_VALUE) return -1;
        DWORD got = 0;
        if (!ReadFile(h_, data, static_cast<DWORD>(cap), &got, nullptr)) return -1;
        return static_cast<int>(got);
    }
    std::string name() const override { return port_; }
    std::string describe() const override { return port_ + ", " + std::to_string(baud_) + " бод" + (lines_ ? ", DTR" : ""); }
    // 8N1: 10 бит на байт. Для виртуального порта (Ferrum App, usbser MAKCU) скорость условная, но 3-4 Мбод = 300-400 КБ/с
    // и так не достигаются; ограничение нужно Legacy на 115200 (~11.5 КБ/с, ~680 km.move/с).
    uint32_t bytesPerSec() const override { return native_ ? 0 : baud_ / 10; }

private:
    std::string port_;
    uint32_t baud_;
    bool lines_ = false, native_ = false;
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

// ---- какие порты есть и что за ними ------------------------------------------------------------------------------------
struct PortInfo {
    std::string port, name;     // "COM5", "Arduino"
    uint16_t vid = 0, pid = 0;  // 0 - не USB
    bool known = false;         // VID из таблицы: такие порты пробует open("auto")
    bool nativeUsb = false;     // USB самой платы: DTR нужен, скорость не важна
    bool linesOff = false;      // DTR / RTS не поднимать (CH343 на MAKCU)
    bool board = false;         // плата разработчика: можно писать вслепую, если она не отвечает
    std::vector<uint32_t> bauds = {115200, 3000000, 4000000, 921600};
};

// instanceId - id устройства Windows. У порта Ferrum App нет VID / PID, узнаётся он только по шине "FERRUM" в начале id
// (служба FerrumVsp); имя в Windows - "USB-Enhanced-SERIAL CH343", как у MAKCU, на него не смотреть (замер 2026-12-27).
inline PortInfo describePort(const std::string& port, uint16_t vid, uint16_t pid, const std::string& instanceId = std::string()) {
    PortInfo i;
    i.port = port;
    i.vid = vid;
    i.pid = pid;
    auto native = [&](const char* n) {
        i.name = n;
        i.known = i.nativeUsb = i.board = true;
        i.bauds = {115200};
    };
    auto bridge = [&](const char* n, std::vector<uint32_t> b) {
        i.name = n;
        i.known = true;
        i.bauds = std::move(b);
    };
    if (_strnicmp(instanceId.c_str(), "FERRUM\\", 7) == 0) {
        bridge("Ferrum (Ferrum App)", {3000000});
        i.linesOff = true;
    } else if (vid == 0x1A86 && pid == 0x55D3) {
        bridge("CH343 (MAKCU или плата с CH343)", {4000000, 115200, 921600});
        i.linesOff = true;
    } else if (vid == 0x1A86) {
        bridge("CH340 / CH34x", {115200, 921600});
    } else if (vid == 0x10C4) {
        bridge("CP210x", {115200, 921600, 3000000});
    } else if (vid == 0x0403) {
        bridge("FTDI", {115200, 921600, 3000000});
    } else if (vid == 0x2341 || vid == 0x2A03) {
        const uint16_t p = pid;
        if (p == 0x0043 || p == 0x0001 || p == 0x0243 || p == 0x006A || p == 0x0010 || p == 0x0042) {
            bridge("Arduino Uno / Mega", {115200});  // мост 16U2: линия настоящая
            i.board = true;
        } else {
            native("Arduino");
        }
    } else if (vid == 0x1B4F) {
        native("SparkFun (Pro Micro)");
    } else if (vid == 0x2E8A) {
        native("Raspberry Pi Pico");
    } else if (vid == 0x303A) {
        native("Espressif (ESP32 USB)");
    } else if (vid == 0x239A) {
        native("Adafruit");
    } else if (vid == 0x16C0) {
        native("Teensy");
    }
    return i;
}

// Все COM-порты, подключённые сейчас. setupapi грузится по имени: дополнительных библиотек при сборке не нужно.
inline std::vector<PortInfo> listPorts() {
    std::vector<PortInfo> out;
    HMODULE lib = LoadLibraryA("setupapi.dll");
    if (!lib) return out;
    auto sym = [&](const char* n) { return reinterpret_cast<void*>(GetProcAddress(lib, n)); };
    using GetDevs = HDEVINFO(WINAPI*)(const GUID*, PCSTR, HWND, DWORD);
    using EnumInfo = BOOL(WINAPI*)(HDEVINFO, DWORD, PSP_DEVINFO_DATA);
    using GetId = BOOL(WINAPI*)(HDEVINFO, PSP_DEVINFO_DATA, PSTR, DWORD, PDWORD);
    using OpenKey = HKEY(WINAPI*)(HDEVINFO, PSP_DEVINFO_DATA, DWORD, DWORD, DWORD, REGSAM);
    using Destroy = BOOL(WINAPI*)(HDEVINFO);
    const auto getDevs = reinterpret_cast<GetDevs>(sym("SetupDiGetClassDevsA"));
    const auto enumInfo = reinterpret_cast<EnumInfo>(sym("SetupDiEnumDeviceInfo"));
    const auto getId = reinterpret_cast<GetId>(sym("SetupDiGetDeviceInstanceIdA"));
    const auto openKey = reinterpret_cast<OpenKey>(sym("SetupDiOpenDevRegKey"));
    const auto destroy = reinterpret_cast<Destroy>(sym("SetupDiDestroyDeviceInfoList"));
    if (getDevs && enumInfo && getId && openKey && destroy) {
        const GUID ports = {0x4D36E978, 0xE325, 0x11CE, {0xBF, 0xC1, 0x08, 0x00, 0x2B, 0xE1, 0x03, 0x18}};
        HDEVINFO set = getDevs(&ports, nullptr, nullptr, DIGCF_PRESENT);
        if (set != INVALID_HANDLE_VALUE) {
            SP_DEVINFO_DATA d{};
            d.cbSize = sizeof d;
            for (DWORD k = 0; enumInfo(set, k, &d); ++k) {
                HKEY key = openKey(set, &d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
                if (key == INVALID_HANDLE_VALUE) continue;
                char name[64] = {};
                DWORD size = sizeof name - 1, type = 0;
                const LONG rc = RegQueryValueExA(key, "PortName", nullptr, &type, reinterpret_cast<BYTE*>(name), &size);
                RegCloseKey(key);
                if (rc != ERROR_SUCCESS || type != REG_SZ || std::strncmp(name, "COM", 3) != 0) continue;
                char id[512] = {};
                getId(set, &d, id, sizeof id - 1, nullptr);
                unsigned vid = 0, pid = 0;
                if (const char* v = std::strstr(id, "VID_")) std::sscanf(v + 4, "%4x", &vid);
                if (const char* p = std::strstr(id, "PID_")) std::sscanf(p + 4, "%4x", &pid);
                out.push_back(describePort(name, static_cast<uint16_t>(vid), static_cast<uint16_t>(pid), id));
            }
            destroy(set);
        }
    }
    FreeLibrary(lib);
    std::sort(out.begin(), out.end(), [](const PortInfo& a, const PortInfo& b) {
        return std::atoi(a.port.c_str() + 3) < std::atoi(b.port.c_str() + 3);
    });
    return out;
}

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
    // Ferrum: при open() отпустить кнопки, снять блокировки, вернуть масштаб 100 % и выключить потоки: закрытие порта их не
    // сбрасывает, и после упавшей программы они остаются. Цена: km.<кнопка>(0) держит кнопку отпущенной 40-75 мс, даже если
    // её в этот момент жмёт рука. false - не трогать (состоянием Ferrum управляет ещё одна программа).
    bool resetOnOpen = true;
    // Предел записи в порт, байт/с: -1 авто (90 % от IPort::bytesPerSec()), 0 - без предела. Сверх предела move()
    // складывает смещения в ещё не отправленную команду: путь не теряется, команды укрупняются.
    int maxBytesPerSec = -1;

    // ---- простые платы (Generic). -1 - авто, обычно трогать не нужно.
    int lines = -1;               // DTR + RTS: 0 выкл, 1 вкл; авто - по VID, незнакомый порт пробуется без них, потом с ними
    int bootWaitMs = 3500;        // сколько ждать ответа после DTR (Uno и часть ESP32 от него перезапускаются)
    bool allowSilent = false;     // плата не отвечает на km.version() - всё равно открыть и писать вслепую
    int maxStep = -1;             // наибольшее смещение в одной команде: Generic 127 или "step=N" из km.version(); 0 - любое
    int minCommandPeriodUs = -1;  // не чаще: Generic 1000, вслепую 2000
    int windowBytes = 192;        // столько байт без подтверждения (буфер приёма у ESP32 и Pico 256, у AVR 64)
};

// Что умеет простая плата (проверено запросами при открытии). Движение, колесо и кнопки левая / правая / средняя
// проверить нельзя - эталон считает, что они есть.
struct Caps {
    bool buttonQuery = false;                                  // km.left() отвечает
    bool axisLock = false, axisLockDir = false, buttonLock = false;  // km.lock_mx, km.lock_mx+, km.lock_ml
    bool buttonsStream = false, axesStream = false;            // km.buttons, km.axes
    bool hasMouseQuery = false;                                // km.has_mouse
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
    uint64_t checks = 0, checksLost = 0, acks = 0, movesSplit = 0;  // Generic: контрольные запросы, ответы на мутации
    int commandWindow = 0;                                          // Generic: столько команд разрешено без подтверждения
    double rttMs = 0, rttMinMs = 0;                                 // Generic: ответ на контрольный запрос
    int64_t waitX = 0, waitY = 0;                                   // смещение, ещё не ушедшее в порт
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
    // port: "COM5" или "auto" (первая знакомая плата, которая ответила). baud: 0 - подобрать. Ferrum Software API -
    // 3 000 000 бод; MAKCU V4 - 4 000 000 (наша плата, COM5); простые платы обычно 115200.
    bool open(const std::string& port, uint32_t baud, std::string& error, const Options& o = Options()) {
        if (port == "auto") {
            std::string all;
            for (const PortInfo& i : listPorts()) {
                if (!i.known) continue;
                std::string e;
                if (openPort(i, baud, e, o, true)) return true;
                all += (all.empty() ? "" : "; ") + i.port + " (" + i.name + "): " + e;
            }
            error = all.empty() ? "знакомых плат на COM-портах нет" : "ни одна плата не ответила: " + all;
            return false;
        }
        for (const PortInfo& i : listPorts())
            if (_stricmp(i.port.c_str(), port.c_str()) == 0) return openPort(i, baud, error, o, false);
        return openPort(describePort(port, 0, 0), baud, error, o, false);
    }
    // Свой порт (тесты). bootWaitMs > 0 - плата могла перезапуститься при открытии: дождаться тишины и ответа.
    bool open(std::unique_ptr<IPort> port, std::string& error, const Options& o = Options(), int bootWaitMs = 0) {
        return openOn(std::move(port), error, o, bootWaitMs, o.allowSilent, false) == Opened;
    }

private:
    enum OpenResult { Opened, NoPort, NoAnswer, Refused };

    bool openPort(const PortInfo& i, uint32_t baud, std::string& error, const Options& o, bool scanning) {
        const std::vector<uint32_t> bauds = baud ? std::vector<uint32_t>{baud} : i.bauds;
        std::vector<int> lines;
        if (o.lines >= 0) lines = {o.lines ? 1 : 0};
        else if (i.linesOff) lines = {0};
        else if (i.nativeUsb) lines = {1};
        else lines = {0, 1};
        for (int l : lines)
            for (uint32_t b : bauds) {
                std::unique_ptr<IPort> p(new SerialPort(i.port, b, l != 0, i.nativeUsb));
                const OpenResult r = openOn(std::move(p), error, o, l ? o.bootWaitMs : 0, false, scanning);
                if (r == Opened) return true;
                if (r == NoPort || r == Refused) return false;
            }
        if (!scanning && (o.allowSilent || i.board)) {
            std::unique_ptr<IPort> p(new SerialPort(i.port, bauds.front(), lines.back() != 0, i.nativeUsb));
            // Ответа уже ждали выше: здесь только время на загрузку после DTR.
            return openOn(std::move(p), error, o, lines.back() ? std::min(o.bootWaitMs, 2500) : 0, true, false, true) == Opened;
        }
        return false;
    }

    OpenResult openOn(std::unique_ptr<IPort> port, std::string& error, const Options& o, int bootWaitMs, bool silentOk, bool scanning,
                      bool knownSilent = false) {
        close();
        opt_ = o;
        if (!port->open(error)) return NoPort;
        const std::string portName = port->name();
        {
            std::lock_guard<std::mutex> g(m_);
            const uint32_t line = port->bytesPerSec();
            port_ = std::move(port);
            resetStateLocked();
            connected_ = true;
            bootWaitMs_ = bootWaitMs;
            lastRxQpc_ = qpcNow();
            rateBps_ = opt_.maxBytesPerSec < 0 ? line * 0.9 : static_cast<double>(opt_.maxBytesPerSec);
            burstBytes_ = std::max(256.0, rateBps_ * 0.02);  // запас ~20 мс
            tokens_ = burstBytes_;
            tokensQpc_ = qpcNow();
        }
        timeBeginPeriod(1);
        stop_ = false;
        worker_ = std::thread(&Transport::loop, this);

        std::string v;
        const bool got = !knownSilent && askVersion(bootWaitMs, v);
        if (!got) {
            if (!silentOk) {
                error = "нет ответа на km.version() (порт " + portName + ", скорость?)";
                shutdown();
                return NoAnswer;
            }
            if (knownSilent) sleepMs(bootWaitMs);
            setupSilent();
            return Opened;
        }
        Dialect d = Dialect::Unknown;
        if (v.find("Ferrum") != std::string::npos) d = Dialect::Ferrum;
        else if (v.rfind("kmbox:", 0) == 0) d = Dialect::FerrumLegacy;
        else if (v.find("MAKCU") != std::string::npos || v.find("MAKXD") != std::string::npos) d = Dialect::Makcu;
        if (d == Dialect::Unknown) {
            std::string low = v;
            for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            // Модем отвечает "ERROR" на что угодно; при поиске по портам берём только тех, кто назвал себя km.
            if (low == "error" || (scanning && low.find("km") == std::string::npos)) {
                error = "это не km-устройство: km.version() = '" + v + "'";
                shutdown();
                return Refused;
            }
            setupGeneric(v);
            return Opened;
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
            return Opened;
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
            return Refused;
        }
        if (d == Dialect::Ferrum) {
            if (opt_.resetOnOpen) {
                std::lock_guard<std::mutex> g(m_);
                releaseLost_ = 0x1F;
                syncFerrumLocked();
            }
            std::string fv;  // заодно барьер: сброс выше уже обработан
            if (query("ferrum.version()", fv, 300)) {
                std::lock_guard<std::mutex> g(m_);
                ferrumVersion_ = fv;
            }
        }
        return Opened;
    }

    static void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
    static bool knownVersion(const std::string& v) {
        return v.find("Ferrum") != std::string::npos || v.rfind("kmbox:", 0) == 0 || v.find("MAKCU") != std::string::npos ||
               v.find("MAKXD") != std::string::npos;
    }
    // Тишина в порту quietMs подряд (не дольше limitMs).
    void waitQuiet(int quietMs, int limitMs) {
        const int64_t t0 = qpcNow();
        while (qpcToMs(qpcNow() - t0) < limitMs) {
            {
                std::lock_guard<std::mutex> g(m_);
                if (qpcToMs(qpcNow() - std::max(lastRxQpc_, t0)) >= quietMs) return;
            }
            sleepMs(5);
        }
    }
    // Запросы, которых уже не ждут (плата грузилась и съела их), не должны забирать ответ следующего.
    void forgetDeadQueries() {
        waitQuiet(20, 100);
        std::lock_guard<std::mutex> g(m_);
        pending_.erase(std::remove_if(pending_.begin(), pending_.end(), [](const Pend& p) { return p.q && p.q->done; }), pending_.end());
    }
    // Ответ на km.version(). Незнакомый ответ принимается, только если повторился: при загрузке плата печатает своё
    // ("Ready", журнал ESP32), и первая же строка сошла бы за версию.
    bool askVersion(int bootWaitMs, std::string& v) {
        if (bootWaitMs > 0) waitQuiet(120, bootWaitMs);
        const int64_t t0 = qpcNow();
        const double limit = std::max(900, bootWaitMs);
        std::string prev;
        while (qpcToMs(qpcNow() - t0) < limit) {
            std::string r;
            if (!query("km.version()", r, 300)) {
                if (!connected()) return false;
                forgetDeadQueries();
                continue;
            }
            if (knownVersion(r) || r == prev) {
                v = r;
                return true;
            }
            prev = r;
            waitQuiet(40, 300);  // остаток приветствия и ответы на запросы, которых уже не ждём
        }
        return false;
    }
    bool probeFlag(const char* cmd) {
        std::string r;
        return query(cmd, r, 200) && (r == "0" || r == "1" || r == "2" || r == "3");
    }
    // Контрольный запрос с ожиданием: true - плата разобрала всё отправленное раньше.
    bool ping(int timeoutMs) {
        auto q = std::make_shared<Query>();
        std::unique_lock<std::mutex> lk(m_);
        if (!connected_) return false;
        enqueueLocked("km.version()", true, q, false, timeoutMs);
        outbox_.back().check = true;
        cv_.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return q->done; });
        const bool ok = q->done && q->ok;
        q->done = true;
        return ok;
    }
    void setupGeneric(const std::string& v) {
        waitQuiet(60, 500);
        {
            std::lock_guard<std::mutex> g(m_);
            dialect_ = Dialect::Generic;
            version_ = v;
            echoTracked_ = echoSeen_;
            maxStep_ = opt_.maxStep >= 0 ? opt_.maxStep : 127;
            const size_t st = v.find("step=");
            if (opt_.maxStep < 0 && st != std::string::npos) {
                const int n = std::atoi(v.c_str() + st + 5);
                if (n >= 1 && n <= 32767) maxStep_ = n;
            }
            periodUs_ = opt_.minCommandPeriodUs >= 0 ? opt_.minCommandPeriodUs : 1000;
            window_ = std::max(48, opt_.windowBytes);
            if (rateBps_ > 0) burstBytes_ = std::max(64.0, rateBps_ * 0.003);  // иначе команды стоят в очереди к линии
            tokens_ = std::min(tokens_, burstBytes_);
            stats_.unexpected = 0;
            stats_.lastUnexpected.clear();
        }
        for (int i = 0; i < 5; ++i) {
            const int64_t t = qpcNow();
            if (!ping(300)) continue;
            const double ms = qpcToMs(qpcNow() - t);
            std::lock_guard<std::mutex> g(m_);
            if (rttMin_ <= 0 || ms < rttMin_) rttMin_ = ms;
        }
        if (!echoTracked_) {  // отвечает ли плата на мутации ("OK")
            uint64_t before;
            {
                std::lock_guard<std::mutex> g(m_);
                before = stats_.unexpected;
                enqueueLocked("km.move(0,0)", false, nullptr, false);
            }
            if (ping(300)) {
                std::lock_guard<std::mutex> g(m_);
                if (stats_.unexpected == before + 1) ackLine_ = stats_.lastUnexpected;
                stats_.unexpected = before;
                stats_.lastUnexpected.clear();
            }
        }
        Caps c;
        c.buttonQuery = probeFlag("km.left()");
        c.axisLock = probeFlag("km.lock_mx()");
        c.axisLockDir = c.axisLock && probeFlag("km.lock_mx+()");
        c.buttonLock = probeFlag("km.lock_ml()");
        c.buttonsStream = probeFlag("km.buttons()");
        c.axesStream = probeFlag("km.axes()");
        c.hasMouseQuery = probeFlag("km.has_mouse()");
        std::lock_guard<std::mutex> g(m_);
        caps_ = c;
        cmdWindow_ = 3;  // запросы выше могли его расширить, а как быстро плата двигает мышь, ещё не известно
        cmdLimited_ = false;
        const uint64_t bytesIn = stats_.bytesIn, bytesOut = stats_.bytesOut;
        stats_ = Stats();  // пробы - не потери
        stats_.bytesIn = bytesIn;
        stats_.bytesOut = bytesOut;
    }
    void setupSilent() {
        std::lock_guard<std::mutex> g(m_);
        dialect_ = Dialect::Generic;
        silent_ = true;
        echoTracked_ = false;
        maxStep_ = opt_.maxStep >= 0 ? opt_.maxStep : 127;
        periodUs_ = opt_.minCommandPeriodUs >= 0 ? opt_.minCommandPeriodUs : 2000;
        if (rateBps_ > 0) burstBytes_ = std::max(64.0, rateBps_ * 0.003);
        tokens_ = std::min(tokens_, burstBytes_);
        const uint64_t bytesIn = stats_.bytesIn, bytesOut = stats_.bytesOut;
        stats_ = Stats();
        stats_.bytesIn = bytesIn;
        stats_.bytesOut = bytesOut;
    }

public:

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
                for (int a = 0; a < 3; ++a) setScaleLocked(a, Dir::Both, 1000);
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
    // Что открыто на самом деле, после подбора: "COM5, 4000000 бод".
    std::string portDescription() const {
        std::lock_guard<std::mutex> g(m_);
        return port_ ? port_->describe() : std::string();
    }
    // Простая плата: что она умеет; для остальных диалектов - всё false (там возможности известны по диалекту).
    Caps caps() const {
        std::lock_guard<std::mutex> g(m_);
        return caps_;
    }
    // Плата ни на что не отвечает: команды уходят вслепую, доставка и темп не видны.
    bool silent() const {
        std::lock_guard<std::mutex> g(m_);
        return silent_;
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
        if (d == Dialect::Makcu || d == Dialect::Generic) return tap(b, 100);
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
        if (dialect_ == Dialect::Generic && !caps_.buttonLock) return false;
        const uint8_t bit = static_cast<uint8_t>(1u << static_cast<int>(b));
        buttonLocks_ = locked ? (buttonLocks_ | bit) : (buttonLocks_ & ~bit);
        enqueueLocked(std::string("km.lock_") + kLockBtn[static_cast<int>(b)] + (locked ? "(1)" : "(0)"), false, nullptr, false);
        return connected_;
    }
    // Ось и направление. Ferrum Legacy умеет только X / Y целиком.
    bool setLock(Axis a, Dir d, bool locked) {
        std::lock_guard<std::mutex> g(m_);
        if (dialect_ == Dialect::FerrumLegacy && (a == Axis::Wheel || d != Dir::Both)) return false;
        if (dialect_ == Dialect::Generic && !(d == Dir::Both ? caps_.axisLock : caps_.axisLockDir)) return false;
        const int ai = static_cast<int>(a);
        if (d == Dir::Both || d == Dir::Pos) axisLock_[ai][0] = locked;
        if (d == Dir::Both || d == Dir::Neg) axisLock_[ai][1] = locked;
        enqueueLocked(std::string("km.lock_") + kAxis[ai] + kDirSuffix[static_cast<int>(d)] + (locked ? "(1)" : "(0)"), false,
                      nullptr, false);
        return connected_;
    }
    // ---- масштаб руки (Ferrum) ------------------------------------------------------------------------------------------
    // Какая доля движения руки доходит до игры, %: 0..1600, шаг 0.1; 100 - как есть, 0 - не проходит. Инжект не меняется,
    // startPhysical() видит руку целиком (до масштаба). Замер на Ferrum 2026-12-27: доля точная до ~0.3 %, действует на отчёты
    // руки сразу после команды, в Windows это видно через ~6 мс (вместе с самой рукой). Дробный остаток руки копится и теряется
    // только при возврате ровно к 100 % (меньше 1 отсчёта на ось).
    // Можно менять на ходу хоть каждые 4 мс: повтор того же значения в порт не уходит, неотправленная команда той же оси
    // заменяется новой. Без связи значение запоминается и уходит после переподключения. false - не Ferrum или вне пределов
    // (отрицательный масштаб у Ferrum возможен только через mouse_proxy, его здесь нет). Блокировки (setLock) - отдельно.
    bool setScale(Axis a, Dir d, double percent) {
        if (!(percent >= 0 && percent <= 1600)) return false;
        std::lock_guard<std::mutex> g(m_);
        if (dialect_ != Dialect::Ferrum) return false;
        setScaleLocked(static_cast<int>(a), d, static_cast<int>(std::lround(percent * 10)));
        return connected_;
    }
    // Вся рука (X и Y, оба направления) - то же имя, что у эталонов MAKCU и medius.
    bool setSensitivity(double percent) { return setScale(Axis::X, Dir::Both, percent) && setScale(Axis::Y, Dir::Both, percent); }
    // Что задано транспортом, %. Dir::Both - значение направления "+".
    double scale(Axis a, Dir d) const {
        std::lock_guard<std::mutex> g(m_);
        return scale_[static_cast<int>(a)][d == Dir::Neg ? 1 : 0] / 10.0;
    }
    // Что стоит на устройстве, % (запрос; отвечает Ferrum App на ПК).
    bool readScale(Axis a, double& pos, double& neg) {
        if (dialect() != Dialect::Ferrum) return false;
        std::string r;
        int v[2];
        if (!query(std::string("km.scale_") + kAxis[static_cast<int>(a)] + "()", r)) return false;
        const size_t comma = r.find(',');
        if (r.empty() || r[0] != '(' || comma == std::string::npos) return false;
        if (!parseMilli(r.c_str() + 1, v[0]) || !parseMilli(r.c_str() + comma + 1, v[1])) return false;
        pos = v[0] / 10.0;
        neg = v[1] / 10.0;
        return true;
    }

    // Снять все блокировки (кнопки и оси). Масштаб руки не меняет.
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
        if (dialect_ == Dialect::Generic && !caps_.buttonsStream && !caps_.axesStream) return false;
        onMove_ = std::move(onMove);
        onButtons_ = std::move(onButtons);
        if (dialect_ != Dialect::Generic || caps_.buttonsStream) {
            buttonsOn_ = true;
            enqueueLocked("km.buttons(1)", false, nullptr, false);
        }
        if (dialect_ == Dialect::Makcu || dialect_ == Dialect::FerrumLegacy) return false;
        if (dialect_ == Dialect::Generic && !caps_.axesStream) return false;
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
        if (dialect() == Dialect::Generic && !caps().hasMouseQuery) return false;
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
        if (dialect() == Dialect::Generic) {
            if (silent()) w.push_back("плата не отвечает: команды уходят вслепую, доставка не видна");
            else if (!caps().buttonQuery) w.push_back("плата не отвечает на km.left(): есть ли у неё кнопки, неизвестно");
            return w;
        }
        if (dialect() != Dialect::Ferrum) return w;
        bool b = false;
        if (hasMouse(b) && !b) w.push_back("km.has_mouse() = 0: устройства-мыши нет, km.move и кнопки выбрасываются");
        double mul = 1;
        if (moveMultiplier(mul) && mul != 1.0) w.push_back("Move Multiplier = " + std::to_string(mul) + ": каждый km.move умножается");
        if (noBaselineFrame(b) && !b)
            w.push_back("no_baseline_frame = 0: пока мышь после подключения не двигали, инжект выбрасывается (проверка - монитор доставки)");
        if (rendering(b) && b) w.push_back("mouse_rendering = 1: ABCurves, движение (и рука) доходит за ~6-7 мс и тянется ~10 мс, а кнопки за ~1 мс: клик сразу после "
                                              "move() сработает раньше, чем курсор доедет (не ошибка)");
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
            if (!connected_ || silent_) return false;
            ++stats_.queries;
            enqueueLocked(cmd, true, q, false, timeoutMs);
            // Ferrum без эха: запрос без результата (команда не поддерживается) не даёт ни байта - конца ответа не видно.
            // Следом проверочный km.version() ("kmbox: Ferrum"): пришёл он первым - у запроса результата нет.
            if ((dialect_ == Dialect::Ferrum || dialect_ == Dialect::Generic) && !echoTracked_ && normalize(cmd) != "km.version()") {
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
    // Простая плата: контрольный km.version(); вслепую - только «всё записано в порт».
    bool waitIdle(int timeoutMs = 500) {
        std::string e;
        if (dialect() == Dialect::Generic) {
            if (!silent()) return ping(timeoutMs);
            for (const int64_t t0 = qpcNow(); qpcToMs(qpcNow() - t0) < timeoutMs; sleepMs(1)) {
                std::lock_guard<std::mutex> g(m_);
                if (!connected_) return false;
                if (outbox_.empty() && wbuf_.empty()) return true;
            }
            return false;
        }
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
        for (const Out& o : outbox_)
            if (o.kind == Out::Move) {
                s.waitX += o.dx;
                s.waitY += o.dy;
            }
        s.commandWindow = cmdWindow_;
        s.rttMs = rtt_;
        s.rttMinMs = rttMin_;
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
    static constexpr double kBehindMs = 12;  // простая плата: на столько ответ может опоздать против лучшего

    struct Query {
        bool done = false, ok = false;
        std::string result, error;
    };
    struct Out {
        enum Kind { Text, Move } kind = Text;
        std::string text;
        int dx = 0, dy = 0;
        bool isQuery = false, untracked = false, sentinel = false;
        bool check = false;  // контрольный km.version(): ответ - только строка, равная version_
        int scaleAxis = -1;  // km.scale_*: ось, чтобы новое значение заменило ещё не отправленное
        int waitMs = 0;  // запрос: сколько вызывающий ждёт ответа
        std::shared_ptr<Query> q;
    };
    struct Pend {
        std::string norm;  // команда без пробелов: так сравнивается эхо
        bool isQuery = false, echoed = false;
        bool sentinel = false;  // проверочный km.version() после запроса без эха (Ferrum, Generic)
        bool check = false, own = false;  // контрольный (Generic); own - поставлен рабочим потоком, по нему меряется отставание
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
    // Дробное число в тысячных. Не strtod / printf: в программе с русской локалью у них десятичная запятая.
    static bool parseMilli(const char* s, int& milli) {
        while (*s == ' ') ++s;
        if (*s < '0' || *s > '9') return false;
        long v = 0;
        for (; *s >= '0' && *s <= '9' && v < 1000000; ++s) v = v * 10 + (*s - '0');
        v *= 1000;
        if (*s == '.') {
            ++s;
            for (int k = 100; *s >= '0' && *s <= '9'; ++s, k /= 10) v += (*s - '0') * k;
        }
        milli = static_cast<int>(v);
        return true;
    }
    static std::string milliText(int milli) {
        std::string s = std::to_string(milli / 1000), f = std::to_string(1000 + milli % 1000).substr(1);
        while (!f.empty() && f.back() == '0') f.pop_back();
        return f.empty() ? s : s + "." + f;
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
        wbuf_.clear();
        recentUntracked_.clear();
        syncing_ = silent_ = echoSeen_ = false;
        caps_ = Caps();
        ackLine_.clear();
        acksDue_ = 0;
        maxStep_ = window_ = 0;
        periodUs_ = rtt_ = rttMin_ = 0;
        nextCmdQpc_ = lastCheckQpc_ = 0;
        resetChecksLocked();
        dialect_ = Dialect::Unknown;
        version_.clear();
        ferrumVersion_.clear();
        echoTracked_ = false;
        prevEcho_ = -1;
        held_ = 0;
        buttonLocks_ = 0;
        for (auto& a : axisLock_) a[0] = a[1] = false;
        for (auto& a : scale_) a[0] = a[1] = 1000;
        releaseLost_ = 0;
        axesOn_ = buttonsOn_ = false;
        phys_ = Physical();
        output_ = OutputTotals();
        outputSeq_ = -1;
        lastEchoKind_ = LastNone;
        lastEchoText_.clear();
        lastEchoQuery_.reset();
    }

    void resetChecksLocked() {
        checkOut_ = false;
        cmdsUnconfirmed_ = cmdsSinceCheck_ = 0;
        bytesUnconfirmed_ = bytesSinceCheck_ = 0;
        cmdWindow_ = 3;
        cmdLimited_ = false;
        acksDue_ = 0;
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
        else releaseLost_ = down ? (releaseLost_ & ~bit) : (releaseLost_ | bit);
    }
    // Одна строка на ось: "km.scale_mx(0.5)", "km.scale_mx+(0.5)" или "km.scale_mx+(0.5);km.scale_mx-(1)" (эхо одно на строку).
    std::string scaleTextLocked(int a, bool pos, bool neg) const {
        const std::string n = std::string("km.scale_") + kAxis[a];
        if (pos && neg && scale_[a][0] == scale_[a][1]) return n + "(" + milliText(scale_[a][0]) + ")";
        std::string s;
        if (pos) s = n + "+(" + milliText(scale_[a][0]) + ")";
        if (neg) s += (s.empty() ? "" : ";") + n + "-(" + milliText(scale_[a][1]) + ")";
        return s;
    }
    void setScaleLocked(int a, Dir d, int milli) {
        const bool pos = d != Dir::Neg && scale_[a][0] != milli, neg = d != Dir::Pos && scale_[a][1] != milli;
        if (!pos && !neg) return;
        if (pos) scale_[a][0] = milli;
        if (neg) scale_[a][1] = milli;
        if (!connected_) return;  // уйдёт в syncFerrumLocked() после переподключения
        for (Out& o : outbox_)
            if (o.scaleAxis == a) {
                o.text = scaleTextLocked(a, true, true);
                return;
            }
        enqueueLocked(scaleTextLocked(a, pos, neg), false, nullptr, false);
        outbox_.back().scaleAxis = a;
    }
    // Ferrum: привести устройство к тому, что помнит транспорт. Состояние переживает закрытие порта, а команды, не дошедшие в
    // момент обрыва, пропали - поэтому шлётся всё целиком, включая «снято». Нажатия не повторяются (Options::replayButtons).
    void syncFerrumLocked() {
        for (int b = 0; b < 5; ++b)
            enqueueLocked(std::string("km.lock_") + kLockBtn[b] + ((buttonLocks_ >> b) & 1 ? "(1)" : "(0)"), false, nullptr, false);
        for (int a = 0; a < 3; ++a) {
            const std::string n = std::string("km.lock_") + kAxis[a];
            if (axisLock_[a][0] == axisLock_[a][1]) {
                enqueueLocked(n + (axisLock_[a][0] ? "(1)" : "(0)"), false, nullptr, false);
            } else {
                enqueueLocked(n + (axisLock_[a][0] ? "+(1)" : "+(0)"), false, nullptr, false);
                enqueueLocked(n + (axisLock_[a][1] ? "-(1)" : "-(0)"), false, nullptr, false);
            }
            enqueueLocked(scaleTextLocked(a, true, true), false, nullptr, false);
            outbox_.back().scaleAxis = a;
        }
        enqueueLocked(buttonsOn_ ? "km.buttons(1)" : "km.buttons(0)", false, nullptr, false);
        enqueueLocked(axesOn_ ? "km.axes(1)" : "km.axes(0)", false, nullptr, false);
        releaseLostLocked();
    }
    // Отпускания, которые не дошли из-за обрыва: устройство держит кнопку само, пока ему не скажут.
    void releaseLostLocked() {
        for (int b = 0; b < 5; ++b)
            if ((releaseLost_ & ~held_) & (1u << b)) enqueueLocked(std::string("km.") + kBtn[b] + "(0)", false, nullptr, false);
        releaseLost_ = 0;
    }
    void noteLostReleaseLocked(const std::string& cmd) {
        for (int b = 0; b < 5; ++b)
            if (cmd == std::string("km.") + kBtn[b] + "(0)") releaseLost_ = static_cast<uint8_t>(releaseLost_ | (1u << b));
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
        if (dialect_ != Dialect::FerrumLegacy && dialect_ != Dialect::Generic) enqueueLocked(opt_.echo ? "km.echo(1)" : "km.echo(0)", false, nullptr, true);
        const bool replayButtons = opt_.replayButtons < 0 ? dialect_ == Dialect::Makcu || dialect_ == Dialect::Generic
                                                          : opt_.replayButtons != 0;
        for (int b = 0; b < 5 && replayButtons; ++b)
            if (held_ & (1u << b)) enqueueLocked(std::string("km.") + kBtn[b] + "(1)", false, nullptr, false);
        if (dialect_ == Dialect::Ferrum) {
            syncFerrumLocked();
            if (output_.on) {  // "The serial port's output is disabled when the port is closed"
                outputSeq_ = -1;
                enqueueLocked("ferrum.output(1)", false, nullptr, false);
            }
            return;
        }
        releaseLostLocked();
        for (int b = 0; b < 5; ++b)
            if (buttonLocks_ & (1u << b)) enqueueLocked(std::string("km.lock_") + kLockBtn[b] + "(1)", false, nullptr, false);
        for (int a = 0; a < 3; ++a) {
            if (axisLock_[a][0] && axisLock_[a][1]) enqueueLocked(std::string("km.lock_") + kAxis[a] + "(1)", false, nullptr, false);
            else if (axisLock_[a][0]) enqueueLocked(std::string("km.lock_") + kAxis[a] + "+(1)", false, nullptr, false);
            else if (axisLock_[a][1]) enqueueLocked(std::string("km.lock_") + kAxis[a] + "-(1)", false, nullptr, false);
        }
        if (buttonsOn_) enqueueLocked("km.buttons(1)", false, nullptr, false);
        if (axesOn_) enqueueLocked("km.axes(1)", false, nullptr, false);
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
                if (!connected_ && !syncing_) {
                    const int64_t now = qpcNow();
                    if (now < nextReconnect) continue;
                    nextReconnect = now + msToQpc(opt_.reconnectMs);
                    std::string err;
                    lk.unlock();
                    port_->close();
                    const bool ok = port_->open(err);
                    lk.lock();
                    if (!ok) continue;
                    rx_.clear();
                    wbuf_.clear();
                    swallowSpace_ = false;
                    resetChecksLocked();
                    lastRxQpc_ = qpcNow();
                    if (dialect_ == Dialect::Generic) {  // плата могла перезапуститься: состояние - только когда она ответит
                        syncing_ = true;
                        syncAnswered_ = false;
                        syncStartQpc_ = syncPingQpc_ = lastRxQpc_;
                    } else {
                        connected_ = true;
                        ++stats_.reconnects;
                        replayStateLocked();
                    }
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
                    lastRxQpc_ = qpcNow();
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
                if (syncing_) {
                    const double since = qpcToMs(now - syncStartQpc_);
                    const bool ready = silent_ ? since >= std::min(bootWaitMs_, 2500)
                                               : syncAnswered_ && qpcToMs(now - lastRxQpc_) >= 60;  // лишние ответы уже пришли
                    if (ready) {
                        syncing_ = false;
                        connected_ = true;
                        ++stats_.reconnects;
                        replayStateLocked();
                    } else if (!silent_ && since > std::max(900, bootWaitMs_) + 1000) {
                        syncing_ = false;  // не ответила: порт закрыть и открыть заново
                        stats_.lastError = "после переподключения нет ответа на km.version()";
                        nextReconnect = now + msToQpc(opt_.reconnectMs);
                    } else if (!silent_ && !syncAnswered_ && now >= syncPingQpc_) {
                        syncPingQpc_ = now + msToQpc(300);
                        batch = "km.version()\r\n";
                    }
                    if (!syncing_ && !connected_) continue;
                }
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
                    if (p.own) checkLostLocked();
                    else if (!p.echoed || p.isQuery) ++stats_.lost;
                    failQueryLocked(p.q, "нет ответа");
                    pending_.pop_front();
                    if (dialect_ == Dialect::Generic && qpcToMs(now - lastRxQpc_) > 2500) {
                        disconnectLocked("плата не отвечает");
                        break;
                    }
                }
                if (!connected_ && !syncing_) continue;
                // отправка (не быстрее линии: сверх предела move() копит смещения в неотправленной команде)
                if (rateBps_ > 0) {
                    tokens_ = std::min(burstBytes_, tokens_ + rateBps_ * qpcToMs(now - tokensQpc_) / 1000.0);
                    tokensQpc_ = now;
                }
                const bool generic = dialect_ == Dialect::Generic;
                bool windowFull = false;
                while (!syncing_ && wbuf_.empty() && !outbox_.empty()) {
                    Out& o = outbox_.front();
                    if (generic && now < nextCmdQpc_) break;
                    const bool tracked = o.isQuery || (echoTracked_ && !o.untracked);
                    if (tracked && static_cast<int>(pending_.size()) >= opt_.maxInFlight) break;
                    int mx = o.dx, my = o.dy;
                    const int big = std::max(std::abs(mx), std::abs(my));
                    const bool split = o.kind == Out::Move && maxStep_ > 0 && big > maxStep_;
                    if (split) {  // доля пути по прямой; остаток - следующей командой
                        const int parts = (big + maxStep_ - 1) / maxStep_;
                        mx /= parts;
                        my /= parts;
                    }
                    std::string text = o.kind == Out::Move ? "km.move(" + std::to_string(mx) + "," + std::to_string(my) + ")" : o.text;
                    if (generic && !silent_ && cmdsUnconfirmed_ > 0) {
                        const bool byCmds = cmdsUnconfirmed_ >= cmdWindow_;
                        if (byCmds || bytesUnconfirmed_ + static_cast<int>(text.size()) + 2 > window_) {
                            cmdLimited_ = cmdLimited_ || byCmds;
                            windowFull = true;
                            break;
                        }
                    }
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
                        p.check = o.check;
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
                    if (generic) {
                        const int64_t period = static_cast<int64_t>(periodUs_ * static_cast<double>(msToQpc(1000)) / 1e6);
                        nextCmdQpc_ = std::max(nextCmdQpc_, now - 2 * period) + period;  // опоздал - догнать не больше 2 команд
                        ++cmdsSinceCheck_;
                        ++cmdsUnconfirmed_;
                        bytesUnconfirmed_ += static_cast<int>(text.size()) + 2;
                        bytesSinceCheck_ += static_cast<int>(text.size()) + 2;
                        if (!o.isQuery && !ackLine_.empty()) ++acksDue_;
                    }
                    if (split) {
                        ++stats_.movesSplit;
                        o.dx -= mx;
                        o.dy -= my;
                    } else {
                        outbox_.pop_front();
                    }
                }
                if (generic && connected_ && !silent_ && wbuf_.empty()) addCheckLocked(now, windowFull, batch);
            }
            if (!batch.empty()) {
                if (wbuf_.empty()) wbufQpc_ = qpcNow();
                wbuf_ += batch;
            }
            if (!wbuf_.empty()) {  // порт берёт не всё сразу, если плата не успевает читать; остаток - в следующий оборот
                const int n = port_->writeSome(wbuf_.data(), wbuf_.size());
                std::lock_guard<std::mutex> g(m_);
                if (n > 0) {
                    stats_.bytesOut += static_cast<uint64_t>(n);
                    wbuf_.erase(0, static_cast<size_t>(n));
                    wbufQpc_ = qpcNow();
                }
                if (n < 0) disconnectLocked("ошибка записи в порт");
                else if (!wbuf_.empty() && qpcToMs(qpcNow() - wbufQpc_) > 2000) disconnectLocked("порт не принимает данные 2 с");
            }
            for (auto& c : calls) c();
        }
    }

    // Generic: контрольный km.version() вслед за командами - один в полёте. На медленной линии не чаще раза в 15 мс (он сам
    // занимает её), по USB - раз в 4 мс. Пока кнопка нажата - ещё и раз в 250 мс: плата с km_core.h без байтов отпускает всё.
    void addCheckLocked(int64_t now, bool windowFull, std::string& batch) {
        if (checkOut_) return;
        const double since = qpcToMs(now - lastCheckQpc_);
        const bool slowLine = rateBps_ > 0 && rateBps_ < 100000;
        const bool due = cmdsSinceCheck_ > 0 && (windowFull || since >= (slowLine ? 15 : 4));
        const bool keep = held_ && since >= 250;
        if (!due && !keep) return;
        Pend p;
        p.norm = "km.version()";
        p.isQuery = p.check = p.own = true;
        p.sentQpc = now;
        p.deadlineQpc = now + msToQpc(std::max(1000, opt_.lostMs));
        pending_.push_back(std::move(p));
        batch += "km.version()\r\n";
        ++stats_.checks;
        if (rateBps_ > 0) tokens_ -= 14;
        checkOut_ = true;
        lastCheckQpc_ = now;
        cmdsSinceCheck_ = 0;
        bytesSinceCheck_ = 0;
    }
    // Ответ на контрольный запрос: плата разобрала всё, что было до него. Ответ шёл дольше обычного больше чем на kBehindMs -
    // у платы копится очередь: без подтверждения разрешаем меньше команд (не меньше одной). Укладывается, а нам не хватало -
    // на одну больше. Темп платы угадывать не нужно: его задают её же ответы.
    void checkAnsweredLocked(const Pend& p) {
        checkOut_ = false;
        bytesUnconfirmed_ = bytesSinceCheck_;
        cmdsUnconfirmed_ = cmdsSinceCheck_;
        acksDue_ = std::min(acksDue_, cmdsSinceCheck_);
        rtt_ = qpcToMs(qpcNow() - p.sentQpc);
        if (rttMin_ <= 0 || rtt_ < rttMin_) rttMin_ = rtt_;
        const double limit = rttMin_ + kBehindMs;
        if (rtt_ > limit) cmdWindow_ = std::max(1, std::min(cmdWindow_ - 1, static_cast<int>(cmdWindow_ * limit / rtt_)));
        else if (cmdLimited_) cmdWindow_ = std::min(64, cmdWindow_ + 1);
        cmdLimited_ = false;
    }
    void checkLostLocked() {
        checkOut_ = false;
        bytesUnconfirmed_ = bytesSinceCheck_;
        cmdsUnconfirmed_ = cmdsSinceCheck_;
        ++stats_.checksLost;
        window_ = std::max(48, window_ / 2);  // буфер приёма у платы меньше, чем думали
    }

    void disconnectLocked(const char* why) {
        if (syncing_) {
            syncing_ = false;
            stats_.lastError = why;
            return;
        }
        if (!connected_) return;
        connected_ = false;
        ++stats_.disconnects;
        stats_.lastError = why;
        for (auto& p : pending_) {
            failQueryLocked(p.q, "обрыв порта");
            noteLostReleaseLocked(p.norm);
        }
        pending_.clear();
        for (auto& o : outbox_) {
            if (o.kind == Out::Move) stats_.movesDropped += 1;
            failQueryLocked(o.q, "обрыв порта");
            noteLostReleaseLocked(o.text);
        }
        outbox_.clear();
        wbuf_.clear();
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
        if (syncing_) {  // после переподключения ждём только ответ на km.version()
            if (line == version_) syncAnswered_ = true;
            return;
        }
        // Generic: ответ на мутацию ("OK") - по одному на команду
        if (acksDue_ > 0 && line == ackLine_) {
            --acksDue_;
            ++stats_.acks;
            return;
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
                    if (pending_[j].own) checkLostLocked();
                    failQueryLocked(pending_[j].q, "эхо потеряно");
                    pending_.erase(pending_.begin() + static_cast<long>(j));
                    --i;
                } else if (pending_[j].isQuery) {
                    ++stats_.queryNoResult;
                    if (pending_[j].own) checkLostLocked();
                    failQueryLocked(pending_[j].q, "нет результата (команда не поддерживается?)");
                    pending_.erase(pending_.begin() + static_cast<long>(j));
                    --i;
                } else {
                    ++j;
                }
            }
            Pend& m = pending_[i];
            echoSeen_ = true;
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
            if (dialect_ == Dialect::Generic && !p.check && !p.sentinel && !p.echoed && line == version_ && p.norm != "km.version()") {
                // пришёл ответ контрольного или проверочного, стоящего за этим запросом: своего результата у него нет
                ++stats_.queryNoResult;
                failQueryLocked(p.q, "нет результата (команда не поддерживается?)");
                pending_.erase(pending_.begin() + static_cast<long>(i));
                --i;
                continue;
            }
            if (p.check || (p.sentinel && dialect_ == Dialect::Generic)) {
                // простая плата печатает и своё (отладка): контрольный запрос закрывает только точный ответ
                if (line != version_) break;
                if (p.own) checkAnsweredLocked(p);
                if (p.q) resolveQueryLocked(p.q, line);
                pending_.erase(pending_.begin() + static_cast<long>(i));
                lastEchoKind_ = LastNone;
                return;
            }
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
    int scale_[3][2] = {{1000, 1000}, {1000, 1000}, {1000, 1000}};  // Ferrum: масштаб руки в тысячных, [ось][+, -]
    uint8_t releaseLost_ = 0;  // кнопки, отпускание которых не дошло (обрыв) - отправить после переподключения
    bool axesOn_ = false, buttonsOn_ = false;
    Physical phys_;
    OutputTotals output_;
    int outputSeq_ = -1;
    std::string wbuf_;  // отдано порту не полностью
    int64_t wbufQpc_ = 0, lastRxQpc_ = 0;

    // простая плата (Generic)
    Caps caps_;
    bool silent_ = false, echoSeen_ = false;
    std::string ackLine_;  // чем плата отвечает на мутацию (пусто - молчит)
    int acksDue_ = 0;
    int maxStep_ = 0, window_ = 0, bootWaitMs_ = 0;
    double periodUs_ = 0, rtt_ = 0, rttMin_ = 0;
    int64_t nextCmdQpc_ = 0, lastCheckQpc_ = 0;
    bool checkOut_ = false;
    int cmdsSinceCheck_ = 0, bytesUnconfirmed_ = 0, bytesSinceCheck_ = 0;
    int cmdsUnconfirmed_ = 0, cmdWindow_ = 3;
    bool cmdLimited_ = false;
    bool syncing_ = false, syncAnswered_ = false;  // порт открыт снова, ждём ответа платы
    int64_t syncStartQpc_ = 0, syncPingQpc_ = 0;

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

}  // namespace km_ref
