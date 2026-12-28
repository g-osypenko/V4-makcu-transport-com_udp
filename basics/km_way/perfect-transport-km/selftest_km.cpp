// selftest_km.cpp - самопроверка km_transport.h на эмуляторе простых плат (без железа, курсор не двигает).
// MAKCU и Ferrum проверяет ../../ferrum_way/perfect-transport-ferrum/selftest_emu.cpp на том же заголовке.
// Сборка: g++ -std=c++17 -O2 -Wall -Wextra selftest_km.cpp -lwinmm -static -o selftest_km.exe
// Запуск: selftest_km.exe [core|speed|talk|life]   (без ключа - всё; код выхода 0 - всё прошло)

#include "board_emulator.h"

#include <cstdio>
#include <random>

using namespace km_ref;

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
    for (const int64_t t0 = qpcNow(); qpcToMs(qpcNow() - t0) < ms; sleepMs(1))
        if (f()) return true;
    return f();
}
#define LL(v) static_cast<long long>(v)

struct Rig {
    BoardEmu emu;
    Transport tx;
    std::string err;
    explicit Rig(const BoardEmu::Config& c) : emu(c) {}
    bool open(const Options& o = Options(), int bootWaitMs = 0) {
        return tx.open(std::unique_ptr<IPort>(new BorrowPort(emu)), err, o, bootWaitMs);
    }
};
static bool opened(Rig& r, const Options& o = Options(), int bootWaitMs = 0) {
    const bool ok = r.open(o, bootWaitMs);
    CHECK(ok, "open: %s", r.err.c_str());
    return ok;
}

// Команды ~1000 раз в секунду, как у вызывающей программы; потом путь должен сойтись до отсчёта.
static void drive(Rig& r, const char* what, int ms, int amp, double maxLagMs, int drainMs = 3000) {
    std::mt19937 rng(7);
    const auto a = r.emu.result();
    const Stats s0 = r.tx.stats();
    int64_t sx = 0, sy = 0;
    const int64_t t0 = qpcNow();
    for (int i = 0; i < ms; ++i) {
        while (qpcNow() < t0 + msToQpc(i)) std::this_thread::yield();
        const int dx = static_cast<int>(rng() % static_cast<unsigned>(2 * amp + 1)) - amp + amp / 3;
        const int dy = static_cast<int>(rng() % static_cast<unsigned>(2 * amp + 1)) - amp;
        r.tx.move(dx, dy);
        sx += dx;
        sy += dy;
    }
    const double sec = qpcToMs(qpcNow() - t0) / 1000;
    const Stats mid = r.tx.stats();
    const auto b = r.emu.result();
    const bool there = waitFor([&] {
        const auto e = r.emu.result();
        return e.x - a.x == sx && e.y - a.y == sy;
    }, drainMs);
    const auto e = r.emu.result();
    const Stats s = r.tx.stats();
    CHECK(there, "%s: путь %lld,%lld нужно %lld,%lld", what, LL(e.x - a.x), LL(e.y - a.y), LL(sx), LL(sy));
    CHECK(e.overflow == 0 && e.clipped == 0, "%s: переполнений %lld, обрезано %lld", what, LL(e.overflow), LL(e.clipped));
    CHECK(s.disconnects == s0.disconnects && s.checksLost == s0.checksLost, "%s: обрывов +%lld, контрольных потеряно +%lld (%s)", what,
          LL(s.disconnects - s0.disconnects), LL(s.checksLost - s0.checksLost), s.lastError.c_str());
    if (maxLagMs > 0) CHECK(e.maxLagMs <= maxLagMs, "%s: отставание платы %.1f мс (предел %.0f)", what, e.maxLagMs, maxLagMs);
    std::printf("  %-34s отчётов %4.0f/с, движений %4.0f/с, окно %2d, отставание платы до %5.1f мс, ответ %.1f мс\n", what,
                static_cast<double>(b.reports - a.reports) / sec, static_cast<double>(mid.sent - s0.sent) / sec, mid.commandWindow, e.maxLagMs, mid.rttMs);
}

