// The saved Wi-Fi networks (net.h): up to NET_SAVED_MAX, newest first, in the system's settings. Slot 0 is the
// original pair, `ssid` and `pass` (what figos-board wifi and a product's setup write); slots 1… are `ssid.N` and
// `pass.N`. Every pass key is a console secret: `get` never prints it and the log ring redacts its value.
// Flash writes: call from a task whose stack is in internal RAM (the frame loop, the console), never the network's.
#include "net.h"

#include <stdio.h>
#include <string.h>

#include "console.h"
#include "settings.h"

static void keys(int i, char *ks, char *kp)
{
    if (i == 0) { strcpy(ks, "ssid"); strcpy(kp, "pass"); }
    else { snprintf(ks, 10, "ssid.%d", i); snprintf(kp, 10, "pass.%d", i); }
}

void net_saved_secrets(void)
{
    char ks[10], kp[10];
    static char names[NET_SAVED_MAX][10];              // console_secret keeps the pointer
    for (int i = 1; i < NET_SAVED_MAX; i++) { keys(i, ks, kp); strcpy(names[i], kp); console_secret(names[i]); }
}

bool net_saved_at(int i, char ssid[33], char pass[65])
{
    if (i < 0 || i >= NET_SAVED_MAX) return false;
    char ks[10], kp[10], s[40] = "";
    keys(i, ks, kp);
    if (!settings_get(ks, s, sizeof s) || !s[0] || strlen(s) > 32) return false;
    if (ssid) snprintf(ssid, 33, "%s", s);
    if (pass) { pass[0] = 0; char p[72] = ""; settings_get(kp, p, sizeof p); snprintf(pass, 65, "%s", p); memset(p, 0, sizeof p); }
    return true;
}

int net_saved_count(void)
{
    int n = 0;
    for (int i = 0; i < NET_SAVED_MAX; i++) if (net_saved_at(i, NULL, NULL)) n = i + 1;
    return n;
}

int net_saved_find(const char *ssid)
{
    char s[33];
    for (int i = 0; i < NET_SAVED_MAX; i++) if (net_saved_at(i, s, NULL) && !strcmp(s, ssid)) return i;
    return -1;
}

static bool put(int i, const char *ssid, const char *pass)
{
    char ks[10], kp[10];
    keys(i, ks, kp);
    // the password first: a slot never shows a network with another network's password
    bool ok = settings_set(kp, ssid && pass && pass[0] ? pass : NULL);
    return settings_set(ks, ssid && ssid[0] ? ssid : NULL) && ok;
}

/// Slot i taken out: the ones after it move up one.
static bool close_gap(int i)
{
    bool ok = true;
    char s[33], p[65];
    int k = i;
    for (; k < NET_SAVED_MAX - 1 && net_saved_at(k + 1, s, p); k++) ok = put(k, s, p) && ok;
    memset(p, 0, sizeof p);
    return put(k, NULL, NULL) && ok;                    // (the slots are contiguous: the last one moved is emptied)
}

bool net_saved_add(const char *ssid, const char *pass)
{
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || (pass && strlen(pass) > 64)) return false;
    bool ok = true;
    int at = net_saved_find(ssid);
    if (at == 0) return put(0, ssid, pass);           // the same network, maybe a new password
    if (at > 0) ok = close_gap(at);
    // every slot down one (the last falls off), then the new one first
    char s[33], p[65];
    for (int k = NET_SAVED_MAX - 2; k >= 0; k--)
        if (net_saved_at(k, s, p)) ok = put(k + 1, s, p) && ok;
    memset(p, 0, sizeof p);
    return put(0, ssid, pass) && ok;
}

bool net_saved_forget(int i)
{
    if (i < 0 || i >= NET_SAVED_MAX || !net_saved_at(i, NULL, NULL)) return false;
    return close_gap(i);
}

const char *net_why_str(net_why_t w)
{
    return w == NET_WHY_PASSWORD ? "Wrong password" : w == NET_WHY_NOT_FOUND ? "Not found" : "Couldn't connect";
}
