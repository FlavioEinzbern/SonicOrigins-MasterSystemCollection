// Sonic Origins Plus - Master System Mode Mod (HedgeModManager / HiteModLoader)
// Dynamically switches the built-in Sega 8-bit emulator between Master System
// (256x192, 6-bit CRAM, NMI Pause) and Game Gear (160x144, 12-bit CRAM) per title,
// loads plain .sms / .gg ROMs from <mod_dir>\roms\, and persists Cart SRAM (.sav)
// for non-Drift titles such as Tails Adventures.sms.
//
// Target binary: SonicOrigins.exe (Steam v2.0.2, x64)
// Zero external dependencies (Win32 API + static CRT /MT).

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace {

// --- Verified SonicOrigins.exe v2.0.2 RVAs (ImageBase 0x140000000) ---
constexpr uintptr_t RVA_SETUP_DISPLAY   = 0x099070; // GameGearEmulator::SetupDisplay (calls Display::Init)
constexpr uintptr_t RVA_LOAD_ROM        = 0x099690; // GameGearEmulator::LoadRom(this, romData, romSize)
constexpr uintptr_t RVA_LOAD_ROM_SYSARG = 0x0996A5; // mov r9b, 2; mov rax, [rcx]
constexpr uintptr_t RVA_UNLOAD          = 0x0998A0; // GameGearEmulator::Unload / SaveSRAM
constexpr uintptr_t RVA_DISP_INIT_RES   = 0x09AD67; // mov ebx, 0A0h; mov r15d, 90h
constexpr uintptr_t RVA_UPLOAD_CROP     = 0x09B183; // lea rbx,[rsi+30040h]; ...; call 0x14009B440
constexpr uintptr_t RVA_UPLOAD_DIMS     = 0x09B1DF; // mov [rsp+48h], 0A0h; mov [rsp+4Ch], 90h
constexpr uintptr_t RVA_CROP_FUNC       = 0x09B440; // Crop256x192To160x144

// Struct offsets verified from disassembly
constexpr size_t OFF_GGEMU_TITLE_TYPE   = 0x250;    // int32_t TitleType (0..14)
constexpr size_t OFF_GGEMU_CORE_PTR     = 0x260;    // IEmuCore*
constexpr size_t OFF_EMU_SYSTEM_TYPE    = 0x10F214; // uint8_t (1=SMS, 2=GG, 3=SG-1000, 4=SC-3000)

constexpr size_t MAX_ROM_SIZE           = 1024 * 1024; // 1 MiB hard cap (0x140083655)
constexpr size_t MAX_SRAM_SIZE          = 32 * 1024;   // 32 KiB max Cart SRAM

// --- Expected original bytes (safety check before patching) ---
const uint8_t EXP_SETUP_DISPLAY[5]   = { 0x48, 0x89, 0x5C, 0x24, 0x18 };
const uint8_t EXP_LOAD_ROM[6]        = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x60 };
const uint8_t EXP_LOAD_ROM_SYSARG[6] = { 0x41, 0xB1, 0x02, 0x48, 0x8B, 0x01 };
const uint8_t EXP_UNLOAD[5]          = { 0x48, 0x89, 0x5C, 0x24, 0x20 };
const uint8_t EXP_DISP_INIT_RES[11]  = { 0xBB, 0xA0, 0x00, 0x00, 0x00, 0x41, 0xBF, 0x90, 0x00, 0x00, 0x00 };
const uint8_t EXP_UPLOAD_CROP[19]    = { 0x48, 0x8D, 0x9E, 0x40, 0x00, 0x03, 0x00, 0x48, 0x8B, 0xD3,
                                         0x48, 0x8D, 0x4E, 0x40, 0xE8, 0xAA, 0x02, 0x00, 0x00 };
const uint8_t EXP_UPLOAD_DIMS[16]    = { 0xC7, 0x44, 0x24, 0x48, 0xA0, 0x00, 0x00, 0x00,
                                         0xC7, 0x44, 0x24, 0x4C, 0x90, 0x00, 0x00, 0x00 };

// Shared data block placed inside our near-allocated executable page so stubs
// can access it via RIP-relative addressing cleanly.
struct SharedStubData {
    uint8_t loadSystemMode; // 0=Auto, 1=SMS, 2=GG
    uint8_t nextSlotIsSMS;  // 0=160x144 (GG), 1=256x192 (SMS)
    uint8_t pad[6];
    void*   fnHookSetupDisplay;
    void*   fnHookLoadRom;
    void*   fnHookUnload;
};

