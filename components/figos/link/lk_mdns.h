// figOS Link's DNS-SD on the board (lk_mdns.c): a responder for the pairing window and a one-shot query. The simulator
// uses mDNSResponder (dns_sd) instead.
#pragma once
#include <stdbool.h>
#include <stdint.h>

/// Answers queries for _figlink-pair._tcp (instance, hostname.local, port, TXT v=1 fp=…) at ip until lk_mdns_stop.
bool lk_mdns_advertise(const char *instance, const char *hostname, uint16_t port, const char *fp, uint32_t ip);
/// Its socket (to select on; −1 when not advertising), and what to do when it's readable.
int lk_mdns_fd(void);
void lk_mdns_poll(void);
void lk_mdns_stop(void);
/// One query for _figlink._tcp, ms long: the addresses and ports of host apps whose TXT fp is fp (16 hex digits).
int lk_mdns_find(const char *fp, uint32_t *ips, uint16_t *ports, int max, int ms);
