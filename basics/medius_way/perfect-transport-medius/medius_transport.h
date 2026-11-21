// Эталон транспорта мыши для платы MAKCU на прошивке medius (сторонняя прошивка, НЕ MAKCU), ревизия 1.
//
// Однофайловая обёртка C++17 над официальной библиотекой medius (C ABI, `medius_capi.dll` + `medius.h`).
// Протокол, кадры, CRC, переподключение и возврат состояния после сбоя делает библиотека; эталон задаёт
// проверенный набор функций и умолчания, как у эталонов MAKCU (move, кнопки, блокировки, чувствительность руки,
// чтение руки), и возвращает плату в исходное состояние в close().
//
// Что проверено на плате (medius v3.5.0, 2026-11-21, стенд basics/medius_way/medius_stress.cpp - тот же путь вызовов):
//   - move 1000/с 70 мин (30 из них с рукой) без единой ошибки, потерь отчётов по STATS платы 0;
//   - масштаб руки: 75 / 50 / 25 / 10 / 0 % дали 75.0 / 50.0 / 25.0 / 10.0 / 0.0 %, и под инжектом;
//   - поток руки (CATCH) сходится с Windows до отсчёта; задержка инжекта до Windows 5.0 мс при Render De-spiked.
// Сам этот заголовок на плате проверен только example_medius --check (см. README рядом).
//
// Подключение: #include "medius_transport.h" (рядом должен лежать medius.h или путь к нему через -I),
// линковка с medius_capi.dll (MinGW: передать .dll как вход линкеру; MSVC: medius_capi.dll.lib).
// Порт эксклюзивный: веб-дашборд medius, пока подключён, держит COM-порт (Disconnect в дашборде).
#pragma once

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#ifdef interface
#undef interface  // windows.h (combaseapi) делает interface макросом, а в medius.h это имя поля
#endif
#include "medius.h"

namespace medius_ref {

// Кнопки мыши (номера совпадают с MEDIUS_BUTTON_*).
enum class Button : uint8_t { Left = 0, Right = 1, Middle = 2, Side1 = 3, Side2 = 4 };
inline constexpr uint8_t buttonBit(Button b) { return static_cast<uint8_t>(1u << static_cast<uint8_t>(b)); }

enum class Axis : uint8_t { X = MEDIUS_LOCK_TARGET_KIND_X, Y = MEDIUS_LOCK_TARGET_KIND_Y };

// Направление, к которому относится масштаб руки.
//   Both     - оба знака оси (и сбрасывает With/Against этой оси на 100);
//   Positive - вправо (X) / вниз (Y); Negative - влево / вверх;
//   With     - часть руки по направлению последнего инжекта; Against - против него. Работают, пока у платы живо
//              направление инжекта (Bearing, по умолчанию 20 мс после последнего move, по осям).
// Абсолютный и относительный масштаб перемножаются (Negative 50 x Against 40 = 20 %).
enum class Dir : uint8_t {
    Both = MEDIUS_DIRECTION_BOTH,
    Positive = MEDIUS_DIRECTION_POSITIVE,
    Negative = MEDIUS_DIRECTION_NEGATIVE,
    With = MEDIUS_DIRECTION_WITH,
    Against = MEDIUS_DIRECTION_AGAINST,
};

inline const char* statusName(MediusStatus s) {
    switch (s) {
    case MEDIUS_STATUS_OK: return "OK";
    case MEDIUS_STATUS_ERR_IO: return "ERR_IO";
    case MEDIUS_STATUS_ERR_NOT_FOUND: return "ERR_NOT_FOUND";
    case MEDIUS_STATUS_ERR_NO_REPLY: return "ERR_NO_REPLY";
    case MEDIUS_STATUS_ERR_BAD_PROTO_VER: return "ERR_BAD_PROTO_VER (библиотека и прошивка разных версий протокола)";
    case MEDIUS_STATUS_ERR_QUERY_TIMEOUT: return "ERR_QUERY_TIMEOUT";
    case MEDIUS_STATUS_ERR_DISCONNECTED: return "ERR_DISCONNECTED";
    case MEDIUS_STATUS_ERR_INVALID_ARG: return "ERR_INVALID_ARG";
    case MEDIUS_STATUS_ERR_RELATIVE_DIRECTION: return "ERR_RELATIVE_DIRECTION";
    case MEDIUS_STATUS_ERR_LOCK_SCALE_RANGE: return "ERR_LOCK_SCALE_RANGE";
    case MEDIUS_STATUS_ERR_PORT_BUSY: return "ERR_PORT_BUSY";
    default: return "ERR_?";
    }
}

class Transport {
public:
    // Движение настоящей мыши из потока CATCH: до масштаба и до блокировок (под полной блокировкой рука тоже видна),
    // без инжекта. Сумма с open() / resetPhysical().
    struct Physical {
        int64_t x = 0, y = 0;        // сумма отсчётов (X вправо, Y вниз)
        int64_t wheel = 0;
        uint64_t samples = 0;        // событий (отчётов мыши с движением)
        int64_t lastQpc = 0;         // QueryPerformanceCounter приёма последнего события
        bool live = false;           // поток включён и библиотека считает его живым
        uint64_t dropped = 0;        // событий потеряно в очереди библиотеки (потребитель не успевал)
    };

