#pragma once
// km_core.h - разбор km.* для простой платы (Arduino 32U4, Pico, ESP32-S2/S3). Без железа и без STL: этот же файл собирается
// на ПК и проверяется самопроверкой (../../perfect-transport-km/selftest_km.cpp, BoardEmu с firmware = true).
//
// Команды: km.version()  km.move(x,y)  km.wheel(n)  km.left|right|middle|side1|side2(0|1)  и те же кнопки без аргумента -
// запрос (0 / 1). Мутации молчат, запрос отвечает одной строкой. Неизвестное молча пропускается.
//
// Смещения складываются здесь (int32) и уходят в ПК отчётами по +-127: путь не режется, порт не ждёт USB. Кнопка уходит
// отдельным отчётом строго после движения, пришедшего раньше неё; пока она не ушла, busy() = true - новые байты не подавать
// (быстрые нажатие + отпускание не склеятся).
// Нет байтов из порта kSilenceMs - кнопки отпускаются (программа на ПК умерла). Транспорт, пока кнопка нажата, шлёт запрос
// каждые 250 мс.

#include <stdint.h>
#include <string.h>

struct KmReport {
    uint8_t buttons;  // бит 0 левая, 1 правая, 2 средняя, 3 side1 (назад), 4 side2 (вперёд) - порядок HID
    int8_t x, y, wheel;
};

class KmCore {
public:
    typedef void (*ReplyFn)(void* ctx, const char* line);  // строка без перевода; его добавляет вызывающий
    static const uint32_t kSilenceMs = 1000;

    KmCore(ReplyFn reply, void* ctx) : reply_(reply), ctx_(ctx) { reset(); }

    void reset() {
        len_ = 0;
        overflow_ = false;
        x_ = y_ = w_ = 0;
        buttons_ = next_ = 0;
        btnPending_ = false;
        lastByteMs_ = 0;
    }

    void feed(char c, uint32_t nowMs) {
        lastByteMs_ = nowMs;
        if (c == '\r' || c == '\n') {
            if (len_ && !overflow_) {
                buf_[len_] = 0;
                execute();
            }
            len_ = 0;
            overflow_ = false;
            return;
        }
        if (c == ' ' || c == '\t') return;
        if (len_ >= sizeof(buf_) - 1) {
            overflow_ = true;
            return;
        }
        buf_[len_++] = c;
    }

    bool busy() const { return btnPending_; }
    bool hasReport() const { return x_ || y_ || w_ || btnPending_; }

    // Следующий отчёт. Вызывать, когда USB готов его принять.
    bool takeReport(KmReport& r) {
        if (!hasReport()) return false;
        r.x = clip(x_);
        r.y = clip(y_);
        r.wheel = clip(w_);
        x_ -= r.x;
        y_ -= r.y;
        w_ -= r.wheel;
        const bool moved = r.x || r.y || r.wheel;
        if (btnPending_ && !moved) {
            buttons_ = next_;
            btnPending_ = false;
        }
        r.buttons = buttons_;
        return true;
    }

    // Раз в оборот loop(): отпустить всё, если порт молчит или закрыт.
    void tick(uint32_t nowMs, bool portOpen) {
        if (!buttons_ && !(btnPending_ && next_)) return;
        if (portOpen && (uint32_t)(nowMs - lastByteMs_) < kSilenceMs) return;
        next_ = 0;
        btnPending_ = true;
    }

    uint8_t buttons() const { return btnPending_ ? next_ : buttons_; }

private:
    static int8_t clip(int32_t v) { return (int8_t)(v > 127 ? 127 : v < -127 ? -127 : v); }

    // Целое со знаком; двигает p. false - числа нет или оно больше 32767.
    static bool number(const char*& p, int32_t& v) {
        bool neg = false;
        if (*p == '-' || *p == '+') neg = *p++ == '-';
        if (*p < '0' || *p > '9') return false;
        int32_t n = 0;
        while (*p >= '0' && *p <= '9') {
            n = n * 10 + (*p++ - '0');
            if (n > 32767) return false;
        }
        v = neg ? -n : n;
        return true;
    }

    void execute() {
        if (strncmp(buf_, "km.", 3) != 0) return;
        const char* name = buf_ + 3;
        const char* lp = strchr(name, '(');
        if (!lp || buf_[len_ - 1] != ')') return;
        const size_t n = (size_t)(lp - name);
        const char* p = lp + 1;
        int32_t a, b;
        if (is(name, n, "move")) {
            if (!number(p, a) || *p++ != ',' || !number(p, b) || strcmp(p, ")") != 0) return;
            x_ += a;
            y_ += b;
            return;
        }
        if (is(name, n, "wheel")) {
            if (!number(p, a) || strcmp(p, ")") != 0) return;
            w_ += a;
            return;
        }
        if (is(name, n, "version")) {
            reply_(ctx_, "km.board 1 step=32767");
            return;
        }
        static const char* const names[5] = {"left", "right", "middle", "side1", "side2"};
        for (uint8_t i = 0; i < 5; ++i) {
            if (!is(name, n, names[i])) continue;
            const uint8_t bit = (uint8_t)(1u << i);
            if (strcmp(p, ")") == 0) {
                reply_(ctx_, (buttons() & bit) ? "1" : "0");
                return;
            }
            if (!number(p, a) || strcmp(p, ")") != 0 || (a != 0 && a != 1)) return;
            next_ = a ? (uint8_t)(buttons() | bit) : (uint8_t)(buttons() & ~bit);
            btnPending_ = next_ != buttons_;
            return;
        }
    }
    static bool is(const char* s, size_t n, const char* name) { return strlen(name) == n && strncmp(s, name, n) == 0; }

    ReplyFn reply_;
    void* ctx_;
    char buf_[48];
    size_t len_;
    bool overflow_;
    int32_t x_, y_, w_;
    uint8_t buttons_, next_;
    bool btnPending_;
    uint32_t lastByteMs_;
};
