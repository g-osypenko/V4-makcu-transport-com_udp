// Эталон транспорта ГЕЙМПАДА для платы MAKCU на прошивке medius (сторонняя прошивка, НЕ MAKCU), ревизия 1 (2026-12-28).
//
// Однофайловая обёртка C++17 над официальной библиотекой medius 3.6.0 (C ABI 13, протокол 12): `medius.h` и
// `medius_capi.dll` лежат рядом. Протокол, CRC, поддержание связи, переподключение и повтор состояния делает библиотека.
// Эталон добавляет: проверку версии ABI, tap() с точным отпусканием, сторож зависшего вызывающего (setStickTimeoutMs),
// отказ на кнопку, которой у геймпада нет, руку (стики, триггеры, кнопки), модель "что получит Windows" (output()),
// отпускание с проверкой по плате и возврат всего, что менял, в close().
//
// ГЛАВНОЕ ПРАВИЛО medius (не как у MAKCU): значение стика и триггера ПРИБАВЛЯЕТСЯ К РУКЕ и держится до следующей команды.
// (0, 0) = отдать стик руке, а не "центр". Полная замена руки: setStickScale(stick, Dir::Both, 0) и setStick().
// Координаты: +x вправо, +y ВНИЗ (как у эталона MAKCU; у XInput вверх). Полный стик ±32768, полный триггер 65535.
//
// Отдельного рабочего темпа у транспорта нет: каждый вызов - одна команда плате, шлёт вызывающий поток. Проверенный
// темп - 1000 команд/с (замеры ../pad_native/README.md). Что проверено именно этим заголовком - README рядом.
//
// Порт эксклюзивный: дашборд medius в браузере держит COM-порт (Disconnect в дашборде).
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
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

namespace medius_pad {

enum class Stick : uint8_t { Left = MEDIUS_PAD_STICK_LEFT, Right = MEDIUS_PAD_STICK_RIGHT };
enum class Trigger : uint8_t { Left = MEDIUS_PAD_TRIGGER_LEFT, Right = MEDIUS_PAD_TRIGGER_RIGHT };
// Оси в порядке платы; этим же порядком идут массивы State::axis.
enum class Axis : uint8_t { LeftX = 0, LeftY = 1, RightX = 2, RightY = 3, LeftTrigger = 4, RightTrigger = 5 };
// Имена по раскладке Xbox. Есть ли кнопка у подключённого геймпада - hasButton(). Guide в Windows открывает Game Bar.
enum class Button : uint8_t {
    A = 0, B = 1, X = 2, Y = 3, Back = 4, Guide = 5, Start = 6, LeftStick = 7, RightStick = 8, LeftShoulder = 9,
    RightShoulder = 10, Up = 11, Down = 12, Left = 13, Right = 14, Misc1 = 15, RightPaddle1 = 16, LeftPaddle1 = 17,
    RightPaddle2 = 18, LeftPaddle2 = 19, Touchpad = 20,
};
inline constexpr uint64_t bit(Button b) { return 1ull << static_cast<uint8_t>(b); }

// К какой части руки относится масштаб. With / Against - по направлению инжекта и против него: действуют, пока значение
// инжекта на оси не 0, и ещё окно Bearing после (умолчание платы 20 мс). Both заодно сбрасывает With / Against на 100.
enum class Dir : uint8_t {
    Both = MEDIUS_DIRECTION_BOTH, Positive = MEDIUS_DIRECTION_POSITIVE, Negative = MEDIUS_DIRECTION_NEGATIVE,
    With = MEDIUS_DIRECTION_WITH, Against = MEDIUS_DIRECTION_AGAINST,
};

// Now - значение целиком в ближайшем отчёте (~1.1 мс до Windows). Spread - плата сама ведёт стик к новому значению за
// интервал команд: ровнее при 125-250 командах/с, но позже на этот интервал (замер: медиана 16 мс при команде раз в 12 мс).
enum class Timing : uint8_t { Now, Spread };

struct State {
    std::array<int, 6> axis{};  // по Axis: стики -32768..32767, триггеры 0..65535
    uint64_t buttons = 0;       // бит = номер Button
    int x(Stick s) const { return axis[s == Stick::Left ? 0 : 2]; }
    int y(Stick s) const { return axis[s == Stick::Left ? 1 : 3]; }
    int trigger(Trigger t) const { return axis[t == Trigger::Left ? 4 : 5]; }
    bool down(Button b) const { return (buttons & bit(b)) != 0; }
};

// ---- модель платы: рука + масштаб + инжект -> что получит Windows ------------------------------------------------
// Правила - документация medius (LOCK, Bearing). Значения, а не дельты: дробный остаток не копится.
// Точна для Timing::Now; при Spread плата шлёт промежуточные точки, которых модель не знает.
class PadModel {
public:
    struct Scale { int pos = 100, neg = 100, with = 100, against = 100; };
    std::array<Scale, 6> scale{};
    std::array<int, 6> injected{};
    uint64_t pressed = 0;     // нажато программой
    uint64_t locked = 0;      // кнопки руки, которые плата не пропускает
    int windowMs = 20;
    bool vector = false;      // Bearing Vector: масштаб With / Against - на составляющую вдоль инжекта

