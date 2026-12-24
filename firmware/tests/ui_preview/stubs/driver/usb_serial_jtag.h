/* Host preview stub: no USB console. */
#pragma once
#include <stddef.h>
static inline int usb_serial_jtag_write_bytes(const void *p, size_t n, unsigned wait) { (void)p; (void)wait; return (int)n; }
