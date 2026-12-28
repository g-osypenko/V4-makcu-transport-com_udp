// makcu_usb_check: finds out why USB1 of a MAKCU board stays dark.
// Needs two USB cables (USB1 and USB2 of the board to the same PC). Read-only: nothing is written to the flash.
//
// Idea: the left ESP32-S3 (USB1) enters its ROM download mode when its button is held at power-on. In that mode it
//   - shows up in Windows as USB VID_303A over USB1,
//   - answers the ESP32 ROM serial protocol over the CH343 COM port (USB2).
// Comparing the two tells a dead USB1 connector from a dead chip.
//
// Keys: --list (USB devices only), --uart COM5 (serial probe only), --selftest (no hardware).
#define NOMINMAX
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <conio.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>

// ---------------------------------------------------------------- output + log
static FILE* g_log = nullptr;
static void say(const char* f, ...) {
    char b[2048];
    va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    fputs(b, stdout); fflush(stdout);
    if (g_log) { fputs(b, g_log); fflush(g_log); }
}
static void waitEnter(const char* text) {
    while (_kbhit()) _getch();
    say("%s", text);
    for (;;) { int c = _getch(); if (c == '\r' || c == '\n') break; }
    say("\n");
}

// ---------------------------------------------------------------- USB devices
struct Dev { std::string id, name, port; ULONG problem = 0; };

static std::string upper(std::string s) { for (auto& c : s) c = (char)toupper((unsigned char)c); return s; }
static bool has(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }

