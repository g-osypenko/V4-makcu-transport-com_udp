// Стенд «помощь как на консоли» для платы на прошивке medius v3.5.0 (сторонняя прошивка, НЕ MAKCU).
//
// Задача владельца (2026-12-15): рука не блокируется целиком, а проходит частично, инжект помогает рядом с целью
// («как на консоли»), а планер программы (ABCurves) знает, сколько руки дошло до ПК, и не считает это помехой.
// Стенд даёт пощупать варианты рукой и меряет две вещи:
//   1) как ведёт себя курсор: время до круга, доля времени в круге, выходы из круга (дрожание), среднее расстояние;
//   2) знает ли программа, сколько руки дошло: модель HandModel эталона (рука из CATCH x масштаб платы) против
//      Windows (Raw Input минус отправленный инжект со сдвигом на его задержку). Ошибка - L1 разницы по окнам 20 мс
//      в % от движения руки.
//
// Окно, клик для старта, ClipCursor и Raw Input - из basics/track_bench.h; плата - через эталон
// perfect-transport-medius/medius_transport.h. Цель рисуется красным кругом; рядом с ней (--bubble) инжект тянет
// курсор к центру и ведёт за движущейся целью; дальше инжекта нет.
//
// Варианты (--variants, через запятую; по умолчанию off,pull,slow:50,against:40,magnet:40:130,vector:40,pc:50):
//   off            - помощи нет, рука 100 % (база для руки)
//   pull           - помощь, рука 100 %
//   slow:P         - помощь; в пузыре рука P % (Both), вне пузыря 100 % (переключает программа)
//   against:P      - помощь; рука против инжекта P % (Against, решает плата по Bearing)
//   magnet:A:W     - помощь; против инжекта A %, по инжекту W % (W > 100 - усиление)
//   vector:A[:W]   - как against/magnet, но Bearing в режиме Vector (поперёк инжекта рука проходит целиком)
//   pc:P           - рука на плате блокирована (0 %), программа сама отправляет её инжектом: в пузыре P %, вне 100 %
//
//   medius_assist.exe [--port COM5] [--variants LIST] [--rounds 3] [--trialms 3000] [--bubble 120] [--slowr R] [--gain 6]
//                     [--vmax 600] [--tgtspeed 0] [--now] [--render off|stock|despiked|unsmoothed] [--full]
//                     [--ride MS] [--bwin MS] [--tail US] [--lag MS] [--boardlag US] [--replay FILE] [--falloff] [--slowramp] [--log FILE]
//
// Сборка (MinGW + medius_capi.dll библиотеки medius 3.5.0):
//   g++ -std=c++17 -O2 -Wall -Wextra -I ..\..\medius\medius-capi\include -I perfect-transport-medius medius_assist.cpp
//       medius_capi.dll -lwinmm -lgdi32 -static-libgcc -static-libstdc++ -o medius_assist.exe
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "medius_transport.h"

// ---- прослойка для track_bench.h (как в medius_stress.cpp: только имена, к прошивке MAKCU отношения не имеют) ----
namespace makcu {
namespace detail {
struct Qpc {
    static int64_t freq() {
        static const int64_t f = [] {
            LARGE_INTEGER v;
            QueryPerformanceFrequency(&v);
            return static_cast<int64_t>(v.QuadPart);
        }();
        return f;
    }
    static int64_t now() {
        LARGE_INTEGER v;
        QueryPerformanceCounter(&v);
        return v.QuadPart;
    }
    static int64_t fromUs(double us) { return static_cast<int64_t>(std::llround(us * static_cast<double>(freq()) / 1e6)); }
    static double toUs(int64_t ticks) { return static_cast<double>(ticks) * 1e6 / static_cast<double>(freq()); }
};
}  // namespace detail
enum class LockTarget { X, Y, XPos, XNeg, YPos, YNeg };
enum class MouseButton { Left };
inline uint16_t lockBit(LockTarget t) { return static_cast<uint16_t>(1u << static_cast<int>(t)); }
}  // namespace makcu

#include "../track_bench.h"

