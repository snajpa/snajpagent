/* SPDX-License-Identifier: GPL-2.0-only */
/* BIOS test guest: key 'a' paints two separate changes; 'b' paints a third. */
.code16
.global _start
_start:
    xor %ax, %ax
    mov %ax, %ss
    mov $0x7c00, %sp
    sti
    mov $0x13, %ax
    int $0x10
    mov $0xa000, %ax
    mov %ax, %es
    cld
    mov $1, %al
    out %al, $0xe9
key:
    xor %ax, %ax
    int $0x16
    cmp $'a', %al
    jne next
    mov $(320*30+40), %di
    call paint
    xor %ah, %ah
    int $0x1a
    mov %dx, %bx
wait_tick:
    xor %ah, %ah
    int $0x1a
    sub %bx, %dx
    cmp $10, %dx
    jb wait_tick
    mov $(320*60+100), %di
    call paint
    jmp key
next:
    cmp $'c', %al
    jne third
    /* Faster than the selected watch interval. Start at the top left. */
    xor %si, %si
burst:
    mov %si, %di
    call paint
    xor %ah, %ah
    int $0x1a
    mov %dx, %bx
pause:
    xor %ah, %ah
    int $0x1a
    sub %bx, %dx
    cmp $2, %dx
    jb pause
    add $8, %si
    cmp $96, %si
    jb burst
    jmp key
third:
    cmp $'b', %al
    jne key
    mov $(320*100+80), %di
    call paint
    jmp key
paint:
    mov $4, %al
    mov $8, %dx
row:
    mov $8, %cx
    rep stosb
    add $312, %di
    dec %dx
    jnz row
    ret
.org 510
.word 0xaa55
