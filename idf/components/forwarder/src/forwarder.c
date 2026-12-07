#include "forwarder/forwarder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/config.h"
#include "core/log.h"
#include "core/util.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "modem/modem_hw.h"
#include "modem/modem.h"
#include "modem/sms_assembler.h"
#include "notify/notify.h"

#define FWD_QUEUE_DEPTH 4
#define FWD_TEXT_MAX 1600
#define FWD_SENDER_MAX 40
#define FWD_TIME_MAX 32

typedef struct {
    char sender[FWD_SENDER_MAX];
    char timestamp[FWD_TIME_MAX];
    char text[FWD_TEXT_MAX];
} sms_event_t;

static QueueHandle_t s_queue;

/** 解析 "22:00-07:00" 形式的夜间关灯时段。 */
static bool parse_led_night(const char *val, uint16_t *off, uint16_t *on)
{
    int h1, m1, h2, m2;
    if (sscanf(val, "%d:%d-%d:%d", &h1, &m1, &h2, &m2) != 4) {
        return false;
    }
    if (h1 < 0 || h1 > 23 || m1 < 0 || m1 > 59 || h2 < 0 || h2 > 23 || m2 < 0 || m2 > 59) {
        return false;
    }
    *off = (uint16_t)(h1 * 60 + m1);
    *on = (uint16_t)(h2 * 60 + m2);
    return true;
}

static void handle_admin_command(const char *sender, const char *text)
{
    (void)sender;
    char cmd[FWD_TEXT_MAX];
    snprintf(cmd, sizeof(cmd), "%s", text);
    util_trim(cmd);
    log_line("处理管理员命令: %s", cmd);

    if (util_starts_with(cmd, "SMS:")) {
        char *first = strchr(cmd, ':');
        char *second = first ? strchr(first + 1, ':') : NULL;
        if (!second) {
            log_line("SMS 命令格式错误，应为 SMS:号码:内容");
            notify_email("命令执行失败", "SMS 命令格式错误，正确格式: SMS:号码:内容");
            return;
        }
        *second = '\0';
        char *phone = first + 1;
        char *content = second + 1;
        util_trim(phone);
        util_trim(content);

        if (!phone[0] || !content[0]) {
            log_line("SMS 命令参数为空");
            notify_email("命令执行失败", "号码或内容为空");
            return;
        }

        log_line("目标号码: %s", phone);
        log_line("短信内容: %s", content);
        bool ok = modem_send_sms(phone, content, 30000);

        char body[768];
        snprintf(body, sizeof(body),
                 "管理员命令执行结果:\n命令: %.160s\n目标号码: %.32s\n短信内容: %.400s\n执行结果: %s",
                 cmd, phone, content, ok ? "成功" : "失败");
        notify_email(ok ? "短信发送成功" : "短信发送失败", body);
        return;
    }

    if (util_equals_ci(cmd, "RESETPASS")) {
        app_config_t *cfg = config_lock();
        snprintf(cfg->web_user, sizeof(cfg->web_user), "%s", DEFAULT_WEB_USER);
        snprintf(cfg->web_pass, sizeof(cfg->web_pass), "%s", DEFAULT_WEB_PASS);
        config_save_locked();
        config_unlock();

        log_line("执行 RESETPASS 命令：后台账号已重置为 %s，密码已重置为默认值", DEFAULT_WEB_USER);
        char body[384];
        int n = snprintf(body, sizeof(body),
                         "收到管理员短信，后台登录账号与密码已恢复默认：\n账号: %s\n密码: %s\n",
                         DEFAULT_WEB_USER, DEFAULT_WEB_PASS);
        char ip[16] = {0};
        if (n > 0 && (size_t)n < sizeof(body) && config_state_get_last_ip(ip, sizeof(ip))) {
            n += snprintf(body + n, sizeof(body) - (size_t)n, "设备地址: http://%s/\n", ip);
        }
        if (n > 0 && (size_t)n < sizeof(body)) {
            snprintf(body + n, sizeof(body) - (size_t)n, "请登录后立即修改密码。");
        }
        notify_system("后台密码已重置", body);
        notify_drain(15000);
        return;
    }

    if (util_equals_ci(cmd, "RESET")) {
        log_line("执行 RESET 命令，重启模组与整机");
        notify_email("重启命令已执行", "收到 RESET 命令，设备即将重启...");
        notify_drain(15000);
        modem_hard_reset(60000);
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }

    if (util_equals_ci(cmd, "CALLON")) {
        app_config_t *cfg = config_lock();
        cfg->call_notify = true;
        config_save_locked();
        config_unlock();
        log_line("已开启来电提醒");
        notify_system("来电提醒已开启", "收到 CALLON 命令，来电提醒已开启。");
        notify_drain(15000);
        return;
    }

    if (util_equals_ci(cmd, "CALLOFF")) {
        app_config_t *cfg = config_lock();
        cfg->call_notify = false;
        config_save_locked();
        config_unlock();
        log_line("已关闭来电提醒");
        notify_system("来电提醒已关闭", "收到 CALLOFF 命令，来电提醒已关闭。");
        notify_drain(15000);
        return;
    }

    if (util_equals_ci(cmd, "LEDON")) {
        app_config_t *cfg = config_lock();
        cfg->led_enabled = true;
        config_save_locked();
        config_unlock();
        led_apply_config();
        log_line("指示灯已开启");
        notify_system("指示灯已开启", "收到 LEDON 命令，指示灯已开启。");
        notify_drain(15000);
        return;
    }

    if (util_equals_ci(cmd, "LEDOFF")) {
        app_config_t *cfg = config_lock();
        cfg->led_enabled = false;
        config_save_locked();
        config_unlock();
        led_apply_config();
        log_line("指示灯已关闭");
        notify_system("指示灯已关闭", "收到 LEDOFF 命令，指示灯已关闭。");
        notify_drain(15000);
        return;
    }

    if (util_starts_with(cmd, "LEDNIGHT:") || util_starts_with(cmd, "lednight:")) {
        char v[32];
        snprintf(v, sizeof(v), "%s", cmd + 9);
        util_trim(v);
        app_config_t *cfg = config_lock();
        if (util_equals_ci(v, "OFF") || strcmp(v, "0") == 0) {
            cfg->led_night_en = false;
            config_save_locked();
            config_unlock();
            led_apply_config();
            log_line("夜间自动关灯已关闭");
            notify_system("夜间关灯已关闭", "收到 LEDNIGHT:OFF 命令，夜间自动关灯已关闭。");
        } else {
            uint16_t off, on;
            if (parse_led_night(v, &off, &on)) {
                cfg->led_night_en = true;
                cfg->led_night_off = off;
                cfg->led_night_on = on;
                config_save_locked();
                config_unlock();
                led_apply_config();
                char body[64];
                snprintf(body, sizeof(body), "夜间自动关灯已设置：%02u:%02u 关，%02u:%02u 开。",
                         (unsigned)(off / 60), (unsigned)(off % 60),
                         (unsigned)(on / 60), (unsigned)(on % 60));
                log_line("%s", body);
                notify_system("夜间关灯已设置", body);
            } else {
                config_unlock();
                log_line("LEDNIGHT 参数格式错误，应为 LEDNIGHT:22:00-07:00 或 LEDNIGHT:OFF");
                notify_email("命令执行失败",
                             "LEDNIGHT 格式错误，正确格式: LEDNIGHT:22:00-07:00 或 LEDNIGHT:OFF");
                return;
            }
        }
        notify_drain(15000);
        return;
    }

    log_line("未知命令: %s", cmd);
}

