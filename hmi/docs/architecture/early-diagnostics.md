# Early Logger and Diagnostics Manager (#56)

## Startup and ownership

```mermaid
flowchart TD
    A[Application entry] --> L[Logger]
    L --> D[Diagnostics Manager]
    D --> S[System Manager]
    S --> B[BSP and remaining services]
```

This is application startup only, not ROM or bootloader instrumentation.
Logger owns text output; Diagnostics owns checkpoint and DTC state. Reporting
components may use their narrow public interfaces; neither service depends
on normal BSP initialization, GMR, graphics, communication or configuration.
Diagnostics may use Logger, never the reverse. Storage will be attached only
after early initialization, through an injected persistence interface.

### I-LOGGER (implemented in this increment)

`logger_init` installs a borrowed context, clock and sink into caller-owned
storage, once before task publication. `logger_write` validates level and
nonzero component group, filters below the configured threshold and copies
at most 159 text bytes plus NUL with a truncation flag. A missing/failed clock
is explicitly unknown; zero with a valid clock is a real timestamp.
Input is literal text (not a format string). Sink failures are distinguishable
from invalid input and filtering. The sink and clock must be thread-safe when
shared. There is no allocation, mutex, or queue in the portable core.

The ESP-IDF adapter is initialized at application entry and uses the existing
ESP-IDF logging console and its configured timestamp/level/routing policies.
Its result indicates submission, not delivery or UART connectivity.
Existing ESP_LOG call sites are unchanged. The synchronous sink can block
in the underlying console; this API is restricted to normal task context,
not ISR, panic or cache-disabled contexts. Physical console routing and
behavior with a disconnected monitor remain target checks. Diagnostics
state recording must not depend on successful console output.

### I-DIAG (target contract; incremental)

The existing bounded active error and status API is preserved. The current
singleton is now initialized immediately after Logger. Future additions:
checkpoint(ID), report_dtc(ID, bounded context), clear_dtc(ID), and copied
read-only snapshots of active DTCs, history and checkpoints. A checkpoint
marks progress, not a fault. Clearing a DTC changes active state, not history.
Repeated reports retain first/last occurrence and saturating counts. Unknown
time differs from time zero; events carry boot identity. State uses bounded
RAM; retain the most recent startup checkpoint across supported reset types
with integrity/version checks. Cold boot and unsupported resets must be
distinguished from a valid retained record. Late persistent storage failure
must leave early diagnostics available. Do not write every checkpoint to flash.

## Stable identifier allocation (approved groups)

24-bit identifier, high byte group, low 16 bits local identifier.
Zero is not a valid identifier. Local codes with bit 15 set are DTCs, the rest are checkpoints, so the kind is
derivable from the ID alone. Assign each ID to exactly one checkpoint or
DTC; never recycle it, even after retirement. The existing legacy source/code
pairs are not reinterpreted as new IDs.

| Group | Owner |
| --- | --- |
| 01 | System Manager |
| 02 | BSP |
| 03 | Graphics |
| 04 | GMR |
| 05 | Communication |
| 06 | Configuration |
| 07 | Storage |
| 08 | Application |
| 09 | Diagnostics |
| 0A | Logger |

### Identifier catalog (implemented)

`hmi/firmware/architecture/diagnostic_ids.json` is the version-controlled catalog. Each entry has an immutable
ID (`0x` plus six upper-case hex digits), a unique name, kind (`checkpoint` or `dtc`), owner (must match the
group), status (`ACTIVE` or `RETIRED`), description, a DTC severity (`INFO`, `WARNING`, `ERROR`, `CRITICAL`;
checkpoints have none) and a bounded context schema: at most four named fields of `u8`, `bool`, `u16`, `u32` or
`i32`, at most 12 bytes. Context is typed numbers only, never free text, so it cannot carry installation data.

The `legacy` section maps each existing source/code pair to a DTC ID explicitly; the old values are not
reinterpreted. The validator checks every pair against `diagnostics_manager.h`, so the mapping cannot drift.

`python tools/check_diagnostic_ids.py` validates format, groups, owners, duplicates, kinds, severities, schemas
and the legacy mapping. With `--previous <catalog of main>` it also rejects removing an entry, changing its kind,
name, owner or context, reviving a retired ID and reusing a name under another ID. Retire an entry instead of
deleting it. CI runs both forms. The catalog is not yet consumed by firmware; the migration increment moves producers to these IDs.

