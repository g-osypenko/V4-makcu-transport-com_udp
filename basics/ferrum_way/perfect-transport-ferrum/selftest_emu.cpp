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
    CHECK(r.tx.query("km.left()", q) && q == "1", "km.left() '%s'", q.c_str());
    r.tx.releaseAllButtons();
    r.tx.waitIdle();
    CHECK(r.emu->swButtons() == 0, "sw %02X", r.emu->swButtons());
    r.tx.tap(Button::Right, 40);
    r.tx.waitIdle();
    CHECK(r.emu->swButtons() == 0x02, "tap down %02X", r.emu->swButtons());
    CHECK(waitFor([&] { return r.emu->swButtons() == 0; }, 200), "tap release");
    r.tx.click(Button::Middle);
    r.tx.waitIdle();
    CHECK(r.emu->output().clicks[2] == 1, "km.click(2)");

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

    // движение под потоком руки
    for (int i = 0; i < 200; ++i) {
        r.tx.move(1, 0);
        r.emu->physMove(1, 1);
    }
    testMoves(r, 500, 11);

    int cx = 0, cy = 0;
    r.tx.catchXY(5, false, cx, cy);  // сброс
    r.emu->physMove(5, 6);
    r.emu->physMove(-1, 1);
    CHECK(r.tx.catchXY(5, false, cx, cy) && cx == 4 && cy == 7, "catch_xy %d,%d", cx, cy);
    bool hm = false;
    CHECK(r.tx.hasMouse(hm) && hm, "has_mouse");

    // mouse_rendering: только чтение
    bool rend = false;
    CHECK(r.tx.rendering(rend) && rend, "rendering() read");
    CHECK(r.emu->rendering() == 1, "rendering untouched %d", r.emu->rendering());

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
    // устройство повторило запрос не буква в букву: результат всё равно доходит
    if (o.echo) {
        r.emu->setEchoOverride("km.lock_mx+(<?>)");
        std::string qq;
        CHECK(r.tx.query("km.lock_mx+()", qq) && qq == "1", "query with odd echo '%s'", qq.c_str());
        r.emu->setEchoOverride("");
    }
    CHECK(r.emu->swButtons() == 0x01, "replay buttons %02X", r.emu->swButtons());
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
    testMoves(r, 500, 5);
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
    testMakcu(Options());
    testMakcu(noEcho);
    testLegacy();
    std::printf("\nИТОГ: проверок %d, ошибок %d\n", g_pass + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
