// Офлайн-проверка HandModel эталона по примерам документации medius и по замерам 2026-12-15 (без платы).
// Сборка: g++ -std=c++17 -O2 -Wall -Wextra -I ..\..\..\medius\medius-capi\include handmodel_test.cpp medius_capi.dll -static-libgcc -static-libstdc++ -o handmodel_test.exe
#include "medius_transport.h"
#include <cstdio>
using medius_ref::HandModel;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); } else { std::printf("ok: " __VA_ARGS__); std::printf("\n"); } } while (0)

int main() {
    {   // 40 % на серии -1: 0 0 -1 0 -1
        HandModel m; m.setAll(40);
        int seq[5], ox, oy;
        for (int i = 0; i < 5; ++i) { m.weigh(1000 * i, -1, 0, ox, oy); seq[i] = ox; }
        CHECK(seq[0] == 0 && seq[1] == 0 && seq[2] == -1 && seq[3] == 0 && seq[4] == -1, "carry 40%%: %d %d %d %d %d", seq[0], seq[1], seq[2], seq[3], seq[4]);
    }
    {   // Against 40 при Bearing +X: рука -10 -> -4; после окна -> -10
        HandModel m; m.axis[0].against = 40; m.tailUs = 1000; m.boardLagUs = 0;
        m.onInject(0, 10, 0);
        int ox, oy;
        m.weigh(5000, -10, 0, ox, oy);
        CHECK(ox == -4, "against 40, bearing live: -10 -> %d", ox);
        m.weigh(5000, 10, 0, ox, oy);
        CHECK(ox == 10, "with (100) same sign: +10 -> %d", ox);
        m.weigh(1000 + 20000 + 1000, -10, 0, ox, oy);  // за окном 20 мс + хвост 1 мс
        CHECK(ox == -10, "bearing expired: -10 -> %d", ox);
    }
    {   // Negative 50 x Against 40 = 20 %
        HandModel m; m.axis[0].neg = 50; m.axis[0].against = 40;
        m.onInject(0, 5, 0);
        int ox, oy, sum = 0;
        for (int i = 0; i < 100; ++i) { m.weigh(1000 + i * 10, -1, 0, ox, oy); sum += ox; }
        CHECK(sum == -20, "neg50 x against40 on 100x(-1): %d (ждём -20)", sum);
    }
    {   // Vector, пример документации: bearing +X+Y, with = 0 на обеих, Y negative 0; рука (+12,0) -> (+6, 0)
        HandModel m; m.vector = true; m.axis[0].with = 0; m.axis[1].with = 0; m.axis[1].neg = 0;
        m.onInject(0, 5, 5);
        int ox, oy;
        m.weigh(1000, 12, 0, ox, oy);
        CHECK(ox == 6 && oy == 0, "vector doc example: (+12,0) -> (%d,%d), ждём (6,0)", ox, oy);
    }
    {   // Bearing смотрит на сумму недоставленного: +3 и сразу -5 в пределах хвоста -> знак -
        HandModel m; m.tailUs = 8000;
        m.onInject(0, 3, 0); m.onInject(1000, -5, 0);
        CHECK(m.bearing(0, 2000) == -1, "pending net sign: %d", m.bearing(0, 2000));
    }
    {   // -100 инверсия без округления
        HandModel m; m.setAll(-100);
        int ox, oy; m.weigh(0, 7, -3, ox, oy);
        CHECK(ox == -7 && oy == 3, "invert: (%d,%d)", ox, oy);
    }
    {   // масштаб по времени: команда в 1000 мкс, boardLag 500 - событие в 1200 ещё по старому (100), в 1600 по новому (50)
        HandModel m; m.boardLagUs = 500;
        m.setAllAt(1000, 50);
        int ox, oy; m.weigh(1200, 10, 0, ox, oy);
        CHECK(ox == 10, "timed scale before lag: %d", ox);
        m.weigh(1600, 10, 0, ox, oy);
        CHECK(ox == 5, "timed scale after lag: %d", ox);
    }
    std::printf(fails ? "ИТОГ: ошибок %d\n" : "ИТОГ: все проверки прошли\n", fails);
    return fails ? 1 : 0;
}
