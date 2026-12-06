#ifndef HMI_STARTUP_TRACE_H
#define HMI_STARTUP_TRACE_H
/* Startup progress hook for BSP and Graphics (#56). Neutral on purpose: it knows nothing about Diagnostics, Logger or
 * storage, so the BSP never depends on a service that may itself need the BSP. The composition root installs a sink
 * (System Manager forwards each step to the checkpoint core) before graphics start.
 *
 * Each value is a stable checkpoint ID from hmi/firmware/architecture/diagnostic_ids.json (group 02 BSP, group 03
 * Graphics); a unit test keeps this list identical to the catalog. A trace marks that a step was reached, immediately
 * before it runs, so the last retained checkpoint after a hang names the step that did not finish.
 *
 * Install once before the first trace and before other tasks run; the sink must be quick, never block and never call
 * back. Tracing without a sink does nothing. Never call from an ISR. */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HMI_TRACE_BSP_TOUCH_RESET_CH422G = 0x020001,
    HMI_TRACE_BSP_TOUCH_RESET_GPIO = 0x020002,
    HMI_TRACE_BSP_TOUCH_RESET_ASSERT = 0x020003,
    HMI_TRACE_BSP_TOUCH_RESET_RELEASE = 0x020004,
    HMI_TRACE_BSP_TOUCH_RESET_COMPLETE = 0x020005,
    HMI_TRACE_BSP_PANEL_DRIVER_INSTALL = 0x020006,
    HMI_TRACE_BSP_PANEL_INIT = 0x020007,
    HMI_TRACE_BSP_PANEL_READY = 0x020008,
    HMI_TRACE_BSP_TOUCH_I2C_INIT = 0x020009,
    HMI_TRACE_BSP_TOUCH_I2C_READY = 0x02000A,
    HMI_TRACE_BSP_TOUCH_PANEL_IO = 0x02000B,
    HMI_TRACE_BSP_TOUCH_CONTROLLER_INIT = 0x02000C,
    HMI_TRACE_BSP_TOUCH_READY = 0x02000D,
    HMI_TRACE_BSP_BACKLIGHT_ENABLE = 0x02000E,
    HMI_TRACE_GFX_LCD_INIT = 0x030001,
    HMI_TRACE_GFX_LCD_READY = 0x030002,
    HMI_TRACE_GFX_ADAPTER_INIT = 0x030003,
    HMI_TRACE_GFX_ADAPTER_READY = 0x030004,
    HMI_TRACE_GFX_DISPLAY_REGISTER = 0x030005,
    HMI_TRACE_GFX_DISPLAY_READY = 0x030006,
    HMI_TRACE_GFX_TOUCH_REGISTER = 0x030007,
    HMI_TRACE_GFX_ADAPTER_START = 0x030008,
    HMI_TRACE_GFX_ADAPTER_STARTED = 0x030009,
    HMI_TRACE_GFX_LOCK_ACQUIRE = 0x03000A,
    HMI_TRACE_GFX_LOCK_ACQUIRED = 0x03000B,
    HMI_TRACE_GFX_BACKLIGHT_ENABLE = 0x03000C,
    HMI_TRACE_GFX_BACKLIGHT_ENABLED = 0x03000D,
};

typedef void (*hmi_startup_trace_fn)(void *context, uint32_t id);
void hmi_startup_trace_install(hmi_startup_trace_fn sink, void *context);   /* NULL removes the sink */
void hmi_startup_trace(uint32_t id);

#ifdef __cplusplus
}
#endif
#endif
