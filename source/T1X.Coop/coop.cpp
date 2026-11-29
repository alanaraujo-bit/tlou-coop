#include "stdafx.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <atomic>
#include <mutex>
#include <cstring>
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

    static DWORD WINAPI HookGetState(DWORD user, XInputState* st)
    {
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
            *(WORD*)((BYTE*)caps + 4) = 0xF3FF;   // all buttons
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

    static bool ReadPlayerPos(float out[3])
    {
        if (!PlayerPtrAddr) return false;
        __try { memcpy(out, (void*)(PlayerPtrAddr + 0x1b0), sizeof(float) * 3); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    // Text protocol, one command per datagram:
    //   ping                                   -> pong
    //   pos                                    -> pos <x> <y> <z> | pos none
    //   pad <buttons> <lx> <ly> <rx> <ry> <lt> <rt> <ms>  -> ok   (buttons hex, sticks -32768..32767)
    static void Handle(const char* cmd, char* reply, size_t replyLen)
    {
        if (strncmp(cmd, "ping", 4) == 0) { strcpy_s(reply, replyLen, "pong"); return; }
        if (strncmp(cmd, "stats", 5) == 0)
        {
            sprintf_s(reply, replyLen, "getstate=%llu getcaps=%llu vpad=%d rawkb=%llu rawkb_injected=%llu", (unsigned long long)s_getStateCalls.load(),
                (unsigned long long)s_getCapsCalls.load(), (int)s_virtualPad.load(), (unsigned long long)s_rawKb.load(), (unsigned long long)s_rawKbInjected.load());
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
        char buf[512], reply[512];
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
        LOG(L"Coop: control server on 127.0.0.1:%u\n", kControlPort);
    }
}
