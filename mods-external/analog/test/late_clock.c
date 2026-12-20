#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int64_t __real_tgc_mono_ms(void);
int64_t __wrap_tgc_mono_ms(void) {
    int64_t extra = 0;
    const char *p = getenv("TG_TEST_CLOCK_FILE");
    if (p && *p) {
        FILE *f = fopen(p, "r");
        if (f) {
            long long v = 0;
            if (fscanf(f, "%lld", &v) == 1) extra = (int64_t)v;
            fclose(f);
        }
    }
    return __real_tgc_mono_ms() + (INT64_C(1) << 32) + extra;
}