static std::vector<Dev> usbDevices() {
    std::vector<Dev> out;
    HDEVINFO h = SetupDiGetClassDevsA(nullptr, "USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (h == INVALID_HANDLE_VALUE) return out;
    SP_DEVINFO_DATA d; d.cbSize = sizeof d;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(h, i, &d); ++i) {
        char b[512] = {};
        Dev v;
        if (!SetupDiGetDeviceInstanceIdA(h, &d, b, sizeof b, nullptr)) continue;
        v.id = upper(b);
        b[0] = 0;
        if (!SetupDiGetDeviceRegistryPropertyA(h, &d, SPDRP_FRIENDLYNAME, nullptr, (BYTE*)b, sizeof b - 1, nullptr))
            SetupDiGetDeviceRegistryPropertyA(h, &d, SPDRP_DEVICEDESC, nullptr, (BYTE*)b, sizeof b - 1, nullptr);
        v.name = b;
        HKEY k = SetupDiOpenDevRegKey(h, &d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (k != INVALID_HANDLE_VALUE) {
            char p[64] = {}; DWORD n = sizeof p - 1, t = 0;
            if (RegQueryValueExA(k, "PortName", nullptr, &t, (BYTE*)p, &n) == ERROR_SUCCESS && t == REG_SZ) v.port = p;
            RegCloseKey(k);
        }
        ULONG st = 0, pr = 0;
        if (CM_Get_DevNode_Status(&st, &pr, d.DevInst, 0) == CR_SUCCESS && (st & DN_HAS_PROBLEM)) v.problem = pr;
        out.push_back(v);
    }
    SetupDiDestroyDeviceInfoList(h);
    return out;
}
static bool isCh343(const Dev& d) { return has(d.id, "VID_1A86&PID_55D3"); }
static bool isEsp(const Dev& d) { return has(d.id, "VID_303A"); }
static bool isBroken(const Dev& d) { return has(d.id, "VID_0000&PID_000"); }   // "Unknown USB Device": wires half alive

// Serial number of an ESP in ROM mode is its MAC: "...\58:8C:81:DF:30:74". Empty if the id has no MAC.
static std::string macOf(const std::string& id) {
    size_t p = id.rfind('\\');
    std::string hex;
    for (char c : (p == std::string::npos ? id : id.substr(p + 1))) {
        if (isxdigit((unsigned char)c)) hex += c;
        else if (c != ':') return "";
    }
    if (hex.size() != 12) return "";
    std::string m;
    for (size_t i = 0; i < 12; i += 2) m += (i ? ":" : "") + hex.substr(i, 2);
    return m;
}

// ---------------------------------------------------------------- serial link + ESP32 ROM protocol
struct Link {
    virtual ~Link() {}
    virtual bool write(const uint8_t* p, size_t n) = 0;
    virtual int read(uint8_t* p, size_t n) = 0;    // returns at once, 0 = nothing yet, <0 = port is gone
};
struct ComLink : Link {
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD err = 0;
    ~ComLink() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool open(const std::string& port, DWORD baud) {
        h = CreateFileA(("\\\\.\\" + port).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
        DCB d = {}; d.DCBlength = sizeof d;
        GetCommState(h, &d);
        d.BaudRate = baud; d.ByteSize = 8; d.Parity = NOPARITY; d.StopBits = ONESTOPBIT; d.fBinary = TRUE;
        d.fOutxCtsFlow = d.fOutxDsrFlow = d.fOutX = d.fInX = d.fParity = d.fNull = d.fAbortOnError = d.fDsrSensitivity = FALSE;
        d.fDtrControl = DTR_CONTROL_DISABLE; d.fRtsControl = RTS_CONTROL_DISABLE;
        if (!SetCommState(h, &d)) { err = GetLastError(); return false; }
        // Reads never wait: a read timeout is suspected of crashing the WCH driver (HANDOFF_CH343_BSOD.md).
        COMMTIMEOUTS t = {}; t.ReadIntervalTimeout = MAXDWORD; t.WriteTotalTimeoutConstant = 500;
        if (!SetCommTimeouts(h, &t)) { err = GetLastError(); return false; }
        PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
        return true;
    }
    bool write(const uint8_t* p, size_t n) override { DWORD w = 0; return WriteFile(h, p, (DWORD)n, &w, nullptr) && w == n; }
    int read(uint8_t* p, size_t n) override { DWORD r = 0; return ReadFile(h, p, (DWORD)n, &r, nullptr) ? (int)r : -1; }
};

struct Rom {
    Link& l;
    std::vector<uint8_t> frame; bool in = false, esc = false;
    explicit Rom(Link& x) : l(x) {}

    static void put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back((uint8_t)(x >> 8 * i)); }
    static uint32_t get32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
    static std::vector<uint8_t> slip(const std::vector<uint8_t>& b) {
        std::vector<uint8_t> o{0xC0};
        for (uint8_t c : b) {
            if (c == 0xC0) { o.push_back(0xDB); o.push_back(0xDC); }
            else if (c == 0xDB) { o.push_back(0xDB); o.push_back(0xDD); }
            else o.push_back(c);
        }
        o.push_back(0xC0);
        return o;
    }
    bool send(uint8_t op, const std::vector<uint8_t>& data) {
        std::vector<uint8_t> p{0x00, op, (uint8_t)data.size(), (uint8_t)(data.size() >> 8)};
        put32(p, 0);
        p.insert(p.end(), data.begin(), data.end());
        auto s = slip(p);
        return l.write(s.data(), s.size());
    }
    // Next complete SLIP frame.
    bool next(std::vector<uint8_t>& out, ULONGLONG until) {
        for (;;) {
            uint8_t c;
            int r = l.read(&c, 1);
            if (r < 0) return false;
            if (r == 0) { if (GetTickCount64() >= until) return false; Sleep(1); continue; }
            if (c == 0xC0) {
                if (in && !frame.empty()) { out.swap(frame); frame.clear(); in = false; esc = false; return true; }
                in = true; esc = false; frame.clear(); continue;
            }
            if (!in) continue;
            if (esc) { frame.push_back(c == 0xDC ? 0xC0 : c == 0xDD ? 0xDB : c); esc = false; }
            else if (c == 0xDB) esc = true;
            else if (frame.size() < 4096) frame.push_back(c);
        }
    }
    bool command(uint8_t op, const std::vector<uint8_t>& data, uint32_t* val, std::vector<uint8_t>* body, DWORD ms) {
        if (!send(op, data)) return false;
        ULONGLONG until = GetTickCount64() + ms;
        std::vector<uint8_t> f;
        while (next(f, until)) {
            if (f.size() < 10 || f[0] != 0x01 || f[1] != op) continue;    // late SYNC answers are skipped here
            size_t n = f[2] | f[3] << 8;
            if (n < 2 || f.size() < 8 + n) continue;
            size_t stat = n >= 4 ? 4 : 2;                                  // ESP32-S3 ROM: 4 status bytes at the end
            if (f[8 + n - stat] != 0) return false;
            if (val) *val = get32(&f[4]);
            if (body) body->assign(f.begin() + 8, f.begin() + 8 + n - stat);
            return true;
        }
        return false;
    }
    bool sync(int tries) {
        std::vector<uint8_t> d{0x07, 0x07, 0x12, 0x20};
        d.insert(d.end(), 32, 0x55);
        for (int i = 0; i < tries; ++i) if (command(0x08, d, nullptr, nullptr, 250)) return true;
        return false;
    }
    bool reg(uint32_t addr, uint32_t& v) { std::vector<uint8_t> d; put32(d, addr); return command(0x0A, d, &v, nullptr, 500); }
};

enum class Uart { NoPort, CantOpen, Silent, Firmware, Rom };
struct UartResult { Uart st = Uart::NoPort; std::string mac, text; uint32_t magic = 0; int image = -1; DWORD err = 0, baud = 0; };

static bool romProbe(Link& l, UartResult& r, int tries) {
    Rom rom(l);
    if (!rom.sync(tries)) return false;
    r.st = Uart::Rom;
    uint32_t a = 0, b = 0;
    if (!rom.reg(0x40001000, r.magic)) r.magic = 0;                        // chip magic, ESP32-S3 = 9
    if (r.magic == 9 && rom.reg(0x60007044, a) && rom.reg(0x60007048, b)) { // eFuse MAC
        char m[32];
        snprintf(m, sizeof m, "%02X:%02X:%02X:%02X:%02X:%02X", b >> 8 & 255, b & 255, a >> 24, a >> 16 & 255, a >> 8 & 255, a & 255);
        r.mac = m;
    }
    // First bytes of the flash (read only): 0xE9 = there is a firmware image.
    std::vector<uint8_t> none, rd, body;
    Rom::put32(none, 0); Rom::put32(none, 0);
    Rom::put32(rd, 0); Rom::put32(rd, 64);
    if (r.magic == 9 && rom.command(0x0D, none, nullptr, nullptr, 1000) && rom.command(0x0E, rd, nullptr, &body, 1000) && !body.empty())
        r.image = body[0];
    return true;
}
static std::string ask(Link& l, const std::string& cmd) {
    std::string q = cmd + "\r\n", s;
    if (!l.write((const uint8_t*)q.data(), q.size())) return s;
    ULONGLONG until = GetTickCount64() + 400;
    while (GetTickCount64() < until && s.size() < 400) {
        uint8_t c; int r = l.read(&c, 1);
        if (r < 0) break;
        if (r == 0) { Sleep(1); continue; }
        s += (c >= 32 && c < 127) ? (char)c : ' ';
    }
    return s;
}
// A real reply names the board; an echo of the question alone also proves that the firmware runs.
static bool firmwareReply(const std::string& s) { return has(s, "MAKCU") || has(s, "km."); }

static UartResult probeUart(const std::string& port) {
    UartResult r;
    if (port.empty()) return r;
    {
        ComLink c; bool ok = false;
        for (int i = 0; i < 30 && !ok; ++i) {
            if (c.h != INVALID_HANDLE_VALUE) { CloseHandle(c.h); c.h = INVALID_HANDLE_VALUE; }
            ok = c.open(port, 115200);
            if (!ok) Sleep(100);
        }
        if (!ok) { r.st = Uart::CantOpen; r.err = c.err; return r; }
        if (romProbe(c, r, 12)) return r;
    }
    r.st = Uart::Silent;
    for (DWORD baud : {115200u, 4000000u}) {
        ComLink c;
        if (!c.open(port, baud)) continue;
        std::string s = ask(c, "km.version()");
        if (firmwareReply(s)) { r.st = Uart::Firmware; r.baud = baud; r.text = s + "| km.device(): " + ask(c, "km.device()"); return r; }
    }
    return r;
}
static void printUart(const UartResult& r) {
    switch (r.st) {
    case Uart::NoPort:   say("  [--] no COM port to test\n"); break;
    case Uart::CantOpen: say("  [!!] COM port does not open (error %lu). Close Toolkit, AIO and any browser flasher.\n", r.err); break;
    case Uart::Silent:   say("  [--] left chip does not answer over USB2\n"); break;
    case Uart::Firmware: say("  [OK] left chip is ALIVE, but it runs its firmware, it is not in flash mode\n       reply at %lu baud: %s\n", r.baud, r.text.c_str()); break;
    case Uart::Rom:
        say("  [OK] left chip is ALIVE and in flash mode (answered over USB2)%s%s\n", r.mac.empty() ? "" : ", MAC ", r.mac.c_str());
        if (r.image == 0xE9) say("       its flash holds a firmware image\n");
        else if (r.image >= 0) say("       its flash has no firmware image at address 0 (first byte 0x%02X)\n", r.image);
        break;
    }
}

// ---------------------------------------------------------------- verdict
struct Round { bool ch343 = false, before = false, after = false, broken = false, wrong = false; Uart uart = Uart::NoPort; std::string macUsb, macUart; };
enum class V { Usb1Ok, Unsure, WrongPort, NoPower, NoUsb2, PortBusy, Swap, Usb1Dead, BadData, ChipSilent, Button };

// The CH343 (USB2) is wired to the LEFT chip only. So if a chip is in flash mode over the cable while the left chip
// has another MAC, or runs its firmware at the same moment, the cable is on the other chip: USB3.
static bool otherChip(const Round& r, bool espStillThere) {
    if (!r.before && !r.after) return false;
    if (!r.macUsb.empty() && !r.macUart.empty()) return r.macUsb != r.macUart;
    return r.uart == Uart::Firmware && espStillThere;
}

// aloneOk: result of the "USB1 only" check, -1 = not done.
static V decide(const std::vector<Round>& rs, int aloneOk) {
    bool rom = false, fw = false, broken = false, busy = false, ch = false, seen = false;
    int proven = 0;
    for (auto& r : rs) {
        if (r.before) return r.uart == Uart::Rom ? V::Usb1Ok : V::Unsure;
        seen |= r.after; rom |= r.uart == Uart::Rom; fw |= r.uart == Uart::Firmware;
        broken |= r.broken; busy |= r.uart == Uart::CantOpen; ch |= r.ch343;
        proven += r.ch343;
    }
    if (seen) return aloneOk == 1 ? V::Usb1Ok : V::NoPower;
    if (!rs.empty() && rs.back().wrong) return V::WrongPort;
    if (!ch) return V::NoUsb2;
    if (rs.size() < 2 || proven < 2) return V::Swap;     // the USB1 cable is not proven good yet
    if (broken) return V::BadData;
    if (rom) return V::Usb1Dead;
    if (fw) return V::Button;
    return busy ? V::PortBusy : V::ChipSilent;
}
static const char* verdictText(V v) {
    switch (v) {
    case V::Usb1Ok: return
        "USB1 WORKS.\n"
        "The left chip shows up in flash mode over USB1 (confirmed over USB2). You can flash the LEFT firmware now,\n"
        "even if the LED stays dark. Hold the button next to USB1 while plugging USB1 in.\n";
    case V::Unsure: return
        "A CHIP IS IN FLASH MODE, BUT IT IS NOT PROVEN TO BE THE LEFT ONE.\n"
        "The left chip did not confirm it over USB2. Check that the cable is in USB1 (left port)\n"
        "and not in USB3, then run the test again.\n";
    case V::WrongPort: return
        "THE CABLE WAS IN USB3, SO USB1 WAS NOT TESTED.\n"
        "The chip seen over the cable is not the left chip. The left chip was checked over USB2.\n"
        "Hold the board with the USB ports facing down, chips towards you: USB1 is on the left,\n"
        "USB2 in the middle, USB3 on the right. Run the test again.\n";
    case V::NoPower: return
        "USB1 DATA WORKS, BUT USB1 DOES NOT POWER THE BOARD.\n"
        "The left chip is alive. The 5V (or ground) contact of the USB1 connector is probably broken.\n"
        "Workaround: keep USB2 plugged in, it powers the board. To flash LEFT: hold the button next\n"
        "to USB1, plug USB1, then plug USB2, release the button, flash over USB1.\n"
        "Repair: resolder the USB1 connector.\n";
    case V::NoUsb2: return
        "NO RESULT: USB2 WAS NEVER SEEN.\n"
        "Windows did not find the COM chip of the board (1A86:55D3). Use a USB2 cable that carries\n"
        "data (not charge-only), another PC port, and run the test again.\n";
    case V::PortBusy: return
        "NO RESULT: THE COM PORT IS BUSY.\n"
        "Close MAKCU Toolkit, AIO, browser flashers and other programs, then run the test again.\n";
    case V::Usb1Dead: return
        "USB1 PORT IS BROKEN, THE LEFT CHIP IS ALIVE.\n"
        "The chip answers over USB2, both cables are proven good, but nothing appears over USB1.\n"
        "Most likely a broken USB1 connector, its solder joints, or the parts on its lines.\n"
        "Repair: resolder the 4 pins of the USB1 connector and check for 5V on it.\n"
        "Without USB1 the board cannot pass the mouse to the PC, so flashing alone will not fix it.\n";
    case V::BadData: return
        "USB1 IS DAMAGED: BAD DATA CONTACT.\n"
        "Windows notices something on USB1 but cannot talk to it (Unknown USB Device).\n"
        "Most likely a bad D+ or D- contact. Repair: resolder the USB1 connector.\n";
    case V::ChipSilent: return
        "THE LEFT CHIP DOES NOT ANSWER, NEITHER OVER USB1 NOR OVER USB2.\n"
        "Both cables are proven good. The chip is probably dead or gets no power.\n"
        "The other possible reason: the wrong button was held. It must be the one next to USB1.\n"
        "If you are sure about the button, return or replace the board.\n";
    case V::Button: return
        "NO RESULT: THE BUTTON WAS NOT HELD.\n"
        "The left chip is alive and runs its firmware, but it never entered flash mode.\n"
        "Hold the button next to USB1 BEFORE plugging in and run the test again.\n"
        "If you are sure it was held, the button itself may be broken.\n";
    case V::Swap: return
        "NOT FINISHED.\n"
        "Nothing appeared over USB1, but the test with swapped cables was not completed,\n"
        "so a bad cable is still possible. Run the test again and do all the steps.\n";
    }
    return "";
}

// ---------------------------------------------------------------- guided test
struct Watch {
    std::set<std::string> base;
    void reset() { base.clear(); for (auto& d : usbDevices()) base.insert(d.id); }
    bool find(bool (*is)(const Dev&), Dev& out) const {
        bool ok = false;
        for (auto& d : usbDevices()) if (is(d) && !base.count(d.id)) {
            if (!ok || (out.port.empty() && !d.port.empty())) { std::string m = ok ? macOf(out.id) : ""; if (m.empty() || !macOf(d.id).empty()) out = d; }
            ok = true;
        }
        return ok;
    }
};
// Polls until done() or the time is over; Enter stops the wait early.
static bool countdown(int sec, const char* what, const std::function<bool()>& done) {
    while (_kbhit()) _getch();
    ULONGLONG until = GetTickCount64() + sec * 1000ULL;
    for (;;) {
        if (done()) { printf("\r%70s\r", ""); return true; }
        ULONGLONG now = GetTickCount64();
        if (now >= until) break;
        printf("\r  %s %2d s ", what, (int)((until - now + 999) / 1000)); fflush(stdout);
        if (_kbhit() && _getch() == '\r') break;
        Sleep(150);
    }
    printf("\r%70s\r", "");
    return false;
}

static Round runRound(bool swapped) {
    Round r;
    for (int attempt = 1; attempt <= 3; ++attempt) {
        say("\n--- %s, try %d of 3 ---\n", swapped ? "Test 2: cables swapped" : "Test 1", attempt);
        r.before = r.after = r.wrong = false; r.uart = Uart::NoPort; r.macUsb.clear(); r.macUart.clear();
        waitEnter("1) Unplug ALL cables from the MAKCU (USB1, USB2, USB3), then press Enter: ");
        Sleep(700);
        Watch w; w.reset();
        say("2) HOLD the button next to USB1 and keep holding it.\n");
        say("   Plug %s into USB1 (left port). Do not release the button.\n", swapped ? "the cable that was in USB2 before" : "the first cable");
        Dev esp, ch, bad;
        r.before = countdown(25, "waiting for USB1...", [&] { return w.find(isEsp, esp); });
        if (r.before) say("  [OK] flash mode over USB1: %s (%s)\n", esp.id.c_str(), esp.name.c_str());
        else say("  [--] nothing over USB1 alone\n");

        say("3) STILL holding the button, plug %s into USB2 (middle port).\n", swapped ? "the other cable" : "the second cable");
        bool c = countdown(60, "waiting for USB2...", [&] { return w.find(isCh343, ch); });
        if (!c) {
            say("  [!!] USB2 not found: a charge-only cable, a bad PC port, or a fault of the board\n");
            if (r.before) break;
            continue;
        }
        r.ch343 = true;
        say("  [OK] USB2 found\n");
        Sleep(1500);
        say("4) Release the button now. Leave both cables plugged in.\n");
        if (!r.before) {
            r.after = countdown(12, "looking at USB1 again...", [&] { return w.find(isEsp, esp); });
            if (r.after) say("  [OK] USB1 came up only after USB2 gave power: %s\n", esp.id.c_str());
            else say("  [--] still nothing over USB1\n");
        }
        if (w.find(isBroken, bad)) { r.broken = true; say("  [!!] Unknown USB Device appeared: %s\n", bad.id.c_str()); }
        r.macUsb = (r.before || r.after) ? macOf(esp.id) : "";

        // The serial test goes last: after it the chip's ROM may stop serving USB1.
        for (int i = 0; i < 20 && ch.port.empty(); ++i) { Sleep(250); w.find(isCh343, ch); }
        if (ch.port.empty()) say("  [!!] USB2 has no COM port: driver problem (code %lu)\n", ch.problem);
        else say("  testing the left chip over %s...\n", ch.port.c_str());
        UartResult u = probeUart(ch.port);
        printUart(u);
        r.uart = u.st; r.macUart = u.mac;
        Dev now;
        bool still = w.find(isEsp, now);
        if (otherChip(r, still)) {
            r.before = r.after = false; r.wrong = true;
            say("  [!!] The chip in flash mode (MAC %s) is NOT the left chip: this cable is in USB3.\n"
                "       Move it to the port at the OTHER END of the board, and hold the button next to THAT port.\n", r.macUsb.c_str());
            continue;
        }
        if ((r.before || r.after) && u.st == Uart::Firmware) {      // it left flash mode when USB2 went in
            r.before = r.after = false;
            say("  [!!] The chip restarted without the button. Keep holding it until step 4.\n");
            continue;
        }
        if (r.before || r.after || u.st == Uart::Rom) break;
        if (attempt < 3) say("  Trying again. The button must be held BEFORE the cable goes in.\n");
    }
    return r;
}
static int checkAlone() {
    say("\n--- Extra test: USB1 without USB2 ---\n");
    waitEnter("1) Unplug ALL cables from the MAKCU, then press Enter: ");
    Sleep(700);
    Watch w; w.reset();
    say("2) Hold the button next to USB1, plug a cable into USB1 only, release after 3 seconds.\n");
    Dev d;
    bool ok = countdown(40, "waiting for USB1...", [&] { return w.find(isEsp, d); });
    say(ok ? "  [OK] USB1 works alone\n" : "  [--] nothing over USB1 alone\n");
    return ok ? 1 : 0;
}

// ---------------------------------------------------------------- self-test without hardware
struct FakeRom : Link {
    std::vector<uint8_t> rx, tx; size_t pos = 0; bool dead = false, text = false;
    void answer(uint8_t op, uint32_t val, std::vector<uint8_t> body, uint8_t status) {
        body.insert(body.end(), {status, 0, 0, 0});
        std::vector<uint8_t> p{1, op, (uint8_t)body.size(), (uint8_t)(body.size() >> 8)};
        Rom::put32(p, val);
        p.insert(p.end(), body.begin(), body.end());
        auto s = Rom::slip(p); tx.insert(tx.end(), s.begin(), s.end());
    }
    bool write(const uint8_t* p, size_t n) override {
        if (dead) return true;
        if (text) { const char* a = "km.MAKCU\r\n>>> "; tx.insert(tx.end(), a, a + strlen(a)); return true; }
        std::vector<uint8_t> f;
        for (size_t i = 0; i < n; ++i) {
            if (p[i] == 0xC0) continue;
            if (p[i] == 0xDB) { ++i; f.push_back(p[i] == 0xDC ? 0xC0 : 0xDB); } else f.push_back(p[i]);
        }
        if (f.size() < 8) return true;
        if (f[1] == 0x08) { const char* boot = "waiting for download\r\n"; tx.insert(tx.end(), boot, boot + strlen(boot)); for (int i = 0; i < 8; ++i) answer(8, 0, {}, 0); }
        else if (f[1] == 0x0A) {
            uint32_t a = Rom::get32(&f[8]);
            answer(0x0A, a == 0x40001000 ? 9u : a == 0x60007044 ? 0x81DFC0DBu : a == 0x60007048 ? 0xABCD588Cu : 0u, {}, 0);
        }
        else if (f[1] == 0x0D) answer(0x0D, 0, {}, 0);
        else if (f[1] == 0x0E) { std::vector<uint8_t> b(64, 0xC0); b[0] = 0xE9; answer(0x0E, 0, b, 0); }
        return true;
    }
    int read(uint8_t* p, size_t) override { if (pos >= tx.size()) return 0; *p = tx[pos++]; return 1; }
};
static int selftest() {
    int bad = 0, n = 0;
    auto ck = [&](bool ok, const char* what) { ++n; if (!ok) ++bad; say("%s %s\n", ok ? "ok  " : "FAIL", what); };
    { FakeRom f; UartResult r; ck(romProbe(f, r, 3), "ROM answers SYNC"); ck(r.magic == 9, "chip magic");
      ck(r.mac == "58:8C:81:DF:C0:DB", "MAC, with SLIP escapes"); ck(r.image == 0xE9, "flash header"); }
    { FakeRom f; f.dead = true; UartResult r; ck(!romProbe(f, r, 2), "silent chip is not a ROM"); ck(!firmwareReply(ask(f, "km.version()")), "silent chip is not a firmware"); }
    { FakeRom f; f.text = true; UartResult r; ck(!romProbe(f, r, 2), "text firmware is not a ROM"); ck(firmwareReply(ask(f, "km.version()")), "text firmware recognised"); }
    ck(macOf("USB\\VID_303A&PID_0009\\58:8C:81:DF:30:74") == "58:8C:81:DF:30:74", "MAC from the device id");
    ck(macOf("USB\\VID_303A&PID_1001&MI_00\\9&1234&0&0000").empty(), "no MAC in a composite id");
    Round none; Round ok; ok.ch343 = true; ok.before = true; ok.uart = Uart::Rom;
    Round aft = ok; aft.before = false; aft.after = true;
    Round rom; rom.ch343 = true; rom.uart = Uart::Rom;
    Round sil = rom; sil.uart = Uart::Silent;
    Round fw = rom; fw.uart = Uart::Firmware;
    Round brk = rom; brk.broken = true;
    Round busy = rom; busy.uart = Uart::CantOpen;
    Round wrong; wrong.ch343 = true; wrong.wrong = true; wrong.uart = Uart::Firmware;
    Round un = ok; un.uart = Uart::Silent;
    Round m1 = ok; m1.macUsb = "A"; m1.macUart = "B"; Round m2 = m1; m2.macUart = "A";
    Round log1 = ok; log1.uart = Uart::Firmware; log1.macUsb = "28:84:85:00:00:01";    // log of 2026-12-24
    ck(decide({ok}, -1) == V::Usb1Ok, "USB1 works");
    ck(decide({wrong}, -1) == V::WrongPort, "cable in USB3");
    ck(decide({un}, -1) == V::Unsure, "flash mode not confirmed over USB2");
    ck(decide({wrong, rom}, -1) == V::Usb1Dead, "both cables proven (one of them in USB3), USB1 silent");
    ck(decide({wrong}, -1) == V::WrongPort, "only USB3 was tested");
    ck(otherChip(m1, true) && !otherChip(m2, true), "chips told apart by MAC");
    ck(otherChip(log1, true), "flash mode on USB while the left chip runs firmware = USB3");
    ck(!otherChip(log1, false), "chip restarted: not a wrong port");
    ck(!otherChip(rom, true), "nothing on the cable");
    ck(decide({aft}, 0) == V::NoPower, "data without power");
    ck(decide({aft}, 1) == V::Usb1Ok, "USB1 was only plugged late");
    ck(decide({none, none}, -1) == V::NoUsb2, "USB2 never seen");
    ck(decide({rom}, -1) == V::Swap, "one round is not enough");
    ck(decide({rom, none}, -1) == V::Swap, "second cable not proven");
    ck(decide({rom, rom}, -1) == V::Usb1Dead, "USB1 dead, chip alive");
    ck(decide({sil, rom}, -1) == V::Usb1Dead, "chip alive in one round is enough");
    ck(decide({rom, ok}, -1) == V::Usb1Ok, "bad cable found by the swap");
    ck(decide({rom, brk}, -1) == V::BadData, "bad data contact");
    ck(decide({sil, sil}, -1) == V::ChipSilent, "chip silent");
    ck(decide({fw, fw}, -1) == V::Button, "button not held");
    ck(decide({busy, busy}, -1) == V::PortBusy, "COM port busy");
    say("%d checks, %d failed\n", n, bad);
    return bad ? 1 : 0;
}

int main(int argc, char** argv) {
    std::string a = argc > 1 ? argv[1] : "";
    if (a == "--selftest") return selftest();
    if (a == "--list") {
        for (auto& d : usbDevices()) say("%s%s | %s%s%s\n", isCh343(d) ? "[USB2] " : isEsp(d) ? "[ESP]  " : isBroken(d) ? "[BAD]  " : "       ",
                                         d.id.c_str(), d.name.c_str(), d.port.empty() ? "" : " | ", d.port.c_str());
        return 0;
    }
    if (a == "--uart" && argc > 2) { UartResult r = probeUart(argv[2]); printUart(r); return r.st == Uart::Rom || r.st == Uart::Firmware ? 0 : 1; }
    if (!a.empty()) { say("usage: makcu_usb_check [--list | --uart COM5 | --selftest]\n"); return 2; }

    SetConsoleTitleA("MAKCU USB check");
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string log = path; log = log.substr(0, log.rfind('\\') + 1) + "makcu_check_log.txt";
    g_log = fopen(log.c_str(), "w");

    say("MAKCU USB check v2. Read-only: it does not flash or change anything.\n\n"
        "You need two USB data cables, both going to THIS PC. No mouse in USB3.\n"
        "Close MAKCU Toolkit, AIO and browser flashers.\n\n"
        "Hold the board with the USB ports facing down, chips towards you:\n\n"
        "   [button]                      [button]\n"
        "      USB1        USB2        USB3\n"
        "      left       middle       right\n\n"
        "The button you need is the LEFT one, next to USB1.\n"
        "Look at the ports only. Do not go by the names shown in Toolkit.\n");
    std::vector<Round> rs;
    int alone = -1;
    rs.push_back(runRound(false));
    if (decide(rs, alone) == V::Swap) {
        say("\nNothing over USB1 so far. Now swap the two cables to rule out a bad cable.\n");
        rs.push_back(runRound(true));
    }
    if (decide(rs, alone) == V::NoPower) alone = checkAlone();
    V v = decide(rs, alone);
    say("\n==================== RESULT ====================\n%s", verdictText(v));
    if (v == V::Usb1Ok && rs.size() > 1) say("It failed in test 1 and worked with the cables swapped: the first USB1 cable is bad or was loose.\n");
    say("================================================\n");
    if (g_log) { fclose(g_log); g_log = nullptr; printf("\nLog saved, please send it: %s\n", log.c_str()); }
    waitEnter("\nPress Enter to close. ");
    return 0;
}