static void forwarder_task(void *arg)
{
    (void)arg;
    sms_event_t *ev = malloc(sizeof(sms_event_t));
    if (!ev) {
        vTaskDelete(NULL);
        return;
    }

    while (1) {
        if (xQueueReceive(s_queue, ev, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        log_line("=== 处理短信 ===");
        log_line("发送者: %s", ev->sender);
        log_line("时间戳: %s", ev->timestamp);
        log_line("内容: %s", ev->text);
        log_line("===============");

        if (config_sender_blocked(ev->sender)) {
            log_line("发送者在号码黑名单中，忽略该短信");
            continue;
        }

        if (config_sender_is_admin(ev->sender)) {
            char trimmed[FWD_TEXT_MAX];
            snprintf(trimmed, sizeof(trimmed), "%s", ev->text);
            util_trim(trimmed);
            if (util_starts_with(trimmed, "SMS:") || util_equals_ci(trimmed, "RESET") ||
                util_equals_ci(trimmed, "RESETPASS") || util_equals_ci(trimmed, "CALLON") ||
                util_equals_ci(trimmed, "CALLOFF") || util_equals_ci(trimmed, "LEDON") ||
                util_equals_ci(trimmed, "LEDOFF") || util_starts_with(trimmed, "LEDNIGHT:") ||
                util_starts_with(trimmed, "lednight:")) {
                handle_admin_command(ev->sender, ev->text);
                continue;
            }
        }

        notify_sms(ev->sender, ev->text, ev->timestamp);
    }
}

static void on_sms_complete(const char *sender, const char *text, const char *timestamp)
{
    if (!s_queue) {
        return;
    }
    sms_event_t ev = {0};
    snprintf(ev.sender, sizeof(ev.sender), "%s", sender);
    snprintf(ev.timestamp, sizeof(ev.timestamp), "%s", timestamp);
    snprintf(ev.text, sizeof(ev.text), "%s", text);
    if (xQueueSend(s_queue, &ev, pdMS_TO_TICKS(1000)) != pdTRUE) {
        log_line("转发队列已满，丢弃短信");
    }
}

static void on_call_event(const char *number)
{
    app_config_t *cfg = config_lock();
    bool enabled = cfg->call_notify;
    config_unlock();

    if (!enabled) {
        log_line("来电提醒已关闭，忽略来电：%s", number[0] ? number : "未知号码");
        return;
    }

    const char *num = number[0] ? number : "未知号码";
    log_line("来电提醒：号码 %s", num);
    char body[96];
    snprintf(body, sizeof(body), "来电号码：%s", num);
    notify_system("来电提醒", body);
}

void forwarder_init(void)
{
    s_queue = xQueueCreate(FWD_QUEUE_DEPTH, sizeof(sms_event_t));
    if (!s_queue) {
        log_line("转发队列创建失败");
        return;
    }
    xTaskCreate(forwarder_task, "forwarder", 6144, NULL, 3, NULL);
    sms_assembler_init(on_sms_complete);
    modem_set_call_handler(on_call_event);
    log_line("短信转发策略已就绪");
}

void forwarder_notify_device_ex(const char *title, const char *detail, const char *device_url,
                                push_time_filter_t filter)
{
    char body[256];
    snprintf(body, sizeof(body), "%s\n设备地址: %s", detail ? detail : "",
             device_url ? device_url : "");
    notify_system_ex(title, body, filter);
}

void forwarder_notify_device(const char *title, const char *detail, const char *device_url)
{
    forwarder_notify_device_ex(title, detail, device_url, PUSH_FILTER_ALL);
}