    struct Stats {
        uint64_t moves = 0;          // принятых move() (кадр ушёл)
        uint64_t moveErrors = 0;     // move() с ошибкой библиотеки (обрыв и т.п.)
        int64_t sentX = 0, sentY = 0;
        double maxCallUs = 0.0;      // самый долгий вызов move()
        uint64_t stopCalls = 0;
        uint8_t buttonsHeld = 0;     // инжектированные кнопки, которые держим
        uint8_t physButtons = 0;     // физические кнопки (поток CATCH)
        uint64_t physButtonEvents = 0;
        uint64_t scaleCommands = 0;
        MediusStatus lastError = MEDIUS_STATUS_OK;
        // Счётчики библиотеки (кадры по COM, переподключения, перезапуски чипа платы).
        uint64_t framesTx = 0, framesRx = 0, crcDrops = 0, reconnects = 0, restarts = 0;
    };

    Transport() = default;
    ~Transport() { close(); }
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    // port: "COM5" или пусто - первая плата medius. Блокирует на время рукопожатия (доли секунды).
    bool open(const std::string& port, std::string& error) {
        close();
        MediusDevice* d = nullptr;
        const MediusStatus s = port.empty() ? medius_device_find(&d) : medius_device_open(port.c_str(), &d);
        if (s != MEDIUS_STATUS_OK || !d) {
            error = std::string("плата medius не открылась: ") + statusName(s) +
                    (s == MEDIUS_STATUS_ERR_NOT_FOUND ? " (нет платы medius или порт занят: дашборд в браузере - Disconnect)" : "");
            return false;
        }
        dev_ = d;
        MediusVersion v{};
        if (medius_device_query_version(dev_, &v) == MEDIUS_STATUS_OK) {
            char b[160];
            std::snprintf(b, sizeof(b), "medius fw %u.%u.%u proto %u, %s, библиотека %s", v.fw_major, v.fw_minor, v.fw_patch, v.proto_ver,
                v.name, medius_version_string());
            info_ = b;
        } else {
            info_ = std::string("medius, версия не прочитана; библиотека ") + medius_version_string();
        }
        medius_device_counters(dev_, &c0_);
        return true;
    }

    // Возвращает плату как было: отпускает инжектированные кнопки, масштаб и блокировки осей на 100 %, снимает блокировки
    // кнопок, закрывает поток
    // руки, RESET (обычный пропуск), закрывает порт. Если программа упала, плата сама вернётся в пропуск через 1 с
    // тишины на COM (свойство medius).
    void close() {
        stopPhysical();
        if (!dev_) return;
        for (uint8_t b = 0; b < 5; ++b) {
            if (held_ & (1u << b)) medius_device_soft_release(dev_, medius_usage_button(b));
        }
        held_ = 0;
        if (scaled_) {
            medius_device_unlock(dev_, medius_lock_target_axis(MEDIUS_LOCK_TARGET_KIND_X), MEDIUS_DIRECTION_BOTH);
            medius_device_unlock(dev_, medius_lock_target_axis(MEDIUS_LOCK_TARGET_KIND_Y), MEDIUS_DIRECTION_BOTH);
            scaled_ = false;
        }
        for (uint8_t b = 0; b < 5; ++b) {
            if (lockedButtons_ & (1u << b)) {
                medius_device_unlock(dev_, medius_lock_target_usage(medius_usage_button(b)), MEDIUS_DIRECTION_BOTH);
            }
        }
        lockedButtons_ = 0;
        medius_device_reset(dev_);
        medius_device_free(dev_);
        dev_ = nullptr;
    }

    bool isOpen() const { return dev_ != nullptr; }
    const std::string& info() const { return info_; }
    // Сырой хэндл библиотеки: для того, чего в эталоне нет (настройки Options, CATCH трафика и т.д.).
    MediusDevice* handle() const { return dev_; }

