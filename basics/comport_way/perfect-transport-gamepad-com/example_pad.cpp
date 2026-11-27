// example_pad.cpp - пример и самопроверка makcu_gamepad_raw_transport.h + makcu_gamepad_renderer.h (COM).
//
//   example_pad.exe [--port COM5] --check        связь, прошивка, геймпад, настройки, 1 с опроса 0x54. Ничего не инжектит.
//   example_pad.exe [--port COM5] --buttons S    S секунд печатает нажатия контролов (жать кнопки, триггеры).
//   example_pad.exe [--port COM5] [--plain]      2 с круга правым стиком (радиус 12000, 1 оборот в секунду) через
//                                                PadTextureRenderer, затем отпускание нулями. --plain: чистая кривая
//                                                без рендерера. ГЕЙМПАД НЕ ТРОГАТЬ. Окна нет.
//   --smoothing off|fixed|auto                   к любому режиму: поставить сглаживание платы кодом (setSmoothing,
//                                                APPLY без SAVE). При выходе возвращается прежнее; --keep - оставить.
//   example_pad.exe [--port COM5] --tune         ревизия 6: настройки правого стика (setStickTuning) - прочитать, записать
//                                                пробный набор, перечитать, закрыть (close() возвращает), открыть заново и
//                                                сверить с исходным. Код 0 - всё сошлось, 3 - нет. Геймпад не трогать.
//   --stream [MS]                                к любому режиму: физика потоком 0x73 / 0x74 (события 0x75, период MS,
//                                                по умолчанию 1) вместо опроса 0x54 (setPhysicalSource). НА ПЛАТЕ НЕ
//                                                ПРОВЕРЕНО; первый запуск - --check --stream, затем --buttons 20 --stream.
//
// Что показывает пример:
//   1. цель задаётся раз в commandPeriodUs(): 2 мс при сглаживании платы Auto (чаще плата не берёт), 1 мс при Off,
//      и не чаще интервала геймпада (125 Гц -> 8 мс); пресет рендерера - presetForTransport() под режим и такт;
//   2. ось Y платы направлена вниз: вверх = отрицательное ry;
//   3. в конце ОБЯЗАТЕЛЬНО releaseRightStick(): без него стик остался бы зажатым.
//
// Сборка: build_example.bat
#include "makcu_gamepad_raw_transport.h"
#include "makcu_gamepad_renderer.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

using Q = makcu::detail::Qpc;

const char* controlName(int id) {
    static const char* const n[23] = {"SOUTH (A)", "EAST (B)", "WEST (X)", "NORTH (Y)", "DPAD_UP", "DPAD_DOWN", "DPAD_LEFT", "DPAD_RIGHT", "LEFT_SHOULDER",
        "RIGHT_SHOULDER", "LEFT_TRIGGER", "RIGHT_TRIGGER", "LX", "LY", "RX", "RY", "LEFT_STICK_BUTTON", "RIGHT_STICK_BUTTON", "SELECT", "START", "MODE",
        "GRIP_LEFT", "GRIP_RIGHT"};
    static char extra[16];
    if (id < 23) return n[id];
    std::snprintf(extra, sizeof(extra), "EXTRA_%d", id - 22);
    return extra;
}

using Tuning = makcu::GamepadRawTransport::StickTuning;

std::string tuningText(const Tuning& t) {
    char b[400];
    const std::string st = t.strength == Tuning::kStrengthUnset ? "не задана" : std::to_string(t.strength);
    std::snprintf(b, sizeof(b), "разброс времени %d, strength %s, inertia %d, micro %d, limit %d, разброс силы %d, угла %d, кривая %d "
        "(зона %d, анти %d, deadband %d, точки %d/%d %d/%d %d/%d)", t.timingVariance, st.c_str(), t.inertia, t.micro, t.limit,
        t.magnitudeVariance, t.angleVariance, t.curveEnabled, t.centerDeadzone, t.antiDeadzone, t.changeDeadband, t.curveIn[0], t.curveOut[0],
        t.curveIn[1], t.curveOut[1], t.curveIn[2], t.curveOut[2]);
    return b;
}

bool sameTuning(const Tuning& a, const Tuning& b) {
    bool ok = a.timingVariance == b.timingVariance && a.strength == b.strength && a.inertia == b.inertia && a.micro == b.micro && a.limit == b.limit &&
              a.magnitudeVariance == b.magnitudeVariance && a.angleVariance == b.angleVariance && a.curveEnabled == b.curveEnabled &&
              a.centerDeadzone == b.centerDeadzone && a.antiDeadzone == b.antiDeadzone && a.changeDeadband == b.changeDeadband;
    for (int k = 0; k < 3; ++k) ok = ok && a.curveIn[k] == b.curveIn[k] && a.curveOut[k] == b.curveOut[k];
    return ok;
}

