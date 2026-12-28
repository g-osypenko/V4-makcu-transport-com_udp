// Ferrum-only stages of ferrum_test.exe. Included by ../../field_test/km_field_test.cpp inside its anonymous namespace
// when it is built with -DFERRUM_FULL (build.bat here). What each stage answers: README.md.
//
// Three records are compared all the time: H - the hand as Ferrum reports it (km.axes, before scale and locks), I - what we
// injected, W - what Windows received. The hand model (H * the scale in effect, with the fraction carried over) must give W:
// that is exactly what a planner needs to know "how much of the hand has reached the PC".

struct PathEv {
    int64_t t;
    double x, y;
};
struct ScaleEv {
    int64_t t;
    double v[2][2];  // [X, Y][+, -]
};
struct Rec {
    std::string name;
    size_t mark = 0;
    int64_t t0 = 0, t1 = 0;
    std::vector<PathEv> hand, inj, win;
    std::vector<ScaleEv> scale;
};
struct XY {
    double x, y;
};

FILE* g_dat = nullptr;      // raw records for our own analysis: H, I, W, S lines
long g_datBytes = 0;
double g_sc[2][2] = {{1, 1}, {1, 1}};
double g_handDelay = 0;     // Windows sees the hand this much later than km.axes reports it, ms
double g_scaleLag = 0;      // scale command -> first scaled report, ms
bool g_carryReset = false;  // changing the scale drops the fraction
bool g_axesOk = false, g_scaleOk = false;

void evReset() {  // between stages: marks do not live longer than a stage
    std::lock_guard<std::mutex> g(g_evM);
    g_ev.clear();
}

void dump(const Rec& r) {
    if (!g_dat || g_datBytes > 40000000) return;
    std::string s = "# " + r.name + fmt(" %.2f ms\n", qpcToMs(r.t1 - r.t0));
    auto path = [&](char k, const std::vector<PathEv>& v) {
        for (const PathEv& e : v) s += fmt("%c,%.2f,%g,%g\n", k, qpcToMs(e.t - r.t0), e.x, e.y);
    };
    path('H', r.hand);
    path('I', r.inj);
    path('W', r.win);
    for (const ScaleEv& e : r.scale) s += fmt("S,%.2f,%g,%g,%g,%g\n", qpcToMs(e.t - r.t0), e.v[0][0], e.v[0][1], e.v[1][0], e.v[1][1]);
    std::fwrite(s.data(), 1, s.size(), g_dat);
    std::fflush(g_dat);
    g_datBytes += static_cast<long>(s.size());
}

// ---- recording --------------------------------------------------------------------------------------------------------
// Takes complete "Axes(x, y, w)" lines out of the answers; an unfinished line stays for the next call.
void takeAxes(Raw& raw, std::vector<PathEv>& out) {
    std::string& rx = raw.rx;
    size_t done = rx.size() > 5 ? rx.size() - 5 : 0;
    for (size_t p = 0; (p = rx.find("Axes(", p)) != std::string::npos;) {
        const size_t e = rx.find(')', p);
        if (e == std::string::npos) {
            done = p;
            break;
        }
        int x = 0, y = 0;
        if (std::sscanf(rx.c_str() + p, "Axes(%d ,%d", &x, &y) == 2 && (x || y)) out.push_back({raw.lastRx, double(x), double(y)});
        p = e + 1;
        done = std::max(done, p);
    }
    rx.erase(0, done);
}

std::string num(double v) {
    std::string s = fmt("%.3f", v);
    while (s.back() == '0') s.pop_back();
    if (s.back() == '.') s.pop_back();
    return s;
}

void setScale(Ctx& c, Rec* r, double xp, double xn, double yp, double yn) {
    const double want[2][2] = {{xp, xn}, {yp, yn}};
    std::string s;
    for (int a = 0; a < 2; ++a) {
        const std::string n = a ? "km.scale_my" : "km.scale_mx";
        const bool p = want[a][0] != g_sc[a][0], m = want[a][1] != g_sc[a][1];
        if (want[a][0] == want[a][1] && (p || m)) s += n + "(" + num(want[a][0]) + ")\r\n";
        else {
            if (p) s += n + "+(" + num(want[a][0]) + ")\r\n";
            if (m) s += n + "-(" + num(want[a][1]) + ")\r\n";
        }
        g_sc[a][0] = want[a][0];
        g_sc[a][1] = want[a][1];
    }
    if (s.empty()) return;
    c.locked = true;  // letGo() puts the scale back
    c.raw.write(s);
    if (r) r->scale.push_back({qpcNow(), {{xp, xn}, {yp, yn}}});
}

void recBegin(Ctx& c, Rec& r, const std::string& name) {
    r = Rec();
    r.name = name;
    c.raw.clear();
    r.mark = evMark();
    r.t0 = qpcNow();
    r.scale.push_back({r.t0, {{g_sc[0][0], g_sc[0][1]}, {g_sc[1][0], g_sc[1][1]}}});
}
// tick(ms since the start) may send commands
template <class F>
void recRun(Ctx& c, Rec& r, double ms, F tick) {
    const int64_t end = r.t0 + msToQpc(ms);
    while (qpcNow() < end && !over() && !c.raw.dead) {
        c.raw.pump();
        takeAxes(c.raw, r.hand);
        tick(qpcToMs(qpcNow() - r.t0));
        Sleep(0);
    }
    r.t1 = qpcNow();
}
void takeWin(Ctx& c, Rec& r) {
    for (const Ev& e : evSince(r.mark))
        if (e.dev == c.injDev && (e.dx || e.dy)) r.win.push_back({e.t, double(e.dx), double(e.dy)});
}
void recEnd(Ctx& c, Rec& r) {
    for (const int64_t t = qpcNow(); qpcToMs(qpcNow() - t) < 60 && !g_stop.load(); Sleep(1)) {  // the last reports are still on their way
        c.raw.pump();
        takeAxes(c.raw, r.hand);
    }
    takeWin(c, r);
    dump(r);
}

// A question while the hand streams: the answer is what is left without the Axes lines.
std::string askBusy(Ctx& c, const std::string& q) {
    c.raw.clear();
    c.raw.cmd(q);
    waitMs(c, 40);
    std::string s = c.raw.rx, o;
    for (size_t p = 0; p < s.size();) {
        const size_t a = s.find("Axes(", p), e = a == std::string::npos ? a : s.find(">>> ", a);
        o += s.substr(p, a == std::string::npos ? a : a - p);
        if (e == std::string::npos) break;
        p = e + 4;
    }
    return o;
}

