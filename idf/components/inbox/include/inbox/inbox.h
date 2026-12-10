/**
 * @file inbox.h
 * @brief 最近收到的短信与来电（内存环形缓冲，重启即清空）。
 *
 * 只用于网页「消息」页展示：不落盘、不参与转发与提醒逻辑，
 * 存储失败也不会影响短信转发本身。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** 保留的条数：C3 内存有限，够看最近动态即可 */
#define INBOX_SMS_MAX 16
#define INBOX_CALL_MAX 8

#define INBOX_SENDER_MAX 24
#define INBOX_TEXT_MAX 120
#define INBOX_NUMBER_MAX 24

typedef struct {
    uint32_t id; /* 自增序号，网页按它标已读 */
    char sender[INBOX_SENDER_MAX];
    char text[INBOX_TEXT_MAX];
    int64_t ts;      /* 收到时刻（epoch 秒），时间没同步时为 0 */
    uint8_t channels; /* 转发到的通道数，0 = 没转发 */
    uint8_t flags;
} inbox_sms_t;

typedef struct {
    uint32_t id;
    char number[INBOX_NUMBER_MAX];
    int64_t ts;
    uint8_t flags;
} inbox_call_t;

enum {
    INBOX_F_UNREAD = 1 << 0,
    INBOX_F_BLOCKED = 1 << 1, /* 被号码黑名单拦截 */
    INBOX_F_CMD = 1 << 2,     /* 管理员远程命令，不转发 */
};

enum {
    INBOX_CF_UNREAD = 1 << 0,
    INBOX_CF_ALERTED = 1 << 1, /* 来电时是否已推送提醒（CALLON/CALLOFF） */
};

/** 创建互斥量并清空缓冲；转发模块启动时调用一次即可。 */
void inbox_init(void);

/** 记一条收到的短信（sender/text 可以为 NULL，超长按 UTF-8 截断）。 */
void inbox_add_sms(const char *sender, const char *text, int channels, bool blocked, bool cmd);
/** 记一条来电（number 为空串表示隐藏/未知号码）。 */
void inbox_add_call(const char *number, bool alerted);

int inbox_sms_count(void);
int inbox_call_count(void);

/** 取第 index 条（0 = 最新）；越界或参数非法返回 false。 */
bool inbox_get_sms(int index, inbox_sms_t *out);
bool inbox_get_call(int index, inbox_call_t *out);

/** 未读总数（短信 + 来电）。 */
int inbox_unread_count(void);

/** 按 id 标已读；id = 0 表示全部标为已读。 */
void inbox_mark_read(uint32_t id);

/** 清空全部记录。 */
void inbox_clear(void);
