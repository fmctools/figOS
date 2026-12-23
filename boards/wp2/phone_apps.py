#!/usr/bin/env python3
"""The phone's apps whose notifications the watch names: writes phone_apps.c beside this (each app's name, colour and
icon, by the stock's app type). Run it again after a change here (needs resvg and Pillow, as tools/gen-app-icons.py,
whose rendering it uses); the output is committed.

  python3 boards/wp2/phone_apps.py SIMPLE_ICONS_DIR     # the icons/ folder of the npm package simple-icons 9.0.0 (CC0)

The types: cmf-watch-sdk docs/recon-cinder-stage3.md, "App types". The stock keeps no bundle id: every app not in its
list is type 0xFF, shown with a bell and a name read from its id (phone_names.c). For an icon, BUNDLES gives the types of apps few have to others: firmware/pack.py writes
their bundle ids over the stock's (an iPhone's notifications; the phone app of Android sends the type itself). To add
one: a line in BUNDLES and one in APPS, run this, build the firmware. Two sizes only (the card's and the reader's, the list's): the image lives in PSRAM."""
import importlib.util, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SIZES = (56, 36)
# type: (the bundle ids the stock's parser has for it, the one it gets). The parser compares as many characters as its
# own string has, so an id longer than the place is cut and still matches (it must stay unlike the others').
BUNDLES = {
    0x02: (['com.tencent.mqq', 'com.tencent.qq'], 'com.viber'),
    0x04: (['com.alipay.iphoneclient'], 'com.apple.reminders'),
    0x05: (['com.laiwang.DingTalk'], 'com.apple.mobilemail'),
    0x06: (['com.taobao.taobao4iphone'], 'com.tinyspeck.chatlyio'),
    0x07: (['com.nothing.watchmanager'], 'com.google.ios.youtube'),
    0x0B: (['com.truecaller'], 'com.linear.ios'),
    0x0E: (['com.imointernationalmemon.ios'], 'com.github.stormbreaker.prod'),
    0x0F: (['com.callapp.contacts '], 'com.apple.mobilecal'),
    0x10: (['com.bingo.livetalk '], 'com.vk.vkclient'),
    0x16: (['com.google.android.apps.googlevoice'], 'org.whispersystems.signal'),
    0x17: (['com.skype.skype'], 'com.microsoft.skype.teams'),
}
# Material Symbols (Apache-2.0), as figOS's own icons
CALL = ('M6.62 10.79c1.44 2.83 3.76 5.14 6.59 6.59l2.2-2.2c.27-.27.67-.36 1.02-.24 1.12.37 2.33.57 3.57.57.55 0 1 .45 1 1V20'
        'c0 .55-.45 1-1 1-9.39 0-17-7.61-17-17 0-.55.45-1 1-1h3.5c.55 0 1 .45 1 1 0 1.25.2 2.45.57 3.57.11.35.03.74-.25 1.02z')
CHAT = 'M12 3C6.5 3 2 6.7 2 11.2c0 2.6 1.5 4.9 3.8 6.4-.2 1.2-.9 2.4-2 3.4 2 0 3.900-.7 5.300-1.900.9.2 1.900.3 2.900.3 5.500 0 10-3.700 10-8.200S17.500 3 12 3z'
BELL = 'M12 22c1.100 0 2-.9 2-2h-4c0 1.100.9 2 2 2zm6-6v-5c0-3.070-1.630-5.640-4.500-6.320V4c0-.83-.67-1.500-1.500-1.500s-1.500.67-1.500 1.500v.68C7.640 5.360 6 7.920 6 11v5l-2 2v1h16v-1l-2-2z'
MAIL = 'M20 4H4c-1.100 0-2 .9-2 2v12c0 1.100.9 2 2 2h16c1.100 0 2-.9 2-2V6c0-1.100-.9-2-2-2zm0 4l-8 5-8-5V6l8 5 8-5z'
EVENT = 'M17 12h-5v5h5zM16 1v2H8V1H6v2H5c-1.100 0-2 .9-2 2v14c0 1.100.9 2 2 2h14c1.100 0 2-.9 2-2V5c0-1.100-.9-2-2-2h-1V1zm3 18H5V8h14z'
DONE = 'M12 2C6.480 2 2 6.480 2 12s4.480 10 10 10 10-4.480 10-10S17.520 2 12 2zm-2 15l-5-5 1.410-1.410L10 14.170l7.590-7.590L19 8z'
# id, name, disc, glyph, the icon (a Simple Icons name or a path on a 24 × 24 grid), its types
APPS = [
    ('messages', 'Messages', '34C759', 'FFFFFF', CHAT, [0x00]),
    ('wechat', 'WeChat', '07C160', 'FFFFFF', 'wechat', [0x01]),
    ('whatsapp', 'WhatsApp', '25D366', 'FFFFFF', 'whatsapp', [0x08, 0x0A]),
    ('snapchat', 'Snapchat', 'FFFC00', '2B2930', 'snapchat', [0x09]),
    ('telegram', 'Telegram', '26A5E4', 'FFFFFF', 'M23.910 3.790L20.300 20.840c-.25 1.210-.98 1.500-2 .94l-5.500-4.070-2.660 2.570c-.3.3-.55.560-1.100.560-.72 0-.6-.27-.84-.95L6.300 13.700l-5.450-1.700c-1.180-.35-1.190-1.160.26-1.750l21.260-8.200c.97-.43 1.900.24 1.530 1.730z', [0x0C]),
    ('messenger', 'Messenger', '00B2FF', 'FFFFFF', 'messenger', [0x0D]),
    ('facebook', 'Facebook', '1877F2', 'FFFFFF', 'M14 13.500h2.500l1-4H14v-2c0-1.030 0-2 2-2h1.500V2.140C17.170 2.100 15.940 2 14.640 2 11.930 2 10 3.660 10 6.700v2.800H7v4h3V22h4z', [0x11]),
    ('instagram', 'Instagram', 'E4405F', 'FFFFFF', 'instagram', [0x12]),
    ('tiktok', 'TikTok', '2B2930', 'FFFFFF', 'tiktok', [0x13]),
    ('line', 'LINE', '00C300', 'FFFFFF', 'line', [0x14]),
    ('discord', 'Discord', '5865F2', 'FFFFFF', 'discord', [0x15]),
    ('twitter', 'X (Twitter)', '1DA1F2', 'FFFFFF', 'twitter', [0x19]),
    ('gmail', 'Gmail', 'EA4335', 'FFFFFF', 'gmail', [0x1B]),
    ('outlook', 'Outlook', '0078D4', 'FFFFFF', 'microsoftoutlook', [0x1D]),
    ('viber', 'Viber', '7360F2', 'FFFFFF', 'viber', [0x02]),
    ('reminders', 'Reminders', 'FF9500', 'FFFFFF', DONE, [0x04]),
    ('mail', 'Mail', '1D7CF2', 'FFFFFF', MAIL, [0x05]),
    ('slack', 'Slack', '4A154B', 'FFFFFF', 'slack', [0x06]),
    ('youtube', 'YouTube', 'FF0000', 'FFFFFF', 'youtube', [0x07]),
    ('linear', 'Linear', '5E6AD2', 'FFFFFF', 'linear', [0x0B]),
    ('github', 'GitHub', '2B2930', 'FFFFFF', 'github', [0x0E]),
    ('calendar', 'Calendar', 'FF3B30', 'FFFFFF', EVENT, [0x0F]),
    ('vk', 'VK', '0077FF', 'FFFFFF', 'vk', [0x10]),
    ('signal', 'Signal', '3A76F0', 'FFFFFF', 'signal', [0x16]),
    ('teams', 'Teams', '6264A7', 'FFFFFF', 'microsoftteams', [0x17]),
    ('phone', 'Phone', '34C759', 'FFFFFF', CALL, [0xFD]),
    ('other', 'Notification', '5F6368', 'FFFFFF', BELL, []),
]


