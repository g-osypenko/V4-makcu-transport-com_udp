// pad_controls_test.cpp - самопроверка эталона геймпада (makcu_gamepad_raw_transport.h) по COM. Аналог controls_test мыши.
// Что дошло до Windows, проверяется по XInput (Raw Input / XInput на ПК - только в тестах, правило владельца 6).
//
//   pad_controls_test.exe [--port COM5] [фазы...]       без фаз: --buttons --stick
//     --buttons      ГЕЙМПАД НЕ ТРОГАТЬ. tap() каждой кнопки (A B X Y, крестовина, бамперы, нажатия стиков, BACK, START)
//                    и триггеров (RT 1023, LT 512); удержание A 1.5 с. Зачёт: нажатие дошло, задержка < 30 мс,
//                    длительность 80 ± 12 мс, удержание без разрывов, физика 0x54 инжекта не видит.
//     --stick        ПРАВЫЙ СТИК НЕ ТРОГАТЬ. 8 направлений радиусом 12000 по 300 мс, удержание 3 с неизменной цели (повтор
//                    раз в 250 мс, ревизия 4), отпускание нулями. Зачёт: Windows = цель ± 64, после отпускания = рука.
//     --hand S       S секунд ЖАТЬ КНОПКИ И ТРИГГЕРЫ (по одной, не быстрее ~5 раз в секунду). Счётчик нажатий транспорта
//                    (физика 0x54) против нажатий в Windows.
//     --mix S        S секунд ВОДИТЬ ПРАВЫЙ СТИК во все стороны. Смешивание с рукой (ревизия 5, setStickMix): по S/3 с
//                    Replace (медленный круг - рука отрезана), Weighted 0.5 к точке (12000, 0), Add +6000 по X.
//                    Зачёт: Weighted - оценка веса 0.5 ± 0.1; Add - добавка 6000 ± 600; Replace - выход = цель.
//     --reconnect S  удержание A + стик (8000, 0); по сигналу ВЫДЕРНУТЬ USB2 на 3-5 с и вставить обратно (ждёт S секунд).
//                    Зачёт: обрыв замечен, плата сама отпустила всё (сторож 1 с), после возврата команды снова доходят.
//     --soak MIN     MIN минут эпизодов «0.6 с круг стиком / 1.4 с отпущено» на 200 командах/с (рабочий режим).
//                    ПРАВЫЙ СТИК НЕ ТРОГАТЬ, левый качать раз в 10 с (по радио GameSir засыпает). Строка раз в 60 с.
//                    Зачёт: отказов геймпада, зависаний, обрывов 0.
//     --all          --buttons --stick --hand 20 --mix 30
//   --smoothing off|fixed|auto   поставить сглаживание платы на время теста (APPLY без SAVE, close() вернёт)
//   --stream [MS]                физика потоком 0x73 / 0x74 вместо опроса 0x54
//   --buffer MS                  буфер сглаживания платы (1..64) вместе с --smoothing (например fixed --buffer 1)
//   --poll US                    период опроса 0x54 (500..10000 мкс; по умолчанию 4000) - свежесть руки для --mix
//
// Перед запуском: Steam закрыт (раскладка рабочего стола превращает нажатия в клики и Enter), GameSir Connect закрыт,
// рядом окно ..\pad_probes\pad_probe_view.exe --rate 0 --keepalive --dur S (COM не занимает). Код выхода: 0 - всё
// зачётно и в порядке, 1 - есть ошибки, 2 - ключи, 3 - есть незачётные фазы (рука не работала), ошибок нет.
//
// Сборка: build_example.bat
#include "makcu_gamepad_raw_transport.h"

#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using Q = makcu::detail::Qpc;
using makcu::MakcuControlId;
using Tx = makcu::GamepadRawTransport;

// ---- XInput (только для проверки) ---------------------------------------------------------------
#pragma pack(push, 1)
struct XState {
    DWORD pkt;
    WORD buttons;
    BYTE lt, rt;
    SHORT lx, ly, rx, ry;
};
#pragma pack(pop)
using XGetState = DWORD(WINAPI*)(DWORD, XState*);

struct Xi {
    int64_t t = 0;
    uint32_t pkt = 0;
    uint16_t buttons = 0;
    uint8_t lt = 0, rt = 0;
    int16_t rx = 0, ry = 0;  // как в XInput: +Y ВВЕРХ
};

std::mutex g_xiMx;
Xi g_xiLast;
std::vector<Xi> g_xiLog;
bool g_xiLogOn = false;
std::atomic<bool> g_stop{false}, g_xiOk{false};
std::atomic<uint64_t> g_xiPackets{0};