    void inject(int a, int v, int64_t nowUs) {
        const size_t i = static_cast<size_t>(a);
        if (v) last_[i] = v;
        else if (injected[i]) until_[i] = nowUs + int64_t(windowMs) * 1000;  // направление живёт ещё одно окно
        injected[i] = v;
    }
    void setScale(int a, Dir d, int pct) {
        Scale& s = scale[static_cast<size_t>(a)];
        switch (d) {
        case Dir::Both: s = Scale{pct, pct, 100, 100}; break;
        case Dir::Positive: s.pos = pct; break;
        case Dir::Negative: s.neg = pct; break;
        case Dir::With: s.with = pct; break;
        case Dir::Against: s.against = pct; break;
        }
    }
    void clearBearing() { until_.fill(0); }

    State output(const State& hand, int64_t nowUs) const {
        State o;
        std::array<int, 6> h = hand.axis;
        std::array<int, 6> b{};
        for (size_t i = 0; i < 6; ++i) b[i] = bearing(i, nowUs);
        if (vector) {
            for (size_t i = 0; i < 4; i += 2) {  // пара осей стика проецируется на вектор инжекта
                if (!b[i] && !b[i + 1]) continue;
                const double bx = b[i], by = b[i + 1], dot = h[i] * bx + h[i + 1] * by, bb = bx * bx + by * by;
                const int rel = dot >= 0 ? std::min(scale[i].with, scale[i + 1].with) : std::min(scale[i].against, scale[i + 1].against);
                const double k = dot / bb * (rel / 100.0 - 1.0);
                h[i] = static_cast<int>(h[i] + k * bx);
                h[i + 1] = static_cast<int>(h[i + 1] + k * by);
                b[i] = b[i + 1] = 0;  // относительная часть уже учтена
            }
        }
        for (size_t i = 0; i < 6; ++i) {
            const Scale& s = scale[i];
            int64_t k = h[i] >= 0 ? s.pos : s.neg;
            const int rel = !b[i] ? 100 : ((h[i] >= 0) == (b[i] > 0) ? s.with : s.against);
            const int weighed = clampAxis(i, int64_t(h[i]) * k * rel / 10000);
            o.axis[i] = clampAxis(i, int64_t(weighed) + injected[i]);
        }
        o.buttons = (hand.buttons & ~locked) | pressed;
        return o;
    }

private:
    int bearing(size_t i, int64_t nowUs) const {
        if (windowMs <= 0) return 0;
        return injected[i] ? injected[i] : (nowUs < until_[i] ? last_[i] : 0);
    }
    static int clampAxis(size_t i, int64_t v) {
        return static_cast<int>(i < 4 ? std::clamp<int64_t>(v, -32768, 32767) : std::clamp<int64_t>(v, 0, 65535));
    }
    std::array<int, 6> last_{};
    std::array<int64_t, 6> until_{};
};

class Transport {
public:
    struct Hand : State {
        uint64_t events = 0;       // событий от платы (плата шлёт только изменения: рука стоит - событий нет)
        double ageMs = -1;         // сколько прошло с последнего события; -1 - не было ни одного
        uint32_t boardUs = 0;      // время отчёта по часам платы, мкс (сворачивается раз в ~71.6 мин)
        bool live = false;         // поток открыт, связь есть, геймпад на плате
        uint64_t dropped = 0;      // событий потеряно в очереди библиотеки (callback слишком долгий)
        uint16_t rumbleLow = 0, rumbleHigh = 0;  // что ПК (игра) просит у моторов
    };
    struct Stats {
        uint64_t commands = 0, errors = 0;
        uint64_t rejected = 0;     // кнопка / ось / мотор, которых у геймпада нет
        uint64_t stickTimeouts = 0;
        uint64_t padLosses = 0;    // геймпад пропадал с платы
        uint64_t linkLosses = 0;   // плата переставала отвечать
        double maxCallUs = 0;
        MediusStatus lastError = MEDIUS_STATUS_OK;
        std::string lastErrorText;
        uint64_t framesTx = 0, framesRx = 0, crcDrops = 0, reconnects = 0, restarts = 0;  // счётчики библиотеки
    };
    // Рука и то, что из неё с инжектом получит Windows. Зовётся из потока приёма на каждое событие: держать короткой.
    // Команды транспорта из неё звать можно, close() - нельзя.
    using HandCallback = std::function<void(const State& hand, const State& output)>;