def patches():
    """The stock's bundle ids and what goes over each, NUL-padded to its place (firmware/pack.py)."""
    out = []
    for olds, new in BUNDLES.values():
        for old in olds:
            cut = new[:len(old)]
            out.append((b'\0' + old.encode() + b'\0', b'\0' + cut.encode().ljust(len(old) + 1, b'\0')))
    # Apple Health's type (0x29) is also the watch's own health reminders', which board.c leaves to the stock: an id no
    # app has makes it one of the others (0xFF)
    out.append((b'\0com.apple.Health\0', b'\0' + b'-' * 16 + b'\0'))
    return out


# the ones an app can ask to be handed (include/fig_notifications.h); the rest count as "other"
SOURCES = {'messages', 'whatsapp', 'telegram', 'messenger', 'facebook', 'instagram', 'discord', 'gmail', 'outlook', 'phone'}


def main():
    spec = importlib.util.spec_from_file_location('gen', os.path.join(HERE, '../../tools/gen-app-icons.py'))
    gen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gen)
    icons = sys.argv[1]
    out = ['// generated by boards/wp2/phone_apps.py (glyphs: Simple Icons 9.0.0, CC0; Material Symbols, Apache-2.0): do not edit',
           '#include "figos.h"', '#include "phone_apps.h"', '']
    total, cases = 0, []
    for id, name, disc, glyph, icon, types in APPS:
        path = icon if icon[0] == 'M' else re.search(r' d="([^"]+)"', open(os.path.join(icons, icon + '.svg')).read())[1]
        # the 24-unit grid at 108 of the disc's 192: its corners stay inside the disc
        svg = f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 192 192"><path fill="#fff" transform="translate(42 42) scale(4.5)" d="{path}"/></svg>'
        masks = []
        for s in SIZES:
            x, y, w, h, px = gen.crop(gen.render(svg, s), s)
            total += len(px)
            out.append(f'static const uint8_t {id}_{s}[{len(px)}] = {{')
            out += ['    ' + ','.join(str(v) for v in px[i:i + 32]) + ',' for i in range(0, len(px), 32)] + ['};']
            masks.append(f'{{ {s}, {{ {x}, {y}, {w}, {h}, {id}_{s} }}, {{ 0 }} }}')
        source = f', .notification_source = FIG_NOTIFY_SOURCE_{id.upper()}' if id in SOURCES else ''
        out += [f'static const fig_app_icon_t {id}_icon = {{ .disc = 0x{disc}, .glyph = 0x{glyph}, .nm = {len(SIZES)}, .mask = {{ {", ".join(masks)} }} }};',
                f'static const fig_app_t app_{id} = {{ .id = "phone.{id}", .name = "{name}", .seed = 0x{disc}, .icon = FIG_ICON_NOTIFICATIONS, .icon_image = &{id}_icon{source} }};', '']
        cases += [f'    case 0x{t:02X}: return &app_{id};' for t in types]
    out += ['const fig_app_t *phone_app(uint8_t type)', '{', '    switch (type) {'] + cases + ['    }', '    return &app_other;', '}', '']
    open(os.path.join(HERE, 'phone_apps.c'), 'w').write('\n'.join(out))
    print(f'{len(APPS)} apps, {total / 1024:.1f} KB of masks')


if __name__ == '__main__':
    main()
