/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test-only environment hooks for the Melee HD direct-GXM engine.
 * ML_TEST_ENV("NAME") is getenv("NAME") in test/host builds, and constant NULL in
 * MELEE_VITA_RELEASE player builds so test switch strings never reach the shipping ELF. */
#ifndef MELEE_HD_GXM_TEST_ENV_H
#define MELEE_HD_GXM_TEST_ENV_H
#include <stdlib.h>
#ifdef MELEE_VITA_RELEASE
#define ML_TEST_ENV(name) ((const char *)0)
#else
#define ML_TEST_ENV(name) getenv(name)
#endif
#endif
