#pragma once
#include <stdbool.h>

/* Phase 2 board tests. Never returns. */
void bringup_run(void);

/* BOOT held at power-on can't be used to get here: the chip's ROM sees it first and
 * waits to be flashed. So a BOOT tap once the puck is running restarts into the tests. */
void bringup_restart(void);    /* never returns */
bool bringup_requested(void);  /* true once after bringup_restart() */