// ---- analysis ---------------------------------------------------------------------------------------------------------
std::vector<XY> cumAt(const std::vector<PathEv>& e, const std::vector<int64_t>& at, double shiftMs) {
    std::vector<XY> o;
    o.reserve(at.size());
    const int64_t sh = msToQpc(shiftMs);
    XY s{0, 0};
    size_t k = 0;
    for (int64_t t : at) {
        for (; k < e.size() && e[k].t <= t + sh; ++k) s.x += e[k].x, s.y += e[k].y;
        o.push_back(s);
    }
    return o;
}
// Places where the hand stream stopped for several reports: Windows held our reader, the lines behind have a wrong time.
std::vector<std::pair<int64_t, int64_t>> stalls(const Rec& r) {
    std::vector<double> gap;
    for (size_t i = 1; i < r.hand.size(); ++i) gap.push_back(qpcToMs(r.hand[i].t - r.hand[i - 1].t));
    const double limit = std::max(4.0, 3 * pct(gap, 0.5));
    std::vector<std::pair<int64_t, int64_t>> o;
    for (size_t i = 0; i < gap.size(); ++i)
        if (gap[i] > limit) o.push_back({r.hand[i].t, r.hand[i + 1].t});
    return o;
}
std::string stallText(const Rec& r) {
    double longest = 0;
    const auto s = stalls(r);
    for (const auto& i : s) longest = std::max(longest, qpcToMs(i.second - i.first));
    return fmt("%zu stops of the hand stream, longest %.1f ms", s.size(), longest);
}
std::vector<int64_t> grid(const Rec& r, double edgeMs = 100) {  // moments to compare the paths at, without the stalls
    std::vector<int64_t> t;
    const auto bad = stalls(r);
    size_t k = 0;
    for (int64_t a = r.t0 + msToQpc(edgeMs), e = r.t1 - msToQpc(edgeMs), st = msToQpc(5); a < e; a += st) {
        while (k < bad.size() && bad[k].second < a) ++k;
        if (k == bad.size() || a < bad[k].first) t.push_back(a);
    }
    return t;
}
struct Fit {
    double rms = 1e18, driftX = 0, driftY = 0, delay = 0, lag = 0;
    bool reset = false;
};
// Two paths up to a constant: how far they stray from each other, counts.
Fit spread(const std::vector<XY>& a, const std::vector<XY>& b) {
    Fit f;
    const size_t n = std::min(a.size(), b.size()), q = n / 10;
    if (q < 2) return f;
    double mx = 0, my = 0, ss = 0;
    for (size_t i = 0; i < n; ++i) mx += a[i].x - b[i].x, my += a[i].y - b[i].y;
    mx /= double(n), my /= double(n);
    for (size_t i = 0; i < n; ++i) {
        const double x = a[i].x - b[i].x - mx, y = a[i].y - b[i].y - my;
        ss += x * x + y * y;
        const double w = i < q ? -1.0 : i >= n - q ? 1.0 : 0.0;
        f.driftX += w * x / double(q), f.driftY += w * y / double(q);
    }
    f.rms = std::sqrt(ss / double(n));
    return f;
}
// w(t + delay) against m(t): the delay that fits best.
Fit fitDelay(const std::vector<PathEv>& m, const std::vector<PathEv>& w, const std::vector<int64_t>& at, double from, double to) {
    Fit best;
    const std::vector<XY> mc = cumAt(m, at, 0);
    for (double d = from; d <= to; d += 0.25) {
        Fit f = spread(cumAt(w, at, d), mc);
        f.delay = d;
        if (f.rms < best.rms) best = f;
    }
    return best;
}

// The hand after the scale: whole counts go out, the fraction waits for the next report.
std::vector<PathEv> handModel(const std::vector<PathEv>& hand, const std::vector<ScaleEv>& sc, double lagMs, bool reset) {
    std::vector<PathEv> o;
    o.reserve(hand.size());
    double frac[2] = {0, 0};
    size_t k = 0;
    const int64_t lag = msToQpc(lagMs);
    for (const PathEv& e : hand) {
        while (k + 1 < sc.size() && sc[k + 1].t + lag <= e.t) {
            ++k;
            for (int a = 0; a < 2 && reset; ++a)
                if (sc[k].v[a][0] != sc[k - 1].v[a][0] || sc[k].v[a][1] != sc[k - 1].v[a][1]) frac[a] = 0;
        }
        const double in[2] = {e.x, e.y};
        double out[2] = {0, 0};
        for (int a = 0; a < 2 && !sc.empty(); ++a) {
            if (in[a] == 0) continue;
            frac[a] += in[a] * sc[k].v[a][in[a] > 0 ? 0 : 1];
            out[a] = std::trunc(frac[a]);
            frac[a] -= out[a];
        }
        o.push_back({e.t, out[0], out[1]});
    }
    return o;
}
Fit fitScale(const Rec& r) {
    Fit best;
    const std::vector<int64_t> at = grid(r);
    const std::vector<XY> w = cumAt(r.win, at, g_handDelay);
    for (int reset = 0; reset < 2; ++reset)
        for (double lag = -6; lag <= 12; lag += 0.5) {
            Fit f = spread(w, cumAt(handModel(r.hand, r.scale, lag, reset != 0), at, 0));
            f.lag = lag;
            f.reset = reset != 0;
            if (f.rms < best.rms - 1e-9) best = f;
        }
    best.delay = g_handDelay;
    return best;
}

struct Dirs {
    double v[4] = {0, 0, 0, 0};  // x+ x- y+ y-
    double all() const { return v[0] + v[1] + v[2] + v[3]; }
};
Dirs dirs(const std::vector<PathEv>& e, int64_t a, int64_t b) {
    Dirs d;
    for (const PathEv& p : e)
        if (p.t >= a && p.t < b) d.v[p.x > 0 ? 0 : 1] += std::fabs(p.x), d.v[p.y > 0 ? 2 : 3] += std::fabs(p.y);
    return d;
}
std::string share(const Rec& r) {
    const int64_t a = r.t0 + msToQpc(50), b = r.t1 - msToQpc(10), s = msToQpc(g_handDelay);
    const Dirs h = dirs(r.hand, a, b), w = dirs(r.win, a + s, b + s);
    std::string o;
    static const char* const n[4] = {"x+", "x-", "y+", "y-"};
    bool few = false;
    for (int i = 0; i < 4; ++i) {
        o += fmt("%s %.1f ", n[i], h.v[i] > 0 ? 100 * w.v[i] / h.v[i] : -1);
        few = few || h.v[i] < 150;
    }
    return o + fmt("%% of the hand (hand %.0f %.0f %.0f %.0f counts, windows %.0f)%s", h.v[0], h.v[1], h.v[2], h.v[3], w.all(),
        few ? " TOO LITTLE HAND MOVEMENT" : "");
}

