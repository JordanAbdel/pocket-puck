/* The official route: https://developers.openai.com/siwc/token-sharing-open-source
 * An access token lasts an hour. Each renewal also replaces the refresh token, so the new one
 * is saved before anything else happens; losing it means signing in again over USB. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gpt.h"
#include "settings.h"

static const char *TAG = "gpt";
#define AGENT "PocketPuck/1.0"
#define BODY_MAX 16384
#define LINE_MAX_BYTES 65536
#define SILENCE_S 60 /* no byte from the server for this long: give up */

char g_gpt_error[96];
static char *s_access;
static int64_t s_access_until; /* esp_timer time, us */

static int64_t now_us(void) { return esp_timer_get_time(); }
static bool always(void) { return true; }

static gpt_result_t fail(const char *what)
{
    snprintf(g_gpt_error, sizeof(g_gpt_error), "%s", what);
    return GPT_FAILED;
}

static const char *str(const cJSON *m, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(m, key));
    return s ? s : "";
}

/* ---------- HTTP ---------- */

static esp_http_client_handle_t start(const char *url, const char *type, const char *bearer, int len)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .buffer_size = 4096,
        .buffer_size_tx = 4096, /* the access token is a long header */
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = AGENT,
        .disable_auto_redirect = true, /* never carry a token elsewhere */
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return NULL;
    esp_http_client_set_header(c, "Content-Type", type);
    char *auth = NULL;
    if (bearer && asprintf(&auth, "Bearer %s", bearer) > 0) esp_http_client_set_header(c, "Authorization", auth);
    free(auth);
    esp_err_t err = esp_http_client_open(c, len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
        esp_http_client_cleanup(c);
        return NULL;
    }
    return c;
}

static bool put(esp_http_client_handle_t c, const void *data, size_t len, gpt_go_t go)
{
    for (const char *p = data; len;) {
        if (!go()) return false;
        int n = esp_http_client_write(c, p, len < 8192 ? len : 8192);
        if (n <= 0) return false;
        p += n;
        len -= n;
    }
    return true;
}

/* The status code; 0 = stopped, -1 = the connection failed. */
static int answer(esp_http_client_handle_t c, gpt_go_t go)
{
    esp_http_client_set_timeout_ms(c, 100); /* from here on, look up often */
    for (int64_t until = now_us() + SILENCE_S * 1000000LL; now_us() < until;) {
        if (!go()) return 0;
        int64_t n = esp_http_client_fetch_headers(c);
        if (n >= 0) return esp_http_client_get_status_code(c);
        if (n != -ESP_ERR_HTTP_EAGAIN) break;
    }
    return -1;
}

/* Some of the body: >0 bytes, 0 = the end, -1 = failed, -2 = stopped. */
static int some(esp_http_client_handle_t c, char *buf, int len, gpt_go_t go)
{
    for (int64_t until = now_us() + SILENCE_S * 1000000LL; now_us() < until;) {
        if (!go()) return -2;
        int n = esp_http_client_read(c, buf, len);
        if (n >= 0) return n;
        if (n != -ESP_ERR_HTTP_EAGAIN) break;
    }
    return -1;
}

static cJSON *body(esp_http_client_handle_t c, gpt_go_t go)
{
    char *buf = heap_caps_malloc(BODY_MAX, MALLOC_CAP_SPIRAM);
    if (!buf) return NULL;
    int n = 0, got;
    while (n < BODY_MAX - 1 && (got = some(c, buf + n, BODY_MAX - 1 - n, go)) > 0) n += got;
    buf[n] = 0;
    cJSON *m = cJSON_Parse(buf);
    memset(buf, 0, n); /* it may hold tokens */
    free(buf);
    return m;
}

static void finish(esp_http_client_handle_t c)
{
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
}

/* ---------- the sign-in ---------- */

bool gpt_ready(void) { return s_access && now_us() < s_access_until; }

static void encode(char *out, size_t len, const char *in) /* for a form field */
{
    size_t n = 0;
    for (; *in && n + 4 < len; in++) {
        unsigned char c = (unsigned char)*in;
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || strchr("-._~", c)) out[n++] = (char)c;
        else n += snprintf(out + n, 4, "%%%02X", c);
    }
    out[n] = 0;
}

