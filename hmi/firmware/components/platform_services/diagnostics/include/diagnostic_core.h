#ifndef HMI_DIAGNOSTIC_CORE_H
#define HMI_DIAGNOSTIC_CORE_H
/* Portable early checkpoint/DTC core (#56). Plain C, no heap, no I/O, no dependency on Logger, console, GMR, GUI,
 * storage or the normal BSP. Storage is caller-owned and bounded; the core is usable before any other service.
 *
 * Identifiers: 24-bit, high byte = component group 0x01..0x0A, low 16 bits = local code, nonzero. Local codes with
 * bit 15 set are DTCs, the rest are checkpoints; the catalog (diagnostic_ids.json) assigns meaning. A checkpoint
 * marks progress, not a fault. Clearing a DTC changes its active state, never its history.
 *
 * Time: a missing or failing clock is "unknown", distinct from a real time of zero.
 * Concurrency: the core is not internally synchronized. Either one writer, or inject lock/unlock hooks (called
 * around every operation, balanced; the notify hook runs under the lock and must not call back). Never call from
 * ISR or panic context. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { HMI_DCORE_CONTEXT_CAP = 12, HMI_DCORE_EVENTS = 64, HMI_DCORE_DTCS = 16 };
typedef enum {
    HMI_DCORE_OK = 0, HMI_DCORE_BAD_ARGUMENT, HMI_DCORE_BAD_ID, HMI_DCORE_NOT_FOUND, HMI_DCORE_CAPACITY
} hmi_dcore_result_t;
typedef enum { HMI_DCORE_CHECKPOINT = 1, HMI_DCORE_DTC } hmi_dcore_kind_t;
typedef enum {
    HMI_DCORE_RESET_POWER_ON = 1, HMI_DCORE_RESET_SOFTWARE, HMI_DCORE_RESET_WATCHDOG, HMI_DCORE_RESET_PANIC,
    HMI_DCORE_RESET_BROWNOUT, HMI_DCORE_RESET_UNSUPPORTED
} hmi_dcore_reset_t;
typedef enum {
    HMI_DCORE_PREVIOUS_NONE = 0,     /* cold boot: nothing was retained by design */
    HMI_DCORE_PREVIOUS_VALID,        /* the previous run's last checkpoint is trustworthy */
    HMI_DCORE_PREVIOUS_CORRUPT,      /* a warm reset, but magic, version or checksum is wrong */
    HMI_DCORE_PREVIOUS_UNSUPPORTED   /* no retained region, or a reset type that does not preserve it */
} hmi_dcore_previous_state_t;

/* Lives in memory that survives the supported warm resets. Written on every checkpoint (RAM only). */
typedef struct {
    uint32_t magic, version, boot_id, last_checkpoint, checkpoint_count, checksum;
} hmi_dcore_retained_t;

typedef struct { bool time_known; uint64_t time_ms; uint32_t boot_id; } hmi_dcore_stamp_t;
typedef struct {
    uint32_t id, seq;
    hmi_dcore_kind_t kind;
    hmi_dcore_stamp_t at;
    uint8_t context_length, context[HMI_DCORE_CONTEXT_CAP];
} hmi_dcore_event_t;
typedef struct {
    uint32_t id;
    bool active;
    uint32_t count;                          /* saturating */
    hmi_dcore_stamp_t first, last;
    uint8_t context_length, context[HMI_DCORE_CONTEXT_CAP];   /* of the last occurrence */
} hmi_dcore_dtc_t;
typedef struct {
    hmi_dcore_previous_state_t state;
    hmi_dcore_reset_t reset;
    uint32_t boot_id, last_checkpoint, checkpoint_count;   /* of the previous run; valid only if state == VALID */
} hmi_dcore_previous_t;
typedef struct {
    uint32_t boot_id, overwritten_events, dropped_dtcs, notify_failures;
} hmi_dcore_status_t;

typedef bool (*hmi_dcore_clock_t)(void *context, uint64_t *ms);
typedef void (*hmi_dcore_lock_t)(void *context);
typedef bool (*hmi_dcore_notify_t)(void *context, const hmi_dcore_event_t *event);
typedef struct {
    hmi_dcore_clock_t clock;       /* optional; NULL = time always unknown */
    hmi_dcore_lock_t lock, unlock; /* optional pair; both or neither */
    hmi_dcore_notify_t notify;     /* optional best-effort observer; failure never changes diagnostics state */
    void *context;
    hmi_dcore_retained_t *retained;/* optional; NULL = no breadcrumb */
    hmi_dcore_reset_t reset;
} hmi_dcore_config_t;

typedef struct {
    hmi_dcore_config_t config;
    bool ready;
    uint32_t boot_id, seq;
    hmi_dcore_previous_t previous;
    hmi_dcore_event_t events[HMI_DCORE_EVENTS];
    size_t event_head, event_count;
    hmi_dcore_dtc_t dtcs[HMI_DCORE_DTCS];
    size_t dtc_count;
    hmi_dcore_status_t status;
} hmi_dcore_t;

bool hmi_dcore_id_valid(uint32_t id);
hmi_dcore_kind_t hmi_dcore_id_kind(uint32_t id);   /* meaningful only for a valid id */

/* Caller-owned storage; initialize once before sharing. Reads the retained record (when the reset type preserves
 * it), derives the previous-run view, then starts a fresh record for this boot. */
hmi_dcore_result_t hmi_dcore_init(hmi_dcore_t *core, const hmi_dcore_config_t *config);
hmi_dcore_result_t hmi_dcore_checkpoint(hmi_dcore_t *core, uint32_t id);
hmi_dcore_result_t hmi_dcore_report_dtc(hmi_dcore_t *core, uint32_t id, const void *context, size_t length);
hmi_dcore_result_t hmi_dcore_clear_dtc(hmi_dcore_t *core, uint32_t id);   /* NOT_FOUND if unknown or not active */

/* Copied, read-only snapshots. When `cap` is too small nothing is written, `written` is the required count and the
 * result is CAPACITY. Events are oldest first; history is in first-occurrence order and includes cleared DTCs. */
hmi_dcore_result_t hmi_dcore_query_active(hmi_dcore_t *core, hmi_dcore_dtc_t *out, size_t cap, size_t *written);
hmi_dcore_result_t hmi_dcore_query_history(hmi_dcore_t *core, hmi_dcore_dtc_t *out, size_t cap, size_t *written);
hmi_dcore_result_t hmi_dcore_query_events(hmi_dcore_t *core, hmi_dcore_event_t *out, size_t cap, size_t *written);
hmi_dcore_result_t hmi_dcore_previous(hmi_dcore_t *core, hmi_dcore_previous_t *out);
hmi_dcore_result_t hmi_dcore_status(hmi_dcore_t *core, hmi_dcore_status_t *out);

#ifdef __cplusplus
}
#endif
#endif