// ---- разбор на самой плате (km_core.h) -----------------------------------------------------------------------------------
static std::vector<std::string> g_replies;
static void testCore() {
    std::printf("[km_core.h: разбор на плате]\n");
    KmCore c([](void*, const char* l) { g_replies.push_back(l); }, nullptr);
    KmReport r;
    auto feed = [&](const char* s, uint32_t t = 0) {
        for (; *s && !c.busy(); ++s) c.feed(*s, t);
        return *s == 0;
    };
    feed("km.move(300,-5)\r\nkm.move( -10 , 1 )\n");
    int x = 0, y = 0, n = 0;
    while (c.takeReport(r)) x += r.x, y += r.y, ++n;
    CHECK(x == 290 && y == -4 && n == 3, "path %d,%d in %d", x, y, n);
    for (const char* bad : {"km.move(1)\n", "km.move(1,2\n", "km.move(1,2)x\n", "km.move(99999,0)\n", "km.move(,)\n", "move(1,2)\n",
                            "km.left(2)\n", "km.left(1)(\n", "km.wheel()\n", "\r\n\r\n", "km.moves(1,2)\n",
                            "km.move(1,1111111111111111111111111111111111111111111111111111111111)\n"})
        feed(bad);
    CHECK(!c.hasReport() && g_replies.empty(), "неверные строки не должны действовать");
    // порядок: движение, нажатие, движение, отпускание
    CHECK(!feed("km.move(200,0)\nkm.left(1)\nkm.move(1,0)\n"), "после нажатия плата занята до отчёта");
    CHECK(c.takeReport(r) && r.x == 127 && r.buttons == 0, "сначала путь");
    CHECK(c.takeReport(r) && r.x == 73 && r.buttons == 0, "остаток пути %d", r.x);
    CHECK(c.takeReport(r) && r.x == 0 && r.buttons == 1 && !c.busy(), "потом кнопка");
    feed("km.left()\nkm.right()\nkm.version()\n");
    CHECK(g_replies.size() == 3 && g_replies[0] == "1" && g_replies[1] == "0" && g_replies[2].rfind("km.board", 0) == 0, "ответы %zu",
          g_replies.size());
    c.tick(500, true);
    CHECK(!c.hasReport(), "рано отпускать");
    c.tick(1001, true);
    CHECK(c.takeReport(r) && r.buttons == 0, "молчание порта отпускает кнопку");
    feed("km.side2(1)\n", 2000);
    c.takeReport(r);
    CHECK(r.buttons == 0x10, "side2 %02X", r.buttons);
    c.tick(2001, false);
    CHECK(c.takeReport(r) && r.buttons == 0, "порт закрыт - отпустить");
    feed("km.wheel(-3)\n", 2100);
    CHECK(c.takeReport(r) && r.wheel == -3 && !c.hasReport(), "колесо %d", r.wheel);
}

// ---- лимиты плат: темп, буфер, шаг ------------------------------------------------------------------------------------------
static void testSpeed() {
    std::printf("[лимиты плат]\n");
    {
        BoardEmu::Config c;
        c.firmware = true;
        c.rxCap = 64;
        Rig r(c);
        if (opened(r)) {
            CHECK(r.tx.dialect() == Dialect::Generic && !r.tx.silent(), "dialect %s", dialectName(r.tx.dialect()));
            CHECK(r.tx.caps().buttonQuery && !r.tx.caps().axisLock, "caps");
            drive(r, "наша прошивка, 32U4, 1 мс", 1500, 20, 0);
            drive(r, "она же, рывки по 400", 500, 400, 0);
        }
    }
    {
        BoardEmu::Config c;
        c.rxCap = 64;
        Rig r(c);
        if (opened(r)) {
            drive(r, "чужой скетч, 32U4, 1 мс", 1500, 20, 30);
            const int64_t x0 = r.emu.result().x;
            r.tx.move(5000, 0);
            CHECK(waitFor([&] { return r.emu.result().x - x0 == 5000; }, 1000), "большой шаг %lld", LL(r.emu.result().x - x0));
            CHECK(r.emu.result().clipped == 0 && r.tx.stats().movesSplit > 0, "обрезано %lld", LL(r.emu.result().clipped));
        }
    }
    {
        BoardEmu::Config c;
        c.hidMs = 10;
        Rig r(c);
        if (opened(r)) drive(r, "Pico по умолчанию, 10 мс", 3000, 3, 60);
    }
    {
        BoardEmu::Config c;
        c.nativeUsb = false;
        c.needDtr = false;
        Rig r(c);
        if (opened(r)) drive(r, "ESP32 через UART 115200", 2000, 20, 30);
    }
    {
        BoardEmu::Config c;
        c.nativeUsb = false;
        c.needDtr = false;
        c.rxCap = 256;
        c.cmdMs = 5;
        Rig r(c);
        if (opened(r)) drive(r, "UART, медленный разбор 5 мс", 3000, 3, 60);
    }
    {
        BoardEmu::Config c;
        c.version.clear();
        c.rxCap = 64;
        Rig r(c);
        Options o;
        o.allowSilent = true;
        if (opened(r, o)) {
            CHECK(r.tx.silent(), "silent");
            drive(r, "вслепую, 32U4, 1 мс", 1500, 20, 30);
        }
    }
}

