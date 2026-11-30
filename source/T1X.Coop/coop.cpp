#include "stdafx.h"
#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include <ws2tcpip.h>
#include <atomic>
#include <mutex>
#include <cstring>
#include <cmath>
#include "coop.hpp"
#include "code_caves.hpp"
#include "memory.hpp"
#include "dmenu.hpp"

extern bool OverrideLookID;           // dmenu.cpp: ReadLookID hook override
extern StringId64 CurrentOverrideLookID;
extern uint64_t LookStatVt[16], LookStatCount[16], LookOverrideVt[4];
extern StringId64 LookOverrideId[4];
extern LoadActorByName_Caller_ptr LoadActorByName_Caller;   // dmenu.cpp
extern RestartCheckpointInternal_Caller_ptr RestartCheckpointInternal_Caller;
#include <vector>
#pragma comment(lib, "ws2_32.lib")

namespace Coop
{
    // Localhost-only port for tooling (tests, launcher). Peer traffic will use its own socket.
    constexpr uint16_t kControlPort = 47600;

    struct XInputGamepad { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; };
    struct XInputState { DWORD dwPacketNumber; XInputGamepad Gamepad; };
    using XInputGetState_t = DWORD(WINAPI*)(DWORD, XInputState*);

    static XInputGetState_t s_origGetState = nullptr;
    static XInputGetState_t s_origGetStateEx = nullptr;
    static std::mutex s_padLock;
    static PadState s_pad{};
    static ULONGLONG s_padUntil = 0;   // GetTickCount64 deadline for the injected state
    // Virtual pad 1: the second player's controller (fed by the network or the pad1 command).
    static PadState s_pad1{};
    static ULONGLONG s_pad1Until = 0;
    static std::atomic<bool> s_virtualPad1{false};
    static DWORD s_packet = 1;
    static std::atomic<bool> s_started{false};

    using XInputGetCaps_t = DWORD(WINAPI*)(DWORD, DWORD, void*);
    static XInputGetCaps_t s_origGetCaps = nullptr;
    static std::atomic<uint64_t> s_getStateCalls{0}, s_getCapsCalls{0};
    // Report pad 0 as connected even without hardware (a real pad 0 still wins: see InjectedPad).
    static std::atomic<bool> s_virtualPad{true};

    static bool InjectedPad(DWORD user, XInputState* st)
    {
        s_getStateCalls++;
        if (user == 1 && st && s_virtualPad1)
        {
            std::lock_guard<std::mutex> g(s_padLock);
            bool live = GetTickCount64() < s_pad1Until;
            memset(st, 0, sizeof(*st));
            st->dwPacketNumber = ++s_packet;
            if (live)
            {
                st->Gamepad.wButtons = s_pad1.buttons; st->Gamepad.bLeftTrigger = s_pad1.lt; st->Gamepad.bRightTrigger = s_pad1.rt;
                st->Gamepad.sThumbLX = s_pad1.lx; st->Gamepad.sThumbLY = s_pad1.ly; st->Gamepad.sThumbRX = s_pad1.rx; st->Gamepad.sThumbRY = s_pad1.ry;
            }
            return true;
        }
        if (user != 0 || !st) return false;
        std::lock_guard<std::mutex> g(s_padLock);
        if (GetTickCount64() >= s_padUntil)
        {
            if (!s_virtualPad) return false;
            // A real controller in slot 0 wins; the virtual one only stands in when nothing is plugged in.
            if (s_origGetState && s_origGetState(0, st) == ERROR_SUCCESS) return true;
            // Connected but idle, so the game keeps polling pad 0.
            memset(st, 0, sizeof(*st));
            st->dwPacketNumber = s_packet;
            return true;
        }
        st->dwPacketNumber = ++s_packet;
        st->Gamepad.wButtons = s_pad.buttons;
        st->Gamepad.bLeftTrigger = s_pad.lt;
        st->Gamepad.bRightTrigger = s_pad.rt;
        st->Gamepad.sThumbLX = s_pad.lx; st->Gamepad.sThumbLY = s_pad.ly;
        st->Gamepad.sThumbRX = s_pad.rx; st->Gamepad.sThumbRY = s_pad.ry;
        return true;
    }

    static void Tick();

    static std::atomic<uint64_t> s_xinputBuf{0}, s_xinputBuf1{0};   // the game's XINPUT_STATE buffer (research: trace input copies)
    static DWORD WINAPI HookGetState(DWORD user, XInputState* st)
    {
        if (user == 0) { s_xinputBuf = (uint64_t)st; Tick(); }
        if (user == 1) s_xinputBuf1 = (uint64_t)st;   // the game polls pad 0 once per frame on its main loop
        if (InjectedPad(user, st)) return ERROR_SUCCESS;
        return s_origGetState ? s_origGetState(user, st) : ERROR_DEVICE_NOT_CONNECTED;
    }

    static DWORD WINAPI HookGetStateEx(DWORD user, XInputState* st)
    {
        if (InjectedPad(user, st)) return ERROR_SUCCESS;
        return s_origGetStateEx ? s_origGetStateEx(user, st) : ERROR_DEVICE_NOT_CONNECTED;
    }

    static DWORD WINAPI HookGetCaps(DWORD user, DWORD flags, void* caps)
    {
        s_getCapsCalls++;
        if (caps && ((s_virtualPad && user == 0) || (s_virtualPad1 && user == 1)))
        {
            // XINPUT_CAPABILITIES: Type, SubType, Flags, Gamepad (12 bytes), Vibration (4 bytes)
            memset(caps, 0, 20);
            ((BYTE*)caps)[0] = 1;   // XINPUT_DEVTYPE_GAMEPAD
            ((BYTE*)caps)[1] = 1;   // XINPUT_DEVSUBTYPE_GAMEPAD
            BYTE* gp = (BYTE*)caps + 4;           // XINPUT_GAMEPAD capability mask
            *(WORD*)gp = 0xF3FF;                  // all buttons
            gp[2] = gp[3] = 0xFF;                 // analog triggers
            for (int i = 0; i < 4; i++) *(SHORT*)(gp + 4 + i * 2) = (SHORT)0xFFC0;  // analog sticks
            *(WORD*)((BYTE*)caps + 16) = *(WORD*)((BYTE*)caps + 18) = 0xFFFF;     // rumble motors
            return ERROR_SUCCESS;
        }
        return s_origGetCaps ? s_origGetCaps(user, flags, caps) : ERROR_DEVICE_NOT_CONNECTED;
    }

    // Raw input: SendInput-generated events arrive with hDevice == NULL, which the game discards.
    // Remap them to a real keyboard/mouse handle so tooling can drive the game.
    using GetRawInputData_t = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
    static GetRawInputData_t s_origGetRawInputData = nullptr;
    static HANDLE s_kbDevice = nullptr, s_mouseDevice = nullptr;
    static std::atomic<uint64_t> s_rawKb{0}, s_rawKbInjected{0};

