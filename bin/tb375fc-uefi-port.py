#!/usr/bin/env python3
"""Derive MT6897Pkg + tb375fcPkg from the TB365FC (MT6835) Mu-Silicium tree.

Reference: LittleStar-OuO/uefi-tb365fc 432ddec (Silicon/MediaTek/MT6835Pkg, Platforms/Lenovo/tb365fcPkg).
TB375FC facts: docs/hardware.md. Run in the Mu checkout (work/uefi/mu-tb375fc); idempotent.

Differences from TB365FC, and why:
  - GICv3 GICD 0x0c400000 / GICR 0x0c440000 (device FDT).
  - No watchdog write in SEC: stage0 arms TOPRGU (LK mode bits kept) and its expiry is the way
    back to LOS. MT6835's DisableWatchDogTimer() writes KEY with EN=0 -- would remove the safety net.
  - Memory: only the block stage0/XNU already use, 0x130000000-0x23bc00000 (LOS /proc/iomem's
    largest System RAM run). FD at its start; nothing else is given to UEFI.
  - Framebuffer: OVL0 L1 0xfd647000, 2944x1840x32, pitch 11776 (stage0 clears it and turns the
    per-pixel alpha off before the jump).
  - No PMIC wrapper / keypad / UART drivers yet (MT6897 pwrap not verified); console = framebuffer.
"""
import re, shutil, sys
from pathlib import Path

root = Path(sys.argv[1] if len(sys.argv) > 1 else '.').resolve()
mtk = root / 'Silicon/MediaTek'
plat = root / 'Platforms/Lenovo'
FDT = Path(sys.argv[2]) if len(sys.argv) > 2 else None


def copytree(src, dst, renames):
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)
    for p in sorted(dst.rglob('*'), key=lambda p: -len(p.parts)):
        name = p.name
        for a, b in renames:
            name = name.replace(a, b)
        if name != p.name:
            p.rename(p.with_name(name))
    for p in dst.rglob('*'):
        if p.is_file() and p.suffix in ('.c', '.h', '.inf', '.dsc', '.inc', '.dec', '.fdf', '.py', '.S', '.md'):
            t = p.read_text(errors='replace')
            for a, b in renames:
                t = t.replace(a, b)
            p.write_text(t)


def sub(path, old, new, count=1):
    t = path.read_text()
    if old not in t:
        sys.exit(f'{path}: pattern not found: {old[:60]!r}')
    path.write_text(t.replace(old, new, count))


# ---- SoC package
soc = mtk / 'MT6897Pkg'
copytree(mtk / 'MT6835Pkg', soc, [('MT6835', 'MT6897'), ('mt6835', 'mt6897')])
inc = soc / 'MT6897Pkg.dsc.inc'
sub(inc, 'PcdGicDistributorBase|0x0C000000', 'PcdGicDistributorBase|0x0C400000')
sub(inc, 'PcdGicRedistributorsBase|0x0C040000', 'PcdGicRedistributorsBase|0x0C440000')
sub(inc, 'PcdClusterCount|2', 'PcdClusterCount|1')
t = inc.read_text()
t = re.sub(r'PcdSmbiosProcessorModel\|"[^"]*"', 'PcdSmbiosProcessorModel|"MediaTek (TM) Dimensity 8300 / MT8792"', t)
t = re.sub(r'PcdAcpiDefaultOemRevision\|0x[0-9A-Fa-f]+', 'PcdAcpiDefaultOemRevision|0x6897', t)
inc.write_text(t)
sec = soc / 'Library/PlatformSecLib/PlatformSec.c'
sub(sec, '''  // Disable WatchDog Timer
  DisableWatchDogTimer ();
}''', '''  // TB375FC: leave TOPRGU alone. stage0 armed it (LK mode bits kept); its expiry returns to LOS.
}''')

# ---- Platform package
pk = plat / 'tb375fcPkg'
copytree(plat / 'tb365fcPkg', pk, [('tb365fc', 'tb375fc'), ('Tb365fc', 'Tb375fc'), ('TB365FC', 'TB375FC'),
                                   ('MT6835', 'MT6897')])