bool sayHand(Ctx& c, const char* small) {
    if (!guard(c)) return false;
    say(kHandMove, T("MOVE YOUR MOUSE IN CIRCLES, DO NOT STOP", "ВОДИТЕ МЫШЬЮ КРУГАМИ, НЕ ОСТАНАВЛИВАЯСЬ"), small);
    return true;
}
bool handReady(const Ctx& c) { return c.injDev >= 0 && c.injDev == c.handDev && c.raw.p && !c.raw.dead && !over(); }

// ---- the hand must go through Ferrum ----------------------------------------------------------------------------------
void stageGate(Ctx& c) {
    if (over() || c.injDev < 0 || c.injDev == c.handDev) return;
    stage("hand_gate");
    const double t0 = nowMs();
    while (!over() && nowMs() - t0 < (g_headless ? 1000 : 120000)) {
        say(kHandMove, T("PLUG YOUR MOUSE INTO FERRUM AND MOVE IT", "ВОТКНИТЕ СВОЮ МЫШЬ В FERRUM И ВОДИТЕ ЕЮ"),
            T("Now your hand does not go through Ferrum, half of the test needs that.\nWaiting up to 2 minutes.",
                "Сейчас рука идёт мимо Ferrum, а половине теста это нужно.\nЖдём до 2 минут."));
        const size_t m = evMark();
        waitMs(c, 3000);
        std::map<int, size_t> n;
        for (const Ev& e : evSince(m)) ++n[e.dev];
        for (const auto& i : n) {
            if (i.second < 100) continue;
            sayHandsOff(T("Checking", "Проверяем"));
            waitMs(c, 1200);
            const int d = probeOnce(c);
            if (d >= 0) c.injDev = d;
            if (d == i.first) {
                c.handDev = d;
                kv("find.hand_goes_through_device", "1");
                kv("find.device_mouse", "%s", devName(d).c_str());
                return;
            }
        }
    }
    line("The hand still does not go through Ferrum: scale, model, proxy stages are skipped");
}

// ---- how long the movement goes on after the last command ---------------------------------------------------------------
int circle(double t, int64_t& px, int64_t& py, double radius, int& dx, int& dy) {  // period 300 ms, starts at 0,0
    const double a = t * 2 * 3.14159265358979 / 300;
    const int64_t x = std::llround(radius * std::sin(a)), y = std::llround(radius * (1 - std::cos(a)));
    dx = static_cast<int>(x - px), dy = static_cast<int>(y - py);
    px = x, py = y;
    return dx || dy;
}

void stageTail(Ctx& c) {
    if (over()) return;
    stage("tail");
    line("km.move every 1 ms in circles; delay: the shift at which the path in Windows fits the sent one; tail: last report after the last command");
    sayHandsOff(T("Circles by the device", "Устройство само рисует круги"));
    settle(c, 200, 2000);
    int n = 0;
    for (double ms : {300.0, 300.0, 1000.0, 1000.0, 3000.0, 3000.0}) {
        if (!guard(c)) return;
        ++n;
        const std::string key = fmt("tail.%.0fms.%d", ms, n);
        Rec r;
        recBegin(c, r, key);
        int64_t px = 0, py = 0;
        double next = 0;
        recRun(c, r, ms * std::max(0.5, g_scale), [&](double t) {
            if (t < next) return;
            next = std::max(next + 1, t - 20);
            int dx, dy;
            if (circle(t, px, py, 120, dx, dy)) {
                c.raw.cmd(fmt("km.move(%d,%d)", dx, dy));
                r.inj.push_back({qpcNow(), double(dx), double(dy)});
            }
        });
        settle(c, 250, 3000);
        takeWin(c, r);
        dump(r);
        if (r.inj.empty()) continue;
        reportFlow(key, evSince(r.mark), c.injDev, px, py, r.inj.front().t, r.inj.back().t);
        const Fit f = fitDelay(r.inj, r.win, grid(r, 20), 0, 40);
        kv(key + ".delay_ms", "%.2f (path error %.1f counts, %zu commands, %zu reports)", f.delay, f.rms, r.inj.size(), r.win.size());
    }
}

// ---- what the scale command accepts -----------------------------------------------------------------------------------
void stageScaleFormat(Ctx& c) {
    if (!c.answers || over()) return;
    stage("scale_format");
    for (const char* q : {"km.scale_mx+()", "km.scale_mx-()", "km.scale_my()", "km.scale_mw()", "km.has_keyboard()", "km.has_controller()",
             "km.controller()", "ferrum.output()", "mouse_proxy.fetch()", "km.catch_xy(100,true)"})
        askLog(c, q);
    std::string a = c.raw.ask("km.scale_mx()");
    const size_t e = a.find("km.scale_mx()");
    if (e != std::string::npos) a.erase(e, 13);
    g_scaleOk = std::any_of(a.begin(), a.end(), [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)) != 0; });
    kv("scale.supported", "%d, \"%s\"", g_scaleOk ? 1 : 0, esc(a, 100).c_str());
    if (!g_scaleOk) return;
    c.locked = true;
    for (const char* v : {"0.5", "0.333", "0.01", "0.001", "16", "16.5", "-1", "0"}) {
        askLog(c, std::string("km.scale_mx(") + v + ")");
        askLog(c, "km.scale_mx()");
    }
    askLog(c, "km.scale_mx(0.5);km.scale_my(0.25)");
    askLog(c, "km.scale_mx()");
    askLog(c, "km.scale_my()");
    askLog(c, "km.scale_mx(1);km.scale_my(1)");
    askLog(c, "km.scale_mx()");
    c.raw.write("km.scale_mx(1)\r\nkm.scale_my(1)\r\n");
    waitMs(c, 50);
}

