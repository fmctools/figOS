// esp_http_client on the Mac, over libcurl, for the simulator's network build: an app's own network client
// compiles unchanged and talks to the real hub with the hub URL and token in the simulator's settings file.
//
// The host's FreeRTOS runs one task at a time, so a request can't block its task's thread: each one runs on its own
// pthread (outside the scheduler), and the task waits for it with vTaskDelay, so the frame loop keeps going. The
// body comes back to the task's event handler on the task's own thread, in 4 KB pieces, as ESP-IDF delivers it.
//
// Nothing here logs headers (the Authorization header holds the token) or query strings: errors name the host and
// path only.
#include <curl/curl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "http";

#define MAXH 12
struct esp_http_client {
    CURL *curl;
    char url[512];
    int timeout_ms;
    http_event_handle_cb handler;
    void *user;
    esp_http_client_method_t method;
    struct { char key[48]; char *value; } h[MAXH];
    char *post; int post_len;
    // the last response
    volatile int done;
    CURLcode rc;
    long status;
    char *body; size_t n, cap, rd;
};

esp_err_t esp_crt_bundle_attach(void *conf) { (void)conf; return ESP_OK; }

static pthread_once_t once = PTHREAD_ONCE_INIT;
static void global_init(void) { curl_global_init(CURL_GLOBAL_DEFAULT); }

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *cfg)
{
    pthread_once(&once, global_init);
    struct esp_http_client *c = calloc(1, sizeof *c);
    c->curl = curl_easy_init();
    snprintf(c->url, sizeof c->url, "%s", cfg->url ? cfg->url : "");
    c->timeout_ms = cfg->timeout_ms > 0 ? cfg->timeout_ms : 5000;
    c->handler = cfg->event_handler;
    c->user = cfg->user_data;
    c->method = cfg->method;
    return c;
}

esp_err_t esp_http_client_set_url(esp_http_client_handle_t c, const char *url) { snprintf(c->url, sizeof c->url, "%s", url); return ESP_OK; }
esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, esp_http_client_method_t m) { c->method = m; return ESP_OK; }

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    int free_i = -1;
    for (int i = 0; i < MAXH; i++) {
        if (c->h[i].value && !strcasecmp(c->h[i].key, key)) { free(c->h[i].value); c->h[i].value = strdup(value); return ESP_OK; }
        if (!c->h[i].value && free_i < 0) free_i = i;
    }
    if (free_i < 0) return ESP_FAIL;
    snprintf(c->h[free_i].key, sizeof c->h[free_i].key, "%s", key);
    c->h[free_i].value = strdup(value);
    return ESP_OK;
}

esp_err_t esp_http_client_delete_header(esp_http_client_handle_t c, const char *key)
{
    for (int i = 0; i < MAXH; i++)
        if (c->h[i].value && !strcasecmp(c->h[i].key, key)) { free(c->h[i].value); c->h[i].value = NULL; }
    return ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *data, int len)
{
    free(c->post);
    c->post = NULL; c->post_len = 0;
    if (data && len > 0) { c->post = malloc((size_t)len); memcpy(c->post, data, (size_t)len); c->post_len = len; }
    return ESP_OK;
}

static size_t on_body(char *p, size_t sz, size_t nm, void *u)
{
    struct esp_http_client *c = u;
    size_t k = sz * nm;
    if (c->n + k + 1 > c->cap) { c->cap = (c->n + k + 1) * 2; c->body = realloc(c->body, c->cap); }
    memcpy(c->body + c->n, p, k);
    c->n += k;
    c->body[c->n] = 0;
    return k;
}