struct Config {
    bool useGGFor2PLink = true;
    bool saveCustomSRAM = true;
    bool enableLogging  = true;
    std::wstring slotRom[12]; // TitleType 0..11 relative filename in roms\ (empty = vanilla GG)
};

HMODULE         g_hModule     = nullptr;
LONG            g_initOnce    = 0;
std::wstring    g_modDir;
Config          g_cfg;
SharedStubData* g_stubData    = nullptr;
std::vector<uint8_t> g_romBuf;

using FnSetupDisplay = void (*)(void* ggEmu);
using FnLoadRom      = void (*)(void* ggEmu, const void* romData, size_t romSize);
using FnUnload       = void (*)(void* ggEmu, void* arg2);

FnSetupDisplay g_origSetupDisplay = nullptr;
FnLoadRom      g_origLoadRom      = nullptr;
FnUnload       g_origUnload       = nullptr;

// --- Logging ---
void LogMsg(const char* fmt, ...) {
    if (!g_cfg.enableLogging || g_modDir.empty()) return;
    std::wstring logPath = g_modDir + L"\\MasterSystemMode.log";
    FILE* f = nullptr;
    if (_wfopen_s(&f, logPath.c_str(), L"a") != 0 || !f) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::fprintf(f, "[%02u:%02u:%02u.%03u] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fprintf(f, "\n");
    std::fclose(f);
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &out[0], n, nullptr, nullptr);
    return out;
}

bool EndsWithInsensitive(const std::wstring& s, const wchar_t* suffix) {
    size_t slen = std::wcslen(suffix);
    if (s.size() < slen) return false;
    return _wcsicmp(s.c_str() + (s.size() - slen), suffix) == 0;
}

// --- Configuration Loading ---
void LoadConfig() {
    wchar_t modPath[MAX_PATH] = {};
    if (g_hModule && GetModuleFileNameW(g_hModule, modPath, MAX_PATH) > 0) {
        std::wstring p(modPath);
        size_t slash = p.find_last_of(L"\\/");
        if (slash != std::wstring::npos) g_modDir = p.substr(0, slash);
    }

    std::wstring iniPath = g_modDir + L"\\config.ini";
    g_cfg.useGGFor2PLink = GetPrivateProfileIntW(L"Settings", L"UseGGFor2PLink", 1, iniPath.c_str()) != 0;
    g_cfg.saveCustomSRAM = GetPrivateProfileIntW(L"Settings", L"SaveCustomSRAM", 1, iniPath.c_str()) != 0;
    g_cfg.enableLogging  = GetPrivateProfileIntW(L"Settings", L"EnableLogging",  1, iniPath.c_str()) != 0;

    // Default filenames (overridable via config.ini [Slots])
    const wchar_t* defaults[12] = {
        L"01_Sonic_the_Hedgehog.sms",               // Slot00 (001.bin)
        L"02_Sonic_the_Hedgehog_2.sms",             // Slot01 (002.bin)
        L"03_Sonic_Chaos.sms",                      // Slot02 (003.bin / 014.bin)
        L"04_Sonic_Drift.sms",                      // Slot03 (004.bin)
        L"05_Sonic_Spinball.sms",                   // Slot04 (005.bin)
        L"06_Sonic_Triple_Trouble.sms",             // Slot05 (013.bin / 006.bin)
        L"07_Sonic_Drift_2.sms",                    // Slot06 (007.bin)
        L"08_Tails_no_Skypatrol.sms",               // Slot07 (008.bin)
        L"09_Tails_Adventures.sms",                 // Slot08 (009.bin)
        L"10_Sonic_Labyrinth.sms",                  // Slot09 (010.bin)
        L"11_Sonic_Blast.sms",                      // Slot10 (011.bin)
        L"12_Dr_Robotniks_Mean_Bean_Machine.sms",   // Slot11 (012.bin)
    };

    for (int i = 0; i < 12; ++i) {
        wchar_t key[16];
        std::swprintf(key, 16, L"Slot%02d", i);
        wchar_t val[MAX_PATH] = {};
        GetPrivateProfileStringW(L"Slots", key, defaults[i], val, MAX_PATH, iniPath.c_str());
        g_cfg.slotRom[i] = val;
    }
}

