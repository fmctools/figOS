// The hotspot's page (design/os/wifi-setup.md): one HTTP request in, its whole response out. No sockets here, so the
// simulator and the tests run the same code as the board (portal.c serves it there).
#include "portal.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "net.h"

typedef struct { char *o; int n, cap; } out_t;

static void put(out_t *w, const char *s)
{
    int l = (int)strlen(s);
    if (w->n + l >= w->cap) l = w->cap - w->n - 1;
    if (l > 0) { memcpy(w->o + w->n, s, l); w->n += l; }
    w->o[w->n] = 0;
}
/// Text into HTML (a network's name can hold anything).
static void put_esc(out_t *w, const char *s)
{
    char b[8];
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '&') put(w, "&amp;");
        else if (c == '<') put(w, "&lt;");
        else if (c == '>') put(w, "&gt;");
        else if (c == '"') put(w, "&quot;");
        else if (c == '\'') put(w, "&#39;");
        else if (c < 0x20) put(w, " ");
        else { b[0] = (char)c; b[1] = 0; put(w, b); }
    }
}

static const char HEAD[] =
    "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>Wi-Fi setup</title><style>"
    ":root{color-scheme:dark}body{margin:0;background:#000;color:#e6e1e5;font:17px/1.4 -apple-system,system-ui,sans-serif}"
    "main{max-width:28rem;margin:0 auto;padding:24px 16px 48px}h1{font-size:26px;font-weight:600;margin:0 0 6px}"
    "p{color:#c9c4ce;margin:0 0 18px}fieldset{border:0;margin:0 0 18px;padding:0}legend{font-weight:600;margin-bottom:8px}"
    ".net{display:flex;align-items:center;gap:12px;background:#1d1b20;border-radius:26px;padding:18px 20px;margin:0 0 8px;color:inherit;text-decoration:none}"
    ".net:active{background:#2b2930}.back{display:inline-block;color:#d0bcff;text-decoration:none;margin:0 0 16px}"
    ".quiet{background:#1d1b20;color:#e6e1e5;margin-top:16px}"
    ".net input{width:22px;height:22px;accent-color:#d0bcff}.net span{flex:1;overflow-wrap:anywhere}.net small{color:#938f99}"
    "input[type=text],input[type=password]{box-sizing:border-box;width:100%;font:inherit;color:inherit;background:#1d1b20;"
    "border:1px solid #49454f;border-radius:16px;padding:14px 16px;margin:6px 0 0}label.f{display:block;margin:0 0 16px}"
    "button{font:inherit;font-weight:600;width:100%;padding:16px;border:0;border-radius:28px;background:#d0bcff;color:#381e72}"
    ".err{background:#601410;color:#f9dedc;border-radius:16px;padding:12px 16px}.ok{background:#1b3a24;color:#c4eed0;"
    "border-radius:16px;padding:12px 16px}a{color:#d0bcff}.show{display:flex;gap:8px;align-items:center;color:#c9c4ce}"
    "</style><main>";

static int status_line(out_t *w, int code, const char *more)
{
    put(w, code == 200 ? "HTTP/1.1 200 OK\r\n" : code == 303 ? "HTTP/1.1 303 See Other\r\n" : code == 302 ? "HTTP/1.1 302 Found\r\n"
         : code == 400 ? "HTTP/1.1 400 Bad Request\r\n" : "HTTP/1.1 404 Not Found\r\n");
    put(w, "Cache-Control: no-store\r\nConnection: close\r\n");
    if (more) put(w, more);
    return 0;
}

static void page_html(out_t *w) { status_line(w, 200, "Content-Type: text/html; charset=utf-8\r\n\r\n"); put(w, HEAD); }

/// A network's name in a query (?s=…), percent-encoded.
static void put_url(out_t *w, const char *s)
{
    char b[4];
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') { b[0] = (char)c; b[1] = 0; }
        else snprintf(b, sizeof b, "%%%02X", c);
        put(w, b);
    }
}