void xinputLoop() {
    HMODULE dll = LoadLibraryA("xinput1_4.dll");
    if (!dll) dll = LoadLibraryA("xinput9_1_0.dll");
    if (!dll) return;
    const auto get = reinterpret_cast<XGetState>(reinterpret_cast<void*>(GetProcAddress(dll, "XInputGetState")));
    if (!get) return;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    int slot = -1;
    uint32_t lastPkt = 0;
    bool have = false;
    while (!g_stop.load(std::memory_order_relaxed)) {
        XState s{};
        if (slot < 0) {
            for (DWORD i = 0; i < 4; ++i) {
                if (get(i, &s) == ERROR_SUCCESS) {
                    slot = static_cast<int>(i);
                    break;
                }
            }
            if (slot < 0) {
                g_xiOk = false;
                Sleep(50);
                continue;
            }
        } else if (get(static_cast<DWORD>(slot), &s) != ERROR_SUCCESS) {
            slot = -1;
            g_xiOk = false;
            continue;
        }
        g_xiOk = true;
        if (!have || s.pkt != lastPkt) {
            have = true;
            lastPkt = s.pkt;
            g_xiPackets.fetch_add(1, std::memory_order_relaxed);
            const Xi x{Q::now(), s.pkt, s.buttons, s.lt, s.rt, s.rx, s.ry};
            std::lock_guard<std::mutex> lock(g_xiMx);
            g_xiLast = x;
            if (g_xiLogOn) g_xiLog.push_back(x);
        }
        const int64_t until = Q::now() + Q::fromUs(120.0);
        while (Q::now() < until) YieldProcessor();
    }
}
Xi xiNow() {
    std::lock_guard<std::mutex> lock(g_xiMx);
    return g_xiLast;
}
void xiLogStart() {
    std::lock_guard<std::mutex> lock(g_xiMx);
    g_xiLog.clear();
    g_xiLog.push_back(g_xiLast);  // состояние на начало
    g_xiLog.back().t = Q::now();
    g_xiLogOn = true;
}
std::vector<Xi> xiLogTake() {
    std::lock_guard<std::mutex> lock(g_xiMx);
    g_xiLogOn = false;
    return std::move(g_xiLog);
}

void sleepMs(double ms) {
    const int64_t until = Q::now() + Q::fromUs(ms * 1000.0);
    while (Q::now() < until) {
        if (Q::toUs(until - Q::now()) > 3000.0) Sleep(1);
        else YieldProcessor();
    }
}
double msSince(int64_t t) { return Q::toUs(Q::now() - t) / 1000.0; }
double toMs(int64_t dt) { return Q::toUs(dt) / 1000.0; }

void beep1() { Beep(1000, 180); }
void beep2() {
    Beep(1000, 180);
    Sleep(120);
    Beep(1000, 180);
}

bool processRunning(const wchar_t* exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
        if (_wcsicmp(e.szExeFile, exe) == 0) {
            found = true;
            break;
        }
    }
    CloseHandle(snap);
    return found;
}

// Итоги фаз
int g_fail = 0, g_notCounted = 0;
void verdict(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? "OK" : "ОШИБКА", what);
    if (!ok) ++g_fail;
}
void notCounted(const char* why) {
    std::printf("  [НЕ ЗАЧЁТНО] %s\n", why);
    ++g_notCounted;
}
void hint(const char* text) { std::printf("\n>>> РУКА: %s\n", text); }

// ---- кнопки ----------------------------------------------------------------------------------
struct BtnMap {
    MakcuControlId id;
    uint16_t xmask;  // 0 - триггер
    const char* name;
};
const BtnMap kButtons[] = {
    {MakcuControlId::South, 0x1000, "A"},          {MakcuControlId::East, 0x2000, "B"},
    {MakcuControlId::West, 0x4000, "X"},           {MakcuControlId::North, 0x8000, "Y"},
    {MakcuControlId::DpadUp, 0x0001, "D-вверх"},   {MakcuControlId::DpadDown, 0x0002, "D-вниз"},
    {MakcuControlId::DpadLeft, 0x0004, "D-влево"}, {MakcuControlId::DpadRight, 0x0008, "D-вправо"},
    {MakcuControlId::LeftShoulder, 0x0100, "LB"},  {MakcuControlId::RightShoulder, 0x0200, "RB"},
    {MakcuControlId::LeftStickButton, 0x0040, "L3"}, {MakcuControlId::RightStickButton, 0x0080, "R3"},
    {MakcuControlId::Select, 0x0020, "BACK"},      {MakcuControlId::Start, 0x0010, "START"},
};

bool xiDown(const Xi& x, const BtnMap& b, int trigThr) {
    if (b.xmask) return (x.buttons & b.xmask) != 0;
    const int v = b.id == MakcuControlId::LeftTrigger ? x.lt : x.rt;
    return v >= trigThr;
}

uint32_t physPressTotal(const Tx& tx) {
    uint32_t n = 0;
    for (int id = 0; id < makcu::kPadControlCount; ++id) n += tx.pressCount(static_cast<MakcuControlId>(id));
    return n;
}