namespace {

using namespace bench;
using medius_ref::Axis;
using medius_ref::Dir;

std::string g_port;
std::string g_variantList = "off,pull,slow:50,against:40,magnet:40:130,vector:40,pc:50";
int g_rounds = 3;
int g_trialMs = 3000;
double g_slowR = -1.0, g_bubble = 120.0, g_gain = 6.0, g_vmax = 600.0, g_tgtSpeed = 0.0;
bool g_now = false, g_full = false;
std::string g_render;  // пусто - не трогать
int g_ride = -1, g_bwin = -1;
int64_t g_tailUs = -1;
std::string g_log;
double g_lagMs = -1.0;  // --lag: задержка инжекта до Windows вручную (иначе подбор по pull)
std::string g_replay;  // --replay FILE: разбор сохранённого прогона без платы
int64_t g_boardLagUs = -1;  // --boardlag: HandModel::boardLagUs в работе стенда (после прогона всё равно перебирается)
bool g_falloff = false;   // --falloff: сила помощи спадает к границе пузыря
bool g_slowRamp = false;  // --slowramp: доля руки плавно от P (ближе R/2) до 100 (дальше R), шаг 5 %

// Доля руки у цели для slow и pc: ближе радиуса замедления - P %, дальше - 100 %; с --slowramp плавно между R/2 и R.
int handPct(double d, int p) {
    const double r = g_slowR >= 0 ? g_slowR : g_bubble;
    if (d >= r) return 100;
    if (!g_slowRamp || d <= r / 2) return p;
    const double f = (d - r / 2) / (r / 2);
    int v = static_cast<int>(std::lround((p + (100 - p) * f) / 5.0)) * 5;
    return std::min(100, std::max(p, v));
}

enum class Kind { Off, Pull, Slow, Against, Magnet, Vector, Pc };
struct Variant {
    Kind kind = Kind::Off;
    int a = 100, w = 100;  // slow/pc: P в a; against: a; magnet/vector: a (против), w (по)
    std::string name;
    std::wstring label;
};

bool parseVariants(std::vector<Variant>& out) {
    const std::string& s = g_variantList;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find(',', i);
        if (j == std::string::npos) j = s.size();
        const std::string t = s.substr(i, j - i);
        i = j + 1;
        if (t.empty()) continue;
        Variant v;
        v.name = t;
        int a = -1, w = -1;
        char kind[16] = {0};
        const int n = std::sscanf(t.c_str(), "%15[a-z]:%d:%d", kind, &a, &w);
        const std::string k = kind;
        wchar_t l[128];
        if (k == "off" && n == 1) {
            v.kind = Kind::Off;
            std::swprintf(l, 128, L"без помощи, рука 100 %%");
        } else if (k == "pull" && n == 1) {
            v.kind = Kind::Pull;
            std::swprintf(l, 128, L"помощь, рука 100 %%");
        } else if (k == "slow" && n == 2) {
            v.kind = Kind::Slow;
            v.a = a;
            std::swprintf(l, 128, L"помощь, у цели рука %d %%", a);
        } else if (k == "against" && n == 2) {
            v.kind = Kind::Against;
            v.a = a;
            std::swprintf(l, 128, L"помощь, против инжекта рука %d %%", a);
        } else if (k == "magnet" && n == 3) {
            v.kind = Kind::Magnet;
            v.a = a;
            v.w = w;
            std::swprintf(l, 128, L"помощь, против %d %%, по инжекту %d %%", a, w);
        } else if (k == "vector" && (n == 2 || n == 3)) {
            v.kind = Kind::Vector;
            v.a = a;
            v.w = n == 3 ? w : 100;
            std::swprintf(l, 128, L"помощь, Vector: против %d %%, по %d %%", v.a, v.w);
        } else if (k == "pc" && n == 2) {
            v.kind = Kind::Pc;
            v.a = a;
            std::swprintf(l, 128, L"помощь, рука через программу, у цели %d %%", a);
        } else {
            std::printf("[-] вариант не понят: %s\n", t.c_str());
            return false;
        }
        v.label = l;
        out.push_back(v);
    }
    return !out.empty();
}

struct TXY {
    int64_t t;
    int32_t dx, dy;
};
struct ScaleEv {  // команда масштаба на обе оси (для пересчёта модели после прогона)
    int64_t t;
    int dir, pct;
};
struct CatchEv {
    int64_t t;
    int32_t nx, ny, px, py;
};

struct Trial {
    int variant = 0, round = 0;
    int64_t t0 = 0, t1 = 0;
    double dist0 = 0, tFirstMs = -1, insideFrac = 0, meanDist = 0;
    int exits = 0;
    bool focusLost = false;
    uint64_t scaleCmds = 0, moves = 0;
};

FILE* g_lf = nullptr;
void out(const char* fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    std::fputs(line, stdout);
    if (g_lf) {
        std::fputs(line, g_lf);
        std::fflush(g_lf);
    }
}

// Сумма событий в [a, z) со сдвигом lag.
template <class F>
void sumWin(const std::vector<TXY>& v, int64_t a, int64_t z, int64_t lag, F&& f) {
    auto it = std::lower_bound(v.begin(), v.end(), a - lag, [](const TXY& e, int64_t t) { return e.t < t; });
    for (; it != v.end() && it->t + lag < z; ++it) f(*it);
}

struct ErrRes {
    double native = 0, pass = 0, actual = 0, resid = 0;  // L1 по окнам
    // Накопленный остаток (что планер не учёл бы): в конце попытки и наибольший по ходу, |x| + |y| отсчётов.
    int64_t cumX = 0, cumY = 0;
    int64_t natX = 0, natY = 0;  // сумма руки по CATCH (знак дрейфа: + - до Windows дошло больше, чем предсказано)
    double along() const { return static_cast<double>(cumX * (natX > 0 ? 1 : natX < 0 ? -1 : 0) + cumY * (natY > 0 ? 1 : natY < 0 ? -1 : 0)); }
    double driftEnd = 0, driftMax = 0;
};

// Окна 20 мс на [a, z): рука по CATCH (до масштаба), предсказанное моделью (+ рука, отправленная программой - pc),
// фактическая рука в Windows = Raw - помощь(lag); остаток = Raw - весь инжект(lag) - предсказанное платой.
ErrRes errorOf(int64_t a, int64_t z, const std::vector<CatchEv>& cat, const std::vector<TXY>& assist, const std::vector<TXY>& handSent,
    int64_t lag) {
    const int64_t w = Q::fromUs(20000.0);
    const size_t nRaw = g_rawN.load(std::memory_order_acquire);
    size_t ri = 0;
    while (ri < nRaw && g_raw[ri].t < a) ++ri;
    size_t ci = 0;
    while (ci < cat.size() && cat[ci].t < a) ++ci;
    ErrRes r;
    for (int64_t s = a; s + w <= z; s += w) {
        const int64_t e = s + w;
        int64_t rx = 0, ry = 0, nx = 0, ny = 0, px = 0, py = 0, ax = 0, ay = 0, hx = 0, hy = 0;
        for (; ri < nRaw && g_raw[ri].t < e; ++ri) {
            rx += g_raw[ri].dx;
            ry += g_raw[ri].dy;
        }
        for (; ci < cat.size() && cat[ci].t < e; ++ci) {
            nx += cat[ci].nx;
            ny += cat[ci].ny;
            px += cat[ci].px;
            py += cat[ci].py;
        }
        sumWin(assist, s, e, lag, [&](const TXY& q) {
            ax += q.dx;
            ay += q.dy;
        });
        sumWin(handSent, s, e, lag, [&](const TXY& q) {
            hx += q.dx;
            hy += q.dy;
        });
        r.native += static_cast<double>(std::llabs(nx) + std::llabs(ny));
        r.natX += nx;
        r.natY += ny;
        r.pass += static_cast<double>(std::llabs(px + hx) + std::llabs(py + hy));
        r.actual += static_cast<double>(std::llabs(rx - ax) + std::llabs(ry - ay));
        r.resid += static_cast<double>(std::llabs(rx - ax - hx - px) + std::llabs(ry - ay - hy - py));
        r.cumX += rx - ax - hx - px;
        r.cumY += ry - ay - hy - py;
        r.driftEnd = static_cast<double>(std::llabs(r.cumX) + std::llabs(r.cumY));
        r.driftMax = std::max(r.driftMax, r.driftEnd);
    }
    return r;
}