### Checkpoint/DTC core (implemented, host-tested, not yet wired)

`diagnostic_core.h/.c` in the diagnostics component: plain C, caller-owned bounded storage (64-event ring, 16 DTC
slots, 12-byte numeric context), no heap, no I/O, and no include of Logger, console, GMR, GUI, storage or BSP, so it
works before any other service and does not depend on successful console output. A checkpoint is progress and enters
the event ring; a DTC is deduplicated by ID with a saturating count, first/last occurrence stamps (boot identity plus
time) and the last context. `clear_dtc` changes active state only; history keeps cleared entries. Time before a clock
exists is explicitly unknown, distinct from zero. A full ring overwrites the oldest event and counts it; a full DTC
table drops new IDs and counts them; known IDs keep updating. An optional notify observer is best effort: its
failure is counted and never alters state. Optional lock/unlock hooks serialize callers; there is no ISR or panic
support.

The retained startup breadcrumb (`hmi_dcore_retained_t`, placed by the integrator in memory that survives the
supported warm resets) holds boot identity, the last checkpoint and a count under a magic/version/checksum. It is
rewritten in RAM on every checkpoint, never flash. At init the previous run is classified as `NONE` (power-on: nothing
retained by design, garbage ignored), `VALID`, `CORRUPT` (warm reset, bad record) or `UNSUPPORTED` (no region or a
reset type that does not preserve it); boot identity continues from a valid record, otherwise restarts at 1. Which
ESP reset reasons map to which category, and which RAM section survives, is target work for the migration increment
and must be verified on hardware.

### Startup migration, part 1: app_main and System Manager (implemented)

`app_main` now runs Logger, then the existing Diagnostics singleton, then `diagnostic_core_early_init()` (the ESP
adapter), records `APP_ENTRY`, logs a one-line view of the previous run (state, reset category, boot id, last
checkpoint) and starts System Manager. System Manager records `SYS_STARTUP_BEGIN`, `SYS_GRAPHICS_START` and
`SYS_STARTUP_COMPLETE`. Every existing legacy fault report is mirrored into the core through
`hmi_dcore_legacy_id()`; the legacy report stays the source of the System health view, which is unchanged. The
graphics, communication and configuration boot failures carry their status code as the catalog's `i32` context.
Source-lost and directory-layout transitions set and clear the corresponding DTCs. A unit test ties every producer
pair and its context to the catalog and keeps `diagnostic_ids.h` identical to it.

The ESP adapter keeps the retained record in RTC no-init memory and maps only power-on, software, panic, watchdog and
brownout resets; every other reset reason (external pin, deep sleep, USB, unknown) is classified UNSUPPORTED and the
previous run is not trusted. Whether RTC memory really survives each mapped reset, and that the first boot after
flashing is classified sensibly, are target checks that have not been run. BSP and Graphics internal traces move in
the next increment, behind an injected sink so they do not depend on Diagnostics directly.

### Startup migration, part 2: BSP and Graphics traces (implemented)

`hmi_startup_trace.h` (BSP public header) is a neutral progress hook: `hmi_startup_trace(id)` calls an installed sink
and does nothing without one. It knows nothing about Diagnostics, Logger or storage, so the BSP never depends on a
service that may itself need the BSP (diagnostic persistence will later use BSP storage). System Manager installs a
sink that records each step as a checkpoint before graphics starts. Each step is traced immediately before it runs,
so after a hang or reset the last retained checkpoint names the step that did not finish.

The BSP traces the panel driver, panel init, touch I2C, the touch reset sequence (including the point where USB
routing may change), the GT911 controller and the backlight (group 02, 14 steps). Graphics traces the LCD/touch
request, adapter init, display and touch registration, adapter task start, the startup lock and the backlight
(group 03, 13 steps). System Manager adds `SYS_UI_CREATE_BEGIN/DONE`. The existing ESP_LOG lines are unchanged. A
unit test keeps the trace header identical to the catalog and every trace used at a call site. The event ring is now
64 entries so a normal boot fits. Whether the traced sequence matches what the board does (and whether it helps with
#54) is a hardware observation that has not been made.

## Verification boundary

Portable logger tests exercise record validation, filtering, timestamp
validity, text boundaries, literal format characters and sink failure.
Host coverage is not target console or reset-retention coverage. The
remaining checkpoint, DTC, persistent storage and GUI functionality is
tracked in #56; this increment does not diagnose any specific hardware fault.