gpt_result_t gpt_renew(void)
{
    const size_t token_max = 3 * sizeof(g_settings.refresh), form_max = token_max + 600;
    char id[3 * sizeof(g_settings.client_id)];
    char *used = strdup(g_settings.refresh), *token = heap_caps_malloc(token_max, MALLOC_CAP_SPIRAM), *form = heap_caps_malloc(form_max, MALLOC_CAP_SPIRAM);
    if (!used || !token || !form) {
        free(used);
        free(token);
        free(form);
        return fail("Out of memory.\nPlease restart me");
    }
    encode(token, token_max, used);
    encode(id, sizeof(id), g_settings.client_id);
    int len = snprintf(form, form_max,
                       "grant_type=refresh_token&client_id=%s&refresh_token=%s&resource=https%%3A%%2F%%2Fapi.openai.com%%2Fv1", id, token);
    esp_http_client_handle_t c = start(CONFIG_GADGET_TOKEN_URL, "application/x-www-form-urlencoded", NULL, len);
    bool sent = c && put(c, form, len, always);
    memset(token, 0, token_max);
    memset(form, 0, form_max);
    free(token);
    free(form);
    if (!sent) {
        if (c) finish(c);
        free(used);
        return fail("Can't reach ChatGPT");
    }
    int code = answer(c, always);
    cJSON *m = body(c, always);
    finish(c);
    gpt_result_t r;
    const char *access = str(m, "access_token"), *refresh = str(m, "refresh_token");
    if (code == 200 && access[0]) {
        /* unless USB setup has written a newer sign-in in the meantime */
        if (refresh[0] && strcmp(refresh, used) != 0 && strcmp(used, g_settings.refresh) == 0) {
            esp_err_t err = settings_set("refresh", refresh);
            if (err != ESP_OK) { /* still good until the power goes */
                ESP_LOGE(TAG, "new refresh token not saved: %s", esp_err_to_name(err));
                if (strlen(refresh) < sizeof(g_settings.refresh)) strcpy(g_settings.refresh, refresh);
            }
        }
        free(s_access);
        s_access = strdup(access);
        const cJSON *life = cJSON_GetObjectItem(m, "expires_in");
        int secs = cJSON_IsNumber(life) ? life->valueint : 3600;
        s_access_until = now_us() + (int64_t)(secs > 600 ? secs - 300 : secs / 2) * 1000000;
        ESP_LOGI(TAG, "signed in for %d s; tokens %u and %u long", secs, (unsigned)strlen(access), (unsigned)strlen(refresh));
        r = s_access ? GPT_OK : fail("Out of memory.\nPlease restart me");
    } else {
        static const char *const ENDED[] = {"invalid_grant", "invalid_refresh_token", "token_expired", "refresh_token_expired",
                                            "refresh_token_invalidated", "refresh_token_reused"};
        const cJSON *e = cJSON_GetObjectItem(m, "error"); /* a word, or an object with a code */
        const char *why = cJSON_IsObject(e) ? str(e, "code") : str(m, "error");
        ESP_LOGW(TAG, "renewing the sign-in: %d %s", code, why);
        r = code == 403 ? fail("ChatGPT refused\nthis puck") : fail("Can't reach ChatGPT");
        for (size_t i = 0; i < sizeof(ENDED) / sizeof(ENDED[0]); i++)
            if (strcmp(why, ENDED[i]) == 0) r = GPT_SIGN_IN;
    }
    cJSON_Delete(m);
    free(used);
    return r;
}

/* ---------- speech to text ---------- */

static void le32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