// ---- partial pass: fixed values ---------------------------------------------------------------------------------------
void stageScale(Ctx& c) {
    if (!handReady(c) || !sayHand(c, T("Part of your movement may be missing, keep moving. About 40 seconds",
                             "Часть движения может пропадать, продолжайте. Около 40 секунд")))
        return;
    stage("scale");
    c.locked = true;
    c.raw.cmd("km.axes(1)");
    waitMs(c, 1500);
    Rec r;
    recBegin(c, r, "free");
    recRun(c, r, 3000 * g_scale, [](double) {});
    recEnd(c, r);
    g_axesOk = r.hand.size() > 20;
    const Fit f = fitDelay(r.hand, r.win, grid(r), -8, 25);
    if (g_axesOk) g_handDelay = f.delay;
    kv("scale.km_axes_works", "%d (%zu lines, %zu reports in Windows)", g_axesOk ? 1 : 0, r.hand.size(), r.win.size());
    if (!g_axesOk) return;
    kv("scale.free", "%s", share(r).c_str());
    kv("scale.hand_delay_ms", "%.2f (Windows after km.axes; path error %.1f counts)", f.delay, f.rms);
    if (!g_scaleOk) return;
    struct Item {
        const char* key;
        double v[4];
    };
    static const Item items[] = {{"75", {.75, .75, .75, .75}}, {"50", {.5, .5, .5, .5}}, {"33", {.33, .33, .33, .33}}, {"25", {.25, .25, .25, .25}},
        {"10", {.1, .1, .1, .1}}, {"5", {.05, .05, .05, .05}}, {"0", {0, 0, 0, 0}}, {"150", {1.5, 1.5, 1.5, 1.5}}, {"200", {2, 2, 2, 2}},
        {"right50_rest100", {.5, 1, 1, 1}}, {"left25_down0_rest100", {1, .25, 0, 1}}, {"100_again", {1, 1, 1, 1}}};
    for (const Item& i : items) {
        if (!handReady(c)) return;
        setScale(c, nullptr, i.v[0], i.v[1], i.v[2], i.v[3]);
        waitMs(c, 250);
        const std::string back = askBusy(c, "km.scale_mx()");
        recBegin(c, r, std::string("scale ") + i.key);
        recRun(c, r, 2200 * std::max(0.4, g_scale), [](double) {});
        recEnd(c, r);
        kv(std::string("scale.") + i.key, "%s", share(r).c_str());
        line("  readback \"" + esc(back, 120) + "\"");
    }
    setScale(c, nullptr, 1, 1, 1, 1);
}

// ---- partial pass: the value changes while the hand moves -------------------------------------------------------------
void stageScaleLive(Ctx& c) {
    if (!handReady(c) || !g_axesOk ||
        !sayHand(c, T("The speed changes all the time, keep moving. About 35 seconds", "Скорость всё время меняется, продолжайте. Около 35 секунд")))
        return;
    stage("scale_live");
    line("model error: Windows against km.axes * scale; lag: from the scale command to the first scaled report");
    c.locked = true;
    c.raw.cmd("km.axes(1)");
    waitMs(c, 1200);
    auto done = [&](Rec& r, const std::string& key) {
        recEnd(c, r);
        const Fit f = fitScale(r);
        kv(key, "model error %.2f counts, drift %.1f,%.1f, lag %.1f ms, fraction on change %s, %zu changes, hand %.0f counts, %s", f.rms, f.driftX,
            f.driftY, f.lag, f.reset ? "dropped" : "kept", r.scale.size() - 1, dirs(r.hand, r.t0, r.t1).all(), stallText(r).c_str());
        Fit other = f;  // the other rule about the fraction, for comparison
        const std::vector<int64_t> at = grid(r);
        other = spread(cumAt(r.win, at, g_handDelay), cumAt(handModel(r.hand, r.scale, f.lag, !f.reset), at, 0));
        line(fmt("  the other fraction rule: error %.2f, drift %.1f,%.1f", other.rms, other.driftX, other.driftY));
        // The ramp decides: most changes, and no second answer (with a period of 8 ms a lag of -5 looks the same as 3).
        if (key == "live.ramp") g_carryReset = f.reset, g_scaleLag = f.lag;
    };
    Rec r;
    if (g_scaleOk) {
        for (int period : {200, 40, 16, 8}) {  // half of the time 30 %, half 100 %
            if (!handReady(c)) return;
            recBegin(c, r, fmt("switch %d ms", period));
            int64_t k = 0;
            recRun(c, r, 4000 * g_scale, [&](double t) {
                const int64_t n = static_cast<int64_t>(t / (period / 2.0));
                if (n == k) return;
                k = n;
                const double v = n % 2 ? 0.3 : 1.0;
                setScale(c, &r, v, v, v, v);
            });
            done(r, fmt("live.period%d", period));
            setScale(c, nullptr, 1, 1, 1, 1);
            waitMs(c, 100);
        }
        recBegin(c, r, "ramp");  // the way it is used near a target: smooth, a new value every 4 ms
        double next = 0;
        recRun(c, r, 5000 * g_scale, [&](double t) {
            if (t < next) return;
            next = t + 4;
            const double v = std::round((0.6 + 0.4 * std::cos(t * 2 * 3.14159265 / 1000)) * 1000) / 1000;
            setScale(c, &r, v, v, v, v);
        });
        done(r, "live.ramp");
        setScale(c, nullptr, 1, 1, 1, 1);
        waitMs(c, 100);
    }
    recBegin(c, r, "lock switch");  // the way without km.scale: locks on and off
    int64_t k = 0;
    recRun(c, r, 3000 * g_scale, [&](double t) {
        const int64_t n = static_cast<int64_t>(t / 8);
        if (n == k) return;
        k = n;
        c.raw.write(n % 2 ? "km.lock_mx(1)\r\nkm.lock_my(1)\r\n" : "km.lock_mx(0)\r\nkm.lock_my(0)\r\n");
        const double v = n % 2 ? 0 : 1;
        r.scale.push_back({qpcNow(), {{v, v}, {v, v}}});
    });
    c.raw.write("km.lock_mx(0)\r\nkm.lock_my(0)\r\n");
    recEnd(c, r);
    const Fit f = fitScale(r);
    kv("live.locks_8ms_on_off", "%s", share(r).c_str());
    kv("live.locks_model", "error %.2f counts, lag %.1f ms", f.rms, f.lag);
}

