/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stdint.h>
#include "console.h"
#include "cpu.h"
#include "rtc.h"

#define CMOS_INDEX 0x70
#define CMOS_DATA  0x71

static uint8_t cmos(uint8_t reg) {
    outb(CMOS_INDEX, (uint8_t)(0x80 | reg)); /* Bit 7: no activar la NMI. */
    return inb(CMOS_DATA);
}

static bool updating(void) {
    return (cmos(0x0a) & 0x80) != 0;
}

static void read_raw(uint8_t r[7]) {
    static const uint8_t regs[7] = { 0x00, 0x02, 0x04, 0x07, 0x08, 0x09, 0x32 };
    for (int i = 0; i < 7; i++) {
        r[i] = cmos(regs[i]);
    }
}

static uint8_t from_bcd(uint8_t v) {
    return (uint8_t)((v & 0x0f) + (v >> 4) * 10);
}

bool rtc_read(struct rtc_time *out) {
    uint8_t a[7], b[7];
    /* Leer dos veces seguidas iguales, fuera de una actualización. */
    for (int tries = 0; tries < 1000; tries++) {
        uint64_t flags = console_lock();
        while (updating()) {
        }
        read_raw(a);
        while (updating()) {
        }
        read_raw(b);
        uint8_t status_b = cmos(0x0b);
        console_unlock(flags);
        bool same = true;
        for (int i = 0; i < 6; i++) {
            if (a[i] != b[i]) same = false;
        }
        if (!same) {
            continue;
        }
        bool bcd = (status_b & 0x04) == 0;
        bool pm = (b[2] & 0x80) != 0;
        uint8_t sec = b[0], min = b[1], hour = (uint8_t)(b[2] & 0x7f);
        uint8_t day = b[3], month = b[4], year = b[5], century = b[6];
        if (bcd) {
            sec = from_bcd(sec);
            min = from_bcd(min);
            hour = from_bcd(hour);
            day = from_bcd(day);
            month = from_bcd(month);
            year = from_bcd(year);
            century = from_bcd(century);
        }
        if ((status_b & 0x02) == 0) { /* Formato de 12 horas. */
            hour = (uint8_t)(hour % 12 + (pm ? 12 : 0));
        }
        /* El registro del siglo no siempre existe: se acepta solo si es creíble. */
        uint16_t full_year = (century >= 19 && century <= 30) ? (uint16_t)(century * 100 + year)
                                                               : (uint16_t)(2000 + year);
        if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || min > 59 || sec > 59) {
            return false;
        }
        out->year = full_year;
        out->month = month;
        out->day = day;
        out->hour = hour;
        out->minute = min;
        out->second = sec;
        return true;
    }
    return false;
}