gpt_result_t gpt_transcribe(const int16_t *pcm, size_t samples, gpt_go_t go, char *out, size_t len)
{
#define EDGE "pocketpuck7f3a9c"
    static const char tail[] = "\r\n--" EDGE "--\r\n";
    char head[640];
    int n = snprintf(head, sizeof(head),
                     "--" EDGE "\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n%s\r\n"
                     "--" EDGE "\r\nContent-Disposition: form-data; name=\"language\"\r\n\r\nen\r\n"
                     "--" EDGE "\r\nContent-Disposition: form-data; name=\"response_format\"\r\n\r\njson\r\n"
                     "--" EDGE "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n"
                     "Content-Type: audio/wav\r\n\r\n", g_settings.stt_model);
    uint32_t bytes = samples * 2;
    uint8_t wav[44] = "RIFF....WAVEfmt \x10\0\0\0\x01\0\x01\0....\0\0\0\0\x02\0\x10\0data";
    le32(wav + 4, 36 + bytes);
    le32(wav + 24, 16000);
    le32(wav + 28, 32000);
    le32(wav + 40, bytes);
    esp_http_client_handle_t c = start(g_settings.stt_url, "multipart/form-data; boundary=" EDGE, g_settings.stt_key,
                                       n + sizeof(wav) + bytes + sizeof(tail) - 1);
    if (!c) return fail("Can't reach the\nspeech service");
    if (!(put(c, head, n, go) && put(c, wav, sizeof(wav), go) && put(c, pcm, bytes, go) && put(c, tail, sizeof(tail) - 1, go))) {
        finish(c);
        return go() ? fail("Can't reach the\nspeech service") : GPT_STOPPED;
    }
    int code = answer(c, go);
    cJSON *m = code > 0 ? body(c, go) : NULL;
    finish(c);
    gpt_result_t r = GPT_OK;
    if (!go()) r = GPT_STOPPED;
    else if (code == 200 && cJSON_IsString(cJSON_GetObjectItem(m, "text"))) snprintf(out, len, "%s", str(m, "text"));
    else {
        ESP_LOGW(TAG, "speech to text: %d %s", code, str(cJSON_GetObjectItem(m, "error"), "message"));
        r = fail(code == 401 || code == 403 ? "Speech key refused.\nRun setup again"
                 : code == 429 ? "Speech limit reached.\nTry again later"
                 : code == 404 ? "Speech service not found.\nRun setup again" : "The speech service\nhad a problem");
    }
    cJSON_Delete(m);
    return r;
}

/* ---------- asking ---------- */

static char *request(const char *history, const char *said)
{
    char when[80], how[900];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    if (t < 1700000000 || !strftime(when, sizeof(when), "It is %A %d %B %Y, %I:%M %p here.", &tm)) when[0] = 0;
    snprintf(how, sizeof(how),
             "You are the voice of a small pocket gadget: your owner holds a button and talks, and your reply is read "
             "aloud by a simple English voice. Answer the way a person would say it: usually one to three short "
             "sentences, longer only when asked. Plain sentences only: no markdown, lists, tables, links, sources, "
             "code or emoji. Their words come from speech recognition, so allow for words heard wrongly. Look things up "
             "on the web when the answer may have changed. Use Australian spelling and metric units. %s%s%s%s", when,
             g_settings.place[0] ? " Your owner lives in " : "", g_settings.place, g_settings.place[0] ? "." : "");
    cJSON *m = cJSON_CreateObject(), *tool = cJSON_CreateObject(), *me = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "model", g_settings.model);
    cJSON_AddStringToObject(m, "instructions", how);
    cJSON_AddBoolToObject(m, "store", false);
    cJSON_AddBoolToObject(m, "stream", true);
    cJSON_AddStringToObject(cJSON_AddObjectToObject(m, "reasoning"), "effort", "low"); /* a spoken answer cannot keep them waiting */
    cJSON_AddStringToObject(tool, "type", "web_search");
    cJSON_AddItemToArray(cJSON_AddArrayToObject(m, "tools"), tool);
    cJSON_AddStringToObject(me, "role", "user");
    cJSON_AddStringToObject(me, "content", said);
    char *last = cJSON_PrintUnformatted(me), *input = NULL, *all = NULL;
    if (last && asprintf(&input, "[%s%s%s]", history, history[0] ? "," : "", last) > 0) {
        cJSON_AddRawToObject(m, "input", input);
        all = cJSON_PrintUnformatted(m);
    }
    free(last);
    free(input);
    cJSON_Delete(me);
    cJSON_Delete(m);
    return all;
}