    Transport() = default;
    ~Transport() { close(); }
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    void setHandCallback(HandCallback f) { cb_ = std::move(f); }  // до open()

    // port: "COM5" или пусто - первая плата medius с геймпадом (нет такой - первая плата medius).
    bool open(const std::string& port, std::string& error) {
        close();
        if (!abiOk(error)) return false;
        MediusDevice* d = nullptr;
        MediusStatus s;
        if (!port.empty()) s = medius_device_open(port.c_str(), &d);
        else {
            s = medius_device_find_pad_box(&d);
            if (s == MEDIUS_STATUS_ERR_NOT_FOUND) s = medius_device_find(&d);
        }
        if (s != MEDIUS_STATUS_OK || !d) {
            error = "плата medius не открылась: " + lastText(s) + " (порт занят дашбордом или другой программой? USB2 подключён?)";
            return false;
        }
        return start(d, true, error);
    }
    // Работать на уже открытом устройстве (мышь и геймпад на одном порте). takeOwnership = false: хэндл остаётся
    // вызывающему, close() снимает только своё и RESET не шлёт. Закрывать геймпад раньше мыши: RESET мыши снимет и его.
    bool attach(MediusDevice* d, std::string& error, bool takeOwnership = false) {
        close();
        if (!d) { error = "attach: нет устройства"; return false; }
        if (!abiOk(error)) return false;
        return start(takeOwnership ? d : medius_device_clone(d), takeOwnership, error);
    }

    // Отпускает инжект, возвращает масштабы, блокировки и Bearing, закрывает порт. false - плата не подтвердила отпускание
    // (связи нет): без связи она сама отпускает всё через 1 с тишины.
    bool close() {
        if (!dev_) return true;
        stop_ = true;
        SetEvent(wake_);
        if (timer_.joinable()) timer_.join();
        if (monitor_.joinable()) monitor_.join();
        medius_event_stream_close(stream_);  // раньше отпускания: иначе callback руки может снова отклонить стик
        if (rx_.joinable()) rx_.join();
        bool ok = releaseAll();
        ok = unlockAll() && ok;
        if (bearingSaved_) {
            medius_device_set_bearing(dev_, savedBearing_.window_ms, static_cast<uint8_t>(savedBearing_.mode));
            bearingSaved_ = false;
        }
        medius_event_stream_free(stream_);
        stream_ = nullptr;
        if (owned_) medius_device_reset(dev_);
        medius_device_free(dev_);
        dev_ = nullptr;
        CloseHandle(wake_);
        wake_ = nullptr;
        return ok;
    }

    bool isOpen() const { return dev_ != nullptr; }
    bool connected() const { return connected_; }     // плата отвечает (проверка раз в 250 мс)
    bool padPresent() const { return padPresent_; }   // геймпад на плате и клонирован (на донгле - ещё и включён)
    const std::string& info() const { return info_; }
    MediusDevice* handle() const { return dev_; }     // чего нет в эталоне: гироскоп, тачпад, CLIP, TRANSFORM
    MediusPadCaps caps() const { std::lock_guard<std::mutex> g(mm_); return caps_; }
    bool hasButton(Button b) const { return (caps().buttons & bit(b)) != 0; }

    // ---- стики и триггеры ------------------------------------------------------------------------------------
    void setTiming(Timing t) { timing_ = t; }
    // Прибавка к руке, -65535..65535 (больше полного стика - чтобы перебить руку). Держится до следующей команды.
    bool setStick(Stick s, int x, int y) {
        std::lock_guard<std::mutex> g(cm_);
        stickAt_[idx(s)] = nowUs();
        return stickLocked(s, x, y);
    }
    bool setRightStick(int x, int y) { return setStick(Stick::Right, x, y); }
    bool setLeftStick(int x, int y) { return setStick(Stick::Left, x, y); }
    bool releaseStick(Stick s) { return setStick(s, 0, 0); }
    // Сторож: ненулевой стик, который вызывающий не обновлял дольше ms, отпускается сам. Нужен, когда стик ведёт цикл
    // наводки: библиотека держит последнее значение бесконечно (и повторяет его после обрыва), сторожа платы на 1 с при
    // живой программе нет. 0 (умолчание) - выключен: один setStick() держит стик сколько угодно.
    void setStickTimeoutMs(int ms) {
        stickTimeoutMs_ = std::max(0, ms);
        if (wake_) SetEvent(wake_);
    }
    // Прибавка к нажатию руки, -65535..65535; 0 - отдать руке.
    bool setTrigger(Trigger t, int value) {
        std::lock_guard<std::mutex> g(cm_);
        tapUntil_[kTriggerTap + idx(t)] = 0;
        return triggerLocked(t, value);
    }

