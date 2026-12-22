// The name of a phone's app from its bundle id, for the apps phone_apps.c has no icon for. The phone doesn't send the
// name with a notification, only the id (firmware/stub keeps it with the message). Its test:
//   cc -DPHONE_NAMES_TEST boards/wp2/phone_names.c -o /tmp/names && /tmp/names
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "phone_names.h"

// ids whose own words don't say the name; any other's is read out of the id
static const char *const NAMES[][2] = {
    { "com.apple.AppStore", "App Store" }, { "com.apple.DocumentsApp", "Files" }, { "com.apple.facetime", "FaceTime" },
    { "com.apple.findmy", "Find My" }, { "com.apple.mobilenotes", "Notes" }, { "com.apple.mobileslideshow", "Photos" },
    { "com.apple.mobiletimer", "Clock" }, { "com.apple.Passbook", "Wallet" }, { "com.apple.Preferences", "Settings" },
    { "com.apple.ScreenTimeNotifications", "Screen Time" }, { "com.apple.tv", "TV" }, { "com.apple.VoiceMemos", "Voice Memos" },
    { "com.burbn.barcelona", "Threads" }, { "com.google.GoogleMobile", "Google" },
    { "com.google.ios.youtubemusic", "YouTube Music" }, { "com.openai.chat", "ChatGPT" }, { "com.ubercab.UberClient", "Uber" },
};
// words of an id that name no app: the one before is taken
static const char *const NOT_A_NAME[] = { "ios", "iphone", "iphoneclient", "ipad", "app", "apps", "mobile", "client",
                                          "main", "prod", "production", "release", "appstore", "inhouse" };

static bool names_it(const char *w, size_t n)
{
    bool letters = false;
    for (size_t i = 0; i < n; i++) letters |= !isdigit((unsigned char)w[i]);
    for (size_t i = 0; i < sizeof NOT_A_NAME / sizeof *NOT_A_NAME; i++)
        if (strlen(NOT_A_NAME[i]) == n && !strncasecmp(w, NOT_A_NAME[i], n)) return false;
    return letters;
}

void phone_name(const char *id, char *out, size_t cap)
{
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++)
        if (!strcasecmp(id, NAMES[i][0])) { snprintf(out, cap, "%s", NAMES[i][1]); return; }
    // the last word that names something, the first ("com", "ru") never while there's another
    const char *best = NULL, *first = strchr(id, '.');
    if (!first) { out[0] = 0; return; }          // no id: the stock keeps only the end of one over 64 bytes
    size_t len = 0;
    for (const char *w = first + 1; ; ) {
        size_t n = strcspn(w, ".");
        if (n && (!best || names_it(w, n))) { best = w; len = n; }
        if (!w[n]) break;
        w += n + 1;
    }
    snprintf(out, cap, "%.*s", (int)len, best ? best : "");
    for (char *c = out; *c; c++) if (*c == '-' || *c == '_') *c = ' ';
    out[0] = (char)toupper((unsigned char)out[0]);
}

#ifdef PHONE_NAMES_TEST
#include <assert.h>
int main(void)
{
    static const char *const T[][2] = {
        { "com.spotify.client", "Spotify" }, { "com.google.chrome.ios", "Chrome" }, { "com.google.Maps", "Maps" },
        { "com.apple.Passbook", "Wallet" }, { "com.apple.Health", "Health" }, { "com.netflix.Netflix", "Netflix" },
        { "tv.twitch", "Twitch" }, { "ru.my-bank.mobile", "My bank" }, { "com.example.app", "Example" },
        { "com.foo.123456", "Foo" }, { "e", "" }, { "com.app", "App" }, { "com.", "" }, { "", "" },
    };
    char s[24];
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        phone_name(T[i][0], s, sizeof s);
        if (strcmp(s, T[i][1])) { printf("%s: \"%s\", not \"%s\"\n", T[i][0], s, T[i][1]); return 1; }
    }
    char tiny[4];
    phone_name("com.netflix.Netflix", tiny, sizeof tiny);
    assert(!strcmp(tiny, "Net"));
    puts("ok");
}
#endif
