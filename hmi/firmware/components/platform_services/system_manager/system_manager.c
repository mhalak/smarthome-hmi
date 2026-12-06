#include "system_manager.h"
#include "product_ui.h"

#include "comm_service.h"
#include "communication_gmr.h"
#include "gmr_data.h"
#include "hmi_time_port.h"
#include "sdkconfig.h"
#if CONFIG_HMI_DEVELOPMENT_SIMULATOR
#include "hmi_climate_bench.h"
#include "hmi_storage_port.h"
static hmi_gmr_config_t *bench_config;
#endif
#if CONFIG_HMI_MANIFEST_TEST_MODE
#include "test_manifest_owner.h"
#include "hmi_storage_port.h"
static test_manifest_owner_t manifest_owner;
/* Explicit, bounded test-only address range; never seed production data. */
static bool boot_manifest(void *ctx,gmr_t *registry,uint16_t static_handles,
    const comm_span_t *spans,size_t count,uint64_t *revision)
{
    if(CONFIG_HMI_MANIFEST_TEST_BASE<0)return false;
    const gmr_ledger_config_t range={static_handles+1,32,
        (uint16_t)CONFIG_HMI_MANIFEST_TEST_BASE,GMR_LEDGER_TEXT_WORDS};
    const hmi_record_store_t store={hmi_storage_nvs(),"hmi_hwtest","climate_v1",4096};
    test_manifest_owner_t *owner=ctx;
    if(!test_manifest_owner_boot(owner,registry,static_handles,&range,spans,count,&store))
        return false;
    *revision=hmi_gmr_config_revision(owner->config);
    return true;
}
static int apply_manifest(void *ctx,uint64_t revision,const uint8_t *data,size_t length)
{
    const hmi_gmr_config_status_t result=test_manifest_owner_apply(ctx,revision,data,length);
    return result==HMI_GMR_CONFIG_OK || result==HMI_GMR_CONFIG_UNCHANGED ? 0 : (int)result;
}
#endif
#include "esp_check.h"
#include "esp_log.h"
#include "graphics_port.h"
#include "hmi_startup_trace.h"
#include "hmi_board_pins.h"
#include "diagnostics_manager.h"
#include "diagnostic_core_esp.h"
#include "diagnostic_ids.h"
#include "diagnostic_legacy.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

static bool monotonic_ms(uint64_t *out)
{
    hmi_time_sample_t sample;
    if(!out||!hmi_time_read(hmi_time_esp(),false,&sample))return false;
    *out=sample.monotonic_ms;
    return true;
}