static gpt_result_t refused(int code, const cJSON *error, const char *detail)
{
    const char *why = str(error, "code");
    ESP_LOGW(TAG, "ChatGPT: %d %s %s", code, why, str(error, "message")[0] ? str(error, "message") : detail);
    if (strstr(why, "usage_limit") || strstr(why, "rate_limit") || code == 429)
        return fail("ChatGPT limit reached.\nTry again later");
    if (strstr(why, "not_eligible")) return fail("ChatGPT needs Go, Plus,\nPro or Business");
    if (strstr(why, "model")) return fail("ChatGPT model is gone.\nRun setup again");
    if (code == 403) return fail("ChatGPT refused\nthis puck");
    return fail("ChatGPT had a problem.\nTry again");
}

gpt_result_t gpt_ask(const char *history, const char *said, gpt_go_t go, void (*on_text)(const char *), void (*on_search)(void))
{
    char *req = request(history, said), *line = heap_caps_malloc(LINE_MAX_BYTES, MALLOC_CAP_SPIRAM);
    char *buf = heap_caps_malloc(2048, MALLOC_CAP_SPIRAM);
    gpt_result_t r = fail("Can't reach ChatGPT");
    esp_http_client_handle_t c = NULL;
    int code = 0;
    if (!req || !line || !buf) goto out;
    for (int tries = 0;; tries++) {
        if (c) finish(c);
        c = start(CONFIG_GADGET_API_BASE "/responses", "application/json", s_access, strlen(req));
        if (!c || !put(c, req, strlen(req), go) || (code = answer(c, go)) <= 0) goto out;
        if (code != 401 || tries) break;
        gpt_result_t renewed = gpt_renew(); /* it can end early, for example after a password change */
        if (renewed != GPT_OK) {
            r = renewed;
            goto out;
        }
    }
    if (code != 200) {
        cJSON *m = body(c, go);
        r = code == 401 ? GPT_SIGN_IN : refused(code, cJSON_GetObjectItem(m, "error"), str(m, "detail"));
        cJSON_Delete(m);
        goto out;
    }
    size_t n = 0;
    bool done = false, cut = false;
    int got;
    while (!done && (got = some(c, buf, 2048, go)) > 0) {
        for (int i = 0; i < got && !done; i++) {
            if (buf[i] != '\n') {
                if (n < LINE_MAX_BYTES - 1) line[n++] = buf[i];
                else cut = true; /* only the closing summary can be this long */
                continue;
            }
            line[n] = 0;
            n = 0;
            bool whole = !cut;
            cut = false;
            if (strncmp(line, "event: response.completed", 25) == 0) {
                done = true;
                r = GPT_OK;
                break;
            }
            if (!whole || strncmp(line, "data:", 5) != 0) continue;
            cJSON *m = cJSON_Parse(line + 5);
            const char *type = str(m, "type");
            if (strcmp(type, "response.output_text.delta") == 0) {
                on_text(str(m, "delta"));
            } else if (strcmp(type, "response.output_item.added") == 0) {
                if (strcmp(str(cJSON_GetObjectItem(m, "item"), "type"), "web_search_call") == 0) on_search();
            } else if (strcmp(type, "response.completed") == 0 || strcmp(type, "response.incomplete") == 0) {
                done = true;
                r = GPT_OK;
            } else if (strcmp(type, "response.failed") == 0) {
                done = true;
                r = refused(200, cJSON_GetObjectItem(cJSON_GetObjectItem(m, "response"), "error"), "");
            } else if (strcmp(type, "error") == 0) {
                done = true;
                r = refused(200, cJSON_IsObject(cJSON_GetObjectItem(m, "error")) ? cJSON_GetObjectItem(m, "error") : m, "");
            }
            cJSON_Delete(m);
        }
    }
    if (!done) fail("ChatGPT stopped halfway.\nTry again");
out:
    if (!go()) r = GPT_STOPPED;
    if (c) finish(c);
    free(req);
    free(line);
    free(buf);
    return r;
}