/// The first page: one decision, which network. Each network is a row that opens its own page; Other network is the
/// last row. Nothing to fill in here.
static void form_for(out_t *w, const char *error, bool here)
{
    page_html(w);
    put(w, "<h1>Choose a network</h1><p>");
    put_esc(w, portal_name());
    put(w, " will join it.</p>");
    if (error) { put(w, "<p class=err>"); put_esc(w, error); put(w, "</p>"); }
    net_ap_t ap[PORTAL_NETS];
    int n = portal_networks(ap, PORTAL_NETS);
    for (int i = 0; i < n; i++) {
        put(w, "<a class=net href=\""); put(w, portal_base()); put(w, "/n?s=");
        put_url(w, ap[i].ssid);
        put(w, "\"><span>");
        put_esc(w, ap[i].ssid);
        put(w, "</span><small>");
        put(w, ap[i].rssi >= -60 ? "Strong" : ap[i].rssi >= -72 ? "Good" : "Weak");
        put(w, ap[i].secure ? "" : ", open");
        put(w, "</small></a>");
    }
    if (n <= 0) put(w, "<p>No networks found nearby.</p>");
    put(w, "<a class=net href=\""); put(w, portal_base()); put(w, "/n\"><span>Other network…</span></a>");
    // The nonce goes only to a page asked for by the device's own address. Every name resolves here, so a page from
    // another site open on the phone could read a page served under its own name.
    if (here) {
        put(w, "<form method=post action=\""); put(w, portal_base()); put(w, "/scan\"><input type=hidden name=n value=\"");
        put_esc(w, portal_nonce());
        put(w, "\"><button class=quiet>Look again</button></form>");
    }
    put(w, "</main>");
}

static void form(out_t *w, const char *error) { form_for(w, error, true); }

/// The second page: the chosen network and its password (or, for Other network, its name and password), and Join.
static void net_form(out_t *w, const char *ssid, const char *error)
{
    bool other = !ssid || !ssid[0];
    page_html(w);
    put(w, "<a class=back href=\""); put(w, portal_base()); put(w, "/\">‹ Networks</a><h1>");
    if (other) put(w, "Other network");
    else { put(w, "Join "); put_esc(w, ssid); }
    put(w, "</h1>");
    if (error) { put(w, "<p class=err>"); put_esc(w, error); put(w, "</p>"); }
    // one Join: the button turns into its progress at once (the device's answer takes a moment over the hotspot)
    put(w, "<form method=post onsubmit=\"var b=this.querySelector('button');b.disabled=true;b.textContent='Joining\u2026'\" action=\"");
    put(w, portal_base()); put(w, "/join\"><input type=hidden name=n value=\"");
    put_esc(w, portal_nonce());
    put(w, "\">");
    if (other) put(w, "<label class=f>Network name<input type=text name=s maxlength=32 autocomplete=off autocapitalize=none spellcheck=false autofocus></label>");
    else { put(w, "<input type=hidden name=s value=\""); put_esc(w, ssid); put(w, "\">"); }
    put(w, "<label class=f>Password<input id=p type=password name=p maxlength=64 autocomplete=off autocapitalize=none spellcheck=false");
    put(w, other ? ">" : " autofocus>");
    put(w, "</label><label class=show><input type=checkbox onclick=\"p.type=this.checked?'text':'password'\">Show password</label>"
           "<p></p><button>Join</button></form></main>");
}

