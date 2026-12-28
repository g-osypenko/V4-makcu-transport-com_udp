// selftest_emu.cpp - самопроверка ferrum_km_transport.h на эмуляторе (без железа, курсор не двигает).
// Сборка: g++ -std=c++17 -O2 -Wall -Wextra selftest_emu.cpp -lwinmm -static -o selftest_emu.exe
// Запуск: selftest_emu.exe   (код выхода 0 - всё прошло)

#include "ferrum_emulator.h"

#include <cstdio>

using namespace ferrum_ref;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (cond) {                                       \
            ++g_pass;                                     \
        } else {                                          \
            ++g_fail;                                     \
            std::printf("  FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond); \
            std::printf(__VA_ARGS__);                     \
            std::printf("\n");                            \
        }                                                 \
    } while (0)

static void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

template <class F>
static bool waitFor(F f, int ms) {
    for (int i = 0; i < ms; ++i) {
        if (f()) return true;
        sleepMs(1);
    }
    return f();
}

struct Rig {
    EmuPort* emu = nullptr;
    Transport tx;
    bool open(EmuPort::Config c, Options o = Options(), bool makcuEchoPersisted = false) {
        auto p = std::unique_ptr<EmuPort>(new EmuPort(c));
        emu = p.get();
        if (c.kind == EmuPort::Kind::Makcu) emu->setEchoPersisted(makcuEchoPersisted);
        std::string err;
        if (!tx.open(std::move(p), err, o)) {
            std::printf("  open failed: %s\n", err.c_str());
            return false;
        }
        return true;
    }
};

static void printStats(const Transport& tx) {
    const Stats s = tx.stats();
    std::printf("  stats: sent %llu echoed %llu lost %llu ERR %llu untracked %llu unexpected %llu moves %llu merged %llu cb %llu bin %llu "
                "reconnects %llu | echo avg %.3f p99 %.3f max %.3f ms%s%s\n",
                (unsigned long long)s.sent, (unsigned long long)s.echoed, (unsigned long long)s.lost, (unsigned long long)s.errors,
                (unsigned long long)s.untrackedEcho, (unsigned long long)s.unexpected, (unsigned long long)s.moves,
                (unsigned long long)s.movesMerged, (unsigned long long)s.callbacks, (unsigned long long)s.binaryFrames,
                (unsigned long long)s.reconnects, s.echoAvgMs, s.echoP99Ms, s.echoMaxMs,
                s.lastUnexpected.empty() ? "" : (" | last unexpected: " + s.lastUnexpected).c_str(),
                s.lastError.empty() ? "" : (" | last error: " + s.lastError).c_str());
}

// Движение: сумма на "Output PC" равна отправленной, потерь нет.
static void testMoves(Rig& r, int n, unsigned seed) {
    std::mt19937 rng(seed);
    CHECK(r.tx.waitIdle(1000), "waitIdle before");
    const auto o0 = r.emu->output();
    const Stats s0 = r.tx.stats();
    int64_t sx = o0.injX, sy = o0.injY;
    for (int i = 0; i < n; ++i) {
        const int dx = static_cast<int>(rng() % 41) - 20, dy = static_cast<int>(rng() % 41) - 20;
        r.tx.move(dx, dy);
        sx += dx;
        sy += dy;
        if (i % 50 == 0) sleepMs(1);
    }
    CHECK(r.tx.waitIdle(1000), "waitIdle");
    const auto o = r.emu->output();
    CHECK(o.injX == sx && o.injY == sy, "inj %lld,%lld want %lld,%lld", (long long)o.injX, (long long)o.injY, (long long)sx, (long long)sy);
    const Stats s = r.tx.stats();
    CHECK(s.lost == s0.lost && s.unexpected == s0.unexpected, "lost +%llu unexpected +%llu (%s)", (unsigned long long)(s.lost - s0.lost),
          (unsigned long long)(s.unexpected - s0.unexpected), s.lastUnexpected.c_str());
}

static void testFerrum(const char* title, EmuPort::Config c, Options o = Options()) {
    std::printf("[%s]\n", title);
    Rig r;
    if (!r.open(c, o)) {
        ++g_fail;
        return;
    }
    CHECK(r.tx.dialect() == Dialect::Ferrum, "dialect %s", dialectName(r.tx.dialect()));
    CHECK(r.tx.version() == "kmbox: Ferrum", "version '%s'", r.tx.version().c_str());
    CHECK(r.tx.ferrumVersion() == "v2.0.5", "ferrum.version '%s'", r.tx.ferrumVersion().c_str());
    CHECK(r.emu->echo() == o.echo, "echo on device");

    testMoves(r, 3000, 7);

    // кнопки
    r.tx.press(Button::Left);
    r.tx.press(Button::Side2);
    r.tx.waitIdle();
    CHECK(r.emu->swButtons() == 0x11, "sw %02X", r.emu->swButtons());
    std::string q;
    CHECK(r.tx.query("km.left()", q) && q == "0", "km.left() sees only the hand '%s'", q.c_str());
    r.tx.releaseAllButtons();
    r.tx.waitIdle();
    CHECK(r.emu->swButtons() == 0, "sw %02X", r.emu->swButtons());
    r.tx.tap(Button::Right, 40);
    r.tx.waitIdle();
    CHECK(r.emu->swButtons() == 0x02, "tap down %02X", r.emu->swButtons());
    CHECK(waitFor([&] { return r.emu->swButtons() == 0; }, 200), "tap release");
    r.tx.press(Button::Middle);
    r.tx.click(Button::Middle);  // клик перебивает нажатие: транспорт его забывает
    r.tx.waitIdle();
    CHECK(r.emu->output().clicks[2] == 1, "km.click(2)");
    CHECK(!(r.tx.heldButtons() & 0x04) && !(r.emu->swButtons() & 0x04), "click overrides press: held %02X sw %02X",
          r.tx.heldButtons(), r.emu->swButtons());

    // блокировки: X только вправо
    CHECK(r.tx.setLock(Axis::X, Dir::Pos, true), "setLock");
    r.tx.waitIdle();
    CHECK(r.emu->axisLocked(0, 0) && !r.emu->axisLocked(0, 1), "lock mx+");
    CHECK(r.tx.query("km.lock_mx+()", q) && q == "1", "km.lock_mx+() '%s'", q.c_str());
    CHECK(r.tx.query("km.lock_mx-()", q) && q == "0", "km.lock_mx-() '%s'", q.c_str());
    auto o0 = r.emu->output();
    r.emu->physMove(10, 0);
    r.emu->physMove(-7, 0);
    auto o1 = r.emu->output();
    CHECK(o1.physX - o0.physX == -7, "physX %lld", (long long)(o1.physX - o0.physX));
    r.tx.setButtonLock(Button::Side1, true);
    r.tx.waitIdle();
    CHECK(r.emu->buttonLocks() == 0x08, "btn locks %02X", r.emu->buttonLocks());

    // поток руки; кнопки с байтами \0 \n \r
    std::atomic<int> moveCb{0}, btnCb{0};
    CHECK(r.tx.startPhysical([&](int, int, int) { ++moveCb; }, [&](uint8_t) { ++btnCb; }), "startPhysical");
    r.tx.waitIdle();
    CHECK(r.emu->axesCb() && r.emu->buttonsCb(), "callbacks on");
    r.tx.resetPhysical();
    for (int i = 0; i < 10; ++i) r.emu->physMove(3, -4, 1);
    const uint8_t masks[] = {0x01, 0x0A /* \n */, 0x0D /* \r */, 0x00, 0x1F, 0x04};
    for (uint8_t m : masks) r.emu->physButtons(m);
    CHECK(waitFor([&] { return btnCb == 6 && moveCb == 10; }, 300), "callbacks move %d btn %d", moveCb.load(), btnCb.load());
    Physical ph = r.tx.physical();
    CHECK(ph.x == 30 && ph.y == -40 && ph.wheel == 10, "physical %lld,%lld,%lld", (long long)ph.x, (long long)ph.y,
          (long long)ph.wheel);
    CHECK(ph.buttons == 0x04 && ph.buttonEvents == 6, "buttons %02X events %llu", ph.buttons, (unsigned long long)ph.buttonEvents);

    // монитор доставки: игровой ПК получил инжект + руку (X вправо заблокирован - рука по Y)
    CHECK(r.tx.startOutputMonitor(), "startOutputMonitor");
    r.tx.waitIdle();
    for (int i = 0; i < 100; ++i) {
        r.tx.move(2, 1);
        if (i % 10 == 0) sleepMs(1);
    }
    for (int i = 0; i < 5; ++i) r.emu->physMove(0, 2);
    r.tx.waitIdle();
    {
        const OutputTotals ot = r.tx.outputTotals();
        CHECK(ot.on && ot.x == 200 && ot.y == 110 && ot.seqGaps == 0 && ot.frames > 0, "output %lld,%lld frames %llu gaps %llu",
              (long long)ot.x, (long long)ot.y, (unsigned long long)ot.frames, (unsigned long long)ot.seqGaps);
    }

    // движение под потоком руки
    for (int i = 0; i < 200; ++i) {
        r.tx.move(1, 0);
        r.emu->physMove(1, 1);
    }
    testMoves(r, 500, 11);

    // catch_xy: окно назад от запроса, чтение не обнуляет (docs: "the amount of x/y mouse input over the last duration")
    int cx = 0, cy = 0;
    sleepMs(30);  // всё прежнее движение старше 20 мс
    r.emu->physMove(5, 6);
    r.emu->physMove(-1, 1);
    CHECK(r.tx.catchXY(20, false, cx, cy) && cx == 4 && cy == 7, "catch_xy %d,%d", cx, cy);
    CHECK(r.tx.catchXY(20, false, cx, cy) && cx == 4 && cy == 7, "catch_xy again (no reset) %d,%d", cx, cy);
    r.tx.move(3, 0);
    r.tx.waitIdle();
    CHECK(r.tx.catchXY(20, true, cx, cy) && cx == 7 && cy == 7, "catch_xy with sw %d,%d", cx, cy);
    sleepMs(40);
    CHECK(r.tx.catchXY(20, true, cx, cy) && cx == 0 && cy == 0, "catch_xy window passed %d,%d", cx, cy);
    bool hm = false;
    CHECK(r.tx.hasMouse(hm) && hm, "has_mouse");

    // mouse_rendering: только чтение
    bool rend = false;
    CHECK(r.tx.rendering(rend) && rend, "rendering() read");
    CHECK(r.emu->rendering() == 1, "rendering untouched %d", r.emu->rendering());

    // API Tweaks: Move Multiplier пользователя режет инжект, транспорт его читает
    double mul = -1;
    CHECK(r.tx.moveMultiplier(mul) && mul == 1.0, "move_multiplier %g", mul);
    r.emu->setMoveMultiplier(0.5);
    CHECK(r.tx.moveMultiplier(mul) && mul == 0.5, "move_multiplier set by user %g", mul);
    const int64_t mx0 = r.emu->output().injX;
    for (int i = 0; i < 10; ++i) {
        r.tx.move(3, 0);
        sleepMs(2);  // отдельными строками
    }
    r.tx.waitIdle();
    CHECK(r.emu->output().injX - mx0 == 15, "multiplied path %lld (want 15 of 30)", (long long)(r.emu->output().injX - mx0));
    r.emu->setMoveMultiplier(1.0);
    bool flag = true;
    CHECK(r.tx.noButtonRelease(flag) && !flag, "no_button_release");
    flag = true;
    CHECK(r.tx.noBaselineFrame(flag) && !flag, "no_baseline_frame");
    flag = true;
    CHECK(r.tx.settingsLocked(flag) && !flag, "settings_locked");

    // устройство молча выбросило строку
    r.tx.waitIdle();
    const uint64_t lost0 = r.tx.stats().lost;
    const int64_t before = r.emu->output().injX;
    r.emu->discardNextLines(1);
    r.tx.move(100, 0);
    sleepMs(10);  // отдельной строкой, не слитой со следующей
    r.tx.move(1000, 0);
    r.tx.waitIdle();
    if (o.echo) {
        CHECK(r.tx.stats().lost - lost0 == 1, "lost +%llu", (unsigned long long)(r.tx.stats().lost - lost0));
    }
    CHECK(r.emu->output().injX - before == 1000, "injX %lld", (long long)(r.emu->output().injX - before));

    // обрыв порта и перезапуск устройства: состояние повторяется
    r.tx.press(Button::Left);
    r.tx.waitIdle();
    r.emu->resetDevice();
    r.emu->dropConnection(2);
    CHECK(waitFor([&] { return r.tx.stats().reconnects == 1 && r.tx.connected(); }, 3000), "reconnect");
    CHECK(r.tx.waitIdle(1000), "waitIdle after reconnect");
    // запрос, которого эта версия Ferrum не знает: эхо и ничего ("accepted and ignored. It is echoed back"), без эха - ни
    // байта. Ответ следующего запроса не должен достаться ему; без эха отказ приходит сразу (проверочный km.version()).
    {
        std::string qa, qb;
        const int64_t t0 = qpcNow();
        CHECK(!r.tx.query("km.not_supported_query()", qa), "unsupported query fails");
        const double tq = qpcToMs(qpcNow() - t0);
        if (!o.echo) CHECK(tq < 100, "unsupported query (echo off) failed fast: %.1f ms", tq);
        CHECK(r.tx.query("km.lock_mx+()", qb) && qb == "1", "next query after unsupported '%s'", qb.c_str());
        CHECK(r.tx.stats().queryNoResult >= 1 || o.echo, "queryNoResult %llu", (unsigned long long)r.tx.stats().queryNoResult);
    }
    // Ferrum: кнопки после переподключения не повторяются (порт их не сбрасывает; после сброса устройства - отпущены),
    // монитор доставки включается снова
    CHECK(r.emu->swButtons() == 0x00, "ferrum: no button replay after device reset %02X", r.emu->swButtons());
    {
        std::string qo;
        CHECK(r.tx.query("ferrum.output()", qo) && qo == "1", "output monitor replayed '%s'", qo.c_str());
    }
    r.tx.press(Button::Left);
    r.tx.waitIdle();
    r.emu->dropConnection(0);  // только порт: устройство держит нажатие само
    CHECK(waitFor([&] { return r.tx.stats().reconnects == 2 && r.tx.connected(); }, 3000), "reconnect 2");
    CHECK(r.tx.waitIdle(1000), "waitIdle after reconnect 2");
    // устройство повторило запрос не буква в букву: результат всё равно доходит
    if (o.echo) {
        r.emu->setEchoOverride("km.lock_mx+(<?>)");
        std::string qq;
        CHECK(r.tx.query("km.lock_mx+()", qq) && qq == "1", "query with odd echo '%s'", qq.c_str());
        r.emu->setEchoOverride("");
    }
    CHECK(r.emu->swButtons() == 0x01, "port-only drop: press kept by device %02X", r.emu->swButtons());
    CHECK(r.emu->buttonLocks() == 0x08, "replay btn locks %02X", r.emu->buttonLocks());
    CHECK(r.emu->axisLocked(0, 0) && !r.emu->axisLocked(0, 1), "replay axis lock");
    CHECK(r.emu->axesCb() && r.emu->buttonsCb(), "replay callbacks");
    CHECK(r.emu->echo() == o.echo, "replay echo");
    testMoves(r, 300, 13);
    printStats(r.tx);

    r.tx.close();  // что close() вернул устройству, проверяет testCloseRestore
}

// close() возвращает устройство в исходное. Эмулятор держим своим указателем на время проверки.
class KeepPort : public IPort {  // прокси: транспорт владеет им, эмулятор остаётся у теста
public:
    explicit KeepPort(EmuPort* e) : e_(e) {}
    bool open(std::string& err) override { return e_->open(err); }
    void close() override { e_->close(); }
    bool write(const char* d, size_t n) override { return e_->write(d, n); }
    int read(char* d, size_t c) override { return e_->read(d, c); }
    std::string name() const override { return "EMU"; }

private:
    EmuPort* e_;
};

static void testCloseRestore(EmuPort::Kind kind, bool persistedEcho) {
    std::printf("[close() возвращает исходное, %s]\n", kind == EmuPort::Kind::Makcu ? "MAKCU" : "Ferrum");
    EmuPort::Config c;
    c.kind = kind;
    EmuPort emu(c);
    if (kind == EmuPort::Kind::Makcu) emu.setEchoPersisted(persistedEcho);
    Transport tx;
    std::string err;
    if (!tx.open(std::unique_ptr<IPort>(new KeepPort(&emu)), err)) {
        std::printf("  open failed: %s\n", err.c_str());
        ++g_fail;
        return;
    }
    tx.press(Button::Left);
    tx.press(Button::Side1);
    tx.setButtonLock(Button::Right, true);
    tx.setLock(Axis::Y, Dir::Neg, true);
    tx.setLock(Axis::Wheel, Dir::Both, true);
    tx.startPhysical();
    tx.waitIdle();
    CHECK(emu.swButtons() == 0x09 && emu.buttonLocks() == 0x02, "before close sw %02X locks %02X", emu.swButtons(), emu.buttonLocks());
    tx.close();
    CHECK(emu.swButtons() == 0, "sw %02X", emu.swButtons());
    CHECK(emu.buttonLocks() == 0, "btn locks %02X", emu.buttonLocks());
    bool anyLock = false;
    for (int a = 0; a < 3; ++a)
        for (int d = 0; d < 2; ++d) anyLock = anyLock || emu.axisLocked(a, d);
    CHECK(!anyLock, "axis locks left");
    CHECK(!emu.buttonsCb() && !emu.axesCb(), "callbacks off");
    if (kind == EmuPort::Kind::Ferrum) CHECK(emu.rendering() == 1, "rendering untouched %d", emu.rendering());
    if (kind == EmuPort::Kind::Makcu) CHECK(emu.echo() == persistedEcho, "MAKCU echo restored %d", emu.echo());
}

// Масштаб руки: доля, направления, инжект не тронут, пределы, повтор после обрыва, снятие в close().
static void testScale(bool echo) {
    std::printf("[Ferrum: масштаб руки, эхо %s]\n", echo ? "вкл" : "выкл");
    EmuPort emu((EmuPort::Config()));
    Transport tx;
    Options o;
    o.echo = echo;
    std::string err;
    if (!tx.open(std::unique_ptr<IPort>(new KeepPort(&emu)), err, o)) {
        std::printf("  open failed: %s\n", err.c_str());
        ++g_fail;
        return;
    }
    auto hand = [&](int n, int dx, int dy) {
        const auto a = emu.output();
        for (int i = 0; i < n; ++i) emu.physMove(dx, dy);
        const auto b = emu.output();
        return std::make_pair(static_cast<int>(b.physX - a.physX), static_cast<int>(b.physY - a.physY));
    };
    CHECK(tx.setSensitivity(25), "setSensitivity");
    tx.waitIdle();
    auto h = hand(100, 4, -8);
    CHECK(h.first == 100 && h.second == -200, "25 %%: %d,%d", h.first, h.second);
    double p = -1, n = -1;
    CHECK(tx.readScale(Axis::X, p, n) && p == 25 && n == 25, "readScale %g %g", p, n);
    CHECK(tx.setScale(Axis::X, Dir::Pos, 33.3), "setScale +");
    CHECK(tx.readScale(Axis::X, p, n) && p == 33.3 && n == 25, "readScale %g %g", p, n);
    CHECK(tx.scale(Axis::X, Dir::Pos) == 33.3 && tx.scale(Axis::X, Dir::Neg) == 25, "scale()");
    // инжект под масштабом идёт целиком, рука видна до масштаба
    tx.startPhysical();
    tx.waitIdle();
    const int64_t i0 = emu.output().injX;
    tx.move(50, 0);
    tx.waitIdle();
    CHECK(emu.output().injX - i0 == 50, "injection not scaled %lld", (long long)(emu.output().injX - i0));
    tx.resetPhysical();
    hand(10, 4, 0);
    CHECK(waitFor([&] { return tx.physical().x == 40; }, 300), "hand before the scale %lld", (long long)tx.physical().x);
    // повтор значения в порт не уходит
    tx.waitIdle();
    const uint64_t s0 = tx.stats().sent;
    for (int i = 0; i < 50; ++i) tx.setSensitivity(25), tx.setScale(Axis::X, Dir::Pos, 25);
    sleepMs(20);
    CHECK(tx.stats().sent - s0 == 1, "same value sent %llu times", (unsigned long long)(tx.stats().sent - s0));
    // пределы
    CHECK(!tx.setScale(Axis::X, Dir::Both, -1) && !tx.setScale(Axis::X, Dir::Both, 1601) && !tx.setSensitivity(std::nan("")), "range");
    CHECK(tx.setScale(Axis::Y, Dir::Neg, 1600) && tx.readScale(Axis::Y, p, n) && p == 25 && n == 1600, "1600 %%: %g %g", p, n);
    CHECK(tx.setScale(Axis::Wheel, Dir::Both, 0) && tx.readScale(Axis::Wheel, p, n) && p == 0 && n == 0, "wheel 0");
    // на ходу: 1000 смен, последнее значение на устройстве; команд не больше, чем смен
    for (int i = 0; i < 1000; ++i) {
        tx.setSensitivity(5 + i % 96);
        tx.move(1, 0);
        if (i % 4 == 0) sleepMs(1);
    }
    tx.setSensitivity(60);
    CHECK(tx.waitIdle(1000) && tx.readScale(Axis::X, p, n) && p == 60 && n == 60 && tx.readScale(Axis::Y, p, n) && p == 60 && n == 60,
          "after ramp %g %g", p, n);
    CHECK(tx.stats().lost == 0 && tx.stats().unexpected == 0, "lost %llu unexpected %llu", (unsigned long long)tx.stats().lost,
          (unsigned long long)tx.stats().unexpected);
    // обрыв с перезапуском устройства; масштаб меняют, пока связи нет
    emu.resetDevice();
    emu.dropConnection(2);
    CHECK(waitFor([&] { return !tx.connected(); }, 500), "disconnected");
    CHECK(!tx.setScale(Axis::X, Dir::Pos, 40), "offline: false, but remembered");
    CHECK(waitFor([&] { return tx.connected(); }, 3000) && tx.waitIdle(1000), "reconnect");
    CHECK(emu.scale(0, 0) == 0.4 && emu.scale(0, 1) == 0.6 && emu.scale(1, 0) == 0.6, "replayed %g %g %g", emu.scale(0, 0), emu.scale(0, 1),
          emu.scale(1, 0));
    tx.close();
    bool plain = true;
    for (int a = 0; a < 3; ++a)
        for (int d = 0; d < 2; ++d) plain = plain && emu.scale(a, d) == 1;
    CHECK(plain, "close() returns 100 %%");
}

// Упавшая программа оставила кнопку, блокировку, масштаб и потоки: open() всё снимает.
static void testLeftovers() {
    std::printf("[Ferrum: остатки упавшей программы]\n");
    for (bool reset : {true, false}) {
        EmuPort emu((EmuPort::Config()));
        std::string err;
        emu.open(err);
        const std::string junk = "km.left(1)\r\nkm.side2(1)\r\nkm.lock_mx(1)\r\nkm.lock_my-(1)\r\nkm.lock_mr(1)\r\nkm.scale_my(0.3)\r\nkm.axes(1)\r\nkm.buttons(1)\r\n";
        emu.write(junk.data(), junk.size());
        emu.close();
        Transport tx;
        Options o;
        o.resetOnOpen = reset;
        CHECK(tx.open(std::unique_ptr<IPort>(new KeepPort(&emu)), err, o), "open: %s", err.c_str());
        const bool locks = emu.axisLocked(0, 0) || emu.axisLocked(0, 1) || emu.axisLocked(1, 1) || emu.buttonLocks();
        const bool dirty = emu.swButtons() || locks || emu.scale(1, 0) != 1 || emu.axesCb() || emu.buttonsCb();
        CHECK(dirty == !reset, "resetOnOpen %d: sw %02X locks %d scale %g", reset, emu.swButtons(), locks, emu.scale(1, 0));
        CHECK(tx.stats().lost == 0 && tx.stats().unexpected == 0, "lost %llu", (unsigned long long)tx.stats().lost);
    }
}

// Отпускание и снятие блокировки не дошли из-за обрыва: устройство держит их само, после переподключения надо снять.
static void testLostRelease(EmuPort::Kind kind) {
    std::printf("[%s: отпускание во время обрыва]\n", kind == EmuPort::Kind::Makcu ? "MAKCU" : "Ferrum");
    EmuPort::Config c;
    c.kind = kind;
    Rig r;
    if (!r.open(c)) {
        ++g_fail;
        return;
    }
    auto back = [&](uint64_t n) { return waitFor([&] { return r.tx.stats().reconnects == n && r.tx.connected(); }, 3000) && r.tx.waitIdle(1000); };
    r.tx.press(Button::Left);
    r.tx.press(Button::Right);
    r.tx.waitIdle();
    r.emu->dropConnection(2);
    CHECK(waitFor([&] { return !r.tx.connected(); }, 500), "disconnected");
    r.tx.release(Button::Left);  // связи нет
    CHECK(back(1), "reconnect 1");
    CHECK(r.emu->swButtons() == 0x02, "released while offline, the other one kept: %02X", r.emu->swButtons());
    if (kind == EmuPort::Kind::Ferrum) r.tx.setLock(Axis::X, Dir::Both, true);
    r.tx.waitIdle();
    r.emu->discardNextLines(kind == EmuPort::Kind::Ferrum ? 2 : 1);  // команды пропали вместе с портом
    r.tx.release(Button::Right);
    if (kind == EmuPort::Kind::Ferrum) r.tx.setLock(Axis::X, Dir::Both, false);
    sleepMs(20);
    CHECK(r.emu->swButtons() == 0x02, "release was lost: %02X", r.emu->swButtons());
    r.emu->dropConnection(0);
    CHECK(back(2), "reconnect 2");
    CHECK(r.emu->swButtons() == 0 && !r.emu->axisLocked(0, 0), "lost release and unlock repeated: %02X", r.emu->swButtons());
}

static void testMakcu(Options o) {
    std::printf("[MAKCU km.*, эхо %s]\n", o.echo ? "вкл" : "выкл");
    EmuPort::Config c;
    c.kind = EmuPort::Kind::Makcu;
    c.maxChunk = 5;
    Rig r;
    if (!r.open(c, o, false)) {
        ++g_fail;
        return;
    }
    CHECK(r.tx.dialect() == Dialect::Makcu, "dialect %s", dialectName(r.tx.dialect()));
    CHECK(r.tx.version() == "km.MAKCU", "version '%s'", r.tx.version().c_str());
    testMoves(r, 2000, 3);
    CHECK(!r.tx.startPhysical(), "no motion stream on MAKCU");
    CHECK(!r.tx.setSensitivity(50) && !r.tx.setScale(Axis::X, Dir::Pos, 50), "no hand scale on MAKCU");
    r.tx.waitIdle();
    CHECK(r.emu->buttonsCb(), "km.buttons(1)");
    r.emu->physButtons(0x01);
    r.emu->physButtons(0x03);
    r.emu->physButtons(0x02);
    CHECK(waitFor([&] { return r.tx.physical().buttonEvents == 3; }, 300), "binary events %llu",
          (unsigned long long)r.tx.physical().buttonEvents);
    CHECK(r.tx.physical().buttons == 0x02, "buttons %02X", r.tx.physical().buttons);
    r.tx.send("km.bogus(1)");
    r.tx.waitIdle();
    CHECK(r.tx.stats().errors == 1, "ERR counted %llu", (unsigned long long)r.tx.stats().errors);
    std::string q;
    CHECK(!r.tx.query("km.nothing()", q), "ERR query fails");
    CHECK(r.tx.query("km.lock_ml()", q) && q == "0", "km.lock_ml() '%s'", q.c_str());
    CHECK(r.tx.query("km.screen()", q) && q == "km.screen(1920,1080)", "km.screen() '%s'", q.c_str());
    r.tx.click(Button::Left);
    r.tx.waitIdle();
    CHECK(r.emu->swButtons() == 0x01, "click->tap down");
    CHECK(waitFor([&] { return r.emu->swButtons() == 0; }, 300), "tap release");
    bool hm = false;
    CHECK(r.tx.hasMouse(hm) && hm, "km.device() mouse route");
    printStats(r.tx);
}

static void testLegacy() {
    std::printf("[Ferrum Legacy]\n");
    EmuPort::Config c;
    c.kind = EmuPort::Kind::FerrumLegacy;
    Rig r;
    if (!r.open(c)) {
        ++g_fail;
        return;
    }
    CHECK(r.tx.dialect() == Dialect::FerrumLegacy, "dialect %s", dialectName(r.tx.dialect()));
    CHECK(!r.tx.setLock(Axis::Wheel, Dir::Both, true), "legacy has no mw lock");
    CHECK(!r.tx.setLock(Axis::X, Dir::Pos, true), "legacy has no directional lock");
    CHECK(r.tx.setLock(Axis::X, Dir::Both, true), "legacy mx lock");
    CHECK(!r.emu->echo(), "legacy: no echo on device");
    CHECK(!r.tx.setSensitivity(50), "legacy has no scale");
    testMoves(r, 500, 5);
    r.tx.press(Button::Left);
    std::string q;
    CHECK(r.tx.query("km.left()", q) && q == "2", "legacy km.left() = 2 (software) '%s'", q.c_str());
    CHECK(r.tx.query("km.lock_mx()", q) && q == "1", "legacy km.lock_mx() '%s'", q.c_str());
    double mul;
    CHECK(!r.tx.moveMultiplier(mul), "legacy has no API Tweaks");
    // обрыв: повтор состояния без km.echo
    r.emu->resetDevice();
    r.emu->dropConnection(1);
    CHECK(waitFor([&] { return r.tx.stats().reconnects == 1 && r.tx.connected(); }, 3000), "legacy reconnect");
    CHECK(r.tx.waitIdle(1000), "legacy waitIdle after reconnect");
    CHECK(r.emu->swButtons() == 0x00 && r.emu->axisLocked(0, 0), "legacy: lock replayed, press not (sw %02X)", r.emu->swButtons());
    const Stats s = r.tx.stats();
    CHECK(s.lost == 0 && s.unexpected == 0 && s.queryTimeouts == 0, "legacy lost %llu unexpected %llu timeouts %llu (%s)",
          (unsigned long long)s.lost, (unsigned long long)s.unexpected, (unsigned long long)s.queryTimeouts, s.lastUnexpected.c_str());
    r.tx.releaseAllButtons();
    r.tx.unlockAll();
    CHECK(r.tx.waitIdle(1000) && r.emu->swButtons() == 0 && !r.emu->axisLocked(0, 0), "legacy release / unlock");
    printStats(r.tx);
}

// Эхо есть, а инжект выброшен (мышь после подключения не двигали; мыши нет): видно заранее и монитором доставки.
static void testDelivery() {
    std::printf("[Ferrum: инжект выброшен - предупреждения и монитор доставки]\n");
    {
        EmuPort::Config c;
        c.mouseReported = false;
        Rig r;
        if (!r.open(c)) {
            ++g_fail;
            return;
        }
        auto w = r.tx.readinessWarnings();
        bool baseline = false;
        for (auto& s : w) baseline = baseline || s.find("no_baseline_frame") != std::string::npos;
        CHECK(baseline, "warning no_baseline_frame (%zu warnings)", w.size());
        CHECK(r.tx.startOutputMonitor(), "monitor");
        for (int i = 0; i < 20; ++i) r.tx.move(5, 0), sleepMs(1);
        r.tx.waitIdle();
        CHECK(r.tx.stats().lost == 0 && r.tx.outputTotals().x == 0, "echoed but not delivered: lost %llu output %lld",
              (unsigned long long)r.tx.stats().lost, (long long)r.tx.outputTotals().x);
        r.emu->physMove(0, 1);  // мышь прислала первый отчёт
        for (int i = 0; i < 20; ++i) r.tx.move(5, 0), sleepMs(1);
        r.tx.waitIdle();
        CHECK(r.tx.outputTotals().x == 100, "delivered after first report: %lld", (long long)r.tx.outputTotals().x);
        r.tx.close();
    }
    {
        EmuPort::Config c;
        c.hasMouse = false;
        Rig r;
        if (!r.open(c)) {
            ++g_fail;
            return;
        }
        auto w = r.tx.readinessWarnings();
        bool noMouse = false;
        for (auto& s : w) noMouse = noMouse || s.find("has_mouse") != std::string::npos;
        CHECK(noMouse, "warning has_mouse (%zu warnings)", w.size());
        r.tx.close();
    }
}

// Legacy на 115200: линия ~11.5 КБ/с, 1000 km.move/с не пролезают. Транспорт не пишет быстрее линии, путь не теряет.
static void testPacing() {
    std::printf("[Legacy 115200: запись не быстрее линии]\n");
    EmuPort::Config c;
    c.kind = EmuPort::Kind::FerrumLegacy;
    c.bytesPerSec = 11520;
    Rig r;
    if (!r.open(c)) {
        ++g_fail;
        return;
    }
    CHECK(r.tx.waitIdle(1000), "idle");
    const uint64_t b0 = r.emu->bytesWritten();
    const int64_t inj0 = r.emu->output().injX;
    const int64_t t0 = qpcNow();
    int64_t sent = 0;
    for (int i = 0; i < 1000; ++i) {
        const int64_t due = t0 + msToQpc(i);
        while (qpcNow() < due) std::this_thread::yield();
        r.tx.move(7, 0);  // "km.move(7,0)\r\n" = 14 байт; 1000/с = 14 КБ/с > линии
        sent += 7;
    }
    CHECK(r.tx.waitIdle(2000), "idle after burst");
    const double sec = qpcToMs(qpcNow() - t0) / 1000.0;
    const uint64_t bytes = r.emu->bytesWritten() - b0;
    const double limit = 11520 * 0.9 * sec + 256 + 64;
    const Stats s = r.tx.stats();
    CHECK(bytes <= limit, "bytes %llu limit %.0f (%.2f s)", (unsigned long long)bytes, limit, sec);
    CHECK(s.paced > 0 && s.movesMerged > 0, "paced %llu merged %llu", (unsigned long long)s.paced, (unsigned long long)s.movesMerged);
    CHECK(r.emu->output().injX - inj0 == sent, "path %lld want %lld", (long long)(r.emu->output().injX - inj0), (long long)sent);
    CHECK(s.disconnects == 0, "no disconnects %llu", (unsigned long long)s.disconnects);
    std::printf("  %llu байт за %.2f с (%.0f Б/с), команд %llu, слито %llu\n", (unsigned long long)bytes, sec, bytes / sec,
                (unsigned long long)s.sent, (unsigned long long)s.movesMerged);
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    EmuPort::Config ferrum;
    testFerrum("Ferrum, эхо вкл", ferrum);
    EmuPort::Config chunked;
    chunked.maxChunk = 3;
    chunked.seed = 42;
    testFerrum("Ferrum, чтение кусками по 1-3 байта", chunked);
    EmuPort::Config stripped;
    stripped.echoStripped = true;
    testFerrum("Ferrum, эхо очищенной строки", stripped);
    Options noEcho;
    noEcho.echo = false;
    testFerrum("Ferrum, эхо выкл", ferrum, noEcho);
    testCloseRestore(EmuPort::Kind::Ferrum, false);
    testCloseRestore(EmuPort::Kind::Makcu, false);
    testCloseRestore(EmuPort::Kind::Makcu, true);
    testScale(true);
    testScale(false);
    testLeftovers();
    testLostRelease(EmuPort::Kind::Ferrum);
    testLostRelease(EmuPort::Kind::Makcu);
    testMakcu(Options());
    testMakcu(noEcho);
    testLegacy();
    testDelivery();
    testPacing();
    std::printf("\nИТОГ: проверок %d, ошибок %d\n", g_pass + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
