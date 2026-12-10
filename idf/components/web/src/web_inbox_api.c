#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/sbuf.h"
#include "core/util.h"
#include "inbox/inbox.h"
#include "web_internal.h"

/* 网页「消息」页：最近收到的短信与来电。
 * 数据来自 inbox 组件（内存环形缓冲），重启即清空。 */

static void append_json_str(sbuf_t *out, const char *key, const char *value, bool comma)
{
    sbuf_printf(out, "\"%s\":\"", key);
    util_json_escape(out, value ? value : "");
    sbuf_append(out, comma ? "\"," : "\"");
}

static void inbox_to_json(sbuf_t *out)
{
    sbuf_printf(out, "{\"success\":true,\"unread\":%d,\"sms\":[", inbox_unread_count());

    int n = inbox_sms_count();
    for (int i = 0; i < n; i++) {
        inbox_sms_t e;
        if (!inbox_get_sms(i, &e)) {
            break;
        }
        sbuf_printf(out, "%s{\"id\":%u,", i ? "," : "", (unsigned)e.id);
        append_json_str(out, "from", e.sender, true);
        append_json_str(out, "text", e.text, true);
        sbuf_printf(out, "\"ts\":%lld,\"channels\":%u,\"unread\":%s,\"blocked\":%s,\"cmd\":%s}",
                    (long long)e.ts, (unsigned)e.channels,
                    (e.flags & INBOX_F_UNREAD) ? "true" : "false",
                    (e.flags & INBOX_F_BLOCKED) ? "true" : "false",
                    (e.flags & INBOX_F_CMD) ? "true" : "false");
    }

    sbuf_append(out, "],\"calls\":[");
    n = inbox_call_count();
    for (int i = 0; i < n; i++) {
        inbox_call_t c;
        if (!inbox_get_call(i, &c)) {
            break;
        }
        sbuf_printf(out, "%s{\"id\":%u,", i ? "," : "", (unsigned)c.id);
        append_json_str(out, "number", c.number, true);
        sbuf_printf(out, "\"ts\":%lld,\"unread\":%s,\"alerted\":%s}", (long long)c.ts,
                    (c.flags & INBOX_CF_UNREAD) ? "true" : "false",
                    (c.flags & INBOX_CF_ALERTED) ? "true" : "false");
    }
    sbuf_append(out, "]}");
}

esp_err_t handler_inbox(httpd_req_t *req)
{
    if (!web_require_auth(req)) {
        return ESP_OK;
    }

    if (req->method == HTTP_GET) {
        sbuf_t out;
        sbuf_init(&out);
        inbox_to_json(&out);
        if (out.oom) {
            sbuf_free(&out);
            web_send_json(req, false, "内存不足，稍后再试");
            return ESP_OK;
        }
        httpd_resp_set_type(req, "application/json; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_send(req, sbuf_cstr(&out), out.len);
        sbuf_free(&out);
        return ESP_OK;
    }

    /* POST：action=read（可带 id，缺省=全部） / action=clear */
    char *body = web_read_body(req);
    if (!body) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "请求体为空");
        return ESP_OK;
    }
    char action[16] = {0};
    char id_str[16] = {0};
    web_form_get(body, "action", action, sizeof(action));
    web_form_get(body, "id", id_str, sizeof(id_str));
    free(body);

    if (strcmp(action, "read") == 0) {
        uint32_t id = (uint32_t)strtoul(id_str, NULL, 10);
        inbox_mark_read(id);
        web_send_json(req, true, id ? "已标为已读" : "已全部标为已读");
        return ESP_OK;
    }
    if (strcmp(action, "clear") == 0) {
        inbox_clear();
        web_send_json(req, true, "消息已清空");
        return ESP_OK;
    }
    web_send_json(req, false, "未知操作");
    return ESP_OK;
}