// ---- что и как плата отвечает --------------------------------------------------------------------------------------------------
static void testButtons(Rig& r, const char* what) {
    r.tx.press(Button::Left);
    r.tx.press(Button::Side2);
    CHECK(waitFor([&] { return r.emu.result().buttons == 0x11; }, 500), "%s: нажато %02X", what, r.emu.result().buttons);
    r.tx.releaseAllButtons();
    CHECK(waitFor([&] { return r.emu.result().buttons == 0; }, 500), "%s: отпущено %02X", what, r.emu.result().buttons);
    r.tx.click(Button::Right);
    CHECK(waitFor([&] { return r.emu.result().buttons == 2; }, 500), "%s: клик вниз", what);
    CHECK(waitFor([&] { return r.emu.result().buttons == 0; }, 500), "%s: клик вверх", what);
    const int64_t w0 = r.emu.result().wheel;
    r.tx.wheel(-3);
    CHECK(waitFor([&] { return r.emu.result().wheel - w0 == -3; }, 500), "%s: колесо %lld", what, LL(r.emu.result().wheel - w0));
}

static void testTalk() {
    std::printf("[как плата отвечает]\n");
    struct Case {
        const char* name;
        BoardEmu::Config c;
    };
    std::vector<Case> cases;
    {
        BoardEmu::Config c;
        c.firmware = true;
        cases.push_back({"наша прошивка", c});
        c = BoardEmu::Config();
        c.echo = c.prompt = true;
        cases.push_back({"эхо и >>>", c});
        c = BoardEmu::Config();
        c.ack = "OK";
        cases.push_back({"OK на каждую команду", c});
        c = BoardEmu::Config();
        c.ack = "1";
        c.unknown = "unknown command";
        cases.push_back({"1 на команду, ругань", c});
        c = BoardEmu::Config();
        c.debugEvery = 7;
        c.buttonQuery = false;
        cases.push_back({"отладочная печать", c});
        c = BoardEmu::Config();
        c.locks = true;
        cases.push_back({"умеет блокировки", c});
        c = BoardEmu::Config();
        c.version = "unknown command";
        c.unknown = "unknown command";
        cases.push_back({"версии нет, есть ругань", c});
    }
    for (auto& k : cases) {
        Rig r(k.c);
        if (!opened(r)) continue;
        CHECK(r.tx.dialect() == Dialect::Generic && !r.tx.silent(), "%s: %s", k.name, dialectName(r.tx.dialect()));
        testButtons(r, k.name);
        drive(r, k.name, 300, 20, 0);
        CHECK(r.tx.waitIdle(500), "%s: waitIdle", k.name);
        std::string q;
        if (k.c.buttonQuery) CHECK(r.tx.query("km.left()", q) && q == "0", "%s: km.left() '%s'", k.name, q.c_str());
        CHECK(r.tx.caps().buttonQuery == k.c.buttonQuery, "%s: caps.buttonQuery", k.name);
        CHECK(r.tx.caps().axisLock == k.c.locks && !r.tx.caps().axisLockDir && !r.tx.caps().axesStream, "%s: caps", k.name);
        CHECK(r.tx.setLock(Axis::Y, Dir::Both, true) == k.c.locks, "%s: setLock", k.name);
        CHECK(!r.tx.setLock(Axis::X, Dir::Pos, true) && !r.tx.setButtonLock(Button::Left, true) && !r.tx.startPhysical(),
              "%s: чего нет - false", k.name);
        if (k.c.locks) {
            CHECK(waitFor([&] { return r.emu.locked(1); }, 300), "%s: блокировка встала", k.name);
        }
        const Stats s = r.tx.stats();
        CHECK(s.queryTimeouts == 0 && s.lost == 0, "%s: тайм-аутов %lld, потеряно %lld (%s)", k.name, LL(s.queryTimeouts), LL(s.lost),
              s.lastError.c_str());
        if (!k.c.debugEvery) CHECK(s.unexpected == 0, "%s: неожиданных %lld '%s'", k.name, LL(s.unexpected), s.lastUnexpected.c_str());
        r.tx.press(Button::Middle);
        r.tx.close();
        CHECK(r.emu.result().buttons == 0 && !r.emu.locked(1), "%s: close() отпускает", k.name);
    }
    // отказы: понятная ошибка, а не "открыто"
    {
        BoardEmu::Config c;
        c.version.clear();
        Rig r(c);
        CHECK(!r.open() && r.err.find("km.version()") != std::string::npos, "молчащая плата без allowSilent: '%s'", r.err.c_str());
        c.version = "ERROR";
        c.unknown = "ERROR";
        Rig m(c);
        CHECK(!m.open(), "модем");
        c = BoardEmu::Config();
        c.lines = false;
        Rig d(c);
        CHECK(!d.open(), "плата со своим USB без DTR молчит");
    }
    {  // вслепую: кнопки, waitIdle, close
        BoardEmu::Config c;
        c.version.clear();
        Rig r(c);
        Options o;
        o.allowSilent = true;
        if (opened(r, o)) {
            testButtons(r, "вслепую");
            std::string q;
            CHECK(!r.tx.query("km.left()", q), "вслепую запросов нет");
            CHECK(r.tx.waitIdle(500) && !r.tx.readinessWarnings().empty(), "waitIdle вслепую");
            r.tx.press(Button::Left);
            r.tx.close();
            CHECK(r.emu.result().buttons == 0, "вслепую close() отпускает");
        }
    }
}

