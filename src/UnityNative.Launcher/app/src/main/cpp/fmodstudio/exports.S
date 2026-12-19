    .text
    .p2align 2

#define X(name, index)                                           \
    .globl name;                                                 \
    .type name, %function;                                       \
name:                                                            \
    adrp x16, unitynative_fmod_slots + 8 * index;                       \
    ldr x16, [x16, :lo12:unitynative_fmod_slots + 8 * index];           \
    br x16;                                                      \
    .size name, . - name;

#include "fmod_exports.inc"

    .section .note.GNU-stack, "", %progbits