// ---- medius With / Against: the PC flips the directional scale together with the injection ------------------------------
void stageAgainst(Ctx& c) {
    if (!handReady(c) || !g_axesOk || !g_scaleOk ||
        !sayHand(c, T("The device pulls left and right, keep moving. 12 seconds", "Устройство тянет влево и вправо, продолжайте. 12 секунд")))
        return;
    stage("with_against");
    c.locked = true;
    c.raw.cmd("km.axes(1)");
    waitMs(c, 800);
    struct Mode {
        const char* key;
        double with, against;
    };
    for (const Mode& m : {Mode{"against30_with100", 1.0, 0.3}, Mode{"against50_with150", 1.5, 0.5}}) {
        if (!handReady(c)) return;
        Rec r;
        recBegin(c, r, m.key);
        int64_t side = -1;
        double next = 0;
        recRun(c, r, 6000 * g_scale, [&](double t) {
            const int64_t n = static_cast<int64_t>(t / 500);
            const int s = n % 2 ? -1 : 1;
            if (n != side) {
                side = n;
                setScale(c, &r, s > 0 ? m.with : m.against, s > 0 ? m.against : m.with, 1, 1);
            }
            if (t < next) return;
            next = std::max(next + 2, t - 20);
            c.raw.cmd(fmt("km.move(%d,0)", 2 * s));
            r.inj.push_back({qpcNow(), 2.0 * s, 0});
        });
        setScale(c, nullptr, 1, 1, 1, 1);
        recEnd(c, r);
        const std::vector<int64_t> at = grid(r);
        const std::vector<PathEv> hm = handModel(r.hand, r.scale, g_scaleLag, g_carryReset);
        const std::vector<XY> w = cumAt(r.win, at, g_handDelay), h = cumAt(hm, at, 0);
        Fit best;
        for (double d = 0; d <= 25; d += 0.5) {
            std::vector<XY> sum = cumAt(r.inj, at, g_handDelay - d);
            for (size_t i = 0; i < sum.size(); ++i) sum[i].x += h[i].x, sum[i].y += h[i].y;
            Fit f = spread(w, sum);
            f.delay = d;
            if (f.rms < best.rms) best = f;
        }
        double in[2] = {0, 0}, out[2] = {0, 0};  // the hand along X: against the pull, with it
        for (size_t i = 0; i < r.hand.size(); ++i) {
            const int s = static_cast<int64_t>(qpcToMs(r.hand[i].t - r.t0) / 500) % 2 ? -1 : 1;
            const int k = r.hand[i].x * s > 0 ? 1 : 0;
            in[k] += std::fabs(r.hand[i].x);
            out[k] += std::fabs(hm[i].x);
        }
        kv(std::string("against.") + m.key, "model error %.2f counts, drift %.1f,%.1f, injection delay %.1f ms; model passes against %.0f %%, with %.0f %%; %s",
            best.rms, best.driftX, best.driftY, best.delay, in[0] > 0 ? 100 * out[0] / in[0] : -1, in[1] > 0 ? 100 * out[1] / in[1] : -1, stallText(r).c_str());
        waitMs(c, 150);
    }
    c.raw.cmd("km.axes(0)");
    waitMs(c, 50);
}

// ---- ferrum.output and km.catch_xy: do they agree with Windows ----------------------------------------------------------
struct OutState {
    size_t lines = 0, frames = 0, seqGaps = 0;
    int seq = -1;
    int64_t lastFrame = -1;
    std::vector<double> steps;
};
void takeOutput(Raw& raw, OutState& o, std::vector<PathEv>& path) {
    std::string& rx = raw.rx;
    size_t done = rx.size() > 12 ? rx.size() - 12 : 0;
    for (size_t p = 0; (p = rx.find("MouseOutput(", p)) != std::string::npos;) {
        const size_t e = rx.find("])", p);
        if (e == std::string::npos) {
            done = p;
            break;
        }
        const int seq = std::atoi(rx.c_str() + p + 12);
        if (o.seq >= 0 && seq != (o.seq + 1) % 256) ++o.seqGaps;
        o.seq = seq;
        ++o.lines;
        for (size_t q = p + 12; (q = rx.find('(', q)) != std::string::npos && q < e; ++q) {
            long long f = 0;
            int x = 0, y = 0;
            if (std::sscanf(rx.c_str() + q, "(%lld ,%d ,%d", &f, &x, &y) != 3) continue;
            ++o.frames;
            if (o.lastFrame >= 0) o.steps.push_back(static_cast<double>(f - o.lastFrame));
            o.lastFrame = f;
            if (x || y) path.push_back({raw.lastRx, double(x), double(y)});
        }
        p = e + 2;
        done = std::max(done, p);
    }
    rx.erase(0, done);
}

void stageMonitor(Ctx& c) {
    if (!handReady(c) || !sayHand(c, T("About 12 seconds", "Около 12 секунд"))) return;
    stage("monitor");
    c.locked = true;
    c.raw.cmd("km.axes(0)");
    c.raw.cmd("ferrum.output(1)");
    waitMs(c, 300);
    line("answer to ferrum.output(1) and the first bytes: \"" + esc(c.raw.rx, 500) + "\"");
    Rec r;
    recBegin(c, r, "monitor");  // here H is ferrum.output
    OutState o;
    const int64_t end = r.t0 + msToQpc(4000 * g_scale);
    double next = 0;
    while (qpcNow() < end && !over() && !c.raw.dead) {
        c.raw.pump();
        takeOutput(c.raw, o, r.hand);
        const double t = qpcToMs(qpcNow() - r.t0);
        if (t >= next) {
            next = t + 4;
            c.raw.cmd("km.move(1,1)");
            r.inj.push_back({qpcNow(), 1, 1});
        }
        Sleep(0);
    }
    r.t1 = qpcNow();
    waitMs(c, 60);
    takeOutput(c.raw, o, r.hand);
    takeWin(c, r);
    dump(r);
    c.raw.cmd("ferrum.output(0)");
    waitMs(c, 50);
    if (o.lines) {
        const Fit f = fitDelay(r.hand, r.win, grid(r), -15, 15);
        kv("monitor.output", "%zu lines, %zu frames, lines lost %zu, USB frames between reports p50 %.0f", o.lines, o.frames, o.seqGaps, pct(o.steps, 0.5));
        kv("monitor.output_vs_windows", "path error %.2f counts, drift %.1f,%.1f, Windows is %.2f ms after it", f.rms, f.driftX, f.driftY, f.delay);
    } else {
        kv("monitor.output", "nothing");
    }
    waitMs(c, 1100);  // no injection inside the longest catch window
    double err = 0, sum = 0;
    int n = 0;
    std::string sample;
    for (int i = 0; i < 8 && !over(); ++i) {
        const std::string a = c.raw.ask("km.catch_xy(1000)", 100, 10, 200);
        const int64_t now = c.raw.lastRx;
        const size_t p = a.find("\n(") != std::string::npos ? a.find("\n(") + 1 : a.rfind("(-");
        int x = 0, y = 0;
        if (p == std::string::npos || std::sscanf(a.c_str() + p, "(%d ,%d", &x, &y) != 2) continue;
        int64_t wx = 0, wy = 0;
        for (const Ev& e : evSince(0))
            if (e.dev == c.injDev && e.t > now - msToQpc(1000) && e.t <= now) wx += e.dx, wy += e.dy;
        err += std::abs(x - wx) + std::abs(y - wy);
        sum += std::abs(double(x)) + std::abs(double(y));
        ++n;
        sample += fmt(" %d,%d/%lld,%lld", x, y, (long long)wx, (long long)wy);
        waitMs(c, 120);
    }
    if (n) kv("monitor.catch_xy_vs_windows", "%d answers, mean difference %.1f counts of %.0f; device/windows:%s", n, err / n, sum / n, sample.c_str());
    else kv("monitor.catch_xy_vs_windows", "no answers");
}