// ---- загрузка, обрывы, зависание --------------------------------------------------------------------------------------------------
static void testLife() {
    std::printf("[загрузка, обрывы, зависание]\n");
    {
        BoardEmu::Config c;
        c.nativeUsb = false;
        c.rxCap = 64;
        c.bootMs = 1600;
        c.banner = "Booting...\r\nReady\r\n";
        Rig r(c);
        Options o;
        o.windowBytes = 48;
        const int64_t t0 = qpcNow();
        if (opened(r, o, o.bootWaitMs)) {
            std::printf("  загрузка 1.6 с с приветствием: открыта за %.1f с, версия '%s'\n", qpcToMs(qpcNow() - t0) / 1000,
                        r.tx.version().c_str());
            CHECK(r.tx.version() == "km.emu", "версия, а не приветствие: '%s'", r.tx.version().c_str());
            drive(r, "UART, буфер 64, окно 48", 1000, 20, 0);
            // обрыв: плата снова грузится, нажатая кнопка повторяется только после ответа
            r.tx.press(Button::Left);
            CHECK(waitFor([&] { return r.emu.result().buttons == 1; }, 500), "нажато");
            r.emu.dropPort(1);
            CHECK(waitFor([&] { return !r.tx.connected(); }, 500), "обрыв замечен");
            CHECK(!r.tx.move(1, 1), "движение во время обрыва не копится");
            CHECK(waitFor([&] { return r.tx.connected(); }, 6000), "связь вернулась");
            CHECK(waitFor([&] { return r.emu.result().buttons == 1; }, 500), "кнопка повторена");
            CHECK(r.emu.result().boots >= 2, "плата перезагружалась");
            r.tx.release(Button::Left);
            drive(r, "после переподключения", 300, 20, 0);
        }
    }
    {
        BoardEmu::Config c;
        c.firmware = true;
        Rig r(c);
        if (opened(r)) {
            // нажатие дольше тишины 1 с: контрольные запросы не дают плате отпустить
            r.tx.press(Button::Left);
            bool held = waitFor([&] { return r.emu.result().buttons == 1; }, 300);
            for (int i = 0; i < 25; ++i) sleepMs(100), held = held && r.emu.result().buttons == 1;
            CHECK(held, "кнопка держится 2.5 с");
            // плата зависла: обрыв замечен, после оживления работает дальше
            r.emu.hang(true);
            CHECK(waitFor([&] { r.tx.move(1, 0); return r.tx.stats().disconnects == 1; }, 5000), "зависание замечено");
            r.emu.hang(false);
            CHECK(waitFor([&] { return r.tx.connected(); }, 6000), "после зависания связь вернулась (%s)", r.tx.stats().lastError.c_str());
            CHECK(waitFor([&] { return r.emu.result().buttons == 1; }, 500), "кнопка после зависания");
            r.tx.releaseAllButtons();
            CHECK(waitFor([&] { return r.emu.result().buttons == 0; }, 500), "отпущена");
        }
    }
    {  // плата стала медленнее на ходу, потом снова быстрой: темп подстраивается в обе стороны
        BoardEmu::Config c;
        Rig r(c);
        if (opened(r)) {
            drive(r, "быстрая", 300, 5, 0);
            r.emu.setCmdMs(8);
            drive(r, "замедлилась до 8 мс", 2000, 3, 0);
            const int slow = r.tx.stats().commandWindow;
            r.emu.setCmdMs(0.03);
            drive(r, "снова быстрая", 2500, 5, 0);
            CHECK(slow <= 3, "окно медленной платы %d", slow);
            const uint64_t r0 = r.emu.result().reports;
            for (int i = 0; i < 500; ++i) r.tx.move(1, 0), sleepMs(1);
            const uint64_t got = r.emu.result().reports - r0;
            CHECK(got > 400, "после замедления темп вернулся: %lld отчётов на 500 команд", LL(got));
        }
    }
    {  // USB не принимает данные: обрыв, а не вечное ожидание
        BoardEmu::Config c;
        Rig r(c);
        if (opened(r)) {
            r.emu.stick(true);
            CHECK(waitFor([&] { r.tx.move(1, 0); return r.tx.stats().disconnects >= 1; }, 5000), "порт не принимает - обрыв");
            r.emu.stick(false);
            CHECK(waitFor([&] { return r.tx.connected(); }, 6000), "вернулся");
        }
    }
    // таблица плат
    CHECK(describePort("COM5", 0x1A86, 0x55D3).linesOff && describePort("COM5", 0x1A86, 0x55D3).bauds[0] == 4000000, "MAKCU");
    CHECK(describePort("COM7", 0x2341, 0x8036).nativeUsb && !describePort("COM7", 0x2341, 0x0043).nativeUsb, "Leonardo / Uno");
    CHECK(describePort("COM8", 0x2E8A, 0x000A).nativeUsb && !describePort("COM9", 0x1234, 1).known, "Pico / незнакомый");
    {  // порт Ferrum App: ни VID, ни PID, только шина FERRUM
        const PortInfo f = describePort("COM3", 0, 0, "FERRUM\\VSP\\1&2A7B&0&0000");
        CHECK(f.known && f.linesOff && !f.board && f.bauds.size() == 1 && f.bauds[0] == 3000000, "Ferrum App: known %d", f.known);
        CHECK(!describePort("COM3", 0, 0, "ROOT\\PORTS\\0000").known, "чужой виртуальный порт");
    }
    std::string e;
    CHECK(!SerialPort("COM250", 1200).open(e) && e.find("загрузчик") != std::string::npos, "1200 бод: %s", e.c_str());
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string only = argc > 1 ? argv[1] : "";
    if (only.empty() || only == "core") testCore();
    if (only.empty() || only == "speed") testSpeed();
    if (only.empty() || only == "talk") testTalk();
    if (only.empty() || only == "life") testLife();
    std::printf("\nИТОГ: проверок %d, ошибок %d\n", g_pass + g_fail, g_fail);
    return g_fail || !g_pass ? 1 : 0;
}