    static void FindRawDevices()
    {
        UINT n = 0;
        GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST));
        std::vector<RAWINPUTDEVICELIST> list(n);
        if (n == 0 || GetRawInputDeviceList(list.data(), &n, sizeof(RAWINPUTDEVICELIST)) == (UINT)-1) return;
        for (auto& d : list)
        {
            if (d.dwType == RIM_TYPEKEYBOARD && !s_kbDevice) s_kbDevice = d.hDevice;
            if (d.dwType == RIM_TYPEMOUSE && !s_mouseDevice) s_mouseDevice = d.hDevice;
        }
    }

    static UINT WINAPI HookGetRawInputData(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT hdr)
    {
        UINT r = s_origGetRawInputData(h, cmd, data, size, hdr);
        if (data && r != (UINT)-1 && r >= sizeof(RAWINPUTHEADER))
        {
            auto head = (RAWINPUTHEADER*)data;
            if (head->dwType == RIM_TYPEKEYBOARD)
            {
                s_rawKb++;
                if (!head->hDevice) { s_rawKbInjected++; head->hDevice = s_kbDevice; }
            }
            else if (head->dwType == RIM_TYPEMOUSE && !head->hDevice)
                head->hDevice = s_mouseDevice;
        }
        return r;
    }

    // Focus: the game drops all input unless GetForegroundWindow() is its window. With force-focus on,
    // the injected pad keeps working while the person uses another monitor.
    using GetForegroundWindow_t = HWND(WINAPI*)();
    static GetForegroundWindow_t s_origGetForegroundWindow = nullptr;
    static std::atomic<bool> s_forceFocus{true};
    static HWND s_gameWnd = nullptr;

    static BOOL CALLBACK FindGameWnd(HWND h, LPARAM)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId() && IsWindowVisible(h) && GetWindow(h, GW_OWNER) == nullptr) { s_gameWnd = h; return FALSE; }
        return TRUE;
    }

    static HWND WINAPI HookGetForegroundWindow()
    {
        if (s_forceFocus)
        {
            if (!s_gameWnd || !IsWindow(s_gameWnd)) EnumWindows(FindGameWnd, 0);
            if (s_gameWnd) return s_gameWnd;
        }
        return s_origGetForegroundWindow();
    }

    // Keyboard: the game polls GetKeyboardState; injected virtual keys are OR-ed in until their deadline.
    using GetKeyboardState_t = BOOL(WINAPI*)(PBYTE);
    static GetKeyboardState_t s_origGetKeyboardState = nullptr;
    static ULONGLONG s_keyUntil[256]{};   // guarded by s_padLock
    static std::atomic<uint64_t> s_kbStateCalls{0};

    static BOOL WINAPI HookGetKeyboardState(PBYTE keys)
    {
        s_kbStateCalls++;
        BOOL r = s_origGetKeyboardState(keys);
        if (r && keys)
        {
            ULONGLONG now = GetTickCount64();
            std::lock_guard<std::mutex> g(s_padLock);
            for (int i = 0; i < 256; i++)
                if (s_keyUntil[i] > now) keys[i] |= 0x80;
        }
        return r;
    }

    static int HookUser32Iat()
    {
        auto base = (uint8_t*)GetModuleHandleW(nullptr);
        auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
        auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        int patched = 0;
        for (auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; imp++)
        {
            if (_stricmp((char*)(base + imp->Name), "USER32.dll") != 0) continue;
            auto names = (IMAGE_THUNK_DATA*)(base + imp->OriginalFirstThunk);
            auto iat = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
            for (; names->u1.AddressOfData; names++, iat++)
            {
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
                auto byName = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
                void** orig = nullptr; void* hook = nullptr;
                if (strcmp((char*)byName->Name, "GetRawInputData") == 0) { orig = (void**)&s_origGetRawInputData; hook = (void*)HookGetRawInputData; }
                if (strcmp((char*)byName->Name, "GetForegroundWindow") == 0) { orig = (void**)&s_origGetForegroundWindow; hook = (void*)HookGetForegroundWindow; }
                if (strcmp((char*)byName->Name, "GetKeyboardState") == 0) { orig = (void**)&s_origGetKeyboardState; hook = (void*)HookGetKeyboardState; }
                if (!hook) continue;
                DWORD old;
                VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
                *orig = (void*)iat->u1.Function;
                iat->u1.Function = (ULONG_PTR)hook;
                VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
                patched++;
            }
        }
        return patched;
    }

    // Patches the main module's import table entries for XInputGetState (by name or ordinal) and GetStateEx.
    static int HookXInputIat()
    {
        auto base = (uint8_t*)GetModuleHandleW(nullptr);
        auto dos = (IMAGE_DOS_HEADER*)base;
        auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
        auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return 0;
        int patched = 0;
        for (auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; imp++)
        {
            if (_stricmp((char*)(base + imp->Name), "XINPUT1_4.dll") != 0) continue;
            auto names = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
            auto iat = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
            for (; names->u1.AddressOfData; names++, iat++)
            {
                void* hook = nullptr;
                XInputGetState_t* orig = nullptr;
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                {
                    // xinput1_4 ordinals: 2 = XInputGetState, 100 = XInputGetStateEx (the game imports by ordinal).
                    if (IMAGE_ORDINAL(names->u1.Ordinal) == 2) { hook = (void*)HookGetState; orig = &s_origGetState; }
                    if (IMAGE_ORDINAL(names->u1.Ordinal) == 100) { hook = (void*)HookGetStateEx; orig = &s_origGetStateEx; }
                    if (IMAGE_ORDINAL(names->u1.Ordinal) == 4) { hook = (void*)HookGetCaps; orig = (XInputGetState_t*)&s_origGetCaps; }
                }
                else
                {
                    auto byName = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
                    if (strcmp((char*)byName->Name, "XInputGetState") == 0) { hook = (void*)HookGetState; orig = &s_origGetState; }
                }
                if (!hook) continue;
                DWORD old;
                VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
                *orig = (XInputGetState_t)iat->u1.Function;
                iat->u1.Function = (ULONG_PTR)hook;
                VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
                patched++;
            }
        }
        return patched;
    }

    // All memory inspection goes through ReadProcessMemory on our own process: a bad address just fails.
    // A raw access violation would reach the game's crash handler before any __except and kill the game.
    static bool SafeRead(uint64_t addr, void* out, size_t len)
    {
        if (addr < 0x10000) return false;
        SIZE_T got = 0;
        return ReadProcessMemory(GetCurrentProcess(), (LPCVOID)addr, out, len, &got) && got == len;
    }

    // Visits the player's heap allocation in 1 MB snapshots. fn(chunkAddr, data, size, ctx).
    using ChunkFn = void (*)(uint64_t, const uint8_t*, size_t, void*);
    // Actor heap: the allocation that held the companion's process record last time it was found.
    // After the player respawns (e.g. as Ellie) the player object can live in a different allocation.
    static std::atomic<uint64_t> s_actorHeapHint{0};
    static thread_local bool t_scanAllMemory = false;   // set by callers that need a full sweep

    static size_t ForEachPlayerHeapChunk(ChunkFn fn, void* ctx)
    {
        static thread_local uint8_t* buf = (uint8_t*)VirtualAlloc(nullptr, 1 << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        constexpr size_t kBuf = 1 << 20;
        MEMORY_BASIC_INFORMATION mbi;
        void* alloc = nullptr;
        if (!t_scanAllMemory)
        {
            uint64_t hint = s_actorHeapHint ? s_actorHeapHint.load() : PlayerPtrAddr;
            if (!hint || VirtualQuery((void*)hint, &mbi, sizeof(mbi)) != sizeof(mbi)) return 0;
            alloc = mbi.AllocationBase;
        }
        size_t scanned = 0;
        for (uint8_t* p = (uint8_t*)alloc; VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi) && (t_scanAllMemory || mbi.AllocationBase == alloc);
             p = (uint8_t*)mbi.BaseAddress + mbi.RegionSize)
        {
            if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & PAGE_READWRITE)) continue;
            if (t_scanAllMemory && (mbi.Type != MEM_PRIVATE || mbi.RegionSize > (1ull << 35))) continue;
            if (!buf) return 0;
            for (size_t o = 0; o < mbi.RegionSize; o += kBuf)
            {
                size_t n = min(kBuf, mbi.RegionSize - o);
                uint64_t a = (uint64_t)mbi.BaseAddress + o;
                SIZE_T got = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)a, buf, n, &got) || got != n) continue;
                fn(a, buf, n, ctx);
                scanned += n;
            }
        }
        return scanned;
    }

    struct VtScan { uint64_t vt; uint64_t* out; int maxOut; int count; };
    static void VtScanChunk(uint64_t a, const uint8_t* d, size_t n, void* ctx)
    {
        auto s = (VtScan*)ctx;
        for (size_t i = 0; i + 8 <= n; i += 16)
            if (*(const uint64_t*)(d + i) == s->vt) { if (s->count < s->maxOut) s->out[s->count] = a + i; s->count++; }
    }

    // Objects in the actor heap whose vtable lies in the exe and whose float3 at +0x1b0 is within radius of `me`.
    struct NearScan { float me[3]; float r2; uint64_t lo, hi; uint64_t* out; uint64_t* vts; int maxOut; int count; };
    static void NearScanChunk(uint64_t a, const uint8_t* d, size_t n, void* ctx)
    {
        auto s = (NearScan*)ctx;
        for (size_t i = 0; i + 0x1bc <= n; i += 16)
        {
            uint64_t vt = *(const uint64_t*)(d + i);
            if (vt < s->lo || vt >= s->hi) continue;
            const float* v = (const float*)(d + i + 0x1b0);
            float dx = v[0] - s->me[0], dy = v[1] - s->me[1], dz = v[2] - s->me[2];
            if (!(dx * dx + dy * dy + dz * dz <= s->r2) || a + i == PlayerPtrAddr) continue;
            if (s->count < s->maxOut) { s->out[s->count] = a + i; s->vts[s->count] = vt - s->lo; }
            s->count++;
        }
    }

    // Objects whose vtable (pointer into the exe's .rdata) contains any of the given function addresses
    // within its first kSlots entries. Each distinct vtable is checked once.
    struct VtContains
    {
        static constexpr int kSlots = 0x300;
        uint64_t lo, hi;                 // .rdata-ish range: exe image
        const uint64_t* funcs; int nFuncs;
        uint64_t seenVt[2048]; bool seenHit[2048]; int nSeen;
        uint64_t* out; uint64_t* outVt; int maxOut; int count;
    };
    static bool VtHasFunc(VtContains* s, uint64_t vt)
    {
        for (int i = 0; i < s->nSeen; i++) if (s->seenVt[i] == vt) return s->seenHit[i];
        static uint64_t slots[VtContains::kSlots];
        bool hit = false;
        if (SafeRead(vt, slots, sizeof(slots)))
            for (int k = 0; k < VtContains::kSlots && !hit; k++)
                for (int f = 0; f < s->nFuncs; f++) if (slots[k] == s->funcs[f]) { hit = true; break; }
        if (s->nSeen < 2048) { s->seenVt[s->nSeen] = vt; s->seenHit[s->nSeen] = hit; s->nSeen++; }
        return hit;
    }
    static void VtContainsChunk(uint64_t a, const uint8_t* d, size_t n, void* ctx)
    {
        auto s = (VtContains*)ctx;
        for (size_t i = 0; i + 8 <= n; i += 16)
        {
            uint64_t vt = *(const uint64_t*)(d + i);
            if (vt < s->lo || vt >= s->hi || (vt & 7)) continue;
            if (!VtHasFunc(s, vt)) continue;
            if (s->count < s->maxOut) { s->out[s->count] = a + i; s->outVt[s->count] = vt - s->lo; }
            s->count++;
        }
    }

    static int FindInPlayerHeap(uint64_t vt, uint64_t* out, int maxOut, size_t* scanned)
    {
        VtScan s{ vt, out, maxOut, 0 };
        *scanned = ForEachPlayerHeapChunk(VtScanChunk, &s);
        return s.count;
    }
    static bool ReadPlayerPos(float out[3])
    {
        return PlayerPtrAddr && SafeRead(PlayerPtrAddr + 0x1b0, out, sizeof(float) * 3);
    }

    // ---- Companion (Ellie) tracking ----
    // Characters relocate in memory; the engine keeps a stable process record whose slot holds the
    // current address (two consecutive slots with the same pointer). We remember that slot.
    constexpr uint64_t kEllieVtRva = 0x2cf7248;     // Buddy subclass used by Ellie (build 3817329)
    constexpr uint64_t kPosOffset = 0x1b0;          // float3 world position (shared with Player)
    static std::atomic<uint64_t> s_ellieSlot{0};
    static std::atomic<bool> s_ellieForce{false};
    static float s_ellieOffset[3]{};

    static bool LooksLikeNpc(uint64_t obj, uint64_t lo);
    static uint64_t EllieAddr()
    {
        uint64_t slot = s_ellieSlot, a = 0, b = 0;
        if (!slot || !SafeRead(slot, &a, 8) || !SafeRead(slot + 8, &b, 8) || a != b) return 0;
        uint64_t vt = 0;
        uint64_t lo = (uint64_t)GetModuleHandleW(nullptr);
        if (!SafeRead(a, &vt, 8) || (vt != lo + kEllieVtRva && !LooksLikeNpc(a, lo))) return 0;   // census slots may hold other buddy classes
        return a;
    }

    // One pass: slot pairs (q[k] == q[k+1]) whose target object has the companion vtable.
    // Independent of relocation timing because it never searches for a specific address.
    struct PairScan { uint64_t vt; uint64_t slots[32]; uint64_t targets[32]; int n; };
    static void PairScanChunk(uint64_t base, const uint8_t* d, size_t len, void* ctx)
    {
        auto s = (PairScan*)ctx;
        for (size_t k = 0; k + 16 <= len; k += 8)
        {
            uint64_t p = *(const uint64_t*)(d + k);
            if (p < 0x10000 || (p & 15) || p != *(const uint64_t*)(d + k + 8)) continue;
            uint64_t vt = 0;
            if (!SafeRead(p, &vt, 8) || vt != s->vt) continue;
            if (s->n < 32) { s->slots[s->n] = base + k; s->targets[s->n] = p; }
            s->n++;
        }
    }

    // ---- NPC census: every process record (slot pair + 0x7f header) whose object looks like an NPC ----
    // NPC test: obj+0x1d18 -> controller whose vtable is the NPC controller class seen on Ellie and enemies.
    constexpr uint64_t kNpcCtlVtRva = 0x3092bf8;
    struct NpcScan { uint64_t lo, ctlVt; uint64_t slots[128]; uint64_t objs[128]; int n; };
    static bool LooksLikeNpc(uint64_t obj, uint64_t lo)
    {
        uint64_t vt = 0, p = 0, pvt = 0;
        return SafeRead(obj, &vt, 8) && vt > lo && vt < lo + 0x8000000 && SafeRead(obj + 0x1d18, &p, 8) &&
               SafeRead(p, &pvt, 8) && pvt == lo + kNpcCtlVtRva;
    }
    static void NpcScanChunk(uint64_t base, const uint8_t* d, size_t len, void* ctx)
    {
        auto s = (NpcScan*)ctx;
        for (size_t k = 0x40; k + 16 <= len; k += 8)
        {
            uint64_t p = *(const uint64_t*)(d + k);
            if (p < 0x10000 || (p & 15) || p != *(const uint64_t*)(d + k + 8)) continue;
            if ((*(const uint64_t*)(d + k - 0x40) >> 56) != 0x7f) continue;   // process-record header
            if (!LooksLikeNpc(p, s->lo)) continue;
            bool dup = false;
            for (int i = 0; i < s->n && i < 128; i++) if (s->objs[i] == p) { dup = true; break; }
            if (dup) continue;
            if (s->n < 128) { s->slots[s->n] = base + k; s->objs[s->n] = p; }
            s->n++;
        }
    }
    // Fills slots[] with NPC record slots (stable handles; deref slot for the current address). ~1 s.
    static int ScanNpcSlots(uint64_t* slots, int maxOut)
    {
        static std::mutex lock; std::lock_guard<std::mutex> g(lock);
        static NpcScan s;
        memset(&s, 0, sizeof(s));
        s.lo = (uint64_t)GetModuleHandleW(nullptr);
        ForEachPlayerHeapChunk(NpcScanChunk, &s);
        int n = min(s.n, min(maxOut, 128));
        memcpy(slots, s.slots, n * sizeof(uint64_t));
        return n;
    }
    static uint64_t SlotObj(uint64_t slot)
    {
        uint64_t a = 0, b = 0;
        if (!slot || !SafeRead(slot, &a, 8) || !SafeRead(slot + 8, &b, 8) || a != b) return 0;
        return LooksLikeNpc(a, (uint64_t)GetModuleHandleW(nullptr)) ? a : 0;
    }
    // Game thread only: the NPC's script name (vfunc 0x28), e.g. "ellie".
    static const char* NpcName(uint64_t obj)
    {
        uint64_t vt = 0, fn = 0;
        if (!obj || !SafeRead(obj, &vt, 8) || !SafeRead(vt + 0x28, &fn, 8) || !fn) return nullptr;
        const char* n = ((const char* (*)(uint64_t))fn)(obj);
        char probe[2];
        return (n && SafeRead((uint64_t)n, probe, 1)) ? n : nullptr;
    }

    // Finds the companion's record slot: a slot pair pointing at a companion-vtable object, inside a
    // process record (the qword 0x38 bytes before the slot points into the exe). Takes ~1-2 s.
    static uint64_t FindEllieSlot()
    {
        static PairScan ps;
        memset(&ps, 0, sizeof(ps));
        uint64_t lo = (uint64_t)GetModuleHandleW(nullptr);
        auto nt = (IMAGE_NT_HEADERS*)((uint8_t*)lo + ((IMAGE_DOS_HEADER*)lo)->e_lfanew);
        uint64_t hi = lo + nt->OptionalHeader.SizeOfImage;
        ps.vt = lo + kEllieVtRva;
        // Pass 1: the known actor heap (fast). Pass 2: every private RW region (after the player moved heaps).
        for (int pass = 0; pass < 2; pass++)
        {
            ps.n = 0;
            t_scanAllMemory = pass == 1;
            ForEachPlayerHeapChunk(PairScanChunk, &ps);
            t_scanAllMemory = false;
            for (int i = 0; i < ps.n && i < 32; i++)
            {
                // Process-table records start 0x40 before the slot with a header whose top byte is 0x7f
                // (e.g. 7f00000200000580). The qword at -0x38 varies (exe vtable or heap pointer).
                uint64_t recHdr = 0;
                (void)lo; (void)hi;
                if (SafeRead(ps.slots[i] - 0x40, &recHdr, 8) && (recHdr >> 56) == 0x7f)
                {
                    s_actorHeapHint = ps.slots[i];   // remember which allocation holds actors
                    return ps.slots[i];
                }
            }
        }
        return 0;
    }
    // ---- Companion function gates: skip chosen engine functions when called for the companion ----
    // Each slot detours one function. When enabled and the chosen argument (0=rcx, 1=rdx) equals the
    // companion's current address, the call returns `ret` instead of running.
    // shortcut: forwards only the 4 register args; only gate functions taking <= 4 integer args.
    static std::atomic<uint64_t> s_ellieCached{0};   // refreshed every frame by Tick()
    static std::atomic<int> s_recMode{0};            // track: 0 idle, 1 recording, 2 playing
    struct Gate { uint64_t rva; uintptr_t tramp; int argIdx; uint64_t ret; std::atomic<bool> on; std::atomic<uint64_t> skipped; };
    static Gate s_gates[8];
    using Fn4 = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);

    template <int N>
    static uint64_t GateHook(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
    {
        Gate& g = s_gates[N];
        uint64_t e = s_ellieCached;
        if (g.on && e && (g.argIdx == 0 ? a : b) == e) { g.skipped++; return g.ret; }
        return ((Fn4)g.tramp)(a, b, c, d);
    }
    static void* const kGateHooks[8] = { (void*)GateHook<0>, (void*)GateHook<1>, (void*)GateHook<2>, (void*)GateHook<3>,
                                         (void*)GateHook<4>, (void*)GateHook<5>, (void*)GateHook<6>, (void*)GateHook<7> };

    // Installs (once per rva) and configures a gate. Returns the slot or -1.
    static int GateSet(uint64_t rva, int argIdx, uint64_t ret, bool on)
    {
        int slot = -1;
        for (int i = 0; i < 8; i++) if (s_gates[i].rva == rva) { slot = i; break; }
        if (slot < 0)
        {
            for (int i = 0; i < 8; i++) if (!s_gates[i].rva) { slot = i; break; }
            if (slot < 0) return -1;
            uintptr_t addr = (uintptr_t)GetModuleHandleW(nullptr) + rva;
            size_t len = Memory::GetInstructionSize(addr, 14);   // whole instructions covering the 14-byte jmp
            uintptr_t tramp = len ? Memory::CreatePrologueHook(addr, 14) : 0;
            if (!tramp) return -1;
            s_gates[slot].tramp = tramp;
            s_gates[slot].rva = rva;
            Memory::DetourFunction64((void*)addr, kGateHooks[slot], (DWORD)len);
        }
        s_gates[slot].argIdx = argIdx; s_gates[slot].ret = ret; s_gates[slot].on = on;
        return slot;
    }

    // ---- Call probes (research): count calls of a function and keep its last rcx/rdx ----
    // shortcut: copies the prologue as is, so only probe functions whose first 14+ bytes hold no RIP-relative operand.
    struct Probe { uint64_t rva; uintptr_t tramp; std::atomic<uint64_t> calls; std::atomic<uint64_t> rcx, rdx; };
    static Probe s_probes[4];
    template <int N>
    static uint64_t ProbeHook(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
    {
        Probe& p = s_probes[N];
        p.calls++; p.rcx = a; p.rdx = b;
        return ((Fn4)p.tramp)(a, b, c, d);
    }
    static void* const kProbeHooks[4] = { (void*)ProbeHook<0>, (void*)ProbeHook<1>, (void*)ProbeHook<2>, (void*)ProbeHook<3> };
    static int ProbeSet(uint64_t rva)
    {
        for (int i = 0; i < 4; i++) if (s_probes[i].rva == rva) return i;
        for (int i = 0; i < 4; i++)
        {
            if (s_probes[i].rva) continue;
            uintptr_t addr = (uintptr_t)GetModuleHandleW(nullptr) + rva;
            size_t len = Memory::GetInstructionSize(addr, 14);
            uintptr_t tramp = len ? Memory::CreatePrologueHook(addr, 14) : 0;
            if (!tramp) return -1;
            s_probes[i].tramp = tramp; s_probes[i].rva = rva;
            Memory::DetourFunction64((void*)addr, kProbeHooks[i], (DWORD)len);
            return i;
        }
        return -1;
    }

    // ---- Companion look swap: spawn the companion with another character's look ----
    // Buddy::Init(this, const ProcessSpawnInfo&) runs before the look is applied. We rewrite the look
    // SID inside the spawn info (and one pointer level below) when it matches the companion's look.
    constexpr uint64_t kBuddyInitRva = 0x146d2cc;
    static std::atomic<uint64_t> s_swapFromLook{0}, s_swapToLook{0};
    static std::atomic<uint64_t> s_swapHits{0}, s_buddyInits{0};
    static uintptr_t s_buddyInitTramp = 0;

    static int ReplaceSidIn(uint64_t base, size_t len, uint64_t from, uint64_t to)
    {
        static uint64_t buf[0x100];
        if (len > sizeof(buf) || !SafeRead(base, buf, len)) return 0;
        int n = 0;
        for (size_t k = 0; k < len / 8; k++)
            if (buf[k] == from) { SIZE_T w; if (WriteProcessMemory(GetCurrentProcess(), (LPVOID)(base + k * 8), &to, 8, &w)) n++; }
        return n;
    }

    static uint64_t BuddyInitHook(uint64_t self, uint64_t spawnInfo, uint64_t c, uint64_t d)
    {
        s_buddyInits++;
        uint64_t from = s_swapFromLook, to = s_swapToLook;
        if (from && to && spawnInfo)
        {
            int n = ReplaceSidIn(spawnInfo, 0x400, from, to);
            static uint64_t ptrs[0x80];
            if (SafeRead(spawnInfo, ptrs, sizeof(ptrs)))
                for (int k = 0; k < 0x80; k++)
                    if (ptrs[k] > 0x10000000 && !(ptrs[k] & 7)) n += ReplaceSidIn(ptrs[k], 0x400, from, to);
            if (n) s_swapHits += n;
        }
        return ((Fn4)s_buddyInitTramp)(self, spawnInfo, c, d);
    }

    static bool InstallBuddyInitHook()
    {
        uintptr_t addr = (uintptr_t)GetModuleHandleW(nullptr) + kBuddyInitRva;
        size_t len = Memory::GetInstructionSize(addr, 14);
        s_buddyInitTramp = len ? Memory::CreatePrologueHook(addr, 14) : 0;
        if (!s_buddyInitTramp) return false;
        Memory::DetourFunction64((void*)addr, (void*)BuddyInitHook, (DWORD)len);
        return true;
    }

    // ---- Peer link: exchange local player locator, apply the remote one to the companion ----
    constexpr uint64_t kRotOffset = 0x1c0;          // quaternion (x,y,z,w) following the position
    constexpr uint32_t kMagic = 0x4F434C54;         // "TLCO"
    constexpr uint16_t kVersion = 6;               // v2: flags (bit0 crouched); v3: task name; v4: health; v5: world packets (enemies, reports); v6: aim ray in pad packets
    constexpr uint16_t kKindState = 1, kKindEnemies = 2, kKindReport = 3;
    constexpr ULONGLONG kRemoteStaleMs = 500;

#pragma pack(push, 1)
    struct StatePacket { uint32_t magic; uint16_t version; uint16_t kind; uint32_t seq; float pos[3]; float rot[4]; uint32_t flags; char task[48]; int32_t health; };
    constexpr uint32_t kFlagCrouched = 1, kFlagDead = 2;
    constexpr uint64_t kCrouchedOffset = 0x4a38;    // Player: 1 while crouched (build 3817329)
#pragma pack(pop)

    // Local player health (get-player-health native), sampled on the game thread by Tick().
    static int32_t s_localHealth = 100;
    static SOCKET s_peerSock = INVALID_SOCKET;
    static sockaddr_in s_peerAddr{};
    static std::atomic<bool> s_peerOn{false};
    static std::mutex s_remoteLock;
    static StatePacket s_remote{};
    static ULONGLONG s_remoteAt = 0;
    static uint32_t s_sendSeq = 0;
    static std::atomic<uint64_t> s_sent{0}, s_recv{0}, s_rejected{0};
    static float s_applyOffset[3]{};                // debug offset added to the applied position (loopback test)

    static bool SaneLocator(const float pos[3], const float rot[4])
    {
        float q = 0;
        for (int i = 0; i < 3; i++) if (!std::isfinite(pos[i]) || fabsf(pos[i]) > 100000.f) return false;
        for (int i = 0; i < 4; i++) { if (!std::isfinite(rot[i])) return false; q += rot[i] * rot[i]; }
        return q > 0.9f && q < 1.1f;
    }

    static bool AcceptWorldPacket(const uint8_t* buf, int n);
    static DWORD WINAPI PeerRecvThread(LPVOID)
    {
        static uint8_t buf[2048];
        StatePacket pk;
        for (;;)
        {
            SOCKET s = s_peerSock;
            if (s == INVALID_SOCKET) return 0;
            sockaddr_in from{}; int fromLen = sizeof(from);
            int n = recvfrom(s, (char*)buf, sizeof(buf), 0, (sockaddr*)&from, &fromLen);
            if (n == SOCKET_ERROR) { if (!s_peerOn) return 0; Sleep(1); continue; }
            if (from.sin_addr.s_addr != s_peerAddr.sin_addr.s_addr) { s_rejected++; continue; }
            if (n != sizeof(pk)) { if (!AcceptWorldPacket(buf, n)) s_rejected++; continue; }
            memcpy(&pk, buf, sizeof(pk));
            // Trust boundary: only the configured peer, exact size, known magic/version, sane floats.
            if (pk.magic != kMagic || pk.version != kVersion || pk.kind != kKindState || !SaneLocator(pk.pos, pk.rot)) { s_rejected++; continue; }
            // Task name is display-only text from the network: force termination and printable chars.
            pk.task[sizeof(pk.task) - 1] = 0;
            for (char& ch : pk.task) if (ch && (ch < 32 || ch > 126)) ch = '?';
            std::lock_guard<std::mutex> g(s_remoteLock);
            if ((int32_t)(pk.seq - s_remote.seq) > 0 || GetTickCount64() - s_remoteAt > kRemoteStaleMs)
            {
                s_remote = pk; s_remoteAt = GetTickCount64(); s_recv++;
            }
        }
    }

    static bool PeerStart(const char* ip, uint16_t port, uint16_t localPort = 0)
    {
        if (s_peerOn) return true;
        sockaddr_in peer{}; peer.sin_family = AF_INET; peer.sin_port = htons(port);
        if (inet_pton(AF_INET, ip, &peer.sin_addr) != 1) return false;
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return false;
        sockaddr_in local{}; local.sin_family = AF_INET; local.sin_port = htons(localPort ? localPort : port);
        // Loopback peers only need loopback; a remote peer needs the LAN/internet interface.
        local.sin_addr.s_addr = (peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);
        if (bind(s, (sockaddr*)&local, sizeof(local)) != 0) { closesocket(s); return false; }
        s_peerAddr = peer; s_peerSock = s; s_peerOn = true;
        { std::lock_guard<std::mutex> g(s_remoteLock); s_remote = {}; s_remoteAt = 0; }
        CreateThread(nullptr, 0, PeerRecvThread, nullptr, 0, nullptr);
        return true;
    }

    static void PeerStop()
    {
        s_peerOn = false;
        SOCKET s = s_peerSock; s_peerSock = INVALID_SOCKET;
        if (s != INVALID_SOCKET) closesocket(s);   // unblocks the receive thread
    }

    static void PeerSendLocal()
    {
        StatePacket pk{ kMagic, kVersion, 1, ++s_sendSeq, {}, {}, 0, {}, s_localHealth };
        memcpy(pk.task, CoopTaskName, sizeof(pk.task));
        pk.task[sizeof(pk.task) - 1] = 0;
        uint8_t crouched = 0;
        if (PlayerPtrAddr && SafeRead(PlayerPtrAddr + kCrouchedOffset, &crouched, 1) && crouched == 1) pk.flags |= kFlagCrouched;
        if (s_localHealth <= 0) pk.flags |= kFlagDead;
        if (!PlayerPtrAddr || !SafeRead(PlayerPtrAddr + kPosOffset, pk.pos, sizeof(pk.pos)) ||
            !SafeRead(PlayerPtrAddr + kRotOffset, pk.rot, sizeof(pk.rot)) || !SaneLocator(pk.pos, pk.rot)) return;
        if (sendto(s_peerSock, (const char*)&pk, sizeof(pk), 0, (sockaddr*)&s_peerAddr, sizeof(s_peerAddr)) == sizeof(pk)) s_sent++;
    }

    // Puppet mode 1 ("move"): AI stays on and the companion is steered with the script native
    // npc-move-to, so walking/running/turning come from her own animation system. Far drift teleports.
    static std::atomic<int> s_puppetMode{1};          // 0 teleport (AI gated), 1 move-to (AI on)
    static ULONGLONG s_lastMoveCmd = 0;
    static float s_lastRemotePos[3]{}; static ULONGLONG s_lastRemoteT = 0; static float s_remoteSpeed = 0;
    static std::atomic<uint64_t> s_moveCmds{0}, s_teleports{0};

    // The companion NPC (the chapter's buddy) chosen by the census; drives npc-move-to and the stance sync.
    static char s_companionName[48] = "ellie";
    static std::atomic<uint64_t> s_companionSid{0};
    static char s_companionOverride[48]{};   // ini CompanionName (empty = auto)

    static void CallMoveTo(const float pos[3], const float rot[4], int speed)
    {
        alignas(16) static float bf[20];
        memset(bf, 0, sizeof(bf));
        ((uint32_t*)bf)[0] = ((uint32_t*)bf)[1] = 0x7fcccccc;   // world-space binding
        bf[11] = 1.0f;
        bf[12] = pos[0]; bf[13] = pos[1]; bf[14] = pos[2];
        bf[16] = rot[0]; bf[17] = rot[1]; bf[18] = rot[2]; bf[19] = rot[3];
        static uintptr_t fn = 0;
        if (!fn)
        {
            uintptr_t entry = ScriptManager_LookupClass ? ScriptManager_LookupClass(SID("npc-move-to"), 0) : 0;
            if (!entry || !SafeRead(entry + 8, &fn, 8)) { fn = 0; return; }
        }
        uint64_t argv[8] = { s_companionSid ? s_companionSid.load() : SID("ellie"), (uint64_t)bf, (uint64_t)speed, 0, SID("none"), 0, 0, 0 };
        uint64_t ret = 0;
        ((void (*)(uint64_t*, uint32_t, uint64_t*))fn)(&ret, 8, argv);
        s_moveCmds++;
    }

    // Companion demeanor controller: npc+0x1d18 -> [+8] -> [0]. Its vfunc 0x218 is SetDemeanor(idx), which
    // stores the index at +0x78 unless the byte at +0x8e is set. The NPC audio code treats demeanor 3 as crouched.
    static uint64_t CompanionDemeanorCtl(uint64_t e)
    {
        uint64_t p = 0, q = 0, o = 0;
        if (!e || !SafeRead(e + 0x1d18, &p, 8) || !SafeRead(p + 8, &q, 8) || !SafeRead(q, &o, 8) || (o & 7)) return 0;
        uint64_t vt = 0, lo = (uint64_t)GetModuleHandleW(nullptr);
        // Any controller class whose vfunc 0x218 is SetDemeanor (rva 0x150cbb4): Ellie's (vt 0x30b1f30) and other buddies'.
        uint64_t fn = 0;
        if (!SafeRead(o, &vt, 8) || vt < lo || vt > lo + 0x8000000 || !SafeRead(vt + 0x218, &fn, 8) || fn != lo + 0x150cbb4) return 0;
        return o;
    }
    // Hook on SetDemeanor: the buddy AI re-requests its own demeanor every frame, so an override has to
    // replace the index inside the setter (only for the companion's controller).
    constexpr uint64_t kSetDemeanorRva = 0x150cbb4;
    static uintptr_t s_setDemeanorTramp = 0;
    static std::atomic<int> s_demeanorOverride{-1};    // -1 off, else forced index for the companion
    static std::atomic<uint64_t> s_companionCtl{0};     // refreshed by Tick()
    static std::atomic<uint64_t> s_demeanorRewrites{0};
    static uint64_t SetDemeanorHook(uint64_t self, uint64_t idx, uint64_t c, uint64_t d)
    {
        int o = s_demeanorOverride;
        if (o >= 0 && self && self == s_companionCtl) { if ((int)idx != o) s_demeanorRewrites++; idx = (uint64_t)o; }
        return ((Fn4)s_setDemeanorTramp)(self, idx, c, d);
    }
    static bool InstallSetDemeanorHook()
    {
        uintptr_t addr = (uintptr_t)GetModuleHandleW(nullptr) + kSetDemeanorRva;
        size_t len = Memory::GetInstructionSize(addr, 14);
        s_setDemeanorTramp = len ? Memory::CreatePrologueHook(addr, 14) : 0;
        if (!s_setDemeanorTramp) return false;
        Memory::DetourFunction64((void*)addr, (void*)SetDemeanorHook, (DWORD)len);
        return true;
    }

    // Game thread only.
    static void SetCompanionDemeanor(uint64_t ctl, int idx)
    {
        uint64_t vt = 0, fn = 0;
        if (!SafeRead(ctl, &vt, 8) || !SafeRead(vt + 0x218, &fn, 8) || !fn) return;
        ((void (*)(uint64_t, uint64_t))fn)(ctl, (uint64_t)idx);
    }

    // Companion stance: demeanor 3 is the crouched demeanor (verified on screen, build 3817329). While the
    // remote player crouches the SetDemeanor hook pins it; otherwise the AI picks its own demeanor.
    constexpr int kCrouchDemeanor = 3;
    static int s_appliedCrouch = 0;
    static std::atomic<bool> s_syncCrouch{true};
    static std::atomic<uint64_t> s_demeanorCmds{0};
    static void SyncCompanionStance(bool crouched, uint64_t e)
    {
        if (!s_syncCrouch) crouched = false;
        if (s_appliedCrouch == (int)crouched) return;
        s_appliedCrouch = crouched;
        s_demeanorOverride = crouched ? kCrouchDemeanor : -1;
        if (uint64_t ctl = CompanionDemeanorCtl(e)) { s_companionCtl = ctl; SetCompanionDemeanor(ctl, crouched ? kCrouchDemeanor : 0); }
        s_demeanorCmds++;
    }

    static void ApplyRemoteMoveTo(const StatePacket& r, uint64_t e)
    {
        ULONGLONG now = GetTickCount64();
        if (s_lastRemoteT && now > s_lastRemoteT)
        {
            float dx = r.pos[0] - s_lastRemotePos[0], dz = r.pos[2] - s_lastRemotePos[2];
            float v = sqrtf(dx * dx + dz * dz) * 1000.0f / (float)(now - s_lastRemoteT);
            s_remoteSpeed = s_remoteSpeed * 0.7f + v * 0.3f;   // smoothed m/s
        }
        memcpy(s_lastRemotePos, r.pos, sizeof(s_lastRemotePos)); s_lastRemoteT = now;
        bool crouched = (r.flags & kFlagCrouched) != 0;
        SyncCompanionStance(crouched, e);
        if (now - s_lastMoveCmd < 250) return;
        s_lastMoveCmd = now;
        float cur[3];
        if (!SafeRead(e + kPosOffset, cur, sizeof(cur))) return;
        float dx = r.pos[0] - cur[0], dy = r.pos[1] - cur[1], dz = r.pos[2] - cur[2];
        if (dx * dx + dy * dy + dz * dz > 8.0f * 8.0f)
        {
            SIZE_T w;   // too far behind (or a different floor): snap
            WriteProcessMemory(GetCurrentProcess(), (LPVOID)(e + kPosOffset), r.pos, sizeof(r.pos), &w);
            WriteProcessMemory(GetCurrentProcess(), (LPVOID)(e + kRotOffset), r.rot, sizeof(r.rot), &w);
            s_teleports++;
            return;
        }
        int speed = crouched ? 0 : (s_remoteSpeed < 1.6f ? 0 : (s_remoteSpeed < 3.2f ? 1 : 2));
        CallMoveTo(r.pos, r.rot, speed);
    }

    static void ApplyRemoteToCompanion()
    {
        StatePacket r;
        {
            std::lock_guard<std::mutex> g(s_remoteLock);
            if (!s_remoteAt || GetTickCount64() - s_remoteAt > kRemoteStaleMs) r.magic = 0;
            else r = s_remote;
        }
        uint64_t e = EllieAddr();
        if (!e) return;
        if (r.magic != kMagic) { SyncCompanionStance(false, e); return; }   // partner gone: give the stance back to the AI
        if (s_puppetMode == 1)
        {
            StatePacket shifted = r;
            for (int i = 0; i < 3; i++) shifted.pos[i] += s_applyOffset[i];
            ApplyRemoteMoveTo(shifted, e);
            return;
        }
        float p[3] = { r.pos[0] + s_applyOffset[0], r.pos[1] + s_applyOffset[1], r.pos[2] + s_applyOffset[2] };
        SIZE_T w;
        WriteProcessMemory(GetCurrentProcess(), (LPVOID)(e + kPosOffset), p, sizeof(p), &w);
        WriteProcessMemory(GetCurrentProcess(), (LPVOID)(e + kRotOffset), r.rot, sizeof(r.rot), &w);
    }

    // ---- Task lookup: the task manager (rva 0x471ce10) hashes modules; module [[+8]] -> sorted table
    // {count, keys*, values*} of groups; group [+0x28] -> same table of task nodes; node +0x28 = task symbol.
    struct SidTable { uint32_t count; uint32_t pad; uint64_t keys; uint64_t vals; };
    static uint64_t s_taskGroupNodes[4096]; static uint32_t s_taskGroupN = 0;   // siblings of the last node found
    static bool FindTaskNode(uint64_t want, uint64_t* outA, uint64_t* outB, uint64_t* outNode, int* seen)
    {
        uint64_t mgr = (uint64_t)GetModuleHandleW(nullptr) + 0x471ce10, buckets = 0, end = 0;
        uint32_t nb = 0;
        if (!SafeRead(mgr + 0x18, &buckets, 8) || !SafeRead(mgr + 0x98, &end, 8) || !SafeRead(mgr + 0xa8, &nb, 4) || nb > 100000) return false;
        static uint64_t keys[4096], vals[4096], gkeys[4096], gvals[4096];
        for (uint32_t bi = 0; bi < nb; bi++)
        {
            uint64_t e = 0;
            if (!SafeRead(buckets + bi * 8ull, &e, 8)) continue;
            for (int chain = 0; e && chain < 64; chain++)
            {
                uint64_t module = 0, next = 0, tp = 0;
                SafeRead(e, &next, 8); SafeRead(e + 0x18, &module, 8);
                SidTable t{};
                if (module && SafeRead(module + 8, &tp, 8) && SafeRead(tp, &tp, 8) && SafeRead(tp, &t, sizeof(t)) && t.count && t.count <= 4096 &&
                    SafeRead(t.keys, keys, t.count * 8ull) && SafeRead(t.vals, vals, t.count * 8ull))
                    for (uint32_t i = 0; i < t.count; i++)
                    {
                        uint64_t gp = 0; SidTable g{};
                        if (!SafeRead(vals[i] + 0x28, &gp, 8) || !SafeRead(gp, &g, sizeof(g)) || !g.count || g.count > 4096) continue;
                        if (!SafeRead(g.keys, gkeys, g.count * 8ull) || !SafeRead(g.vals, gvals, g.count * 8ull)) continue;
                        for (uint32_t j = 0; j < g.count; j++)
                        {
                            uint64_t sym = 0; (*seen)++;
                            if (gkeys[j] == want || (SafeRead(gvals[j] + 0x28, &sym, 8) && sym == want))
                            {
                                *outA = keys[i]; *outB = gkeys[j]; *outNode = gvals[j];
                                memcpy(s_taskGroupNodes, gvals, g.count * 8ull); s_taskGroupN = g.count;
                                return true;
                            }
                        }
                    }
                if (next == e) break;
                e = next;
            }
        }
        return false;
    }

    // ---- Shared world v1: enemies (host authoritative) ----
    // Both PCs run the same level, so NPCs carry the same script names (spawner names). The host streams
    // every NPC's locator/health; the companion kills, heals down and re-places its copies, and reports
    // damage/kills it dealt so the host applies them. The companion character itself is excluded.
    static std::atomic<bool> s_roleCompanion{false};
    static std::atomic<bool> s_enemySync{true};
    // Buddies in story order of preference: the first one present in the level is the companion NPC.
    static const char* const kBuddyNames[] = { "ellie", "tess", "bill", "henry", "sam", "tommy", "marlene" };

    using Native_t = void (*)(uint64_t*, uint32_t, uint64_t*);
    static uintptr_t NativeFn(const char* name)
    {
        static struct { StringId64 sid; uintptr_t fn; } cache[32]; static int n = 0;
        StringId64 sid = SID(name);
        for (int i = 0; i < n; i++) if (cache[i].sid == sid) return cache[i].fn;
        uintptr_t entry = ScriptManager_LookupClass ? ScriptManager_LookupClass(sid, 0) : 0, fn = 0;
        if (!entry || !SafeRead(entry + 8, &fn, 8) || fn < (uintptr_t)GetModuleHandleW(nullptr)) fn = 0;
        if (fn && n < 32) cache[n++] = { sid, fn };
        return fn;
    }
    // Game thread only.
    static uint64_t CallNative(const char* name, std::initializer_list<uint64_t> args)
    {
        uintptr_t fn = NativeFn(name);
        if (!fn) return 0;
        uint64_t argv[8]{}; uint32_t argc = 0;
        for (uint64_t a : args) if (argc < 8) argv[argc++] = a;
        uint64_t ret = 0;
        ((Native_t)fn)(&ret, argc, argv);
        return ret;
    }
    static uint64_t FloatArg(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

    // Census: the scan thread fills s_censusNew; Tick() resolves names (game thread) into s_npcs.
    struct NpcRec { uint64_t slot; StringId64 sid; char name[48]; };
    static std::mutex s_npcLock;
    static NpcRec s_npcs[128]; static int s_npcCount = 0;
    static uint64_t s_censusNew[128]; static int s_censusNewN = 0; static std::atomic<bool> s_censusReady{false};

    static void MergeCensus()   // game thread
    {
        if (!s_censusReady) return;
        static NpcRec next[128]; int m = 0;
        std::lock_guard<std::mutex> g(s_npcLock);
        for (int i = 0; i < s_censusNewN && m < 128; i++)
        {
            uint64_t slot = s_censusNew[i];
            int old = -1;
            for (int j = 0; j < s_npcCount; j++) if (s_npcs[j].slot == slot) { old = j; break; }
            if (old >= 0) { next[m++] = s_npcs[old]; continue; }
            const char* nm = NpcName(SlotObj(slot));
            if (!nm) continue;
            NpcRec r{ slot, 0, {} };
            strncpy_s(r.name, nm, _TRUNCATE);
            r.sid = SID(r.name);
            next[m++] = r;
        }
        memcpy(s_npcs, next, m * sizeof(NpcRec)); s_npcCount = m;
        s_censusReady = false;
        // The companion is the NPC with the buddy's name: a stable handle even when her class/vtable changes.
        int pick = -1;
        if (s_companionOverride[0]) { for (int j = 0; j < m && pick < 0; j++) if (strcmp(s_npcs[j].name, s_companionOverride) == 0) pick = j; }
        else for (const char* b : kBuddyNames) { for (int j = 0; j < m && pick < 0; j++) if (strcmp(s_npcs[j].name, b) == 0) pick = j; if (pick >= 0) break; }
        if (pick >= 0)
        {
            if (strcmp(s_companionName, s_npcs[pick].name) != 0) { strcpy_s(s_companionName, s_npcs[pick].name); LOG(L"Coop: companion NPC is '%S'\n", s_companionName); }
            s_companionSid = s_npcs[pick].sid;
            if (s_ellieSlot != s_npcs[pick].slot) s_ellieSlot = s_npcs[pick].slot;
        }
    }

    static DWORD WINAPI CensusThread(LPVOID)
    {
        for (;;)
        {
            Sleep(2000);
            if (!PlayerPtrAddr || s_censusReady) continue;
            uint64_t slots[128];
            int n = ScanNpcSlots(slots, 128);
            memcpy(s_censusNew, slots, n * sizeof(uint64_t)); s_censusNewN = n;
            s_censusReady = true;
        }
    }

#pragma pack(push, 1)
    struct EnemyEntry { StringId64 sid; float pos[3]; float rot[4]; int16_t health; uint8_t flags; uint8_t pad; };
    struct EnemyHeader { uint32_t magic; uint16_t version; uint16_t kind; uint32_t seq; uint16_t count; uint16_t pad; };
    constexpr int kMaxEnemies = 32;
    struct EnemyPacket { EnemyHeader h; EnemyEntry e[kMaxEnemies]; };
    struct ReportPacket { uint32_t magic; uint16_t version; uint16_t kind; uint32_t seq; StringId64 sid; int32_t health; uint32_t flags; };
    constexpr size_t kPadBytes = 0x540;            // the engine's processed pad state (memset size in the input update)
    // ray: the sender's reticle ray (origin x,y,z, direction x,y,z); direction all zero = not aiming / no fresh ray
    // shots: running count of the sender's real shots (the receiver fires the second Joel once per new shot)
    struct PadPacket { EnemyHeader h; float camYaw; float ray[6]; uint32_t shots; uint8_t pad[kPadBytes]; };
#pragma pack(pop)
    constexpr uint16_t kKindPad = 4;
    constexpr size_t kPadButtonsOffset = 0x528;    // button bitmask: L1 0x100, L2 0x200, R1 0x1000, R2 0x2000
    constexpr uint64_t kPadAimFireBits = 0x2000;   // R2 (fire) only: aiming works since GunMove::UpdateCamera is skipped for him; shots come as events
    static std::atomic<bool> s_stripAim{true};
    constexpr uint64_t kActivePadRva = 0x81e6f10;   // processed state of the active input device (pad or keyboard)
    static std::mutex s_remotePadLock;
    static PadPacket s_remotePad{}; static ULONGLONG s_remotePadAt = 0;
    alignas(16) static uint8_t s_p2Pad[kPadBytes]; static std::atomic<bool> s_p2PadLive{false};
    static std::atomic<uint64_t> s_padPktRecv{0};
    static std::atomic<bool> s_twoJoels{false};          // ini SecondPlayer = joel
    constexpr uint8_t kEnemyDead = 1;

    static std::mutex s_enemyLock;
    static EnemyPacket s_hostEnemies{}; static ULONGLONG s_hostEnemiesAt = 0; static bool s_hostEnemiesNew = false;
    static ReportPacket s_reports[64]; static int s_reportN = 0;
    static std::atomic<uint64_t> s_enemyPktSent{0}, s_enemyPktRecv{0}, s_reportsSent{0}, s_reportsRecv{0}, s_enemyKills{0}, s_enemyHeals{0}, s_enemyMoves{0};
    static uint32_t s_enemySeq = 0;

    // Receive-thread validation for the world packets (trust boundary).
    static bool AcceptWorldPacket(const uint8_t* buf, int n)
    {
        if (n < (int)sizeof(EnemyHeader)) return false;
        auto h = (const EnemyHeader*)buf;
        if (h->magic != kMagic || h->version != kVersion) return false;
        if (h->kind == kKindEnemies)
        {
            if (h->count > kMaxEnemies || n != (int)(sizeof(EnemyHeader) + h->count * sizeof(EnemyEntry))) return false;
            auto e = (const EnemyEntry*)(buf + sizeof(EnemyHeader));
            for (int i = 0; i < h->count; i++)
                if (!SaneLocator(e[i].pos, e[i].rot) || e[i].health < -1000 || e[i].health > 30000) return false;
            std::lock_guard<std::mutex> g(s_enemyLock);
            memcpy(&s_hostEnemies, buf, n); s_hostEnemiesAt = GetTickCount64(); s_hostEnemiesNew = true;
            s_enemyPktRecv++;
            return true;
        }
        if (h->kind == kKindPad)
        {
            if (n != (int)sizeof(PadPacket)) return false;
            auto p = (const PadPacket*)buf;
            if (!std::isfinite(p->camYaw) || fabsf(p->camYaw) > 10.0f) return false;
            for (int i = 0; i < 6; i++) if (!std::isfinite(p->ray[i]) || fabsf(p->ray[i]) > (i < 3 ? 100000.0f : 2.0f)) return false;
            // Pad floats come from the network: drop non-finite or out-of-range stick values (the rest is flags/counters).
            const float* f = (const float*)p->pad;
            for (int i = 0; i < 8; i++) if (!std::isfinite(f[i]) || fabsf(f[i]) > 2.0f) return false;
            std::lock_guard<std::mutex> g(s_remotePadLock);
            memcpy(&s_remotePad, buf, sizeof(PadPacket)); s_remotePadAt = GetTickCount64();
            s_padPktRecv++;
            return true;
        }
        if (h->kind == kKindReport)
        {
            if (n != (int)sizeof(ReportPacket)) return false;
            auto r = (const ReportPacket*)buf;
            if (r->health < -1000 || r->health > 30000) return false;
            std::lock_guard<std::mutex> g(s_enemyLock);
            if (s_reportN < 64) s_reports[s_reportN++] = *r;
            s_reportsRecv++;
            return true;
        }
        return false;
    }

    static void SendWorld(const void* p, int len)
    {
        if (s_peerSock != INVALID_SOCKET) sendto(s_peerSock, (const char*)p, len, 0, (sockaddr*)&s_peerAddr, sizeof(s_peerAddr));
    }

    static bool IsCompanionRec(const NpcRec& r) { return strcmp(r.name, s_companionName) == 0; }

    // Host: stream every NPC (10 Hz) and apply the companion's damage/kill reports.
    static void HostWorldTick()
    {
        static ULONGLONG last = 0;
        ULONGLONG now = GetTickCount64();
        {
            ReportPacket rep[64]; int n;
            { std::lock_guard<std::mutex> g(s_enemyLock); n = s_reportN; memcpy(rep, s_reports, n * sizeof(ReportPacket)); s_reportN = 0; }
            for (int i = 0; i < n; i++)
            {
                int32_t cur = (int32_t)CallNative("get-character-health", { rep[i].sid });
                if (cur <= 0) continue;
                if (rep[i].flags & kEnemyDead || rep[i].health <= 0) { CallNative("npc-kill", { rep[i].sid }); s_enemyKills++; }
                else if (rep[i].health < cur) { CallNative("set-object-health", { rep[i].sid, FloatArg((float)rep[i].health) }); s_enemyHeals++; }
            }
        }
        if (now - last < 100) return;
        last = now;
        static EnemyPacket pk;
        pk.h = { kMagic, kVersion, kKindEnemies, ++s_enemySeq, 0, 0 };
        std::lock_guard<std::mutex> g(s_npcLock);
        for (int i = 0; i < s_npcCount && pk.h.count < kMaxEnemies; i++)
        {
            if (IsCompanionRec(s_npcs[i])) continue;
            uint64_t o = SlotObj(s_npcs[i].slot);
            EnemyEntry& e = pk.e[pk.h.count];
            if (!o || !SafeRead(o + kPosOffset, e.pos, sizeof(e.pos)) || !SafeRead(o + kRotOffset, e.rot, sizeof(e.rot)) || !SaneLocator(e.pos, e.rot)) continue;
            e.sid = s_npcs[i].sid;
            int32_t h = (int32_t)CallNative("get-character-health", { e.sid });
            e.health = (int16_t)max(-1000, min(30000, h));
            e.flags = h <= 0 ? kEnemyDead : 0; e.pad = 0;
            pk.h.count++;
        }
        SendWorld(&pk, (int)(sizeof(EnemyHeader) + pk.h.count * sizeof(EnemyEntry)));
        s_enemyPktSent++;
    }

    // Companion: mirror the host's NPCs; report damage/kills done locally.
    static void CompanionWorldTick()
    {
        EnemyPacket pk;
        {
            std::lock_guard<std::mutex> g(s_enemyLock);
            if (!s_hostEnemiesNew || GetTickCount64() - s_hostEnemiesAt > 1000) return;
            s_hostEnemiesNew = false;
            memcpy(&pk, &s_hostEnemies, sizeof(EnemyHeader) + s_hostEnemies.h.count * sizeof(EnemyEntry));
        }
        static struct { StringId64 sid; ULONGLONG at; int32_t h; } sentRep[64]; static int nRep = 0;
        ULONGLONG now = GetTickCount64();
        std::lock_guard<std::mutex> g(s_npcLock);
        for (int i = 0; i < pk.h.count; i++)
        {
            const EnemyEntry& e = pk.e[i];
            int idx = -1;
            for (int j = 0; j < s_npcCount; j++) if (s_npcs[j].sid == e.sid) { idx = j; break; }
            if (idx < 0 || IsCompanionRec(s_npcs[idx])) continue;
            uint64_t o = SlotObj(s_npcs[idx].slot);
            if (!o) continue;
            int32_t local = (int32_t)CallNative("get-character-health", { e.sid });
            bool hostDead = (e.flags & kEnemyDead) || e.health <= 0;
            if (hostDead) { if (local > 0) { CallNative("npc-kill", { e.sid }); s_enemyKills++; } continue; }
            if (local < e.health)
            {
                // We hurt (or killed) it here: tell the host, at most twice a second per NPC.
                int k = -1;
                for (int r = 0; r < nRep; r++) if (sentRep[r].sid == e.sid) { k = r; break; }
                if (k < 0 && nRep < 64) { k = nRep++; sentRep[k] = { e.sid, 0, 0 }; }
                if (k >= 0 && (now - sentRep[k].at > 500 || sentRep[k].h != local))
                {
                    ReportPacket rp{ kMagic, kVersion, kKindReport, ++s_enemySeq, e.sid, local, local <= 0 ? (uint32_t)kEnemyDead : 0u };
                    SendWorld(&rp, sizeof(rp)); s_reportsSent++;
                    sentRep[k].at = now; sentRep[k].h = local;
                }
                continue;
            }
            if (local > e.health) { CallNative("set-object-health", { e.sid, FloatArg((float)e.health) }); s_enemyHeals++; }
            float cur[3];
            if (!SafeRead(o + kPosOffset, cur, sizeof(cur))) continue;
            float dx = e.pos[0] - cur[0], dy = e.pos[1] - cur[1], dz = e.pos[2] - cur[2];
            if (dx * dx + dy * dy + dz * dz > 3.0f * 3.0f)
            {
                SIZE_T w;   // drifted: snap to the host's copy
                WriteProcessMemory(GetCurrentProcess(), (LPVOID)(o + kPosOffset), e.pos, sizeof(e.pos), &w);
                WriteProcessMemory(GetCurrentProcess(), (LPVOID)(o + kRotOffset), e.rot, sizeof(e.rot), &w);
                s_enemyMoves++;
            }
        }
    }

    static void WorldTick()
    {
        MergeCensus();
        if (!s_peerOn || !s_enemySync || !PlayerPtrAddr) return;
        if (s_roleCompanion) CompanionWorldTick(); else HostWorldTick();
    }

    // Re-finds the companion after level loads / when lost. Runs off the game thread.
    static DWORD WINAPI CompanionWatchThread(LPVOID)
    {
        for (;;)
        {
            Sleep(3000);
            // The census usually finds her by name; this vtable sweep is the slow fallback (can take tens of seconds).
            static ULONGLONG lastSweep = 0;
            if ((s_peerOn || s_recMode == 2) && PlayerPtrAddr && !EllieAddr() && GetTickCount64() - lastSweep > 30000)
            {
                lastSweep = GetTickCount64();
                if (uint64_t slot = FindEllieSlot()) s_ellieSlot = slot;
            }
        }
    }

    // ---- Record / replay of the local player's locator: lets one PC stand in for the remote player ----
    struct Sample { uint32_t t; float pos[3]; float rot[4]; uint32_t flags; char task[48]; int32_t health; };
    static std::mutex s_recLock;
    static std::vector<Sample> s_rec;          // recorded or loaded track
    static ULONGLONG s_recT0 = 0;
    static bool s_playLoop = false;
    static size_t s_playIdx = 0;

    static void RecordTick()
    {
        Sample s{};
        if (!PlayerPtrAddr || !SafeRead(PlayerPtrAddr + kPosOffset, s.pos, sizeof(s.pos)) ||
            !SafeRead(PlayerPtrAddr + kRotOffset, s.rot, sizeof(s.rot)) || !SaneLocator(s.pos, s.rot)) return;
        uint8_t crouched = 0;
        if (SafeRead(PlayerPtrAddr + kCrouchedOffset, &crouched, 1) && crouched == 1) s.flags |= kFlagCrouched;
        s.t = (uint32_t)(GetTickCount64() - s_recT0);
        std::lock_guard<std::mutex> g(s_recLock);
        if (s_rec.size() < 200000) s_rec.push_back(s);   // ~55 min at 60 Hz
    }

    // Feeds the track into the remote-state slot exactly like received packets.
    static void PlayTick()
    {
        Sample s;
        {
            std::lock_guard<std::mutex> g(s_recLock);
            if (s_rec.empty()) { s_recMode = 0; return; }
            uint32_t now = (uint32_t)(GetTickCount64() - s_recT0);
            while (s_playIdx + 1 < s_rec.size() && s_rec[s_playIdx + 1].t <= now) s_playIdx++;
            if (s_playIdx + 1 >= s_rec.size() && now > s_rec.back().t)
            {
                if (!s_playLoop) { s_recMode = 0; return; }
                s_playIdx = 0; s_recT0 = GetTickCount64();
            }
            s = s_rec[s_playIdx];
        }
        std::lock_guard<std::mutex> g(s_remoteLock);
        s_remote = { kMagic, kVersion, 1, s_remote.seq + 1, { s.pos[0], s.pos[1], s.pos[2] }, { s.rot[0], s.rot[1], s.rot[2], s.rot[3] }, s.flags, {}, 100 };
        memcpy(s_remote.task, CoopTaskName, sizeof(s_remote.task));   // replay = same task
        s_remoteAt = GetTickCount64();
    }

    static bool TrackSave(const char* path)
    {
        std::lock_guard<std::mutex> g(s_recLock);
        FILE* f = nullptr;
        if (fopen_s(&f, path, "wb") || !f) return false;
        bool ok = fwrite(s_rec.data(), sizeof(Sample), s_rec.size(), f) == s_rec.size();
        fclose(f);
        return ok;
    }

    static bool TrackLoad(const char* path)
    {
        FILE* f = nullptr;
        if (fopen_s(&f, path, "rb") || !f) return false;
        std::vector<Sample> v;
        Sample s;
        while (fread(&s, sizeof(s), 1, f) == 1 && v.size() < 200000)
            if (SaneLocator(s.pos, s.rot)) v.push_back(s);   // file is untrusted input
        fclose(f);
        std::lock_guard<std::mutex> g(s_recLock);
        s_rec.swap(v);
        return !s_rec.empty();
    }

    // Npc::Update (virtual). Skipping it for the companion stops her AI (following, combat, behaviors)
    // while her animation keeps reacting to the locator we write. Verified on build 3817329.
    constexpr uint64_t kNpcUpdateRva = 0x140c1e8;
    static bool s_aiGateWanted = false;

    static void SyncAiGate(bool puppeting)
    {
        if (puppeting == s_aiGateWanted) return;
        s_aiGateWanted = puppeting;
        GateSet(kNpcUpdateRva, 0, 0, puppeting);
    }

    // ---- Script natives, run on the game thread ----
    // Look-swap respawn: the player is respawned with the given look id (e.g. t1x-ellie-costume-01),
    // which is how the game itself makes Ellie playable.
    static std::mutex s_pendingLock;
    static char s_pendingLook[64]{};
    static std::atomic<bool> s_pendingRespawn{false};
    static char s_lastNativeResult[96]{};

    // Packages the game loads in Ellie-playable chapters (sp-common). Loading them first prevents the
    // missing backpack/skeleton crash seen when respawning as Ellie in a Joel chapter.
    static const char* const kEllieActors[] = {
        "ellie-skel", "t1x-ellie-skel", "t1x-ellie-collision", "t1x-ellie-collision-backpack",
        "craft-backpack-ellie-skel", "craft-backpack-ellie", "prop-backpack-ellie-skel", "prop-backpack-ellie",
        "t1x-anim-ellie", "t1x-anim-ellie-player", "t1x-anim-ellie-player-gun", "t1x-anim-ellie-player-mm-aim",
        "t1x-anim-ellie-player-mm-cover", "t1x-anim-ellie-player-mm-shimmy", "t1x-anim-ellie-player-scavenge",
        "t1x-anim-ellie-player-gestures", "t1x-anim-ellie-melee-common", "t1x-anim-ellie-v-inf-melee",
        "t1x-anim-ellie-v-thug-melee", "anim-player-gun-ellie", "anim-ellie-player-backpack", "anim-ellie-player-bindpose",
        "anim-ellie-player-hands", "anim-ellie-player-ladder", "anim-ellie-player-ledge-walk", "anim-ellie-player-mm-aim",
        "anim-ellie-player-mm-cover", "anim-ellie-player-mm-crouch", "anim-ellie-player-mm-explore", "anim-ellie-player-mm-melee",
        "anim-ellie-player-mm-tense", "anim-ellie-player-mm-tense-shared", "anim-ellie-player-mm-uneasy",
        "anim-ellie-player-movement", "anim-ellie-player-movement-combat", "anim-ellie-player-pickups",
        "anim-ellie-player-throw", "anim-ellie-player-traversal", "anim-ellie-t1x-facial", "anim-melee-ellie-t2",
        "anim-melee-ellie-inf-t2", "t1x-bow-ellie", "t1x-flashlight-ellie",
    };
    static std::atomic<int> s_actorLoadIdx{-1};       // next kEllieActors index to request, -1 idle
    static ULONGLONG s_respawnAt = 0;                 // deferred respawn time after loading
    static int s_actorsLoaded = 0;

    static void RunActorLoading()
    {
        int i = s_actorLoadIdx;
        if (i < 0) return;
        if (i < (int)(sizeof(kEllieActors) / sizeof(kEllieActors[0])))
        {
            if (LoadActorByName_Caller && LoadActorByName_Caller(kEllieActors[i], 0, false)) s_actorsLoaded++;
            s_actorLoadIdx = i + 1;
            return;
        }
        s_actorLoadIdx = -1;
        s_respawnAt = GetTickCount64() + 6000;        // give streaming time to finish
    }

    // Become-Ellie sequence. Respawning the player is only stable while the game is paused (the camera
    // otherwise touches the half-initialised new player), so pause via the dev menu around it.
    static std::atomic<int> s_seqState{0};            // 0 idle, 1 opening menu, 2 loading/respawning, 3 closing
    static ULONGLONG s_seqAt = 0;
    static std::atomic<bool> s_respawnDone{false};
    static bool s_autoBecome = false;                 // Role=companion: run the sequence after each level load
    static uint64_t s_lastPlayerSeen = 0;
    static ULONGLONG s_playerSeenAt = 0;

    static void HoldPad(uint16_t buttons, ULONGLONG ms)
    {
        std::lock_guard<std::mutex> g(s_padLock);
        s_pad = { buttons, 0, 0, 0, 0, 0, 0 };
        s_padUntil = GetTickCount64() + ms;
    }
    constexpr uint16_t kDevMenuCombo = 0x0020 | 0x0040;   // Back + LS

    static void StartBecomeEllie()
    {
        // The current (Joel) player lives in the actor heap; remember it before the respawn moves the player.
        if (PlayerPtrAddr && !s_actorHeapHint) s_actorHeapHint = PlayerPtrAddr;
        { std::lock_guard<std::mutex> g(s_pendingLock); strcpy_s(s_pendingLook, "t1x-ellie-costume-01"); }
        s_respawnDone = false;
        HoldPad(kDevMenuCombo, 400);
        s_seqState = 1; s_seqAt = GetTickCount64() + 1200;
    }

    static void RunBecomeSequence()
    {
        ULONGLONG now = GetTickCount64();
        // Auto-trigger for the companion role: a new player object appeared (level load / respawn by game).
        float p[3];
        if (s_autoBecome && s_seqState == 0 && ReadPlayerPos(p))
        {
            if (!s_lastPlayerSeen) { s_lastPlayerSeen = 1; s_playerSeenAt = now; }
            else if (s_lastPlayerSeen == 1 && now - s_playerSeenAt > 8000) { s_lastPlayerSeen = 2; StartBecomeEllie(); }
        }
        else if (!ReadPlayerPos(p)) s_lastPlayerSeen = 0;   // back to menu / loading: arm again

        switch (s_seqState.load())
        {
        case 1: if (now >= s_seqAt) { s_actorsLoaded = 0; s_actorLoadIdx = 0; s_seqState = 2; } break;
        case 2: if (s_respawnDone) { s_seqState = 3; s_seqAt = now + 1500; } break;
        case 3: if (now >= s_seqAt) { HoldPad(kDevMenuCombo, 400); s_seqState = 0; } break;
        }
    }

    static std::atomic<bool> s_keepOldPlayer{false};   // next respawn keeps the current player object alive
    static std::atomic<uint64_t> s_secondPlayer{0};    // the player object left behind by that respawn
    static std::atomic<uint32_t> s_p2Id{0};            // its process id (+0x98): survives relocation
    static std::atomic<uint32_t> s_p1Id{0};            // player-1 spawn: id of the local (original) Player
    static std::atomic<bool> s_autoJoel2Done{false};    // SecondPlayer = joel: spawned for this level
    // Experiment, off: patches TrySpawnPlayerAtContinue's edx to 1, but that path needs a DC::Continue (not a locator) and the
    // research guess that edx is the player index did not hold (param_8 indexes the per-character checkpoint slot).
    static std::atomic<bool> s_spawnAsPlayer1{false};


    static void RunPendingNatives()
    {
        RunBecomeSequence();
        RunActorLoading();
        if (s_respawnAt && GetTickCount64() >= s_respawnAt) { s_respawnAt = 0; s_pendingRespawn = true; }
        if (!s_pendingRespawn.exchange(false)) return;
        float tmp[3];
        if (!ReadPlayerPos(tmp)) { strcpy_s(s_lastNativeResult, "err no player (not in a level)"); return; }
        char look[64];
        { std::lock_guard<std::mutex> g(s_pendingLock); strcpy_s(look, s_pendingLook); }
        if (!ScriptManager_LookupClass) { strcpy_s(s_lastNativeResult, "err no script manager"); return; }
        if (look[0]) { CurrentOverrideLookID = SID(look); OverrideLookID = true; }
        else OverrideLookID = false;
        uintptr_t entry = ScriptManager_LookupClass(SID("spawn-player"), 1);
        uintptr_t fn = 0;
        if (!entry || !SafeRead(entry + 8, &fn, 8) || !fn) { strcpy_s(s_lastNativeResult, "err spawn-player not found"); return; }
        using SpawnPlayer_t = void (*)(uint64_t*, uint32_t, uint64_t*, uint32_t*);
        uint64_t ret = 0, arg1 = 0; uint32_t arg2 = 0;
        // Experiment "second player": spawn-player kills the current player (call at rva 0x19dc172) before
        // spawning the new one. Skipping that call keeps the old player object alive next to the new one.
        uint8_t* killCall = (uint8_t*)GetModuleHandleW(nullptr) + 0x19dc172;
        uint8_t saved[5]{}; bool patched = false;
        uint64_t oldPlayer = PlayerPtrAddr;
        // Player index 1: spawn-player calls TrySpawnPlayerAtContinue(index=0, …) (xor edx,edx at rva 0x19dc245) when it
        // gets a locator. The 14 bytes from rva 0x19dc239 are rewritten to the same stores with edx = 1:
        //   xor r9d,r9d | mov [rsp+0x20],r9 | mov r8,rbx | push 1; pop rdx
        // so the new Player is player 1 and the original stays player 0 (camera, HUD, scripts).
        uint8_t* idxSite = (uint8_t*)GetModuleHandleW(nullptr) + 0x19dc239;
        static const uint8_t idxOrig[14] = { 0x45, 0x33, 0xc9, 0x48, 0x83, 0x64, 0x24, 0x20, 0x00, 0x4c, 0x8b, 0xc3, 0x33, 0xd2 };
        static const uint8_t idxNew[14] = { 0x45, 0x33, 0xc9, 0x4c, 0x89, 0x4c, 0x24, 0x20, 0x4c, 0x8b, 0xc3, 0x6a, 0x01, 0x5a };
        bool asPlayer1 = false;
        alignas(16) static float spawnBf[20];
        uint64_t argv[2] = { 0, 0 };
        if (s_keepOldPlayer.exchange(false) && SafeRead((uint64_t)killCall, saved, 5) && saved[0] == 0xE8)
        {
            static const uint8_t nops[5] = { 0x0F, 0x1F, 0x44, 0x00, 0x00 };
            SIZE_T w; patched = WriteProcessMemory(GetCurrentProcess(), killCall, nops, 5, &w) != 0;
            FlushInstructionCache(GetCurrentProcess(), killCall, 5);
            uint8_t cur[14]{};
            float here[3];
            if (patched && s_spawnAsPlayer1 && SafeRead((uint64_t)idxSite, cur, 14) && memcmp(cur, idxOrig, 14) == 0 && ReadPlayerPos(here))
            {
                // The locator path needs a BoundFrame: spawn next to the current player.
                memset(spawnBf, 0, sizeof(spawnBf));
                ((uint32_t*)spawnBf)[0] = ((uint32_t*)spawnBf)[1] = 0x7fcccccc;
                spawnBf[11] = 1.0f; spawnBf[12] = here[0] + 1.0f; spawnBf[13] = here[1]; spawnBf[14] = here[2]; spawnBf[19] = 1.0f;
                argv[0] = (uint64_t)spawnBf;
                asPlayer1 = WriteProcessMemory(GetCurrentProcess(), idxSite, idxNew, 14, &w) != 0;
                FlushInstructionCache(GetCurrentProcess(), idxSite, 14);
            }
        }
        (void)arg1;
        ((SpawnPlayer_t)fn)(&ret, 2, argv, &arg2);
        if (asPlayer1)
        {
            SIZE_T w; WriteProcessMemory(GetCurrentProcess(), idxSite, idxOrig, 14, &w);
            FlushInstructionCache(GetCurrentProcess(), idxSite, 14);
        }
        if (patched)
        {
            SIZE_T w; WriteProcessMemory(GetCurrentProcess(), killCall, saved, 5, &w);
            FlushInstructionCache(GetCurrentProcess(), killCall, 5);
            s_secondPlayer = oldPlayer;
            uint32_t oldId = 0;
            SafeRead(oldPlayer + 0x98, &oldId, 4);
            // Player-1 spawn: the original stays local and the new object is the second Joel (its id is learned in the
            // per-frame Player hook). Legacy spawn: the original object is the second Joel.
            if (asPlayer1) { s_p1Id = oldId; s_p2Id = 0; }
            else { s_p1Id = 0; s_p2Id = oldId; }
        }
        sprintf_s(s_lastNativeResult, "spawn-player look=%s ret=%llx keptOld=%d old=%llx", look[0] ? look : "(default)", (unsigned long long)ret, (int)patched, (unsigned long long)oldPlayer);
        s_respawnDone = true;
    }

    // ---- Second player: a second real Player object driven by its own controller (XInput pad 1) ----
    // The engine merges every controller into one processed pad state D (rva 0x81e8340): the device loop calls
    // ProcessPad(dev, D) (rva 0x21fc748) per connected pad and the first active pad wins. D then feeds the joypad
    // objects at J+0x540+k*0x2430 (J = [rva 0x6426188]) through UpdateJoypad(joy, D, idx) (rva 0x2026478).
    // Each Player picks its joypad through the int at Player+0x554c (sub-object +0x5530, field +0x1c): 2 = J+0x4da0.
    // Split input: pad 1 is processed into a private D1 instead of D, and joypad k=4 (J+0x9600) is fed from D1;
    // the second Player is pointed at k=4.
    constexpr uint64_t kPadProcessRva = 0x21fc748, kJoypadUpdateRva = 0x2026478, kJoypadGlobalRva = 0x6426188;
    constexpr uint64_t kPlayerVtRva = 0x2d8c530, kPlayerJoypadIdxOffset = 0x554c;
    constexpr int kP2JoypadIdx = 4;
    static uintptr_t s_padProcTramp = 0, s_joyUpdTramp = 0;
    static std::atomic<bool> s_splitInput{false};
    alignas(16) static uint8_t s_d1[0x1000]; static std::atomic<bool> s_d1Init{false};
    static std::atomic<uint64_t> s_p2Slot{0}, s_p2Joypad{0}, s_d1Writes{0}, s_p2Feeds{0};

    static uint64_t PadProcessHook(uint64_t dev, uint64_t d, uint64_t c, uint64_t e)
    {
        uint64_t b1 = s_xinputBuf1;
        if (s_splitInput && b1 && dev == b1 - 0x28)
        {
            if (!s_d1Init) { SafeRead(d, s_d1, sizeof(s_d1)); s_d1Init = true; }
            d = (uint64_t)s_d1; s_d1Writes++;
        }
        return ((Fn4)s_padProcTramp)(dev, d, c, e);
    }
    static uint64_t JoypadUpdateHook(uint64_t joy, uint64_t d, uint64_t idx, uint64_t e)
    {
        if (s_splitInput && joy && joy == s_p2Joypad)
        {
            if (s_twoJoels && s_p2PadLive) { d = (uint64_t)s_p2Pad; s_p2Feeds++; }   // partner's pad from the network
            else if (s_d1Init) { d = (uint64_t)s_d1; s_p2Feeds++; }                 // local pad 1 (tests)
        }
        return ((Fn4)s_joyUpdTramp)(joy, d, idx, e);
    }
    // Player per-frame function (vtable slot 0x80, rva 0x180aca0): runs once per frame for every live Player with
    // its current address, so it is where the second Player is recognised (any Player that is not the camera's).
    constexpr uint64_t kPlayerTickRva = 0x180aca0;
    static uintptr_t s_playerTickTramp = 0;
    static std::atomic<uint64_t> s_p2Live{0}; static std::atomic<ULONGLONG> s_p2SeenAt{0};
    static uint64_t PlayerTickHook(uint64_t self, uint64_t a, uint64_t b, uint64_t c)
    {
        uint32_t id = 0;
        if (s_splitInput && self && s_p1Id && !s_p2Id && SafeRead(self + 0x98, &id, 4) && id != s_p1Id) s_p2Id = id;   // learn the new Joel
        if (s_splitInput && self && s_p2Id && SafeRead(self + 0x98, &id, 4))
        {
            bool isP2 = id == s_p2Id;
            if (isP2) { s_p2Live = self; s_p2SeenAt = GetTickCount64(); }
            int32_t idx = 0, want = isP2 ? kP2JoypadIdx : 2;   // 2 = the game's own gameplay joypad
            if (SafeRead(self + kPlayerJoypadIdxOffset, &idx, 4) && idx != want && (isP2 || idx == kP2JoypadIdx))
            {
                SIZE_T w;
                WriteProcessMemory(GetCurrentProcess(), (LPVOID)(self + kPlayerJoypadIdxOffset), &want, 4, &w);
            }
        }
        return ((Fn4)s_playerTickTramp)(self, a, b, c);
    }
    static uint64_t SecondPlayer()
    {
        uint64_t p = s_p2Live;
        return (p && GetTickCount64() - s_p2SeenAt < 500) ? p : 0;
    }
    // Removes the second Joel with the engine's process kill (rva 0x1ef1830, what spawn-player uses on the old player).
    // He survives checkpoint restarts and task jumps at his old position, so he is removed before any reload and the
    // auto-spawn recreates him next to the player afterwards. Game thread only.
    static bool KillSecondJoel()
    {
        uint64_t p2 = SecondPlayer(), vt = 0, lo = (uint64_t)GetModuleHandleW(nullptr);
        if (!p2 || !SafeRead(p2, &vt, 8) || vt != lo + kPlayerVtRva || p2 == PlayerPtrAddr) return false;
        ((void (*)(uint64_t))(lo + 0x1ef1830))(p2);
        s_p2Live = 0; s_p2Id = 0; s_p1Id = 0; s_autoJoel2Done = false;
        return true;
    }

    // ---- Second Joel as player index 1 (Player+0x5d18) ----
    // Both Joels spawn with player index 0, so the second one's aim/zoom camera requests and aim ray use player 0's camera
    // manager and view (static analysis: GunMove::UpdateCamera rva 0x18d67fc -> CameraManager::RequestCamera rva 0x5fc2a0 on
    // CameraManager::GetGlobal(Player+0x5d18), rva 0x5f7490). With index 1 his requests go to manager 1, which exists but is not
    // set up for a second view, so every request on manager 1 is dropped by a byte-code stub at RequestCamera's entry:
    //   rcx == CM[1] -> return 0, else jmp to the original (stack arguments untouched).
    constexpr uint64_t kRequestCameraRva = 0x5fc2a0, kCameraGetGlobalRva = 0x5f7490;
    static uint64_t s_cm1 = 0;                      // CameraManager::GetGlobal(1), refreshed on the game thread
    static std::atomic<int> s_p2PlayerIndex{0};     // 0 = leave the engine's value; 1 = force Player+0x5d18 = 1 on the second Joel
    static uint64_t s_cm1Drops = 0;                 // incremented by the stub
    static bool InstallCameraRequestFilter()
    {
        uint8_t* fn = (uint8_t*)GetModuleHandleW(nullptr) + kRequestCameraRva;
        static const uint8_t expect[15] = { 0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18 };
        if (memcmp(fn, expect, 15) != 0) return false;
        uintptr_t tramp = Memory::CreatePrologueHook((uintptr_t)fn, 14);
        uint8_t* s = (uint8_t*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!tramp || !s) return false;
        uint64_t slot = (uint64_t)&s_cm1, cnt = (uint64_t)&s_cm1Drops;
        size_t o = 0;
        s[o++] = 0x48; s[o++] = 0xB8; memcpy(s + o, &slot, 8); o += 8;   // mov rax, &s_cm1
        s[o++] = 0x48; s[o++] = 0x8B; s[o++] = 0x00;                     // mov rax, [rax]
        s[o++] = 0x48; s[o++] = 0x85; s[o++] = 0xC0;                     // test rax, rax
        s[o++] = 0x74; s[o++] = 0x16;                                     // je original (+22)
        s[o++] = 0x48; s[o++] = 0x39; s[o++] = 0xC1;                     // cmp rcx, rax
        s[o++] = 0x75; s[o++] = 0x11;                                     // jne original (+17)
        s[o++] = 0x48; s[o++] = 0xB8; memcpy(s + o, &cnt, 8); o += 8;    // mov rax, &s_cm1Drops
        s[o++] = 0xF0; s[o++] = 0x48; s[o++] = 0xFF; s[o++] = 0x00;       // lock inc qword [rax]
        s[o++] = 0x31; s[o++] = 0xC0;                                     // xor eax, eax
        s[o++] = 0xC3;                                                    // ret
        s[o++] = 0xFF; s[o++] = 0x25; memset(s + o, 0, 4); o += 4; memcpy(s + o, &tramp, 8); o += 8;   // original: jmp [rip]
        Memory::DetourFunction64(fn, s, 15);
        return true;
    }
    // Player::GunMove::UpdateCamera(state) (rva 0x18d67fc, player = *(state+8)) requests the aim/zoom camera on the player's camera
    // manager; for the second Joel (index 0 like the local one) that zooms the local camera. Skipped for him.
    constexpr uint64_t kGunMoveCameraRva = 0x18d67fc;
    static uintptr_t s_gunCamTramp = 0;
    static std::atomic<uint64_t> s_gunCamSkips{0};
    static std::atomic<bool> s_skipP2GunCamera{true};
    static uint64_t GunMoveCameraHook(uint64_t state, uint64_t b, uint64_t c, uint64_t d)
    {
        uint64_t player = 0; uint32_t id = 0;
        if (s_skipP2GunCamera && s_splitInput && s_p2Id && state && SafeRead(state + 8, &player, 8) && player && SafeRead(player + 0x98, &id, 4) && id == s_p2Id)
        { s_gunCamSkips++; return 0; }
        return ((Fn4)s_gunCamTramp)(state, b, c, d);
    }
    static bool InstallGunMoveCameraHook()
    {
        uintptr_t addr = (uintptr_t)GetModuleHandleW(nullptr) + kGunMoveCameraRva;
        static const uint8_t expect[15] = { 0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x48, 0x89, 0x78, 0x20 };
        if (memcmp((void*)addr, expect, 15) != 0) return false;
        s_gunCamTramp = Memory::CreatePrologueHook(addr, 14);
        if (!s_gunCamTramp) return false;
        Memory::DetourFunction64((void*)addr, (void*)GunMoveCameraHook, 15);
        return true;
    }

    // ---- Second Joel aims with the partner's camera ----
    // GetReticleRay(PlayerReticle* r, RayOut* out) (rva 0x199b9bc, *(r+0) = Player*) returns the camera ray a shot uses (weapon
    // ray builder 0x1db86a0; the origin is then projected on the neck_helper bone). out: +0 valid byte, +1 byte, +0x10 origin
    // (x,y,z,1), +0x20 direction (x,y,z,0). The local Joel's ray is sampled for the pad packet; the second Joel's is replaced by
    // the partner's. Auto-aim (PlayerAimController::GetAutoAimPoint rva 0x181752c, pac+8 = Player) reads the local camera, so
    // it is turned off for him.
    constexpr uint64_t kReticleRayRva = 0x199b9bc, kAutoAimPointRva = 0x181752c;
    static uintptr_t s_rayTramp = 0, s_autoAimTramp = 0;
    static std::mutex s_rayLock;
    static float s_localRay[6]; static ULONGLONG s_localRayAt = 0;
    static std::atomic<uint64_t> s_rayLocal{0}, s_rayP2{0}, s_rayP2Calls{0}, s_autoAimSkips{0};
    static bool IsSecondJoel(uint64_t player)
    {
        uint32_t id = 0;
        return s_splitInput && s_p2Id && player && SafeRead(player + 0x98, &id, 4) && id == s_p2Id;
    }
    static uint64_t ReticleRayHook(uint64_t r, uint64_t out, uint64_t c, uint64_t d)
    {
        uint64_t res = ((Fn4)s_rayTramp)(r, out, c, d);
        uint64_t player = 0;
        if (!s_twoJoels || !out || !SafeRead(r, &player, 8) || !player) return res;
        float* o = (float*)(out + 0x10);   // out was just written by the original: plain access is safe
        if (IsSecondJoel(player))
        {
            s_rayP2Calls++;
            float ray[6];
            {
                std::lock_guard<std::mutex> g(s_remotePadLock);
                if (!s_remotePadAt || GetTickCount64() - s_remotePadAt > 250) return res;
                memcpy(ray, s_remotePad.ray, sizeof(ray));
            }
            if (ray[3] == 0 && ray[4] == 0 && ray[5] == 0) return res;
            *(uint16_t*)out = 0x0101;
            o[0] = ray[0]; o[1] = ray[1]; o[2] = ray[2]; o[3] = 1.0f;
            o[4] = ray[3]; o[5] = ray[4]; o[6] = ray[5]; o[7] = 0.0f;
            s_rayP2++;
        }
        else if (*(uint8_t*)out)
        {
            float l = sqrtf(o[4] * o[4] + o[5] * o[5] + o[6] * o[6]);
            if (!(l > 1e-4f) || !std::isfinite(o[0] + o[1] + o[2])) return res;
            std::lock_guard<std::mutex> g(s_rayLock);
            s_localRay[0] = o[0]; s_localRay[1] = o[1]; s_localRay[2] = o[2];
            s_localRay[3] = o[4] / l; s_localRay[4] = o[5] / l; s_localRay[5] = o[6] / l;
            s_localRayAt = GetTickCount64();
            s_rayLocal++;
        }
        return res;
    }
    static uint64_t AutoAimPointHook(uint64_t pac, uint64_t pt, uint64_t h, uint64_t d)
    {
        uint64_t player = 0;
        if (s_twoJoels && SafeRead(pac + 8, &player, 8) && IsSecondJoel(player)) { s_autoAimSkips++; return 0; }
        return ((Fn4)s_autoAimTramp)(pac, pt, h, d);
    }
    // Shots. R2 replicated through the second Joel's joypad does not reach his fire queue (an injected R2 does not fire the
    // local Joel either), so shots travel as events: a byte stub at the weapon ray builder (rva 0x1db86a0, rdx = shooting
    // Player, 8 arguments, so no C frame) counts the shots of every Player except the second Joel; the receiver calls the
    // fire-queue enqueue PlayerFireController slot +0x48 (rva 0x18bd4b0, (pfc, 0) like the native player-fire-weapon-at-reticle)
    // on the second Joel's controller ([Player+0x30a0]) for each new shot, and his ray comes from ReticleRayHook.
    constexpr uint64_t kWeaponRayRva = 0x1db86a0, kFireEnqueueRva = 0x18bd4b0;
    constexpr uint64_t kFireControllerOffset = 0x30a0;
    struct alignas(8) ShotStubData { uint64_t p2; uint64_t localShots; };
    static ShotStubData s_shotData{};               // p2 refreshed by the game thread; localShots incremented by the stub
    static uint32_t s_remoteShotsSeen = 0; static bool s_remoteShotsInit = false;
    static std::atomic<uint64_t> s_p2Shots{0};
    static bool InstallShotCounter()
    {
        uint8_t* fn = (uint8_t*)GetModuleHandleW(nullptr) + kWeaponRayRva;
        static const uint8_t expect[14] = { 0x48, 0x8b, 0xc4, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57 };
        if (memcmp(fn, expect, 14) != 0) return false;
        uintptr_t tramp = Memory::CreatePrologueHook((uintptr_t)fn, 14);
        uint8_t* s = (uint8_t*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!tramp || !s) return false;
        uint64_t data = (uint64_t)&s_shotData;
        size_t o = 0;
        s[o++] = 0x48; s[o++] = 0xB8; memcpy(s + o, &data, 8); o += 8;   // mov rax, &s_shotData
        s[o++] = 0x48; s[o++] = 0x3B; s[o++] = 0x10;                     // cmp rdx, [rax]
        s[o++] = 0x74; s[o++] = 0x05;                                     // je original (+5)
        s[o++] = 0xF0; s[o++] = 0x48; s[o++] = 0xFF; s[o++] = 0x40; s[o++] = 0x08;   // lock inc qword [rax+8]
        s[o++] = 0xFF; s[o++] = 0x25; memset(s + o, 0, 4); o += 4; memcpy(s + o, &tramp, 8); o += 8;   // original: jmp [rip]
        Memory::DetourFunction64(fn, s, 14);
        return true;
    }
    // Game thread: fire the second Joel once per new remote shot (at most 3 per frame; a burst after a stall is dropped).
    static void SecondJoelShotsTick(uint64_t p2)
    {
        s_shotData.p2 = p2;
        uint32_t shots; ULONGLONG at;
        { std::lock_guard<std::mutex> g(s_remotePadLock); shots = s_remotePad.shots; at = s_remotePadAt; }
        if (!at || GetTickCount64() - at > 250 || !p2) { s_remoteShotsInit = false; return; }
        if (!s_remoteShotsInit) { s_remoteShotsSeen = shots; s_remoteShotsInit = true; return; }
        uint32_t n = shots - s_remoteShotsSeen;
        s_remoteShotsSeen = shots;
        if (n == 0 || n > 3) return;
        uint64_t pfc = 0;
        if (!SafeRead(p2 + kFireControllerOffset, &pfc, 8) || !pfc) return;
        auto enqueue = (uint64_t (*)(uint64_t, uint64_t))((uintptr_t)GetModuleHandleW(nullptr) + kFireEnqueueRva);
        for (uint32_t i = 0; i < n; i++) { enqueue(pfc, 0); s_p2Shots++; }
    }
    static bool InstallAimRayHooks()
    {
        uintptr_t lo = (uintptr_t)GetModuleHandleW(nullptr), ray = lo + kReticleRayRva, aa = lo + kAutoAimPointRva;
        static const uint8_t rayExpect[14] = { 0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x48, 0x8d, 0xac, 0x24, 0xc0, 0xfc, 0xff, 0xff };
        static const uint8_t aaExpect[16] = { 0x48, 0x8b, 0xc4, 0x55, 0x53, 0x56, 0x57, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8d, 0x6c };
        if (memcmp((void*)ray, rayExpect, 14) != 0 || memcmp((void*)aa, aaExpect, 16) != 0) return false;
        size_t rayLen = Memory::GetInstructionSize(ray, 14), aaLen = Memory::GetInstructionSize(aa, 14);
        s_rayTramp = rayLen ? Memory::CreatePrologueHook(ray, 14) : 0;
        s_autoAimTramp = aaLen ? Memory::CreatePrologueHook(aa, 14) : 0;
        if (!s_rayTramp || !s_autoAimTramp) return false;
        Memory::DetourFunction64((void*)ray, (void*)ReticleRayHook, (DWORD)rayLen);
        Memory::DetourFunction64((void*)aa, (void*)AutoAimPointHook, (DWORD)aaLen);
        return true;
    }

    // Game thread: refresh CM[1] and apply the second Joel's player index.
    static void PlayerIndexTick(uint64_t p2)
    {
        if (!s_cm1) s_cm1 = ((uint64_t (*)(int))((uintptr_t)GetModuleHandleW(nullptr) + kCameraGetGlobalRva))(1);
        int want = s_p2PlayerIndex;
        int32_t cur = 0;
        if (want && p2 && SafeRead(p2 + 0x5d18, &cur, 4) && cur != want) { SIZE_T w; WriteProcessMemory(GetCurrentProcess(), (LPVOID)(p2 + 0x5d18), &want, 4, &w); }
    }

    // Safe point: ProcessMgr::CompactProcessMemory (rva 0x1f4fa84) runs when no process is updating (Twelve-Weeks uses it for
    // spawn/kill). Killing the second Joel from Tick() crashed in the process-tree update, so the kill is queued here.
    constexpr uint64_t kCompactRva = 0x1f4fa84;
    static uintptr_t s_compactTramp = 0;
    static std::atomic<bool> s_killP2Pending{false};
    static std::atomic<uint64_t> s_safePoints{0}, s_p2Kills{0};
    static uint64_t CompactHook(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
    {
        s_safePoints++;
        if (s_killP2Pending.exchange(false) && KillSecondJoel()) s_p2Kills++;
        return ((Fn4)s_compactTramp)(a, b, c, d);
    }
    static bool InstallSafePointHook()
    {
        uintptr_t addr = (uintptr_t)GetModuleHandleW(nullptr) + kCompactRva;
        static const uint8_t expect[5] = { 0x4c, 0x8b, 0xdc, 0x49, 0x89 };   // mov r11,rsp; mov [r11+..],rbx
        if (memcmp((void*)addr, expect, 5) != 0) return false;
        size_t len = Memory::GetInstructionSize(addr, 14);
        s_compactTramp = len ? Memory::CreatePrologueHook(addr, 14) : 0;
        if (!s_compactTramp) return false;
        Memory::DetourFunction64((void*)addr, (void*)CompactHook, (DWORD)len);
        return true;
    }

    // The second Joel never dies locally: his real health lives on the partner's PC, and a Player dying here would run the
    // local death/restart flow. Health component at Player+0x708: vfunc 0xb8 GetHealth, 0x58 SetHealth. Game thread only.
    static int32_t s_p2MaxHealth = 0;
    static void KeepSecondJoelAlive()
    {
        uint64_t p2 = SecondPlayer(), comp = 0, vt = 0, getFn = 0, setFn = 0, lo = (uint64_t)GetModuleHandleW(nullptr);
        if (!p2 || !SafeRead(p2 + 0x708, &comp, 8) || !SafeRead(comp, &vt, 8) || !SafeRead(vt + 0xb8, &getFn, 8) || !SafeRead(vt + 0x58, &setFn, 8)) return;
        if (getFn < lo || getFn > lo + 0x8000000 || setFn < lo || setFn > lo + 0x8000000) return;
        int32_t h = ((int32_t (*)(uint64_t))getFn)(comp);
        if (h > s_p2MaxHealth) s_p2MaxHealth = h;
        if (s_p2MaxHealth > 0 && h < s_p2MaxHealth) ((void (*)(uint64_t, uint64_t))setFn)(comp, (uint64_t)s_p2MaxHealth);
    }

    static void SplitInputTick()
    {
        if (!s_splitInput) return;
        KeepSecondJoelAlive();
        PlayerIndexTick(SecondPlayer());
        uint64_t J = 0;
        if (SafeRead((uint64_t)GetModuleHandleW(nullptr) + kJoypadGlobalRva, &J, 8) && J) s_p2Joypad = J + 0x540 + kP2JoypadIdx * 0x2430ull;
    }
    static bool InstallSplitInputHooks()
    {
        auto hook = [](uint64_t rva, void* fn, uintptr_t* tramp) {
            uintptr_t addr = (uintptr_t)GetModuleHandleW(nullptr) + rva;
            size_t len = Memory::GetInstructionSize(addr, 14);
            *tramp = len ? Memory::CreatePrologueHook(addr, 14) : 0;
            if (!*tramp) return false;
            Memory::DetourFunction64((void*)addr, fn, (DWORD)len);
            return true;
        };
        return hook(kPadProcessRva, (void*)PadProcessHook, &s_padProcTramp) && hook(kJoypadUpdateRva, (void*)JoypadUpdateHook, &s_joyUpdTramp) &&
               hook(kPlayerTickRva, (void*)PlayerTickHook, &s_playerTickTramp);
    }

    // ---- Second Joel's camera: route his camera requests to camera manager 1 ----
    // The engine keeps kMaxCameraManagers = 2 managers (handles at rva 0x471d6e8) picked by GameInfo::GetPlayerIndex()
    // (GameInfo = getter rva 0x3dd86c(0,0), vfunc 0xd0, which always returns 0 in this build). Without this, the
    // second Joel aiming pushes an aim camera onto the local camera. While a process update (rva 0x1ef2184) runs
    // for the second Joel, GetPlayerIndex returns 1 on that thread, so his requests land on the unused manager 1.
    constexpr uint64_t kProcessUpdateRva = 0x1ef2184, kGameInfoGetterRva = 0x3dd86c, kGetPlayerIndexSlot = 0xd0;
    static thread_local int t_playerIndex = 0;
    static std::atomic<int> s_camSplit{0};   // 0 off, 1 process update only, 2 + animation slots (experiment)
    static uintptr_t s_procUpdTramp = 0;
    static std::atomic<uint64_t> s_p2Updates{0};
    static int GetPlayerIndexHook(void*) { return t_playerIndex; }
    static uint64_t ProcessUpdateHook(uint64_t proc, uint64_t b, uint64_t c, uint64_t d)
    {
        uint32_t id = 0; uint64_t vt = 0;
        bool p2 = s_camSplit >= 1 && s_splitInput && s_p2Id && proc && SafeRead(proc, &vt, 8) && vt == (uint64_t)GetModuleHandleW(nullptr) + kPlayerVtRva &&
                  SafeRead(proc + 0x98, &id, 4) && id == s_p2Id;
        if (!p2) return ((Fn4)s_procUpdTramp)(proc, b, c, d);
        int saved = t_playerIndex; t_playerIndex = 1; s_p2Updates++;
        uint64_t r = ((Fn4)s_procUpdTramp)(proc, b, c, d);
        t_playerIndex = saved;
        return r;
    }
    static bool InstallSecondCameraHooks()
    {
        uint8_t* base = (uint8_t*)GetModuleHandleW(nullptr);
        uint8_t* fn = base + kProcessUpdateRva;
        static const uint8_t expect[14] = { 0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xd9, 0xe8 };
        if (memcmp(fn, expect, 10) != 0) return false;   // different build: leave it alone
        // Trampoline: the first 3 instructions, the relative call re-encoded as an absolute one, then jump back.
        uint8_t* t = (uint8_t*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!t) return false;
        uint64_t callee = (uint64_t)(fn + 14) + *(int32_t*)(fn + 10), back = (uint64_t)(fn + 14);
        size_t o = 0;
        memcpy(t, fn, 9); o = 9;
        t[o++] = 0x48; t[o++] = 0xB8; memcpy(t + o, &callee, 8); o += 8;          // mov rax, callee
        t[o++] = 0xFF; t[o++] = 0xD0;                                            // call rax
        t[o++] = 0xFF; t[o++] = 0x25; memset(t + o, 0, 4); o += 4; memcpy(t + o, &back, 8); o += 8;   // jmp [rip]
        s_procUpdTramp = (uintptr_t)t;
        Memory::DetourFunction64(fn, (void*)ProcessUpdateHook, 14);
        return true;
    }
    // The animation-phase updates (Player vtable slots 0x670..0x6a0, called by the dispatcher at rva 0x21f6000)
    // also run the second Joel's aim/camera logic: wrap them the same way.
    static constexpr uint32_t kAnimSlots[5] = { 0x670, 0x678, 0x680, 0x688, 0x6a0 };
    static uint64_t s_animOrig[5];
    template <int I>
    static uint64_t AnimSlotHook(uint64_t self, uint64_t b, uint64_t c, uint64_t d)
    {
        uint32_t id = 0;
        bool p2 = s_camSplit >= 2 && s_splitInput && s_p2Id && SafeRead(self + 0x98, &id, 4) && id == s_p2Id;
        if (!p2) return ((Fn4)s_animOrig[I])(self, b, c, d);
        int saved = t_playerIndex; t_playerIndex = 1;
        uint64_t r = ((Fn4)s_animOrig[I])(self, b, c, d);
        t_playerIndex = saved;
        return r;
    }
    static bool PatchPlayerAnimSlots()
    {
        static void* const hooks[5] = { (void*)AnimSlotHook<0>, (void*)AnimSlotHook<1>, (void*)AnimSlotHook<2>, (void*)AnimSlotHook<3>, (void*)AnimSlotHook<4> };
        uint64_t vt = (uint64_t)GetModuleHandleW(nullptr) + kPlayerVtRva;
        DWORD old = 0;
        if (!VirtualProtect((LPVOID)(vt + 0x670), 0x40, PAGE_READWRITE, &old)) return false;
        for (int i = 0; i < 5; i++) { s_animOrig[i] = *(uint64_t*)(vt + kAnimSlots[i]); *(void**)(vt + kAnimSlots[i]) = hooks[i]; }
        VirtualProtect((LPVOID)(vt + 0x670), 0x40, old, &old);
        return true;
    }

    // GameInfo vtable slot 0xd0 -> GetPlayerIndexHook. GameInfo exists only once the engine is up: called from Tick().
    static void PatchGetPlayerIndexOnce()
    {
        static bool done = false;
        if (done) return;
        uint8_t* base = (uint8_t*)GetModuleHandleW(nullptr);
        using Getter_t = uint8_t* (*)(uint64_t, uint64_t);
        uint8_t* gi = ((Getter_t)(base + kGameInfoGetterRva))(0, 0);
        uint64_t vt = 0;
        if (!gi || !SafeRead((uint64_t)gi, &vt, 8)) return;
        uint64_t cur = 0;
        if (!SafeRead(vt + kGetPlayerIndexSlot, &cur, 8) || cur != (uint64_t)base + 0x3f3940) { done = true; LOG(L"Coop: GetPlayerIndex slot unexpected, not patched\n"); return; }
        void* hook = (void*)GetPlayerIndexHook;
        DWORD old = 0;   // vtables live in read-only .rdata
        if (VirtualProtect((LPVOID)(vt + kGetPlayerIndexSlot), 8, PAGE_READWRITE, &old))
        {
            *(void**)(vt + kGetPlayerIndexSlot) = hook;
            VirtualProtect((LPVOID)(vt + kGetPlayerIndexSlot), 8, old, &old);
            done = true;
        }
        LOG(L"Coop: GetPlayerIndex patched %d\n", (int)done);
    }

    // ---- Crash log: an access violation inside the game writes its unwound call stack to T1X.Coop.crash.txt before the game's
    // crash reporter takes over (first-chance VEH, returns CONTINUE_SEARCH so behaviour is unchanged).
    static LONG CALLBACK CrashLogVeh(EXCEPTION_POINTERS* ep)
    {
        if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) >= 3) return EXCEPTION_CONTINUE_SEARCH;
        uint64_t lo = (uint64_t)GetModuleHandleW(nullptr);
        char buf[2048]; int off = 0;
        off += sprintf_s(buf + off, sizeof(buf) - off, "AV rip=%llx (rva %llx) addr=%llx rcx=%llx rdx=%llx thread=%lu\r\nstack rvas:",
            (unsigned long long)ep->ContextRecord->Rip, (unsigned long long)(ep->ContextRecord->Rip - lo), (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1],
            (unsigned long long)ep->ContextRecord->Rcx, (unsigned long long)ep->ContextRecord->Rdx, GetCurrentThreadId());
        CONTEXT c = *ep->ContextRecord;
        for (int depth = 0; depth < 24 && off < 1900; depth++)
        {
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
            if (!rf) { uint64_t r = 0; if (!SafeRead(c.Rsp, &r, 8)) break; c.Rip = r; c.Rsp += 8; }   // leaf / cold chunk
            else { void* hd = nullptr; DWORD64 ef = 0; RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, rf, &c, &hd, &ef, nullptr); }
            if (!c.Rip) break;
            off += sprintf_s(buf + off, sizeof(buf) - off, c.Rip > lo && c.Rip < lo + 0x8000000 ? " %llx" : " ext:%llx", (unsigned long long)(c.Rip > lo && c.Rip < lo + 0x8000000 ? c.Rip - lo : c.Rip));
        }
        off += sprintf_s(buf + off, sizeof(buf) - off, "\r\n");
        HANDLE h = CreateFileW(L"T1X.Coop.crash.txt", FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(h, buf, (DWORD)off, &w, nullptr); CloseHandle(h); }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // ---- Research: hardware read breakpoint on the game thread, recording who touches an address ----
    static std::atomic<DWORD> s_gameThreadId{0};
    struct BpHit { uint64_t rip; uint64_t ret[12]; uint32_t count; uint64_t rcx, rdx; };
    static BpHit s_bpHits[64]; static std::atomic<int> s_bpN{0};
    static std::atomic<bool> s_bpArmed{false};
    static int s_bpRw = 3;   // DR7 RW bits: 0 = execute, 1 = write only, 3 = read/write
    static LONG CALLBACK BpVeh(EXCEPTION_POINTERS* ep)
    {
        if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(ep->ContextRecord->Dr6 & 0xF)) return EXCEPTION_CONTINUE_SEARCH;
        int which = (ep->ContextRecord->Dr6 & 1) ? 0 : (ep->ContextRecord->Dr6 & 2) ? 1 : (ep->ContextRecord->Dr6 & 4) ? 2 : 3;
        if (s_bpRw == 0) ep->ContextRecord->EFlags |= 0x10000;   // execution breakpoint: resume flag, or it fires forever
        ep->ContextRecord->Dr6 = 0;
        if (!s_bpArmed) { ep->ContextRecord->Dr7 &= ~0xFFull; return EXCEPTION_CONTINUE_EXECUTION; }
        uint64_t rip = ep->ContextRecord->Rip, lo = (uint64_t)GetModuleHandleW(nullptr);
        int n = s_bpN;
        for (int i = 0; i < n; i++) if (s_bpHits[i].rip == rip && (s_bpRw != 0 || s_bpHits[i].rcx == ep->ContextRecord->Rcx)) { s_bpHits[i].count++; return EXCEPTION_CONTINUE_EXECUTION; }
        (void)which;
        if (n >= 64) return EXCEPTION_CONTINUE_EXECUTION;
        BpHit h{ rip, {}, 1, 0, 0 };
        // Call chain by real unwinding (x64 unwind data); also records rcx at the faulting frame.
        CONTEXT c = *ep->ContextRecord; int k = 0;
        h.rcx = c.Rcx; h.rdx = c.Rdx;
        for (int depth = 0; depth < 32 && k < 12; depth++)
        {
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
            if (!rf) { uint64_t r = 0; if (!SafeRead(c.Rsp, &r, 8)) break; c.Rip = r; c.Rsp += 8; }
            else { void* hd = nullptr; DWORD64 ef = 0; RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, rf, &c, &hd, &ef, nullptr); }
            if (!c.Rip) break;
            if (c.Rip > lo && c.Rip < lo + 0x8000000) h.ret[k++] = c.Rip - lo;
        }
        h.rip = rip; s_bpHits[n] = h; s_bpN = n + 1;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // Sets/clears DR0 (read/write, 4 bytes) on the game thread. Runs on the control thread.
    static uint64_t s_bpExtra[3]{};   // DR1..DR3 addresses (8-byte watch) for multi-address scans
    static bool SetGameThreadBp(uint64_t addr)
    {
        static void* veh = nullptr;
        if (!veh) veh = AddVectoredExceptionHandler(1, BpVeh);
        // Every thread but this one: engine work (player update included) can run on job worker threads.
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return false;
        THREADENTRY32 te{ sizeof(te) };
        int set = 0;
        for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te))
        {
            if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
            HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
            if (!t) continue;
            SuspendThread(t);
            CONTEXT ctx{}; ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(t, &ctx))
            {
                ctx.Dr0 = addr; ctx.Dr1 = addr ? s_bpExtra[0] : 0; ctx.Dr2 = addr ? s_bpExtra[1] : 0; ctx.Dr3 = addr ? s_bpExtra[2] : 0;
                uint64_t dr7 = ctx.Dr7 & ~0xFFFF00FFull;
                if (addr)
                {
                    uint64_t len = s_bpRw == 0 ? 0ull : s_bpExtra[0] ? 2ull : 3ull;   // execute: len 0; multi: 8 bytes; else 4
                    uint64_t a[4] = { addr, s_bpExtra[0], s_bpExtra[1], s_bpExtra[2] };
                    for (int i = 0; i < 4; i++) if (a[i]) dr7 |= (1ull << (i * 2)) | ((uint64_t)s_bpRw << (16 + i * 4)) | (len << (18 + i * 4));
                }
                ctx.Dr7 = dr7;
                if (SetThreadContext(t, &ctx)) set++;
            }
            ResumeThread(t); CloseHandle(t);
        }
        CloseHandle(snap);
        return set > 0;
    }

    // npcs command: census buffers filled by the control thread, names filled by a game-thread job.
    static uint64_t* s_censusSlots = nullptr; static int s_censusN = 0; static char (*s_censusNames)[48] = nullptr;

    // ---- Game-thread jobs: control commands that must run inside the game loop ----
    static void Handle(const char* cmd, char* reply, size_t replyLen);
    static std::mutex s_jobLock;
    static char s_jobCmd[1024]{};
    static char s_jobReply[16384]{};
    static HANDLE s_jobDone = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    static std::atomic<bool> s_jobPending{false};

    // Called from the control thread. The job runs as "gt:<cmd>" on the next frame.
    static bool RunOnGameThread(const char* cmd, char* reply, size_t replyLen)
    {
        std::lock_guard<std::mutex> g(s_jobLock);
        sprintf_s(s_jobCmd, "gt:%s", cmd);
        s_jobReply[0] = 0;
        ResetEvent(s_jobDone);
        s_jobPending = true;
        if (WaitForSingleObject(s_jobDone, 5000) != WAIT_OBJECT_0) { s_jobPending = false; return false; }
        strcpy_s(reply, replyLen, s_jobReply);
        return true;
    }

    static void RunGameThreadJob()
    {
        if (!s_jobPending.exchange(false)) return;
        Handle(s_jobCmd, s_jobReply, sizeof(s_jobReply));
        SetEvent(s_jobDone);
    }

    // Samples local health twice a second (game thread). Only get-player-health is used:
    // get-player-max-health crashed the game when called without arguments.
    static void SampleLocalHealth()
    {
        static ULONGLONG last = 0; static uintptr_t fn = 0; static bool looked = false;
        ULONGLONG now = GetTickCount64();
        if (now - last < 500 || !PlayerPtrAddr) return;
        last = now;
        if (!looked)
        {
            looked = true;
            uintptr_t entry = ScriptManager_LookupClass ? ScriptManager_LookupClass(SID("get-player-health"), 0) : 0;
            if (!entry || !SafeRead(entry + 8, &fn, 8)) fn = 0;
        }
        if (!fn) return;
        uint64_t ret = 0;
        ((void (*)(uint64_t*, uint32_t, uint64_t*))fn)(&ret, 0, nullptr);
        int32_t h = (int32_t)(uint32_t)ret;
        if (h >= -1000 && h <= 100000) s_localHealth = h;
    }

    static char s_rulesNote[96]{}; static ULONGLONG s_rulesNoteAt = 0;   // last session-rule action, shown for 10 s

    // On-screen co-op status line (top-left), refreshed twice a second.
    static void UpdateStatusLine()
    {
        static ULONGLONG last = 0;
        ULONGLONG now = GetTickCount64();
        if (now - last < 500) return;
        last = now;
        if (s_rulesNote[0] && now - s_rulesNoteAt > 10000) s_rulesNote[0] = 0;
        if (!s_peerOn && s_recMode != 2) { CoopStatusText[0] = 0; return; }
        StatePacket r; ULONGLONG at;
        { std::lock_guard<std::mutex> g(s_remoteLock); r = s_remote; at = s_remoteAt; }
        const char* role = (s_autoBecome || OverrideLookID) ? "Ellie" : "Joel";
        if (!at || now - at > 2000)
        {
            _snprintf_s(CoopStatusText, _TRUNCATE, "CO-OP (%s): aguardando parceiro...", role);
            CoopStatusColor = 0xff40d0ff;   // amber (ABGR)
            return;
        }
        bool sameTask = !r.task[0] || !CoopTaskName[0] || strcmp(r.task, CoopTaskName) == 0;
        if (sameTask)
        {
            if (r.health <= 0)
            {
                _snprintf_s(CoopStatusText, _TRUNCATE, "CO-OP (%s): PARCEIRO CAIU! | %s", role, CoopTaskName);
                CoopStatusColor = 0xff5050ff;   // red
                return;
            }
            _snprintf_s(CoopStatusText, _TRUNCATE, "CO-OP (%s): conectado | vida do parceiro: %d | %s%s%s%s", role, (int)r.health, CoopTaskName,
                EllieAddr() ? "" : " | companheira nao encontrada", s_rulesNote[0] ? " | " : "", s_rulesNote);
            CoopStatusColor = r.health < 30 ? 0xff40d0ff : 0xff80ff80;   // amber when low, else green
        }
        else
        {
            _snprintf_s(CoopStatusText, _TRUNCATE, "CO-OP (%s): TRECHO DIFERENTE! voce: %s | parceiro: %s%s%s", role, CoopTaskName, r.task,
                s_rulesNote[0] ? " | " : "", s_rulesNote);
            CoopStatusColor = 0xff5050ff;   // red
        }
    }

    // ---- Session rules: shared deaths and following the host's task ----
    // Death: when the partner goes down, restart from the checkpoint too (each game restarts its own dead
    // player). Follow: the companion jumps to the host's task when they differ for a while.
    static std::atomic<bool> s_sharedDeath{true}, s_followHost{true};
    static ULONGLONG s_rulesCooldownUntil = 0;
    // After we trigger a reload the level tears down over the next frames: no natives or NPC writes until it is back.
    static ULONGLONG s_quietUntil = 0;
    static uint64_t s_quietPlayer = 0;
    static std::atomic<uint64_t> s_deathRestarts{0}, s_taskJumps{0};
    constexpr ULONGLONG kFollowAfterMs = 15000;

    // True while a reload we triggered is in flight: until 10 s passed AND a new player object exists.
    static bool CoopQuiet()
    {
        if (!s_quietUntil) return false;
        if (GetTickCount64() < s_quietUntil || !PlayerPtrAddr || PlayerPtrAddr == s_quietPlayer) return true;
        s_quietUntil = 0;
        return false;
    }

    static void SessionRulesTick()
    {
        static bool remoteWasDead = false; static ULONGLONG remoteAliveSince = 0, mismatchSince = 0;
        ULONGLONG now = GetTickCount64();
        StatePacket r; ULONGLONG at;
        { std::lock_guard<std::mutex> g(s_remoteLock); r = s_remote; at = s_remoteAt; }
        if (!at || now - at > 2000 || !PlayerPtrAddr) { mismatchSince = 0; return; }
        bool remoteDead = (r.flags & kFlagDead) != 0;
        bool sameTask = !r.task[0] || !CoopTaskName[0] || strcmp(r.task, CoopTaskName) == 0;
        if (!remoteDead && !remoteWasDead && !remoteAliveSince) remoteAliveSince = now;
        if (remoteDead && !remoteWasDead && s_sharedDeath && sameTask && s_localHealth > 0 && now >= s_rulesCooldownUntil &&
            remoteAliveSince && now - remoteAliveSince > 2000 && RestartCheckpointInternal_Caller)
        {
            RestartCheckpointInternal_Caller(false, false);
            s_quietUntil = now + 10000; s_quietPlayer = PlayerPtrAddr;
            s_deathRestarts++; s_rulesCooldownUntil = now + 20000;
            strcpy_s(s_rulesNote, "parceiro caiu: voltando ao checkpoint"); s_rulesNoteAt = now;
        }
        if (remoteDead != remoteWasDead) { remoteWasDead = remoteDead; remoteAliveSince = remoteDead ? 0 : now; }

        if (!s_roleCompanion || !s_followHost || sameTask || !r.task[0] || !CoopTaskName[0]) { mismatchSince = 0; return; }
        if (!mismatchSince) mismatchSince = now;
        if (now - mismatchSince < kFollowAfterMs || now < s_rulesCooldownUntil) return;
        mismatchSince = 0; s_rulesCooldownUntil = now + 30000;
        uint64_t a = 0, b = 0, node = 0; int seen = 0;
        s_rulesNoteAt = now;
        LOG(L"Coop: follow host task %S\n", r.task);
        if (!FindTaskNode(SID(r.task), &a, &b, &node, &seen)) { sprintf_s(s_rulesNote, "trecho do host nao encontrado: %.48s", r.task); return; }
        LOG(L"Coop: task node a=%llx b=%llx node=%llx\n", a, b, node);
        CallNative("task-play-debug!", { a, b, 0 });
        LOG(L"Coop: task-play-debug! returned\n");
        s_quietUntil = now + 10000; s_quietPlayer = PlayerPtrAddr;
        s_taskJumps++;
        sprintf_s(s_rulesNote, "indo para o trecho do host: %.48s", r.task);
    }

    // ---- Second Joel over the network (input replication + drift correction) ----
    // Each PC sends its processed active pad (PA, rva 0x81e6f10: controller or keyboard alike) and its camera yaw.
    // The receiver feeds that pad to the second Joel's joypad, with the left stick rotated from the sender's
    // camera frame into the local camera frame, and snaps the second Joel to the sender's real position when they drift.
    static float s_localCamYaw = 0;                      // radians, sampled on the game thread
    static std::atomic<uint64_t> s_padPktSent{0}, s_p2Snaps{0};
    constexpr float kSteerDeadzoneM = 0.75f, kSteerFullM = 2.0f;   // start correcting past 0.75 m, full stick at +2 m
    static float s_steerSign[2] = { -1.0f, -1.0f };                 // stick axis signs, calibrated in bills alley (joel2 steer sx sy)

    static bool SampleCameraYaw()
    {
        uint64_t p = CallNative("camera-get-dir-through-reticle", {});
        float d[3];
        if (!p || !SafeRead(p, d, sizeof(d)) || !std::isfinite(d[0]) || !std::isfinite(d[2]) || (d[0] == 0 && d[2] == 0)) return false;
        s_localCamYaw = atan2f(d[0], d[2]);
        return true;
    }

    static void SendLocalPad()
    {
        static PadPacket pk;
        pk.h = { kMagic, kVersion, kKindPad, ++s_enemySeq, 0, 0 };
        pk.camYaw = s_localCamYaw;
        {
            std::lock_guard<std::mutex> g(s_rayLock);
            if (s_localRayAt && GetTickCount64() - s_localRayAt < 200) memcpy(pk.ray, s_localRay, sizeof(pk.ray));
            else memset(pk.ray, 0, sizeof(pk.ray));
        }
        pk.shots = (uint32_t)s_shotData.localShots;
        if (!SafeRead((uint64_t)GetModuleHandleW(nullptr) + kActivePadRva, pk.pad, sizeof(pk.pad))) return;
        SendWorld(&pk, sizeof(pk));
        s_padPktSent++;
    }

    // Rotates the left-stick pairs of a pad state by `a` radians (sender camera -> local camera).
    static void RotateLeftStick(uint8_t* pad, float a)
    {
        float c = cosf(a), s = sinf(a);
        for (int off : { 0x0, 0x10 })   // processed and raw left stick (x, y)
        {
            float* v = (float*)(pad + off);
            float x = v[0], y = v[1];
            v[0] = x * c - y * s; v[1] = x * s + y * c;
        }
    }

    static void TwoJoelsTick()
    {
        if (!s_twoJoels) return;
        SampleCameraYaw();
        if (!s_peerOn) return;
        SendLocalPad();
        // Remote pad -> second Joel's joypad buffer (consumed by JoypadUpdateHook).
        {
            std::lock_guard<std::mutex> g(s_remotePadLock);
            if (s_remotePadAt && GetTickCount64() - s_remotePadAt < 250)
            {
                memcpy(s_p2Pad, s_remotePad.pad, sizeof(s_p2Pad));
                // R2 (Pad+0x528 bit 0x2000) is cleared: the second Joel fires from shot events (SecondJoelShotsTick), not from the pad.
                if (s_stripAim) *(uint64_t*)(s_p2Pad + kPadButtonsOffset) &= ~kPadAimFireBits;
                // stick = R(yaw) * world (calibrated by the steering test), so remote -> local is R(local - remote)
                RotateLeftStick(s_p2Pad, s_localCamYaw - s_remotePad.camYaw);
                s_p2PadLive = true;
            }
            else { memset(s_p2Pad, 0, sizeof(s_p2Pad)); s_p2PadLive = true; }   // partner gone: the second Joel stands still
        }
        SecondJoelShotsTick(SecondPlayer());
        // Drift correction by steering: teleporting a Player without a process record crashes, so when the second
        // Joel is off the partner's real position the left stick is biased toward it (in the local camera frame).
        StatePacket r; ULONGLONG at;
        { std::lock_guard<std::mutex> g(s_remoteLock); r = s_remote; at = s_remoteAt; }
        uint64_t p2 = SecondPlayer();
        float cur[3];
        if (!p2 || !at || GetTickCount64() - at > 500 || !SafeRead(p2 + kPosOffset, cur, sizeof(cur))) return;
        float wx = r.pos[0] - cur[0], wz = r.pos[2] - cur[2], d = sqrtf(wx * wx + wz * wz);
        if (d < kSteerDeadzoneM) return;
        float k = fminf(1.0f, (d - kSteerDeadzoneM) / kSteerFullM) / d;   // 0..1 stick strength along the unit direction
        wx *= k; wz *= k;
        float s = sinf(s_localCamYaw), c = cosf(s_localCamYaw);
        float sx = wx * c - wz * s, sy = wx * s + wz * c;   // world -> stick (forward = camera yaw)
        std::lock_guard<std::mutex> g(s_remotePadLock);
        for (int off : { 0x0, 0x10 })
        {
            float* v = (float*)(s_p2Pad + off);
            v[0] = fmaxf(-1.0f, fminf(1.0f, v[0] + sx * s_steerSign[0]));
            v[1] = fmaxf(-1.0f, fminf(1.0f, v[1] + sy * s_steerSign[1]));
        }
        s_p2Snaps++;
    }
    // SecondPlayer = joel: once per level, after the player has existed for 8 s, spawn the second Joel and split input.
    static void AutoJoel2Tick()
    {
        static ULONGLONG seenAt = 0;
        float p[3];
        if (!s_twoJoels) return;
        if (!ReadPlayerPos(p)) { seenAt = 0; s_autoJoel2Done = false; return; }
        if (s_autoJoel2Done || SecondPlayer() || s_keepOldPlayer) { s_autoJoel2Done = true; return; }
        if (!seenAt) { seenAt = GetTickCount64(); return; }
        if (GetTickCount64() - seenAt < 8000) return;
        s_autoJoel2Done = true;
        { std::lock_guard<std::mutex> g(s_pendingLock); s_pendingLook[0] = 0; }
        s_keepOldPlayer = true; s_pendingRespawn = true;
        s_splitInput = true;
        LOG(L"Coop: spawning the second Joel\n");
    }

    // Called from the game's per-frame XInput poll (game main thread).
    static void Tick()
    {
        s_gameThreadId = GetCurrentThreadId();
        SplitInputTick();
        if (s_splitInput) PatchGetPlayerIndexOnce();
        SampleLocalHealth();
        UpdateStatusLine();
        RunGameThreadJob();
        AutoJoel2Tick();
        RunPendingNatives();
        if (CoopQuiet()) { s_ellieCached = 0; s_companionCtl = 0; return; }
        TwoJoelsTick();
        s_ellieCached = EllieAddr();
        s_companionCtl = CompanionDemeanorCtl(s_ellieCached);
        WorldTick();
        SyncAiGate((s_peerOn || s_recMode == 2) && s_puppetMode == 0);
        if (s_recMode == 1) RecordTick();
        if (s_recMode == 2) { PlayTick(); ApplyRemoteToCompanion(); return; }
        if (s_peerOn)
        {
            SessionRulesTick();
            if (CoopQuiet()) return;
            PeerSendLocal();
            if (!s_twoJoels) ApplyRemoteToCompanion();   // with two Joels the buddy keeps her own AI
            return;
        }
        if (!s_ellieForce) return;
        uint64_t e = EllieAddr();
        float me[3];
        if (!e || !ReadPlayerPos(me)) return;
        float p[3] = { me[0] + s_ellieOffset[0], me[1] + s_ellieOffset[1], me[2] + s_ellieOffset[2] };
        SIZE_T w;
        WriteProcessMemory(GetCurrentProcess(), (LPVOID)(e + kPosOffset), p, sizeof(p), &w);
    }

    // Text protocol, one command per datagram:
    //   ping                                   -> pong
    //   pos                                    -> pos <x> <y> <z> | pos none
    //   pad <buttons> <lx> <ly> <rx> <ry> <lt> <rt> <ms>  -> ok   (buttons hex, sticks -32768..32767)
    static void Handle(const char* cmd, char* reply, size_t replyLen)
    {
        if (strncmp(cmd, "ping", 4) == 0) { strcpy_s(reply, replyLen, "pong"); return; }
        if (strncmp(cmd, "label", 5) == 0)
        {
            // label <text> | label  (clears): big text on the game screen
            const char* t = cmd + 5; while (*t == ' ') t++;
            strncpy_s(CoopOverlayText, t, _TRUNCATE);
            strcpy_s(reply, replyLen, "ok");
            return;
        }
        if (strncmp(cmd, "base", 4) == 0) { sprintf_s(reply, replyLen, "%llx", (unsigned long long)GetModuleHandleW(nullptr)); return; }
        if (strncmp(cmd, "stats", 5) == 0)
        {
            sprintf_s(reply, replyLen, "getstate=%llu getcaps=%llu vpad=%d rawkb=%llu rawkb_injected=%llu kbstate=%llu", (unsigned long long)s_getStateCalls.load(),
                (unsigned long long)s_getCapsCalls.load(), (int)s_virtualPad.load(), (unsigned long long)s_rawKb.load(),
                (unsigned long long)s_rawKbInjected.load(), (unsigned long long)s_kbStateCalls.load());
            return;
        }
        if (strncmp(cmd, "rawreg", 6) == 0)
        {
            // Lists the raw input devices this process registered (usage page/usage/flags/target).
            RAWINPUTDEVICE devs[16]; UINT n = 16;
            UINT got = GetRegisteredRawInputDevices(devs, &n, sizeof(RAWINPUTDEVICE));
            int off = sprintf_s(reply, replyLen, "rawreg %d:", (int)got);
            for (UINT i = 0; i < got && i < 16 && off > 0 && (size_t)off < replyLen - 48; i++)
                off += sprintf_s(reply + off, replyLen - off, " [%x/%x f=%x t=%p]", devs[i].usUsagePage, devs[i].usUsage, devs[i].dwFlags, devs[i].hwndTarget);
            return;
        }
        if (strncmp(cmd, "key", 3) == 0)
        {
            // key <ms> <vk1> [vk2 ...]  (vk in hex) -> holds all listed keys together
            const char* p = cmd + 3;
            char* end = nullptr;
            long ms = strtol(p, &end, 10);
            if (end == p || ms < 0 || ms > 60000) { strcpy_s(reply, replyLen, "err usage: key <ms> <hexvk>..."); return; }
            ULONGLONG until = GetTickCount64() + (ULONGLONG)ms;
            int count = 0;
            std::lock_guard<std::mutex> g(s_padLock);
            for (p = end;;)
            {
                long vk = strtol(p, &end, 16);
                if (end == p) break;
                if (vk > 0 && vk < 256) { s_keyUntil[vk] = until; count++; }
                p = end;
            }
            sprintf_s(reply, replyLen, count ? "ok %d" : "err no keys", count);
            return;
        }
        if (strncmp(cmd, "objs", 4) == 0)
        {
            // Distinct objects recently returned by the handle resolver, with the float3 at +0x1b0.
            uint64_t seen[1024]; int n = 0;
            for (int i = 0; i < 1024; i++)
            {
                uint64_t p = ResolvedObjRing[i];
                if (!p) continue;
                bool dup = false;
                for (int j = 0; j < n; j++) if (seen[j] == p) { dup = true; break; }
                if (!dup) seen[n++] = p;
            }
            int off = sprintf_s(reply, replyLen, "objs %d", n);
            for (int i = 0; i < n && (size_t)off + 64 < replyLen; i++)
            {
                float v[3]{};
                bool ok = SafeRead(seen[i] + 0x1b0, v, sizeof(v));
                off += sprintf_s(reply + off, replyLen - off, "\n%llx %s %.3f %.3f %.3f", (unsigned long long)seen[i], ok ? "ok" : "bad", v[0], v[1], v[2]);
            }
            return;
        }
        if (strncmp(cmd, "chars", 5) == 0)
        {
            // chars <vt rva hex>: objects with that vtable in the player's heap, with float3 at +0x1b0
            unsigned long long rva = 0;
            if (sscanf_s(cmd + 5, "%llx", &rva) != 1) { strcpy_s(reply, replyLen, "err usage: chars <vtrva>"); return; }
            uint64_t found[256]; size_t scanned = 0;
            ULONGLONG t0 = GetTickCount64();
            int n = FindInPlayerHeap((uint64_t)GetModuleHandleW(nullptr) + rva, found, 256, &scanned);
            int off = sprintf_s(reply, replyLen, "chars %d scanned=%lluMB in %llums", n, (unsigned long long)(scanned >> 20), GetTickCount64() - t0);
            for (int i = 0; i < n && i < 256 && (size_t)off + 80 < replyLen; i++)
            {
                float v[3]{};
                SafeRead(found[i] + 0x1b0, v, sizeof(v));
                off += sprintf_s(reply + off, replyLen - off, "\n%llx %.2f %.2f %.2f", (unsigned long long)found[i], v[0], v[1], v[2]);
            }
            return;
        }
        if (strncmp(cmd, "native?", 7) == 0)
        {
            // Script-manager calls must run on the game thread: hand off and wait for Tick().
            if (!RunOnGameThread(cmd, reply, replyLen)) strcpy_s(reply, replyLen, "err game thread did not run the job (not in game?)");
            return;
        }
        if (strncmp(cmd, "tri", 3) == 0)
        {
            // tri <e|p> <stage 0|1|2> [hexlen]: three snapshots of the companion (e) or player (p), each taken at the
            // object's current address. After stage 2, lists qwords where s0 == s2 != s1 (state toggles).
            static uint8_t s[3][0x8000]; static uint32_t len = 0x6000;
            char who = 'e'; int stage = 0; unsigned l = 0;
            if (sscanf_s(cmd + 3, " %c %d %x", &who, 1, &stage, &l) < 2 || stage < 0 || stage > 2) { strcpy_s(reply, replyLen, "err usage: tri <e|p> <0|1|2> [hexlen]"); return; }
            if (stage == 0 && l && l <= 0x8000) len = l;
            uint64_t obj = who == 'p' ? PlayerPtrAddr : EllieAddr();
            if (!obj || !SafeRead(obj, s[stage], len)) { strcpy_s(reply, replyLen, "err no object"); return; }
            if (stage < 2) { sprintf_s(reply, replyLen, "stored stage %d of %llx", stage, (unsigned long long)obj); return; }
            int off = sprintf_s(reply, replyLen, "toggles (s0 -> s1):"), n = 0;
            for (uint32_t k = 0; k + 8 <= len && (size_t)off + 64 < replyLen; k += 8)
            {
                uint64_t a = *(uint64_t*)(s[0] + k), b = *(uint64_t*)(s[1] + k), c = *(uint64_t*)(s[2] + k);
                if (a == c && a != b) { off += sprintf_s(reply + off, replyLen - off, "\n+%x %llx -> %llx", k, (unsigned long long)a, (unsigned long long)b); n++; }
            }
            sprintf_s(reply + off, replyLen - off, "\ncount %d", n);
            return;
        }
        if (strncmp(cmd, "sid ", 4) == 0)
        {
            // sid <name...>: StringId64 hashes
            int off = sprintf_s(reply, replyLen, "sids:");
            const char* p = cmd + 4; char name[64]; int n = 0;
            while (sscanf_s(p, "%63s%n", name, (unsigned)sizeof(name), &n) == 1 && (size_t)off + 100 < replyLen)
            { p += n; off += sprintf_s(reply + off, replyLen - off, "\n%s=%llx", name, (unsigned long long)SID(name)); }
            return;
        }
        if (strncmp(cmd, "snap", 4) == 0 || strncmp(cmd, "diff", 4) == 0)
        {
            // snap <slot 0-3> <hexaddr> <hexlen>: store a copy.  diff <slot> [maxlines]: list changed dwords since snap
            static uint8_t snaps[4][0x8000]; static uint64_t snapAddr[4]; static uint32_t snapLen[4];
            int slot = 0; unsigned long long a = 0; unsigned len = 0; int maxLines = 60;
            if (cmd[0] == 's')
            {
                if (sscanf_s(cmd + 4, "%d %llx %x", &slot, &a, &len) != 3 || slot < 0 || slot > 3 || len > 0x8000) { strcpy_s(reply, replyLen, "err usage: snap <0-3> <addr> <hexlen>"); return; }
                if (!SafeRead(a, snaps[slot], len)) { strcpy_s(reply, replyLen, "err read"); return; }
                snapAddr[slot] = a; snapLen[slot] = len;
                strcpy_s(reply, replyLen, "ok");
                return;
            }
            sscanf_s(cmd + 4, "%d %d", &slot, &maxLines);
            if (slot < 0 || slot > 3 || !snapLen[slot]) { strcpy_s(reply, replyLen, "err no snap"); return; }
            static uint8_t now[0x8000];
            if (!SafeRead(snapAddr[slot], now, snapLen[slot])) { strcpy_s(reply, replyLen, "err read"); return; }
            int off = sprintf_s(reply, replyLen, "diff %llx", (unsigned long long)snapAddr[slot]), lines = 0;
            for (uint32_t k = 0; k + 4 <= snapLen[slot] && lines < maxLines && (size_t)off + 64 < replyLen; k += 4)
            {
                uint32_t o = *(uint32_t*)(snaps[slot] + k), n = *(uint32_t*)(now + k);
                if (o == n) continue;
                float fo, fn; memcpy(&fo, &o, 4); memcpy(&fn, &n, 4);
                off += sprintf_s(reply + off, replyLen - off, "\n+%x %08x->%08x (%.3g->%.3g)", k, o, n, fo, fn);
                lines++;
            }
            return;
        }
        if (strncmp(cmd, "qfind", 5) == 0)
        {
            // qfind <hexvalue>: every 8-aligned occurrence in private RW memory (all heaps, not just actors)
            unsigned long long v = 0;
            if (sscanf_s(cmd + 5, "%llx", &v) != 1) { strcpy_s(reply, replyLen, "err usage: qfind <value>"); return; }
            static uint8_t chunk[1 << 20];
            static uint64_t hits[200]; int n = 0; size_t scanned = 0;
            MEMORY_BASIC_INFORMATION mbi;
            for (uint8_t* p = nullptr; VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi); p = (uint8_t*)mbi.BaseAddress + mbi.RegionSize)
            {
                if (mbi.State != MEM_COMMIT || mbi.Type != MEM_PRIVATE || mbi.Protect != PAGE_READWRITE) continue;
                for (size_t o = 0; o < mbi.RegionSize; o += sizeof(chunk))
                {
                    size_t len = min(sizeof(chunk), mbi.RegionSize - o);
                    uint64_t a = (uint64_t)mbi.BaseAddress + o;
                    SIZE_T got = 0;
                    if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)a, chunk, len, &got) || got != len) continue;
                    scanned += len;
                    for (size_t k = 0; k + 8 <= len; k += 8)
                        if (*(uint64_t*)(chunk + k) == v) { if (n < 200) hits[n] = a + k; n++; }
                }
            }
            int off = sprintf_s(reply, replyLen, "qfind %llx hits=%d scanned=%lluMB", v, n, (unsigned long long)(scanned >> 20));
            for (int i = 0; i < n && i < 200 && (size_t)off + 24 < replyLen; i++) off += sprintf_s(reply + off, replyLen - off, "\n%llx", (unsigned long long)hits[i]);
            return;
        }
        if (strncmp(cmd, "sidscan", 7) == 0)
        {
            // sidscan <hexaddr> <hexlen> <name>: find SID(name) in [addr, addr+len) and one pointer level below
            unsigned long long a = 0; unsigned len = 0; char name[64]{};
            if (sscanf_s(cmd + 7, "%llx %x %63s", &a, &len, name, (unsigned)sizeof(name)) != 3 || len > 0x8000) { strcpy_s(reply, replyLen, "err usage: sidscan <addr> <hexlen> <name>"); return; }
            StringId64 sid = (name[0] == '0' && name[1] == 'x') ? strtoull(name + 2, nullptr, 16) : SID(name);
            static uint64_t buf[0x1000], sub[0x100];
            int off = sprintf_s(reply, replyLen, "sid %s=%llx", name, (unsigned long long)sid);
            if (!SafeRead(a, buf, len)) { strcat_s(reply, replyLen, " (read failed)"); return; }
            for (unsigned k = 0; k < len / 8 && (size_t)off + 80 < replyLen; k++)
            {
                if (buf[k] == sid) off += sprintf_s(reply + off, replyLen - off, "\ndirect +%x", k * 8);
                uint64_t p = buf[k];
                if (p < 0x10000000 || (p & 7) || !SafeRead(p, sub, sizeof(sub))) continue;
                for (int j = 0; j < 0x100; j++)
                    if (sub[j] == sid) { off += sprintf_s(reply + off, replyLen - off, "\n[+%x]=%llx -> +%x", k * 8, (unsigned long long)p, j * 8); break; }
            }
            return;
        }
        if (strncmp(cmd, "lookstats", 9) == 0)
        {
            uint64_t lo = (uint64_t)GetModuleHandleW(nullptr);
            int off = sprintf_s(reply, replyLen, "lookstats (vt rva: calls)");
            for (int i = 0; i < 16 && LookStatVt[i]; i++)
                off += sprintf_s(reply + off, replyLen - off, "\n%llx: %llu", (unsigned long long)(LookStatVt[i] - lo), (unsigned long long)LookStatCount[i]);
            for (int i = 0; i < 4; i++)
                if (LookOverrideVt[i]) off += sprintf_s(reply + off, replyLen - off, "\noverride vt=%llx look=%llx", (unsigned long long)(LookOverrideVt[i] - lo), (unsigned long long)LookOverrideId[i]);
            return;
        }
        if (strncmp(cmd, "lookfor", 7) == 0)
        {
            // lookfor <vtrva> <lookname|none>: force a look for every object of that class
            unsigned long long rva = 0; char look[64]{};
            if (sscanf_s(cmd + 7, "%llx %63s", &rva, look, (unsigned)sizeof(look)) != 2) { strcpy_s(reply, replyLen, "err usage: lookfor <vtrva> <look|none>"); return; }
            uint64_t vt = (uint64_t)GetModuleHandleW(nullptr) + rva;
            int slot = -1;
            for (int i = 0; i < 4; i++) if (LookOverrideVt[i] == vt) slot = i;
            for (int i = 0; i < 4 && slot < 0; i++) if (!LookOverrideVt[i]) slot = i;
            if (slot < 0) { strcpy_s(reply, replyLen, "err no slot"); return; }
            if (strcmp(look, "none") == 0) { LookOverrideVt[slot] = 0; LookOverrideId[slot] = 0; }
            else { LookOverrideId[slot] = SID(look); LookOverrideVt[slot] = vt; }
            strcpy_s(reply, replyLen, "ok");
            return;
        }
        if (strncmp(cmd, "spawner", 7) == 0 && cmd[7] == ' ')
        {
            if (!RunOnGameThread(cmd, reply, replyLen)) strcpy_s(reply, replyLen, "err game thread did not run the job");
            return;
        }
        if (strncmp(cmd, "gt:spawner", 10) == 0)
        {
            // spawner <name...>: get-spawner for each name; prints pointer and SIDs of known looks found inside
            static const char* kLooks[] = { "t1x-ellie-costume-01", "t1x-joel-costume-01", "ellie", "joel", "t1x-ellie", "t1x-joel" };
            uintptr_t entry = ScriptManager_LookupClass ? ScriptManager_LookupClass(SID("get-spawner"), 0) : 0;
            uintptr_t fn = 0;
            if (!entry || !SafeRead(entry + 8, &fn, 8) || !fn) { strcpy_s(reply, replyLen, "err get-spawner missing"); return; }
            using GetSpawner_t = void (*)(uintptr_t*, uint32_t, StringId64*);
            int off = sprintf_s(reply, replyLen, "spawners:");
            const char* p = cmd + 10; char name[64]; int n = 0;
            while (sscanf_s(p, "%63s%n", name, (unsigned)sizeof(name), &n) == 1 && (size_t)off + 300 < replyLen)
            {
                p += n;
                uintptr_t sp = 0; StringId64 sid = SID(name);
                ((GetSpawner_t)fn)(&sp, 1, &sid);
                off += sprintf_s(reply + off, replyLen - off, "\n%s -> %llx", name, (unsigned long long)sp);
                if (!sp) continue;
                static uint64_t mem[0x80];
                if (!SafeRead(sp, mem, sizeof(mem))) continue;
                for (int k = 0; k < 0x80; k++)
                    for (const char* l : kLooks)
                        if (mem[k] == SID(l)) off += sprintf_s(reply + off, replyLen - off, " [+%x=%s]", k * 8, l);
            }
            return;
        }
        if (strncmp(cmd, "restartcp", 9) == 0)
        {
            if (!RunOnGameThread(cmd, reply, replyLen)) strcpy_s(reply, replyLen, "err game thread did not run the job");
            return;
        }
        if (strncmp(cmd, "gt:restartcp", 12) == 0)
        {
            // restartcp <a 0|1> <b 0|1>: RestartCheckpointInternal(a, b)
            int a = 0, b = 0;
            sscanf_s(cmd + 12, "%d %d", &a, &b);
            if (!RestartCheckpointInternal_Caller) { strcpy_s(reply, replyLen, "err restart fn missing"); return; }
            bool r = RestartCheckpointInternal_Caller(a != 0, b != 0);
            sprintf_s(reply, replyLen, "restart checkpoint(%d,%d) -> %d", a, b, (int)r);
            return;
        }
        if (strncmp(cmd, "lookswap", 8) == 0)
        {
            // lookswap <fromSIDhex> <toSIDhex> | lookswap off | lookswap (status)
            unsigned long long from = 0, to = 0;
            if (strstr(cmd, "off")) { s_swapFromLook = 0; s_swapToLook = 0; }
            else if (sscanf_s(cmd + 8, "%llx %llx", &from, &to) == 2) { s_swapFromLook = from; s_swapToLook = to; }
            sprintf_s(reply, replyLen, "lookswap from=%llx to=%llx hits=%llu buddyInits=%llu hooked=%d", (unsigned long long)s_swapFromLook.load(),
                (unsigned long long)s_swapToLook.load(), (unsigned long long)s_swapHits.load(), (unsigned long long)s_buddyInits.load(), s_buddyInitTramp != 0);
            return;
        }
        if (strncmp(cmd, "writeq", 6) == 0)
        {
            // writeq <hexaddr> <hexvalue>
            unsigned long long a = 0, v = 0;
            if (sscanf_s(cmd + 6, "%llx %llx", &a, &v) != 2 || a < 0x10000) { strcpy_s(reply, replyLen, "err usage: writeq <addr> <value>"); return; }
            SIZE_T w = 0;
            BOOL ok = WriteProcessMemory(GetCurrentProcess(), (LPVOID)a, &v, 8, &w);
            strcpy_s(reply, replyLen, ok ? "ok" : "err write failed");
            return;
        }
        if (strncmp(cmd, "call ", 5) == 0)
        {
            if (!RunOnGameThread(cmd, reply, replyLen)) strcpy_s(reply, replyLen, "err game thread did not run the job");
            return;
        }
        if (strncmp(cmd, "gt:call ", 8) == 0)
        {
            // call <native> [arg...]  arg: s:<name> (SID) | x:<hex> | i:<int> | f:<float> | p:<x>,<y>,<z> (pointer to a locator)
            char name[64]{};
            const char* p = cmd + 8; int n = 0;
            if (sscanf_s(p, "%63s%n", name, (unsigned)sizeof(name), &n) != 1) { strcpy_s(reply, replyLen, "err usage"); return; }
            p += n;
            alignas(16) static float locators[4][20];   // BoundFrame (0x50 bytes)
            uint64_t argv[8]{}; int argc = 0, nloc = 0;
            char tok[96];
            while (argc < 8 && sscanf_s(p, "%95s%n", tok, (unsigned)sizeof(tok), &n) == 1)
            {
                p += n;
                if (tok[1] != ':') { strcpy_s(reply, replyLen, "err bad arg"); return; }
                const char* v = tok + 2;
                switch (tok[0])
                {
                case 's': argv[argc++] = SID(v); break;
                case 'x': argv[argc++] = strtoull(v, nullptr, 16); break;
                case 'i': argv[argc++] = (uint64_t)(int64_t)strtoll(v, nullptr, 10); break;
                case 'f': { float f = strtof(v, nullptr); uint32_t u; memcpy(&u, &f, 4); argv[argc++] = u; break; }
                case 'p':
                {
                    if (nloc >= 4) { strcpy_s(reply, replyLen, "err too many points"); return; }
                    float* L = locators[nloc++];
                    // BoundFrame: world-space binding sentinel (0x7fcccccc x2), scale 1.0 at +0x2c, position +0x30, quat +0x40.
                    memset(L, 0, sizeof(locators[0]));
                    ((uint32_t*)L)[0] = ((uint32_t*)L)[1] = 0x7fcccccc;
                    L[11] = 1.0f; L[19] = 1.0f;
                    if (sscanf_s(v, "%f,%f,%f", &L[12], &L[13], &L[14]) != 3) { strcpy_s(reply, replyLen, "err bad point"); return; }
                    argv[argc++] = (uint64_t)L; break;
                }
                case 'v':
                {
                    // v:<x>,<y>,<z>: pointer to a Point/Vector (float4, w = 1)
                    if (nloc >= 4) { strcpy_s(reply, replyLen, "err too many points"); return; }
                    float* L = locators[nloc++];
                    memset(L, 0, sizeof(locators[0])); L[3] = 1.0f;
                    if (sscanf_s(v, "%f,%f,%f", &L[0], &L[1], &L[2]) != 3) { strcpy_s(reply, replyLen, "err bad vector"); return; }
                    argv[argc++] = (uint64_t)L; break;
                }
                default: strcpy_s(reply, replyLen, "err bad arg type"); return;
                }
            }
            uintptr_t entry = ScriptManager_LookupClass ? ScriptManager_LookupClass(SID(name), 0) : 0, fn = 0;
            if (!entry || !SafeRead(entry + 8, &fn, 8) || !fn || fn < (uintptr_t)GetModuleHandleW(nullptr)) { sprintf_s(reply, replyLen, "err native %s not found (or script function)", name); return; }
            using Native_t = void (*)(uint64_t*, uint32_t, uint64_t*);
            uint64_t ret = 0;
            ((Native_t)fn)(&ret, (uint32_t)argc, argv);
            int off = sprintf_s(reply, replyLen, "%s(%d args) -> %llx", name, argc, (unsigned long long)ret);
            float f[20];
            if (ret > 0x10000000 && SafeRead(ret, f, sizeof(f)))   // pointer result (vector, bound frame): show it as floats
                for (int i = 0; i < 20 && off > 0 && (size_t)off + 16 < replyLen; i++) off += sprintf_s(reply + off, replyLen - off, " %.3g", f[i]);
            return;
        }
        if (strncmp(cmd, "devflags", 8) == 0)
        {
            if (!RunOnGameThread(cmd, reply, replyLen)) strcpy_s(reply, replyLen, "err game thread did not run the job");
            return;
        }
        if (strncmp(cmd, "gt:devflags", 11) == 0)
        {
            // devflags [hexoff value]: engine debug-settings object (getter rva 0x3dd86c(0,0)); show/set a byte
            using Getter_t = uint8_t* (*)(uint64_t, uint64_t);
            uint8_t* obj = ((Getter_t)((uintptr_t)GetModuleHandleW(nullptr) + 0x3dd86c))(0, 0);
            unsigned off = 0, val = 0;
            if (obj && sscanf_s(cmd + 11, "%x %u", &off, &val) == 2 && off < 0x10000)
            {
                uint8_t b = (uint8_t)val; SIZE_T w;
                WriteProcessMemory(GetCurrentProcess(), obj + off, &b, 1, &w);
            }
            uint8_t f[4]{};
            if (obj) { SafeRead((uint64_t)obj + 0x3ef3, &f[0], 1); SafeRead((uint64_t)obj + 0x3f2f, &f[1], 1); SafeRead((uint64_t)obj + 0x3f3d, &f[2], 1); }
            sprintf_s(reply, replyLen, "devobj=%p onDisc(3ef3)=%u 3f2f=%u 3f3d=%u", obj, f[0], f[1], f[2]);
            return;
        }
        if (strncmp(cmd, "p2hp", 4) == 0)
        {
            if (!RunOnGameThread(cmd, reply, replyLen)) strcpy_s(reply, replyLen, "err game thread");
            return;
        }
        if (strncmp(cmd, "gt:p2hp", 7) == 0)
        {
            // p2hp [n]: read (or set, test only) the second Joel's health
            uint64_t p2 = SecondPlayer(), comp = 0, vt = 0, getFn = 0, setFn = 0;
            if (!p2 || !SafeRead(p2 + 0x708, &comp, 8) || !SafeRead(comp, &vt, 8) || !SafeRead(vt + 0xb8, &getFn, 8) || !SafeRead(vt + 0x58, &setFn, 8)) { strcpy_s(reply, replyLen, "err no second Joel"); return; }
            int n = -1;
            if (sscanf_s(cmd + 7, "%d", &n) == 1 && n >= 0) ((void (*)(uint64_t, uint64_t))setFn)(comp, (uint64_t)n);
            sprintf_s(reply, replyLen, "p2 health=%d max=%d", ((int32_t (*)(uint64_t))getFn)(comp), s_p2MaxHealth);
            return;
        }
        if (strncmp(cmd, "p2idx", 5) == 0)
        {
            // p2idx [n]: player index field (Player+0x5d18, copied from the spawn record +0x9b4) of both Joels; n sets the second's
            uint64_t p2 = SecondPlayer(); int32_t i1 = -1, i2 = -1, n = -1;
            if (sscanf_s(cmd + 5, "%d", &n) == 1 && n >= 0 && n < 2) s_p2PlayerIndex = n;   // applied every frame by PlayerIndexTick
            if (PlayerPtrAddr) SafeRead(PlayerPtrAddr + 0x5d18, &i1, 4);
            if (p2) SafeRead(p2 + 0x5d18, &i2, 4);
            sprintf_s(reply, replyLen, "p1=%llx idx=%d | p2=%llx idx=%d | want=%d cm1=%llx cm1Drops=%llu gunCamSkips=%llu", (unsigned long long)PlayerPtrAddr, i1, (unsigned long long)p2, i2, s_p2PlayerIndex.load(), (unsigned long long)s_cm1, (unsigned long long)s_cm1Drops, (unsigned long long)s_gunCamSkips.load());
            return;
        }
        if (strncmp(cmd, "p2kill", 6) == 0)
        {
            if (!RunOnGameThread(cmd, reply, replyLen)) strcpy_s(reply, replyLen, "err game thread");
            return;
        }
        if (strncmp(cmd, "gt:p2kill", 9) == 0) { s_killP2Pending = true; sprintf_s(reply, replyLen, "kill queued for the safe point (safePoints=%llu kills=%llu)", (unsigned long long)s_safePoints.load(), (unsigned long long)s_p2Kills.load()); return; }
        if (strncmp(cmd, "probe", 5) == 0)
        {
            // probe [<rva hex>]: install a call counter (research; prologue must be RIP-relative free), then list all probes
            unsigned long long rva = 0;
            if (sscanf_s(cmd + 5, "%llx", &rva) == 1 && ProbeSet(rva) < 0) { strcpy_s(reply, replyLen, "err probe slots full or hook failed"); return; }
            reply[0] = 0;
            for (auto& p : s_probes)
                if (p.rva) { size_t n = strlen(reply); _snprintf_s(reply + n, replyLen - n, _TRUNCATE, "%llx: calls=%llu rcx=%llx rdx=%llx | ", (unsigned long long)p.rva,
                    (unsigned long long)p.calls.load(), (unsigned long long)p.rcx.load(), (unsigned long long)p.rdx.load()); }
            if (!reply[0]) strcpy_s(reply, replyLen, "no probes");
            return;
        }
        if (strncmp(cmd, "joel2", 5) == 0)
        {
            // joel2 [on|off]: two-Joels mode (second Joel driven by the partner's pad over the network)
            if (strstr(cmd, " on")) { s_twoJoels = true; s_splitInput = true; }
            if (strstr(cmd, " off")) s_twoJoels = false;
            if (strstr(cmd, " aim on")) s_stripAim = false; else if (strstr(cmd, " aim off")) s_stripAim = true;
            if (const char* st = strstr(cmd, " steer ")) sscanf_s(st + 7, "%f %f", &s_steerSign[0], &s_steerSign[1]);
            ULONGLONG age; { std::lock_guard<std::mutex> g(s_remotePadLock); age = s_remotePadAt ? GetTickCount64() - s_remotePadAt : 0; }
            sprintf_s(reply, replyLen, "joel2 on=%d camYaw=%.2f padSent=%llu padRecv=%llu padAge=%llums steers=%llu p2=%llx id=%u steer=%.0f,%.0f", (int)s_twoJoels.load(), s_localCamYaw,
                (unsigned long long)s_padPktSent.load(), (unsigned long long)s_padPktRecv.load(), age, (unsigned long long)s_p2Snaps.load(), (unsigned long long)SecondPlayer(), s_p2Id.load(), s_steerSign[0], s_steerSign[1]);
            float lr[6]; ULONGLONG lrAge; { std::lock_guard<std::mutex> g(s_rayLock); memcpy(lr, s_localRay, sizeof(lr)); lrAge = s_localRayAt ? GetTickCount64() - s_localRayAt : 0; }
            size_t n = strlen(reply);
            float rr[6]; { std::lock_guard<std::mutex> g(s_remotePadLock); memcpy(rr, s_remotePad.ray, sizeof(rr)); }
            _snprintf_s(reply + n, replyLen - n, _TRUNCATE, " shots local=%llu p2=%llu strip=%d rayLocal=%llu rayP2=%llu/%llu autoAimSkips=%llu localRay=%.2f,%.2f,%.2f dir=%.3f,%.3f,%.3f age=%llums remoteRay=%.2f,%.2f,%.2f dir=%.3f,%.3f,%.3f",
                (unsigned long long)s_shotData.localShots, (unsigned long long)s_p2Shots.load(), (int)s_stripAim.load(), (unsigned long long)s_rayLocal.load(), (unsigned long long)s_rayP2.load(), (unsigned long long)s_rayP2Calls.load(), (unsigned long long)s_autoAimSkips.load(),
                lr[0], lr[1], lr[2], lr[3], lr[4], lr[5], lrAge, rr[0], rr[1], rr[2], rr[3], rr[4], rr[5]);
            return;
        }
        if (strncmp(cmd, "split", 5) == 0)
        {
            // split [find] [on|off]: second Player on its own controller (XInput pad 1 -> joypad k=4)
            if (strstr(cmd, " on")) { s_virtualPad1 = true; s_splitInput = true; }
            if (strstr(cmd, " off")) s_splitInput = false;
            if (const char* cs = strstr(cmd, " cam ")) s_camSplit = atoi(cs + 5);
            uint64_t p2 = SecondPlayer(); int32_t idx = -1; float v[3]{};
            if (p2) { SafeRead(p2 + kPlayerJoypadIdxOffset, &idx, 4); SafeRead(p2 + kPosOffset, v, sizeof(v)); }
            sprintf_s(reply, replyLen, "split on=%d p2=%llx idx=%d pos=%.2f %.2f %.2f joy=%llx d1Writes=%llu p2Feeds=%llu hooked=%d p2Updates=%llu cam=%d", (int)s_splitInput.load(), (unsigned long long)p2, idx, v[0], v[1], v[2],
                (unsigned long long)s_p2Joypad.load(), (unsigned long long)s_d1Writes.load(), (unsigned long long)s_p2Feeds.load(), s_padProcTramp && s_joyUpdTramp, (unsigned long long)s_p2Updates.load(), s_camSplit.load());
            return;
        }
        if (strncmp(cmd, "xbuf", 4) == 0) { sprintf_s(reply, replyLen, "xbuf %llx %llx", (unsigned long long)s_xinputBuf.load(), (unsigned long long)s_xinputBuf1.load()); return; }
        if (strncmp(cmd, "hwbp", 4) == 0)
        {
            // hwbp <addr> <ms> [w] [+a2 +a3 +a4]: read/write (or write) breakpoints on all game threads for ms, then list code
            unsigned long long a = 0; unsigned ms = 0;
            memset(s_bpExtra, 0, sizeof(s_bpExtra));
            if (const char* plus = strchr(cmd, '+')) sscanf_s(plus, "+%llx +%llx +%llx", &s_bpExtra[0], &s_bpExtra[1], &s_bpExtra[2]);
            if (sscanf_s(cmd + 4, "%llx %u", &a, &ms) != 2 || !a || ms > 10000 || !s_gameThreadId) { strcpy_s(reply, replyLen, "err usage: hwbp <addr> <ms<=10000> (in game)"); return; }
            s_bpRw = strstr(cmd + 4, " w") ? 1 : strstr(cmd + 4, " x") ? 0 : 3;
            s_bpN = 0; s_bpArmed = true;
            if (!SetGameThreadBp(a)) { s_bpArmed = false; strcpy_s(reply, replyLen, "err set context"); return; }
            Sleep(ms);
            s_bpArmed = false;
            SetGameThreadBp(0);
            int n = s_bpN, off = sprintf_s(reply, replyLen, "hwbp %llx hits=%d (rva count | stack rvas)", a, n);
            uint64_t lo = (uint64_t)GetModuleHandleW(nullptr);
            for (int i = 0; i < n && (size_t)off + 160 < replyLen; i++)
            {
                off += sprintf_s(reply + off, replyLen - off, "\n%llx x%u rcx=%llx rdx=%llx |", (unsigned long long)(s_bpHits[i].rip - lo), s_bpHits[i].count, (unsigned long long)s_bpHits[i].rcx, (unsigned long long)s_bpHits[i].rdx);
                for (int k = 0; k < 12 && s_bpHits[i].ret[k]; k++) off += sprintf_s(reply + off, replyLen - off, " %llx", (unsigned long long)s_bpHits[i].ret[k]);
            }
            return;
        }
        if (strncmp(cmd, "taskfind", 8) == 0)
        {
            // taskfind <sid hex>: walk the task manager tables (module -> group -> node) for a node whose +0x28 is sid
            unsigned long long want = 0;
            if (sscanf_s(cmd + 8, "%llx", &want) != 1) { strcpy_s(reply, replyLen, "err usage: taskfind <sid>"); return; }
            uint64_t a = 0, b = 0, node = 0;
            int off = sprintf_s(reply, replyLen, "taskfind %llx", want), seen = 0;
            if (FindTaskNode(want, &a, &b, &node, &seen))
                off += sprintf_s(reply + off, replyLen - off, " a=%llx b=%llx node=%llx", (unsigned long long)a, (unsigned long long)b, (unsigned long long)node);
            off += sprintf_s(reply + off, replyLen - off, " (nodes seen %d)", seen);
            if (strstr(cmd, " list"))   // taskfind <sid> list: names of the tasks in the same group
                for (uint32_t i = 0; i < s_taskGroupN && (size_t)off + 80 < replyLen; i++)
                {
                    uint64_t np = 0; char nm[64]{};
                    if (SafeRead(s_taskGroupNodes[i], &np, 8) && SafeRead(np, nm, 63)) off += sprintf_s(reply + off, replyLen - off, "\n%s", nm);
                }
            return;
        }
        if (strncmp(cmd, "world", 5) == 0)
        {
            // world [on|off] [host|companion]: shared-world (enemy) sync status / switches (role switch is for tests)
            if (strstr(cmd, " on")) s_enemySync = true;
            if (strstr(cmd, " off")) s_enemySync = false;
            if (strstr(cmd, " host")) s_roleCompanion = false;
            if (strstr(cmd, " companion")) s_roleCompanion = true;
            if (strstr(cmd, " nofollow")) s_followHost = false; else if (strstr(cmd, " follow")) s_followHost = true;
            if (strstr(cmd, " nodeath")) s_sharedDeath = false; else if (strstr(cmd, " death")) s_sharedDeath = true;
            int npcs; { std::lock_guard<std::mutex> g(s_npcLock); npcs = s_npcCount; }
            int o2 = sprintf_s(reply, replyLen, "companion=%s rules death=%d follow=%d deathRestarts=%llu taskJumps=%llu note='%s'\n", s_companionName, (int)s_sharedDeath.load(), (int)s_followHost.load(), (unsigned long long)s_deathRestarts.load(), (unsigned long long)s_taskJumps.load(), s_rulesNote);
            sprintf_s(reply + o2, replyLen - o2, "world sync=%d role=%s npcs=%d enemyPkts sent=%llu recv=%llu reports sent=%llu recv=%llu kills=%llu heals=%llu moves=%llu",
                (int)s_enemySync.load(), s_roleCompanion ? "companion" : "host", npcs, (unsigned long long)s_enemyPktSent.load(), (unsigned long long)s_enemyPktRecv.load(),
                (unsigned long long)s_reportsSent.load(), (unsigned long long)s_reportsRecv.load(), (unsigned long long)s_enemyKills.load(),
                (unsigned long long)s_enemyHeals.load(), (unsigned long long)s_enemyMoves.load());
            return;
        }
        if (strncmp(cmd, "npcs", 4) == 0)
        {
            // npcs: NPC census (slot scan off the game thread, names on the game thread)
            static uint64_t slots[128]; static int n = 0;
            ULONGLONG t0 = GetTickCount64();
            n = ScanNpcSlots(slots, 128);
            int off = sprintf_s(reply, replyLen, "npcs %d in %llums", n, GetTickCount64() - t0);
            static char names[128][48];
            for (auto& nm : names) nm[0] = 0;
            // Names need the game thread: hand off a job that reads them into names[].
            s_censusSlots = slots; s_censusN = n; s_censusNames = names;
            char tmp[64];
            RunOnGameThread("npcsnames", tmp, sizeof(tmp));
            for (int i = 0; i < n && (size_t)off + 120 < replyLen; i++)
            {
                uint64_t o = SlotObj(slots[i]); float v[3]{};
                if (o) SafeRead(o + kPosOffset, v, sizeof(v));
                off += sprintf_s(reply + off, replyLen - off, "\n%llx obj=%llx %-24s %.2f %.2f %.2f", (unsigned long long)slots[i], (unsigned long long)o, names[i], v[0], v[1], v[2]);
            }
            return;
        }
        if (strncmp(cmd, "gt:npcsnames", 12) == 0)
        {
            for (int i = 0; i < s_censusN; i++)
            {
                const char* nm = NpcName(SlotObj(s_censusSlots[i]));
                strncpy_s(s_censusNames[i], 48, nm ? nm : "?", _TRUNCATE);
            }
            strcpy_s(reply, replyLen, "ok");
            return;
        }
        if (strncmp(cmd, "dem", 3) == 0)
        {
            if (!RunOnGameThread(cmd, reply, replyLen)) strcpy_s(reply, replyLen, "err game thread did not run the job");
            return;
        }
        if (strncmp(cmd, "gt:dem", 6) == 0)
        {
            // dem [idx|off]: force the companion's demeanor (0..5) through the SetDemeanor hook, or release it
            uint64_t e = EllieAddr(), ctl = CompanionDemeanorCtl(e);
            if (!ctl) { strcpy_s(reply, replyLen, "err no companion/controller"); return; }
            int idx = -1;
            if (strstr(cmd + 6, "off")) s_demeanorOverride = -1;
            else if (sscanf_s(cmd + 6, "%d", &idx) == 1 && idx >= 0 && idx < 6) { s_companionCtl = ctl; s_demeanorOverride = idx; SetCompanionDemeanor(ctl, idx); }
            uint32_t d[4]{}; uint8_t lk = 0;
            SafeRead(ctl + 0x78, d, sizeof(d)); SafeRead(ctl + 0x8e, &lk, 1);
            sprintf_s(reply, replyLen, "dem ctl=%llx +78=%u +7c=%u +80=%u +84=%u lock(8e)=%u override=%d rewrites=%llu hooked=%d", (unsigned long long)ctl, d[0], d[1], d[2], d[3], lk,
                s_demeanorOverride.load(), (unsigned long long)s_demeanorRewrites.load(), s_setDemeanorTramp != 0);
            return;
        }
        if (strncmp(cmd, "gt:native?", 10) == 0)
        {
            // native? <name> [name...]: which DC script natives exist (lookup only, nothing is called)
            int off = sprintf_s(reply, replyLen, "natives:");
            const char* p = cmd + 10;
            char name[64];
            int n = 0;
            while (sscanf_s(p, "%63s%n", name, (unsigned)sizeof(name), &n) == 1 && (size_t)off + 100 < replyLen)
            {
                p += n;
                uintptr_t e0 = ScriptManager_LookupClass ? ScriptManager_LookupClass(SID(name), 0) : 0;
                uintptr_t e1 = ScriptManager_LookupClass ? ScriptManager_LookupClass(SID(name), 1) : 0;
                if (e0 || e1) off += sprintf_s(reply + off, replyLen - off, "\n%s e0=%llx e1=%llx", name, (unsigned long long)e0, (unsigned long long)e1);
            }
            return;
        }
        if (strncmp(cmd, "becomeellie", 11) == 0)
        {
            // Pauses (dev menu), loads Ellie-player packages, respawns the player as Ellie, unpauses.
            if (s_seqState != 0) { strcpy_s(reply, replyLen, "busy"); return; }
            StartBecomeEllie();
            strcpy_s(reply, replyLen, "pausing, loading ellie packages, respawn, unpause (~10 s)");
            return;
        }
        if (strncmp(cmd, "become2", 7) == 0 || strncmp(cmd, "p2", 2) == 0)
        {
            // become2 [look]: respawn the player but keep the old one alive (second-player experiment). p2: status
            if (cmd[0] == 'b')
            {
                char look[64]{};
                sscanf_s(cmd + 7, "%63s", look, (unsigned)sizeof(look));
                if (strcmp(look, "idx1") == 0) look[0] = 0;   // become2 idx1: player-index experiment (no look)
                for (char* c = look; *c; c++) if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') { strcpy_s(reply, replyLen, "err bad look id"); return; }
                { std::lock_guard<std::mutex> g(s_pendingLock); strcpy_s(s_pendingLook, look); }
                s_spawnAsPlayer1 = strstr(cmd, "idx1") != nullptr;
                s_keepOldPlayer = true; s_pendingRespawn = true; s_autoJoel2Done = true;
            }
            uint64_t p2 = s_secondPlayer, vt = 0; float v[3]{};
            bool ok = p2 && SafeRead(p2, &vt, 8) && SafeRead(p2 + kPosOffset, v, sizeof(v));
            sprintf_s(reply, replyLen, "p2=%llx ok=%d vt=%llx pos=%.2f %.2f %.2f player=%llx last: %s", (unsigned long long)p2, (int)ok,
                (unsigned long long)(vt ? vt - (uint64_t)GetModuleHandleW(nullptr) : 0), v[0], v[1], v[2], (unsigned long long)PlayerPtrAddr, s_lastNativeResult);
            return;
        }
        if (strncmp(cmd, "become", 6) == 0)
        {
            // become <lookid> | become default | become  (status). Respawns the player on the next frame.
            char look[64]{};
            if (sscanf_s(cmd + 6, "%63s", look, (unsigned)sizeof(look)) == 1)
            {
                for (char* c = look; *c; c++) if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') { strcpy_s(reply, replyLen, "err bad look id"); return; }
                { std::lock_guard<std::mutex> g(s_pendingLock); strcpy_s(s_pendingLook, strcmp(look, "default") == 0 ? "" : look); }
                s_pendingRespawn = true;
                strcpy_s(reply, replyLen, "queued");
                return;
            }
            sprintf_s(reply, replyLen, "last: %s override=%d actorsRequested=%d loadIdx=%d", s_lastNativeResult, (int)OverrideLookID, s_actorsLoaded, s_actorLoadIdx.load());
            return;
        }
        if (strncmp(cmd, "gate", 4) == 0)
        {
            // gate <rva> <argIdx 0|1> <ret> <on 0|1>  |  gates
            unsigned long long rva = 0, ret = 0; int argIdx = 0, on = 0;
            if (cmd[4] == ' ')
            {
                if (sscanf_s(cmd + 4, "%llx %d %llx %d", &rva, &argIdx, &ret, &on) != 4 || (argIdx != 0 && argIdx != 1))
                { strcpy_s(reply, replyLen, "err usage: gate <rva> <0|1> <ret> <0|1>"); return; }
                if (GateSet(rva, argIdx, ret, on != 0) < 0) { strcpy_s(reply, replyLen, "err gate install failed"); return; }
            }
            int off = sprintf_s(reply, replyLen, "gates ellie=%llx", (unsigned long long)s_ellieCached.load());
            for (int i = 0; i < 8; i++)
                if (s_gates[i].rva)
                    off += sprintf_s(reply + off, replyLen - off, "\n[%d] rva=%llx arg=%d ret=%llx on=%d skipped=%llu", i, (unsigned long long)s_gates[i].rva,
                        s_gates[i].argIdx, (unsigned long long)s_gates[i].ret, (int)s_gates[i].on.load(), (unsigned long long)s_gates[i].skipped.load());
            return;
        }
        if (strncmp(cmd, "rec", 3) == 0 || strncmp(cmd, "play", 4) == 0)
        {
            // rec start | rec stop | rec save <name> | play <name> [loop] | play stop   (files: coop-<name>.track in the game folder)
            char verb[16]{}, name[48]{}, extra[16]{};
            sscanf_s(cmd, "%*s %15s %47s %15s", verb, (unsigned)sizeof(verb), name, (unsigned)sizeof(name), extra, (unsigned)sizeof(extra));
            bool isPlay = cmd[0] == 'p';
            auto validName = [](const char* n) { if (!*n) return false; for (; *n; n++) if (!isalnum((unsigned char)*n) && *n != '-' && *n != '_') return false; return true; };
            char path[80];
            if (isPlay && strcmp(verb, "stop") == 0) s_recMode = 0;
            else if (isPlay)
            {
                // play <name> [loop]: name is in `verb`, loop flag in `name`
                if (!validName(verb)) { strcpy_s(reply, replyLen, "err bad name"); return; }
                sprintf_s(path, "coop-%s.track", verb);
                if (!TrackLoad(path)) { strcpy_s(reply, replyLen, "err cannot load track"); return; }
                s_playLoop = strcmp(name, "loop") == 0; s_playIdx = 0; s_recT0 = GetTickCount64(); s_recMode = 2;
            }
            else if (strcmp(verb, "start") == 0) { std::lock_guard<std::mutex> g(s_recLock); s_rec.clear(); s_recT0 = GetTickCount64(); s_recMode = 1; }
            else if (strcmp(verb, "stop") == 0) s_recMode = 0;
            else if (strcmp(verb, "save") == 0)
            {
                if (!validName(name)) { strcpy_s(reply, replyLen, "err bad name"); return; }
                sprintf_s(path, "coop-%s.track", name);
                if (!TrackSave(path)) { strcpy_s(reply, replyLen, "err save failed"); return; }
            }
            size_t n; { std::lock_guard<std::mutex> g(s_recLock); n = s_rec.size(); }
            sprintf_s(reply, replyLen, "track mode=%d samples=%zu idx=%zu loop=%d", s_recMode.load(), n, s_playIdx, (int)s_playLoop);
            return;
        }
        if (strncmp(cmd, "puppet", 6) == 0)
        {
            // puppet <0 teleport|1 move-to> | puppet
            int m = -1;
            if (sscanf_s(cmd + 6, "%d", &m) == 1 && (m == 0 || m == 1)) s_puppetMode = m;
            if (strstr(cmd, "crouch on")) s_syncCrouch = true; else if (strstr(cmd, "crouch off")) s_syncCrouch = false;
            sprintf_s(reply, replyLen, "puppet mode=%d moveCmds=%llu teleports=%llu remoteSpeed=%.2f demeanorCmds=%llu crouchApplied=%d", s_puppetMode.load(), (unsigned long long)s_moveCmds.load(), (unsigned long long)s_teleports.load(), s_remoteSpeed, (unsigned long long)s_demeanorCmds.load(), s_appliedCrouch);
            return;
        }
        if (strncmp(cmd, "net", 3) == 0)
        {
            // net start <ip> <port> | net stop | net offset <dx> <dy> <dz> | net
            const char* a = cmd + 3; while (*a == ' ') a++;
            if (strncmp(a, "start", 5) == 0)
            {
                // net start <ip> <port> [localport]: localport differs only when both ends share one machine (tests)
                char ip[64]{}; unsigned port = 0, lport = 0;
                int got = sscanf_s(a + 5, "%63s %u %u", ip, (unsigned)sizeof(ip), &port, &lport);
                bool portsOk = got >= 2 && port >= 1024 && port <= 65535 && (got < 3 || (lport >= 1024 && lport <= 65535));
                if (!portsOk || !PeerStart(ip, (uint16_t)port, (uint16_t)(got == 3 ? lport : 0)))
                { strcpy_s(reply, replyLen, "err usage: net start <ipv4> <port 1024-65535> [localport] (or bind failed)"); return; }
            }
            else if (strncmp(a, "stop", 4) == 0) PeerStop();
            else if (strncmp(a, "offset", 6) == 0) sscanf_s(a + 6, "%f %f %f", &s_applyOffset[0], &s_applyOffset[1], &s_applyOffset[2]);
            StatePacket r; ULONGLONG age;
            { std::lock_guard<std::mutex> g(s_remoteLock); r = s_remote; age = s_remoteAt ? GetTickCount64() - s_remoteAt : 0; }
            char ipbuf[32]{}; inet_ntop(AF_INET, &s_peerAddr.sin_addr, ipbuf, sizeof(ipbuf));
            sprintf_s(reply, replyLen, "net on=%d peer=%s:%u sent=%llu recv=%llu rejected=%llu remote=%.2f %.2f %.2f age=%llums companion=%llx",
                (int)s_peerOn.load(), ipbuf, ntohs(s_peerAddr.sin_port), (unsigned long long)s_sent.load(), (unsigned long long)s_recv.load(),
                (unsigned long long)s_rejected.load(), r.pos[0], r.pos[1], r.pos[2], age, (unsigned long long)EllieAddr());
            return;
        }
        if (strncmp(cmd, "ellie", 5) == 0)
        {
            // ellie find | ellie | ellie force <dx> <dy> <dz> | ellie release
            const char* a = cmd + 5; while (*a == ' ') a++;
            if (strncmp(a, "find", 4) == 0) s_ellieSlot = FindEllieSlot();
            else if (strncmp(a, "pairs", 5) == 0)
            {
                static PairScan ps; memset(&ps, 0, sizeof(ps));
                ps.vt = (uint64_t)GetModuleHandleW(nullptr) + kEllieVtRva;
                ForEachPlayerHeapChunk(PairScanChunk, &ps);
                int off = sprintf_s(reply, replyLen, "pairs %d", ps.n);
                for (int i = 0; i < ps.n && i < 32 && (size_t)off + 160 < replyLen; i++)
                {
                    uint64_t rec[4]{}; float v[3]{}; uint32_t pid = 0;
                    SafeRead(ps.slots[i] - 0x40, rec, sizeof(rec));
                    SafeRead(ps.targets[i] + kPosOffset, v, sizeof(v));
                    SafeRead(ps.targets[i] + 0x98, &pid, 4);
                    off += sprintf_s(reply + off, replyLen - off, "\nslot=%llx target=%llx id=%x pos=%.2f %.2f %.2f rec[0]=%llx rec[1]=%llx",
                        (unsigned long long)ps.slots[i], (unsigned long long)ps.targets[i], pid, v[0], v[1], v[2],
                        (unsigned long long)rec[0], (unsigned long long)rec[1]);
                }
                return;
            }
            else if (strncmp(a, "force", 5) == 0)
            {
                if (sscanf_s(a + 5, "%f %f %f", &s_ellieOffset[0], &s_ellieOffset[1], &s_ellieOffset[2]) != 3) { strcpy_s(reply, replyLen, "err usage: ellie force dx dy dz"); return; }
                s_ellieForce = true;
            }
            else if (strncmp(a, "release", 7) == 0) s_ellieForce = false;
            uint64_t e = EllieAddr(); float v[3]{}, id = 0;
            uint32_t pid = 0;
            if (e) { SafeRead(e + kPosOffset, v, sizeof(v)); SafeRead(e + 0x98, &pid, 4); }
            (void)id;
            sprintf_s(reply, replyLen, "ellie slot=%llx addr=%llx id=%x pos=%.2f %.2f %.2f force=%d", (unsigned long long)s_ellieSlot.load(),
                (unsigned long long)e, pid, v[0], v[1], v[2], (int)s_ellieForce.load());
            return;
        }
        if (strncmp(cmd, "writef", 6) == 0)
        {
            // writef <hexaddr> <f0> [f1 ...]: write consecutive floats (WriteProcessMemory, fails safely)
            const char* p = cmd + 6; char* end;
            unsigned long long a = strtoull(p, &end, 16);
            if (end == p || a < 0x10000) { strcpy_s(reply, replyLen, "err usage: writef <addr> <floats>"); return; }
            float vals[16]; int n = 0;
            for (p = end; n < 16;) { float f = strtof(p, &end); if (end == p) break; vals[n++] = f; p = end; }
            SIZE_T wrote = 0;
            BOOL ok = n && WriteProcessMemory(GetCurrentProcess(), (LPVOID)a, vals, n * sizeof(float), &wrote);
            sprintf_s(reply, replyLen, ok ? "ok %d" : "err write failed", n);
            return;
        }
        if (strncmp(cmd, "refs", 4) == 0)
        {
            // refs <hexaddr>: 8-byte-aligned slots in the actor heap that hold exactly this pointer
            unsigned long long a = 0;
            if (sscanf_s(cmd + 4, "%llx", &a) != 1) { strcpy_s(reply, replyLen, "err usage: refs <addr>"); return; }
            struct R { uint64_t v; uint64_t out[200]; int n; } r{ a, {}, 0 };
            size_t scanned = ForEachPlayerHeapChunk([](uint64_t base, const uint8_t* d, size_t n, void* ctx) {
                auto r = (R*)ctx;
                for (size_t i = 0; i + 8 <= n; i += 8)
                    if (*(const uint64_t*)(d + i) == r->v) { if (r->n < 200) r->out[r->n] = base + i; r->n++; }
            }, &r);
            int off = sprintf_s(reply, replyLen, "refs %d scanned=%lluMB", r.n, (unsigned long long)(scanned >> 20));
            for (int i = 0; i < r.n && i < 200 && (size_t)off + 24 < replyLen; i++)
                off += sprintf_s(reply + off, replyLen - off, "\n%llx", (unsigned long long)r.out[i]);
            return;
        }
        if (strncmp(cmd, "backfind", 8) == 0)
        {
            // backfind <hexaddr> <maxback> <radius>: walk back from addr for an object start (exe vtable)
            // whose float3 at +0x1b0 is within radius of the player.
            unsigned long long a = 0; unsigned maxBack = 0; float radius = 0, me[3];
            if (sscanf_s(cmd + 8, "%llx %x %f", &a, &maxBack, &radius) != 3 || !ReadPlayerPos(me)) { strcpy_s(reply, replyLen, "err usage: backfind <addr> <hexmaxback> <radius>"); return; }
            uint64_t lo = (uint64_t)GetModuleHandleW(nullptr);
            auto nt = (IMAGE_NT_HEADERS*)((uint8_t*)lo + ((IMAGE_DOS_HEADER*)lo)->e_lfanew);
            uint64_t hi = lo + nt->OptionalHeader.SizeOfImage;
            int off = sprintf_s(reply, replyLen, "backfind %llx", a);
            for (uint64_t d = 0; d <= maxBack && (size_t)off + 100 < replyLen; d += 16)
            {
                uint64_t o = (a & ~15ull) - d, vt = 0; float v[3];
                if (!SafeRead(o, &vt, 8) || vt < lo || vt >= hi) continue;
                if (!SafeRead(o + 0x1b0, v, sizeof(v))) continue;
                float dx = v[0] - me[0], dy = v[1] - me[1], dz = v[2] - me[2];
                if (dx * dx + dy * dy + dz * dz > radius * radius) continue;
                off += sprintf_s(reply + off, replyLen - off, "\n-%llx %llx vt=%llx %.2f %.2f %.2f", (unsigned long long)d, (unsigned long long)o, (unsigned long long)(vt - lo), v[0], v[1], v[2]);
            }
            return;
        }
        if (strncmp(cmd, "vtfunc", 6) == 0)
        {
            // vtfunc <funcrva> [funcrva...]: actor-heap objects whose vtable contains one of these functions
            static uint64_t funcs[32]; int nf = 0;
            uint64_t lo = (uint64_t)GetModuleHandleW(nullptr);
            const char* p = cmd + 6; char* end;
            for (;;) { unsigned long long r = strtoull(p, &end, 16); if (end == p || nf >= 32) break; funcs[nf++] = lo + r; p = end; }
            if (!nf) { strcpy_s(reply, replyLen, "err usage: vtfunc <rva>..."); return; }
            auto nt = (IMAGE_NT_HEADERS*)((uint8_t*)lo + ((IMAGE_DOS_HEADER*)lo)->e_lfanew);
            static VtContains s; static uint64_t objs[256], vts[256];
            memset(&s, 0, sizeof(s));
            s.lo = lo; s.hi = lo + nt->OptionalHeader.SizeOfImage; s.funcs = funcs; s.nFuncs = nf;
            s.out = objs; s.outVt = vts; s.maxOut = 256;
            ULONGLONG t0 = GetTickCount64();
            size_t scanned = ForEachPlayerHeapChunk(VtContainsChunk, &s);
            int off = sprintf_s(reply, replyLen, "vtfunc hits=%d distinctVt=%d scanned=%lluMB %llums", s.count, s.nSeen,
                (unsigned long long)(scanned >> 20), GetTickCount64() - t0);
            for (int i = 0; i < s.count && i < 256 && (size_t)off + 80 < replyLen; i++)
            {
                float v[3]{};
                SafeRead(objs[i] + 0x1b0, v, sizeof(v));
                off += sprintf_s(reply + off, replyLen - off, "\n%llx vt=%llx %.2f %.2f %.2f", (unsigned long long)objs[i], (unsigned long long)vts[i], v[0], v[1], v[2]);
            }
            return;
        }
        if (strncmp(cmd, "findnear", 8) == 0)
        {
            // findnear <radius>: actor-heap objects (vtable in the exe, float3 at +0x1b0) within radius of the player.
            // findnear <radius> [x y z]: around the player, or around a given point
            float radius = 0, at[3]{};
            int got = sscanf_s(cmd + 8, "%f %f %f %f", &radius, &at[0], &at[1], &at[2]);
            NearScan s{};
            if (got == 4) memcpy(s.me, at, sizeof(at));
            if (radius <= 0 || (got != 4 && !ReadPlayerPos(s.me))) { strcpy_s(reply, replyLen, "err need radius and player"); return; }
            auto exe = (uint8_t*)GetModuleHandleW(nullptr);
            auto nt = (IMAGE_NT_HEADERS*)(exe + ((IMAGE_DOS_HEADER*)exe)->e_lfanew);
            static uint64_t objs[400], vts[400];
            s.r2 = radius * radius; s.lo = (uint64_t)exe; s.hi = s.lo + nt->OptionalHeader.SizeOfImage;
            s.out = objs; s.vts = vts; s.maxOut = 400;
            ULONGLONG t0 = GetTickCount64();
            size_t scanned = ForEachPlayerHeapChunk(NearScanChunk, &s);
            int off = sprintf_s(reply, replyLen, "findnear me=%.2f,%.2f,%.2f player=%llx hits=%d scanned=%lluMB %llums", s.me[0], s.me[1], s.me[2],
                (unsigned long long)PlayerPtrAddr, s.count, (unsigned long long)(scanned >> 20), GetTickCount64() - t0);
            for (int i = 0; i < s.count && i < 400 && (size_t)off + 80 < replyLen; i++)
            {
                float v[3]{};
                SafeRead(objs[i] + 0x1b0, v, sizeof(v));
                off += sprintf_s(reply + off, replyLen - off, "\n%llx vt=%llx %.2f %.2f %.2f", (unsigned long long)objs[i], (unsigned long long)vts[i], v[0], v[1], v[2]);
            }
            return;
        }        if (strncmp(cmd, "readf", 5) == 0 || strncmp(cmd, "readq", 5) == 0)
        {
            // readf|readq <hexaddr> <count>: dump floats or qwords
            unsigned long long a = 0; int count = 0;
            if (sscanf_s(cmd + 5, "%llx %d", &a, &count) != 2 || count <= 0 || count > 256) { strcpy_s(reply, replyLen, "err usage: readf <hexaddr> <count>"); return; }
            bool q = cmd[4] == 'q';
            int off = 0;
            for (int i = 0; i < count && (size_t)off + 40 < replyLen; i++)
            {
                uint64_t v = 0;
                if (!SafeRead(a + (uint64_t)i * (q ? 8 : 4), &v, q ? 8 : 4)) { off += sprintf_s(reply + off, replyLen - off, "?? "); continue; }
                if (q) off += sprintf_s(reply + off, replyLen - off, "+%x:%llx\n", i * 8, (unsigned long long)v);
                else { float f; memcpy(&f, &v, 4); off += sprintf_s(reply + off, replyLen - off, "+%x:%.3f\n", i * 4, f); }
            }
            return;
        }
        if (strncmp(cmd, "padstate", 8) == 0)
        {
            XInputState st{};
            bool inj = InjectedPad(0, &st);
            XInputState real{};
            DWORD rr = s_origGetState ? s_origGetState(0, &real) : 0xFFFF;
            sprintf_s(reply, replyLen, "inj=%d btn=%04x lx=%d ly=%d rx=%d ry=%d | real rc=%lu btn=%04x lx=%d ly=%d", (int)inj,
                st.Gamepad.wButtons, st.Gamepad.sThumbLX, st.Gamepad.sThumbLY, st.Gamepad.sThumbRX, st.Gamepad.sThumbRY,
                rr, real.Gamepad.wButtons, real.Gamepad.sThumbLX, real.Gamepad.sThumbLY);
            return;
        }
        if (strncmp(cmd, "focus", 5) == 0) { s_forceFocus = atoi(cmd + 5) != 0; strcpy_s(reply, replyLen, "ok"); return; }
        if (strncmp(cmd, "vpad1", 5) == 0) { s_virtualPad1 = atoi(cmd + 5) != 0; strcpy_s(reply, replyLen, "ok"); return; }
        if (strncmp(cmd, "vpad", 4) == 0) { s_virtualPad = atoi(cmd + 4) != 0; strcpy_s(reply, replyLen, "ok"); return; }
        if (strncmp(cmd, "pad1 ", 5) == 0)
        {
            unsigned buttons = 0; int lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0, ms = 0;
            if (sscanf_s(cmd + 4, "%x %d %d %d %d %d %d %d", &buttons, &lx, &ly, &rx, &ry, &lt, &rt, &ms) != 8 || ms < 0 || ms > 60000) { strcpy_s(reply, replyLen, "err usage: pad1 <hexbuttons> <lx> <ly> <rx> <ry> <lt> <rt> <ms>"); return; }
            auto cs = [](int v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); };
            auto cb = [](int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); };
            std::lock_guard<std::mutex> g(s_padLock);
            s_pad1 = { (uint16_t)buttons, cb(lt), cb(rt), cs(lx), cs(ly), cs(rx), cs(ry) };
            s_pad1Until = GetTickCount64() + (ULONGLONG)ms;
            strcpy_s(reply, replyLen, "ok");
            return;
        }
        if (strncmp(cmd, "pos", 3) == 0)
        {
            float p[3];
            if (ReadPlayerPos(p)) sprintf_s(reply, replyLen, "pos %.3f %.3f %.3f ptr=0x%llx", p[0], p[1], p[2], (unsigned long long)PlayerPtrAddr);
            else strcpy_s(reply, replyLen, "pos none");
            return;
        }
        if (strncmp(cmd, "pad", 3) == 0)
        {
            unsigned buttons = 0; int lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0, ms = 0;
            if (sscanf_s(cmd + 3, "%x %d %d %d %d %d %d %d", &buttons, &lx, &ly, &rx, &ry, &lt, &rt, &ms) != 8 || ms < 0 || ms > 60000)
            {
                strcpy_s(reply, replyLen, "err usage: pad <hexbuttons> <lx> <ly> <rx> <ry> <lt> <rt> <ms>");
                return;
            }
            auto clampS = [](int v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); };
            auto clampB = [](int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); };
            std::lock_guard<std::mutex> g(s_padLock);
            s_pad = { (uint16_t)buttons, clampB(lt), clampB(rt), clampS(lx), clampS(ly), clampS(rx), clampS(ry) };
            s_padUntil = GetTickCount64() + (ULONGLONG)ms;
            strcpy_s(reply, replyLen, "ok");
            return;
        }
        strcpy_s(reply, replyLen, "err unknown command");
    }

    static DWORD WINAPI ControlThread(LPVOID)
    {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return 1;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(kControlPort);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // never exposed to the network
        if (bind(s, (sockaddr*)&addr, sizeof(addr)) != 0) { closesocket(s); return 1; }
        static char buf[1024], reply[16384];
        for (;;)
        {
            sockaddr_in from{}; int fromLen = sizeof(from);
            int n = recvfrom(s, buf, sizeof(buf) - 1, 0, (sockaddr*)&from, &fromLen);
            if (n <= 0) continue;
            buf[n] = 0;
            reply[0] = 0;
            Handle(buf, reply, sizeof(reply));
            sendto(s, reply, (int)strlen(reply), 0, (sockaddr*)&from, fromLen);
        }
    }

    void Init()
    {
        if (s_started.exchange(true)) return;
        int hooks = HookXInputIat();
        LOG(L"Coop: XInput IAT entries hooked: %d\n", hooks);
        FindRawDevices();
        LOG(L"Coop: USER32 hooks (raw input, foreground): %d (kb=%p mouse=%p)\n", HookUser32Iat(), s_kbDevice, s_mouseDevice);
        CreateThread(nullptr, 0, ControlThread, nullptr, 0, nullptr);

        // [Coop] section of T1X.Coop.ini (next to the game exe): PeerIP, Port, AutoStart.
        wchar_t ini[MAX_PATH]; GetModuleFileNameW(nullptr, ini, MAX_PATH);
        if (wchar_t* slash = wcsrchr(ini, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - ini), L"T1X.Coop.ini");
        wchar_t wip[64]{};
        GetPrivateProfileStringW(L"Coop", L"PeerIP", L"", wip, 64, ini);
        UINT port = GetPrivateProfileIntW(L"Coop", L"Port", 47601, ini);
        wchar_t role[32]{};
        GetPrivateProfileStringW(L"Coop", L"Role", L"host", role, 32, ini);
        s_autoBecome = _wcsicmp(role, L"companion") == 0;
        wchar_t second[16]{};
        GetPrivateProfileStringW(L"Coop", L"SecondPlayer", L"", second, 16, ini);   // joel: both play Joel (no Ellie respawn)
        s_twoJoels = _wcsicmp(second, L"joel") == 0;
        if (s_twoJoels) s_autoBecome = false;
        s_puppetMode = GetPrivateProfileIntW(L"Coop", L"PuppetMode", 1, ini) ? 1 : 0;
        LOG(L"Coop: role %s\n", s_autoBecome ? L"companion (plays Ellie)" : L"host (plays Joel)");
        if (GetPrivateProfileIntW(L"Coop", L"AutoStart", 0, ini) && wip[0])
        {
            char ip[64]{}; WideCharToMultiByte(CP_UTF8, 0, wip, -1, ip, sizeof(ip), nullptr, nullptr);
            UINT lport = GetPrivateProfileIntW(L"Coop", L"LocalPort", 0, ini);   // only for same-machine tests
            bool ok = port >= 1024 && port <= 65535 && (lport == 0 || (lport >= 1024 && lport <= 65535)) && PeerStart(ip, (uint16_t)port, (uint16_t)lport);
            LOG(L"Coop: peer %s:%u autostart %s\n", wip, port, ok ? L"ok" : L"FAILED");
        }
        // Patch Npc::Update before any game thread runs it; toggled later without re-patching.
        LOG(L"Coop: AI gate slot %d\n", GateSet(kNpcUpdateRva, 0, 0, false));
        LOG(L"Coop: Buddy::Init hook %s\n", InstallBuddyInitHook() ? L"ok" : L"FAILED");
        LOG(L"Coop: SetDemeanor hook %s\n", InstallSetDemeanorHook() ? L"ok" : L"FAILED");
        LOG(L"Coop: split-input hooks %s\n", InstallSplitInputHooks() ? L"ok" : L"FAILED");
        LOG(L"Coop: second-camera hook %s\n", InstallSecondCameraHooks() ? L"ok" : L"FAILED");
        LOG(L"Coop: player anim-slot wrappers %s\n", PatchPlayerAnimSlots() ? L"ok" : L"FAILED");
        LOG(L"Coop: safe-point hook %s\n", InstallSafePointHook() ? L"ok" : L"FAILED");
        LOG(L"Coop: camera-request filter %s\n", InstallCameraRequestFilter() ? L"ok" : L"FAILED");
        LOG(L"Coop: gun-move camera hook %s\n", InstallGunMoveCameraHook() ? L"ok" : L"FAILED");
        LOG(L"Coop: aim ray hooks %s\n", InstallAimRayHooks() ? L"ok" : L"FAILED");
        LOG(L"Coop: shot counter %s\n", InstallShotCounter() ? L"ok" : L"FAILED");
        AddVectoredExceptionHandler(1, CrashLogVeh);   // crash stacks -> T1X.Coop.crash.txt
        s_roleCompanion = s_autoBecome;
        s_enemySync = GetPrivateProfileIntW(L"Coop", L"EnemySync", 1, ini) != 0;
        s_sharedDeath = GetPrivateProfileIntW(L"Coop", L"SharedDeath", 1, ini) != 0;
        s_followHost = GetPrivateProfileIntW(L"Coop", L"FollowHost", 1, ini) != 0;
        wchar_t wbuddy[48]{};
        GetPrivateProfileStringW(L"Coop", L"CompanionName", L"", wbuddy, 48, ini);   // e.g. tess; empty = pick by census
        WideCharToMultiByte(CP_UTF8, 0, wbuddy, -1, s_companionOverride, sizeof(s_companionOverride), nullptr, nullptr);
        if (HANDLE census = CreateThread(nullptr, 0, CensusThread, nullptr, 0, nullptr)) SetThreadPriority(census, THREAD_PRIORITY_BELOW_NORMAL);
        HANDLE watch = CreateThread(nullptr, 0, CompanionWatchThread, nullptr, 0, nullptr);
        if (watch) SetThreadPriority(watch, THREAD_PRIORITY_BELOW_NORMAL);
        LOG(L"Coop: control server on 127.0.0.1:%u\n", kControlPort);
    }
}