    // ---- движение ------------------------------------------------------------------------
    // Относительный сдвиг. Возвращает сразу, как кадр ушёл в порт (ответа плата не шлёт). Рабочий темп - раз в 1 мс:
    // при темпе ниже частоты мыши плата растягивает каждую команду на её интервал (Spread), при 1 кГц команда целиком
    // ложится в один отчёт. Обычный move идёт через рендерер платы (Render, по умолчанию De-spiked).
    // Замер 2026-11-21 (controls_medius --tail, De-spiked, Spread 100 %, без руки): задержка до Windows ~4.75 мс,
    // хвост после последнего move 8-10 мс (медиана 8.15), путь точный.
    // setImmediate(true) - мимо рендерера и riding, на ближайший отчёт мыши: задержка ~0.5 мс, хвост ~1.2 мс (макс. 1.8),
    // путь точный, сообщений Raw Input ровно столько, сколько move; но без выученной текстуры движения.
    bool move(int32_t dx, int32_t dy) {
        if (!dev_) return false;
        // Поле MOVE 16 бит: больший сдвиг режем на части (в работе при 1 кГц не бывает).
        while (dx || dy) {
            const int16_t sx = static_cast<int16_t>(dx > 32767 ? 32767 : dx < -32767 ? -32767 : dx);
            const int16_t sy = static_cast<int16_t>(dy > 32767 ? 32767 : dy < -32767 ? -32767 : dy);
            LARGE_INTEGER a, z;
            QueryPerformanceCounter(&a);
            const MediusStatus s = immediate_ ? medius_device_move_rel_now(dev_, sx, sy) : medius_device_move_rel(dev_, sx, sy);
            QueryPerformanceCounter(&z);
            const double us = static_cast<double>(z.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(qpcFreq());
            std::lock_guard<std::mutex> g(m_);
            if (us > st_.maxCallUs) st_.maxCallUs = us;
            if (s != MEDIUS_STATUS_OK) {
                ++st_.moveErrors;
                st_.lastError = s;
                return false;
            }
            ++st_.moves;
            st_.sentX += sx;
            st_.sentY += sy;
            dx -= sx;
            dy -= sy;
        }
        return true;
    }
    void setImmediate(bool on) { immediate_ = on; }

    // Мгновенная остановка инжекта: плата выбрасывает недоставленное движение (DISCARD). Библиотека описывает его как
    // сброс движения, удержанного для Movement riding, но замер 2026-11-21 (riding выключен, Render De-spiked,
    // controls_medius --tail) показал больше: выбрасывается и то, что ждёт в рендерере. Хвост после move + stopMovement
    // 0.45 мс (макс. 1.4) вместо 8-10 мс, цена - последние ~5 мс движения не доходят (при круге 2.5 отсчёта/мс это
    // ~12 отсчётов). Звать, когда нужно встать сразу, а не когда важен точный путь. С setImmediate(true) не мерян.
    bool stopMovement() {
        if (!dev_) return false;
        std::lock_guard<std::mutex> g(m_);
        ++st_.stopCalls;
        return medius_device_discard_motion(dev_) == MEDIUS_STATUS_OK;
    }

    // ---- кнопки --------------------------------------------------------------------------
    // Нажатие инжектом. Отпускание мягкое: снимает только инжектированное нажатие, физическое удержание остаётся.
    // Библиотека сама держит нажатие дольше 1 с тишины (keepalive) и повторяет его после переподключения.
    bool press(Button b) { return setButton(b, true); }
    bool release(Button b) { return setButton(b, false); }
    bool setButton(Button b, bool down) {
        if (!dev_) return false;
        const MediusUsage u = medius_usage_button(static_cast<uint8_t>(b));
        const MediusStatus s = down ? medius_device_press(dev_, u) : medius_device_soft_release(dev_, u);
        std::lock_guard<std::mutex> g(m_);
        if (s != MEDIUS_STATUS_OK) {
            st_.lastError = s;
            return false;
        }
        held_ = down ? static_cast<uint8_t>(held_ | buttonBit(b)) : static_cast<uint8_t>(held_ & ~buttonBit(b));
        return true;
    }
    void releaseAllButtons() {
        for (uint8_t b = 0; b < 5; ++b) {
            if (held_ & (1u << b)) release(static_cast<Button>(b));
        }
    }

    // ---- рука: блокировки и масштаб -------------------------------------------------------
    // Доля движения настоящей мыши на оси и направлении, -255..255 % (0 - блок, 100 - как есть, >100 - усиление,
    // <0 - разворот). Инжект не трогается. Плата переносит дробный остаток между отчётами: доля точная, без ступеней.
    bool setScale(Axis a, Dir d, int percent) {
        if (!dev_) return false;
        if (percent < MEDIUS_LOCK_SCALE_MIN) percent = MEDIUS_LOCK_SCALE_MIN;
        if (percent > MEDIUS_LOCK_SCALE_MAX) percent = MEDIUS_LOCK_SCALE_MAX;
        const MediusStatus s =
            medius_device_scale(dev_, medius_lock_target_axis(static_cast<uint8_t>(a)), static_cast<uint8_t>(d), static_cast<int16_t>(percent));
        std::lock_guard<std::mutex> g(m_);
        ++st_.scaleCommands;
        if (s != MEDIUS_STATUS_OK) {
            st_.lastError = s;
            return false;
        }
        if (percent != 100) scaled_ = true;
        return true;
    }
    // Чувствительность руки на обеих осях (как у эталонов MAKCU): 0..255 %.
    bool setSensitivity(int percent) { return setScale(Axis::X, Dir::Both, percent) && setScale(Axis::Y, Dir::Both, percent); }
    // Доля руки против инжекта / по инжекту на обеих осях. Без инжекта (Bearing не жив) ничего не делают.
    bool setAgainstScale(int percent) { return setScale(Axis::X, Dir::Against, percent) && setScale(Axis::Y, Dir::Against, percent); }
    bool setWithScale(int percent) { return setScale(Axis::X, Dir::With, percent) && setScale(Axis::Y, Dir::With, percent); }
    // Блокировка руки на оси/направлении: масштаб 0. Инжект проходит.
    bool setLock(Axis a, Dir d, bool locked) { return setScale(a, d, locked ? 0 : 100); }
    // Блокировка физической кнопки: нажатия настоящей мыши не доходят до Windows (поток CATCH их видит), инжект
    // кнопки проходит.
    bool setButtonLock(Button b, bool locked) {
        if (!dev_) return false;
        const MediusLockTarget t = medius_lock_target_usage(medius_usage_button(static_cast<uint8_t>(b)));
        const MediusStatus s = locked ? medius_device_lock(dev_, t, MEDIUS_DIRECTION_BOTH) : medius_device_unlock(dev_, t, MEDIUS_DIRECTION_BOTH);
        std::lock_guard<std::mutex> g(m_);
        if (s != MEDIUS_STATUS_OK) {
            st_.lastError = s;
            return false;
        }
        lockedButtons_ = locked ? static_cast<uint8_t>(lockedButtons_ | buttonBit(b)) : static_cast<uint8_t>(lockedButtons_ & ~buttonBit(b));
        return true;
    }
    // Всё на 100 % (обе оси, все направления, включая With/Against) и все кнопки разблокированы.
    bool unlockAll() {
        if (!dev_) return false;
        bool ok = medius_device_unlock(dev_, medius_lock_target_axis(MEDIUS_LOCK_TARGET_KIND_X), MEDIUS_DIRECTION_BOTH) == MEDIUS_STATUS_OK &&
                  medius_device_unlock(dev_, medius_lock_target_axis(MEDIUS_LOCK_TARGET_KIND_Y), MEDIUS_DIRECTION_BOTH) == MEDIUS_STATUS_OK;
        if (ok) scaled_ = false;
        for (uint8_t b = 0; b < 5; ++b) {
            if (lockedButtons_ & (1u << b)) ok = setButtonLock(static_cast<Button>(b), false) && ok;
        }
        return ok;
    }

    // ---- чтение руки (поток CATCH) ---------------------------------------------------------
    // Включить поток движения и кнопок настоящей мыши. onMove (необязательно) зовётся из потока приёма на каждое
    // событие: dx, dy, QPC приёма; держать короткой.
    bool startPhysical(std::function<void(int dx, int dy, int64_t qpc)> onMove = nullptr) {
        if (!dev_ || stream_) return stream_ != nullptr;
        MediusCatchFilter f[2] = {medius_catch_filter_watch_axes(), medius_catch_filter_watch_class(MEDIUS_CLASS_BUTTON)};
        MediusEventStream* s = nullptr;
        const MediusStatus r = medius_device_catch_events(dev_, f, 2, &s);
        if (r != MEDIUS_STATUS_OK || !s) {
            std::lock_guard<std::mutex> g(m_);
            st_.lastError = r;
            return false;
        }
        onMove_ = std::move(onMove);
        stream_ = s;
        stopStream_ = false;
        th_ = std::thread([this] { physLoop(); });
        return true;
    }
    void stopPhysical() {
        if (!stream_) return;
        stopStream_ = true;
        medius_event_stream_close(stream_);
        if (th_.joinable()) th_.join();
        medius_event_stream_free(stream_);
        stream_ = nullptr;
    }
    Physical physical() const {
        std::lock_guard<std::mutex> g(m_);
        Physical p = phys_;
        p.live = stream_ && medius_event_stream_is_connected(stream_);
        p.dropped = stream_ ? medius_event_stream_dropped(stream_) : 0;
        return p;
    }
    void resetPhysical() {
        std::lock_guard<std::mutex> g(m_);
        const int64_t q = phys_.lastQpc;
        phys_ = Physical{};
        phys_.lastQpc = q;
    }
    // Маска физических кнопок (bit0 левая ... bit4 side2) по потоку CATCH; 0, пока поток не включён.
    uint8_t physicalButtons() const {
        std::lock_guard<std::mutex> g(m_);
        return st_.physButtons;
    }

    // ---- состояние ------------------------------------------------------------------------
    // Запросы к плате (блокируют на ответ, ~0.15-0.4 мс по замеру; при обрыве - до тайм-аута библиотеки).
    bool health(MediusHealth& h) const { return dev_ && medius_device_query_health(dev_, &h) == MEDIUS_STATUS_OK; }
    bool boardStats(MediusStats& s) const { return dev_ && medius_device_query_stats(dev_, &s) == MEDIUS_STATUS_OK; }
    // Видит ли плата мышь и жива ли связь её чипов (одним запросом).
    bool mouseAttached() const {
        MediusHealth h{};
        return health(h) && h.mouse_attached && h.link_up;
    }
    Stats stats() const {
        Stats s;
        {
            std::lock_guard<std::mutex> g(m_);
            s = st_;
            s.buttonsHeld = held_;
        }
        MediusCountersSnapshot c{};
        if (dev_ && medius_device_counters(dev_, &c) == MEDIUS_STATUS_OK) {
            s.framesTx = c.frames_tx - c0_.frames_tx;
            s.framesRx = c.frames_rx - c0_.frames_rx;
            s.crcDrops = c.crc_drops - c0_.crc_drops;
            s.reconnects = c.reconnects - c0_.reconnects;
            s.restarts = c.restarts - c0_.restarts;
        }
        return s;
    }

private:
    static int64_t qpcFreq() {
        static const int64_t f = [] {
            LARGE_INTEGER v;
            QueryPerformanceFrequency(&v);
            return static_cast<int64_t>(v.QuadPart);
        }();
        return f;
    }

    void physLoop() {
        MediusCatchEvent e{};
        while (!stopStream_.load()) {
            if (!medius_event_stream_recv_timeout(stream_, 100, &e)) continue;
            LARGE_INTEGER q;
            QueryPerformanceCounter(&q);
            if (e.kind == MEDIUS_CATCH_EVENT_KIND_MOTION) {
                {
                    std::lock_guard<std::mutex> g(m_);
                    phys_.x += e.data.motion.dx;
                    phys_.y += e.data.motion.dy;
                    phys_.wheel += e.data.motion.dz;
                    ++phys_.samples;
                    phys_.lastQpc = q.QuadPart;
                }
                if (onMove_) onMove_(e.data.motion.dx, e.data.motion.dy, q.QuadPart);
            } else if (e.kind == MEDIUS_CATCH_EVENT_KIND_USAGES && e.data.usages.class_ == MEDIUS_CLASS_BUTTON) {
                // Снимок удерживаемых кнопок после фронта.
                uint8_t mask = 0;
                for (uint16_t i = 0; i < e.data.usages.n && i < MEDIUS_MAX_USAGES; ++i) {
                    const uint16_t id = e.data.usages.usages[i].id;
                    if (id < 8) mask = static_cast<uint8_t>(mask | (1u << id));
                }
                std::lock_guard<std::mutex> g(m_);
                st_.physButtons = mask;
                ++st_.physButtonEvents;
            }
        }
    }

    MediusDevice* dev_ = nullptr;
    std::string info_;
    MediusCountersSnapshot c0_{};
    bool immediate_ = false;
    uint8_t held_ = 0;
    uint8_t lockedButtons_ = 0;
    bool scaled_ = false;
    mutable std::mutex m_;
    Stats st_;
    Physical phys_;
    MediusEventStream* stream_ = nullptr;
    std::atomic<bool> stopStream_{false};
    std::thread th_;
    std::function<void(int, int, int64_t)> onMove_;
};

}  // namespace medius_ref
