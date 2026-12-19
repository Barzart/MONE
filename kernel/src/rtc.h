/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Reloj de tiempo real (CMOS) de la PC: fecha y hora guardadas por la placa. */
#ifndef MONE_RTC_H
#define MONE_RTC_H

#include <stdbool.h>
#include <stdint.h>

struct rtc_time {
    uint16_t year;   /* 2026... */
    uint8_t month;   /* 1-12 */
    uint8_t day;     /* 1-31 */
    uint8_t hour;    /* 0-23 */
    uint8_t minute;
    uint8_t second;
};

/* Lee la fecha y la hora (normalmente la hora local, como la deja Windows). */
bool rtc_read(struct rtc_time *out);

#endif