// Map TitleType (0..14) -> base 1P slot (0..11), or -1 if 2P Link should stay vanilla GG
int MapTitleToBaseSlot(int titleType) {
    if (titleType >= 0 && titleType <= 11) return titleType;
    if (g_cfg.useGGFor2PLink) return -1;
    if (titleType == 12) return 3;  // Sonic Drift 2P
    if (titleType == 13) return 6;  // Sonic Drift 2 2P
    if (titleType == 14) return 11; // Mean Bean Machine 2P
    return -1;
}

bool FileExistsW(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool ResolveSlotRom(int titleType, std::wstring& outFullPath, bool& outIsSMS) {
    int slot = MapTitleToBaseSlot(titleType);
    if (slot < 0 || slot >= 12) return false;
    if (g_cfg.slotRom[slot].empty()) return false;

    std::wstring path = g_modDir + L"\\roms\\" + g_cfg.slotRom[slot];
    if (!FileExistsW(path)) return false;

    outFullPath = path;
    outIsSMS = EndsWithInsensitive(path, L".sms");
    return true;
}

bool ReadFileToVector(const std::wstring& path, std::vector<uint8_t>& out) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 0 || (size_t)sz > MAX_ROM_SIZE) {
        std::fclose(f);
        return false;
    }
    out.resize((size_t)sz);
    size_t rd = std::fread(out.data(), 1, (size_t)sz, f);
    std::fclose(f);
    return rd == (size_t)sz;
}

// --- Persistent Cart SRAM helper for non-Drift slots (e.g., Tails Adventures.sms) ---
std::wstring GetSaveFilePath(int titleType) {
    wchar_t name[64];
    std::swprintf(name, 64, L"\\saves\\slot_%02d.sav", titleType);
    return g_modDir + name;
}

void TryLoadCustomSRAM(void* emu, int titleType) {
    if (!g_cfg.saveCustomSRAM || !emu) return;
    if (titleType < 0 || titleType > 11 || titleType == 3) return; // Slot 3 (Sonic Drift) uses native Origins SRAM

    std::wstring savPath = GetSaveFilePath(titleType);
    if (!FileExistsW(savPath)) return;

    std::vector<uint8_t> buf;
    if (!ReadFileToVector(savPath, buf) || buf.size() > MAX_SRAM_SIZE) return;

    auto** vt = *reinterpret_cast<void***>(emu);
    using FnIsSRAMReady = bool (*)(void*);
    using FnLoadSRAM    = bool (*)(void*, const void*, size_t);
    auto isReady  = reinterpret_cast<FnIsSRAMReady>(vt[0x80 / 8]);
    auto loadSRAM = reinterpret_cast<FnLoadSRAM>(vt[0x90 / 8]);

    if (isReady(emu)) {
        bool ok = loadSRAM(emu, buf.data(), buf.size());
        LogMsg("LoadCustomSRAM(slot=%d): %zu bytes from %s -> %s",
               titleType, buf.size(), WideToUtf8(savPath).c_str(), ok ? "OK" : "FAIL");
    }
}

void TrySaveCustomSRAM(void* emu, int titleType) {
    if (!g_cfg.saveCustomSRAM || !emu) return;
    if (titleType < 0 || titleType > 11 || titleType == 3) return; // Slot 3 uses native Origins SRAM

    auto** vt = *reinterpret_cast<void***>(emu);
    using FnRunFrame    = void (*)(void*);
    using FnIsSRAMReady = bool (*)(void*);
    using FnSaveSRAM    = bool (*)(void*, void*, size_t);
    using FnGetSRAMSize = uint32_t (*)(void*);

    auto runFrame    = reinterpret_cast<FnRunFrame>(vt[0x20 / 8]);
    auto isReady     = reinterpret_cast<FnIsSRAMReady>(vt[0x80 / 8]);
    auto saveSRAM    = reinterpret_cast<FnSaveSRAM>(vt[0x88 / 8]);
    auto getSRAMSize = reinterpret_cast<FnGetSRAMSize>(vt[0x98 / 8]);

    uint32_t sramSize = getSRAMSize(emu);
    if (sramSize == 0 || sramSize > MAX_SRAM_SIZE) return;

    // Bounded wait for $FFFC bits 3 & 4 to clear (NEVER infinite-loops!)
    for (int i = 0; i < 60 && !isReady(emu); ++i) {
        runFrame(emu);
    }
    if (!isReady(emu)) {
        LogMsg("SaveCustomSRAM(slot=%d): SRAM stayed mapped after 60 frames; skipping to avoid hang.", titleType);
        return;
    }

    std::vector<uint8_t> buf(sramSize);
    if (!saveSRAM(emu, buf.data(), sramSize)) {
        LogMsg("SaveCustomSRAM(slot=%d): emu->SaveSRAM failed.", titleType);
        return;
    }

    std::wstring savesDir = g_modDir + L"\\saves";
    CreateDirectoryW(savesDir.c_str(), nullptr);
    std::wstring savPath = GetSaveFilePath(titleType);
    FILE* f = nullptr;
    if (_wfopen_s(&f, savPath.c_str(), L"wb") == 0 && f) {
        std::fwrite(buf.data(), 1, buf.size(), f);
        std::fclose(f);
        LogMsg("SaveCustomSRAM(slot=%d): saved %u bytes -> %s", titleType, sramSize, WideToUtf8(savPath).c_str());
    }
}

