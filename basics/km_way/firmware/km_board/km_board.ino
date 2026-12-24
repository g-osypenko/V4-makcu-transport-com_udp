// km_board.ino - простая плата с текстовым km.*: мышь для ПК, команды по USB-порту самой платы. Разбор - km_core.h.
//
// Платы: Arduino Leonardo / Micro / Pro Micro (ATmega32U4); Raspberry Pi Pico / Pico 2 (ядро arduino-pico);
// ESP32-S2 / S3 (Tools -> USB Mode: USB-OTG (TinyUSB), USB CDC On Boot: Enabled). Uno и Nano не подходят: мышью стать не могут.
// Скорость порта любая, кроме 1200 (на ней эти платы уходят в загрузчик).

#include "km_core.h"

#if defined(ARDUINO_ARCH_AVR)
#include <HID.h>
// Свой дескриптор: в стандартной Mouse.h только 3 кнопки, здесь 5.
static const uint8_t kReport[] PROGMEM = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x85, 0x01,  // Mouse, Pointer, Report ID 1
    0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02,  // 5 кнопок
    0x95, 0x01, 0x75, 0x03, 0x81, 0x03,                                                              // добивка 3 бита
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,  // X Y колесо
    0xC0, 0xC0};
static void mouseBegin() {
    static HIDSubDescriptor node(kReport, sizeof(kReport));
    HID().AppendDescriptor(&node);
}
static bool mouseReady() { return true; }  // SendReport сам ждёт свободного места (опрос ядра AVR - 1 мс)
static void mouseSend(const KmReport& r) {
    uint8_t m[4] = {r.buttons, (uint8_t)r.x, (uint8_t)r.y, (uint8_t)r.wheel};
    HID().SendReport(1, m, sizeof(m));
}
static bool portOpen() { return Serial.dtr() || Serial.rts(); }

#elif defined(ARDUINO_ARCH_RP2040)
#include <Mouse.h>
#include <tusb.h>
int usb_hid_poll_interval = 1;  // ядро по умолчанию ставит 10 мс = 100 отчётов/с
static void mouseBegin() { Mouse.begin(); }
static bool mouseReady() { return tud_hid_ready(); }
static void mouseSend(const KmReport& r) {
    static uint8_t held = 0;
    if (r.buttons != held) {  // кнопка всегда приходит отчётом без движения (km_core.h)
        const uint8_t down = r.buttons & ~held, up = held & ~r.buttons;
        held = r.buttons;
        if (down) Mouse.press(down);
        if (up) Mouse.release(up);
        return;
    }
    Mouse.move(r.x, r.y, r.wheel);
}
static bool portOpen() { return Serial.dtr(); }

#elif defined(ARDUINO_ARCH_ESP32)
#include <USB.h>
#include <USBHIDMouse.h>
static USBHIDMouse Mouse;
static void mouseBegin() {
    Mouse.begin();
    USB.begin();
}
static bool mouseReady() { return true; }  // отправка сама ждёт USB (опрос ядра ESP32 - 1 мс)
static void mouseSend(const KmReport& r) {
    static uint8_t held = 0;
    if (r.buttons != held) {
        const uint8_t down = r.buttons & ~held, up = held & ~r.buttons;
        held = r.buttons;
        if (down) Mouse.press(down);
        if (up) Mouse.release(up);
        return;
    }
    Mouse.move(r.x, r.y, r.wheel);
}
static bool portOpen() { return (bool)Serial; }

#else
#error "Плата не поддерживается: нужна ATmega32U4, RP2040 / RP2350 или ESP32-S2 / S3"
#endif

static void reply(void*, const char* line) {
    Serial.print(line);
    Serial.print("\r\n");
}
static KmCore km(reply, nullptr);

void setup() {
    mouseBegin();
    Serial.begin(115200);
}

void loop() {
    // Не больше 64 байт за оборот: отчёты мыши не должны ждать длинной пачки команд.
    for (uint8_t i = 0; i < 64 && !km.busy() && Serial.available() > 0; ++i) km.feed((char)Serial.read(), millis());
    km.tick(millis(), portOpen());
    KmReport r;
    if (km.hasReport() && mouseReady() && km.takeReport(r)) mouseSend(r);
}
