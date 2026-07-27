// Stubs for the helpers declared in globals.h.
//
// capture.c already defines g_buffer, g_buffer_info, g_capture_speed,
// g_capture_trigger, g_capture_limit, g_display_time, g_display_data and
// g_display_fold itself, so we do NOT redefine them here -- that would be
// a duplicate-symbol link error.
//
// capture_limit_value(), poll_cmd() and process_buffer() are file-static
// inside capture.c, so they cannot be redeclared at extern scope (see the
// note in globals.h). The only external helper capture.c actually relies
// on is set_error(); a no-op is fine for now.

#include <stdbool.h>
#include "globals.h"

void set_error(bool err)
{
  (void)err;
}
