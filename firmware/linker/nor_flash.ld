/* Minimal ARM7TDMI linker script for the CANcase XL open-fw image.
 *
 * MEMORY-MAP CORRECTION (fwloader.py docstring): the boot code downloads
 * the image into the REMAPPED SRAM window at 0x15000 (RAM-only, nothing
 * writes flash; NOR moves away after the AT91R40008 remap). SRAM spans
 * 0x0..0x40000 (256K) after remap. The fwloader also uses 0x30000 as a
 * staging area, so our .data/.bss live at 0x30000 and the stack top is
 * the SRAM end. startup.S copy/zero stays (harmless, same RAM).
 * TODO: fwloader expects plain load-and-run; pad/align like the OEM image
 * if a discrepancy shows up on hardware. */
ENTRY(_start)
MEMORY
{
  image (rx)  : ORIGIN = 0x00015000, LENGTH = 108K   /* remapped SRAM      */
  /* v1.07 RAM MAP (taken from fw/linker.ld):
   *  - 0x30000..0x34000 = fwloader staging (every download writes there!)
   *  - 0x38000..        = original FW area (ASSERT there: off-limits)
   *  - free: ~0x19000..0x2FFFF  -> our .data/.bss + stack go here.
   *    Previously: bss @0x30000 (in the staging area; downloads corrupted bss ->
   *    intermittent hangs) and stack top @0x40000 (original FW area;
   *    the 0x38000 BSS attempt hung within 5 s - consistent!). */
  sram (rwx) : ORIGIN = 0x00024000, LENGTH = 12K    /* ends exactly @0x30000 */
}
SECTIONS
{
  .text : {
    KEEP(*(.entry))
    *(.text*)
    *(.rodata*)
  } > image

  .data : {
    __data_start = .;
    *(.data*)
    __data_end = .;
  } > sram AT> image
  __data_load_start = LOADADDR(.data);

  .bss (NOLOAD) : {
    __bss_start = .;
    *(.bss*)
    *(COMMON)
    __bss_end = .;
  } > sram

  __stack_top = ORIGIN(sram) + LENGTH(sram);
}