void printPhysical(const makcu::PadPhysical& p) {
    std::printf("    физика: кнопки %08X %08X | LT %u RT %u | левый стик %d, %d | правый стик %d, %d (Y вниз)\n", p.digitalLow, p.digitalHigh, p.lt, p.rt,
        p.lx, p.ly, p.rx, p.ry);
    std::printf("    sequence %u, usb_timestamp %u, dt %.3f мс%s%s, cadence %.3f мс, возраст %.0f мкс, live %s, отчётов получено %llu\n", p.sequence, p.usbTimestamp,
        p.dtMs(), p.baselineRestarted ? " (baseline)" : "", p.timingInvalid ? " (INVALID)" : "", p.cadenceUframes * 0.125, p.ageUs, p.live ? "да" : "НЕТ",
        static_cast<unsigned long long>(p.samples));
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string port;
    bool check = false, plain = false, keep = false, tune = false;
    int smoothing = -1;  // --smoothing: 0 Off, 1 Fixed, 2 Auto; -1 - не трогать
    double buttonsSec = 0.0;
    int streamMs = 0;  // --stream [MS]: физика потоком 0x73 / 0x74 вместо опроса 0x54 (0 - опрос)
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--port" && more) port = argv[++i];
        else if (a == "--stream") streamMs = (more && std::isdigit(static_cast<unsigned char>(argv[i + 1][0]))) ? std::atoi(argv[++i]) : 1;
        else if (a == "--check") check = true;
        else if (a == "--tune") tune = true;
        else if (a == "--plain") plain = true;
        else if (a == "--buttons" && more) buttonsSec = std::atof(argv[++i]);
        else if (a == "--smoothing" && more) {
            const std::string m = argv[++i];
            smoothing = m == "off" ? 0 : m == "fixed" ? 1 : m == "auto" ? 2 : -2;
        } else if (a == "--keep") keep = true;
        else smoothing = -2;
        if (smoothing == -2) {
            std::printf("example_pad.exe [--port COM5] [--check | --tune | --buttons S | --plain] [--smoothing off|fixed|auto [--keep]] [--stream [MS]]\n");
            return 2;
        }
    }
    makcu::GamepadRawTransport tx;
    if (streamMs > 0) tx.setPhysicalSource(makcu::GamepadRawTransport::PhysicalSource::Stream, streamMs);
    if (smoothing >= 0) {
        tx.setSmoothing(static_cast<uint8_t>(smoothing));  // до open(): применится при открытии, если геймпад на месте
        tx.keepSmoothingOnClose(keep);
    }
    std::string error;
    if (!tx.open(port, error)) {
        std::printf("[-] %s\n", error.c_str());
        return 1;
    }
    std::printf("[+] %s\n", tx.info().c_str());
    if (streamMs > 0) {
        const auto s = tx.stats();
        std::printf("[%c] --stream %d мс: поток 0x73/0x74 %s (включений %llu, неудач %llu)\n", s.streamActive ? '+' : '-', streamMs,
            s.streamActive ? "включён, физика идёт событиями 0x75, опрос 0x54 раз в 250 мс"
                           : (s.streamUnsupported ? "НЕ ПОДДЕРЖИВАЕТСЯ прошивкой (FF), остаётся опрос" : "не включился, транспорт будет пробовать раз в 1 с"),
            static_cast<unsigned long long>(s.streamWrites), static_cast<unsigned long long>(s.streamFailures));
    }
    const makcu::PadSettings st = tx.settings();
    if (st.valid) {
        std::printf("    настройки платы: интерполяция %u (0 Off, 1 Fixed, 2 Auto), буфер %u мс, разброс времени %u %%, ревизия %u, записей настроек %llu\n",
            st.interpolation, st.bufferMs, st.timingVariance, st.revision, static_cast<unsigned long long>(tx.stats().settingsWrites));
        if (smoothing >= 0) {
            std::printf("[%c] --smoothing: на плате %s; при выходе %s\n", st.interpolation == smoothing ? '+' : '-',
                st.interpolation == smoothing ? "стоит заданное значение" : "заданное значение НЕ встало", keep ? "останется как есть (--keep)" : "вернётся прежнее");
        }
        std::printf("    правый стик: strength %s, inertia %u %%, micro %u %%, limit %u %%, разброс величины %u %%, угла %u %%, мёртвая зона %u %%, change deadband %u %%\n",
            st.strengthPresent ? std::to_string(st.strength).c_str() : "не задана", st.inertia, st.micro, st.limit, st.magnitudeVariance, st.angleVariance,
            st.centerDeadzone, st.changeDeadband);
        std::printf("    транспорт: период команд %.0f мкс, плавный вход %.0f мс, выход %.0f мс\n", tx.commandPeriodUs(), tx.blendEnterMs(), tx.blendExitMs());
    } else {
        std::printf("[!] настройки платы не прочитаны\n");
    }
    Sleep(1000);
    printPhysical(tx.physical());
    std::printf("    %s\n", tx.statsLine().c_str());
    if (tx.controllerKind() == 0) {
        std::printf("[-] плата не видит геймпад на USB3 (kinds без геймпада). Транспорт будет ждать его сам.\n");
        tx.close();
        return check ? 0 : 1;
    }
    if (check) {
        tx.close();
        return 0;
    }

    if (tune) {
        // Ревизия 6: запись настроек правого стика и возврат в close().
        const Tuning before = tx.stickTuning();
        const int profiles0 = tx.boardProfileCount();
        const makcu::PadSettings s0 = tx.settings();
        std::printf("    было: профилей %d; %s\n", profiles0, tuningText(before).c_str());
        Tuning w;
        w.timingVariance = 2;
        w.strength = 40;
        w.inertia = 12;
        w.micro = 7;
        w.limit = 90;
        w.magnitudeVariance = 3;
        w.angleVariance = 4;
        w.curveEnabled = 1;
        w.centerDeadzone = 5;
        w.antiDeadzone = 6;
        w.changeDeadband = 2;
        w.curveIn[0] = 20; w.curveOut[0] = 15;
        w.curveIn[1] = 50; w.curveOut[1] = 50;
        w.curveIn[2] = 80; w.curveOut[2] = 85;
        const int64_t t0 = Q::now();
        const bool ok = tx.setStickTuning(w, 3000);
        const double ms = Q::toUs(Q::now() - t0) / 1000.0;
        const Tuning after = tx.stickTuning();
        const makcu::PadSettings s1 = tx.settings();
        const bool set = ok && sameTuning(after, w);
        std::printf("[%c] записано за %.0f мс (setStickTuning %s): профилей %d; %s\n", set ? '+' : '-', ms, ok ? "true" : "false", tx.boardProfileCount(),
            tuningText(after).c_str());
        const bool interpSame = s1.interpolation == s0.interpolation && s1.bufferMs == s0.bufferMs;
        std::printf("[%c] интерполяция и буфер не тронуты: %u / %u мс\n", interpSame ? '+' : '-', s1.interpolation, s1.bufferMs);
        // повтор того же - записей быть не должно
        const uint64_t writes = tx.stats().settingsWrites;
        tx.setStickTuning(w, 3000);
        const bool idem = tx.stats().settingsWrites == writes;
        std::printf("[%c] повтор того же набора записей не делает\n", idem ? '+' : '-');
        // неверная кривая отклоняется целиком
        Tuning bad;
        bad.curveIn[0] = 60;  // вход 60 > 50 - вход не растёт
        const bool badOk = tx.setStickTuning(bad, 3000);
        const bool badSafe = !badOk && sameTuning(tx.stickTuning(), w);
        std::printf("[%c] неверная кривая отклонена, на плате прежнее: %s\n", badSafe ? '+' : '-', badOk ? "НЕТ, приняла" : "да");
        tx.close();
        const bool restoreOk = !tx.smoothingRestoreFailed();
        std::printf("[%c] close(): возврат %s\n", restoreOk ? '+' : '-', restoreOk ? "подтверждён" : "НЕ УДАЛСЯ");
        makcu::GamepadRawTransport tx2;
        if (!tx2.open(port, error)) {
            std::printf("[-] повторное открытие: %s\n", error.c_str());
            return 3;
        }
        const Tuning back = tx2.stickTuning();
        const bool same = sameTuning(back, before) && tx2.boardProfileCount() == profiles0;
        std::printf("[%c] после переоткрытия: профилей %d; %s\n", same ? '+' : '-', tx2.boardProfileCount(), tuningText(back).c_str());
        tx2.close();
        const bool all = set && interpSame && idem && badSafe && restoreOk && same;
        std::printf("%s\n", all ? "ИТОГ --tune: всё сошлось" : "ИТОГ --tune: ЕСТЬ РАСХОЖДЕНИЯ");
        return all ? 0 : 3;
    }

    if (buttonsSec > 0) {
        std::printf("[i] %.0f с: нажимай кнопки, D-pad, бамперы, триггеры, стики\n", buttonsSec);
        std::array<uint32_t, makcu::kPadControlCount> seen{};
        const int64_t end = Q::now() + Q::fromUs(buttonsSec * 1e6);
        while (Q::now() < end) {
            for (int id = 0; id < makcu::kPadControlCount; ++id) {
                const uint32_t n = tx.pressCount(static_cast<makcu::MakcuControlId>(id));
                if (n != seen[static_cast<size_t>(id)]) {
                    seen[static_cast<size_t>(id)] = n;
                    const makcu::PadPhysical p = tx.physical();
                    std::printf("    %-18s нажатий %u (LT %u RT %u)\n", controlName(id), n, p.lt, p.rt);
                }
            }
            Sleep(2);
        }
        printPhysical(tx.physical());
        std::printf("    %s\n", tx.statsLine().c_str());
        tx.close();
        return 0;
    }

    // --- движение: круг правым стиком ---
    const makcu::PadPhysical start = tx.physical();
    makcu::PadTextureRenderer renderer;
    const double periodUs = tx.commandPeriodUs();
    {
        // Пресет под режим платы и интервал геймпада: при Off - модель АЦП геймпада, при Auto - каскады под интерполятор
        // платы; такт рендерера = период команд транспорта (не короче интервала геймпада).
        renderer.setProfile(makcu::PadTextureRenderer::presetForTransport(tx.controllerKind(), tx.boardSmoothingOff(), periodUs, tx.padCadenceUs(), tx.padOutputIntervalUs()));
    }
    renderer.beginEvent(0x1234ABCDull, start.rx, start.ry);
    const double kPi = 3.14159265358979323846;
    std::printf("[i] 2 с: круг правым стиком, радиус 12000, 1 оборот в секунду, команда раз в %.0f мкс, %s. ГЕЙМПАД НЕ ТРОГАТЬ\n", periodUs,
        plain ? "чистая кривая" : "через PadTextureRenderer");
    int64_t stepNs = 0;
    int steps = 0;
    tx.setRightStick(start.rx, start.ry);  // первая команда: текущее положение стика, без ступеньки
    const uint64_t c0 = tx.commandCount();
    for (;;) {
        // Ждём, пока транспорт отправит прошлое значение: шаг рендерера раз на команду. Время берётся из счётчика
        // команд транспорта, а не из числа оборотов цикла: если этот поток опоздал, цель не съезжает по времени.
        if (!tx.waitCommand(50)) {
            std::printf("[-] транспорт не отправил команду за 50 мс (связь?)\n");
            break;
        }
        const double t = static_cast<double>(tx.commandCount() - c0 + 1) * periodUs / 1e6;
        if (t >= 2.0) break;
        // плавный вход по радиусу за 0.25 с, чтобы не начинать ступенькой
        const double r = 12000.0 * std::min(1.0, t / 0.25);
        const double tx_ = r * std::cos(2.0 * kPi * t), ty_ = r * std::sin(2.0 * kPi * t);  // +Y вниз: по часовой стрелке на экране
        int16_t ox = 0, oy = 0;
        if (plain) {
            ox = static_cast<int16_t>(std::lround(tx_));
            oy = static_cast<int16_t>(std::lround(ty_));
        } else {
            const int64_t a = Q::now();
            renderer.step(tx_, ty_, ox, oy);
            stepNs += static_cast<int64_t>(Q::toUs(Q::now() - a) * 1000.0);
            ++steps;
        }
        tx.setRightStick(ox, oy);
    }
    // Отпускание: без него стик остался бы зажатым на последнем значении.
    const bool released = tx.releaseRightStick(200);
    std::printf("[%c] стик отпущен нулями, подтверждение GET 0x40: %s\n", released ? '+' : '-', released ? "да" : "НЕТ");
    Sleep(50);
    printPhysical(tx.physical());
    if (steps) std::printf("    renderer.step(): в среднем %.0f нс\n", static_cast<double>(stepNs) / steps);
    std::printf("    %s\n", tx.statsLine().c_str());
    tx.close();
    if (tx.smoothingRestoreFailed()) std::printf("[!] сглаживание платы НЕ возвращено (геймпада не было 4 с): на плате осталось заданное\n");
    return 0;
}
