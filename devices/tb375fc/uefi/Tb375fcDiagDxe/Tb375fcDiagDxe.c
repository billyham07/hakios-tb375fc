/** @file
  TB375FC UEFI diagnostics: watchdog lifetime, screenshots and the Advanced Logger text into
  mrdump, so a UniXNU-route run is observable without a person at the screen.

  UFS: the same takeover the XNU driver uses on this controller (devices/tb375fc/drivers/storage/
  hakios.tb375fc_ufs_ro.c, read_block_or_fr/issue_fr_write, verified on hardware): stop stage0's
  transfer list, point UTRLBA at ours, ring slot 0 with one WRITE(10) to LUN 2, restore stage0's
  list. WritePermitted() is the only clamp: mrdump, LUN2 LBA 31170552..31236087 (user-approved
  device write area, docs/experiment-policy.md); everything else is refused before the doorbell.

  Watchdog: stage0 armed TOPRGU with LK's mode bits (stage0/wdt.c). This driver only writes the
  RESTART key, and stops at PcdRun seconds, so the watchdog brings the phone back to LOS.

  Layout in mrdump (host: bin/tb375fc-mrdump-shots.py, bin/tb375fc-mrdump-shots.py --uefi-log):
    slots from LBA 0 of mrdump: big-endian "HSBT" header block + frame, as the XNU driver writes
    (here a 1/4-scaled frame: the link is still PWM-G1 as LK left it);
    log at mrdump block 64512 (4 MiB): big-endian "TBUL" header (magic, version, seq, ms, bytes) + text.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Protocol/AdvancedLogger.h>
#include <Library/AdvancedLoggerAccessLib.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define RUN_SECONDS   180u      // stop petting after this; TOPRGU (~30 s) then resets to LOS
#define SHOT_EVERY    15u
#define LOG_EVERY     5u
// Final shot + log from the ExitBootServices notification (~2.2 s there): OFF, do not re-enable.
// Mu runs those notifications with CPU interrupts still enabled and the memory map already terminated
// (DxeMain.c CoreExitBootServices). With this record on, about half the handoffs ended in a UEFI
// "Synchronous Exception at 0x1F2891A60" (no image there) after the green bar and the kernel never
// started (7 of 16 runs from devloop 20261108T161322Z to 175031Z, user photos); with it off, 6 of 6 reached
// the kernel (20261108T175749Z..181848Z). The exact faulting path is not identified. Anything at
// ExitBootServices must stay short and allocation-free.
#define EBS_FINAL_RECORD 0

#define WDT_RESTART   0x1C00A008u
#define RESTART_KEY   0x1971u

#define UFS_BASE      0x112B0000u
#define CAP   0x00
#define AHIT  0x18
#define IS    0x20
#define IE    0x24
#define HCS   0x30
#define HCE   0x34
#define BA    0x50
#define BAU   0x54
#define DBR   0x58
#define CLR   0x5c
#define RSR   0x60
#define CNR   0x64
#define TMDBR 0x78
#define UIC_UE (1u << 2)
#define FATAL ((1u << 11) | (1u << 12) | (1u << 16) | (1u << 17))
#define CT    (1u << 28)
#define DOUT  (1u << 25)
#define RESP  512u
#define PRDT  1024u
#define BLOCK 4096u
#define LUN   2u

#define MRD_LBA      31170552u
#define MRD_BLOCKS   65536u
#define LOG_BLOCK    64512u     // mrdump-relative
#define LOG_BLOCKS   1024u
#define CHUNK        32u        // 128 KiB per WRITE(10) at PWM-G1

#define FB_PA        0xFD647000u
#define FB_W         2944u
#define FB_H         1840u
#define FB_STRIDE    (FB_W * 4u)
#define SHOT_SCALE   4u
#define SHOT_W       (FB_W / SHOT_SCALE)
#define SHOT_H       (FB_H / SHOT_SCALE)
#define SHOT_STRIDE  (SHOT_W * 4u)
#define SHOT_BLOCKS  ((SHOT_STRIDE * SHOT_H + BLOCK - 1) / BLOCK)
#define SLOT_BLOCKS  5291u      // the XNU driver's slot pitch (full frame + header); keeps one layout
#define SLOTS        12u

STATIC UINT32  *mList;          // 1 KiB aligned UTRD list (slot 0 used)
STATIC UINT8   *mCmd;           // UCD: UPIU 0, response 512, PRDT 1024
STATIC UINT8   *mHdr;
STATIC UINT8   *mShot;
STATIC UINT8   *mLog;
STATIC UINT32  mTicks, mShotSeq, mLogSeq, mErrors, mWrites;
STATIC UINT64  mStartNs;
STATIC BOOLEAN mUfsOk;

STATIC UINT32 Rd (UINT32 R) { return MmioRead32 (UFS_BASE + R); }
STATIC VOID   Wr (UINT32 R, UINT32 V) { MmioWrite32 (UFS_BASE + R, V); ArmDataSynchronizationBarrier (); }

STATIC VOID
Put32 (UINT8 *P, UINT32 V)        // big-endian, as SCSI and the XNU driver's headers
{
  P[0] = (UINT8)(V >> 24); P[1] = (UINT8)(V >> 16); P[2] = (UINT8)(V >> 8); P[3] = (UINT8)V;
}

STATIC UINT32
Get32 (CONST UINT8 *P)
{
  return (UINT32)P[0] << 24 | (UINT32)P[1] << 16 | (UINT32)P[2] << 8 | P[3];
}

STATIC UINT64
NowNs (VOID)
{
  return GetTimeInNanoSecond (GetPerformanceCounter ());
}

STATIC BOOLEAN
WaitBits (UINT32 Reg, UINT32 Mask, UINT32 Want, UINT32 Ms)
{
  UINT64 End = NowNs () + (UINT64)Ms * 1000000;
  do {
    if ((Rd (Reg) & Mask) == Want) {
      return TRUE;
    }
  } while (NowNs () < End);
  return FALSE;
}

STATIC BOOLEAN
WritePermitted (UINT32 Lba, UINT32 Blocks)
{
  return Blocks >= 1 && Blocks <= CHUNK && Lba >= MRD_LBA &&
         (UINT64)Lba + Blocks <= (UINT64)MRD_LBA + MRD_BLOCKS;
}

STATIC VOID
AbsorbUicError (VOID)
{
  if (Rd (IS) & UIC_UE) {
    for (UINT32 I = 0; I < 5; I++) {
      (VOID)Rd (0x38 + 4 * I);      // UECPA..UECDME, read to clear (as Linux and the XNU driver)
    }
    Wr (IS, UIC_UE);
  }
}

/** One WRITE(10) of Blocks from physical Pa to LUN2 Lba, inside a takeover of stage0's list. */
STATIC EFI_STATUS
UfsWrite (UINT32 Lba, UINT32 Blocks, UINT64 Pa)
{
  UINT32  N = Blocks * BLOCK;
  UINT64  Lp = (UINTN)mList;
  UINT32  Lo, Hi, OldIs, Cnr, Status = 1;
  UINT32  *P;

  if (!mUfsOk || !WritePermitted (Lba, Blocks)) {
    return EFI_ACCESS_DENIED;
  }
  AbsorbUicError ();
  Lo = Rd (BA); Hi = Rd (BAU); OldIs = Rd (IS); Cnr = Rd (CNR);
  if (Rd (HCE) != 1 || (Rd (HCS) & 3) != 3 || Rd (RSR) != 1 || Rd (DBR) || Rd (TMDBR) || (OldIs & FATAL)) {
    mUfsOk = FALSE;
    DEBUG ((DEBUG_ERROR, "Tb375fcDiag: UFS entry mismatch hce=%u hcs=0x%x rsr=%u dbr=0x%x is=0x%x\n",
            Rd (HCE), Rd (HCS), Rd (RSR), Rd (DBR), OldIs));
    return EFI_DEVICE_ERROR;
  }
  ZeroMem (mList, 1024);
  ZeroMem (mCmd, 2048);
  mCmd[0] = 1; mCmd[1] = 0x20; mCmd[2] = LUN;
  Put32 (mCmd + 12, N);
  mCmd[16] = 0x2a; Put32 (mCmd + 18, Lba);
  mCmd[23] = (UINT8)(Blocks >> 8); mCmd[24] = (UINT8)Blocks;
  P = (UINT32 *)(mCmd + PRDT);
  P[0] = (UINT32)Pa; P[1] = (UINT32)(Pa >> 32); P[3] = N - 1;
  mList[0] = CT | DOUT; mList[2] = 15;
  mList[4] = (UINT32)(UINTN)mCmd; mList[5] = (UINT32)((UINT64)(UINTN)mCmd >> 32);
  mList[6] = (RESP / 4) << 16 | RESP / 4;
  mList[7] = (PRDT / 4) << 16 | 1;
  // the clamp again, on the command about to be rung
  if (mCmd[16] != 0x2a || mCmd[2] != LUN || Get32 (mCmd + 12) != N ||
      !WritePermitted (Get32 (mCmd + 18), (UINT32)mCmd[23] << 8 | mCmd[24])) {
    return EFI_ACCESS_DENIED;
  }
  WriteBackDataCacheRange (mList, 1024);
  WriteBackDataCacheRange (mCmd, 2048);
  WriteBackDataCacheRange ((VOID *)(UINTN)Pa, N);

  Wr (RSR, 0);
  if (WaitBits (RSR, 1, 0, 500) && !Rd (DBR)) {
    Wr (BA, (UINT32)Lp); Wr (BAU, (UINT32)(Lp >> 32)); Wr (RSR, 1);
    if (WaitBits (RSR, 1, 1, 500)) {
      Wr (DBR, 1);
      if (WaitBits (DBR, 1, 0, 3000)) {
        InvalidateDataCacheRange (mList, 1024);
        InvalidateDataCacheRange (mCmd, 2048);
        CONST UINT8 *Q = mCmd + RESP;
        Status = ((mList[2] & 0xff) || Q[0] != 0x21 || Q[2] != LUN || Q[6] || Q[7] || Get32 (Q + 12)) ? 2 : 0;
      } else {
        Status = 3;
      }
    }
  }
  if (Rd (BA) == (UINT32)Lp && (Rd (DBR) & 1)) {
    Wr (CLR, ~1u); (VOID)WaitBits (DBR, 1, 0, 500);
  }
  Wr (RSR, 0);
  if (WaitBits (RSR, 1, 0, 500) && !Rd (DBR)) {
    Wr (CNR, (Rd (CNR) & ~Cnr) & 1);
    Wr (IS, (Rd (IS) & ~OldIs) & 1);
    Wr (BA, Lo); Wr (BAU, Hi); Wr (RSR, 1);
    (VOID)WaitBits (RSR, 1, 1, 500);
  }
  AbsorbUicError ();
  if (Status || (Rd (IS) & FATAL) || Rd (BA) != Lo || Rd (BAU) != Hi || Rd (RSR) != 1) {
    if (mErrors++ < 8) {
      DEBUG ((DEBUG_ERROR, "Tb375fcDiag: UFS write lba=%u blocks=%u status=%u ocs=0x%x is=0x%x rsr=%u\n",
              Lba, Blocks, Status, mList[2] & 0xff, Rd (IS), Rd (RSR)));
    }
    if (Rd (RSR) != 1 || (Rd (IS) & FATAL)) {
      mUfsOk = FALSE;
    }
    return EFI_DEVICE_ERROR;
  }
  mWrites++;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
UfsWriteExtent (UINT32 Lba, UINT32 Blocks, UINT64 Pa)
{
  for (UINT32 Off = 0; Off < Blocks; Off += CHUNK) {
    UINT32     N = MIN (CHUNK, Blocks - Off);
    EFI_STATUS S = UfsWrite (Lba + Off, N, Pa + (UINT64)Off * BLOCK);
    if (EFI_ERROR (S)) {
      return S;
    }
  }
  return EFI_SUCCESS;
}

STATIC VOID
TakeShot (VOID)
{
  UINT32     Slot = mShotSeq % SLOTS, Base = MRD_LBA + Slot * SLOT_BLOCKS;
  UINT64     T0 = NowNs ();
  EFI_STATUS S;

  for (UINT32 Y = 0; Y < SHOT_H; Y++) {
    CONST UINT32 *Src = (CONST UINT32 *)(UINTN)(FB_PA + (UINT64)Y * SHOT_SCALE * FB_STRIDE);
    UINT32       *Dst = (UINT32 *)(mShot + Y * SHOT_STRIDE);
    for (UINT32 X = 0; X < SHOT_W; X++) {
      Dst[X] = Src[X * SHOT_SCALE];
    }
  }
  ZeroMem (mHdr, BLOCK);
  S = UfsWrite (Base, 1, (UINTN)mHdr);
  if (!EFI_ERROR (S)) {
    S = UfsWriteExtent (Base + 1, SHOT_BLOCKS, (UINTN)mShot);
  }
  UINT32 Ms = (UINT32)((NowNs () - T0) / 1000000);
  if (!EFI_ERROR (S)) {
    Put32 (mHdr, 0x48534254u); Put32 (mHdr + 4, 1); Put32 (mHdr + 8, mShotSeq);
    Put32 (mHdr + 12, (UINT32)((T0 - mStartNs) / 1000000)); Put32 (mHdr + 16, SHOT_W);
    Put32 (mHdr + 20, SHOT_H); Put32 (mHdr + 24, SHOT_STRIDE); Put32 (mHdr + 28, SHOT_BLOCKS);
    Put32 (mHdr + 32, Ms); Put32 (mHdr + 36, FB_PA); Put32 (mHdr + 40, 0); Put32 (mHdr + 44, SLOT_BLOCKS);
    S = UfsWrite (Base, 1, (UINTN)mHdr);
  }
  DEBUG ((DEBUG_INFO, "Tb375fcDiag: shot seq=%u slot=%u ms=%u status=%r\n", mShotSeq, Slot, Ms, S));
  mShotSeq++;
}

STATIC VOID
FlushLog (VOID)
{
  ADVANCED_LOGGER_ACCESS_MESSAGE_LINE_ENTRY Line;
  UINT32 Cap = LOG_BLOCKS * BLOCK - BLOCK, Len = 0;

  ZeroMem (&Line, sizeof (Line));
  // Keep the newest Cap bytes: shift when full (a 4 MiB window is far more than a 180 s run makes).
  while (!EFI_ERROR (AdvancedLoggerAccessLibGetNextFormattedLine (&Line)) && Line.MessageLen) {
    UINT32 L = MIN ((UINT32)Line.MessageLen, Cap);
    if (Len + L > Cap) {
      CopyMem (mLog + BLOCK, mLog + BLOCK + (Len + L - Cap), Cap - L);
      Len = Cap - L;
    }
    CopyMem (mLog + BLOCK + Len, Line.Message, L);
    Len += L;
  }
  if (Line.Message != NULL) {
    FreePool (Line.Message);
  }
  ZeroMem (mLog, BLOCK);
  Put32 (mLog, 0x5442554Cu); Put32 (mLog + 4, 1); Put32 (mLog + 8, ++mLogSeq);
  Put32 (mLog + 12, (UINT32)((NowNs () - mStartNs) / 1000000)); Put32 (mLog + 16, Len);
  Put32 (mLog + 20, mWrites); Put32 (mLog + 24, mErrors); Put32 (mLog + 28, mTicks);
  (VOID)UfsWriteExtent (MRD_LBA + LOG_BLOCK, 1 + (Len + BLOCK - 1) / BLOCK, (UINTN)mLog);
}

#if EBS_FINAL_RECORD
/**
  Same record as FlushLog, from the raw message blocks: no pool allocation, so it can run in the
  ExitBootServices notification (where allocating is not allowed).
**/
STATIC VOID
FlushLogRaw (VOID)
{
  ADVANCED_LOGGER_ACCESS_MESSAGE_BLOCK_ENTRY Block;
  UINT32 Cap = LOG_BLOCKS * BLOCK - BLOCK, Len = 0;

  ZeroMem (&Block, sizeof (Block));
  while (!EFI_ERROR (AdvancedLoggerAccessLibGetNextMessageBlock (&Block)) && Block.MessageLen) {
    UINT32 L = MIN ((UINT32)Block.MessageLen, Cap);
    if (Len + L > Cap) {
      CopyMem (mLog + BLOCK, mLog + BLOCK + (Len + L - Cap), Cap - L);
      Len = Cap - L;
    }
    CopyMem (mLog + BLOCK + Len, Block.Message, L);
    Len += L;
  }
  ZeroMem (mLog, BLOCK);
  Put32 (mLog, 0x5442554Cu); Put32 (mLog + 4, 2); Put32 (mLog + 8, ++mLogSeq);
  Put32 (mLog + 12, (UINT32)((NowNs () - mStartNs) / 1000000)); Put32 (mLog + 16, Len);
  Put32 (mLog + 20, mWrites); Put32 (mLog + 24, mErrors); Put32 (mLog + 28, mTicks);
  (VOID)UfsWriteExtent (MRD_LBA + LOG_BLOCK, 1 + (Len + BLOCK - 1) / BLOCK, (UINTN)mLog);
}

/**
  The OS loader is leaving firmware: the last moment this driver runs. Pet the watchdog once more
  (the kernel then has TOPRGU's ~30 s), keep the screen and every message up to here.
**/
STATIC VOID
EFIAPI
OnExitBootServices (IN EFI_EVENT Event, IN VOID *Context)
{
  MmioWrite32 (WDT_RESTART, RESTART_KEY);
  DEBUG ((DEBUG_INFO, "Tb375fcDiag: ExitBootServices at %u ms; final shot and log\n",
          (UINT32)((NowNs () - mStartNs) / 1000000)));
  TakeShot ();
  FlushLogRaw ();
  MmioWrite32 (WDT_RESTART, RESTART_KEY);
}

#endif

STATIC VOID
EFIAPI
OnTick (IN EFI_EVENT Event, IN VOID *Context)
{
  mTicks++;
  if (mTicks < RUN_SECONDS) {
    MmioWrite32 (WDT_RESTART, RESTART_KEY);
  } else if (mTicks == RUN_SECONDS) {
    DEBUG ((DEBUG_INFO, "Tb375fcDiag: %u s reached, watchdog no longer petted\n", RUN_SECONDS));
    FlushLog ();
  }
  if (mTicks <= RUN_SECONDS && mTicks % SHOT_EVERY == 0) {
    TakeShot ();
  }
  if (mTicks <= RUN_SECONDS && mTicks % LOG_EVERY == 0) {
    FlushLog ();
  }
}

EFI_STATUS
EFIAPI
Tb375fcDiagDxeInitialize (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_EVENT  Event;
  EFI_STATUS Status;

  mStartNs = NowNs ();
  MmioWrite32 (WDT_RESTART, RESTART_KEY);
  mList = AllocateAlignedPages (1, SIZE_4KB);
  mCmd  = AllocateAlignedPages (1, SIZE_4KB);
  mHdr  = AllocateAlignedPages (1, SIZE_4KB);
  mShot = AllocateAlignedPages (EFI_SIZE_TO_PAGES (SHOT_BLOCKS * BLOCK), SIZE_4KB);
  mLog  = AllocateAlignedPages (LOG_BLOCKS, SIZE_4KB);
  if (!mList || !mCmd || !mHdr || !mShot || !mLog) {
    return EFI_OUT_OF_RESOURCES;
  }
  ZeroMem (mShot, SHOT_BLOCKS * BLOCK);
  mUfsOk = Rd (HCE) == 1 && (Rd (HCS) & 3) == 3 && Rd (RSR) == 1 && !Rd (DBR) && !Rd (TMDBR) &&
           !Rd (AHIT) && !Rd (IE) && ((Rd (CAP) & (1u << 24)) || ((UINTN)mLog >> 32) == 0);
  DEBUG ((DEBUG_INFO, "Tb375fcDiag: ufs=%u cap=0x%x hcs=0x%x ba=0x%x/0x%x; run %u s, shot every %u s\n",
          mUfsOk, Rd (CAP), Rd (HCS), Rd (BAU), Rd (BA), RUN_SECONDS, SHOT_EVERY));
  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnTick, NULL, &Event);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (Event, TimerPeriodic, 10000000ULL /* 1 s in 100 ns units */);
  }
#if EBS_FINAL_RECORD
  if (!EFI_ERROR (Status)) {
    EFI_EVENT ExitEvent;
    Status = gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, OnExitBootServices, NULL, &ExitEvent);
  }
#endif
  FlushLog ();
  return Status;
}
