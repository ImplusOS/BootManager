BITS 32
%include "Stage2_Constants.inc"

section .text.entry
global _start
extern bootmanager_bios_main
extern __image_size
extern __bss_start
extern __bss_end

; void _start(BIOS_BOOT_PARAMS *params). The loader reads the header after the
; jump to learn how much to load.
_start:
    jmp short start
    align 4, db 0
    dd BIOS_BOOTMANAGER_MAGIC
    dd __image_size

start:
    cld
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb

    mov eax, cr0
    and eax, ~((1 << 2) | (1 << 3))     ; EM, TS: the x87 is used
    or eax, 1 << 1                      ; MP
    mov cr0, eax
    fninit
    jmp bootmanager_bios_main
