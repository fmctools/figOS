figOS notification source access and tap routing
================================================

This overlay adds a generic notification-routing capability to figOS. It does
not add a Quick Reply app, sample app, keyboard, or other app-specific UI.

What it does
------------
* Apps declare which phone-notification sources they want to handle.
* The user's grants are managed in Settings > Apps > <app> > Notifications.
* Grants are off by default. The user may allow all, selected requested sources,
  or none.
* When the user taps a notification, figOS selects an installed app that both
  requested and was granted that notification source.
* If multiple apps qualify for a source, the highest notification_priority
  wins. Equal priorities are resolved by registration order.
* Notifications with no phone-app identity are classified as Other apps.
* An explicit per-notification tap callback takes precedence over subscription
  routing. Otherwise, the selected app is opened, then receives the notification's
  source, title and body.
* If no app is granted that source, the notification is simply opened/dismissed
  using the source app's normal behavior (for phone-source cards this means no
  custom app is opened).

Important privacy/behavior boundary
----------------------------------
This permission controls which app receives a notification when the user taps
it. It is NOT a background notification listener. Notifications still arrive
and are displayed by figOS normally. Apps do not receive notification contents
on arrival or while running in the background; the callback runs only after a
user tap routes to that app.

Supported source tokens
-----------------------
messages, whatsapp, telegram, messenger, facebook, instagram, discord, gmail,
outlook, phone, other

Native C apps
-------------
Include figos.h. Declare sources on the app descriptor and implement the
callback. `on_open` should open/push the app's first screen. The callback runs
immediately after `on_open`; copy any strings that need to outlive the callback.

    static void my_open(void) {
        fig_nav_push(&MY_SCREEN, FIG_ENTER_PUSH);
    }

    static void my_notification(const fig_notification_t *n) {
        // n->source, n->source_name, n->title, n->text
        // Copy strings into app-owned state before returning if needed later.
    }

    const fig_app_t MY_APP = {
        .id = "replyapp",
        .name = "Reply App",
        .on_open = my_open,
        .notification_sources = FIG_NOTIFY_SOURCE_WHATSAPP |
                               FIG_NOTIFY_SOURCE_DISCORD,
        .notification_priority = 20,
        .on_notification = my_notification,
    };

For all sources, use `.notification_sources = FIG_NOTIFY_SOURCE_ALL`.
If an app has no `on_open`, it may implement its own screen/navigation in
`on_notification`; normally an app should provide `on_open`.

Installable WebAssembly apps
----------------------------
In the app's C source, include tools/wasm/figos_app.h and add these manifest
macros next to FIG_APP:

    FIG_APP("replyapp", "Reply App", "168BFF", "messages");
    FIG_NOTIFY_SOURCES("whatsapp,discord");
    FIG_NOTIFY_PRIORITY(20);

Use `FIG_NOTIFY_SOURCES("all")` to request all sources. Omit the source macro
to request none. Priority is optional and defaults to 0 (valid range -100..100).

Export an optional notification callback. It runs after the app's `enter`
export and only after the user has granted the matching source and tapped a
notification:

    FIG_EXPORT(notification) void notification(int source_bit) {
        char title[48], body[120], source_name[24];
        fig_notification_title(title, sizeof title);
        fig_notification_text(body, sizeof body);
        fig_notification_source_name(source_name, sizeof source_name);
        // Copy the values into app-owned state; render them in draw().
    }

`fig_notification_source()` also returns the source bit during the callback.
The `fig_notification_*` string imports NUL-terminate the output buffer and
return the original byte length (or -1 on error).

Settings behavior
-----------------
* An app with no declared sources has no Notifications row.
* An app requesting a subset sees only those sources in its Notifications
  page, each with an independent switch.
* An app requesting "all" sees an All notifications master switch plus the
  individual source switches. The master switch enables all when some or none
  are enabled, and disables all only when all are enabled.
* Access is stored per app ID. Uninstalling a WebAssembly app removes its saved
  notification grant. Updating the same app ID keeps only grants for sources
  the updated app still requests; grants for removed sources are discarded.

Build and test on the Linux simulator
-------------------------------------
1. Stop a running simulator with Ctrl+C.
2. Extract this overlay into the existing project directory (keep your own
   main/main.c compatibility shim; this ZIP intentionally does not contain
   main/ or apps/):

       cd ~/Downloads/figOS-wp2
       unzip -o ~/Downloads/figos-notification-access-sdk.zip -d .

3. Start/rebuild the simulator:

       bin/figos sim --profile cmf-watch-pro-2

4. Build a WebAssembly app that declares FIG_NOTIFY_SOURCES(...), then install
   it while the simulator remains open:

       bin/figos install path/to/replyapp.wasm

5. On the simulated watch, open Settings > Apps > Reply App > Notifications
   and grant the desired sources.
6. From a second terminal, send a test notification:

       cd ~/Downloads/figOS-wp2
       bin/figos dev phone-notify whatsapp "Alex|Hello from WhatsApp"

7. Tap the notification. The app opens and its notification callback receives
   the title/body. Check the terminal log:

       bin/figos dev log 40

The one-time simulator rebuild is needed because this ZIP changes native OS
and SDK code. Subsequent WebAssembly app installs/updates use `bin/figos
install` while the simulator is running and do not need a restart.

This simulator command injects a local test notification. It does not pair
with a phone or send/receive real WhatsApp messages.

Telling notifications apart
---------------------------
Inside notification() an app can also read fig_notification_id() (which one was
tapped; unique until the watch restarts) and fig_notification_time() (when the
phone got it, UTC seconds; 0 if unknown). Save them with the title if you reply
later. The phone never sees the watch's id: a companion has to match a reply by
source, title and time.
