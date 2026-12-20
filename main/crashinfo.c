#include "crashinfo.h"

#include <stdio.h>
#include <string.h>

#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"

static const char *TAG = "crash";

static const char *reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "power on";
    case ESP_RST_EXT:       return "reset pin";
    case ESP_RST_SW:        return "restart (command)";
    case ESP_RST_PANIC:     return "CRASH (panic)";
    case ESP_RST_INT_WDT:   return "CRASH (interrupt watchdog)";
    case ESP_RST_TASK_WDT:  return "CRASH (task watchdog)";
    case ESP_RST_WDT:       return "CRASH (watchdog)";
    case ESP_RST_BROWNOUT:  return "BROWNOUT (power supply dipped)";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default:                return "other";
    }
}

static void log_puts(const char *s)
{
    char b[200];
    snprintf(b, sizeof(b), "%s", s);
    size_t n = strlen(b);
    if (n && b[n - 1] == '\n') {
        b[n - 1] = '\0';
    }
    ESP_LOGW(TAG, "%s", b);
}

void crashinfo_print(crash_puts_fn puts)
{
    char b[200];
    esp_reset_reason_t r = esp_reset_reason();
    snprintf(b, sizeof(b), "last reset: %s\n", reason_name(r));
    puts(b);
    if (esp_core_dump_image_check() != ESP_OK) {
        puts("no crash record stored\n");
        return;
    }
    static esp_core_dump_summary_t s;
    if (esp_core_dump_get_summary(&s) != ESP_OK) {
        puts("crash record unreadable\n");
        return;
    }
    snprintf(b, sizeof(b), "crash in task \"%.16s\"  PC 0x%08lx  cause %lu  vaddr 0x%08lx  app %.8s\n", s.exc_task,
             (unsigned long)s.exc_pc, (unsigned long)s.ex_info.exc_cause, (unsigned long)s.ex_info.exc_vaddr,
             (const char *)s.app_elf_sha256);
    puts(b);
    int k = snprintf(b, sizeof(b), "Backtrace:");
    for (uint32_t i = 0; i < s.exc_bt_info.depth && i < 16 && k < (int)sizeof(b) - 12; ++i) {
        k += snprintf(b + k, sizeof(b) - (size_t)k, " 0x%08lx", (unsigned long)s.exc_bt_info.bt[i]);
    }
    snprintf(b + k, sizeof(b) - (size_t)k, "%s\n", s.exc_bt_info.corrupted ? " |<-CORRUPTED" : "");
    puts(b);
}

void crashinfo_boot(void)
{
    esp_reset_reason_t r = esp_reset_reason();
    ESP_LOGI(TAG, "reset reason: %s; free heap %u", reason_name(r), (unsigned)esp_get_free_heap_size());
    if (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT) {
        crashinfo_print(log_puts);
    }
}

void crashinfo_clear(void)
{
    esp_core_dump_image_erase();
}
