// (the OS's own side of fig_console.h)
#pragma once
#include "fig_console.h"

extern volatile bool console_want_shot;
/// A command was handled: with the screen off the frame loop runs every app's on_frame once (an app's console command
/// usually leaves its work for on_frame, which otherwise doesn't run then: `notes add` while locked)
extern volatile bool console_poked;
extern volatile int console_want_rows[2];   // rows of the last shot to send again (the frame loop sends them)
extern volatile bool console_want_tone;
/// A setting whose value "get" never prints.
void console_secret(const char *key);
/// The settings console_secret named (the log ring redacts their values).
int console_secret_count(void);
const char *console_secret_at(int i);
void console_start(void);
