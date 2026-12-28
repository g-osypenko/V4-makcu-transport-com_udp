// Эталон транспорта мыши для платы MAKCU на прошивке medius (сторонняя прошивка, НЕ MAKCU), ревизия 2 (2026-12-15: модель руки HandModel, Bearing / Render / Riding с возвратом в close()).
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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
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

// ---- модель руки: какая часть движения настоящей мыши дойдёт до ПК -----------------------------
// Для программы, которая сама планирует инжект (планер) и должна знать, сколько руки пропустила плата, чтобы не
// принимать это за помеху. Вход - движение руки из потока CATCH (до масштаба платы) и инжект, который ушёл на плату;
// выход - сколько руки плата отдаст в ПК после масштаба (LOCK scale). Считает по правилам из документации medius
// (`/native/commands/lock`), прошивку не читает:
//   - масштаб в процентах; слоты по знаку дельты ДО взвешивания: Positive / Negative (фиксированные) и With / Against
//     (относительно направления инжекта, Bearing); фиксированный и относительный множатся (Negative 50 x Against 40 = 20 %);
//   - дробный остаток копится по оси и знаку («40 на серии -1 даёт 0 0 -1 0 -1»): здесь копилка в 1/10000 отсчёта, целые;
//     смена масштаба оси остаток обнуляет (замер 2026-12-15, не из документации: scaleResetsCarry);
//   - Bearing по оси: знак последнего ненулевого инжекта по этой оси; живёт, пока у платы есть недоставленный инжект,
//     и ещё окно (по умолчанию 20 мс) после; пока инжект в пути, Bearing смотрит на сумму недоставленного.
//     Сколько инжект «в пути» на плате, ПК не видит: оценка tailUs (рендерер De-spiked - хвост 8-10 мс по замеру
//     2026-11-21, move_rel_now - ~1.2 мс). Отсюда основная неточность модели: на краях Bearing (начало/конец помощи,
//     смена знака инжекта) модель и плата могут на 1-2 отчёта разойтись;
//   - режим Vector: относительный масштаб действует только на составляющую руки вдоль направления инжекта, берётся
//     меньший из масштабов X и Y; поперечная часть проходит. Округление первого шага Vector в документации не описано -
//     здесь дробный остаток в double по оси (приближение, точность меряет стенд medius_assist);
//   - насыщение поля (усиление больше 100 % при больших дельтах) не моделируется.
// Время - в микросекундах любых одних часов (эталон даёт QPC в мкс). Не потокобезопасна: защищать снаружи.
class HandModel {
public:
    struct AxisScale {
        int pos = 100, neg = 100;        // фиксированные слоты: + (вправо / вниз) и - (влево / вверх)
        int with = 100, against = 100;   // относительные: по направлению инжекта и против
    };
    AxisScale axis[2];                   // 0 - X, 1 - Y
    int windowMs = 20;                   // OPTION(BEARING) окно; 0 - Bearing нет, With/Against не действуют
    bool vector = false;                 // OPTION(BEARING) режим Vector
    int64_t tailUs = 8000;               // сколько инжект ещё «в пути» на плате после move (оценка, см. выше)
    // Сдвиг часов «ПК -> плата»: событие CATCH, принятое на ПК в t, - это отчёт, который плата обработала примерно в
    // t - boardLagUs (путь события по COM) по меркам команд, отправленных с ПК (плюс путь команды). Новый масштаб и
    // направление инжекта действуют на отчёт, только если команда ушла раньше t - boardLagUs. Подбор 2026-12-15
    // (`medius_assist --replay`, 9 попыток): 500-1000 мкс одинаково хороши, 0 и 2000 хуже; взято 1000.
    int64_t boardLagUs = 1000;
    // Плата выбрасывает дробный остаток оси, когда меняется её масштаб (документация этого не говорит; найдено замером
    // 2026-12-15, `medius_assist --slowramp`, 9 попыток с частой сменой масштаба: с обнулением дрейф модели за 3 с
    // 0.8-1.1 отсчёта - как у базы без масштаба, без обнуления 10.8 и рос с числом команд, ~0.2-0.4 отсчёта на команду).
    bool scaleResetsCarry = true;

