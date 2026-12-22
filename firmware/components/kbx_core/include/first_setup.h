/*
 * First setup of a freshly flashed Box, handed over inside the flash image.
 *
 * Whoever installs the firmware over USB (kombify Cloud in the browser) writes
 * one record into the `kbx_setup` partition while the chip is still in its ROM
 * loader: Wi-Fi credentials and a single-use link ticket. The first boot joins
 * that Wi-Fi, redeems the ticket and erases the record, so the person never
 * opens a second port or types anything twice. Record layout:
 * docs/first-install.md. Boxes with an older partition table have no such
 * partition and skip all of this.
 */
#pragma once

#include <stdbool.h>

/* Call after cloud_auth_init. Joins the Wi-Fi of a waiting record (unless
 * credentials are stored already) and starts the task that links the Box.
 * True while a record is being applied: the caller then turns on what a
 * ready-to-use Box needs. */
bool first_setup_begin(void);