dsc = pk / 'tb375fc.dsc'
t = dsc.read_text()
t = t.replace('PcdSystemMemoryBase|0x40000000', 'PcdSystemMemoryBase|0x130000000')
t = t.replace('PcdCPUCoresStackBase|0x41400000', 'PcdCPUCoresStackBase|0x131400000')
t = t.replace('PcdFrameBufferWidth|1600', 'PcdFrameBufferWidth|2944')
t = t.replace('PcdFrameBufferHeight|2560', 'PcdFrameBufferHeight|1840')
t = re.sub(r'PLATFORM_GUID\s*=\s*[0-9A-F-]+', 'PLATFORM_GUID                  = 5B8E2F31-7C4D-4A96-9E27-1D3F6A8C4B05', t)
# console on the framebuffer; no MT6835 UART, PMIC keys
t = t.replace('SerialPortLib|MT6897Pkg/Library/UartSerialPortLib/UartSerialPortLib.inf',
              'SerialPortLib|SiliciumPkg/Library/FrameBufferSerialPortLib/FrameBufferSerialPortLib.inf')
t = t.replace('  KeypadDeviceLib|tb375fcPkg/Library/KeypadDeviceLib/KeypadDeviceLib.inf\n', '')
t = t.replace('  SiliciumPkg/Drivers/KeypadDeviceDxe/KeypadDeviceDxe.inf\n  SiliciumPkg/Drivers/KeypadDxe/KeypadDxe.inf\n', '')
dsc.write_text(t)
for inc_name in ('DXE.inc', 'APRIORI.inc'):
    p = pk / 'Include' / inc_name
    lines = [l for l in p.read_text().splitlines()
             if not any(k in l for k in ('PmicWrapperDxe', 'KeypadDeviceDxe', 'KeypadDxe', 'reads the PMIC keys'))]
    p.write_text('\n'.join(lines) + '\n')
