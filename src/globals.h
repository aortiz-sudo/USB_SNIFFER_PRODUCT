// Shared symbols used by capture.c.
//
// capture.c is upstream code (Alex Taradov, BSD-3) and we are not allowed
// to modify it. This header therefore mirrors the contract that capture.c
// expects from the rest of the firmware:
//   - the BUFFER_SIZE macro it uses to size g_buffer[]
//   - the enum tags it uses (Pid_*, Capture*_*, Display*_*) including every
//     "...Count" sentinel, which capture.c uses as array bounds
//   - extern declarations for the globals that capture.c itself defines
//   - prototypes for the helpers capture.c calls out to (set_error)
//
// Deviations from the original brief:
//   - capture_limit_value(), poll_cmd() and process_buffer() are declared
//     `static` *inside* capture.c, so we cannot also declare them with
//     external linkage here -- gcc rejects "static follows non-static". The
//     brief asked for them as externs; that is impossible without editing
//     capture.c, so they are intentionally absent.
//   - The Pid_* enum is required by capture.c but was not listed in the
//     brief; it is included verbatim from upstream globals.h.
//   - g_capture_speed / g_capture_trigger are NOT declared volatile because
//     capture.c defines them as plain int; the qualifiers must agree.

#ifndef _GLOBALS_H_
#define _GLOBALS_H_

#include <stdint.h>
#include <stdbool.h>
#include "capture.h"   // for buffer_info_t

#ifdef __cplusplus
extern "C" {
#endif

// 32 K x uint32_t = 128 KB de buffer de captura en .bss (de los 264 KB
// de SRAM del RP2040).
// Mas pequeno = ventana de dump tras cada ciclo mas corta, pero tambien
// significa que un ticket que no quepa entero en un ciclo se repartira
// en varios y tendras una ventana ciega en medio. Bajar a 8K-16K si
// hace falta SRAM; subir no cabe con holgura.
#define BUFFER_SIZE  (32 * 1024)

enum
{
  Pid_Reserved = 0,

  Pid_Out      = 1,
  Pid_In       = 9,
  Pid_Sof      = 5,
  Pid_Setup    = 13,

  Pid_Data0    = 3,
  Pid_Data1    = 11,
  Pid_Data2    = 7,
  Pid_MData    = 15,

  Pid_Ack      = 2,
  Pid_Nak      = 10,
  Pid_Stall    = 14,
  Pid_Nyet     = 6,

  Pid_PreErr   = 12,
  Pid_Split    = 8,
  Pid_Ping     = 4,
};

enum
{
  CaptureSpeed_Low,
  CaptureSpeed_Full,
  CaptureSpeedCount,
};

enum
{
  CaptureTrigger_Disabled,
  CaptureTrigger_Enabled,
  CaptureTriggerCount,
};

enum
{
  CaptureLimit_100,
  CaptureLimit_200,
  CaptureLimit_500,
  CaptureLimit_1000,
  CaptureLimit_2000,
  CaptureLimit_5000,
  CaptureLimit_10000,
  CaptureLimit_Unlimited,
  CaptureLimitCount,
};

enum
{
  DisplayTime_First,
  DisplayTime_Previous,
  DisplayTime_SOF,
  DisplayTime_Reset,
  DisplayTimeCount,
};

enum
{
  DisplayData_None,
  DisplayData_Limit16,
  DisplayData_Limit64,
  DisplayData_Full,
  DisplayDataCount,
};

enum
{
  DisplayFold_Enabled,
  DisplayFold_Disabled,
  DisplayFoldCount,
};

extern uint32_t      g_buffer[BUFFER_SIZE];
extern buffer_info_t g_buffer_info;

extern int g_capture_speed;
extern int g_capture_trigger;
extern int g_capture_limit;
extern int g_display_time;
extern int g_display_data;
extern int g_display_fold;

void set_error(bool err);

#ifdef __cplusplus
}
#endif

#endif // _GLOBALS_H_