// --- C++ Hook Callbacks ---
void Hook_SetupDisplay(void* ggEmu) {
    int32_t titleType = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(ggEmu) + OFF_GGEMU_TITLE_TYPE);
    std::wstring romPath;
    bool isSMS = false;
    bool hasOverride = ResolveSlotRom(titleType, romPath, isSMS);
    g_stubData->nextSlotIsSMS = (hasOverride && isSMS) ? 1 : 0;

    LogMsg("SetupDisplay: TitleType=%d -> %s (RT=%s)",
           titleType,
           hasOverride ? WideToUtf8(romPath).c_str() : "<vanilla GG>",
           g_stubData->nextSlotIsSMS ? "256x192 SMS" : "160x144 GG");

    g_origSetupDisplay(ggEmu);
}

void Hook_LoadRom(void* ggEmu, const void* romData, size_t romSize) {
    int32_t titleType = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(ggEmu) + OFF_GGEMU_TITLE_TYPE);
    std::wstring romPath;
    bool isSMS = false;

    if (ResolveSlotRom(titleType, romPath, isSMS) && ReadFileToVector(romPath, g_romBuf)) {
        g_stubData->loadSystemMode = isSMS ? 1 : 2;
        g_stubData->nextSlotIsSMS  = isSMS ? 1 : 0;
        romData = g_romBuf.data();
        romSize = g_romBuf.size();
        LogMsg("LoadRom: TitleType=%d -> OVERRIDE %s (%zu B, mode=%s)",
               titleType, WideToUtf8(romPath).c_str(), romSize, isSMS ? "SMS(1)" : "GG(2)");
    } else {
        // 0 = auto-detect from TMR SEGA header (all original bindata/*.bin detect as GG=2)
        g_stubData->loadSystemMode = 0;
        g_stubData->nextSlotIsSMS  = 0;
        LogMsg("LoadRom: TitleType=%d -> VANILLA (%zu B, mode=Auto(0))", titleType, romSize);
    }

    g_origLoadRom(ggEmu, romData, romSize);

    void* emu = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(ggEmu) + OFF_GGEMU_CORE_PTR);
    if (emu) {
        uint8_t activeSys = *(reinterpret_cast<uint8_t*>(emu) + OFF_EMU_SYSTEM_TYPE);
        LogMsg("LoadRom done: emulator active systemType=%u (1=SMS, 2=GG)", (unsigned)activeSys);
        TryLoadCustomSRAM(emu, titleType);
    }
}

void Hook_Unload(void* ggEmu, void* arg2) {
    int32_t titleType = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(ggEmu) + OFF_GGEMU_TITLE_TYPE);
    void* emu = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(ggEmu) + OFF_GGEMU_CORE_PTR);
    TrySaveCustomSRAM(emu, titleType);
    g_origUnload(ggEmu, arg2);
}

// --- Tiny Self-Contained x64 Code Emitter & Patcher ---
struct CodeEmitter {
    uint8_t* base = nullptr;
    size_t   pos  = 0;
    size_t   cap  = 0;

    uintptr_t CurAddr() const { return reinterpret_cast<uintptr_t>(base + pos); }