void phaseButtons(Tx& tx) {
    std::printf("\n== --buttons: tap() каждой кнопки и триггера, проверка по XInput ==\n");
    hint("ГЕЙМПАД НЕ ТРОГАТЬ (кнопки жмёт программа)");
    if (processRunning(L"steam.exe")) std::printf("  [!] Steam запущен: раскладка рабочего стола может превратить нажатия в клики и Enter. Лучше закрыть.\n");
    sleepMs(1500);
    const uint32_t phys0 = physPressTotal(tx);
    {
        // Ревизия 5: 4122 отклоняет SET 0x40 с битом START (FF) - целиком, вместе со стиком. Транспорт после первого
        // отказа бит вырезает. Проверка: круг стиком (1 оборот в с, команда раз в 5 мс) и tap(START) 200 мс посреди -
        // стик в Windows не должен вставать дольше ~25 мс.
        const double kPi = 3.14159265358979323846;
        const int64_t c0 = Q::now();
        auto circleAt = [&] {
            const double a = 2.0 * kPi * msSince(c0) / 1000.0;
            tx.setRightStick(static_cast<int16_t>(std::lround(10000.0 * std::cos(a))), static_cast<int16_t>(std::lround(10000.0 * std::sin(a))));
        };
        while (msSince(c0) < 300.0) {
            circleAt();
            tx.waitCommand(20);
        }
        xiLogStart();
        const int64_t w0 = Q::now();
        tx.tap(MakcuControlId::Start, 200);
        while (msSince(w0) < 400.0) {
            circleAt();
            tx.waitCommand(20);
        }
        const auto log = xiLogTake();
        tx.releaseRightStick(200);
        double gapMax = 0;
        int64_t lastChange = w0;
        int lastRx = log.empty() ? 0 : log.front().rx;
        for (const Xi& x : log) {
            if (x.t <= w0) continue;
            if (x.rx != lastRx) {
                gapMax = std::max(gapMax, toMs(x.t - lastChange));
                lastChange = x.t;
                lastRx = x.rx;
            }
        }
        char what[200];
        std::snprintf(what, sizeof(what), "круг стиком + tap(START) 200 мс: стик в Windows стоял не дольше %.1f мс (START плата %s)", gapMax,
            tx.controlRejected(MakcuControlId::Start) ? "отклоняет, транспорт вырезал бит" : "приняла");
        verdict(gapMax < 25.0, what);
        sleepMs(300);
    }
    int okCount = 0, total = 0;
    double latMax = 0.0, durErrMax = 0.0;
    auto one = [&](const BtnMap& b, uint16_t trigValue, int expectRaw) {
        ++total;
        const int holdMs = 80;
        xiLogStart();
        const int64_t t0 = Q::now();
        tx.tap(b.id, holdMs, trigValue);
        sleepMs(320);
        const auto log = xiLogTake();
        const int thr = expectRaw > 0 ? std::max(1, expectRaw / 2) : 0;
        int64_t tDown = 0, tUp = 0;
        int peak = 0;
        for (const Xi& x : log) {
            if (x.t < t0) continue;
            if (!b.xmask) peak = std::max<int>(peak, b.id == MakcuControlId::LeftTrigger ? x.lt : x.rt);
            const bool d = xiDown(x, b, thr);
            if (!tDown && d) tDown = x.t;
            else if (tDown && !tUp && !d) tUp = x.t;
        }
        char line[200];
        bool ok = tDown && tUp;
        double lat = 0, dur = 0;
        if (ok) {
            lat = toMs(tDown - t0);
            dur = toMs(tUp - tDown);
            latMax = std::max(latMax, lat);
            durErrMax = std::max(durErrMax, std::fabs(dur - holdMs));
            ok = lat < 30.0 && std::fabs(dur - holdMs) <= 12.0 && (b.xmask || std::abs(peak - expectRaw) <= 2);
        }
        if (b.xmask) std::snprintf(line, sizeof(line), "%-9s задержка %5.1f мс, длительность %5.1f мс%s", b.name, lat, dur, tDown ? "" : "  - НАЖАТИЯ В WINDOWS НЕТ");
        else std::snprintf(line, sizeof(line), "%-9s задержка %5.1f мс, длительность %5.1f мс, значение %d (ждём %d)%s", b.name, lat, dur, peak, expectRaw, tDown ? "" : "  - НАЖАТИЯ В WINDOWS НЕТ");
        if (!tDown && tx.controlRejected(b.id)) {
            // Свойство прошивки, а не ошибка транспорта: плата ответила FF, транспорт бит вырезал.
            std::printf("  [ОТКАЗ ПЛАТЫ] %-9s плата не принимает этот контрол (FF на SET 0x40), транспорт его не шлёт\n", b.name);
            ++okCount;
            sleepMs(150);
            return;
        }
        std::printf("  [%s] %s\n", ok ? "OK" : "ОШИБКА", line);
        if (ok) ++okCount;
        else ++g_fail;
        sleepMs(150);
    };
    for (const BtnMap& b : kButtons) one(b, makcu::kPadTriggerMax, 0);
    one({MakcuControlId::RightTrigger, 0, "RT 1023"}, 1023, 255);
    one({MakcuControlId::LeftTrigger, 0, "LT 512"}, 512, 128);  // 512 * 255 / 1023 = 127.6
    std::printf("  итого %d из %d, задержка до %.1f мс, ошибка длительности до %.1f мс\n", okCount, total, latMax, durErrMax);

    // Удержание: повтор раз в 250 мс (ревизия 4), сторож платы 1 с - кнопка не должна отпускаться.
    xiLogStart();
    const int64_t h0 = Q::now();
    tx.setButton(MakcuControlId::South, true);
    sleepMs(1500);
    tx.setButton(MakcuControlId::South, false);
    sleepMs(200);
    const auto log = xiLogTake();
    int64_t first = 0, last = 0;
    int breaks = 0;
    bool prev = false;
    for (const Xi& x : log) {
        if (x.t < h0) continue;
        const bool d = (x.buttons & 0x1000) != 0;
        if (d && !first) first = x.t;
        if (d) last = x.t;
        if (first && prev && !d && toMs(x.t - h0) < 1450.0) ++breaks;
        prev = d;
    }
    const double held = first ? toMs(last - first) : 0.0;
    char what[160];
    std::snprintf(what, sizeof(what), "удержание A 1.5 с: держалась %.0f мс, разрывов %d", held, breaks);
    verdict(first && held > 1400.0 && breaks == 0, what);
    const uint32_t phys1 = physPressTotal(tx);
    std::snprintf(what, sizeof(what), "физика 0x54 инжекта не видит (нажатий руки за фазу %u; не 0 - кто-то жал кнопки)", phys1 - phys0);
    verdict(phys1 == phys0, what);
}