static void status_page(out_t *w)
{
    char ssid[33];
    net_why_t why;
    net_try_t t = net_try_state(&why, ssid);
    if (t == NET_TRY_IDLE) { status_line(w, 303, "Location: /\r\nContent-Length: 0\r\n\r\n"); return; }
    page_html(w);
    if (t == NET_TRY_RUNNING || t == NET_TRY_SAVING) {
        put(w, "<meta http-equiv=refresh content=2><h1>Joining ");
        put_esc(w, ssid);
        put(w, "</h1><p>This takes up to 20 seconds. If this page stops answering, look at the device's screen: it says "
               "whether it worked.</p></main>");
    } else if (t == NET_TRY_OK) {
        put(w, "<h1>Connected</h1><p class=ok>");
        put_esc(w, portal_name());
        put(w, " joined ");
        put_esc(w, ssid);
        put(w, ". The hotspot stops now, and your phone goes back to its own network.</p></main>");
    } else {
        put(w, "<h1>Not connected</h1><p class=err>");
        put(w, why == NET_WHY_PASSWORD ? "The password was refused by " : why == NET_WHY_NOT_FOUND ? "It can't find " : "It couldn't join ");
        put_esc(w, ssid);
        put(w, ".</p><p><a href=\"/\">Try again</a></p></main>");
    }
}

/// The value of name in a form body (application/x-www-form-urlencoded), decoded; false when it's missing, too long or
/// badly encoded (and out is then empty: never a partial value).
static bool field_raw(const char *body, const char *name, char *out, int cap)
{
    int ln = (int)strlen(name);
    for (const char *p = body; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : NULL) {
        if (strncmp(p, name, ln) || p[ln] != '=') continue;
        int n = 0;
        for (const char *q = p + ln + 1; *q && *q != '&'; q++) {
            int c = (unsigned char)*q;
            if (c == '+') c = ' ';
            else if (c == '%') {
                int v = 0;
                if (!q[1] || !q[2]) return false;
                for (int k = 1; k <= 2; k++) {
                    char h = q[k];
                    v = v * 16 + (h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -999);
                }
                if (v < 0) return false;
                q += 2;
                c = v;
            }
            if (c == 0 || n >= cap - 1) return false;
            out[n++] = (char)c;
        }
        out[n] = 0;
        return true;
    }
    out[0] = 0;
    return false;
}
static bool field(const char *body, const char *name, char *out, int cap)
{
    bool ok = field_raw(body, name, out, cap);
    if (!ok) memset(out, 0, cap);
    return ok;
}

/// A 64-character password is a raw key in hex.
static bool all_hex(const char *p)
{
    for (; *p; p++) if (!isxdigit((unsigned char)*p)) return false;
    return true;
}

static void join(out_t *w, const char *body)
{
    char s[40] = "", o[40] = "", p[72] = "", n[24] = "";
    if (!field(body, "n", n, sizeof n) || strcmp(n, portal_nonce())) { form(w, "That form is old. Pick the network again."); return; }
    bool hs = field(body, "s", s, sizeof s), hp = field(body, "p", p, sizeof p);
    bool pSent = strstr(body, "&p=") || !strncmp(body, "p=", 2);   // (a password too long for p[], or badly encoded)
    (void)o;
    const char *ssid = s;
    size_t ls = strlen(ssid), lp = hp ? strlen(p) : 0;
    bool sSent = strstr(body, "&s=") || !strncmp(body, "s=", 2);
    const char *bad = sSent && !hs ? "That network's name didn't come through. Pick it again."
                    : pSent && !hp ? "A Wi-Fi password has at most 63 characters."
                    : !ls ? "Type the network's name."
                    : ls > 32 ? "A network's name is at most 32 characters."
                    : lp && lp < 8 ? "A Wi-Fi password has at least 8 characters."
                    : lp > 64 || (lp == 64 && !all_hex(p)) ? "A Wi-Fi password has at most 63 characters." : NULL;
    if (!bad && !net_try(ssid, p)) {
        // a second Join while one runs (a double tap, or the sheet sending the form again): the same network goes on
        // to its progress page; another one waits
        char now[33] = "";
        net_why_t why;
        net_try_t t = net_try_state(&why, now);
        if ((t == NET_TRY_RUNNING || t == NET_TRY_SAVING || t == NET_TRY_OK) && !strcmp(now, ssid)) {
            memset(p, 0, sizeof p);
            status_line(w, 303, "Location: /status\r\nContent-Length: 0\r\n\r\n");
            return;
        }
        bad = "It's already joining a network. Wait for it, then try again.";
    }
    memset(p, 0, sizeof p);
    if (bad) { net_form(w, ssid, bad); return; }
    portal_joining();
    status_line(w, 303, "Location: /status\r\nContent-Length: 0\r\n\r\n");
}

