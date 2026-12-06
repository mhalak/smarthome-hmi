#include "hmi_startup_trace.h"

#include <stddef.h>

static hmi_startup_trace_fn sink_fn;
static void *sink_context;

void hmi_startup_trace_install(hmi_startup_trace_fn sink, void *context)
{
    sink_fn = sink;
    sink_context = sink ? context : NULL;
}

void hmi_startup_trace(uint32_t id)
{
    if (sink_fn) sink_fn(sink_context, id);
}