// ---- стик ------------------------------------------------------------------------------------
void phaseStick(Tx& tx) {
    std::printf("\n== --stick: правый стик, 8 направлений, удержание 3 с, отпускание ==\n");
    hint("ПРАВЫЙ СТИК НЕ ТРОГАТЬ");
    sleepMs(1500);
    const double kPi = 3.14159265358979323846;
    int ok8 = 0;
    for (int k = 0; k < 8; ++k) {
        const double a = k * kPi / 4.0;
        const int16_t tx_ = static_cast<int16_t>(std::lround(12000.0 * std::cos(a)));
        const int16_t ty_ = static_cast<int16_t>(std::lround(12000.0 * std::sin(a)));  // плата: +Y вниз
        tx.setRightStick(tx_, ty_);
        sleepMs(300);
        const Xi x = xiNow();
        const int ex = tx_, ey = makcu::padToXInputY(ty_);
        const bool ok = std::abs(x.rx - ex) <= 64 && std::abs(x.ry - ey) <= 64;
        std::printf("  [%s] цель (%6d, %6d) -> Windows (%6d, %6d), ждём (%6d, %6d)\n", ok ? "OK" : "ОШИБКА", tx_, ty_, x.rx, x.ry, ex, ey);
        if (ok) ++ok8;
        else ++g_fail;
    }
    // Удержание неизменной цели 3 с: транспорт повторяет её раз в 250 мс, сторож платы - 1 с.
    tx.setRightStick(12000, -1);
    sleepMs(200);
    xiLogStart();
    sleepMs(3000);
    auto log = xiLogTake();
    int lo = 32767, hi = -32768;
    for (const Xi& x : log) {
        lo = std::min<int>(lo, x.rx);
        hi = std::max<int>(hi, x.rx);
    }
    char what[200];
    std::snprintf(what, sizeof(what), "удержание (12000, 0) 3 с: Windows X от %d до %d, пакетов %zu", lo, hi, log.size());
    verdict(!log.empty() && lo >= 12000 - 64 && hi <= 12000 + 64, what);
    // Отпускание: выход возвращается к руке.
    const bool released = tx.releaseRightStick(200);
    sleepMs(200);
    const Xi x = xiNow();
    const makcu::PadPhysical p = tx.physical();
    const int hx = p.rx, hy = makcu::padToXInputY(p.ry);
    std::snprintf(what, sizeof(what), "отпускание: подтверждение GET 0x40 %s; Windows (%d, %d), рука (%d, %d)", released ? "да" : "НЕТ", x.rx, x.ry, hx, hy);
    verdict(released && std::abs(x.rx - hx) <= 600 && std::abs(x.ry - hy) <= 600, what);
    std::printf("  направлений %d из 8\n", ok8);
}

// ---- рука: кнопки ----------------------------------------------------------------------------
void phaseHand(Tx& tx, double sec) {
    std::printf("\n== --hand %.0f: нажатия руки - транспорт (0x54) против Windows ==\n", sec);
    hint("ЖМИ КНОПКИ И ТРИГГЕРЫ по одной (A B X Y, крестовина, бамперы, триггеры), не быстрее ~5 раз в секунду");
    beep2();
    struct Row {
        BtnMap b;
        uint32_t phys0 = 0;
        int xi = 0;
        bool prev = false;
    };
    std::vector<Row> rows;
    for (const BtnMap& b : kButtons) rows.push_back({b});
    rows.push_back({{MakcuControlId::LeftTrigger, 0, "LT"}});
    rows.push_back({{MakcuControlId::RightTrigger, 0, "RT"}});
    for (Row& r : rows) r.phys0 = tx.pressCount(r.b.id);
    const int64_t end = Q::now() + Q::fromUs(sec * 1e6);
    uint32_t lastPkt = 0;
    while (Q::now() < end) {
        const Xi x = xiNow();
        if (x.pkt != lastPkt) {
            lastPkt = x.pkt;
            for (Row& r : rows) {
                const bool d = xiDown(x, r.b, 128);  // 128 из 255 = 512 из 1023 (kPadTriggerDown)
                if (d && !r.prev) ++r.xi;
                r.prev = d;
            }
        }
        Sleep(1);
    }
    sleepMs(100);
    int pressed = 0, mismatch = 0;
    for (const Row& r : rows) {
        const int ph = static_cast<int>(tx.pressCount(r.b.id) - r.phys0);
        if (!ph && !r.xi) continue;
        ++pressed;
        const bool ok = ph == r.xi;
        if (!ok) ++mismatch;
        std::printf("  [%s] %-9s транспорт %d, Windows %d\n", ok ? "OK" : "ОШИБКА", r.b.name, ph, r.xi);
    }
    if (pressed == 0) notCounted("нажатий не было");
    else {
        char what[120];
        std::snprintf(what, sizeof(what), "нажатых контролов %d, расхождений %d", pressed, mismatch);
        verdict(mismatch == 0, what);
    }
}

