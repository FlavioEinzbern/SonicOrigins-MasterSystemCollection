================================================================================
Sonic Origins Plus - Master System Collection (256x192 SMS Mode)
HedgeModManager Mod (HiteModLoader / Steam v2.0.2 x64)
================================================================================

WHAT THIS MOD DOES
------------------
Unlocks the Master System mode already built into Sonic Origins Plus's Sega 8-bit
emulator core and replaces all 12 Game Gear titles with their Master System
versions in full uncropped 256x192 (4:3) resolution, 6-bit SMS palette, and
working Start -> SMS Pause (NMI 0x0066):

  Slot 00 (001.bin) -> 01_Sonic_the_Hedgehog.sms              (256 KiB, SMS)
  Slot 01 (002.bin) -> 02_Sonic_the_Hedgehog_2.sms            (512 KiB, SMS)
  Slot 02 (003/014) -> 03_Sonic_Chaos.sms                     (512 KiB, SMS)
  Slot 03 (004.bin) -> 04_Sonic_Drift.sms                     (512 KiB, SMS + native Origins SRAM)
  Slot 04 (005.bin) -> 05_Sonic_Spinball.sms                  (512 KiB, SMS)
  Slot 05 (013/006) -> 06_Sonic_Triple_Trouble.sms            (512 KiB, SMS)
  Slot 06 (007.bin) -> 07_Sonic_Drift_2.sms                   (512 KiB, SMS)
  Slot 07 (008.bin) -> 08_Tails_no_Skypatrol.sms              (256 KiB, SMS)
  Slot 08 (009.bin) -> 09_Tails_Adventures.sms                (1 MiB, SMS + saves\slot_08.sav)
  Slot 09 (010.bin) -> 10_Sonic_Labyrinth.sms                 (512 KiB, SMS)
  Slot 10 (011.bin) -> 11_Sonic_Blast.sms                     (1 MiB, SMS)
  Slot 11 (012.bin) -> 12_Dr_Robotniks_Mean_Bean_Machine.sms  (256 KiB, SMS)

  * 2-Player Gear-to-Gear Link Cable modes (Sonic Drift, Sonic Drift 2, Mean Bean
    Machine) automatically stay in vanilla Game Gear mode so 2P split-screen still
    works (configurable in config.ini).
  * Tails Adventures.sms uses Cart SRAM ($FFFC = 0x08); this mod automatically
    saves and reloads persistent Cart SRAM to saves\slot_08.sav (note: Sonic Origins'
    built-in suspend save-state slot for non-Drift games is capped at 25 KB, so use
    Tails Adventures' in-game save system!).
  * NO original Sonic Origins files are modified on disk.

HOW TO INSTALL
------------------------------------------------------
1. Install Sonic Origins (with Origins Plus DLC) on Steam.
2. Download/copy HedgeModManager.exe and open it; select "Sonic Origins".
3. In HedgeModManager's Settings tab, click "Install Mod Loader" (this installs
   d3d11.dll / HiteModLoader and cpkredir.ini into build\main\projects\exec\).
4. Copy this entire "MasterSystemCollection" folder into:
     <Steam>\steamapps\common\SonicOrigins\build\main\projects\exec\mods\MasterSystemCollection
5. Open HedgeModManager, check the box next to:
     "Master System Collection (256x192 SMS Mode)"
6. Click "Save" (or "Save & Play") and launch Sonic Origins!

HOW TO SWAP OR ADD OTHER ROMS LATER
-----------------------------------
* Drop any plain (unencrypted) .sms or .gg ROM (up to 1 MiB / 1,048,576 bytes,
  Sega or Codemasters mapper) into the "roms\" folder.
* Edit "config.ini" under [Slots] to point any Slot00..Slot11 to your filename
  (or leave a slot blank to fall back to the original Game Gear ROM).
* Check "MasterSystemMode.log" (auto-created in this folder on launch) to verify
  that all 7 hooks loaded and see which ROM/mode each title booted with.

FILES IN THIS MOD FOLDER
------------------------
  mod.ini                - HedgeModManager mod manifest
  config.ini             - Per-slot ROM & feature settings
  MasterSystemMode.dll   - Precompiled x64 hook DLL (depends only on KERNEL32.dll)
  roms\*.sms             - All 12 Master System ROM files
  saves\                 - Auto-created at runtime for persistent Cart SRAM (.sav)
  src\dllmain.cpp        - Full C++ source code
  src\build.bat          - Build script (MSVC x64)
