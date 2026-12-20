/* The null output (host builds): no device, the caller renders with eng_render(). The rate comes
 * from AKSTANDIN_RATE (default 48000). */
#include "output.h"

#include <stdlib.h>

int out_open(int *rate)
{
    const char *e = getenv("AKSTANDIN_RATE");
    *rate = e && atoi(e) > 0 ? atoi(e) : 48000;
    return 0;
}
int out_start(void) { return 0; }
void out_pause(int pause) { (void)pause; }
void out_close(void) {}
const char *out_name(void) { return "null"; }