    // ---- кнопки ------------------------------------------------------------------------------------------------
    // Отпускание снимает только нажатие программы: кнопка, которую держит рука, остаётся нажатой.
    bool setButton(Button b, bool down) {
        std::lock_guard<std::mutex> g(cm_);
        tapUntil_[static_cast<size_t>(b)] = 0;
        return buttonLocked(b, down);
    }
    bool press(Button b) { return setButton(b, true); }
    bool release(Button b) { return setButton(b, false); }
    // Нажать и отпустить через holdMs; не блокирует. Повтор до отпускания продлевает нажатие.
    bool tap(Button b, int holdMs = 60) {
        std::lock_guard<std::mutex> g(cm_);
        if (!buttonLocked(b, true)) return false;
        armTap(static_cast<size_t>(b), holdMs);
        return true;
    }
    bool tapTrigger(Trigger t, int holdMs = 60, int value = 65535) {
        std::lock_guard<std::mutex> g(cm_);
        if (!triggerLocked(t, value)) return false;
        armTap(kTriggerTap + idx(t), holdMs);
        return true;
    }

    // Отпустить всё, что держит программа. true - плата подтвердила, что инжекта больше нет (на чужом хэндле, attach(),
    // подтверждения нет: инжект мыши виден тем же флагом - там true значит "команды ушли").
    bool releaseAll() {
        if (!dev_) return false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            bool sent = true;
            {
                std::lock_guard<std::mutex> g(cm_);
                tapUntil_.fill(0);
                PadModel m;
                { std::lock_guard<std::mutex> k(mm_); m = model_; }
                const bool all = attempt > 0;  // повтор: шлём отпускание и того, что числится отпущенным
                for (Stick s : {Stick::Left, Stick::Right})
                    if (all || m.injected[idx(s) * 2] || m.injected[idx(s) * 2 + 1]) sent = stickLocked(s, 0, 0) && sent;
                for (Trigger t : {Trigger::Left, Trigger::Right})
                    if (all || m.injected[4 + idx(t)]) sent = triggerLocked(t, 0) && sent;
                for (uint8_t i = 0; i < 64; ++i)
                    if ((all ? touched_ : m.pressed) >> i & 1) sent = buttonLocked(static_cast<Button>(i), false) && sent;
                if (rumbleOn_) sent = rumbleReleaseLocked() && sent;
            }
            if (!owned_) return sent;
            MediusHealth h{};
            if (medius_device_query_health(dev_, &h) != MEDIUS_STATUS_OK) return false;
            if (!h.injection_active) return true;
        }
        return false;
    }

    // ---- рука: масштаб и блокировки -----------------------------------------------------------------------------
    // -255..255 %: 0 - рука не проходит, 100 - как есть, больше - усиление, меньше 0 - разворот. Инжект не взвешивается.
    bool setAxisScale(Axis a, Dir d, int percent) {
        percent = std::clamp<int>(percent, MEDIUS_LOCK_SCALE_MIN, MEDIUS_LOCK_SCALE_MAX);
        const uint8_t i = static_cast<uint8_t>(a);
        std::lock_guard<std::mutex> g(cm_);
        if (!dev_) return false;
        if (!(caps().axes >> i & 1)) return reject();
        if (!done(medius_device_scale(dev_, medius_lock_target_pad_axis(i), static_cast<uint8_t>(d), static_cast<int16_t>(percent)))) return false;
        scaled_ |= 1u << i;
        std::lock_guard<std::mutex> k(mm_);
        model_.setScale(i, d, percent);
        return true;
    }
    bool setStickScale(Stick s, Dir d, int percent) {
        const Axis x = s == Stick::Left ? Axis::LeftX : Axis::RightX, y = s == Stick::Left ? Axis::LeftY : Axis::RightY;
        const bool okX = setAxisScale(x, d, percent);
        return setAxisScale(y, d, percent) && okX;
    }
    bool setTriggerScale(Trigger t, int percent) {
        return setAxisScale(t == Trigger::Left ? Axis::LeftTrigger : Axis::RightTrigger, Dir::Both, percent);
    }
    // Кнопка руки не доходит до Windows; hand() её видит, инжект проходит.
    bool setButtonLock(Button b, bool locked) {
        std::lock_guard<std::mutex> g(cm_);
        if (!dev_) return false;
        if (!(caps().buttons & bit(b))) return reject();
        const MediusLockTarget t = medius_lock_target_usage(medius_usage_pad_button(static_cast<uint8_t>(b)));
        if (!done(locked ? medius_device_lock(dev_, t, MEDIUS_DIRECTION_BOTH) : medius_device_unlock(dev_, t, MEDIUS_DIRECTION_BOTH))) return false;
        std::lock_guard<std::mutex> k(mm_);
        model_.locked = locked ? model_.locked | bit(b) : model_.locked & ~bit(b);
        return true;
    }
    bool unlockAll() {
        if (!dev_) return false;
        bool ok = true;
        for (uint8_t i = 0; i < 6; ++i)
            if (scaled_ >> i & 1) {
                if (setAxisScale(static_cast<Axis>(i), Dir::Both, 100)) scaled_ &= ~(1u << i);
                else ok = false;
            }
        uint64_t l;
        { std::lock_guard<std::mutex> k(mm_); l = model_.locked; }
        for (uint8_t i = 0; i < 64; ++i)
            if (l >> i & 1) ok = setButtonLock(static_cast<Button>(i), false) && ok;
        std::lock_guard<std::mutex> g(cm_);
        if (rumbleScaled_) ok = rumbleScaleLocked(100) && ok;
        return ok;
    }
    // Окно и режим With / Against. ВНИМАНИЕ: настройка общая с мышью и хранится в плате (NVS); close() возвращает прежнюю,
    // но после падения программы останется новая. Ставить до масштабов, не в цикле.
    bool setBearing(int windowMs, bool vectorMode) {
        std::lock_guard<std::mutex> g(cm_);
        if (!dev_) return false;
        if (!bearingSaved_) {
            if (!done(medius_device_query_bearing(dev_, &savedBearing_))) return false;  // не знаем прежнюю - не меняем
            bearingSaved_ = true;
        }
        windowMs = std::clamp(windowMs, 0, 65535);
        if (!done(medius_device_set_bearing(dev_, static_cast<uint16_t>(windowMs), vectorMode ? MEDIUS_BEARING_MODE_VECTOR : MEDIUS_BEARING_MODE_PER_AXIS))) return false;
        std::lock_guard<std::mutex> k(mm_);
        model_.windowMs = windowMs;
        model_.vector = vectorMode;
        model_.clearBearing();
        return true;
    }