// Пересчёт модели руки после прогона с другим boardLagUs: те же события (команды масштаба, инжект, CATCH), новая модель.
// Возвращает ошибку и дрейф, как errorOf, но с предсказанием этой модели.
ErrRes replayErr(int64_t t0, int64_t t1, bool vectorMode, int bwinMs, int64_t tailUs, int64_t boardLagUs, const std::vector<CatchEv>& cat,
    const std::vector<TXY>& assist, const std::vector<TXY>& handSent, const std::vector<ScaleEv>& scales, int64_t injLag, bool resetCarry) {
    medius_ref::HandModel m;
    m.scaleResetsCarry = resetCarry;
    m.windowMs = bwinMs;
    m.vector = vectorMode;
    m.tailUs = tailUs;
    m.boardLagUs = boardLagUs;
    const int64_t from = t0 - Q::fromUs(300000.0);
    auto us = [](int64_t q) { return static_cast<int64_t>(Q::toUs(q)); };
    // Все события окна по времени: 0 - масштаб, 1 - инжект, 2 - CATCH.
    struct Ev {
        int64_t t;
        int kind;
        size_t i;
        const std::vector<TXY>* v;
    };
    std::vector<Ev> ev;
    for (size_t i = 0; i < scales.size(); ++i)
        if (scales[i].t >= from && scales[i].t < t1) ev.push_back({scales[i].t, 0, i, nullptr});
    for (const auto* v : {&assist, &handSent})
        for (size_t i = 0; i < v->size(); ++i)
            if ((*v)[i].t >= from && (*v)[i].t < t1) ev.push_back({(*v)[i].t, 1, i, v});
    for (size_t i = 0; i < cat.size(); ++i)
        if (cat[i].t >= t0 && cat[i].t < t1) ev.push_back({cat[i].t, 2, i, nullptr});
    std::stable_sort(ev.begin(), ev.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });
    std::vector<CatchEv> out;
    out.reserve(ev.size());
    for (const Ev& e : ev) {
        if (e.kind == 0) {
            const ScaleEv& s = scales[e.i];
            m.setScaleAt(us(s.t), 0, s.dir, s.pct);
            m.setScaleAt(us(s.t), 1, s.dir, s.pct);
        } else if (e.kind == 1) {
            m.onInject(us(e.t), (*e.v)[e.i].dx, (*e.v)[e.i].dy);
        } else {
            CatchEv c = cat[e.i];
            int px = 0, py = 0;
            m.weigh(us(c.t), c.nx, c.ny, px, py);
            c.px = px;
            c.py = py;
            out.push_back(c);
        }
    }
    return errorOf(t0, t1, out, assist, handSent, injLag);
}

// Сырые данные прогона в файл (<журнал>.dat), чтобы проверять гипотезы о модели без платы и без руки: --replay FILE.
// Время - QPC этого ПК (частота в строке F); формат - строки «буква и числа через пробел».
void saveDump(const std::string& path, const std::vector<Trial>& trials, const std::vector<CatchEv>& cat, const std::vector<TXY>& assist,
    const std::vector<TXY>& handSent, const std::vector<ScaleEv>& scaleLog, int bwin, int64_t modelTail) {
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) {
        out("[-] данные прогона не сохранены: %s\n", path.c_str());
        return;
    }
    std::fprintf(f, "# medius_assist dump v1\nF %lld\nP %d %lld %d %.3f %lld\nV %s\n", static_cast<long long>(Q::freq()), bwin,
        static_cast<long long>(modelTail), g_now ? 1 : 0, g_lagMs, static_cast<long long>(g_boardLagUs), g_variantList.c_str());
    for (const Trial& t : trials)
        std::fprintf(f, "T %d %d %lld %lld %d %.1f %.1f %.5f %.3f %d %llu %llu\n", t.variant, t.round, static_cast<long long>(t.t0),
            static_cast<long long>(t.t1), t.focusLost ? 1 : 0, t.dist0, t.tFirstMs, t.insideFrac, t.meanDist, t.exits,
            static_cast<unsigned long long>(t.scaleCmds), static_cast<unsigned long long>(t.moves));
    const size_t nRaw = g_rawN.load(std::memory_order_acquire);
    for (size_t i = 0; i < nRaw; ++i) std::fprintf(f, "R %lld %d %d\n", static_cast<long long>(g_raw[i].t), g_raw[i].dx, g_raw[i].dy);
    for (const CatchEv& c : cat) std::fprintf(f, "C %lld %d %d %d %d\n", static_cast<long long>(c.t), c.nx, c.ny, c.px, c.py);
    for (const TXY& a : assist) std::fprintf(f, "A %lld %d %d\n", static_cast<long long>(a.t), a.dx, a.dy);
    for (const TXY& h : handSent) std::fprintf(f, "H %lld %d %d\n", static_cast<long long>(h.t), h.dx, h.dy);
    for (const ScaleEv& e : scaleLog) std::fprintf(f, "S %lld %d %d\n", static_cast<long long>(e.t), e.dir, e.pct);
    std::fclose(f);
    out("[+] данные прогона: %s (пересчёт без платы: medius_assist.exe --replay %s)\n", path.c_str(), path.c_str());
}

