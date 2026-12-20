/* Audio output: AAudio on Android (output_aaudio.c); a null device elsewhere, where the host test
 * harness pulls the mix itself with eng_render(). */
#ifndef AK_OUTPUT_H
#define AK_OUTPUT_H

/* opens the device; *rate receives the mix rate. 0 on success */
int out_open(int *rate);
int out_start(void);
void out_pause(int pause);
void out_close(void);
const char *out_name(void);

#endif