// ---- смешивание с рукой ----------------------------------------------------------------------
struct HandRow {
    int64_t t;
    int hx, hy;  // рука, координаты платы (+Y вниз)
    int gx, gy;  // цель / добавка
};
// Значение ряда на момент at (последняя строка не позже at).
const HandRow* rowAt(const std::vector<HandRow>& v, int64_t at) {
    auto it = std::upper_bound(v.begin(), v.end(), at, [](int64_t a, const HandRow& r) { return a < r.t; });
    if (it == v.begin()) return nullptr;
    return &*(it - 1);
}
double median(std::vector<double> v) {
    if (v.empty()) return NAN;
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
    return v[v.size() / 2];
}

// Одна под-фаза: mode, цель (gx, gy) или круг (circle), длительность. Возвращает пары «выход Windows / рука в момент t-L».
struct MixResult {
    double handTravel = 0;   // путь руки по X+Y, единицы
    double estimate = NAN;   // Weighted: вес; Add: добавка по X; Replace: медиана |выход - цель| по X
    double lagMs = 0;        // лучшее запаздывание выхода за рукой
    size_t samples = 0;
};
MixResult runMix(Tx& tx, Tx::StickMix mode, double weight, double sec, bool circle, int gx, int gy) {
    tx.setStickMix(mode, weight);
    std::vector<HandRow> hand;
    hand.reserve(static_cast<size_t>(sec * 300) + 16);
    const double kPi = 3.14159265358979323846;
    xiLogStart();
    const int64_t t0 = Q::now();
    int lastHx = 0, lastHy = 0;
    bool haveLast = false;
    MixResult res;
    while (msSince(t0) < sec * 1000.0) {
        int cx = gx, cy = gy;
        if (circle) {
            const double a = 2.0 * kPi * 0.25 * msSince(t0) / 1000.0;  // 0.25 оборота в с
            cx = static_cast<int>(std::lround(12000.0 * std::cos(a)));
            cy = static_cast<int>(std::lround(12000.0 * std::sin(a)));
        }
        tx.setRightStick(static_cast<int16_t>(cx), static_cast<int16_t>(cy));
        tx.waitCommand(20);
        const makcu::PadPhysical p = tx.physical();
        hand.push_back({Q::now(), p.rx, p.ry, cx, cy});
        if (haveLast) res.handTravel += std::abs(p.rx - lastHx) + std::abs(p.ry - lastHy);
        haveLast = true;
        lastHx = p.rx;
        lastHy = p.ry;
    }
    const auto log = xiLogTake();
    tx.releaseRightStick(100);
    tx.setStickMix(Tx::StickMix::Replace);
    // Перебор запаздывания L 0..40 мс: выход Windows в момент t сравнивается с рукой и целью в момент t - L.
    double bestSpread = 1e18;
    for (int L = 0; L <= 40; L += 2) {
        std::vector<double> est;
        for (const Xi& x : log) {
            if (x.t < t0 + Q::fromUs(150000.0)) continue;  // первые 150 мс - вход
            const HandRow* r = rowAt(hand, x.t - Q::fromUs(L * 1000.0));
            if (!r) continue;
            const double out = x.rx;
            if (mode == Tx::StickMix::Weighted) {
                const double d = r->gx - r->hx;
                if (std::fabs(d) < 6000.0) continue;
                est.push_back((out - r->hx) / d);
            } else if (mode == Tx::StickMix::Add) {
                if (std::abs(r->hx + r->gx) > 30000) continue;  // у края шкалы добавка обрезается
                est.push_back(out - r->hx);
            } else {
                est.push_back(std::fabs(out - r->gx));
            }
        }
        if (est.size() < 20) continue;
        const double m = median(est);
        std::vector<double> dev;
        for (double e : est) dev.push_back(std::fabs(e - m));
        const double spread = median(dev) / (mode == Tx::StickMix::Weighted ? 1.0 : 1000.0);
        if (spread < bestSpread) {
            bestSpread = spread;
            res.estimate = m;
            res.lagMs = L;
            res.samples = est.size();
        }
    }
    return res;
}

