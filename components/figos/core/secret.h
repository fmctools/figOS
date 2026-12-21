// The system's secret store: blobs by key in their own NVS namespace ("figsec"), apart from settings, which
// every app shares. The settings API and the console never reach it (`get` reads settings only). figOS Link keeps the
// device's identity key and its paired hosts here. On a development board flash isn't encrypted, so this is access
// control between apps, not protection from someone with the board and a cable (release boards would need flash encryption).
// Writes are flash writes: call from the frame loop (a task whose stack is in internal RAM), never the network task.
// (The CMF watch has no NVS: boards/wp2/board.c keeps them in the apps' store, under an owner of their own.)
#pragma once
#include <stdbool.h>
#include <stddef.h>

/// Reads key into buf (cap bytes); its length, or −1 when it isn't set (or is bigger than cap).
int secret_get(const char *key, void *buf, size_t cap);
bool secret_set(const char *key, const void *buf, size_t n);
bool secret_erase(const char *key);   // true when it's gone (or was never there)
