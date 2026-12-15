// The HTTPS client service (http.h): requests in a PSRAM pool, one network task that runs them in turn with
// esp_http_client (TLS from the certificate bundle), and the answers handed back to the frame loop.
#include "fig_os.h"
#include "http.h"
#include "pm.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "net.h"

static const char *TAG = "http";

#define SLOTS 6                          // one running, four waiting, one being handed back
#define BODY_MAX (64 * 1024)

typedef struct {
    int id;                              // 0: free
    bool cancelled;
    char url[FIG_HTTP_URL_MAX];
    esp_http_client_method_t method;
    char *hdr;                           // the headers, "name\0value\0" nh times (PSRAM)
    int nh;
    char *send;                          // the body it sends (PSRAM)
    int send_len;
    char ctype[64];
    int timeout_ms;
    fig_http_cb cb;
    void *ctx;
    // the answer (the network task's until it's handed back)
    int status;
    fig_err_t error;
    bool too_big, oom;
    char *body;
    int len, cap;
    cJSON *json;
    float seconds;
} job_t;

static job_t *pool;                      // PSRAM
static QueueHandle_t todo, done;         // slot indices
static int nextId = 1;

static void *ps_malloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }

static esp_err_t on_event(esp_http_client_event_t *e)
{
    job_t *j = e->user_data;
    if (e->event_id != HTTP_EVENT_ON_DATA || !j) return ESP_OK;
    if (j->len + e->data_len + 1 > BODY_MAX) { j->too_big = true; return ESP_FAIL; }
    if (j->len + e->data_len + 1 > j->cap) {
        int cap = (j->len + e->data_len + 1) * 2;
        if (cap > BODY_MAX) cap = BODY_MAX;
        char *nb = ps_malloc(cap);
        if (!nb) { j->oom = true; return ESP_FAIL; }
        if (j->body) { memcpy(nb, j->body, j->len); heap_caps_free(j->body); }
        j->body = nb; j->cap = cap;
    }
    memcpy(j->body + j->len, e->data, e->data_len);
    j->len += e->data_len;
    j->body[j->len] = 0;
    return ESP_OK;
}

static void run(job_t *j)
{
    int64_t t0 = esp_timer_get_time();
    j->status = 0;
    if (!net_up()) { j->error = FIG_ERR_OFFLINE; ESP_LOGW(TAG, "#%d: no Wi-Fi", j->id); return; }
    esp_http_client_config_t cfg = { .url = j->url, .timeout_ms = j->timeout_ms, .crt_bundle_attach = esp_crt_bundle_attach,
                                     .event_handler = on_event, .user_data = j, .buffer_size = 2048, .buffer_size_tx = 1024,
                                     .method = j->method };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { j->error = FIG_ERR_NO_MEM; return; }
    bool has_accept = false, has_ctype = false;
    const char *h = j->hdr;
    for (int i = 0; i < j->nh; i++) {
        const char *v = h + strlen(h) + 1;
        esp_http_client_set_header(c, h, v);
        has_accept |= !strcasecmp(h, "Accept");
        has_ctype |= !strcasecmp(h, "Content-Type");
        h = v + strlen(v) + 1;
    }
    if (!has_accept) esp_http_client_set_header(c, "Accept", "application/json");
    if (j->send_len) {
        if (!has_ctype) esp_http_client_set_header(c, "Content-Type", j->ctype);
        esp_http_client_set_post_field(c, j->send, j->send_len);
    }
    esp_err_t err = esp_http_client_perform(c);
    if (err == ESP_OK) j->status = esp_http_client_get_status_code(c);
    else {
        // (ESP-IDF reports a timeout as a failed connect or a failed read of the headers: the clock tells them apart)
        bool late = err == ESP_ERR_HTTP_EAGAIN || err == ESP_ERR_TIMEOUT || (esp_timer_get_time() - t0) / 1000 >= j->timeout_ms;
        j->error = j->too_big ? FIG_ERR_TOO_BIG : j->oom ? FIG_ERR_NO_MEM : late ? FIG_ERR_TIMEOUT : FIG_ERR_NETWORK;
        ESP_LOGW(TAG, "#%d: %s", j->id, esp_err_to_name(err));
    }
    esp_http_client_cleanup(c);
    j->seconds = (esp_timer_get_time() - t0) / 1e6f;
    if (j->status && j->body) j->json = cJSON_ParseWithLength(j->body, j->len);
    if (!j->status && j->body) { heap_caps_free(j->body); j->body = NULL; j->len = 0; }
    ESP_LOGI(TAG, "#%d: HTTP %d, %d bytes in %.2f s", j->id, j->status, j->len, j->seconds);
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        int i;
        if (xQueueReceive(todo, &i, portMAX_DELAY) != pdTRUE) continue;
        if (!pool[i].cancelled) run(&pool[i]);
        xQueueSend(done, &i, portMAX_DELAY);
        pm_kick();                               // its callback runs on the frame loop, also with the screen off
    }
}

