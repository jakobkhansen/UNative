    .text
    .p2align 2

    .globl darwin_sprintf
    .hidden darwin_sprintf
    .type darwin_sprintf, %function
darwin_sprintf:
    mov x2, sp
    b darwin_sprintf_impl
    .size darwin_sprintf, . - darwin_sprintf

    .globl darwin_sscanf
    .hidden darwin_sscanf
    .type darwin_sscanf, %function
darwin_sscanf:
    mov x2, sp
    b darwin_sscanf_impl
    .size darwin_sscanf, . - darwin_sscanf

    .globl darwin_fcntl
    .hidden darwin_fcntl
    .type darwin_fcntl, %function
darwin_fcntl:
    mov x2, sp
    b darwin_fcntl_impl
    .size darwin_fcntl, . - darwin_fcntl

    .section .note.GNU-stack, "", %progbits
