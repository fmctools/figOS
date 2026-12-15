// The benchmark on this computer: host_main FILE.wasm MODE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
int bench_run(const uint8_t *wasm, uint32_t len, const char *mode);
int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    static uint8_t b[1 << 20];
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    return bench_run(b, (uint32_t)n, argv[2]);
}
