#include "inbox/inbox.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* 固定大小的环形缓冲：不 malloc、不写 NVS，重启后自然清空。
 * 体积约 16 * 168B + 8 * 40B ≈ 3KB，全部在 .bss，不占堆。 */
static inbox_sms_t s_sms[INBOX_SMS_MAX];
static int s_sms_head; /* 下一条写入位置 */
static int s_sms_count;

static inbox_call_t s_calls[INBOX_CALL_MAX];
static int s_call_head;
static int s_call_count;

static uint32_t s_next_id = 1;
static SemaphoreHandle_t s_lock;

static void lock(void)
{
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

static void unlock(void)
{
    if (s_lock) {
        xSemaphoreGive(s_lock);
    }
}

/** 时间没同步（NTP 前是 1970）就记 0，网页显示“时间未同步”而不是 1970 年。 */
static int64_t now_ts(void)
{
    time_t t = time(NULL);
    return (int64_t)t >= 1600000000 ? (int64_t)t : 0;
}

/** 按 UTF-8 字符边界截断，避免把汉字切成半个导致网页乱码。 */
static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) {
        return;
    }
    const char *s = src ? src : "";
    size_t n = strlen(s);
    if (n > cap - 1) {
        n = cap - 1;
        /* s[n] 是被丢掉的首字节；如果是 10xxxxxx，说明正好切在字符中间，往前退到起始字节 */
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(dst, s, n);
    dst[n] = '\0';
}

void inbox_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    s_sms_head = 0;
    s_sms_count = 0;
    s_call_head = 0;
    s_call_count = 0;
    memset(s_sms, 0, sizeof(s_sms));
    memset(s_calls, 0, sizeof(s_calls));
}

void inbox_add_sms(const char *sender, const char *text, int channels, bool blocked, bool cmd)
{
    if (!s_lock) {
        inbox_init();
    }
    lock();
    inbox_sms_t *e = &s_sms[s_sms_head];
    memset(e, 0, sizeof(*e));
    e->id = s_next_id++;
    copy_utf8(e->sender, sizeof(e->sender), sender);
    copy_utf8(e->text, sizeof(e->text), text);
    e->ts = now_ts();
    e->channels = (uint8_t)(channels < 0 ? 0 : (channels > 255 ? 255 : channels));
    e->flags = INBOX_F_UNREAD;
    if (blocked) {
        e->flags |= INBOX_F_BLOCKED;
    }
    if (cmd) {
        e->flags |= INBOX_F_CMD;
    }
    s_sms_head = (s_sms_head + 1) % INBOX_SMS_MAX;
    if (s_sms_count < INBOX_SMS_MAX) {
        s_sms_count++;
    }
    unlock();
}

void inbox_add_call(const char *number, bool alerted)
{
    if (!s_lock) {
        inbox_init();
    }
    lock();
    inbox_call_t *c = &s_calls[s_call_head];
    memset(c, 0, sizeof(*c));
    c->id = s_next_id++;
    copy_utf8(c->number, sizeof(c->number), number);
    c->ts = now_ts();
    c->flags = INBOX_CF_UNREAD;
    if (alerted) {
        c->flags |= INBOX_CF_ALERTED;
    }
    s_call_head = (s_call_head + 1) % INBOX_CALL_MAX;
    if (s_call_count < INBOX_CALL_MAX) {
        s_call_count++;
    }
    unlock();
}

/* 调用方必须已持锁 */
static inbox_sms_t *sms_at(int index)
{
    if (index < 0 || index >= s_sms_count) {
        return NULL;
    }
    int pos = (s_sms_head - 1 - index + INBOX_SMS_MAX * 2) % INBOX_SMS_MAX;
    return &s_sms[pos];
}

static inbox_call_t *call_at(int index)
{
    if (index < 0 || index >= s_call_count) {
        return NULL;
    }
    int pos = (s_call_head - 1 - index + INBOX_CALL_MAX * 2) % INBOX_CALL_MAX;
    return &s_calls[pos];
}

int inbox_sms_count(void)
{
    int n;
    if (!s_lock) {
        return 0;
    }
    lock();
    n = s_sms_count;
    unlock();
    return n;
}

int inbox_call_count(void)
{
    int n;
    if (!s_lock) {
        return 0;
    }
    lock();
    n = s_call_count;
    unlock();
    return n;
}

bool inbox_get_sms(int index, inbox_sms_t *out)
{
    if (!out || !s_lock) {
        return false;
    }
    lock();
    inbox_sms_t *e = sms_at(index);
    if (e) {
        *out = *e;
    }
    unlock();
    return e != NULL;
}

bool inbox_get_call(int index, inbox_call_t *out)
{
    if (!out || !s_lock) {
        return false;
    }
    lock();
    inbox_call_t *c = call_at(index);
    if (c) {
        *out = *c;
    }
    unlock();
    return c != NULL;
}

int inbox_unread_count(void)
{
    int n = 0;
    if (!s_lock) {
        return 0;
    }
    lock();
    for (int i = 0; i < s_sms_count; i++) {
        const inbox_sms_t *e = sms_at(i);
        if (e && (e->flags & INBOX_F_UNREAD)) {
            n++;
        }
    }
    for (int i = 0; i < s_call_count; i++) {
        const inbox_call_t *c = call_at(i);
        if (c && (c->flags & INBOX_CF_UNREAD)) {
            n++;
        }
    }
    unlock();
    return n;
}

void inbox_mark_read(uint32_t id)
{
    if (!s_lock) {
        return;
    }
    lock();
    for (int i = 0; i < s_sms_count; i++) {
        inbox_sms_t *e = sms_at(i);
        if (e && (id == 0 || e->id == id)) {
            e->flags &= (uint8_t)~INBOX_F_UNREAD;
        }
    }
    for (int i = 0; i < s_call_count; i++) {
        inbox_call_t *c = call_at(i);
        if (c && (id == 0 || c->id == id)) {
            c->flags &= (uint8_t)~INBOX_CF_UNREAD;
        }
    }
    unlock();
}

void inbox_clear(void)
{
    if (!s_lock) {
        return;
    }
    lock();
    s_sms_head = 0;
    s_sms_count = 0;
    s_call_head = 0;
    s_call_count = 0;
    memset(s_sms, 0, sizeof(s_sms));
    memset(s_calls, 0, sizeof(s_calls));
    unlock();
}