static hmi_diag_status_t status;
static hmi_diagnostics_t *diag;
static hmi_dcore_t *core;
/* BSP and Graphics report progress through the neutral trace hook; each step becomes a checkpoint. */
static void trace_to_core(void *context,uint32_t id)
{
    (void)context;
    (void)hmi_dcore_checkpoint(core,id);
}
/* Mirror a legacy report into the stable-ID core; the legacy report stays the source for the health view. */
static void fault_detail(hmi_diag_source_t source,uint32_t code,hmi_diag_severity_t severity,const int32_t *detail)
{
    uint64_t now;
    if(monotonic_ms(&now))(void)diagnostics_report(diag,source,code,severity,now);
    const uint32_t id=hmi_dcore_legacy_id(source,code);
    if(id)(void)hmi_dcore_report_dtc(core,id,detail,detail?sizeof *detail:0);
}
static void fault(hmi_diag_source_t source,uint32_t code,hmi_diag_severity_t severity)
{
    fault_detail(source,code,severity,NULL);
}
static void observe_fault(bool active,bool *previous,uint32_t code)
{
    if(active==*previous)return;
    if(active)fault(HMI_DIAG_COMMUNICATION,code,HMI_DIAG_WARNING);
    else{
        (void)diagnostics_clear(diag,HMI_DIAG_COMMUNICATION,code);
        const uint32_t id=hmi_dcore_legacy_id(HMI_DIAG_COMMUNICATION,code);
        if(id)(void)hmi_dcore_clear_dtc(core,id);
    }
    *previous=active;
}
static void publish_status(void)
{
    static bool lost,layout_fault;
    status.uptime_known=monotonic_ms(&status.uptime_ms);
    status.heap_known=true;
    status.heap_free_bytes=esp_get_free_heap_size();
    status.heap_min_bytes=esp_get_minimum_free_heap_size();
    if(comm_service_running()){
        comm_diagnostics_t counters;
        comm_live_data_t live;
        comm_service_diagnostics(&counters);
        comm_service_snapshot(&live);
        status.comm_known=true;
        status.transport=counters.transport==COMM_TRANSPORT_MQTT?HMI_DIAG_MQTT:HMI_DIAG_RTU;
        status.source=live.source==COMM_SOURCE_ALIVE?HMI_DIAG_SOURCE_ALIVE:
            live.source==COMM_SOURCE_LOST?HMI_DIAG_SOURCE_LOST:HMI_DIAG_SOURCE_NO_DATA;
        status.updates_accepted=counters.updates_accepted;status.updates_rejected=counters.updates_rejected;
        status.heartbeats=counters.heartbeats;status.rtu_crc_errors=counters.rtu_crc_errors;
        status.mqtt_bad_payload=counters.mqtt_bad_payload;status.gmr_write_failures=counters.gmr_write_failures;
        const bool source_lost=live.source==COMM_SOURCE_LOST;
        const bool layout=counters.rtu_directory_layout_fault!=0;
        observe_fault(source_lost,&lost,HMI_DIAG_ERR_SOURCE_LOST);
        observe_fault(layout,&layout_fault,HMI_DIAG_ERR_DIRECTORY_LAYOUT);
        status.communication=(source_lost||layout)?HMI_COMPONENT_DEGRADED:
            live.source==COMM_SOURCE_ALIVE?HMI_COMPONENT_READY:HMI_COMPONENT_STARTING;
    }
    if(status.graphics==HMI_COMPONENT_READY){
        const bool degraded=status.registry==HMI_COMPONENT_FAILED||
            status.configuration==HMI_COMPONENT_FAILED||status.communication==HMI_COMPONENT_FAILED||
            status.communication==HMI_COMPONENT_DEGRADED;
        status.system=degraded?HMI_COMPONENT_DEGRADED:HMI_COMPONENT_READY;
    }
    (void)diagnostics_publish_status(diag,&status);
}
static void diagnostics_task(void *context)
{
    (void)context;
    for(;;){
        vTaskDelay(pdMS_TO_TICKS(1000));
        publish_status();
    }
}
static bool create_ui(void *context)
{
    (void)context;
    (void)hmi_dcore_checkpoint(core,HMI_DID_SYS_UI_CREATE_BEGIN);
    ESP_LOGI("hmi","Create product UI");
#if CONFIG_HMI_DEVELOPMENT_SIMULATOR
    const bool created=product_ui_create(monotonic_ms,bench_config);
#elif CONFIG_HMI_MANIFEST_TEST_MODE
    const bool created=product_ui_create(monotonic_ms,manifest_owner.config);
#else
    const bool created=product_ui_create(monotonic_ms,NULL);
#endif
    if(created)(void)hmi_dcore_checkpoint(core,HMI_DID_SYS_UI_CREATE_DONE);
    if(created)ESP_LOGI("hmi","Product UI created");
    else ESP_LOGE("hmi","Product UI creation failed");
    return created;
}
void system_manager_start(void)
{
    ESP_LOGI("hmi","System startup: reset reason=%d (esp_reset_reason_t)",(int)esp_reset_reason());
    diag=diagnostics_global();
    core=diagnostic_core_global();
    (void)hmi_dcore_checkpoint(core,HMI_DID_SYS_STARTUP_BEGIN);
    hmi_startup_trace_install(trace_to_core,NULL);
    status.system=HMI_COMPONENT_STARTING;
    status.registry=HMI_COMPONENT_STARTING;status.configuration=HMI_COMPONENT_STARTING;
    status.graphics=HMI_COMPONENT_STARTING;status.communication=HMI_COMPONENT_STARTING;
    const esp_app_desc_t *app=esp_app_get_description();
    if(app)snprintf(status.version,sizeof status.version,"%.*s",(int)sizeof status.version-1,app->version);
    publish_status();
#if CONFIG_HMI_DEVELOPMENT_SIMULATOR
    /* Separate bench-only namespace and synthetic range. Never load these
     * records into production or enable real communication. */
    if(product_ui_prepare_bench()){
        status.registry=HMI_COMPONENT_READY;
        const hmi_record_store_t store={hmi_storage_nvs(),"hmi_bench","climate_v1",4096};
        const hmi_gmr_config_status_t boot=hmi_climate_bench_boot(gmr_global(),&store,&bench_config);
        status.configuration=boot==HMI_GMR_CONFIG_OK?HMI_COMPONENT_READY:HMI_COMPONENT_FAILED;
        if(boot!=HMI_GMR_CONFIG_OK){
            fault_detail(HMI_DIAG_CONFIGURATION,HMI_DIAG_ERR_BOOT,HMI_DIAG_ERROR,&(const int32_t){(int32_t)boot});
            ESP_LOGW("hmi","Bench climate configuration unavailable: %d",(int)boot);
        }
    }else{
        status.registry=HMI_COMPONENT_FAILED;status.configuration=HMI_COMPONENT_DISABLED;
        fault(HMI_DIAG_REGISTRY,HMI_DIAG_ERR_BOOT,HMI_DIAG_ERROR);
        ESP_LOGW("hmi","Bench telemetry registration failed");
    }
#else
    /* Register canonical production telemetry even if transport is disabled.
     * The shared bridge bootstrap remains the single descriptor definition.
     * No topics, addresses or transport permission are commissioned here. */
    const bool energy_registered=comm_gmr_bootstrap_energy(gmr_global())==GMR_OK;
    status.configuration=HMI_COMPONENT_DISABLED; /* dynamic production config not commissioned */
    status.registry=energy_registered?HMI_COMPONENT_READY:HMI_COMPONENT_FAILED;
    if(!energy_registered){
        fault(HMI_DIAG_REGISTRY,HMI_DIAG_ERR_BOOT,HMI_DIAG_ERROR);
        ESP_LOGW("hmi","Energy registry bootstrap failed");
    }
#if CONFIG_HMI_MANIFEST_TEST_MODE
    if(energy_registered){
        const comm_manifest_owner_t hooks={&manifest_owner,boot_manifest,apply_manifest};
        const comm_error_t prepared=comm_service_prepare_manifest(&hooks);
        status.configuration=prepared==COMM_OK?HMI_COMPONENT_READY:HMI_COMPONENT_FAILED;
        if(prepared!=COMM_OK){
            fault_detail(HMI_DIAG_CONFIGURATION,HMI_DIAG_ERR_BOOT,HMI_DIAG_ERROR,&(const int32_t){(int32_t)prepared});
            ESP_LOGW("hmi","Isolated manifest owner not ready: %s",comm_error_name(prepared));
        }
    }
#endif
#endif
    ESP_LOGI("hmi","Start graphics: free heap=%lu, minimum free heap=%lu",
        (unsigned long)esp_get_free_heap_size(),(unsigned long)esp_get_minimum_free_heap_size());
    (void)hmi_dcore_checkpoint(core,HMI_DID_SYS_GRAPHICS_START);
    const graphics_status_t graphics=graphics_start(create_ui,NULL);
    status.graphics=graphics==GRAPHICS_READY?HMI_COMPONENT_READY:HMI_COMPONENT_FAILED;
    if(graphics!=GRAPHICS_READY){
        status.system=HMI_COMPONENT_FAILED;
        fault_detail(HMI_DIAG_GRAPHICS,HMI_DIAG_ERR_BOOT,HMI_DIAG_CRITICAL,&(const int32_t){(int32_t)graphics});
        publish_status();
        ESP_LOGE("hmi","Graphics startup failed: %d",(int)graphics);
    }
    ESP_ERROR_CHECK(graphics==GRAPHICS_READY?ESP_OK:ESP_FAIL);
    ESP_LOGI("hmi","Graphics startup complete");

#if CONFIG_HMI_DEVELOPMENT_SIMULATOR
    /* Bench firmware owns its registry through the simulator only. It never
     * starts real communication, even if a stale NVS configuration enables it. */
    status.communication=HMI_COMPONENT_DISABLED;
    ESP_LOGI("hmi","Development simulator; real communication disabled");
#else
    if(energy_registered){
    size_t reserved_count=0;
    const int *reserved_gpios=hmi_board_reserved_gpios(&reserved_count);
    /* Telemetry input is optional: a refusal to start never affects the display. */
    const comm_error_t comm = comm_service_start(reserved_gpios,reserved_count);
    status.communication=comm==COMM_OK?HMI_COMPONENT_STARTING:
        comm==COMM_ERR_DISABLED?HMI_COMPONENT_DISABLED:HMI_COMPONENT_FAILED;
    if(comm!=COMM_OK&&comm!=COMM_ERR_DISABLED){
        fault_detail(HMI_DIAG_COMMUNICATION,HMI_DIAG_ERR_BOOT,HMI_DIAG_ERROR,&(const int32_t){(int32_t)comm});
        ESP_LOGW("hmi","communication service not started: %s",comm_error_name(comm));
    }
    }else status.communication=HMI_COMPONENT_DISABLED;
#endif
    publish_status();
    if(xTaskCreate(diagnostics_task,"hmi_diag",4096,NULL,tskIDLE_PRIORITY+1,NULL)!=pdPASS){
        fault(HMI_DIAG_SYSTEM,HMI_DIAG_ERR_TASK,HMI_DIAG_ERROR);
        status.system=HMI_COMPONENT_DEGRADED;
        (void)diagnostics_publish_status(diag,&status);
        ESP_LOGW("hmi","Diagnostics task unavailable; initial snapshot only");
    }
    (void)hmi_dcore_checkpoint(core,HMI_DID_SYS_STARTUP_COMPLETE);
}