    void EmitByte(uint8_t b) {
        if (pos < cap) base[pos++] = b;
    }
    void EmitBytes(const uint8_t* p, size_t n) {
        for (size_t i = 0; i < n; ++i) EmitByte(p[i]);
    }
    void EmitU32(uint32_t v) {
        uint8_t b[4];
        std::memcpy(b, &v, 4);
        EmitBytes(b, 4);
    }
    void EmitRel32To(uintptr_t target) {
        intptr_t diff = static_cast<intptr_t>(target) - static_cast<intptr_t>(CurAddr() + 4);
        EmitU32(static_cast<uint32_t>(static_cast<int32_t>(diff)));
    }
    void EmitJmpRel32(uintptr_t target) {
        EmitByte(0xE9);
        EmitRel32To(target);
    }
    void EmitCallRel32(uintptr_t target) {
        EmitByte(0xE8);
        EmitRel32To(target);
    }
    void EmitJmpIndirectRip(void* ptrSlot) {
        // FF 25 <rel32>  (jmp qword ptr [rip + disp32])
        EmitByte(0xFF);
        EmitByte(0x25);
        EmitRel32To(reinterpret_cast<uintptr_t>(ptrSlot));
    }
    size_t EmitJccShortPlaceholder(uint8_t opcode) {
        EmitByte(opcode);
        size_t patchOffset = pos;
        EmitByte(0x00);
        return patchOffset;
    }
    void PatchJccShortHere(size_t patchOffset) {
        intptr_t disp = static_cast<intptr_t>(pos) - static_cast<intptr_t>(patchOffset + 1);
        base[patchOffset] = static_cast<uint8_t>(static_cast<int8_t>(disp));
    }
    void Align16() {
        while (pos & 0xF) EmitByte(0xCC);
    }
};