    // ---- вибрация ------------------------------------------------------------------------------------------------
    // Моторы 0..65535 вместо того, что просит игра, пока не releaseRumble().
    bool setRumble(int low, int high) {
        std::lock_guard<std::mutex> g(cm_);
        if (!dev_) return false;
        if ((caps().outputs & 3) != 3) return reject();
        rumbleOn_ = true;
        const bool a = done(medius_device_output(dev_, medius_output_target_pad_motor(MEDIUS_PAD_MOTOR_LOW), medius_output_value_level(std::clamp(low, 0, 65535))));
        return done(medius_device_output(dev_, medius_output_target_pad_motor(MEDIUS_PAD_MOTOR_HIGH), medius_output_value_level(std::clamp(high, 0, 65535)))) && a;
    }
    bool releaseRumble() { std::lock_guard<std::mutex> g(cm_); return dev_ && rumbleReleaseLocked(); }
    // Сила вибрации от игры, 0..255 %.
    bool setRumbleScale(int percent) {
        std::lock_guard<std::mutex> g(cm_);
        if (!dev_) return false;
        if ((caps().outputs & 3) != 3) return reject();
        return rumbleScaleLocked(std::clamp<int>(percent, 0, MEDIUS_LOCK_SCALE_MAX));
    }

    // ---- чтение ---------------------------------------------------------------------------------------------------
    // Настоящий геймпад до масштаба и блокировок, без инжекта.
    Hand hand() const {
        std::lock_guard<std::mutex> g(mm_);
        Hand h = hand_;
        if (handAt_) h.ageMs = static_cast<double>(nowUs() - handAt_) / 1000.0;
        h.live = connected_ && padPresent_ && stream_ && medius_event_stream_is_connected(stream_);
        h.dropped = stream_ ? medius_event_stream_dropped(stream_) : 0;
        return h;
    }
    bool buttonDown(Button b) const { std::lock_guard<std::mutex> g(mm_); return hand_.down(b); }
    uint32_t pressCount(Button b) const { std::lock_guard<std::mutex> g(mm_); return presses_[static_cast<size_t>(b)]; }
    // Что по модели получает Windows сейчас: рука после масштаба + инжект (точно при Timing::Now).
    State output() const { std::lock_guard<std::mutex> g(mm_); return model_.output(hand_, nowUs()); }

