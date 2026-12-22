@ startup.S, minimal ARM7TDMI crt0 for the CANcase XL open-fw image.
@ The device boot code (0x0..0x15000, not part of this image) brings up the
@ remap and hands control to 0x15000 in the remapped SRAM window
@ also sets the stack pointers; we set our own at the SRAM end (0x40000).
        .arm
        .section .entry, "ax"
        .global _start
_start:
        /* stack pointers: system-mode stack at top of SRAM */
        ldr     r0, =__stack_top
        @ v2 (9.54): mask IRQ *and* FIQ at the CPU. We are a pure polling
        @ firmware; the SJA IER (0xA7, proven recipe) raises interrupts and
        @ the AIC/vector table at 0x0 still belongs to the BOOT CODE -- an
        @ IRQ would jump into bootcode handlers with our stack and kill
        @ the image (proven: first flash died to bootcode, requery got
        @ "bootcode: cmd not implemented"). I-bit=0x80, F-bit=0x40.
        msr     cpsr_c, #0xDF          @ system mode (0x1F) | I | F = masked
        mov     sp, r0
        msr     cpsr_c, #0xD2          @ IRQ mode (0x12) | I | F, own stack
        mov     sp, r0
        sub     sp, sp, #0x100         @ small IRQ stack below sys stack
        msr     cpsr_c, #0xDF          @ back to system mode, still masked

        /* copy .data from NOR (LMA) to SRAM (VMA) */
        ldr     r0, =__data_load_start
        ldr     r1, =__data_start
        ldr     r2, =__data_end
1:      cmp     r1, r2
        ldrlo   r3, [r0], #4
        strlo   r3, [r1], #4
        blo     1b

        /* zero .bss */
        ldr     r1, =__bss_start
        ldr     r2, =__bss_end
        mov     r3, #0
2:      cmp     r1, r2
        strlo   r3, [r1], #4
        blo     2b

        bl      main
3:      b       3b                      @ main never returns

        .ltorg