uint8_t* AllocNearModule(uintptr_t modBase, size_t size) {
    // Try downward then upward within +/- 1.5 GiB in 64 KiB steps
    constexpr uintptr_t STEP  = 0x10000;
    constexpr uintptr_t LIMIT = 0x60000000; // 1.5 GiB

    for (uintptr_t off = STEP; off < LIMIT; off += STEP) {
        if (modBase > off) {
            void* p = VirtualAlloc(reinterpret_cast<void*>(modBase - off), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (p) return static_cast<uint8_t*>(p);
        }
        void* p = VirtualAlloc(reinterpret_cast<void*>(modBase + off), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (p) return static_cast<uint8_t*>(p);
    }
    return nullptr;
}

bool WriteJmpPatch(uintptr_t addr, uintptr_t target, size_t totalLen) {
    if (totalLen < 5) return false;
    intptr_t diff = static_cast<intptr_t>(target) - static_cast<intptr_t>(addr + 5);
    if (diff < INT32_MIN || diff > INT32_MAX) return false;

    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(addr), totalLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    auto* p = reinterpret_cast<uint8_t*>(addr);
    p[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(diff);
    std::memcpy(p + 1, &rel, 4);
    for (size_t i = 5; i < totalLen; ++i) p[i] = 0x90;

    DWORD dummy = 0;
    VirtualProtect(reinterpret_cast<void*>(addr), totalLen, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(addr), totalLen);
    return true;
}

bool VerifySite(uintptr_t base, uintptr_t rva, const uint8_t* expected, size_t len, const char* name) {
    const auto* p = reinterpret_cast<const uint8_t*>(base + rva);
    if (std::memcmp(p, expected, len) != 0) {
        LogMsg("VERIFY FAILED at %s (RVA 0x%zX): bytes do not match SonicOrigins.exe v2.0.2!", name, (size_t)rva);
        return false;
    }
    return true;
}

void InstallHooksOnce() {
    if (InterlockedCompareExchange(&g_initOnce, 1, 0) != 0) return;

    LoadConfig();
    LogMsg("=== MasterSystemMode.dll initializing ===");
    LogMsg("ModDir: %s", WideToUtf8(g_modDir).c_str());

    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base) {
        LogMsg("ERROR: GetModuleHandleW(nullptr) failed.");
        return;
    }
    LogMsg("SonicOrigins.exe ImageBase = 0x%p", reinterpret_cast<void*>(base));

    // Verify all 7 target sites BEFORE modifying a single byte
    bool ok = true;
    ok &= VerifySite(base, RVA_SETUP_DISPLAY,   EXP_SETUP_DISPLAY,   sizeof(EXP_SETUP_DISPLAY),   "SetupDisplay");
    ok &= VerifySite(base, RVA_LOAD_ROM,        EXP_LOAD_ROM,        sizeof(EXP_LOAD_ROM),        "LoadRom");
    ok &= VerifySite(base, RVA_LOAD_ROM_SYSARG, EXP_LOAD_ROM_SYSARG, sizeof(EXP_LOAD_ROM_SYSARG), "LoadRom_SysArg");
    ok &= VerifySite(base, RVA_UNLOAD,          EXP_UNLOAD,          sizeof(EXP_UNLOAD),          "Unload");
    ok &= VerifySite(base, RVA_DISP_INIT_RES,   EXP_DISP_INIT_RES,   sizeof(EXP_DISP_INIT_RES),   "DisplayInit_Res");
    ok &= VerifySite(base, RVA_UPLOAD_CROP,     EXP_UPLOAD_CROP,     sizeof(EXP_UPLOAD_CROP),     "UploadFrame_Crop");
    ok &= VerifySite(base, RVA_UPLOAD_DIMS,     EXP_UPLOAD_DIMS,     sizeof(EXP_UPLOAD_DIMS),     "UploadFrame_Dims");
    if (!ok) {
        LogMsg("ABORT: One or more hook signatures failed verification. No patches applied.");
        return;
    }

    uint8_t* page = AllocNearModule(base, 0x1000);
    if (!page) {
        LogMsg("ERROR: Failed to allocate near-module executable stub page within +/-1.5 GiB.");
        return;
    }
    std::memset(page, 0xCC, 0x1000);

    // Place shared data at +0xF00 inside the same 4 KiB page
    g_stubData = reinterpret_cast<SharedStubData*>(page + 0xF00);
    std::memset(g_stubData, 0, sizeof(SharedStubData));
    g_stubData->loadSystemMode     = 0;
    g_stubData->nextSlotIsSMS      = 0;
    g_stubData->fnHookSetupDisplay = reinterpret_cast<void*>(&Hook_SetupDisplay);
    g_stubData->fnHookLoadRom      = reinterpret_cast<void*>(&Hook_LoadRom);
    g_stubData->fnHookUnload       = reinterpret_cast<void*>(&Hook_Unload);

    CodeEmitter em{ page, 0, 0xF00 };

    // 1. SetupDisplay trampoline + detour stub
    uintptr_t trampSetup = em.CurAddr();
    em.EmitBytes(EXP_SETUP_DISPLAY, sizeof(EXP_SETUP_DISPLAY));
    em.EmitJmpRel32(base + RVA_SETUP_DISPLAY + sizeof(EXP_SETUP_DISPLAY));
    em.Align16();

    uintptr_t stubSetup = em.CurAddr();
    em.EmitJmpIndirectRip(&g_stubData->fnHookSetupDisplay);
    em.Align16();

    // 2. LoadRom trampoline + detour stub
    uintptr_t trampLoadRom = em.CurAddr();
    em.EmitBytes(EXP_LOAD_ROM, sizeof(EXP_LOAD_ROM));
    em.EmitJmpRel32(base + RVA_LOAD_ROM + sizeof(EXP_LOAD_ROM));
    em.Align16();

    uintptr_t stubLoadRom = em.CurAddr();
    em.EmitJmpIndirectRip(&g_stubData->fnHookLoadRom);
    em.Align16();

    // 3. LoadRom systemType stub (0x1400996A5: mov r9b, [g_stubData->loadSystemMode]; mov rax, [rcx]; jmp +6)
    uintptr_t stubSysArg = em.CurAddr();
    {
        // 44 8A 0D <rel32> : mov r9b, byte ptr [rip + rel32]
        const uint8_t op[] = { 0x44, 0x8A, 0x0D };
        em.EmitBytes(op, sizeof(op));
        em.EmitRel32To(reinterpret_cast<uintptr_t>(&g_stubData->loadSystemMode));
        // 48 8B 01 : mov rax, qword ptr [rcx]
        const uint8_t movRax[] = { 0x48, 0x8B, 0x01 };
        em.EmitBytes(movRax, sizeof(movRax));
        em.EmitJmpRel32(base + RVA_LOAD_ROM_SYSARG + sizeof(EXP_LOAD_ROM_SYSARG));
    }
    em.Align16();

    // 4. Unload trampoline + detour stub
    uintptr_t trampUnload = em.CurAddr();
    em.EmitBytes(EXP_UNLOAD, sizeof(EXP_UNLOAD));
    em.EmitJmpRel32(base + RVA_UNLOAD + sizeof(EXP_UNLOAD));
    em.Align16();

    uintptr_t stubUnload = em.CurAddr();
    em.EmitJmpIndirectRip(&g_stubData->fnHookUnload);
    em.Align16();

    // 5. DisplayInit RT dimensions stub (0x14009AD67: 256x192 for SMS, 160x144 for GG)
    uintptr_t stubDispInit = em.CurAddr();
    {
        // Default GG: mov ebx, 0A0h; mov r15d, 90h
        em.EmitBytes(EXP_DISP_INIT_RES, sizeof(EXP_DISP_INIT_RES));
        // cmp byte ptr [rip + &nextSlotIsSMS], 1  -> 80 3D <rel32> 01
        // Note: RIP after this 7-byte instruction is CurAddr() + 5 (4B rel32 + 1B imm8)!
        em.EmitByte(0x80);
        em.EmitByte(0x3D);
        intptr_t diff = reinterpret_cast<intptr_t>(&g_stubData->nextSlotIsSMS) - static_cast<intptr_t>(em.CurAddr() + 5);
        em.EmitU32(static_cast<uint32_t>(static_cast<int32_t>(diff)));
        em.EmitByte(0x01);
        size_t j_done = em.EmitJccShortPlaceholder(0x75); // jne done
        // SMS: mov ebx, 100h; mov r15d, 0C0h
        const uint8_t smsRes[] = { 0xBB, 0x00, 0x01, 0x00, 0x00, 0x41, 0xBF, 0xC0, 0x00, 0x00, 0x00 };
        em.EmitBytes(smsRes, sizeof(smsRes));
        em.PatchJccShortHere(j_done);
        em.EmitJmpRel32(base + RVA_DISP_INIT_RES + sizeof(EXP_DISP_INIT_RES));
    }
    em.Align16();

    // 6. UploadFrame Crop Bypass stub (0x14009B183)
    // Checks [rsi+18h]->systemType (+28h) == 1 (SMS)
    uintptr_t stubCrop = em.CurAddr();
    {
        const uint8_t chk1[] = {
            0x48, 0x8B, 0x46, 0x18,       // mov rax, qword ptr [rsi+18h]
            0x48, 0x85, 0xC0              // test rax, rax
        };
        em.EmitBytes(chk1, sizeof(chk1));
        size_t j_gg1 = em.EmitJccShortPlaceholder(0x74); // jz do_gg

        const uint8_t chk2[] = {
            0x80, 0x78, 0x28, 0x01        // cmp byte ptr [rax+28h], 1
        };
        em.EmitBytes(chk2, sizeof(chk2));
        size_t j_gg2 = em.EmitJccShortPlaceholder(0x75); // jne do_gg

        // SMS path: lea rbx, [rsi+40h] (full 256x192 buffer directly!)
        const uint8_t leaSms[] = { 0x48, 0x8D, 0x5E, 0x40 };
        em.EmitBytes(leaSms, sizeof(leaSms));
        em.EmitJmpRel32(base + RVA_UPLOAD_CROP + sizeof(EXP_UPLOAD_CROP));

        // GG path: original crop
        em.PatchJccShortHere(j_gg1);
        em.PatchJccShortHere(j_gg2);
        const uint8_t ggPrep[] = {
            0x48, 0x8D, 0x9E, 0x40, 0x00, 0x03, 0x00, // lea rbx, [rsi+30040h]
            0x48, 0x8B, 0xD3,                         // mov rdx, rbx
            0x48, 0x8D, 0x4E, 0x40                    // lea rcx, [rsi+40h]
        };
        em.EmitBytes(ggPrep, sizeof(ggPrep));
        em.EmitCallRel32(base + RVA_CROP_FUNC);
        em.EmitJmpRel32(base + RVA_UPLOAD_CROP + sizeof(EXP_UPLOAD_CROP));
    }
    em.Align16();

    // 7. UploadFrame Texture Pitch & Dimensions stub (0x14009B1DF)
    // NOTE: RAX IS LIVE here! Use RCX (dead until 0x14009B214).
    uintptr_t stubDims = em.CurAddr();
    {
        const uint8_t chk1[] = {
            0x48, 0x8B, 0x4E, 0x18,       // mov rcx, qword ptr [rsi+18h]
            0x48, 0x85, 0xC9              // test rcx, rcx
        };
        em.EmitBytes(chk1, sizeof(chk1));
        size_t j_gg1 = em.EmitJccShortPlaceholder(0x74); // jz gg_dims

        const uint8_t chk2[] = {
            0x80, 0x79, 0x28, 0x01        // cmp byte ptr [rcx+28h], 1
        };
        em.EmitBytes(chk2, sizeof(chk2));
        size_t j_gg2 = em.EmitJccShortPlaceholder(0x75); // jne gg_dims

        // SMS: pitch=0x400 (1024), width=0x100 (256), height=0xC0 (192)
        const uint8_t smsDims[] = {
            0xC7, 0x44, 0x24, 0x38, 0x00, 0x04, 0x00, 0x00, // mov dword ptr [rsp+38h], 400h
            0xC7, 0x44, 0x24, 0x48, 0x00, 0x01, 0x00, 0x00, // mov dword ptr [rsp+48h], 100h
            0xC7, 0x44, 0x24, 0x4C, 0xC0, 0x00, 0x00, 0x00  // mov dword ptr [rsp+4Ch], 0C0h
        };
        em.EmitBytes(smsDims, sizeof(smsDims));
        em.EmitJmpRel32(base + RVA_UPLOAD_DIMS + sizeof(EXP_UPLOAD_DIMS));

        // GG: pitch=0x280 (640), width=0xA0 (160), height=0x90 (144)
        em.PatchJccShortHere(j_gg1);
        em.PatchJccShortHere(j_gg2);
        const uint8_t ggDims[] = {
            0xC7, 0x44, 0x24, 0x38, 0x80, 0x02, 0x00, 0x00, // mov dword ptr [rsp+38h], 280h
            0xC7, 0x44, 0x24, 0x48, 0xA0, 0x00, 0x00, 0x00, // mov dword ptr [rsp+48h], 0A0h
            0xC7, 0x44, 0x24, 0x4C, 0x90, 0x00, 0x00, 0x00  // mov dword ptr [rsp+4Ch], 90h
        };
        em.EmitBytes(ggDims, sizeof(ggDims));
        em.EmitJmpRel32(base + RVA_UPLOAD_DIMS + sizeof(EXP_UPLOAD_DIMS));
    }

    FlushInstructionCache(GetCurrentProcess(), page, 0x1000);

    g_origSetupDisplay = reinterpret_cast<FnSetupDisplay>(trampSetup);
    g_origLoadRom      = reinterpret_cast<FnLoadRom>(trampLoadRom);
    g_origUnload       = reinterpret_cast<FnUnload>(trampUnload);

    // Apply all 7 jumps
    bool patched = true;
    patched &= WriteJmpPatch(base + RVA_SETUP_DISPLAY,   stubSetup,    sizeof(EXP_SETUP_DISPLAY));
    patched &= WriteJmpPatch(base + RVA_LOAD_ROM,        stubLoadRom,  sizeof(EXP_LOAD_ROM));
    patched &= WriteJmpPatch(base + RVA_LOAD_ROM_SYSARG, stubSysArg,   sizeof(EXP_LOAD_ROM_SYSARG));
    patched &= WriteJmpPatch(base + RVA_UNLOAD,          stubUnload,   sizeof(EXP_UNLOAD));
    patched &= WriteJmpPatch(base + RVA_DISP_INIT_RES,   stubDispInit, sizeof(EXP_DISP_INIT_RES));
    patched &= WriteJmpPatch(base + RVA_UPLOAD_CROP,     stubCrop,     sizeof(EXP_UPLOAD_CROP));
    patched &= WriteJmpPatch(base + RVA_UPLOAD_DIMS,     stubDims,     sizeof(EXP_UPLOAD_DIMS));

    LogMsg("All 7 hooks installed (%s). Stub page = 0x%p (%zu bytes used).",
           patched ? "SUCCESS" : "PARTIAL FAIL", page, em.pos);
}

} // namespace

// Standard HiteModLoader / HE2ModLoader exported lifecycle hooks
extern "C" {
__declspec(dllexport) void Init()     { InstallHooksOnce(); }
__declspec(dllexport) void PostInit() { InstallHooksOnce(); }
__declspec(dllexport) void OnFrame()  { if (!g_initOnce) InstallHooksOnce(); }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID) {
    if (ulReason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