int analyze(const std::vector<Variant>& vars, const std::vector<Trial>& trials, const std::vector<CatchEv>& cat,
    const std::vector<TXY>& assist, const std::vector<TXY>& handSent, const std::vector<ScaleEv>& scaleLog, int bwin, int64_t modelTail);

// --replay: разбор сохранённого прогона без платы и окна.
int runReplay(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) {
        std::printf("[-] не открылся %s\n", path.c_str());
        return 1;
    }
    std::vector<Trial> trials;
    std::vector<CatchEv> cat;
    std::vector<TXY> assist, handSent;
    std::vector<ScaleEv> scaleLog;
    int bwin = 20;
    int64_t modelTail = 8000;
    long long freq = 0;
    size_t nRaw = 0;
    char line[4096];
    while (std::fgets(line, sizeof(line), f)) {
        long long t = 0, t1 = 0, a = 0, b = 0;
        int x = 0, y = 0, z = 0, w = 0;
        switch (line[0]) {
        case 'F': std::sscanf(line + 2, "%lld", &freq); break;
        case 'P': {
            int now = 0;
            double lagMs = -1;
            long long tail = 8000, bl = -1;
            std::sscanf(line + 2, "%d %lld %d %lf %lld", &bwin, &tail, &now, &lagMs, &bl);
            modelTail = tail;
            g_now = now != 0;
            if (g_lagMs < 0) g_lagMs = lagMs;
            break;
        }
        case 'V': {
            std::string v = line + 2;
            while (!v.empty() && (v.back() == '\n' || v.back() == '\r')) v.pop_back();
            g_variantList = v;
            break;
        }
        case 'T': {
            Trial tr;
            int fl = 0;
            unsigned long long sc = 0, mv = 0;
            std::sscanf(line + 2, "%d %d %lld %lld %d %lf %lf %lf %lf %d %llu %llu", &tr.variant, &tr.round, &t, &t1, &fl, &tr.dist0, &tr.tFirstMs,
                &tr.insideFrac, &tr.meanDist, &tr.exits, &sc, &mv);
            tr.t0 = t;
            tr.t1 = t1;
            tr.focusLost = fl != 0;
            tr.scaleCmds = sc;
            tr.moves = mv;
            trials.push_back(tr);
            break;
        }
        case 'R':
            if (std::sscanf(line + 2, "%lld %d %d", &t, &x, &y) == 3 && nRaw < kRawCap) g_raw[nRaw++] = RawEv{t, x, y, nullptr};
            break;
        case 'C':
            if (std::sscanf(line + 2, "%lld %d %d %d %d", &t, &x, &y, &z, &w) == 5) cat.push_back({t, x, y, z, w});
            break;
        case 'A':
            if (std::sscanf(line + 2, "%lld %d %d", &t, &x, &y) == 3) assist.push_back({t, x, y});
            break;
        case 'H':
            if (std::sscanf(line + 2, "%lld %d %d", &t, &x, &y) == 3) handSent.push_back({t, x, y});
            break;
        case 'S':
            if (std::sscanf(line + 2, "%lld %lld %lld", &t, &a, &b) == 3) scaleLog.push_back({t, static_cast<int>(a), static_cast<int>(b)});
            break;
        default: break;
        }
    }
    std::fclose(f);
    g_rawN.store(nRaw, std::memory_order_release);
    if (freq && freq != Q::freq()) std::printf("[!] частота QPC в файле %lld, на этом ПК %lld - время пересчитывается неверно\n", freq,
        static_cast<long long>(Q::freq()));
    std::vector<Variant> vars;
    if (!parseVariants(vars)) return 2;
    std::printf("[+] %s: попыток %zu, Raw %zu, CATCH %zu, помощь %zu, рука программы %zu, команд масштаба %zu\n", path.c_str(), trials.size(), nRaw,
        cat.size(), assist.size(), handSent.size(), scaleLog.size());
    return analyze(vars, trials, cat, assist, handSent, scaleLog, bwin, modelTail);
}

