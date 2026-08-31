# ImplusOS BootManager

The second-stage boot manager for ImplusOS. Loaded by
**[BootLoader](https://github.com/ImplusOS/BootLoader)**, it reads the kernel
and driver/userland ELFs off disk (FAT32/ISO9660), sets up the AArch64
EL2→EL1 trampoline or the BIOS real-mode→long-mode trampoline, and hands off
to `Kernel_Main.ELF`.

This repository is a component of **[ImplusOS](https://github.com/ImplusOS)**,
a hobby operating system with a monolithic kernel, loadable driver modules,
a minimal freestanding C library, and a small graphical userland. It is not
meant to be built in isolation -- it is consumed as a checkout alongside
ImplusOS's other component repositories (see `Docs` for the full
architecture and `ImplusOS/Makefile` for how the pieces are wired together).

## Layout

```
BootManager/
├── Source/    All source for this component, structure preserved from ImplusOS
└── README.md  This file
```

## Build

Built via ImplusOS's top-level `make edk2_bootmanager` target -- there is
no standalone Makefile here since the EDK2 toolchain invocation is
orchestrated from the parent ImplusOS repository.

## License

MIT, matching the parent [ImplusOS](https://github.com/ImplusOS/ImplusOS) project.
