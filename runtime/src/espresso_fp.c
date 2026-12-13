/* Bit-exact Espresso fres / frsqrte estimates moved into ppc.h as static inline
 * (worklog P4, 2026-12-13), so the game-code call sites inline them instead of
 * calling out of line. This TU stays (the build lists the file) but is empty. */
#include "ppc.h"