shutil.rmtree(pk / 'Library/KeypadDeviceLib', ignore_errors=True)
# UniXNU payload FAT (192 MiB) does not fit boot_a raw: stage0 carries it LZMA-compressed with a 16-byte
# 'TBLZ' wrapper (magic, uncompressed size, compressed size, 0; bin/tb375fc-uefi-build.sh), and
# BootRamdiskDxe expands it with MdeModulePkg's LZMA decoder (the one firmware volumes use).
rd = pk / 'Drivers/BootRamdiskDxe'
sub(rd / 'BootRamdiskDxe.c', '''STATIC
EFI_STATUS
PublishPayload (''', '''RETURN_STATUS EFIAPI LzmaUefiDecompressGetInfo (CONST VOID *, UINT32, UINT32 *, UINT32 *);
RETURN_STATUS EFIAPI LzmaUefiDecompress (CONST VOID *, UINTN, VOID *, VOID *);

STATIC
EFI_STATUS
PublishBuffer (
  IN UINT64  Start,
  IN UINT64  End
  );

/* TB375FC: 'TBLZ' wrapper + LzmaCompress stream (see bin/tb375fc-uefi-port.py) */
STATIC
EFI_STATUS
PublishLzmaPayload (
  IN UINT64  Start,
  IN UINT64  End
  )
{
  UINT32                Want, Packed, DestinationSize, ScratchSize;
  EFI_PHYSICAL_ADDRESS  Destination = 0, Scratch = 0;
  EFI_STATUS            Status;

  Want   = ReadUnaligned32 ((VOID *)(UINTN)(Start + 4));
  Packed = ReadUnaligned32 ((VOID *)(UINTN)(Start + 8));
  if ((Packed == 0) || ((UINT64)Packed > End - Start - 16)) {
    DiagInfo ("lzma payload size %x bad", Packed);
    return EFI_INVALID_PARAMETER;
  }
  Status = LzmaUefiDecompressGetInfo ((VOID *)(UINTN)(Start + 16), Packed, &DestinationSize, &ScratchSize);
  if (EFI_ERROR (Status) || (DestinationSize != Want) || (DestinationSize % RAM_BLOCK_SIZE) != 0) {
    DiagInfo ("lzma payload info %r dest=%x want=%x", Status, DestinationSize, Want);
    return EFI_INVALID_PARAMETER;
  }
  Status = gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, EFI_SIZE_TO_PAGES (DestinationSize), &Destination);
  if (!EFI_ERROR (Status)) {
    Status = gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, EFI_SIZE_TO_PAGES (ScratchSize), &Scratch);
  }
  if (EFI_ERROR (Status)) {
    DiagInfo ("lzma payload alloc %r", Status);
    return Status;
  }
  Status = LzmaUefiDecompress ((VOID *)(UINTN)(Start + 16), Packed, (VOID *)(UINTN)Destination, (VOID *)(UINTN)Scratch);
  gBS->FreePages (Scratch, EFI_SIZE_TO_PAGES (ScratchSize));
  if (EFI_ERROR (Status)) {
    DiagInfo ("lzma payload decode %r", Status);
    gBS->FreePages (Destination, EFI_SIZE_TO_PAGES (DestinationSize));
    return Status;
  }
  DEBUG ((DEBUG_INFO, "TB375FCRD: lzma payload %x -> %x bytes at %lx\\n", Packed, DestinationSize, Destination));
  return PublishBuffer (Destination, Destination + DestinationSize);
}

STATIC
EFI_STATUS
PublishPayload (''')
sub(rd / 'BootRamdiskDxe.c', '''  if ((End - Start >= COMPRESSED_PAYLOAD_HEADER_SIZE) &&
      (ReadUnaligned32 ((VOID *)(UINTN)Start) == COMPRESSED_PAYLOAD_MAGIC))''', '''  if ((End - Start >= 16) && (ReadUnaligned32 ((VOID *)(UINTN)Start) == SIGNATURE_32 ('T', 'B', 'L', 'Z'))) {
    return PublishLzmaPayload (Start, End);
  }

  if ((End - Start >= COMPRESSED_PAYLOAD_HEADER_SIZE) &&
      (ReadUnaligned32 ((VOID *)(UINTN)Start) == COMPRESSED_PAYLOAD_MAGIC))''')
# PublishEmbeddedPayload pre-checks the XNUZ magic itself; let TBLZ through and log what is there
# (devloop 20261108T132422Z: the payload was copied but never looked at).
sub(rd / 'BootRamdiskDxe.c', '''  if (ReadUnaligned32 ((VOID *)(UINTN)Region.Address) != COMPRESSED_PAYLOAD_MAGIC) {
    return EFI_NOT_FOUND;
  }''', '''  DiagInfo ("payload window %lx magic %08x", (UINT64)Region.Address, ReadUnaligned32 ((VOID *)(UINTN)Region.Address));
  if ((ReadUnaligned32 ((VOID *)(UINTN)Region.Address) != COMPRESSED_PAYLOAD_MAGIC) &&
      (ReadUnaligned32 ((VOID *)(UINTN)Region.Address) != SIGNATURE_32 ('T', 'B', 'L', 'Z'))) {
    return EFI_NOT_FOUND;
  }''')
t = dsc.read_text()
t = t.replace('  tb375fcPkg/Drivers/BootRamdiskDxe/BootRamdiskDxe.inf\n',
              '  tb375fcPkg/Drivers/BootRamdiskDxe/BootRamdiskDxe.inf {\n    <LibraryClasses>\n'
              '      NULL|MdeModulePkg/Library/LzmaCustomDecompressLib/LzmaCustomDecompressLib.inf\n'
              # the LZMA constructor registers with ExtractGuidedSectionLib; the platform default here is the
              # PrePi one, which records handlers in a HOB and ASSERTs in DXE (devloop 20261108T131749Z)
              '      ExtractGuidedSectionLib|MdePkg/Library/DxeExtractGuidedSectionLib/DxeExtractGuidedSectionLib.inf\n'
              '  }\n', 1)