    // Инжект ушёл на плату (move): время и дельта.
    void onInject(int64_t tUs, int dx, int dy) {
        const int d[2] = {dx, dy};
        for (int a = 0; a < 2; ++a) {
            if (!d[a]) continue;  // нулевая составляющая Bearing оси не трогает
            hist_[a].push_back({tUs, d[a]});
            lastT_[a] = tUs;
            has_[a] = true;
            lastD_[a] = d[a];
            while (hist_[a].size() > 4096 || (!hist_[a].empty() && tUs - hist_[a].front().t > 200000)) hist_[a].pop_front();
        }
    }
    // DISCARD (stopMovement): Bearing снят, недоставленное выброшено.
    void onDiscard() {
        for (int a = 0; a < 2; ++a) {
            hist_[a].clear();
            lastT_[a] = 0;
            has_[a] = false;
            lastD_[a] = 0;
        }
    }
    // Смена OPTION(BEARING) на плате сбрасывает Bearing и копилку.
    void resetCarry() {
        for (auto& b : bank_) b[0] = b[1] = 0;
        vcarry_[0] = vcarry_[1] = 0.0;
    }
    void setAll(int both) {
        for (auto& s : axis) s = AxisScale{both, both, 100, 100};
        snaps_.clear();
    }
    // Команда масштаба ушла на плату в tUs (dir - MEDIUS_DIRECTION_*: 0 Both, 1 Positive, 2 Negative, 3 With, 4 Against).
    // Действует на события CATCH, принятые позже tUs + boardLagUs.
    void setScaleAt(int64_t tUs, int a, int dir, int pct) {
        Snap s{tUs, snaps_.empty() ? AxisScale{} : snaps_.back().s[0], snaps_.empty() ? AxisScale{} : snaps_.back().s[1]};
        if (snaps_.empty()) {
            s.s[0] = axis[0];
            s.s[1] = axis[1];
        }
        AxisScale& m = s.s[a];
        switch (dir) {
        case 0: m = AxisScale{pct, pct, 100, 100}; break;  // плата: Both пишет оба знака, With/Against = 100
        case 1: m.pos = pct; break;
        case 2: m.neg = pct; break;
        case 3: m.with = pct; break;
        case 4: m.against = pct; break;
        default: return;
        }
        snaps_.push_back(s);
    }
    void setAllAt(int64_t tUs, int both) {
        setScaleAt(tUs, 0, 0, both);
        setScaleAt(tUs, 1, 0, both);
    }
    // Знак Bearing оси в момент tUs: -1, 0 (нет), +1. Если вызывающий знает лучше (свой счёт), может не звать.
    int bearing(int a, int64_t tUs, int* mag = nullptr) const {
        if (windowMs <= 0 || !has_[a]) return 0;
        if (tUs - lastT_[a] > tailUs + static_cast<int64_t>(windowMs) * 1000) return 0;
        int64_t pending = 0;
        for (auto it = hist_[a].rbegin(); it != hist_[a].rend() && tUs - it->t <= tailUs; ++it) pending += it->d;
        const int64_t v = pending ? pending : lastD_[a];
        if (mag) *mag = static_cast<int>(std::llabs(v));
        return v > 0 ? 1 : v < 0 ? -1 : 0;
    }
    // Движение руки dx, dy (из CATCH, в момент tUs) -> сколько дойдёт до ПК (ox, oy).
    void weigh(int64_t tUs, int dx, int dy, int& ox, int& oy) {
        tUs -= boardLagUs;  // момент отчёта на плате по часам команд
        while (!snaps_.empty() && snaps_.front().t <= tUs) {
            for (int a = 0; a < 2 && scaleResetsCarry; ++a) {
                const AxisScale& o = axis[a];
                const AxisScale& n = snaps_.front().s[a];
                if (o.pos != n.pos || o.neg != n.neg || o.with != n.with || o.against != n.against) bank_[a][0] = bank_[a][1] = 0;
            }
            axis[0] = snaps_.front().s[0];
            axis[1] = snaps_.front().s[1];
            snaps_.pop_front();
        }
        int mx = 0, my = 0;
        const int bx = bearing(0, tUs, &mx), by = bearing(1, tUs, &my);
        if (!vector || (bx == 0 && by == 0)) {
            ox = weighAxis(0, dx, bx);
            oy = weighAxis(1, dy, by);
            return;
        }
        // Vector: шаг 1 - относительный масштаб на составляющую вдоль направления инжекта (меньший из X и Y).
        const double vx = bx * static_cast<double>(mx), vy = by * static_cast<double>(my);
        const double bb = vx * vx + vy * vy;
        const double dot = dx * vx + dy * vy;
        const int rel = dot >= 0 ? std::min(axis[0].with, axis[1].with) : std::min(axis[0].against, axis[1].against);
        const double ax = dot / bb * vx, ay = dot / bb * vy;
        const double rx = (dx - ax) + ax * rel / 100.0 + vcarry_[0];
        const double ry = (dy - ay) + ay * rel / 100.0 + vcarry_[1];
        const int ix = static_cast<int>(rx), iy = static_cast<int>(ry);  // к нулю
        vcarry_[0] = rx - ix;
        vcarry_[1] = ry - iy;
        // Шаг 2 - фиксированные слоты по знаку, который теперь в поле.
        ox = weighAxis(0, ix, 0);
        oy = weighAxis(1, iy, 0);
    }

private:
    int weighAxis(int a, int d, int bearingSign) {
        if (!d) return 0;
        const AxisScale& s = axis[a];
        const int slot = d > 0 ? 0 : 1;
        const int fixed = d > 0 ? s.pos : s.neg;
        int rel = 100;
        if (bearingSign) rel = ((d > 0) == (bearingSign > 0)) ? s.with : s.against;
        const int64_t k = static_cast<int64_t>(fixed) * rel;  // в 1/10000
        if (k == 0) return 0;
        int64_t& bank = bank_[a][slot];
        bank += static_cast<int64_t>(std::abs(d)) * std::llabs(k);
        const int64_t out = bank / 10000;
        bank %= 10000;
        const int sign = (d > 0) == (k > 0) ? 1 : -1;
        return static_cast<int>(sign * out);
    }

