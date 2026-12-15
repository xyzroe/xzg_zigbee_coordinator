// Internal helpers shared by the radio sources.
#pragma once
#include "zb_radio.h"
#include <stdarg.h>

int64_t zr_now_ms(void);
void zr_delay(const zb_radio_io_t *io, int ms);
int zr_rd(const zb_radio_io_t *io, int64_t deadline);                   // one byte or -1 at the deadline
int zr_collect(const zb_radio_io_t *io, uint8_t *b, int max, int ms);    // bytes gathered within ms
void zr_drain(const zb_radio_io_t *io);                                  // drop pending input
void zr_log(const zb_radio_io_t *io, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
bool zr_line(const zb_radio_io_t *io, zb_radio_line_t l, int state);
bool zr_gecko_banner(const uint8_t *b, int n, char *ver, size_t vs);    // "Bootloader vX.Y.Z" in b