/// The request itself, on its own thread (libcurl only: no FreeRTOS, no heap_caps, no logging).
static void *worker(void *arg)
{
    struct esp_http_client *c = arg;
    CURL *k = c->curl;
    curl_easy_reset(k);
    curl_easy_setopt(k, CURLOPT_URL, c->url);
    curl_easy_setopt(k, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(k, CURLOPT_TIMEOUT_MS, (long)c->timeout_ms);
    curl_easy_setopt(k, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    curl_easy_setopt(k, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(k, CURLOPT_WRITEDATA, c);
    struct curl_slist *hs = NULL;
    for (int i = 0; i < MAXH; i++)
        if (c->h[i].value) {
            char line[1024];
            snprintf(line, sizeof line, "%s: %s", c->h[i].key, c->h[i].value);
            hs = curl_slist_append(hs, line);
        }
    if (c->method == HTTP_METHOD_POST) {
        hs = curl_slist_append(hs, "Expect:");               // no 100-continue round trip
        curl_easy_setopt(k, CURLOPT_POST, 1L);
        curl_easy_setopt(k, CURLOPT_POSTFIELDS, c->post ? c->post : "");
        curl_easy_setopt(k, CURLOPT_POSTFIELDSIZE, (long)c->post_len);
    } else if (c->method == HTTP_METHOD_PUT || c->method == HTTP_METHOD_PATCH || c->method == HTTP_METHOD_DELETE) {
        curl_easy_setopt(k, CURLOPT_CUSTOMREQUEST, c->method == HTTP_METHOD_PUT ? "PUT" : c->method == HTTP_METHOD_PATCH ? "PATCH" : "DELETE");
        curl_easy_setopt(k, CURLOPT_POSTFIELDS, c->post ? c->post : "");
        curl_easy_setopt(k, CURLOPT_POSTFIELDSIZE, (long)c->post_len);
    } else curl_easy_setopt(k, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(k, CURLOPT_HTTPHEADER, hs);
    c->rc = curl_easy_perform(k);
    c->status = 0;
    if (c->rc == CURLE_OK) curl_easy_getinfo(k, CURLINFO_RESPONSE_CODE, &c->status);
    curl_slist_free_all(hs);
    __atomic_store_n(&c->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/// Runs the request off the scheduler and waits for it the FreeRTOS way (the rest of the firmware runs meanwhile).
static esp_err_t run(struct esp_http_client *c)
{
    c->n = c->rd = 0;
    if (c->body) c->body[0] = 0;
    c->done = 0;
    pthread_t th;
    if (pthread_create(&th, NULL, worker, c)) return ESP_FAIL;
    pthread_detach(th);
    while (!__atomic_load_n(&c->done, __ATOMIC_ACQUIRE)) vTaskDelay(pdMS_TO_TICKS(5));
    if (c->rc != CURLE_OK) {
        // the host and path only: the query and the headers stay out of the log
        char where[200];
        snprintf(where, sizeof where, "%s", c->url);
        char *q = strchr(where, '?');
        if (q) *q = 0;
        ESP_LOGW(TAG, "%s: %s", where, curl_easy_strerror(c->rc));
        return c->rc == CURLE_OPERATION_TIMEDOUT ? ESP_ERR_TIMEOUT : ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    esp_err_t e = run(c);
    if (e != ESP_OK) return e;
    if (c->handler)                                   // the body, to the handler, on the task's thread
        for (size_t o = 0; o < c->n; o += 4096) {
            size_t k = c->n - o < 4096 ? c->n - o : 4096;
            esp_http_client_event_t ev = { .event_id = HTTP_EVENT_ON_DATA, .client = c, .data = c->body + o, .data_len = (int)k, .user_data = c->user };
            if (c->handler(&ev) != ESP_OK) return ESP_FAIL;
        }
    return ESP_OK;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c) { return (int)c->status; }
esp_err_t esp_http_client_close(esp_http_client_handle_t c) { (void)c; return ESP_OK; }

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    if (!c) return ESP_OK;
    curl_easy_cleanup(c->curl);
    for (int i = 0; i < MAXH; i++) free(c->h[i].value);
    free(c->post); free(c->body); free(c);
    return ESP_OK;
}

// streaming reads (the voices): the whole body is fetched at open, then read out in pieces
esp_err_t esp_http_client_open(esp_http_client_handle_t c, int write_len) { (void)write_len; return run(c); }
long long esp_http_client_fetch_headers(esp_http_client_handle_t c) { return (long long)c->n; }
int esp_http_client_read(esp_http_client_handle_t c, char *buf, int len)
{
    size_t left = c->n - c->rd, k = left < (size_t)len ? left : (size_t)len;
    memcpy(buf, c->body + c->rd, k);
    c->rd += k;
    return (int)k;
}