// ---- mouse_proxy: every frame of the hand goes through the PC -----------------------------------------------------------
struct Frame {
    int x, y, w, b;
};
bool fetchFrames(Ctx& c, std::vector<Frame>& f) {  // echo is off
    f.clear();
    c.raw.clear();
    c.raw.write("mouse_proxy.fetch()\n");
    const int64_t t0 = qpcNow();
    size_t a, e = std::string::npos;
    for (;;) {
        c.raw.pump();
        a = c.raw.rx.find("[ ");  // an echoed modify has no space here
        if (a != std::string::npos) e = c.raw.rx.find(']', a);
        if (e != std::string::npos) break;
        if (qpcToMs(qpcNow() - t0) > 50 || c.raw.dead || g_stop.load()) return false;
        YieldProcessor();
    }
    const char *p = c.raw.rx.c_str() + a, *z = c.raw.rx.c_str() + e;
    while (p < z) {
        if (*p != '(') {
            ++p;
            continue;
        }
        int v[4] = {0, 0, 0, 0};
        ++p;
        for (int& k : v) {
            char* q = nullptr;
            k = static_cast<int>(std::strtol(p, &q, 10));
            p = q;
            while (p < z && (*p == ',' || *p == ' ')) ++p;
        }
        f.push_back({v[0], v[1], v[2], v[3]});
    }
    return true;
}
struct ProxyStat {
    std::vector<double> rtt, loop;
    size_t frames = 0, noAnswer = 0, empty = 0;
};
// r.hand - what the hand did, r.inj - what we told Ferrum to send instead
template <class F>
ProxyStat proxyRun(Ctx& c, Rec& r, double ms, F change) {
    ProxyStat s;
    std::vector<Frame> f;
    int64_t last = 0;
    const int64_t end = r.t0 + msToQpc(ms);
    while (qpcNow() < end && !over() && !c.raw.dead) {
        const int64_t t = qpcNow();
        if (last) s.loop.push_back(qpcToMs(t - last));
        last = t;
        if (!fetchFrames(c, f)) {
            if (++s.noAnswer > 20) break;
            continue;
        }
        const int64_t got = qpcNow();
        s.rtt.push_back(qpcToMs(got - t));
        s.frames += f.size();
        if (f.empty()) {
            ++s.empty;
        } else {
            std::string m = "mouse_proxy.modify([";
            PathEv h{got, 0, 0}, o{got, 0, 0};
            for (Frame& k : f) {
                h.x += k.x, h.y += k.y;
                change(k);
                o.x += k.x, o.y += k.y;
                m += fmt("%s(%d,%d,%d,%d)", m.back() == '[' ? "" : ",", k.x, k.y, k.w, k.b);
            }
            c.raw.write(m + "])\n");
            if (h.x || h.y) r.hand.push_back(h);
            if (o.x || o.y) r.inj.push_back(o);
        }
        while (qpcToMs(qpcNow() - t) < 1.0) YieldProcessor();
    }
    r.t1 = qpcNow();
    return s;
}
bool proxyStart(Ctx& c, int window) {
    c.raw.write(fmt("mouse_proxy.stop()\nmouse_proxy.start(%d)\n", window));
    waitMs(c, window / 8.0 + 20);
    std::vector<Frame> f;
    return fetchFrames(c, f) && !f.empty();
}

void stageProxy(Ctx& c) {
    if (!handReady(c) ||
        !sayHand(c, T("Your mouse goes through the PC: half speed, then left and right swapped. 25 seconds",
                 "Мышь идёт через ПК: сначала вдвое медленнее, потом лево и право наоборот. 25 секунд")))
        return;
    stage("proxy");
    line("mouse_proxy: fetch, change, modify about every 1 ms; late = frames that left unchanged");
    c.locked = true;  // letGo() stops the proxy
    c.raw.cmd("km.echo(0)");
    waitMs(c, 800);
    int good = 0;
    for (int w : {80, 40, 24, 16}) {
        if (!handReady(c)) break;
        if (!proxyStart(c, w)) {
            kv(fmt("proxy.window%d", w), "fetch gives nothing: \"%s\"", esc(c.raw.rx, 200).c_str());
            if (w == 80) break;
            continue;
        }
        waitMs(c, 200);
        std::vector<Frame> skip;
        fetchFrames(c, skip);
        Rec r;
        recBegin(c, r, fmt("proxy half, window %d", w));
        double cx = 0, cy = 0;
        const ProxyStat s = proxyRun(c, r, 3500 * g_scale, [&](Frame& k) {
            cx += k.x * 0.5, cy += k.y * 0.5;
            k.x = static_cast<int>(cx), k.y = static_cast<int>(cy);
            cx -= k.x, cy -= k.y;
        });
        waitMs(c, 60);
        takeWin(c, r);
        dump(r);
        const std::vector<int64_t> at = grid(r);
        const Fit f = fitDelay(r.inj, r.win, at, -5, 45);
        const int64_t a = r.t0 + msToQpc(100), b = r.t1 - msToQpc(50), sh = msToQpc(f.delay);
        const double H = dirs(r.hand, a, b).all(), M = dirs(r.inj, a, b).all(), W = dirs(r.win, a + sh, b + sh).all();
        const double late = H > M ? 100 * (W - M) / (H - M) : -1;
        kv(fmt("proxy.window%d", w), "late %.1f %%, path error %.2f counts, Windows %.1f ms after fetch, fetch p50 %.2f p99 %.2f ms, loop p50 %.2f max %.2f ms, "
            "%.1f frames per ms, no answer %zu, hand %.0f counts", late, f.rms, f.delay, pct(s.rtt, 0.5), pct(s.rtt, 0.99), pct(s.loop, 0.5), pct(s.loop, 1),
            double(s.frames) / std::max(1.0, qpcToMs(r.t1 - r.t0)), s.noAnswer, H);
        if (late < 2 && H > 300) good = w;
    }
    kv("proxy.smallest_good_window", "%d", good);
    const int w = good ? good : 80;
    if (!get("proxy.window80").empty() && get("proxy.window80").find("late") == 0 && handReady(c)) {
        if (proxyStart(c, w)) {
            waitMs(c, 200);
            std::vector<Frame> skip;
            fetchFrames(c, skip);
            Rec r;
            recBegin(c, r, "proxy invert x");
            proxyRun(c, r, 3500 * g_scale, [](Frame& k) { k.x = -k.x; });
            waitMs(c, 60);
            takeWin(c, r);
            dump(r);
            const Fit f = fitDelay(r.inj, r.win, grid(r), -5, 45);
            const Fit no = fitDelay(r.hand, r.win, grid(r), -5, 45);
            kv("proxy.invert_x", "path error %.2f counts against the inverted hand, %.2f against the plain one", f.rms, no.rms);
        }
        sayHandsOff(T("The device moves by itself", "Устройство двигает само"));
        settle(c, 400, 4000);
        if (guard(c) && proxyStart(c, w)) {  // the hand is still: do added frames become reports
            Rec r;
            recBegin(c, r, "proxy inject");
            int k = 0, sign = 1;
            const double half = 1500 * std::max(0.4, g_scale);
            proxyRun(c, r, 2 * half, [&](Frame& fr) {
                sign = qpcToMs(qpcNow() - r.t0) < half ? 1 : -1;
                if (++k % 8 == 0) fr.x += 2 * sign, fr.y += sign;
            });
            settle(c, 250, 2000);
            takeWin(c, r);
            dump(r);
            double sx = 0, sy = 0;
            for (const PathEv& e : r.inj) sx += e.x, sy += e.y;
            reportFlow("proxy.inject", evSince(r.mark), c.injDev, static_cast<int64_t>(sx), static_cast<int64_t>(sy), r.t0, r.t1);
        }
    }
    c.raw.write("mouse_proxy.stop()\n");
    waitMs(c, 100);
    c.raw.cmd("km.echo(1)");
    waitMs(c, 50);
    sayHandsOff(T("Checking", "Проверяем"));
    waitMs(c, 1000);
    kv("proxy.moves_after_stop", "%d", probeOnce(c) >= 0 ? 1 : 0);
}

