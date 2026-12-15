// The HTTPS client service a GET for apps, over TLS (the ESP-IDF certificate bundle), with a timeout, the
// body parsed as JSON (cJSON), and the answer handed to a callback on the frame loop. Nothing blocks: the request runs
// on the OS's network task, and its callback runs in a later frame, before the apps' on_frame.
//
//   static void got(const fig_http_result_t *r, void *ctx)
//   {
//       if (r->status != 200 || !r->json) { … keep the old data, try again later … return; }
//       const cJSON *t = cJSON_GetObjectItem(cJSON_GetObjectItem(r->json, "current"), "temperature_2m");
//       …   // r->json and r->body are freed when the callback returns: copy what you keep
//   }
//   int id = fig_http_get("https://api.open-meteo.com/v1/forecast?…", 10000, got, NULL);
//
// One request runs at a time; up to four wait behind it. Answers up to 64 KB (in PSRAM). Without Wi-Fi the callback still
// comes, with status 0 and .error FIG_ERR_OFFLINE (so an app can show it's offline). In the simulator's scenario runs the
// answers are the scenario's (`http reply MATCH STATUS FILE|-`, `http fail MATCH`, `http hold`, `http release`;
// tools/host/README.md); with `figos sim --net` they come from the network.
//
// To tell a server something, fig_http_request: any method, your headers, a body.
//
//   fig_http_header_t h[] = { { "Authorization", "Bearer …" } };
//   fig_http_request(&(fig_http_request_t){ .method = "POST", .url = "https://…/hook", .headers = h, .nheaders = 1,
//                                           .body = json, .len = n }, got, NULL);
//
// The URL, the headers and the body are copied and never logged on the device. The simulator's run report and its
// warnings name a request by its URL up to the "?", so keep keys in the query or a header, never in the path. A key in your firmware is readable by anyone with the
// device: prefer a host app or your own server for anything that matters.
#pragma once
#include <stdbool.h>
#include "fig_err.h"

struct cJSON;

typedef struct {
    int id;                              // what fig_http_get returned
    int status;                          // the HTTP status; 0: none came (.error says why)
    fig_err_t error;                     // FIG_OK: an answer came (any status). Else FIG_ERR_OFFLINE (no Wi-Fi), _NETWORK (DNS, TLS,
                                         // the connection), _TIMEOUT (the outcome is unknown: the server may have acted),
                                         // _TOO_BIG (the answer is over 64 KB), _NO_MEM
    const char *body;                    // the body, NUL-terminated (NULL with status 0); len bytes
    int len;
    const struct cJSON *json;            // the body parsed (NULL: not JSON)
    float seconds;                       // how long it took
} fig_http_result_t;

typedef void (*fig_http_cb)(const fig_http_result_t *r, void *ctx);

#define FIG_HTTP_URL_MAX 384
#define FIG_HTTP_HEADERS_MAX 8
#define FIG_HTTP_HEADER_MAX 256          // a header's name and value, bytes together
#define FIG_HTTP_BODY_MAX (16 * 1024)    // what a request sends

typedef struct { const char *name, *value; } fig_http_header_t;
typedef struct {
    const char *url;                     // http:// or https://, at most FIG_HTTP_URL_MAX − 1 bytes
    const char *method;                  // "GET" (NULL), "POST", "PUT", "PATCH", "DELETE"
    const fig_http_header_t *headers;
    int nheaders;                        // at most FIG_HTTP_HEADERS_MAX
    const void *body;                    // at most FIG_HTTP_BODY_MAX bytes
    int len;
    const char *content_type;            // of the body; NULL: application/json
    int timeout_ms;                      // 0: 10 s
} fig_http_request_t;

/// Queues a request (all of it copied). Returns its id (≥ 1), or (no callback then) FIG_ERR_ARG, FIG_ERR_TOO_BIG (over a
/// limit above), FIG_ERR_BUSY (four are waiting already), FIG_ERR_NO_MEM (try again later).
int fig_http_request(const fig_http_request_t *r, fig_http_cb cb, void *ctx);
/// A GET of url with Accept: application/json, as fig_http_request.
int fig_http_get(const char *url, int timeout_ms, fig_http_cb cb, void *ctx);
/// Its callback won't run (a request that already started still finishes, unseen).
void fig_http_cancel(int id);
/// Queued or running.
bool fig_http_pending(int id);
/// Wi-Fi is connected (net.h's net_up, for apps).
bool fig_http_online(void);

