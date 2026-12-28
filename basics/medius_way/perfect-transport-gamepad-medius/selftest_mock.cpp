// Самопроверка medius_pad_transport.h без платы: имитатор платы из самой библиотеки (её сборка с --features mock).
// Проверяет, какие кадры уходят, tap(), сторож стика, отпускание, модель руки, счётчики. Windows и плата не участвуют.
//
// Нужна отдельная DLL (в обычной имитатора нет): в исходниках medius v3.6.0
//   cargo build --release -p medius-capi --features mock
// положить target\release\medius_capi.dll в отдельную папку (например mock\) и собрать и запустить там:
//   g++ -std=c++17 -O2 -Wall -Wextra -I. selftest_mock.cpp mock\medius_capi.dll -static -o mock\selftest_mock.exe
#define MEDIUS_FEATURE_MOCK
#include "medius_pad_transport.h"

#include <cstring>
#include <vector>
using namespace medius_pad;

static int checks = 0, bad = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++bad; std::printf("ОШИБКА, строка %d: %s\n", __LINE__, #c); } } while (0)

static MediusMockBox* mock;
struct Frame { uint8_t type; std::vector<uint8_t> p; };
static std::vector<Frame> frames(uint8_t type) {
    std::vector<Frame> v;
    for (uintptr_t i = 0, n = medius_mock_recorded(mock); i < n; ++i) {
        MediusFrameType t{}; uint8_t q = 0, b[64];
        const uintptr_t len = medius_mock_recorded_frame(mock, i, &t, &q, b, sizeof b);
        if (static_cast<uint8_t>(t) == type) v.push_back({type, std::vector<uint8_t>(b, b + std::min<uintptr_t>(len, sizeof b))});
    }
    return v;
}
static int32_t i32(const std::vector<uint8_t>& p, size_t o) { int32_t v; std::memcpy(&v, &p[o], 4); return v; }
static void push(int rx, int ry, int lt = 0) {
    static uint8_t seq = 0; static uint32_t ts = 1000;
    MediusPadAxisEvent e{}; e.right_x = int16_t(rx); e.right_y = int16_t(ry); e.left_trigger = uint16_t(lt);
    medius_mock_push_pad_axes(mock, seq++, ts += 1000, e); Sleep(30);
}
static void pushButtons(uint8_t dir, std::vector<int> ids) {
    static uint8_t seq = 100; static MediusUsageEvent e; std::memset(&e, 0, sizeof e);
    e.class_ = MEDIUS_CLASS_PAD_BUTTON; e.direction = dir; e.n = uint16_t(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) e.usages[i] = medius_usage_pad_button(uint8_t(ids[i]));
    medius_mock_push_usages(mock, seq++, 5000, &e); Sleep(30);
}

static void modelTests() {
    PadModel m; State h; h.axis = {0, 0, 10000, -10000, 30000, 0};
    CHECK(m.output(h, 0).axis == h.axis);
    m.setScale(2, Dir::Both, 50); CHECK(m.output(h, 0).axis[2] == 5000);
    m.inject(2, 6000, 0); CHECK(m.output(h, 0).axis[2] == 11000);
    m.setScale(2, Dir::Against, 40); CHECK(m.output(h, 0).axis[2] == 11000);           // рука по инжекту
    h.axis[2] = -10000; CHECK(m.output(h, 0).axis[2] == -2000 + 6000);                  // 50 % x 40 %
    m.inject(2, 0, 1000); CHECK(m.output(h, 1000 + 19999).axis[2] == -2000);            // ещё окно 20 мс
    CHECK(m.output(h, 1000 + 20000).axis[2] == -5000);
    m.setScale(2, Dir::Both, 100); CHECK(m.scale[2].against == 100);                    // Both сбрасывает With / Against
    m.inject(2, 65535, 0); CHECK(m.output(h, 0).axis[2] == 32767);
    m.inject(2, -65535, 0); CHECK(m.output(h, 0).axis[2] == -32768);
    m.setScale(2, Dir::Both, -100); m.inject(2, 0, 0); m.clearBearing(); CHECK(m.output(h, 0).axis[2] == 10000);
    m.setScale(2, Dir::Both, 255); CHECK(m.output(h, 0).axis[2] == -25500);
    h.axis[2] = -20000; m.inject(2, 5000, 0); CHECK(m.output(h, 0).axis[2] == -32768 + 5000);  // сперва упор, потом инжект
    m.inject(4, -65535, 0); CHECK(m.output(h, 0).axis[4] == 0);
    m.inject(4, 65535, 0); CHECK(m.output(h, 0).axis[4] == 65535);
    h.buttons = 5; m.locked = 1; m.pressed = 8; CHECK(m.output(h, 0).buttons == 12);
    // Vector: инжект по диагонали, рука строго вправо, With 0 -> остаётся поперечная часть (пример из документации LOCK)
    PadModel v; v.vector = true; v.setScale(2, Dir::With, 0); v.setScale(3, Dir::With, 0); v.inject(2, 1000, 0); v.inject(3, 1000, 0);
    State r; r.axis[2] = 12000; const State o = v.output(r, 0);
    CHECK(o.axis[2] == 6000 + 1000 && o.axis[3] == -6000 + 1000);
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    modelTests();
    mock = medius_mock_new();
    MediusPadCaps c{}; c.kind = MEDIUS_PAD_KIND_XINPUT; c.buttons = 0x7FFF; c.axes = 0x3F; c.outputs = 3;
    medius_mock_set_pad_caps(mock, c);
    MediusHealth hh{}; hh.link_up = hh.clone_configured = hh.pad_attached = 1; medius_mock_set_health(mock, hh);
    medius_mock_set_bearing(mock, 35, MEDIUS_BEARING_MODE_PER_AXIS);
    MediusDevice* d = nullptr; CHECK(medius_device_open_mock(mock, &d) == MEDIUS_STATUS_OK);
    Transport tx; std::string err; std::atomic<int> calls{0}, lastOut{0};
    tx.setHandCallback([&](const State&, const State& o) { ++calls; lastOut = o.x(Stick::Right); });
    if (!tx.attach(d, err, true)) { std::printf("не открылось: %s\n", err.c_str()); return 1; }
    std::printf("%s\n", tx.info().c_str());
    CHECK(tx.padPresent() && tx.connected() && tx.hasButton(Button::A) && !tx.hasButton(Button::LeftPaddle1));

    // --- кадры движения
    medius_mock_clear_recorded(mock);
    CHECK(tx.setRightStick(12000, -4000)); CHECK(tx.setStick(Stick::Left, 99999, 0)); CHECK(tx.setTrigger(Trigger::Right, 65535));
    auto f = frames(MEDIUS_FRAME_TYPE_MOVE); CHECK(f.size() == 3);
    if (f.size() == 3) {
        CHECK(f[0].p.size() == 10 && f[0].p[0] == 4 && i32(f[0].p, 1) == 12000 && i32(f[0].p, 5) == -4000 && f[0].p[9] == 1);
        CHECK(f[1].p[0] == 3 && i32(f[1].p, 1) == 65535);
        CHECK(f[2].p.size() == 6 && f[2].p[0] == 6 && i32(f[2].p, 1) == 65535 && f[2].p[5] == 1);
    }
    tx.setTiming(Timing::Spread); tx.setRightStick(1, 1); CHECK(frames(MEDIUS_FRAME_TYPE_MOVE).back().p[9] == 0); tx.setTiming(Timing::Now);
    CHECK(!tx.press(Button::LeftPaddle1) && tx.stats().rejected == 1);

    // --- рука и модель
    tx.setRightStick(6000, 0); tx.setStickScale(Stick::Right, Dir::Both, 50); push(10000, -3000, 700);
    const auto h = tx.hand(); CHECK(h.x(Stick::Right) == 10000 && h.y(Stick::Right) == -3000 && h.trigger(Trigger::Left) == 700 && h.live && h.ageMs >= 0);
    CHECK(tx.output().x(Stick::Right) == 11000 && lastOut == 11000 && tx.output().y(Stick::Right) == -1500 && calls > 0);
    pushButtons(MEDIUS_DIRECTION_POSITIVE, {0, 9}); pushButtons(MEDIUS_DIRECTION_NEGATIVE, {9}); pushButtons(MEDIUS_DIRECTION_BOTH, {9, 1});
    CHECK(tx.pressCount(Button::A) == 1 && tx.pressCount(Button::LeftShoulder) == 1 && tx.pressCount(Button::B) == 0);
    CHECK(tx.buttonDown(Button::B) && !tx.buttonDown(Button::A));
    CHECK(tx.setButtonLock(Button::B, true) && !tx.output().down(Button::B) && tx.hand().down(Button::B));

    // --- tap: длительность, продление, отмена
    LARGE_INTEGER q, a, z; QueryPerformanceFrequency(&q);
    const auto ms = [&] { QueryPerformanceCounter(&z); return double(z.QuadPart - a.QuadPart) * 1000 / double(q.QuadPart); };
    double worst = 0, early = 1e9;
    for (int i = 0; i < 20; ++i) {
        QueryPerformanceCounter(&a); tx.tap(Button::A, 40); CHECK(tx.output().down(Button::A));
        while (tx.output().down(Button::A) && ms() < 300) YieldProcessor();
        worst = std::max(worst, ms()); early = std::min(early, ms());
    }
    std::printf("tap 40 мс: от %.2f до %.2f мс\n", early, worst); CHECK(early >= 39.9 && worst < 45);
    medius_mock_clear_recorded(mock);
    QueryPerformanceCounter(&a); tx.tap(Button::X, 40); Sleep(20); tx.tap(Button::X, 60);
    while (tx.output().down(Button::X) && ms() < 300) YieldProcessor();
    CHECK(ms() > 75);
    f = frames(MEDIUS_FRAME_TYPE_INJECT); CHECK(f.size() == 3 && f.back().p[3] == 0);
    tx.tap(Button::Y, 30); tx.press(Button::Y); Sleep(80); CHECK(tx.output().down(Button::Y));  // press отменяет отпускание tap
    tx.setTrigger(Trigger::Right, 0); tx.tapTrigger(Trigger::Right, 30, 40000); CHECK(tx.output().trigger(Trigger::Right) == 40000); Sleep(80);
    CHECK(tx.output().trigger(Trigger::Right) == 0);

    // --- сторож стика
    tx.setStickScale(Stick::Right, Dir::Both, 0); tx.setRightStick(5000, 0); Sleep(100); CHECK(tx.output().x(Stick::Right) == 5000);
    tx.setStickTimeoutMs(50); tx.setRightStick(5000, 0);
    for (int i = 0; i < 10; ++i) { Sleep(15); tx.setRightStick(5000 + i, 0); }
    CHECK(tx.output().x(Stick::Right) == 5009);  // пока обновляем - держит
    Sleep(120); CHECK(tx.output().x(Stick::Right) == 0 && tx.stats().stickTimeouts >= 1); tx.setStickTimeoutMs(0);

    // --- вибрация, Bearing
    CHECK(tx.setRumble(30000, 0)); CHECK(frames(MEDIUS_FRAME_TYPE_OUTPUT).size() == 2);
    MediusPadOutputEvent oe{}; oe.output = MEDIUS_PAD_OUTPUT_MOTOR_HIGH; oe.level = 777; oe.duration_ms = MEDIUS_PAD_DURATION_NONE;
    medius_mock_push_pad_output(mock, 1, 1, oe); Sleep(30); CHECK(tx.hand().rumbleHigh == 777);
    CHECK(tx.setBearing(50, true));

    // --- геймпад пропал и вернулся
    hh.pad_attached = 0; medius_mock_set_health(mock, hh); Sleep(600); CHECK(!tx.padPresent() && tx.stats().padLosses == 1 && !tx.hand().live);
    hh.pad_attached = 1; medius_mock_set_health(mock, hh); Sleep(600); CHECK(tx.padPresent() && tx.hand().live);

    // --- close: всё отпущено, масштабы сняты, Bearing возвращён, RESET последним
    tx.setRightStick(100, 100); tx.press(Button::A); medius_mock_clear_recorded(mock);
    CHECK(tx.close());
    f = frames(MEDIUS_FRAME_TYPE_MOVE); CHECK(f.size() >= 1 && i32(f.back().p, 1) == 0);
    int rel = 0; for (auto& x : frames(MEDIUS_FRAME_TYPE_INJECT)) rel += x.p[3] == 0; CHECK(rel == 2);  // A и Y
    bool all100 = true; size_t locks = 0; for (auto& x : frames(MEDIUS_FRAME_TYPE_LOCK)) { ++locks; all100 = all100 && x.p[4] == 100 && x.p[5] == 0; }
    CHECK(locks == 3 && all100);  // RX, RY, кнопка B
    f = frames(MEDIUS_FRAME_TYPE_OPTION); CHECK(f.size() == 1 && f[0].p.size() >= 4 && f[0].p[1] == 35);
    CHECK(medius_mock_saw(mock, MEDIUS_FRAME_TYPE_RESET));

    // --- чужой хэндл: RESET не шлём, хэндл остаётся рабочим
    CHECK(medius_device_open_mock(mock, &d) == MEDIUS_STATUS_OK); medius_mock_clear_recorded(mock);
    CHECK(tx.attach(d, err)); tx.press(Button::A); CHECK(tx.close());
    CHECK(!medius_mock_saw(mock, MEDIUS_FRAME_TYPE_RESET)); MediusVersion v{}; CHECK(medius_device_query_version(d, &v) == MEDIUS_STATUS_OK);

    // --- инжект не снялся: close() честно говорит false
    CHECK(tx.attach(d, err, true)); hh.injection_active = 1; medius_mock_set_health(mock, hh); CHECK(!tx.close());
    medius_mock_free(mock);
    std::printf("проверок %d, ошибок %d\n", checks, bad);
    return bad ? 1 : 0;
}