void phaseMix(Tx& tx, double sec) {
    std::printf("\n== --mix %.0f: смешивание инжекта с рукой (setStickMix, ревизия 5) ==\n", sec);
    hint("ВОДИ ПРАВЫЙ СТИК во все стороны, плавно и широко, всё время фазы");
    beep2();
    sleepMs(1500);
    const double part = sec / 3.0;
    char what[220];
    std::printf("  1/3 Replace, %.0f с: программа ведёт медленный круг, рука должна быть отрезана\n", part);
    MixResult r = runMix(tx, Tx::StickMix::Replace, 1.0, part, true, 0, 0);
    if (r.handTravel < 60000.0) notCounted("Replace: рука почти не двигалась");
    else {
        std::snprintf(what, sizeof(what), "Replace: медиана |выход - цель| по X %.0f (запаздывание %.0f мс, отсчётов %zu), путь руки %.0f", r.estimate, r.lagMs, r.samples, r.handTravel);
        verdict(r.estimate < 600.0, what);
    }
    std::printf("  2/3 Weighted 0.5 к точке (12000, 0), %.0f с: выход = рука + 0.5 * (цель - рука)\n", part);
    r = runMix(tx, Tx::StickMix::Weighted, 0.5, part, false, 12000, -1);
    if (r.handTravel < 60000.0 || std::isnan(r.estimate)) notCounted("Weighted: рука почти не двигалась (или мало отсчётов с |цель - рука| > 6000)");
    else {
        std::snprintf(what, sizeof(what), "Weighted: оценка веса %.3f (ждём 0.5; запаздывание %.0f мс, отсчётов %zu), путь руки %.0f", r.estimate, r.lagMs, r.samples, r.handTravel);
        verdict(std::fabs(r.estimate - 0.5) <= 0.1, what);
    }
    std::printf("  3/3 Add +6000 по X, %.0f с: выход = рука + (6000, 0)\n", part);
    r = runMix(tx, Tx::StickMix::Add, 1.0, part, false, 6000, 0);
    if (r.handTravel < 60000.0 || std::isnan(r.estimate)) notCounted("Add: рука почти не двигалась");
    else {
        std::snprintf(what, sizeof(what), "Add: добавка по X %.0f (ждём 6000; запаздывание %.0f мс, отсчётов %zu), путь руки %.0f", r.estimate, r.lagMs, r.samples, r.handTravel);
        verdict(std::fabs(r.estimate - 6000.0) <= 600.0, what);
    }
}

// ---- переподключение -------------------------------------------------------------------------
bool waitXi(double ms, bool wantA, int wantRx, int tol) {
    const int64_t end = Q::now() + Q::fromUs(ms * 1000.0);
    while (Q::now() < end) {
        const Xi x = xiNow();  // геймпада в Windows нет - последний снимок застыл, ему не верить (2026-11-25)
        if (g_xiOk.load() && ((x.buttons & 0x1000) != 0) == wantA && std::abs(x.rx - wantRx) <= tol) return true;
        Sleep(2);
    }
    return false;
}

void phaseReconnect(Tx& tx, double sec) {
    std::printf("\n== --reconnect %.0f: обрыв USB2 при удержании A и стика ==\n", sec);
    hint("ГЕЙМПАД НЕ ТРОГАТЬ; по двойному сигналу ВЫДЕРНИ USB2 (средний разъём платы) на 3-5 с и вставь обратно");
    sleepMs(1500);
    tx.setButton(MakcuControlId::South, true);
    tx.setRightStick(8000, -1);
    if (!waitXi(1000, true, 8000, 64)) {
        verdict(false, "до обрыва: удержание A и стик (8000, 0) не дошли до Windows");
        tx.releaseButtons();
        tx.releaseRightStick(100);
        return;
    }
    std::printf("  удержание A и стик (8000, 0) дошли. ВЫДЕРНИ USB2 сейчас (жду %.0f с)\n", sec);
    beep2();
    const auto s0 = tx.stats();
    const int64_t end = Q::now() + Q::fromUs(sec * 1e6);
    int64_t tLost = 0, tBoardFree = 0, tBack = 0, tXiGone = 0;
    while (Q::now() < end) {
        const auto s = tx.stats();
        if (!tXiGone && !g_xiOk.load()) {
            tXiGone = Q::now();
            std::printf("  [!] геймпад ПРОПАЛ из Windows (XInput)%s\n", tLost ? " после обрыва COM" : "");
        }
        if (!tLost && s.linkLost > s0.linkLost) {
            tLost = Q::now();
            std::printf("  обрыв замечен транспортом\n");
        }
        if (tLost && !tBoardFree && g_xiOk.load()) {
            const Xi x = xiNow();
            if (!(x.buttons & 0x1000) && std::abs(x.rx - 8000) > 2000) {
                tBoardFree = Q::now();
                std::printf("  плата отпустила A и стик через %.0f мс после обрыва (Windows X %d)\n", toMs(tBoardFree - tLost), x.rx);
            }
        }
        if (tLost && s.reconnects > s0.reconnects) {
            tBack = Q::now();
            std::printf("  связь восстановлена через %.1f с после обрыва\n", toMs(tBack - tLost) / 1000.0);
            break;
        }
        Sleep(5);
    }
    char what[200];
    if (!tLost) {
        const auto s = tx.stats();
        if (s.padDrops > s0.padDrops)  // 2026-11-25: выдернули USB3 (донгл) вместо USB2 - геймпад пропал, COM жив
            std::printf("  геймпад пропадал с платы на %.1f с, а связь по COM - нет: похоже, выдернули USB3 (донгл, правый разъём), а не USB2."
                        " Транспорт пережил это сам (команды на паузе, потом продолжились)\n", s.lastPadDownMs / 1000.0);
        notCounted("обрыва не было: USB2 не выдёргивали");
        tx.releaseButtons();
        tx.releaseRightStick(100);
        return;
    }
    verdict(tXiGone == 0, "геймпад пережил обрыв USB2 (не пропал из Windows)");
    if (tXiGone) {
        // 2026-11-25, 4122: выдернули USB2 - плата потеряла и донгл на USB3 (kinds 00, R:-), сама не подняла. Проверки по
        // XInput дальше бессмысленны: снимок застыл.
        std::printf("  геймпад пропал через %.0f мс после обрыва COM; плата: %s. Дальше по XInput не проверяю\n", tLost ? toMs(tXiGone - tLost) : 0.0,
            tx.controllerKind() ? "геймпад видит" : "геймпада НЕТ (kinds без геймпада)");
        verdict(tBack != 0, "связь по COM восстановилась сама");
        tx.releaseButtons();
        tx.releaseRightStick(200);
        return;
    }
    std::snprintf(what, sizeof(what), "плата сама отпустила всё во время обрыва (сторож 1 с): %s", tBoardFree ? "да" : "НЕТ");
    verdict(tBoardFree != 0, what);
    verdict(tBack != 0, "связь восстановилась сама");
    if (!tBack) return;
    // После восстановления транспорт снимает перехват и отпускает кнопки (цель устарела) - вызывающий задаёт заново.
    sleepMs(300);
    const Xi x0 = xiNow();
    std::snprintf(what, sizeof(what), "после возврата перехват снят: A %s, Windows X %d", (x0.buttons & 0x1000) ? "НАЖАТА" : "отпущена", x0.rx);
    verdict(!(x0.buttons & 0x1000) && std::abs(x0.rx - 8000) > 2000, what);
    tx.setButton(MakcuControlId::South, true);
    tx.setRightStick(8000, -1);
    verdict(waitXi(1500, true, 8000, 64), "после возврата новые команды доходят (A и стик 8000)");
    tx.releaseButtons();
    tx.releaseRightStick(200);
    verdict(waitXi(500, false, tx.physical().rx, 600), "после возврата отпускание доходит");
}