    bool health(MediusHealth& h) const { return dev_ && medius_device_query_health(dev_, &h) == MEDIUS_STATUS_OK; }
    bool boardStats(MediusStats& s) const { return dev_ && medius_device_query_stats(dev_, &s) == MEDIUS_STATUS_OK; }
    Stats stats() const {
        Stats s;
        { std::lock_guard<std::mutex> g(sm_); s = st_; }
        MediusCountersSnapshot c{};
        if (dev_ && medius_device_counters(dev_, &c) == MEDIUS_STATUS_OK) {
            s.framesTx = c.frames_tx; s.framesRx = c.frames_rx; s.crcDrops = c.crc_drops; s.reconnects = c.reconnects; s.restarts = c.restarts;
        }
        return s;
    }

private:
    static constexpr size_t kTriggerTap = 64;  // tapUntil_: 0..63 кнопки, 64..65 триггеры
    static size_t idx(Stick s) { return s == Stick::Left ? 0 : 1; }
    static size_t idx(Trigger t) { return t == Trigger::Left ? 0 : 1; }
    static int64_t nowUs() {
        static const int64_t f = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return static_cast<int64_t>(v.QuadPart); }();
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        return q.QuadPart / f * 1000000 + q.QuadPart % f * 1000000 / f;
    }
    static std::string lastText(MediusStatus s) {
        char b[256] = "";
        medius_last_error_message(b, sizeof b);
        return std::string(b[0] ? b : "ошибка") + " [код " + std::to_string(static_cast<int>(s)) + "]";
    }
    static bool abiOk(std::string& error) {
        if (medius_abi_version() == MEDIUS_ABI_VERSION) return true;
        error = "medius_capi.dll другой версии: ABI " + std::to_string(medius_abi_version()) + ", заголовок ждёт " + std::to_string(MEDIUS_ABI_VERSION);
        return false;
    }

    bool start(MediusDevice* d, bool owned, std::string& error) {
        MediusVersion v{};
        MediusBearing b{};
        MediusCaps c{};
        MediusHealth h{};
        MediusStatus s = medius_device_query_version(d, &v);
        if (s == MEDIUS_STATUS_OK) s = medius_device_query_bearing(d, &b);
        if (s == MEDIUS_STATUS_OK) s = medius_device_caps(d, &c);
        if (s == MEDIUS_STATUS_OK) s = medius_device_query_health(d, &h);
        MediusEventStream* stream = nullptr;
        if (s == MEDIUS_STATUS_OK) {
            const MediusCatchFilter f[4] = {medius_catch_filter_watch_pad_axes(), medius_catch_filter_watch_class(MEDIUS_CLASS_PAD_BUTTON),
                medius_catch_filter_watch_pad_output(MEDIUS_PAD_OUTPUT_MOTOR_LOW), medius_catch_filter_watch_pad_output(MEDIUS_PAD_OUTPUT_MOTOR_HIGH)};
            s = medius_device_catch_events(d, f, 4, &stream);
        }
        if (s != MEDIUS_STATUS_OK || !stream) {
            error = "плата medius открылась, но не отвечает: " + lastText(s);
            medius_device_free(d);
            return false;
        }
        char t[256];
        std::snprintf(t, sizeof t, "medius fw %u.%u.%u, протокол %u, %s, библиотека %s; геймпад %s (вид %u, кнопки %llX, оси %02X, выходы %04X)", v.fw_major,
            v.fw_minor, v.fw_patch, v.proto_ver, v.name, medius_version_string(), h.pad_attached ? "есть" : "НЕ ВИДЕН", c.pad.kind,
            static_cast<unsigned long long>(c.pad.buttons), c.pad.axes, c.pad.outputs);
        info_ = t;
        { std::lock_guard<std::mutex> g(mm_); model_ = PadModel{}; model_.windowMs = b.window_ms; model_.vector = b.mode == MEDIUS_BEARING_MODE_VECTOR;
          hand_ = Hand{}; handAt_ = 0; presses_.fill(0); caps_ = c.pad; }
        { std::lock_guard<std::mutex> g(sm_); st_ = Stats{}; }
        tapUntil_.fill(0);
        stickAt_.fill(0);
        touched_ = 0;
        scaled_ = 0;
        rumbleOn_ = rumbleScaled_ = bearingSaved_ = false;
        owned_ = owned;
        connected_ = true;
        padPresent_ = h.pad_attached != 0;
        stop_ = false;
        stream_ = stream;
        wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        dev_ = d;
        rx_ = std::thread([this] { receiveLoop(); });
        timer_ = std::thread([this] { timerLoop(); });
        monitor_ = std::thread([this] { monitorLoop(); });
        return true;
    }

    // Итог команды библиотеки -> счётчики.
    bool done(MediusStatus s) {
        std::string text = s == MEDIUS_STATUS_OK ? std::string() : lastText(s);
        std::lock_guard<std::mutex> g(sm_);
        ++st_.commands;
        if (s == MEDIUS_STATUS_OK) return true;
        ++st_.errors;
        st_.lastError = s;
        st_.lastErrorText = std::move(text);
        return false;
    }
    bool reject() { std::lock_guard<std::mutex> g(sm_); ++st_.rejected; return false; }
    template <class F> bool timed(F call) {
        const int64_t a = nowUs();
        const bool ok = done(call());
        const double us = static_cast<double>(nowUs() - a);
        std::lock_guard<std::mutex> g(sm_);
        st_.maxCallUs = std::max(st_.maxCallUs, us);
        return ok;
    }

    // ---- под cm_ (порядок замков: cm_ -> mm_ / sm_) ----
    bool stickLocked(Stick s, int x, int y) {
        if (!dev_) return false;
        const int a = static_cast<int>(idx(s)) * 2;
        if ((caps().axes >> a & 3) != 3) return reject();
        x = std::clamp(x, -65535, 65535);
        y = std::clamp(y, -65535, 65535);
        const uint8_t id = static_cast<uint8_t>(s);
        const bool ok = timed([&] { return timing_ == Timing::Now ? medius_device_move_stick_now(dev_, id, x, y) : medius_device_move_stick(dev_, id, x, y); });
        // Обрыв: неудавшееся отпускание библиотека дошлёт сама, а вместо неудавшегося значения повторит прежнее
        if (!ok && (x || y)) return false;
        std::lock_guard<std::mutex> g(mm_);
        const int64_t t = nowUs();
        model_.inject(a, x, t);
        model_.inject(a + 1, y, t);
        return ok;
    }
    bool triggerLocked(Trigger t, int v) {
        if (!dev_) return false;
        const int a = 4 + static_cast<int>(idx(t));
        if (!(caps().axes >> a & 1)) return reject();
        v = std::clamp(v, -65535, 65535);
        const uint8_t id = static_cast<uint8_t>(t);
        const bool ok = timed([&] { return timing_ == Timing::Now ? medius_device_move_trigger_now(dev_, id, v) : medius_device_move_trigger(dev_, id, v); });
        if (!ok && v) return false;
        std::lock_guard<std::mutex> g(mm_);
        model_.inject(a, v, nowUs());
        return ok;
    }
    bool buttonLocked(Button b, bool down) {
        if (!dev_) return false;
        if (!(caps().buttons & bit(b))) return reject();
        const MediusUsage u = medius_usage_pad_button(static_cast<uint8_t>(b));
        touched_ |= bit(b);
        const bool ok = timed([&] { return down ? medius_device_press(dev_, u) : medius_device_soft_release(dev_, u); });
        // Нажатие, не ушедшее при обрыве, библиотека запоминает и нажала бы после возврата связи - снимаем
        if (!ok && down) medius_device_soft_release(dev_, u);
        std::lock_guard<std::mutex> g(mm_);
        model_.pressed = ok && down ? model_.pressed | bit(b) : model_.pressed & ~bit(b);
        return ok;
    }
    bool rumbleReleaseLocked() {
        const bool a = done(medius_device_release_output(dev_, medius_output_target_pad_motor(MEDIUS_PAD_MOTOR_LOW)));
        const bool b = done(medius_device_release_output(dev_, medius_output_target_pad_motor(MEDIUS_PAD_MOTOR_HIGH)));
        rumbleOn_ = !(a && b);
        return a && b;
    }
    bool rumbleScaleLocked(int pct) {
        bool ok = true;
        for (uint8_t m : {uint8_t(MEDIUS_PAD_MOTOR_LOW), uint8_t(MEDIUS_PAD_MOTOR_HIGH)})
            ok = done(medius_device_scale(dev_, medius_lock_target_pad_motor(m), MEDIUS_DIRECTION_BOTH, static_cast<int16_t>(pct))) && ok;
        rumbleScaled_ = pct != 100 || !ok;
        return ok;
    }
    void armTap(size_t i, int holdMs) {
        tapUntil_[i] = nowUs() + int64_t(std::max(holdMs, 1)) * 1000;
        SetEvent(wake_);
    }

    // Отпускание tap() и сторож стика. Точный таймер: обычный Sleep в Windows спит до 15.6 мс.
    void timerLoop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        HANDLE tm = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
        if (!tm) tm = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        while (!stop_) {
            int64_t next = 0;  // ближайший срок, 0 - нет
            {
                std::lock_guard<std::mutex> g(cm_);
                const int64_t now = nowUs();
                const auto due = [&](int64_t at) { if (!next || at < next) next = at; };
                for (size_t i = 0; i < tapUntil_.size(); ++i) {
                    if (!tapUntil_[i]) continue;
                    if (tapUntil_[i] > now) { due(tapUntil_[i]); continue; }
                    // Не ушло (обрыв) - библиотека сама дошлёт отпускание, когда связь вернётся
                    if (i < kTriggerTap) buttonLocked(static_cast<Button>(i), false);
                    else triggerLocked(i == kTriggerTap ? Trigger::Left : Trigger::Right, 0);
                    tapUntil_[i] = 0;
                }
                const int64_t limit = int64_t(stickTimeoutMs_) * 1000;
                for (size_t i = 0; limit && i < 2; ++i) {
                    { std::lock_guard<std::mutex> k(mm_); if (!model_.injected[i * 2] && !model_.injected[i * 2 + 1]) continue; }
                    if (now - stickAt_[i] < limit) { due(stickAt_[i] + limit); continue; }
                    stickLocked(i ? Stick::Right : Stick::Left, 0, 0);
                    std::lock_guard<std::mutex> k(sm_);
                    ++st_.stickTimeouts;
                }
                // Стик мог стать ненулевым, пока поток спал: при включённом стороже просыпаемся не реже срока
                if (limit) due(now + limit);
            }
            if (next) {
                LARGE_INTEGER t;
                t.QuadPart = -std::max<int64_t>(next - nowUs(), 1) * 10;
                SetWaitableTimer(tm, &t, 0, nullptr, nullptr, FALSE);
            } else {
                CancelWaitableTimer(tm);
            }
            const HANDLE w[2] = {wake_, tm};
            WaitForMultipleObjects(2, w, FALSE, INFINITE);
        }
        CloseHandle(tm);
    }

    // Связь и геймпад на плате. Отдельный поток: запрос к пропавшей плате ждёт до 1 с и не должен держать tap().
    void monitorLoop() {
        while (!stop_) {
            MediusHealth h{};
            const bool ok = medius_device_query_health(dev_, &h) == MEDIUS_STATUS_OK;
            const bool pad = ok && h.pad_attached;
            if (connected_ && !ok) { std::lock_guard<std::mutex> g(sm_); ++st_.linkLosses; }
            if (ok && padPresent_ && !pad) { std::lock_guard<std::mutex> g(sm_); ++st_.padLosses; }
            MediusCaps c{};
            if (pad && !padPresent_ && medius_device_caps(dev_, &c) == MEDIUS_STATUS_OK) { std::lock_guard<std::mutex> g(mm_); caps_ = c.pad; }
            connected_ = ok;
            if (ok) padPresent_ = pad;
            for (int i = 0; i < 25 && !stop_; ++i) Sleep(10);
        }
    }

    void receiveLoop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        static thread_local MediusCatchEvent e;
        while (medius_event_stream_recv(stream_, &e) == MEDIUS_STATUS_OK) {
            State h, o;
            {
                std::lock_guard<std::mutex> g(mm_);
                if (e.kind == MEDIUS_CATCH_EVENT_KIND_PAD_AXES) {
                    const MediusPadAxisEvent& a = e.data.pad_axes;
                    hand_.axis = {a.left_x, a.left_y, a.right_x, a.right_y, a.left_trigger, a.right_trigger};
                } else if (e.kind == MEDIUS_CATCH_EVENT_KIND_USAGES && e.data.usages.class_ == MEDIUS_CLASS_PAD_BUTTON) {
                    uint64_t m = 0;
                    for (uint16_t i = 0; i < e.data.usages.n && i < MEDIUS_MAX_USAGES; ++i)
                        if (e.data.usages.usages[i].id < 64) m |= 1ull << e.data.usages.usages[i].id;
                    // Both - стартовое состояние (и после переподключения), а не нажатие
                    if (e.data.usages.direction != MEDIUS_DIRECTION_BOTH)
                        for (size_t i = 0; i < 64; ++i) presses_[i] += (m & ~hand_.buttons) >> i & 1;
                    hand_.buttons = m;
                } else if (e.kind == MEDIUS_CATCH_EVENT_KIND_PAD_OUTPUT) {
                    if (e.data.pad_output.output == MEDIUS_PAD_OUTPUT_MOTOR_LOW) hand_.rumbleLow = e.data.pad_output.level;
                    if (e.data.pad_output.output == MEDIUS_PAD_OUTPUT_MOTOR_HIGH) hand_.rumbleHigh = e.data.pad_output.level;
                    continue;
                } else {
                    continue;
                }
                ++hand_.events;
                hand_.boardUs = e.ts_us;
                handAt_ = nowUs();
                h = hand_;
                o = model_.output(hand_, handAt_);
            }
            if (cb_) cb_(h, o);
        }
    }

    MediusDevice* dev_ = nullptr;
    MediusEventStream* stream_ = nullptr;
    HANDLE wake_ = nullptr;
    std::string info_;
    HandCallback cb_;
    bool owned_ = false;
    std::thread rx_, timer_, monitor_;
    std::atomic<bool> stop_{false}, connected_{false}, padPresent_{false};
    std::atomic<Timing> timing_{Timing::Now};
    std::atomic<int> stickTimeoutMs_{0};

    std::mutex cm_;  // команды: порядок отправки и всё ниже до mm_
    std::array<int64_t, 66> tapUntil_{};
    std::array<int64_t, 2> stickAt_{};
    uint64_t touched_ = 0;
    std::atomic<uint32_t> scaled_{0};
    bool rumbleOn_ = false, rumbleScaled_ = false, bearingSaved_ = false;
    MediusBearing savedBearing_{};

    mutable std::mutex mm_;  // рука, модель, возможности геймпада
    PadModel model_;
    Hand hand_;
    int64_t handAt_ = 0;
    std::array<uint32_t, 64> presses_{};
    MediusPadCaps caps_{};

    mutable std::mutex sm_;  // счётчики
    Stats st_;
};

}  // namespace medius_pad