// Разбор прогона: по живым данным или по файлу (--replay).
int analyze(const std::vector<Variant>& vars, const std::vector<Trial>& trials, const std::vector<CatchEv>& cat,
    const std::vector<TXY>& assist, const std::vector<TXY>& handSent, const std::vector<ScaleEv>& scaleLog, int bwin, int64_t modelTail) {
    // Задержка инжекта до Windows: по попыткам «pull» (рука 100 %: предсказание = рука, ошибка только от сдвига).
    int64_t lag = Q::fromUs(g_now ? 500.0 : 5000.0);
    bool lagFit = false;
    {
        double best = -1;
        for (double ms = 0.0; g_lagMs < 0 && ms <= 12.0; ms += 0.25) {
            double e = 0;
            int used = 0;
            for (const auto& t : trials) {
                if (vars[static_cast<size_t>(t.variant)].kind != Kind::Pull) continue;
                e += errorOf(t.t0, t.t1, cat, assist, handSent, Q::fromUs(ms * 1000.0)).resid;
                ++used;
            }
            if (!used) break;
            if (best < 0 || e < best) {
                best = e;
                lag = Q::fromUs(ms * 1000.0);
                lagFit = true;
            }
        }
    }
    if (g_lagMs >= 0) lag = Q::fromUs(g_lagMs * 1000.0);
    out("[+] задержка инжекта до Windows %s: %.2f мс\n", g_lagMs >= 0 ? "(--lag)" : lagFit ? "по попыткам pull" : "(pull нет - по умолчанию)", Q::toUs(lag) / 1000.0);

    out("\n №  | круг | вариант                | до круга, пикс | первый вход, мс | в круге, %% | выходов | ср. расст., пикс | рука CATCH | "
        "дошло (Windows) | доля, %% | ошибка модели, %% | дрейф конец/макс, отсч. | команд масштаба | замечания\n");
    struct Agg {
        int n = 0, reached = 0;
        double tFirst = 0, inside = 0, exits = 0, dist = 0, native = 0, actual = 0, resid = 0, driftEnd = 0, driftMax = 0;
    };
    std::vector<Agg> agg(vars.size());
    for (size_t i = 0; i < trials.size(); ++i) {
        const Trial& t = trials[i];
        const Variant& v = vars[static_cast<size_t>(t.variant)];
        const ErrRes e = errorOf(t.t0, t.t1, cat, assist, handSent, lag);
        std::string note;
        if (t.focusLost) note += "окно теряло фокус; ";
        if (e.native < 300) note += "мало руки; ";
        if (t.tFirstMs < 0) note += "в круг не попали; ";
        out("%3zu | %4d | %-22s | %14.0f | %15.0f | %9.1f | %7d | %16.1f | %10.0f | %15.0f | %7.1f | %16.1f | %9.0f / %-9.0f | %15llu | %s\n", i, t.round + 1,
            v.name.c_str(), t.dist0, t.tFirstMs, 100.0 * t.insideFrac, t.exits, t.meanDist, e.native, e.actual,
            e.native > 0 ? 100.0 * e.actual / e.native : 0.0, e.native > 0 ? 100.0 * e.resid / e.native : 0.0,
            e.driftEnd, e.driftMax,
            static_cast<unsigned long long>(t.scaleCmds), note.c_str());
        if (t.focusLost) continue;
        Agg& a = agg[static_cast<size_t>(t.variant)];
        ++a.n;
        if (t.tFirstMs >= 0) {
            ++a.reached;
            a.tFirst += t.tFirstMs;
            a.inside += t.insideFrac;
            a.exits += t.exits;
            a.dist += t.meanDist;
        }
        a.native += e.native;
        a.actual += e.actual;
        a.resid += e.resid;
        a.driftEnd += e.driftEnd;
        a.driftMax += e.driftMax;
    }
    out("\nИтог по вариантам (попытки без потери фокуса; время, в круге, выходы, расстояние - по попыткам, где в круг попали):\n");
    out("вариант                | попыток | попали | первый вход, мс | в круге, %% | выходов | ср. расст., пикс | доля руки, %% | ошибка модели, %% | дрейф конец/макс (ср.), отсч.\n");
    for (size_t i = 0; i < vars.size(); ++i) {
        const Agg& a = agg[i];
        const double r = a.reached ? 1.0 / a.reached : 0.0;
        out("%-22s | %7d | %6d | %15.0f | %9.1f | %7.1f | %16.1f | %12.1f | %15.1f | %9.1f / %.1f\n", vars[i].name.c_str(), a.n, a.reached, a.tFirst * r,
            100.0 * a.inside * r, a.exits * r, a.dist * r, a.native > 0 ? 100.0 * a.actual / a.native : 0.0,
            a.native > 0 ? 100.0 * a.resid / a.native : 0.0, a.n ? a.driftEnd / a.n : 0.0, a.n ? a.driftMax / a.n : 0.0);
    }
    out("доля руки = |Windows - помощь| / |рука по CATCH| (окна 20 мс); ошибка модели = |Windows - весь инжект - предсказанное моделью| / |рука|.\n"
        "Для pc рука идёт инжектом программы: «предсказанное» - то, что программа сама отправила. В off/pull ошибка - точность самой меры.\n"
        "Дрейф - накопленный за попытку остаток |Σx| + |Σy|: сколько руки (или инжекта) планер не учёл бы; конец - на последнем окне, макс - наибольший по ходу.\n");
    // Пересчёт модели с другими допущениями: boardLagUs (сдвиг часов «ПК -> плата») и «смена масштаба обнуляет дробный
    // остаток» (гипотеза). Попытки, где модель что-то решает (масштаб не 100 %): всё, кроме off и pull.
    out("\nПересчёт модели руки (попытки с масштабом, без потери фокуса; среднее по попыткам; «вдоль руки» > 0 - до Windows дошло больше предсказанного):\n");
    out("остаток при смене масштаба | boardLag, мкс | попыток | ошибка в окнах, %% | дрейф конец, отсч. | дрейф макс, отсч. | дрейф вдоль руки, отсч.\n");
    double bestScore = -1;
    int64_t bestLag = 0;
    bool bestReset = false;
    for (int reset = 0; reset < 2; ++reset) {
        for (int64_t bl : {0, 500, 1000, 2000}) {
            double native = 0, resid = 0, dEnd = 0, dMax = 0, dAlong = 0;
            int n = 0;
            for (const auto& t : trials) {
                const Kind k = vars[static_cast<size_t>(t.variant)].kind;
                if (t.focusLost || k == Kind::Off || k == Kind::Pull) continue;
                const ErrRes e = replayErr(t.t0, t.t1, k == Kind::Vector, bwin, modelTail, bl, cat, assist, handSent, scaleLog, lag, reset != 0);
                native += e.native;
                resid += e.resid;
                dEnd += e.driftEnd;
                dMax += e.driftMax;
                dAlong += e.along();
                ++n;
            }
            if (!n) break;
            out("%26s | %13lld | %7d | %17.1f | %17.1f | %16.1f | %22.1f\n", reset ? "обнуляется" : "копится", static_cast<long long>(bl), n,
                native > 0 ? 100.0 * resid / native : 0.0, dEnd / n, dMax / n, dAlong / n);
            const double score = (dEnd + dMax) / n;
            if (bestScore < 0 || score < bestScore) {
                bestScore = score;
                bestLag = bl;
                bestReset = reset != 0;
            }
        }
    }
    if (bestScore >= 0) {
        out("[+] наименьший дрейф: остаток %s, boardLagUs = %lld мкс\n", bestReset ? "обнуляется при смене масштаба" : "копится (как в документации)",
            static_cast<long long>(bestLag));
    }
    return 0;
}

