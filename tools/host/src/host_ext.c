// The registry of apps' host extensions (host_ext.h).
#include <stdio.h>
#include "host_ext.h"

#define MAXEXT 8
static const host_ext_t *ext[MAXEXT];
static int next;

void host_ext_register(const host_ext_t *e)
{
    if (next < MAXEXT) ext[next++] = e;
    else fprintf(stderr, "host: more than %d extensions; %s left out\n", MAXEXT, e->name);
}

bool host_ext_command(const char *cmd, const char *args, const char *line)
{
    for (int i = 0; i < next; i++) if (ext[i]->command && ext[i]->command(cmd, args, line)) return true;
    return false;
}

const char *host_ext_tag(void)
{
    for (int i = 0; i < next; i++) if (ext[i]->tag) return ext[i]->tag();
    return "-";
}

void host_ext_report(void) { for (int i = 0; i < next; i++) if (ext[i]->report) ext[i]->report(); }
void host_ext_wheel(float d) { for (int i = 0; i < next; i++) if (ext[i]->wheel) ext[i]->wheel(d); }

int host_ext_sheet(const char *path)
{
    for (int i = 0; i < next; i++) if (ext[i]->sheet) return ext[i]->sheet(path);
    return -1;
}
