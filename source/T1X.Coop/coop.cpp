#include "stdafx.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <atomic>
#include <mutex>
#include <cstring>
#include <cmath>
#include "coop.hpp"
#include "code_caves.hpp"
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
    static DWORD s_packet = 1;
    static std::atomic<bool> s_started{false};

    using XInputGetCaps_t = DWORD(WINAPI*)(DWORD, DWORD, void*);
    static XInputGetCaps_t s_origGetCaps = nullptr;
    static std::atomic<uint64_t> s_getStateCalls{0}, s_getCapsCalls{0};
    // Report pad 0 as connected even without hardware. shortcut: hides a real pad 0; make it an ini option before release.
    static std::atomic<bool> s_virtualPad{true};

    static bool InjectedPad(DWORD user, XInputState* st)
    {
        s_getStateCalls++;
        if (user != 0 || !st) return false;
        std::lock_guard<std::mutex> g(s_padLock);
        if (GetTickCount64() >= s_padUntil)
        {
            if (!s_virtualPad) return false;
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

    static DWORD WINAPI HookGetState(DWORD user, XInputState* st)
    {
        if (user == 0) Tick();   // the game polls pad 0 once per frame on its main loop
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
        if (s_virtualPad && user == 0 && caps)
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
    static size_t ForEachPlayerHeapChunk(ChunkFn fn, void* ctx)
    {
        static uint8_t buf[1 << 20];
        MEMORY_BASIC_INFORMATION mbi;
        if (!PlayerPtrAddr || VirtualQuery((void*)PlayerPtrAddr, &mbi, sizeof(mbi)) != sizeof(mbi)) return 0;
        void* alloc = mbi.AllocationBase;
        size_t scanned = 0;
        for (uint8_t* p = (uint8_t*)alloc; VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.AllocationBase == alloc;
             p = (uint8_t*)mbi.BaseAddress + mbi.RegionSize)
        {
            if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & (PAGE_READWRITE | PAGE_READONLY))) continue;
            for (size_t o = 0; o < mbi.RegionSize; o += sizeof(buf))
            {
                size_t n = min(sizeof(buf), mbi.RegionSize - o);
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

    static uint64_t EllieAddr()
    {
        uint64_t slot = s_ellieSlot, a = 0, b = 0;
        if (!slot || !SafeRead(slot, &a, 8) || !SafeRead(slot + 8, &b, 8) || a != b) return 0;
        uint64_t vt = 0;
        if (!SafeRead(a, &vt, 8) || vt != (uint64_t)GetModuleHandleW(nullptr) + kEllieVtRva) return 0;
        return a;
    }

    // Scans for Ellie instances and their record slot. Returns the slot or 0. Takes ~1-3 s.
    static uint64_t FindEllieSlot()
    {
        static uint64_t inst[16]; size_t scanned;
        int n = FindInPlayerHeap((uint64_t)GetModuleHandleW(nullptr) + kEllieVtRva, inst, 16, &scanned);
        for (int i = 0; i < n && i < 16; i++)
        {
            struct R { uint64_t v; uint64_t slot; } r{ inst[i], 0 };
            ForEachPlayerHeapChunk([](uint64_t base, const uint8_t* d, size_t len, void* ctx) {
                auto r = (R*)ctx;
                for (size_t k = 0; k + 16 <= len && !r->slot; k += 8)
                    if (*(const uint64_t*)(d + k) == r->v && *(const uint64_t*)(d + k + 8) == r->v) r->slot = base + k;
            }, &r);
            if (r.slot) return r.slot;
        }
        return 0;
    }

    // ---- Peer link: exchange local player locator, apply the remote one to the companion ----
    constexpr uint64_t kRotOffset = 0x1c0;          // quaternion (x,y,z,w) following the position
    constexpr uint32_t kMagic = 0x4F434C54;         // "TLCO"
    constexpr uint16_t kVersion = 1;
    constexpr ULONGLONG kRemoteStaleMs = 500;

#pragma pack(push, 1)
    struct StatePacket { uint32_t magic; uint16_t version; uint16_t kind; uint32_t seq; float pos[3]; float rot[4]; };
#pragma pack(pop)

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

    static DWORD WINAPI PeerRecvThread(LPVOID)
    {
        StatePacket pk;
        for (;;)
        {
            SOCKET s = s_peerSock;
            if (s == INVALID_SOCKET) return 0;
            sockaddr_in from{}; int fromLen = sizeof(from);
            int n = recvfrom(s, (char*)&pk, sizeof(pk), 0, (sockaddr*)&from, &fromLen);
            if (n == SOCKET_ERROR) { if (!s_peerOn) return 0; Sleep(1); continue; }
            // Trust boundary: only the configured peer, exact size, known magic/version, sane floats.
            if (n != sizeof(pk) || from.sin_addr.s_addr != s_peerAddr.sin_addr.s_addr || pk.magic != kMagic ||
                pk.version != kVersion || !SaneLocator(pk.pos, pk.rot)) { s_rejected++; continue; }
            std::lock_guard<std::mutex> g(s_remoteLock);
            if ((int32_t)(pk.seq - s_remote.seq) > 0 || GetTickCount64() - s_remoteAt > kRemoteStaleMs)
            {
                s_remote = pk; s_remoteAt = GetTickCount64(); s_recv++;
            }
        }
    }

    static bool PeerStart(const char* ip, uint16_t port)
    {
        if (s_peerOn) return true;
        sockaddr_in peer{}; peer.sin_family = AF_INET; peer.sin_port = htons(port);
        if (inet_pton(AF_INET, ip, &peer.sin_addr) != 1) return false;
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return false;
        sockaddr_in local{}; local.sin_family = AF_INET; local.sin_port = htons(port);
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
        StatePacket pk{ kMagic, kVersion, 1, ++s_sendSeq, {}, {} };
        if (!PlayerPtrAddr || !SafeRead(PlayerPtrAddr + kPosOffset, pk.pos, sizeof(pk.pos)) ||
            !SafeRead(PlayerPtrAddr + kRotOffset, pk.rot, sizeof(pk.rot)) || !SaneLocator(pk.pos, pk.rot)) return;
        if (sendto(s_peerSock, (const char*)&pk, sizeof(pk), 0, (sockaddr*)&s_peerAddr, sizeof(s_peerAddr)) == sizeof(pk)) s_sent++;
    }

    static void ApplyRemoteToCompanion()
    {
        StatePacket r;
        {
            std::lock_guard<std::mutex> g(s_remoteLock);
            if (!s_remoteAt || GetTickCount64() - s_remoteAt > kRemoteStaleMs) return;
            r = s_remote;
        }
        uint64_t e = EllieAddr();
        if (!e) return;
        float p[3] = { r.pos[0] + s_applyOffset[0], r.pos[1] + s_applyOffset[1], r.pos[2] + s_applyOffset[2] };
        SIZE_T w;
        WriteProcessMemory(GetCurrentProcess(), (LPVOID)(e + kPosOffset), p, sizeof(p), &w);
        WriteProcessMemory(GetCurrentProcess(), (LPVOID)(e + kRotOffset), r.rot, sizeof(r.rot), &w);
    }

    // Re-finds the companion after level loads / when lost. Runs off the game thread.
    static DWORD WINAPI CompanionWatchThread(LPVOID)
    {
        for (;;)
        {
            Sleep(3000);
            if (s_peerOn && PlayerPtrAddr && !EllieAddr()) s_ellieSlot = FindEllieSlot();
        }
    }

    // Called from the game's per-frame XInput poll (game main thread).
    static void Tick()
    {
        if (s_peerOn)
        {
            PeerSendLocal();
            ApplyRemoteToCompanion();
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
        if (strncmp(cmd, "net", 3) == 0)
        {
            // net start <ip> <port> | net stop | net offset <dx> <dy> <dz> | net
            const char* a = cmd + 3; while (*a == ' ') a++;
            if (strncmp(a, "start", 5) == 0)
            {
                char ip[64]{}; unsigned port = 0;
                if (sscanf_s(a + 5, "%63s %u", ip, (unsigned)sizeof(ip), &port) != 2 || port < 1024 || port > 65535 || !PeerStart(ip, (uint16_t)port))
                { strcpy_s(reply, replyLen, "err usage: net start <ipv4> <port 1024-65535> (or bind failed)"); return; }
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
            float radius = (float)atof(cmd + 8);
            NearScan s{};
            if (radius <= 0 || !ReadPlayerPos(s.me)) { strcpy_s(reply, replyLen, "err need radius and player"); return; }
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
        if (strncmp(cmd, "vpad", 4) == 0) { s_virtualPad = atoi(cmd + 4) != 0; strcpy_s(reply, replyLen, "ok"); return; }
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
        if (GetPrivateProfileIntW(L"Coop", L"AutoStart", 0, ini) && wip[0])
        {
            char ip[64]{}; WideCharToMultiByte(CP_UTF8, 0, wip, -1, ip, sizeof(ip), nullptr, nullptr);
            bool ok = port >= 1024 && port <= 65535 && PeerStart(ip, (uint16_t)port);
            LOG(L"Coop: peer %s:%u autostart %s\n", wip, port, ok ? L"ok" : L"FAILED");
        }
        HANDLE watch = CreateThread(nullptr, 0, CompanionWatchThread, nullptr, 0, nullptr);
        if (watch) SetThreadPriority(watch, THREAD_PRIORITY_BELOW_NORMAL);
        LOG(L"Coop: control server on 127.0.0.1:%u\n", kControlPort);
    }
}