/// Everything or nothing: built privately and published last, so a failure leaves it as it was and the next request tries
/// again.
static bool init(void)
{
    if (pool) return true;
    job_t *p = heap_caps_calloc(SLOTS, sizeof(job_t), MALLOC_CAP_SPIRAM);
    QueueHandle_t t = xQueueCreate(SLOTS, sizeof(int)), d = xQueueCreate(SLOTS, sizeof(int));
    if (p && t && d) {
        cJSON_Hooks hooks = { .malloc_fn = ps_malloc, .free_fn = heap_caps_free };   // parsed trees in PSRAM
        cJSON_InitHooks(&hooks);
        todo = t; done = d;
        pool = p;                                // (the worker reads these: they're set before it starts)
        // its stack in PSRAM (TLS needs a deep one; internal RAM is Wi-Fi's); under the frame loop's priority + 1, as the hub's
        if (xTaskCreatePinnedToCoreWithCaps(worker, "http", 8192, NULL, 4, NULL, 0, MALLOC_CAP_SPIRAM) == pdPASS) return true;
        pool = NULL; todo = done = NULL;
    }
    ESP_LOGW(TAG, "couldn't start: no memory (the next request tries again)");
    if (t) vQueueDelete(t);
    if (d) vQueueDelete(d);
    heap_caps_free(p);
    return false;
}

static void job_free(job_t *j)
{
    if (j->json) cJSON_Delete(j->json);
    heap_caps_free(j->body);
    heap_caps_free(j->hdr);
    heap_caps_free(j->send);
    memset(j, 0, sizeof *j);
}

static bool method_of(const char *m, esp_http_client_method_t *out)
{
    static const struct { const char *n; esp_http_client_method_t v; } M[] = { { "GET", HTTP_METHOD_GET }, { "POST", HTTP_METHOD_POST },
        { "PUT", HTTP_METHOD_PUT }, { "PATCH", HTTP_METHOD_PATCH }, { "DELETE", HTTP_METHOD_DELETE } };
    for (size_t i = 0; i < sizeof M / sizeof M[0]; i++) if (!strcmp(m ? m : "GET", M[i].n)) { *out = M[i].v; return true; }
    return false;
}

int fig_http_request(const fig_http_request_t *r, fig_http_cb cb, void *ctx)
{
    esp_http_client_method_t method;
    if (!r || !r->url || !r->url[0] || !method_of(r->method, &method) || r->len < 0 || (r->len && !r->body) || r->nheaders < 0 ||
        (r->nheaders && !r->headers)) return FIG_ERR_ARG;
    if (strlen(r->url) >= FIG_HTTP_URL_MAX || r->len > FIG_HTTP_BODY_MAX || r->nheaders > FIG_HTTP_HEADERS_MAX) return FIG_ERR_TOO_BIG;
    size_t hbytes = 0;
    for (int i = 0; i < r->nheaders; i++) {
        const fig_http_header_t *h = &r->headers[i];
        if (!h->name || !h->name[0] || !h->value) return FIG_ERR_ARG;
        size_t n = strlen(h->name) + strlen(h->value) + 2;
        if (n > FIG_HTTP_HEADER_MAX) return FIG_ERR_TOO_BIG;
        hbytes += n;
    }
    if (!init()) return FIG_ERR_NO_MEM;
    int waiting = 0, free_ = -1;
    for (int i = 0; i < SLOTS; i++) { if (pool[i].id) waiting++; else if (free_ < 0) free_ = i; }
    if (free_ < 0 || waiting >= 5) return FIG_ERR_BUSY;
    char *hdr = hbytes ? ps_malloc(hbytes) : NULL, *send = r->len ? ps_malloc((size_t)r->len) : NULL;
    if ((hbytes && !hdr) || (r->len && !send)) { heap_caps_free(hdr); heap_caps_free(send); return FIG_ERR_NO_MEM; }
    job_t *j = &pool[free_];
    memset(j, 0, sizeof *j);
    size_t at = 0;
    for (int i = 0; i < r->nheaders; i++) {
        size_t a = strlen(r->headers[i].name) + 1, b = strlen(r->headers[i].value) + 1;
        memcpy(hdr + at, r->headers[i].name, a); memcpy(hdr + at + a, r->headers[i].value, b);
        at += a + b;
    }
    if (send) memcpy(send, r->body, (size_t)r->len);
    j->hdr = hdr; j->nh = r->nheaders; j->send = send; j->send_len = r->len; j->method = method;
    snprintf(j->ctype, sizeof j->ctype, "%s", r->content_type ? r->content_type : "application/json");
    snprintf(j->url, sizeof j->url, "%s", r->url);
    j->timeout_ms = r->timeout_ms > 0 ? r->timeout_ms : 10000;
    j->cb = cb; j->ctx = ctx;
    j->id = nextId++;
    if (nextId <= 0) nextId = 1;
    int i = free_;
    if (xQueueSend(todo, &i, 0) != pdTRUE) { job_free(j); return FIG_ERR_BUSY; }
    return pool[i].id;
}

int fig_http_get(const char *url, int timeout_ms, fig_http_cb cb, void *ctx)
{
    return fig_http_request(&(fig_http_request_t){ .url = url, .timeout_ms = timeout_ms }, cb, ctx);
}

void fig_http_cancel(int id)
{
    if (!pool || id <= 0) return;
    for (int i = 0; i < SLOTS; i++) if (pool[i].id == id) pool[i].cancelled = true;
}

bool fig_http_pending(int id)
{
    if (!pool || id <= 0) return false;
    for (int i = 0; i < SLOTS; i++) if (pool[i].id == id) return true;
    return false;
}

bool fig_http_online(void) { return net_up(); }

void fig__http_frame(void)
{
    if (!pool) return;
    int i;
    while (xQueueReceive(done, &i, 0) == pdTRUE) {
        job_t *j = &pool[i];
        if (!j->cancelled && j->cb) {
            fig_http_result_t r = { .id = j->id, .status = j->status, .error = j->error, .body = j->body, .len = j->len, .json = j->json,
                                    .seconds = j->seconds };
            j->cb(&r, j->ctx);
        }
        job_free(j);
    }
}