/// The request's Host is name (a port after it allowed).
static bool host_is(const char *req, const char *name)
{
    const char *h = strcasestr(req, "\r\nhost:");
    if (!h) return false;
    h += 7;
    while (*h == ' ') h++;
    size_t l = strlen(name);
    return !strncasecmp(h, name, l) && (h[l] == '\r' || h[l] == ':');
}

/// The request has no Origin header, or its Origin is the device's own address.
static bool origin_ok(const char *req)
{
    const char *h = strcasestr(req, "\r\norigin:");
    if (!h || !portal_base()[0]) return true;
    h += 9;
    while (*h == ' ') h++;
    size_t l = strlen(portal_base());
    return !strncasecmp(h, portal_base(), l) && (h[l] == '\r' || h[l] == ':');
}

int portal_respond(const char *req, int n, char *out, int cap)
{
    out_t w = { out, 0, cap };
    out[0] = 0;
    char method[8] = "", path[160] = "";               // (/n?s= and a 32-byte name percent-encoded: 101)
    if (sscanf(req, "%7s %159s", method, path) != 2) { status_line(&w, 400, "Content-Length: 0\r\n\r\n"); return w.n; }
    char *q = strchr(path, '?');
    const char *query = q ? q + 1 : "";
    if (q) *q = 0;
    // the actions only from the page itself: its own address (another name resolves here too, so a page from elsewhere
    // open on the phone would be "same origin") and the form's nonce
    bool here = !portal_base()[0] || host_is(req, portal_base() + 7);
    const char *body = strstr(req, "\r\n\r\n");
    body = body ? body + 4 : "";
    if (!strcmp(method, "POST") && (!strcmp(path, "/join") || !strcmp(path, "/scan"))) {
        char n[24] = "";
        if (!here || !origin_ok(req)) { status_line(&w, 400, "Content-Length: 0\r\n\r\n"); return w.n; }
        if (!strcmp(path, "/join")) { join(&w, body); return w.n; }
        if (field(body, "n", n, sizeof n) && !strcmp(n, portal_nonce())) portal_rescan();
        status_line(&w, 303, "Location: /\r\nContent-Length: 0\r\n\r\n");
        return w.n;
    }
    if (strcmp(method, "GET") && strcmp(method, "HEAD")) { status_line(&w, 400, "Content-Length: 0\r\n\r\n"); return w.n; }
    if (!here) {
        // another name: a phone's own check (captive.apple.com/hotspot-detect.html, connectivitycheck…/generate_204)
        // or a page it had open. It gets the first page itself, 200, as ESPHome answers: a check that doesn't get
        // its expected answer means a sign-in page, and the page is already there to show (its links and forms
        // carry this address, so they come back here)
        form_for(&w, NULL, false);
        return w.n;
    }
    if (!strcmp(path, "/")) {
        form(&w, NULL);
    } else if (!strcmp(path, "/n")) {
        char ss[40] = "";
        field(query, "s", ss, sizeof ss);
        net_form(&w, ss, NULL);
    } else if (!strcmp(path, "/status")) status_page(&w);
    else if (!strcmp(path, "/favicon.ico")) status_line(&w, 404, "Content-Length: 0\r\n\r\n");
    else {
        // anything else (the phone's captive-portal checks: /hotspot-detect.html, /generate_204, /connecttest.txt …):
        // to the page, so the phone opens it as the network's sign-in page
        char loc[64];
        snprintf(loc, sizeof loc, "Location: %s/\r\nContent-Length: 0\r\n\r\n", portal_base());
        status_line(&w, 302, loc);
    }
    (void)n;
    return w.n;
}
