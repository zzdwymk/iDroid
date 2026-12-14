// SPDX-License-Identifier: GPL-3.0-or-later
// Original arm64 Darwin ABI veneers. Public trap interface, not libSystem code.
.text
.p2align 2
.globl _phase3_trap
_phase3_trap:
    mov x16, x0
    mov x0, x1
    mov x1, x2
    mov x2, x3
    mov x3, x4
    mov x4, x5
    mov x5, x6
    mov x6, x7
    svc #0x80
    ret

.globl _phase3_write
_phase3_write:
    mov x2, x1
    mov x1, x0
    mov x0, #2
    mov x16, #4
    svc #0x80
    cneg x0, x0, cs
    ret

.globl _phase3_exit
_phase3_exit:
    mov x16, #1
    svc #0x80
1:  b 1b
