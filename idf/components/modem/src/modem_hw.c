#include "modem/modem_hw.h"

#include <time.h>

#include "core/board.h"
#include "core/config.h"
#include "core/log.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* 指示灯是否被强制熄灭：由「总开关」和「夜间时段」共同决定 */
static volatile bool s_led_force_off;
/* led_set 最近一次「期望」的亮灭，用于夜间时段结束后恢复状态 */
static bool s_led_desired;

static void apply_output(void)
{
    bool on = s_led_force_off ? false : s_led_desired;
    gpio_set_level(BOARD_LED_GPIO, on ? BOARD_LED_ON : BOARD_LED_OFF);
}

void led_set(bool on)
{
    s_led_desired = on;
    apply_output();
}

void led_blink(uint32_t gap_ms)
{
    led_set(true);
    vTaskDelay(pdMS_TO_TICKS(50));
    led_set(false);
    vTaskDelay(pdMS_TO_TICKS(gap_ms));
}

void led_apply_config(void)
{
    app_config_t *cfg = config_lock();
    bool enabled = cfg->led_enabled;
    bool night_en = cfg->led_night_en;
    uint16_t off_min = cfg->led_night_off;
    uint16_t on_min = cfg->led_night_on;
    config_unlock();

    bool force_off = !enabled;
    if (!force_off && night_en) {
        time_t now = time(NULL);
        /* 时间还没同步（NTP 前是 1970）不做时段判断，避免误关 */
        if (now >= 1600000000) {
            struct tm tmv;
            if (localtime_r(&now, &tmv)) {
                int cur = tmv.tm_hour * 60 + tmv.tm_min;
                bool in_window;
                if (off_min == on_min) {
                    in_window = false;
                } else if (off_min < on_min) {
                    /* 例如 08:00-22:00 这种当天内不跨午夜 */
                    in_window = (cur >= (int)off_min && cur < (int)on_min);
                } else {
                    /* 例如 22:00-07:00 跨午夜 */
                    in_window = (cur >= (int)off_min || cur < (int)on_min);
                }
                if (in_window) {
                    force_off = true;
                }
            }
        }
    }

    if (force_off != s_led_force_off) {
        s_led_force_off = force_off;
        apply_output();
        log_line(force_off ? "指示灯已熄灭" : "指示灯已恢复");
    } else if (force_off) {
        apply_output(); /* 兜底：保证熄灭 */
    }
}

static void led_poll_task(void *arg)
{
    (void)arg;
    while (1) {
        led_apply_config();
        vTaskDelay(pdMS_TO_TICKS(20000));
    }
}

void modem_hw_init(void)
{
    gpio_config_t en = {
        .pin_bit_mask = 1ULL << BOARD_MODEM_EN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&en);

    gpio_config_t led = {
        .pin_bit_mask = 1ULL << BOARD_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&led);
    led_set(false);

    /* 每 20 秒按配置复核一次（夜间时段切换 / 总开关变化） */
    if (xTaskCreate(led_poll_task, "led", 4096, NULL, 1, NULL) != pdPASS) {
        log_line("指示灯轮询任务创建失败");
    }
}

void modem_power_off(void)
{
    gpio_set_level(BOARD_MODEM_EN_GPIO, BOARD_MODEM_EN_OFF);
}

void modem_power_on(void)
{
    gpio_set_level(BOARD_MODEM_EN_GPIO, BOARD_MODEM_EN_ON);
}

void modem_power_cycle(void)
{
    log_line("EN 拉低：关闭模组");
    modem_power_off();
    vTaskDelay(pdMS_TO_TICKS(1200));
    log_line("EN 拉高：开启模组，等待启动完成");
    modem_power_on();
    vTaskDelay(pdMS_TO_TICKS(6000));
}