// ---- what stays after silence and after the port was closed -------------------------------------------------------------
void stagePersist(Ctx& c) {
    if (!c.answers || !g_scaleOk || !guard(c) || !c.raw.p) return;
    stage("persist");
    sayHandsOff(T("What stays after the port is closed", "Что остаётся после закрытия порта"));
    auto ask = [&](const char* key) {
        std::string s;
        for (const char* q : {"km.scale_mx()", "km.axes()", "km.buttons()", "ferrum.output()", "km.echo()"})
            s += std::string(q) + " -> \"" + esc(askBusy(c, q), 80) + "\"  ";
        kv(key, "%s", s.c_str());
    };
    c.locked = true;
    c.raw.write("km.scale_mx(0.5)\r\nkm.axes(1)\r\nkm.buttons(1)\r\nferrum.output(1)\r\n");
    waitMs(c, 3000 * std::max(0.3, g_scale));
    ask("persist.after_3s_silence");
    c.raw.close();
    waitMs(c, 1000);
    std::string err;
    if (!c.raw.open(err)) {
        kv("persist.reopen", "failed: %s", err.c_str());
        return;
    }
    waitMs(c, 100);
    ask("persist.after_port_closed");
    letGo(c);
}

// ---- the real work: 1000 moves + 250 scale changes a second + the hand stream, through our transport ----------------------
void stageLoad(Ctx& c, const char* name, double seconds, bool hand) {
    if (over() || c.injDev < 0 || (hand && (!handReady(c) || !g_axesOk))) return;
    if (!guard(c)) return;
    stage(name);
    const std::string key = name;
    if (hand) {
        if (!sayHand(c, T("Everything at once: the device moves too, your speed changes. 30 seconds",
                     "Всё сразу: устройство тоже двигает, скорость руки меняется. 30 секунд")))
            return;
    } else {
        sayHandsOff(T("Long run, 3 minutes. You can rest", "Долгий прогон, 3 минуты. Можно отдохнуть"));
    }
    c.locked = true;
    c.raw.close();
    waitMs(c, 200);
    {
        Transport tx;
        std::string err;
        std::mutex hm;
        Rec r;
        if (!c.openTx(tx, err)) {
            kv(key + ".open", "failed: %s", err.c_str());
        } else {
            const bool stream = tx.startPhysical([&](int dx, int dy, int) {
                std::lock_guard<std::mutex> g(hm);
                if (dx || dy) r.hand.push_back({qpcNow(), double(dx), double(dy)});
            });
            tx.waitIdle();
            waitMs(c, 300);
            {
                std::lock_guard<std::mutex> g(hm);
                r.hand.clear();
            }
            r.name = name;
            r.mark = evMark();
            r.t0 = qpcNow();
            r.scale.push_back({r.t0, {{1, 1}, {1, 1}}});
            const int64_t end = r.t0 + msToQpc(seconds * 1000 * g_scale), period = msToQpc(1);
            int64_t next = r.t0, px = 0, py = 0, lastWin = r.t0;
            size_t seen = r.mark, lastSec = r.mark;
            double nextScale = 0, nextLook = 0, nextLog = 10000, lostAt = -1;
            uint64_t refused = 0;
            while (qpcNow() < end && !over()) {
                const int64_t now = qpcNow();
                if (now < next) {
                    if (next - now > msToQpc(0.3)) Sleep(0);
                    continue;
                }
                next = std::max(next + period, now - msToQpc(20));
                const double t = qpcToMs(now - r.t0);
                int dx, dy;
                if (circle(t, px, py, 60, dx, dy)) {
                    if (tx.move(dx, dy)) r.inj.push_back({now, double(dx), double(dy)});
                    else ++refused;
                }
                if (g_scaleOk && t >= nextScale) {
                    nextScale = t + 8;
                    const double v = std::round((0.6 + 0.4 * std::cos(t * 2 * 3.14159265 / 1000)) * 1000) / 1000;
                    tx.send("km.scale_mx(" + num(v) + ")");
                    tx.send("km.scale_my(" + num(v) + ")");
                    r.scale.push_back({qpcNow(), {{v, v}, {v, v}}});
                }
                if (t >= nextLook) {
                    nextLook = t + 100;
                    const std::vector<Ev> ev = evSince(seen);
                    seen += ev.size();
                    for (const Ev& e : ev)
                        if (e.dev == c.injDev) lastWin = e.t;
                    if (qpcToMs(now - lastWin) > 2000) {
                        lostAt = qpcToMs(lastWin - r.t0) / 1000;
                        break;
                    }
                }
                if (t >= nextLog) {
                    nextLog += 10000;
                    const Sum w = sumOf(evSince(lastSec), c.injDev);
                    lastSec = evMark();
                    const Stats s = tx.stats();
                    line(fmt("  %3.0f s: %zu reports, gap max %.1f ms; lost %llu, merged %llu, in flight %zu, echo p99 %.2f ms", t / 1000, w.reports,
                        pct(w.gaps, 1), (unsigned long long)s.lost, (unsigned long long)s.movesMerged, s.inFlight, s.echoP99Ms));
                }
            }
            r.t1 = qpcNow();
            settle(c, 300, hand ? 300 : 3000);
            const int64_t cut = qpcNow();  // a moving hand has no end: both records stop here
            if (g_scaleOk) {
                tx.send("km.scale_mx(1)");
                tx.send("km.scale_my(1)");
            }
            tx.waitIdle();
            tx.stopPhysical();
            tx.waitIdle();
            takeWin(c, r);
            while (!r.hand.empty() && r.hand.back().t > cut) r.hand.pop_back();
            std::vector<Ev> got = evSince(r.mark);
            while (hand && !got.empty() && got.back().t > cut + msToQpc(g_handDelay)) got.pop_back();
            if (hand) dump(r);
            kv(key + ".mouse_lost", "%s", lostAt >= 0 ? fmt("YES at %.1f s", lostAt).c_str() : "no");
            const std::vector<PathEv> m = handModel(r.hand, r.scale, g_scaleLag, g_carryReset);
            double hx = 0, hy = 0;
            for (const PathEv& e : m) hx += e.x, hy += e.y;
            double ix = 0, iy = 0;
            for (const PathEv& e : r.inj) ix += e.x, iy += e.y;
            reportFlow(key, got, c.injDev, static_cast<int64_t>(ix + hx), static_cast<int64_t>(iy + hy), r.t0,
                r.inj.empty() ? r.t1 : r.inj.back().t);
            if (hand) {
                line("  (sent = injection + the hand model; the hand never stops, so a few counts at the ends are normal)");
                const std::vector<int64_t> at = grid(r);
                const std::vector<XY> w = cumAt(r.win, at, g_handDelay);
                Fit best;
                // the callback of the transport has its own delay, so the hand is fitted again
                for (double hd = -3; hd <= 3; hd += 0.5) {
                    const std::vector<XY> h = cumAt(m, at, hd);
                    for (double d = 0; d <= 25; d += 0.5) {
                        std::vector<XY> sum = cumAt(r.inj, at, g_handDelay - d);
                        for (size_t i = 0; i < sum.size(); ++i) sum[i].x += h[i].x, sum[i].y += h[i].y;
                        Fit f = spread(w, sum);
                        f.delay = d;
                        if (f.rms < best.rms) best = f;
                    }
                }
                kv(key + ".model", "error %.2f counts, drift %.1f,%.1f, injection delay %.1f ms, hand %.0f counts, %zu scale changes, %s", best.rms,
                    best.driftX, best.driftY, best.delay, dirs(r.hand, r.t0, r.t1).all(), r.scale.size() - 1, stallText(r).c_str());
            }
            const Stats s = tx.stats();
            kv(key + ".stats", "stream %d, sent %llu echoed %llu lost %llu unexpected %llu merged %llu refused %llu disconnects %llu, echo p50 %.2f p99 %.2f max %.2f ms",
                stream ? 1 : 0, (unsigned long long)s.sent, (unsigned long long)s.echoed, (unsigned long long)s.lost, (unsigned long long)s.unexpected,
                (unsigned long long)s.movesMerged, (unsigned long long)refused, (unsigned long long)s.disconnects, s.echoP50Ms, s.echoP99Ms, s.echoMaxMs);
            tx.close();
        }
    }
    waitMs(c, 200);
    std::string err;
    if (!c.raw.open(err)) kv(key + ".reopen", "failed: %s", err.c_str());
    waitMs(c, 50);
}