int runAssistMedius() {
    std::vector<Variant> vars;
    if (!parseVariants(vars)) return 2;
    medius_ref::Transport tx;
    std::string err;
    if (!tx.open(g_port, err)) {
        std::printf("[-] %s\n", err.c_str());
        return 1;
    }
    if (g_log.empty()) {
        SYSTEMTIME lt;
        GetLocalTime(&lt);
        char p[96];
        std::snprintf(p, sizeof(p), "medius_assist_%04u%02u%02u_%02u%02u%02u.log", lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute,
            lt.wSecond);
        g_log = p;
    }
    g_lf = std::fopen(g_log.c_str(), "a");
    MediusBearing b0{};
    MediusRenderStatus r0{};
    bool ride0 = false;
    uint32_t rideMs0 = 0;
    tx.queryOptions(b0, r0, ride0, rideMs0);
    out("[+] %s\n", tx.info().c_str());
    out("[+] Options до стенда: Bearing %u мс %s, Render mode %d full %u (профиль %s), riding %s %u мс\n", b0.window_ms,
        b0.mode == MEDIUS_BEARING_MODE_VECTOR ? "Vector" : "по осям", static_cast<int>(r0.mode), r0.full, r0.ready ? "выучен" : "НЕ выучен",
        ride0 ? "вкл" : "выкл", rideMs0);
    // Настройки стенда (эталон вернёт прежние в close()).
    if (!g_render.empty()) {
        uint8_t m = MEDIUS_RENDER_MODE_DESPIKED;
        if (g_render == "off") m = MEDIUS_RENDER_MODE_OFF;
        else if (g_render == "stock") m = MEDIUS_RENDER_MODE_STOCK;
        else if (g_render == "unsmoothed") m = MEDIUS_RENDER_MODE_UNSMOOTHED;
        tx.setRender(m, g_full);
    } else if (g_full) {
        tx.setRender(static_cast<uint8_t>(r0.mode), true);
    }
    if (g_ride >= 0) tx.setRiding(g_ride);
    const int bwin = g_bwin >= 0 ? g_bwin : b0.window_ms;
    tx.setBearing(bwin, false);  // по осям; Vector включает вариант vector на свою попытку
    tx.setImmediate(g_now);
    if (g_tailUs >= 0) tx.setModelTailUs(g_tailUs);
    if (g_boardLagUs >= 0) tx.setModelBoardLagUs(g_boardLagUs);
    {
        MediusBearing b{};
        MediusRenderStatus r{};
        bool on = false;
        uint32_t ms = 0;
        tx.queryOptions(b, r, on, ms);
        out("[+] Options стенда: Bearing %u мс, Render mode %d full %u, riding %s %u мс; инжект %s; модель: «в пути» %.1f мс\n", b.window_ms,
            static_cast<int>(r.mode), r.full, on ? "вкл" : "выкл", ms, g_now ? "move_rel_now (мимо рендерера)" : "move_rel (через рендерер)",
            static_cast<double>(tx.handModel().tailUs) / 1000.0);
    }
    out("[+] варианты: %s; попыток каждого %d по %d мс; пузырь %.0f пикс, усиление %.1f 1/с, предел %.0f пикс/с%s; замедление руки ближе %.0f пикс.%s; цель %s; журнал %s\n",
        g_variantList.c_str(), g_rounds, g_trialMs, g_bubble, g_gain, g_vmax, g_falloff ? ", сила спадает к краю пузыря" : "",
        g_slowR >= 0 ? g_slowR : g_bubble, g_slowRamp ? " (плавно от R/2)" : "",
        g_tgtSpeed > 0 ? "движется" : "стоит", g_log.c_str());

    // Поток руки: всё в память, для pc - накопитель руки, которую программа отправит сама.
    std::mutex cm;
    std::vector<CatchEv> cat;
    cat.reserve(1 << 20);
    std::atomic<int64_t> pcHandX{0}, pcHandY{0};
    if (!tx.startPhysical(nullptr, [&](int nx, int ny, int px, int py, int64_t q) {
            pcHandX += nx;
            pcHandY += ny;
            std::lock_guard<std::mutex> g(cm);
            cat.push_back({q, nx, ny, px, py});
        })) {
        out("[-] поток руки CATCH не включился - мерить нечем\n");
        return 1;
    }
    std::vector<TXY> assist, handSent;
    std::vector<ScaleEv> scaleLog;
    auto logScale = [&](int dir, int pct) { scaleLog.push_back({Q::now(), dir, pct}); };
    assist.reserve(1 << 20);
    handSent.reserve(1 << 20);

    static const wchar_t* const kBig = L"ВЕДИТЕ КУРСОР В КРАСНЫЙ КРУГ И ДЕРЖИТЕ";
    static wchar_t small[256];
    std::swprintf(small, 256, L"рядом с кругом курсор притягивается; варианты меняются сами; Esc - досрочно");
    say(kBig, small);
    sleepMs(2500.0);

    POINT org{0, 0};
    ClientToScreen(g_ui.hwnd, &org);
    const int x0 = g_ui.clip.left - org.x + 40, x1 = g_ui.clip.right - org.x - 40;
    const int y0 = g_ui.clip.top - org.y + 40, y1 = g_ui.clip.bottom - org.y - 40;
    uint32_t rng = static_cast<uint32_t>(Q::now()) | 1u;
    auto rnd = [&rng](int lo, int hi) {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return lo + static_cast<int>(rng % static_cast<uint32_t>(hi - lo + 1));
    };
    // Порядок: в каждом круге все варианты, перемешаны.
    std::vector<std::pair<int, int>> order;
    for (int r = 0; r < g_rounds; ++r) {
        std::vector<int> idx(vars.size());
        for (size_t i = 0; i < idx.size(); ++i) idx[i] = static_cast<int>(i);
        for (size_t i = idx.size(); i > 1; --i) std::swap(idx[i - 1], idx[static_cast<size_t>(rnd(0, static_cast<int>(i) - 1))]);
        for (int v : idx) order.push_back({r, v});
    }
    std::vector<Trial> trials;
    (void)Q::now();
    for (size_t n = 0; n < order.size() && !g_stop.load(); ++n) {
        Trial tr;
        tr.round = order[n].first;
        tr.variant = order[n].second;
        const Variant& v = vars[static_cast<size_t>(tr.variant)];
        std::swprintf(small, 256, L"вариант: %ls   |   попытка %zu из %zu; Esc - досрочно", v.label.c_str(), n + 1, order.size());
        say(kBig, small);
        // Настройка варианта на плате (до появления цели).
        switch (v.kind) {
        case Kind::Off: case Kind::Pull: case Kind::Slow: break;
        case Kind::Against: logScale(4, v.a); tx.setAgainstScale(v.a); break;
        case Kind::Magnet: logScale(4, v.a); tx.setAgainstScale(v.a); logScale(3, v.w); tx.setWithScale(v.w); break;
        case Kind::Vector: tx.setBearing(bwin, true); logScale(4, v.a); tx.setAgainstScale(v.a); logScale(3, v.w); tx.setWithScale(v.w); break;
        case Kind::Pc: logScale(0, 0); tx.setSensitivity(0); break;
        }
        const POINT c0 = cursorClient();
        double gx = 0, gy = 0;
        for (int k = 0; k < 200; ++k) {
            gx = rnd(x0, x1);
            gy = rnd(y0, y1);
            if (std::hypot(gx - c0.x, gy - c0.y) >= 200.0) break;
        }
        double gvx = g_tgtSpeed > 0 ? (rnd(0, 1) ? g_tgtSpeed : -g_tgtSpeed) : 0.0;
        tr.dist0 = std::hypot(gx - c0.x, gy - c0.y);
        showTarget(static_cast<int>(gx), static_cast<int>(gy));
        const auto st0 = tx.stats();
        pcHandX.exchange(0);
        pcHandY.exchange(0);
        double fx = 0, fy = 0, hfx = 0, hfy = 0;
        int slowPct = 100;
        bool inside = false;
        int64_t insideTicks = 0, afterTicks = 0;
        double distSum = 0;
        tr.t0 = Q::now();
        int64_t due = tr.t0;
        const int64_t tEnd = tr.t0 + Q::fromUs(g_trialMs * 1000.0);
        int tick = 0;
        while (!g_stop.load()) {
            spinUntil(due);
            due += Q::fromUs(1000.0);
            const int64_t now = Q::now();
            if (now >= tEnd) break;
            if (!foreground()) tr.focusLost = true;
            // Цель.
            if (gvx != 0.0) {
                gx += gvx * 0.001;
                if (gx < x0) { gx = x0; gvx = -gvx; }
                if (gx > x1) { gx = x1; gvx = -gvx; }
                if ((++tick & 15) == 0) showTarget(static_cast<int>(gx), static_cast<int>(gy));
            }
            const POINT p = cursorClient();
            const double ex = gx - p.x, ey = gy - p.y, d = std::hypot(ex, ey);
            const bool in = d <= kTgtR;
            if (in && tr.tFirstMs < 0) tr.tFirstMs = Q::toUs(now - tr.t0) / 1000.0;
            if (tr.tFirstMs >= 0) {
                ++afterTicks;
                distSum += d;
                if (in) ++insideTicks;
                if (inside && !in) ++tr.exits;
            }
            inside = in;
            const bool active = v.kind != Kind::Off && d <= g_bubble;
            // Помощь: ведём за целью и тянем к центру (мёртвая зона 2 пикс.), не быстрее vmax.
            double vx = 0, vy = 0;
            if (active) {
                vx = gvx;
                vy = 0;
                if (d > 2.0) {
                    vx += g_gain * ex;
                    vy += g_gain * ey;
                }
                const double sp = std::hypot(vx, vy);
                if (sp > g_vmax) {
                    vx *= g_vmax / sp;
                    vy *= g_vmax / sp;
                }
                if (g_falloff) {  // сила помощи: 100 % у центра, 0 на границе пузыря
                    const double wgt = std::max(0.0, 1.0 - d / g_bubble);
                    vx *= wgt;
                    vy *= wgt;
                }
            }
            fx += vx * 0.001;
            fy += vy * 0.001;
            const int ax = static_cast<int>(std::lround(fx)), ay = static_cast<int>(std::lround(fy));
            fx -= ax;
            fy -= ay;
            if (!active) fx = fy = 0;  // вне пузыря остаток не копить
            int hx = 0, hy = 0;
            if (v.kind == Kind::Slow) {
                const int want = active ? handPct(d, v.a) : 100;
                if (want != slowPct) {
                    logScale(0, want);
                    tx.setSensitivity(want);
                    slowPct = want;
                }
            } else if (v.kind == Kind::Pc) {
                const int64_t nx = pcHandX.exchange(0), ny = pcHandY.exchange(0);
                const double k = (active ? handPct(d, v.a) : 100) / 100.0;
                hfx += static_cast<double>(nx) * k;
                hfy += static_cast<double>(ny) * k;
                hx = static_cast<int>(hfx);
                hy = static_cast<int>(hfy);
                hfx -= hx;
                hfy -= hy;
            }
            if (ax || ay || hx || hy) {
                const int64_t ts = Q::now();
                if (tx.move(ax + hx, ay + hy)) {
                    if (ax || ay) assist.push_back({ts, ax, ay});
                    if (hx || hy) handSent.push_back({ts, hx, hy});
                }
            }
        }
        tr.t1 = Q::now();
        showTarget(-1, -1);
        if (afterTicks) {
            tr.insideFrac = static_cast<double>(insideTicks) / static_cast<double>(afterTicks);
            tr.meanDist = distSum / static_cast<double>(afterTicks);
        }
        const auto st1 = tx.stats();
        tr.scaleCmds = st1.scaleCommands - st0.scaleCommands;
        tr.moves = st1.moves - st0.moves;
        // Снять вариант с платы.
        logScale(0, 100);
        tx.unlockAll();
        if (v.kind == Kind::Vector) tx.setBearing(bwin, false);
        trials.push_back(tr);
        sleepMs(700.0);
    }
    showTarget(-1, -1);
    sleepMs(300.0);  // хвост инжекта доходит до Windows
    const medius_ref::Transport::Physical ph = tx.physical();
    const auto st = tx.stats();
    const int64_t modelTail = tx.handModel().tailUs;
    tx.close();  // масштаб 100 %, Options как были, RESET
    say(L"ГОТОВО");
    out("[+] эталон: move %llu (ошибок %llu), команд масштаба %llu; CATCH событий %llu, потеряно %llu; кадров %llu/%llu, CRC-отбросов %llu, "
        "переподключений %llu\n",
        static_cast<unsigned long long>(st.moves), static_cast<unsigned long long>(st.moveErrors),
        static_cast<unsigned long long>(st.scaleCommands), static_cast<unsigned long long>(ph.samples),
        static_cast<unsigned long long>(ph.dropped), static_cast<unsigned long long>(st.framesTx), static_cast<unsigned long long>(st.framesRx),
        static_cast<unsigned long long>(st.crcDrops), static_cast<unsigned long long>(st.reconnects));
    if (trials.empty()) return 1;
    Sleep(50);
    std::lock_guard<std::mutex> g(cm);
    saveDump(g_log + ".dat", trials, cat, assist, handSent, scaleLog, bwin, modelTail);
    const int rc = analyze(vars, trials, cat, assist, handSent, scaleLog, bwin, modelTail);
    if (g_lf) std::fclose(g_lf);
    return rc;
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    for (int i = 1; i < argc; ++i) {
        const bool more = i + 1 < argc;
        const char* k = argv[i];
        if (!std::strcmp(k, "--port") && more) g_port = argv[++i];
        else if (!std::strcmp(k, "--variants") && more) g_variantList = argv[++i];
        else if (!std::strcmp(k, "--rounds") && more) g_rounds = std::max(1, std::atoi(argv[++i]));
        else if (!std::strcmp(k, "--trialms") && more) g_trialMs = std::max(500, std::atoi(argv[++i]));
        else if (!std::strcmp(k, "--bubble") && more) g_bubble = std::atof(argv[++i]);
        else if (!std::strcmp(k, "--slowr") && more) g_slowR = std::atof(argv[++i]);
        else if (!std::strcmp(k, "--gain") && more) g_gain = std::atof(argv[++i]);
        else if (!std::strcmp(k, "--vmax") && more) g_vmax = std::atof(argv[++i]);
        else if (!std::strcmp(k, "--tgtspeed") && more) g_tgtSpeed = std::atof(argv[++i]);
        else if (!std::strcmp(k, "--now")) g_now = true;
        else if (!std::strcmp(k, "--render") && more) g_render = argv[++i];
        else if (!std::strcmp(k, "--full")) g_full = true;
        else if (!std::strcmp(k, "--ride") && more) g_ride = std::atoi(argv[++i]);
        else if (!std::strcmp(k, "--bwin") && more) g_bwin = std::atoi(argv[++i]);
        else if (!std::strcmp(k, "--tail") && more) g_tailUs = std::atoll(argv[++i]);
        else if (!std::strcmp(k, "--log") && more) g_log = argv[++i];
        else if (!std::strcmp(k, "--lag") && more) g_lagMs = std::atof(argv[++i]);
        else if (!std::strcmp(k, "--boardlag") && more) g_boardLagUs = std::atoll(argv[++i]);
        else if (!std::strcmp(k, "--replay") && more) g_replay = argv[++i];
        else if (!std::strcmp(k, "--falloff")) g_falloff = true;
        else if (!std::strcmp(k, "--slowramp")) g_slowRamp = true;
        else {
            std::printf("medius_assist.exe [--port COM5] [--variants off,pull,slow:50,against:40,magnet:40:130,vector:40,pc:50] [--rounds 3]\n"
                        "    [--trialms 3000] [--bubble 120] [--slowr R] [--gain 6] [--vmax 600] [--tgtspeed 0] [--now] [--render off|stock|despiked|unsmoothed]\n"
                        "    [--full] [--ride MS] [--bwin MS] [--tail US] [--lag MS] [--boardlag US] [--replay FILE] [--falloff] [--slowramp] [--log FILE]\n");
            return 2;
        }
    }
    if (!g_render.empty() && g_render != "off" && g_render != "stock" && g_render != "despiked" && g_render != "unsmoothed") {
        std::printf("[-] --render off | stock | despiked | unsmoothed\n");
        return 2;
    }
    if (!g_replay.empty()) return runReplay(g_replay);
    SetConsoleCtrlHandler(onCtrl, TRUE);
    timeBeginPeriod(1);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    std::thread ui(uiThread);
    while (!g_ui.ready.load()) Sleep(5);
    say(L"КЛИКНИТЕ В ЭТО ОКНО", L"тест начнётся по клику");
    int rc = 1;
    if (!waitClick(300.0)) std::printf("[-] клика в окно теста не было, тест не запускался\n");
    else rc = runAssistMedius();
    g_cleanDone = true;
    Sleep(800);
    g_stop = true;
    ui.join();
    timeEndPeriod(1);
    return rc;
}