    struct Inj {
        int64_t t;
        int d;
    };
    std::deque<Inj> hist_[2];
    struct Snap {
        int64_t t;
        AxisScale s[2];
    };
    std::deque<Snap> snaps_;  // команды масштаба, ещё не дошедшие до отчётов
    int64_t lastT_[2] = {0, 0};
    bool has_[2] = {false, false};
    int lastD_[2] = {0, 0};
    int64_t bank_[2][2] = {{0, 0}, {0, 0}};
    double vcarry_[2] = {0.0, 0.0};
};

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
        // Сколько руки дошло до ПК по модели HandModel (после масштаба платы). Для планера: это движение «своё»,
        // его не надо исправлять инжектом. При масштабе 100 % без With/Against равно x, y.
        int64_t passX = 0, passY = 0;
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
        restoreOptions();  // Options хранятся в плате: вернуть то, что было до эталона
        model_ = HandModel{};
        tailSet_ = false;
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
            model_.onInject(toUs(a.QuadPart), sx, sy);
            dx -= sx;
            dy -= sy;
        }
        return true;
    }
    // Заодно ставит модели руки оценку «инжект в пути»: 1.5 мс мимо рендерера, 8 мс через него (setModelTailUs - своя).
    void setImmediate(bool on) {
        immediate_ = on;
        std::lock_guard<std::mutex> g(m_);
        if (!tailSet_) model_.tailUs = on ? 1500 : 8000;
    }
    // Сдвиг часов «ПК -> плата» для модели (HandModel::boardLagUs).
    void setModelBoardLagUs(int64_t us) {
        std::lock_guard<std::mutex> g(m_);
        model_.boardLagUs = us;
    }
    void setModelTailUs(int64_t us) {
        std::lock_guard<std::mutex> g(m_);
        model_.tailUs = us;
        tailSet_ = true;
    }

    // Мгновенная остановка инжекта: плата выбрасывает недоставленное движение (DISCARD). Библиотека описывает его как
    // сброс движения, удержанного для Movement riding, но замер 2026-11-21 (riding выключен, Render De-spiked,
    // controls_medius --tail) показал больше: выбрасывается и то, что ждёт в рендерере. Хвост после move + stopMovement
    // 0.45 мс (макс. 1.4) вместо 8-10 мс, цена - последние ~5 мс движения не доходят (при круге 2.5 отсчёта/мс это
    // ~12 отсчётов). Звать, когда нужно встать сразу, а не когда важен точный путь. С setImmediate(true) не мерян.
    bool stopMovement() {
        if (!dev_) return false;
        std::lock_guard<std::mutex> g(m_);
        ++st_.stopCalls;
        model_.onDiscard();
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
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        const MediusStatus s =
            medius_device_scale(dev_, medius_lock_target_axis(static_cast<uint8_t>(a)), static_cast<uint8_t>(d), static_cast<int16_t>(percent));
        std::lock_guard<std::mutex> g(m_);
        ++st_.scaleCommands;
        if (s != MEDIUS_STATUS_OK) {
            st_.lastError = s;
            return false;
        }
        if (percent != 100) scaled_ = true;
        model_.setScaleAt(toUs(q.QuadPart), a == Axis::X ? 0 : 1, static_cast<int>(d), percent);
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
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        bool ok = medius_device_unlock(dev_, medius_lock_target_axis(MEDIUS_LOCK_TARGET_KIND_X), MEDIUS_DIRECTION_BOTH) == MEDIUS_STATUS_OK &&
                  medius_device_unlock(dev_, medius_lock_target_axis(MEDIUS_LOCK_TARGET_KIND_Y), MEDIUS_DIRECTION_BOTH) == MEDIUS_STATUS_OK;
        if (ok) {
            scaled_ = false;
            std::lock_guard<std::mutex> g(m_);
            model_.setAllAt(toUs(q.QuadPart), 100);
        }
        for (uint8_t b = 0; b < 5; ++b) {
            if (lockedButtons_ & (1u << b)) ok = setButtonLock(static_cast<Button>(b), false) && ok;
        }
        return ok;
    }

    // ---- настройки платы для помощи руке ---------------------------------------------------
    // ВНИМАНИЕ: Options medius хранятся в плате (NVS) и переживают перезагрузку. Эталон запоминает значение до первой
    // своей смены и возвращает его в close(). Если программа упала, плата останется с новыми Options (в отличие от
    // масштаба, который плата сама снимает через 1 с тишины).
    //
    // Bearing - относительно чего считаются With / Against: окно (сколько мс после последнего инжекта направление
    // живо; 0 - With/Against не действуют) и режим (false - по осям, true - Vector: только составляющая вдоль инжекта).
    // Смена сбрасывает Bearing и дробный остаток масштаба: ставить ДО масштабов, а не между отчётами (документация).
    bool setBearing(int windowMs, bool vectorMode) {
        if (!dev_) return false;
        saveOptions();
        const MediusStatus s = medius_device_set_bearing(dev_, static_cast<uint16_t>(std::max(0, std::min(windowMs, 65535))),
            vectorMode ? MEDIUS_BEARING_MODE_VECTOR : MEDIUS_BEARING_MODE_PER_AXIS);
        std::lock_guard<std::mutex> g(m_);
        if (s != MEDIUS_STATUS_OK) {
            st_.lastError = s;
            return false;
        }
        model_.windowMs = windowMs;
        model_.vector = vectorMode;
        model_.resetCarry();
        model_.onDiscard();
        return true;
    }
    // Render: mode - MEDIUS_RENDER_MODE_* (Off / Stock / De-spiked / Unsmoothed); full - рука тоже идёт через модель одним
    // потоком с инжектом (+1 мс и задержка рендерера к руке; по документации).
    bool setRender(uint8_t mode, bool full) {
        if (!dev_) return false;
        saveOptions();
        const MediusStatus s = medius_device_set_render(dev_, mode, full);
        if (s != MEDIUS_STATUS_OK) {
            std::lock_guard<std::mutex> g(m_);
            st_.lastError = s;
        }
        return s == MEDIUS_STATUS_OK;
    }
    // Movement riding: инжект едет только в отчётах настоящей мыши в пределах windowMs (0 - выключить). Мышь стоит -
    // инжект не идёт и выбрасывается. move_rel_now (setImmediate) мимо riding.
    bool setRiding(int windowMs) {
        if (!dev_) return false;
        saveOptions();
        const MediusStatus s = medius_device_set_movement_riding(dev_, windowMs > 0, static_cast<uint32_t>(std::max(windowMs, 0)));
        std::lock_guard<std::mutex> g(m_);
        if (s != MEDIUS_STATUS_OK) {
            st_.lastError = s;
            return false;
        }
        model_.onDiscard();  // смена riding снимает Bearing (документация)
        return true;
    }
    // Текущие Options с платы (запросы).
    bool queryOptions(MediusBearing& b, MediusRenderStatus& r, bool& rideOn, uint32_t& rideMs) const {
        if (!dev_) return false;
        return medius_device_query_bearing(dev_, &b) == MEDIUS_STATUS_OK && medius_device_query_render(dev_, &r) == MEDIUS_STATUS_OK &&
               medius_device_query_movement_riding(dev_, &rideOn, &rideMs) == MEDIUS_STATUS_OK;
    }
    // Модель руки (копия): масштабы, Bearing, оценка «в пути».
    HandModel handModel() const {
        std::lock_guard<std::mutex> g(m_);
        return model_;
    }

    // ---- чтение руки (поток CATCH) ---------------------------------------------------------
    // Включить поток движения и кнопок настоящей мыши. onMove (необязательно) зовётся из потока приёма на каждое
    // событие: dx, dy, QPC приёма; держать короткой.
    // onHand (необязательно) - то же событие с моделью: рука до масштаба (nx, ny) и сколько из неё дойдёт до ПК (px, py).
    bool startPhysical(std::function<void(int dx, int dy, int64_t qpc)> onMove = nullptr,
        std::function<void(int nx, int ny, int px, int py, int64_t qpc)> onHand = nullptr) {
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
        onHand_ = std::move(onHand);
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
    static int64_t toUs(int64_t qpc) { return static_cast<int64_t>(static_cast<double>(qpc) * 1e6 / static_cast<double>(qpcFreq())); }

    // Запомнить Options платы до первой смены эталоном (возврат в close()).
    void saveOptions() {
        if (optSaved_ || !dev_) return;
        optSaved_ = queryOptions(savedBearing_, savedRender_, savedRideOn_, savedRideMs_);
        if (!optSaved_) std::fprintf(stderr, "[medius_ref] Options платы не прочитаны: в close() не вернутся\n");
    }
    void restoreOptions() {
        if (!optSaved_ || !dev_) return;
        MediusBearing b{};
        MediusRenderStatus r{};
        bool on = false;
        uint32_t ms = 0;
        if (queryOptions(b, r, on, ms)) {
            if (b.window_ms != savedBearing_.window_ms || b.mode != savedBearing_.mode)
                medius_device_set_bearing(dev_, savedBearing_.window_ms, static_cast<uint8_t>(savedBearing_.mode));
            if (r.mode != savedRender_.mode || r.full != savedRender_.full)
                medius_device_set_render(dev_, static_cast<uint8_t>(savedRender_.mode), savedRender_.full != 0);
            if (on != savedRideOn_ || ms != savedRideMs_) medius_device_set_movement_riding(dev_, savedRideOn_, savedRideMs_);
        } else {
            medius_device_set_bearing(dev_, savedBearing_.window_ms, static_cast<uint8_t>(savedBearing_.mode));
            medius_device_set_render(dev_, static_cast<uint8_t>(savedRender_.mode), savedRender_.full != 0);
            medius_device_set_movement_riding(dev_, savedRideOn_, savedRideMs_);
        }
        optSaved_ = false;
    }

    void physLoop() {
        MediusCatchEvent e{};
        while (!stopStream_.load()) {
            if (!medius_event_stream_recv_timeout(stream_, 100, &e)) continue;
            LARGE_INTEGER q;
            QueryPerformanceCounter(&q);
            if (e.kind == MEDIUS_CATCH_EVENT_KIND_MOTION) {
                int px = 0, py = 0;
                {
                    std::lock_guard<std::mutex> g(m_);
                    phys_.x += e.data.motion.dx;
                    phys_.y += e.data.motion.dy;
                    phys_.wheel += e.data.motion.dz;
                    ++phys_.samples;
                    phys_.lastQpc = q.QuadPart;
                    model_.weigh(toUs(q.QuadPart), e.data.motion.dx, e.data.motion.dy, px, py);
                    phys_.passX += px;
                    phys_.passY += py;
                }
                if (onMove_) onMove_(e.data.motion.dx, e.data.motion.dy, q.QuadPart);
                if (onHand_) onHand_(e.data.motion.dx, e.data.motion.dy, px, py, q.QuadPart);
            } else if (e.kind == MEDIUS_CATCH_EVENT_KIND_USAGES && e.data.usages.class_ == MEDIUS_CLASS_BUTTON) {
                // Снимок удерживаемых кнопок. С 3.6.0 поток начинается со снимка уже зажатых (direction Both, и после
                // переподключения): маску обновляет, событием не считается.
                uint8_t mask = 0;
                for (uint16_t i = 0; i < e.data.usages.n && i < MEDIUS_MAX_USAGES; ++i) {
                    const uint16_t id = e.data.usages.usages[i].id;
                    if (id < 8) mask = static_cast<uint8_t>(mask | (1u << id));
                }
                std::lock_guard<std::mutex> g(m_);
                st_.physButtons = mask;
                if (e.data.usages.direction != MEDIUS_DIRECTION_BOTH) ++st_.physButtonEvents;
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
    std::function<void(int, int, int, int, int64_t)> onHand_;
    HandModel model_;
    bool tailSet_ = false;
    bool optSaved_ = false;
    MediusBearing savedBearing_{};
    MediusRenderStatus savedRender_{};
    bool savedRideOn_ = false;
    uint32_t savedRideMs_ = 0;
};

}  // namespace medius_ref