// ---- one screen for the reader ------------------------------------------------------------------------------------------
void stageSummary() {
    stage("summary");
    line("medius feature <- what Ferrum showed");
    static const char* const rows[][2] = {{"move, path at 1000/s", "rate1000.path_missing"}, {"delay of km.move", "tail.3000ms.5.delay_ms"},
        {"tail after the last move", "tail.3000ms.5.tail_ms"}, {"partial pass 50 %", "scale.50"}, {"partial pass 10 %", "scale.10"},
        {"hand stream, delay", "scale.hand_delay_ms"}, {"scale changed on the fly", "live.period16"}, {"scale ramp every 4 ms", "live.ramp"},
        {"with / against", "against.against30_with100"}, {"negative scale (proxy)", "proxy.invert_x"}, {"proxy window", "proxy.smallest_good_window"},
        {"what the PC got (ferrum.output)", "monitor.output_vs_windows"}, {"lock X", "hand.lock_x.windows"}, {"held button, port closed", "silence.port_closed"},
        {"state after the port was closed", "persist.after_port_closed"}, {"everything at once with the hand", "load_hand.model"},
        {"3 minutes: mouse lost", "load_long.mouse_lost"}, {"3 minutes: path missing", "load_long.path_missing"}};
    for (const auto& r : rows) line(fmt("%-34s %s", r[0], get(r[1]).empty() ? "(not tested)" : get(r[1]).c_str()));
}

void rest(Ctx& c) {
    if (!handReady(c)) return;
    say(kHandsOff, T("REST YOUR HAND", "ОТДОХНИТЕ"), T("8 seconds, then circles again", "8 секунд, потом снова круги"));
    waitMs(c, 8000 * g_scale);
}

void runFerrum(Ctx& c) {
    // Everything that needs the hand goes first, then the person may leave. stageScaleFormat() has already run, before the window.
    const std::vector<std::function<void()>> steps = {
        [&] { stageGate(c); }, [&] { stageHand(c); }, [&] { stageScale(c); }, [&] { rest(c); }, [&] { stageScaleLive(c); }, [&] { stageAgainst(c); },
        [&] { rest(c); }, [&] { stageMonitor(c); }, [&] { stageLoad(c, "load_hand", 30, true); },
        // without the person, about 5 minutes
        [&] { g_away = true; }, [&] { stageSteps(c); }, [&] { stageRates(c); }, [&] { stageTail(c); }, [&] { stageButtons(c); },
        [&] { stageSilence(c); }, [&] { stageTransport(c); }, [&] { stageLoad(c, "load_long", 180, false); }, [&] { g_away = false; },
        // --extra
        [&] { if (g_extra) stagePersist(c); }, [&] { if (g_extra) stageProxy(c); }, [&] { if (g_extra) stageCable(c); }};
    for (const auto& s : steps) {
        if (g_stop.load()) break;
        evReset();
        s();
        if (c.locked) {  // scale, locks and streams never leave their stage
            letGo(c);
            for (auto& a : g_sc) a[0] = a[1] = 1;
        }
    }
}