dsc.write_text(t)
# No raw window: stale DRAM there must never be published as a FAT volume; only TBLZ/XNUZ are accepted.

# Memory map: only proven-free DRAM, the framebuffer, the GIC.
mm = pk / 'Library/MemoryMapLib/MemoryMapLib.c'
t = mm.read_text()
start = t.index('gMemoryDescriptor[] = {')
end = t.index('};', start)
regions = '''gMemoryDescriptor[] = {
  // TB375FC (MT6897): UEFI gets only the DRAM run stage0/XNU already use (LOS /proc/iomem
  // 0x130000000-0x23bbfffff, no reserved holes). Everything else stays undeclared.
  {"UEFI FD",            0x130000000, 0x00400000, AddMem, SYS_MEM, SYS_MEM_CAP, BsCode, WRITE_BACK},
  // Stack and heap stay where the first UEFI boots ran (devloop 20261108T104829Z): with the stack
  // at 0x140400000 the firmware never reached DXE (20261108T130003Z / 130350Z, no log at all).
  {"Boot Payload Low",   0x130400000, 0x01000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"UEFI Stack",         0x131400000, 0x00040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"DXE Heap",           0x131440000, 0xCEBC0000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK},
  // UniXNU payload ('TBLZ' LZMA FAT) copied by stage0 (payload entry "fat"); BootRamdiskDxe expands it
  {"Boot Payload",       0x200000000, 0x10000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"DDR High",           0x210000000, 0x2BC00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK},
  // OVL0 L1, 2944x1840x32 (pitch 11776); stage0 cleared it and turned its per-pixel alpha off
  {"Display Reserved",   0xFD647000, 0x014AA000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH_XN},
  // Register Regions (TB375FC device tree)
  {"GIC Distributor",    0x0C400000, 0x00040000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"GIC Redistributor",  0x0C440000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"UFS Host",           0x112B0000, 0x00003000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"TOPRGU",             0x1C00A000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
'''
t = t[:start] + regions + t[end:]
t = t.replace('#define TB375FC_FD_BASE            0x40000000ULL', '#define TB375FC_FD_BASE            0x130000000ULL')
t = t.replace('#define TB375FC_FD_AREA_END        0x47C00000ULL', '#define TB375FC_FD_AREA_END        0x200000000ULL')
# the FD-relative fixup keeps the low 16 MiB window; "Boot Payload" is the fixed high one above
t = t.replace('AsciiStrCmp (Region->Name, "Boot Payload") == 0', 'AsciiStrCmp (Region->Name, "Boot Payload Low") == 0')
mm.write_text(t)

# Diagnostics DXE (devices/tb375fc/uefi/Tb375fcDiagDxe): watchdog lifetime, shots + log to mrdump.
diag_src = Path(__file__).resolve().parent.parent / 'devices/tb375fc/uefi/Tb375fcDiagDxe'
shutil.copytree(diag_src, pk / 'Drivers/Tb375fcDiagDxe', dirs_exist_ok=True)
t = dsc.read_text()
DIAG = 'tb375fcPkg/Drivers/Tb375fcDiagDxe/Tb375fcDiagDxe.inf'
sub(dsc, '  UniXNUPkg/Application/UniXNU/UniXNU.inf\n',
    '  ' + DIAG + '\n  UniXNUPkg/Application/UniXNU/UniXNU.inf\n')
sub(pk / 'Include/DXE.inc', '  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf\n',
    '  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf\n  INF ' + DIAG + '\n')
# APRIORI right after the timer: petting and logging start before BootRamdiskDxe and the rest, so a
# driver that hangs or faults later still leaves a log (devloop 20261108T130003Z/130350Z had none).
sub(pk / 'Include/APRIORI.inc', '  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf\n',
    '  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf\n  INF ' + DIAG + '\n')

# Device tree blob: the real TB375FC FDT (UniXNU builds the ADT from it later).
fdf = pk / 'tb375fc.fdf'
dtb = root / 'Resources/DTBs/tb375fc.dtb'
if FDT:
    dtb.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(FDT, dtb)
print('ok', soc, pk)