// ---- долгий прогон эпизодами -----------------------------------------------------------------
void phaseSoak(Tx& tx, double minutes) {
    std::printf("\n== --soak %.0f: эпизоды 0.6 с круг / 1.4 с отпущено, 200 команд/с ==\n", minutes);
    hint("ПРАВЫЙ СТИК НЕ ТРОГАТЬ; раз в 10 с качни ЛЕВЫЙ стик (иначе GameSir по радио засыпает)");
    beep1();
    sleepMs(1500);
    const auto s0 = tx.stats();
    const uint64_t xi0 = g_xiPackets.load();
    const int64_t t0 = Q::now(), end = t0 + Q::fromUs(minutes * 60e6);
    int64_t nextLine = t0 + Q::fromUs(60e6);
    uint64_t episodes = 0, xiLine = xi0, newLine = s0.newSamples;
    const double kPi = 3.14159265358979323846;
    while (Q::now() < end) {
        const int64_t e0 = Q::now();
        ++episodes;
        while (msSince(e0) < 600.0) {
            const double a = 2.0 * kPi * msSince(e0) / 1000.0;
            tx.setRightStick(static_cast<int16_t>(std::lround(10000.0 * std::cos(a))), static_cast<int16_t>(std::lround(10000.0 * std::sin(a))));
            tx.waitCommand(20);
        }
        tx.releaseRightStick();
        while (msSince(e0) < 2000.0) Sleep(5);
        if (Q::now() >= nextLine) {
            nextLine += Q::fromUs(60e6);
            const auto s = tx.stats();
            const uint64_t xi = g_xiPackets.load();
            std::printf("  %4.0f с: эпизодов %llu | Windows %.0f пак/с, новых отчётов на плате %.0f/с | команд %llu, отказов геймпада %llu, зависаний %llu, бурь %llu, обрывов %llu%s%s\n",
                msSince(t0) / 1000.0, static_cast<unsigned long long>(episodes), (xi - xiLine) / 60.0, (s.newSamples - newLine) / 60.0,
                static_cast<unsigned long long>(s.stickCommands - s0.stickCommands), static_cast<unsigned long long>(s.padDrops - s0.padDrops),
                static_cast<unsigned long long>(s.padStalls - s0.padStalls), static_cast<unsigned long long>(s.storms - s0.storms),
                static_cast<unsigned long long>(s.linkLost - s0.linkLost), s.padStalled ? " | ГЕЙМПАД ЗАВИС: перезапусти геймпад" : "",
                s.padAbsent ? " | ГЕЙМПАДА НЕТ" : "");
            xiLine = xi;
            newLine = s.newSamples;
        }
    }
    tx.releaseRightStick(200);
    const auto s = tx.stats();
    char what[240];
    std::snprintf(what, sizeof(what), "%.0f мин, эпизодов %llu: отказов геймпада %llu, зависаний %llu, обрывов связи %llu, отказов 0x40 %llu", minutes,
        static_cast<unsigned long long>(episodes), static_cast<unsigned long long>(s.padDrops - s0.padDrops), static_cast<unsigned long long>(s.padStalls - s0.padStalls),
        static_cast<unsigned long long>(s.linkLost - s0.linkLost), static_cast<unsigned long long>(s.stickRejects - s0.stickRejects));
    verdict(s.padDrops == s0.padDrops && s.padStalls == s0.padStalls && s.linkLost == s0.linkLost, what);
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string port;
    bool buttons = false, stick = false;
    double handSec = 0, mixSec = 0, reconnectSec = 0, soakMin = 0;
    int smoothing = -1, streamMs = 0, bufferMs = -1;
    double pollUs = 0;
    bool bad = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--port" && more) port = argv[++i];
        else if (a == "--buttons") buttons = true;
        else if (a == "--stick") stick = true;
        else if (a == "--hand" && more) handSec = std::atof(argv[++i]);
        else if (a == "--mix" && more) mixSec = std::atof(argv[++i]);
        else if (a == "--reconnect" && more) reconnectSec = std::atof(argv[++i]);
        else if (a == "--soak" && more) soakMin = std::atof(argv[++i]);
        else if (a == "--all") {
            buttons = stick = true;
            handSec = 20;
            mixSec = 30;
        } else if (a == "--stream") streamMs = (more && std::isdigit(static_cast<unsigned char>(argv[i + 1][0]))) ? std::atoi(argv[++i]) : 1;
        else if (a == "--buffer" && more) bufferMs = std::atoi(argv[++i]);
        else if (a == "--poll" && more) pollUs = std::atof(argv[++i]);
        else if (a == "--smoothing" && more) {
            const std::string m = argv[++i];
            smoothing = m == "off" ? 0 : m == "fixed" ? 1 : m == "auto" ? 2 : -2;
            bad = smoothing == -2;
        } else bad = true;
    }
    if (bad) {
        std::printf("pad_controls_test.exe [--port COM5] [--buttons] [--stick] [--hand S] [--mix S] [--reconnect S] [--soak MIN] [--all]\n"
                    "                      [--smoothing off|fixed|auto [--buffer MS]] [--stream [MS]] [--poll US]\n");
        return 2;
    }
    if (!buttons && !stick && handSec <= 0 && mixSec <= 0 && reconnectSec <= 0 && soakMin <= 0) buttons = stick = true;

    std::thread xi(xinputLoop);
    Tx tx;
    if (streamMs > 0) tx.setPhysicalSource(Tx::PhysicalSource::Stream, streamMs);
    if (bufferMs > 0) tx.setSmoothingBuffer(bufferMs);  // уходит вместе с setSmoothing()
    if (smoothing >= 0) tx.setSmoothing(static_cast<uint8_t>(smoothing));
    if (pollUs > 0) tx.setPhysicalPollUs(pollUs);
    std::string error;
    if (!tx.open(port, error)) {
        std::printf("[-] %s\n", error.c_str());
        g_stop = true;
        xi.join();
        return 1;
    }
    std::printf("[+] %s\n", tx.info().c_str());
    const int64_t w0 = Q::now();
    while ((tx.controllerKind() == 0 || !tx.physical().live) && msSince(w0) < 10000.0) Sleep(20);
    while (!g_xiOk.load() && msSince(w0) < 10000.0) Sleep(20);
    const makcu::PadSettings st = tx.settings();
    std::printf("    сглаживание платы %u (0 Off, 1 Fixed, 2 Auto), буфер %u мс; период команд %.0f мкс, опроса %.0f мкс; XInput %s\n", st.interpolation, st.bufferMs,
        tx.commandPeriodUs(), tx.physicalPollUs(), g_xiOk.load() ? "есть" : "НЕТ");
    if (tx.controllerKind() == 0 || !g_xiOk.load()) {
        std::printf("[-] %s - тест невозможен\n", tx.controllerKind() == 0 ? "плата не видит геймпад" : "Windows не видит XInput-геймпад");
        tx.close();
        g_stop = true;
        xi.join();
        return 1;
    }
    {  // частота клона в Windows (hidusbf может её снизить)
        const uint64_t a = g_xiPackets.load();
        Sleep(1000);
        std::printf("    Windows: %.0f пакетов XInput/с без инжекта (с hidusbf 250 на клоне - ~250, без - ~1000 при движении стика)\n",
            static_cast<double>(g_xiPackets.load() - a));
    }

    if (buttons) phaseButtons(tx);
    if (stick) phaseStick(tx);
    if (handSec > 0) phaseHand(tx, handSec);
    if (mixSec > 0) phaseMix(tx, mixSec);
    if (reconnectSec > 0) phaseReconnect(tx, reconnectSec);
    if (soakMin > 0) phaseSoak(tx, soakMin);

    std::printf("\n    %s\n", tx.statsLine().c_str());
    tx.close();
    if (tx.smoothingRestoreFailed()) std::printf("[!] сглаживание платы НЕ возвращено: на плате осталось заданное\n");
    g_stop = true;
    xi.join();
    std::printf("\n== ИТОГ: ошибок %d, незачётных фаз %d ==\n", g_fail, g_notCounted);
    beep1();
    return g_fail ? 1 : (g_notCounted ? 3 : 0);
}
