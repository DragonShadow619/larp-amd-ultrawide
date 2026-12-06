// SPDX-License-Identifier: GPL-3.0-or-later
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <guiddef.h>
#include <intrin.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using Byte = std::uint8_t;
#include "layout.h"

struct DisplayMode {
    std::uint32_t width;
    std::uint32_t height;

    std::uint32_t ui_width() const { return height * 16 / 9; }
    bool super_ultrawide() const { return width == ui_width() * 2; }
};

DisplayMode output{3440, 1440};
char resolution[] = "3440x1440";
constexpr wchar_t bar_class[] = L"CnfUltrawideBar";
constexpr std::uint32_t camera_stub_offset = 64;
constexpr std::uint32_t aspect_stub_offset = 80;
constexpr std::size_t game_code_size = aspect_stub_offset + sizeof(float);

Byte* host = nullptr;
Byte* title_image = nullptr;
HostLayout host_layout{};
GameLayout game_layout{};
HMODULE self = nullptr;
using LoadImage = decltype(&LoadLibraryExW);
using GetRawInput = decltype(&GetRawInputData);
LoadImage load_image = nullptr;
GetRawInput get_raw_input = nullptr;
std::atomic<HWND> game_window{nullptr};
bool fullscreen_menu();
enum class InputDevice : Byte { controller, mouse };
std::atomic<InputDevice> last_device{InputDevice::controller};

struct ControllerSample {
    std::uint32_t buttons;
    std::array<float, 6> axes;
};
static_assert(sizeof(ControllerSample) == 28);
using ControllerReader = void (*)(void*, std::size_t, std::uint32_t, std::uint32_t, const ControllerSample*);
ControllerReader read_controller = nullptr;
const std::vector<Byte> controller_prologue{0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0xe8, 0x00, 0x00, 0x00};

struct Patch {
    std::uint32_t rva;
    std::vector<Byte> before;
    std::vector<Byte> after;
};

template<class T>
void append(std::vector<Byte>& dest, T value) {
    const auto* bytes = reinterpret_cast<const Byte*>(&value);
    dest.insert(dest.end(), bytes, bytes + sizeof(value));
}

std::int32_t displacement(std::uint32_t target, std::uint32_t next) {
    return static_cast<std::int32_t>(target) - static_cast<std::int32_t>(next);
}

std::vector<Byte> relative(std::uint32_t target, std::uint32_t next) {
    std::vector<Byte> bytes;
    append(bytes, displacement(target, next));
    return bytes;
}

std::vector<Byte> absolute_jump(std::uintptr_t destination) {
    std::vector<Byte> jump{0x48, 0xb8}; // mov rax, destination; jmp rax
    append(jump, destination);
    jump.insert(jump.end(), {0xff, 0xe0});
    return jump;
}

void set_map_mouse_active(bool active) {
    InterlockedExchange8(reinterpret_cast<volatile char*>(host + host_layout.mouse_active), active);
}

UINT WINAPI track_mouse(HRAWINPUT input, UINT command, LPVOID data, PUINT size, UINT header_size) {
    const UINT read = get_raw_input(input, command, data, size, header_size);
    if (command != RID_INPUT || !data || read == UINT(-1) || read < sizeof(RAWINPUT)) return read;
    const auto& packet = *static_cast<const RAWINPUT*>(data);
    if (packet.header.dwType != RIM_TYPEMOUSE || GET_RAWINPUT_CODE_WPARAM(packet.header.wParam) != RIM_INPUT) return read;
    const auto& mouse = packet.data.mouse;
    constexpr USHORT actions = RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_DOWN |
        RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL;
    if (mouse.lLastX != 0 || mouse.lLastY != 0 || (mouse.usButtonFlags & actions)) {
        last_device.store(InputDevice::mouse, std::memory_order_relaxed);
    }
    return read;
}

void track_controller(void* packets, std::size_t slot, std::uint32_t packet, std::uint32_t down,
                      const ControllerSample* current) {
    // Both SDL and XInput reach this reader before CNF merges virtual buttons from the mouse and keyboard.
    thread_local std::array<ControllerSample, 4> previous{};
    if (slot < previous.size()) {
        auto& last = previous[slot];
        bool used = (current->buttons & ~last.buttons) != 0;
        last.buttons = current->buttons;
        for (std::size_t i = 0; i < current->axes.size(); ++i) {
            const float axis = current->axes[i];
            if (std::fabs(axis) < 0.25f) {
                last.axes[i] = 0.0f;
            } else if (std::fabs(axis - last.axes[i]) >= 0.1f) {
                used = true;
                last.axes[i] = axis;
            }
        }
        if (used && last_device.exchange(InputDevice::controller, std::memory_order_relaxed) == InputDevice::mouse) {
            set_map_mouse_active(false);
        }
    }
    read_controller(packets, slot, packet, down, current);
}

bool prepare_controller_reader() {
    if (std::memcmp(host + host_layout.controller, controller_prologue.data(), controller_prologue.size()) != 0) return false;
    auto code = controller_prologue;
    const auto resume = absolute_jump(reinterpret_cast<std::uintptr_t>(host + host_layout.controller + code.size()));
    code.insert(code.end(), resume.begin(), resume.end());
    const auto thunk = VirtualAlloc(nullptr, code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!thunk) return false;
    std::memcpy(thunk, code.data(), code.size());
    DWORD old_protection;
    if (!VirtualProtect(thunk, code.size(), PAGE_EXECUTE_READ, &old_protection)) {
        VirtualFree(thunk, 0, MEM_RELEASE);
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), thunk, code.size());
    read_controller = reinterpret_cast<ControllerReader>(thunk);
    return true;
}

bool write_memory(void* target, const void* bytes, std::size_t length) {
    DWORD old_protection;
    if (!VirtualProtect(target, length, PAGE_EXECUTE_READWRITE, &old_protection)) return false;
    std::memcpy(target, bytes, length);
    DWORD ignored;
    const bool restored = VirtualProtect(target, length, old_protection, &ignored) != FALSE;
    FlushInstructionCache(GetCurrentProcess(), target, length);
    return restored;
}

bool validate_patches(const MappedImage& image, const std::vector<Patch>& patches) {
    for (const Patch& patch : patches) {
        if (patch.before.size() != patch.after.size() ||
            patch.rva >= image.header->OptionalHeader.SizeOfImage ||
            patch.before.size() > image.header->OptionalHeader.SizeOfImage - patch.rva ||
            std::memcmp(image.base + patch.rva, patch.before.data(), patch.before.size()) != 0) {
            std::fprintf(stderr, "cnf-ultrawide: unexpected bytes at RVA %08x\n", patch.rva);
            return false;
        }
    }
    return true;
}

bool apply_patches(Byte* image, const std::vector<Patch>& patches) {
    for (const Patch& patch : patches) {
        if (!write_memory(image + patch.rva, patch.after.data(), patch.after.size())) {
            std::fprintf(stderr, "cnf-ultrawide: could not write RVA %08x\n", patch.rva);
            return false;
        }
    }
    return true;
}

bool select_output_mode() {
    char aspect[sizeof("32:9")]{};
    const DWORD aspect_length = GetEnvironmentVariableA("CNF_ULTRAWIDE_ASPECT_RATIO", aspect, sizeof(aspect));
    const bool double_width = aspect_length == 4 && std::strcmp(aspect, "32:9") == 0;
    if (aspect_length != 0 && !double_width && (aspect_length != 4 || std::strcmp(aspect, "21:9") != 0)) {
        std::fputs("cnf-ultrawide: unsupported aspect ratio\n", stderr);
        return false;
    }

    char base[sizeof(resolution)]{};
    const DWORD length = GetEnvironmentVariableA("CNF_ULTRAWIDE_BASE_RESOLUTION", base, sizeof(base));
    const char* configured_base = length == 0 ? "default" : base;
    if (length < sizeof(base)) {
        constexpr struct {
            const char* base;
            DisplayMode mode;
        } modes[]{
            {"default", {3440, 1440}},
            {"3840x2160", {5120, 2160}},
            {"2560x1440", {3440, 1440}},
            {"1920x1080", {2560, 1080}},
            {"1664x936", {2240, 936}},
            {"1280x720", {1720, 720}},
        };
        for (const auto& entry : modes) {
            if (std::strcmp(configured_base, entry.base) != 0) continue;
            output = entry.mode;
            if (double_width) output.width = output.ui_width() * 2;
            std::snprintf(resolution, sizeof(resolution), "%ux%u", output.width, output.height);
            return true;
        }
    }
    std::fputs("cnf-ultrawide: unsupported base resolution\n", stderr);
    return false;
}

Byte* allocate_game_code(const MappedImage& image) {
    // The title's existing rel32 branches can reach code within 2 GiB of its image.
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto base = reinterpret_cast<std::uintptr_t>(image.base);
    const auto granularity = system.dwAllocationGranularity;
    const auto align = [granularity](std::uintptr_t address) {
        return (address + granularity - 1) & ~(static_cast<std::uintptr_t>(granularity) - 1);
    };
    auto address = align(base + image.header->OptionalHeader.SizeOfImage);
    const auto limit = std::min(base + 0x7fff0000, reinterpret_cast<std::uintptr_t>(system.lpMaximumApplicationAddress));
    while (address < limit) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region))) break;
        if (region.State == MEM_FREE && region.RegionSize >= system.dwPageSize) {
            if (const auto block = VirtualAlloc(reinterpret_cast<void*>(address), system.dwPageSize,
                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) return static_cast<Byte*>(block);
        }
        address = align(reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize);
    }
    return nullptr;
}

std::vector<Byte> current_bytes(const MappedImage& image, std::uint32_t rva, std::size_t count) {
    return {image.base + rva, image.base + rva + count};
}

std::vector<Patch> game_patches(const MappedImage& image, Byte* code) {
    const auto settings_code = static_cast<std::uint32_t>(
        reinterpret_cast<std::uintptr_t>(code) - reinterpret_cast<std::uintptr_t>(image.base));
    const auto camera_code = settings_code + camera_stub_offset;
    const auto aspect_value = settings_code + aspect_stub_offset;
    const auto settings_copy = game_layout.settings_copy;
    // Keep the frontend on its 4K authored canvas and use the native output for the scene.
    // Settings copy and SDR mode based on gamingwithhomie/larp PR #182 (GPL-3.0-or-later).
    std::vector<Byte> copy_code{0xc5, 0xfc, 0x11, 0x86, 0x38, 0x06, 0x00, 0x00,
                                0xc6, 0x86, 0x38, 0x06, 0x00, 0x00, 0x01, 0x48, 0xb8};
    append(copy_code, (std::uint64_t{2160} << 32) | 3840);
    copy_code.insert(copy_code.end(), {0x48, 0x89, 0x86, 0x3c, 0x06, 0x00, 0x00, 0x48, 0xb8});
    append(copy_code, (std::uint64_t{output.height} << 32) | output.width);
    copy_code.insert(copy_code.end(), {0x48, 0x89, 0x86, 0x54, 0x06, 0x00, 0x00, 0xc5, 0xf8, 0x77, 0xe9});
    append(copy_code, displacement(settings_copy + 11, settings_code + static_cast<std::uint32_t>(copy_code.size()) + 4));
    std::memcpy(code, copy_code.data(), copy_code.size());
    std::vector<Byte> copy_jump{0xe9};
    append(copy_jump, displacement(settings_code, settings_copy + 5));
    copy_jump.resize(11, 0x90);

    std::vector<Byte> sdr_mode;
    append(sdr_mode, output.width);
    append(sdr_mode, output.height);
    append(sdr_mode, std::uint32_t{60});
    append(sdr_mode, std::uint32_t{1});

    // The camera uses a separate aspect table. Only redirect 3D camera calls, leaving the UI's 16:9 entry.
    std::vector<Byte> camera_stub{0xc5, 0xfa, 0x10, 0x05};
    append(camera_stub, displacement(aspect_value, camera_code + 8));
    camera_stub.push_back(0xc3);
    std::memcpy(code + camera_stub_offset, camera_stub.data(), camera_stub.size());
    const float aspect = static_cast<float>(output.width) / output.height;
    std::memcpy(code + aspect_stub_offset, &aspect, sizeof(aspect));

    std::vector<Patch> patches{
        {settings_copy, {0xc5, 0xfc, 0x11, 0x86, 0x38, 0x06, 0x00, 0x00, 0xc5, 0xf8, 0x77}, copy_jump},
        {game_layout.sdr_mode, {0x00, 0x0f, 0x00, 0x00, 0x70, 0x08, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}, sdr_mode},
        {game_layout.aspect_operand, current_bytes(image, game_layout.aspect_operand, 4),
            relative(aspect_value, game_layout.aspect_operand + 4)},
    };
    for (const auto call : game_layout.camera_calls) {
        patches.push_back({call + 1, current_bytes(image, call + 1, 4), relative(camera_code, call + 5)});
    }
    for (const auto operand : game_layout.photo_capture_aspect) {
        if (operand) {
            patches.push_back({operand, current_bytes(image, operand, 4), relative(aspect_value, operand + 4)});
        }
    }
    if (game_layout.ui_safe_area_branch) {
        // Fit the UI once, in the host compositor. Keep the title's full UI rectangle.
        patches.push_back({game_layout.ui_safe_area_branch, {0x76, 0x2c}, {0xeb, 0x2c}});
    }
    return patches;
}

void set_composite_viewport(ID3D12GraphicsCommandList* list, UINT target_width, UINT target_height,
                            ID3D12Resource* const* plane) {
    D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(target_width), static_cast<float>(target_height), 0.0f, 1.0f};
    if (target_width == output.width && target_height == output.height) {
        const auto source = (*plane)->GetDesc();
        if (source.Height > 0 && source.Width * 9 == static_cast<UINT64>(source.Height) * 16) {
            viewport.Width = static_cast<float>(output.ui_width());
            viewport.TopLeftX = (static_cast<float>(output.width) - viewport.Width) * 0.5f;
            static std::atomic_flag logged{};
            if (!logged.test_and_set(std::memory_order_relaxed)) {
                std::fprintf(stderr, "cnf-ultrawide: %llux%u UI plane fitted to %.0fx%.0f at x=%.0f\n",
                    static_cast<unsigned long long>(source.Width), source.Height,
                    viewport.Width, viewport.Height, viewport.TopLeftX);
            }
        }
    }
    list->RSSetViewports(1, &viewport);
}

void set_super_ultrawide_viewport(ID3D12GraphicsCommandList* list, D3D12_VIEWPORT* viewport,
                                 ID3D12Resource* const* plane, UINT blend) {
    viewport->MinDepth = 0.0f;
    viewport->MaxDepth = 1.0f;
    const float ui_width = viewport->Height * 16.0f / 9.0f;
    if (blend && viewport->Width > ui_width) {
        // The title presents the 16:9 UI as the blended plane. Its allocation can differ from its layout.
        const float target_width = viewport->Width;
        viewport->TopLeftX += (target_width - ui_width) * 0.5f;
        viewport->Width = ui_width;
        static std::atomic_flag logged{};
        if (!logged.test_and_set(std::memory_order_relaxed)) {
            const auto source = (*plane)->GetDesc();
            std::fprintf(stderr, "cnf-ultrawide: 32:9 overlay %llux%u fitted to %.0fx%.0f at x=%.0f in %.0fx%.0f\n",
                static_cast<unsigned long long>(source.Width), source.Height,
                viewport->Width, viewport->Height, viewport->TopLeftX, target_width, viewport->Height);
        }
    }
    list->RSSetViewports(1, viewport);
}

Patch composite_viewport_patch(const MappedImage& image) {
    auto before = current_bytes(image, host_layout.composite, 40);
    std::vector<Byte> after;
    if (output.super_ultrawide() && host_layout.composite_arguments_verified) {
        // Use CNF's initialized target viewport and the same blend flag as its pipeline.
        after = {
            0x48, 0x89, 0xf9,                                      // mov rcx, rdi
            0x48, 0x8d, 0x95, 0x98, 0x02, 0x00, 0x00,             // lea rdx, [rbp+0x298]
            0x4c, 0x8b, 0x85, 0x48, 0x03, 0x00, 0x00,             // mov r8, [rbp+0x348]
            0x44, 0x0f, 0xb6, 0x8d, 0xcf, 0x02, 0x00, 0x00,       // movzx r9d, byte ptr [rbp+0x2cf]
            0x48, 0xb8,                                            // mov rax, set_super_ultrawide_viewport
        };
        append(after, reinterpret_cast<std::uintptr_t>(set_super_ultrawide_viewport));
    } else {
        after = {
            0x48, 0x89, 0xf9,                                      // mov rcx, rdi
            0x44, 0x89, 0xf2,                                      // mov edx, r14d
            0x41, 0x89, 0xf0,                                      // mov r8d, esi
            0x4c, 0x8b, 0x8d, 0x48, 0x03, 0x00, 0x00,             // mov r9, [rbp+0x348]
            0x48, 0xb8,                                            // mov rax, set_composite_viewport
        };
        append(after, reinterpret_cast<std::uintptr_t>(set_composite_viewport));
    }
    after.insert(after.end(), {0xff, 0xd0});                    // call rax
    after.resize(before.size(), 0x90);
    return {host_layout.composite, std::move(before), std::move(after)};
}

float menu_mouse_x(float x) {
    // Invert the horizontal transform of the centered compositor viewport.
    return (x - 0.5f) * (static_cast<float>(output.width) / output.ui_width()) + 0.5f;
}

std::uint64_t normalize_menu_mouse_position(std::uint32_t packed, int client_width, int client_height, UINT message) {
    const auto mouse_x = static_cast<std::int16_t>(packed);
    const auto mouse_y = static_cast<std::int16_t>(packed >> 16);
    // Keep menu mouse input working for devices that only provide ordinary window messages.
    if (message == WM_MOUSEMOVE) {
        thread_local std::uint32_t previous = packed;
        if (packed != previous) last_device.store(InputDevice::mouse, std::memory_order_relaxed);
        previous = packed;
    } else if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN ||
               message == WM_XBUTTONDOWN || message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
        last_device.store(InputDevice::mouse, std::memory_order_relaxed);
    }
    float x = static_cast<float>(mouse_x) / client_width;
    const float y = static_cast<float>(mouse_y) / client_height;
    if (fullscreen_menu()) x = menu_mouse_x(x);
    const float coordinates[]{y, x};
    std::uint64_t result;
    std::memcpy(&result, coordinates, sizeof(result));
    return result;
}

Patch menu_mouse_position_patch() {
    // Replace the normalization of a Win32 mouse position. Leave CNF's
    // clipping and the rest of the game's click/drag handling in place.
    std::vector<Byte> before{
        0x66, 0x41, 0x0f, 0x6e, 0xc4, 0x66, 0x41, 0x0f, 0xc4, 0xc7, 0x01,
        0x66, 0x0f, 0x61, 0xc0, 0xf3, 0x0f, 0x2a, 0xc8, 0x66, 0x0f, 0x72, 0xe0, 0x10,
        0xf3, 0x0f, 0x2a, 0xd1, 0x0f, 0x5b, 0xc0, 0x0f, 0x14, 0xd1, 0x0f, 0x5e, 0xc2,
    };
    std::vector<Byte> after{
        0x89, 0xc2,                            // mov edx, eax (client width)
        0x41, 0x89, 0xc8,                      // mov r8d, ecx (client height)
        0x44, 0x89, 0xf9,                      // mov ecx, r15d (packed mouse position)
        0x41, 0x89, 0xf9,                      // mov r9d, edi (window message)
        0x48, 0xb8,                            // mov rax, normalize_menu_mouse_position
    };
    append(after, reinterpret_cast<std::uintptr_t>(normalize_menu_mouse_position));
    after.insert(after.end(), {0xff, 0xd0, 0x66, 0x48, 0x0f, 0x6e, 0xc0}); // call rax; movq xmm0, rax
    after.resize(before.size(), 0x90);
    return {host_layout.mouse_normalize, std::move(before), std::move(after)};
}

bool seed_map_mouse() {
    const HWND window = game_window.load(std::memory_order_relaxed);
    POINT cursor{};
    RECT area{};
    if (!window || window != GetForegroundWindow() || !GetCursorPos(&cursor) ||
        !ScreenToClient(window, &cursor) || !GetClientRect(window, &area) || area.right <= 0 || area.bottom <= 0) {
        return false;
    }

    // The map's mouse cache uses the same normalized 16:9 coordinates as the menu input handler.
    const float x = static_cast<float>(cursor.x) / area.right;
    const float y = static_cast<float>(cursor.y) / area.bottom;
    const float coordinates[]{
        std::clamp(menu_mouse_x(x), 0.0f, 1.0f),
        std::clamp(y, 0.0f, 1.0f),
    };
    LONG64 packed;
    std::memcpy(&packed, coordinates, sizeof(packed));
    InterlockedExchange64(reinterpret_cast<volatile LONG64*>(host + host_layout.mouse_xy), packed);
    set_map_mouse_active(true);
    return true;
}

bool use_map_mouse(Byte* handler, Byte* camera) {
    thread_local Byte* previous_handler = nullptr;
    thread_local Byte* previous_camera = nullptr;
    thread_local bool was_using_mouse = false;
    thread_local Byte controller_camera_mode = 0;
    if (previous_handler != handler || previous_camera != camera) {
        previous_handler = handler;
        previous_camera = camera;
        was_using_mouse = false;
    }
    const bool mouse = last_device.load(std::memory_order_relaxed) == InputDevice::mouse;
    const bool active = mouse && host[host_layout.map_helpers] != 0 &&
        (_InterlockedCompareExchange8(reinterpret_cast<volatile char*>(host + host_layout.mouse_active), 0, 0) != 0 ||
         seed_map_mouse());
    if (active && !was_using_mouse) {
        controller_camera_mode = camera[0x48b];
        was_using_mouse = true;
    }
    if (!mouse) set_map_mouse_active(false);
    if (!mouse && was_using_mouse) {
        using Center = void (*)(Byte*);
        using SetActive = void (*)(Byte*, Byte);
        camera[0x48b] = controller_camera_mode;
        reinterpret_cast<Center>(title_image + game_layout.map_center)(handler);
        reinterpret_cast<SetActive>(title_image + game_layout.map_set_active)(handler, 0);
        was_using_mouse = false;
    }
    return active;
}

Patch map_mouse_update_patch(const MappedImage& image) {
    // Keep CNF's active-map check, mouse path and controller path.
    const auto site = host_layout.map_update;
    auto before = current_bytes(image, site, 30);
    std::vector<Byte> after{0x48, 0x89, 0xf9, 0x48, 0x89, 0xda, 0x48, 0xb8}; // mov rcx, rdi; mov rdx, rbx; mov rax, ...
    append(after, reinterpret_cast<std::uintptr_t>(use_map_mouse));
    after.insert(after.end(), {0xff, 0xd0, 0x84, 0xc0, 0x0f, 0x84}); // call rax; test al, al; jz ...
    append(after, displacement(host_layout.map_controller_path, site + static_cast<std::uint32_t>(after.size()) + 4));
    after.resize(before.size(), 0x90);
    return {site, std::move(before), std::move(after)};
}

bool add_resolution_patches(const MappedImage& image, std::vector<Patch>& patches) {
    const auto data = image.section(".rdata");
    const auto tables = find_matches(image, data,
        "33 38 34 30 78 32 31 36 30 32 35 36 30 78 31 34 34 30 31 39 32 30 78 31 30 38 30 "
        "31 36 36 34 78 39 33 36 31 32 38 30 78 37 32 30 00");
    struct Entry {
        const Byte* name;
        std::size_t length;
        double packed;
    };
    constexpr DisplayMode modes[]{{3840, 2160}, {2560, 1440}, {1920, 1080}, {1664, 936}, {1280, 720}};
    constexpr std::size_t lengths[]{9, 9, 9, 8, 8};
    // Keep the length of CNF's Rust string slice and update its paired packed dimensions.
    const auto selected = std::strlen(resolution) == 8 ? 3u : 1u;
    std::vector<Byte> packed;
    append(packed, static_cast<double>((output.width << 16) | output.height));
    const auto before = patches.size();
    for (const auto names : tables) {
        constexpr std::uint32_t names_size = 44;
        for (auto rows = names + names_size; rows < names + names_size + alignof(Entry); ++rows) {
            if (!data.contains(rows, std::size(modes) * sizeof(Entry))) break;
            auto name = names;
            bool identical = true;
            for (std::size_t i = 0; i < std::size(modes); ++i) {
                const auto row = image.read<Entry>(rows + static_cast<std::uint32_t>(i * sizeof(Entry)));
                if (row.name != image.base + name || row.length != lengths[i] ||
                    row.packed != static_cast<double>((modes[i].width << 16) | modes[i].height)) {
                    identical = false;
                    break;
                }
                name += static_cast<std::uint32_t>(lengths[i]);
            }
            if (!identical) continue;
            const auto row = rows + static_cast<std::uint32_t>(selected * sizeof(Entry));
            const auto label = static_cast<std::uint32_t>(image.read<Entry>(row).name - image.base);
            const auto value = row + static_cast<std::uint32_t>(offsetof(Entry, packed));
            patches.push_back({label, current_bytes(image, label, lengths[selected]),
                {resolution, resolution + lengths[selected]}});
            patches.push_back({value, current_bytes(image, value, sizeof(double)), packed});
            break;
        }
    }
    if (patches.size() != before) return true;
    std::fputs("cnf-ultrawide: CNF resolution tables were not found\n", stderr);
    return false;
}

bool host_patches(const MappedImage& image, std::vector<Patch>& patches) {
    if (!add_resolution_patches(image, patches)) return false;
    std::vector<Byte> mode;
    append(mode, output.width);
    append(mode, output.height);
    const auto presenter = host_layout.presenter;
    const auto resume_branch = host_layout.map_resume + 2;
    patches.insert(patches.end(), {
        // The emulated DXGI output must advertise the same mode as the title's SDR table.
        {host_layout.output_mode, {0x00, 0x0f, 0x00, 0x00, 0x70, 0x08, 0x00, 0x00}, mode},
        // Keep the primary plane's width and height in the presenter. Overlays are still blended.
        {presenter + 0x0b, {0x41, 0x0f, 0x47, 0xf8}, {0x90, 0x90, 0x90, 0x90}},
        {presenter + 0x12, {0x45, 0x0f, 0x47, 0xf9}, {0x90, 0x90, 0x90, 0x90}},
        {presenter + 0x20, {0x41, 0x0f, 0x47, 0xf8}, {0x90, 0x90, 0x90, 0x90}},
        {presenter + 0x27, {0x45, 0x0f, 0x47, 0xf9}, {0x90, 0x90, 0x90, 0x90}},
        {presenter + 0x4c, {0x0f, 0x47, 0xf9}, {0x90, 0x90, 0x90}},
        {presenter + 0x52, {0x44, 0x0f, 0x47, 0xf8}, {0x90, 0x90, 0x90, 0x90}},
        composite_viewport_patch(image),
        menu_mouse_position_patch(),
        {host_layout.controller, controller_prologue, absolute_jump(reinterpret_cast<std::uintptr_t>(track_controller))},
        map_mouse_update_patch(image),
        // The lock's slow path also rejoins the map update.
        {resume_branch, relative(host_layout.map_update + 15, resume_branch + 4),
            relative(host_layout.map_update, resume_branch + 4)},
    });
    return true;
}

const Byte* menu_reason() {
    // CNF's menu-mouse predicate returns a Rust &str in RAX/RDX, or a null RAX.
    using MenuState = const Byte* (*)();
    __try {
        return reinterpret_cast<MenuState>(host + host_layout.menu_state)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool fullscreen_menu() {
    const auto state = menu_reason();
    const auto offset = reinterpret_cast<std::uintptr_t>(state) - reinterpret_cast<std::uintptr_t>(host);
    if (offset > UINT32_MAX) return false;
    constexpr std::string_view fullscreen_states[]{
        "frontend", "map", "pause_menu", "menu_pause", "user_pause", "sys_pause", "shop_menu", "modal",
    };
    // Rust strings in the executable's read-only data are not NUL terminated.
    for (const auto reason : fullscreen_states) {
        if (host_layout.read_only_data.contains(static_cast<std::uint32_t>(offset), reason.size()) &&
            std::memcmp(state, reason.data(), reason.size()) == 0) return true;
    }
    return false;
}

bool photo_mode_active() {
    if (!game_layout.script_threads) return false;
    constexpr std::uint32_t photo_script = 0xe1b6886f; // joaat("photomode")
    constexpr std::size_t script_hash = 0x2b8;
    constexpr std::size_t thread_state = 0x344;
    constexpr std::size_t thread_id = 0x348;
    __try {
        const auto count = *reinterpret_cast<const volatile std::uint16_t*>(title_image + game_layout.script_thread_count);
        const auto list = *reinterpret_cast<const Byte* const* volatile*>(title_image + game_layout.script_threads);
        if (!list || count > 4096) return false;
        for (std::uint16_t i = 0; i < count; ++i) {
            const auto thread = list[i];
            // A thread can enter or leave the list while the window worker is reading it.
            if (thread && *reinterpret_cast<const volatile std::uint32_t*>(thread + script_hash) == photo_script &&
                *reinterpret_cast<const volatile std::uint32_t*>(thread + thread_id) != 0) {
                const auto state = *reinterpret_cast<const volatile Byte*>(thread + thread_state);
                if (state < 4 || state > 7) return true;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

HWND make_bar(HWND owner) {
    const auto bar = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        bar_class, L"", WS_POPUP, 0, 0, 0, 0, owner, nullptr, self, nullptr);
    if (bar && !SetLayeredWindowAttributes(bar, 0, 255, LWA_ALPHA)) {
        DestroyWindow(bar);
        return nullptr;
    }
    return bar;
}

void fit_native_window(HWND window) {
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info)) return;
    const RECT& rect = info.rcMonitor;
    const auto width = static_cast<int>(output.width);
    const auto height = static_cast<int>(output.height);
    if (rect.right - rect.left != width || rect.bottom - rect.top != height) return;

    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    if (style & WS_THICKFRAME || style & WS_CAPTION) {
        SetWindowLongPtrW(window, GWL_STYLE, (style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW)) | WS_POPUP);
    }
    SetWindowPos(window, nullptr, rect.left, rect.top, width, height,
        SWP_ASYNCWINDOWPOS | SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
}

DWORD WINAPI window_worker(void*) {
    WNDCLASSW bar_window{};
    bar_window.lpfnWndProc = DefWindowProcW;
    bar_window.hInstance = self;
    bar_window.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    bar_window.lpszClassName = bar_class;
    const auto bars_registered = RegisterClassW(&bar_window) != 0;
    const auto monitor_dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND game = nullptr;
    HWND left = nullptr;
    HWND right = nullptr;
    bool was_visible = false;
    bool was_photo_mode = false;
    RECT previous{};
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        const HWND active = GetForegroundWindow();
        DWORD pid = 0;
        GetWindowThreadProcessId(active, &pid);
        RECT area{};
        if (pid == GetCurrentProcessId() && GetWindow(active, GW_OWNER) == nullptr &&
            GetClientRect(active, &area) && area.right >= 640 && area.bottom >= 360 && game != active) {
            wchar_t title[64]{};
            GetWindowTextW(active, title, static_cast<int>(sizeof(title) / sizeof(*title)));
            if (std::wcsncmp(title, L"Americas | larp", 15) != 0) {
                Sleep(16);
                continue;
            }
            if (left) DestroyWindow(left);
            if (right) DestroyWindow(right);
            game = active;
            game_window.store(game, std::memory_order_relaxed);
            fit_native_window(game);
            if (bars_registered) {
                left = make_bar(game);
                right = make_bar(game);
            }
            if (!left || !right) std::fputs("cnf-ultrawide: could not create the fullscreen UI bars\n", stderr);
            was_visible = false;
        }

        bool visible = false;
        bool photo_mode = false;
        if (left && right && active == game && IsWindowVisible(game) && !IsIconic(game) && GetClientRect(game, &area)) {
            const int center = MulDiv(area.right, static_cast<int>(output.ui_width()), static_cast<int>(output.width));
            const bool fullscreen = area.right > center && fullscreen_menu();
            photo_mode = fullscreen && photo_mode_active();
            if (fullscreen && !photo_mode) {
                POINT origin{};
                ClientToScreen(game, &origin);
                OffsetRect(&area, origin.x, origin.y);
                const int margin_left = (area.right - area.left - center) / 2;
                const int margin_right = area.right - area.left - center - margin_left;
                if (!was_visible || !EqualRect(&area, &previous)) {
                    constexpr auto flags = SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
                    const auto first = SetWindowPos(left, HWND_TOP, area.left, area.top, margin_left, area.bottom - area.top, flags);
                    const auto second = SetWindowPos(right, HWND_TOP, area.right - margin_right, area.top, margin_right, area.bottom - area.top, flags);
                    if (first && second) {
                        previous = area;
                        if (!was_visible) std::fprintf(stderr, "cnf-ultrawide: fullscreen UI, bars %d/%d px\n", margin_left, margin_right);
                    } else {
                        ShowWindow(left, SW_HIDE);
                        ShowWindow(right, SW_HIDE);
                        was_visible = false;
                        continue;
                    }
                }
                visible = true;
            }
        }
        if (photo_mode && !was_photo_mode) std::fputs("cnf-ultrawide: photo mode script active, side bars hidden\n", stderr);
        was_photo_mode = photo_mode;
        if (!visible && was_visible) {
            ShowWindow(left, SW_HIDE);
            ShowWindow(right, SW_HIDE);
        }
        was_visible = visible;
        if (game && !IsWindow(game)) break;
        Sleep(16);
    }
    if (left) DestroyWindow(left);
    if (right) DestroyWindow(right);
    game_window.store(nullptr, std::memory_order_relaxed);
    if (bars_registered) UnregisterClassW(bar_class, self);
    if (monitor_dpi) SetThreadDpiAwarenessContext(monitor_dpi);
    return 0;
}

bool is_game_image(const MappedImage& image) {
    if (!image.header) return false;
    constexpr char game_name[] = "game_scarlett_master.exe";
    const auto& optional = image.header->OptionalHeader;
    const auto exports = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
    if (!exports || exports >= optional.SizeOfImage || sizeof(IMAGE_EXPORT_DIRECTORY) > optional.SizeOfImage - exports) {
        return false;
    }
    const auto info = image.read<IMAGE_EXPORT_DIRECTORY>(exports);
    return info.Name < optional.SizeOfImage && sizeof(game_name) <= optional.SizeOfImage - info.Name &&
        _strnicmp(reinterpret_cast<const char*>(image.base + info.Name), game_name, sizeof(game_name)) == 0;
}

HMODULE WINAPI map_image(LPCWSTR path, HANDLE file, DWORD flags) {
    const HMODULE module = load_image(path, file, flags);
    if (!module || !path || title_image || (reinterpret_cast<std::uintptr_t>(module) & 3)) return module;
    const auto* leaf = std::wcsrchr(path, L'\\');
    leaf = leaf ? leaf + 1 : path;
    const auto* suffix = std::wcsrchr(leaf, L'.');
    if (!suffix || _wcsicmp(suffix, L".dll") != 0 || _wcsnicmp(leaf, L"larp-image-", 11) != 0) return module;

    const MappedImage image(reinterpret_cast<Byte*>(module));
    if (!is_game_image(image)) return module;
    const MappedImage runner(host);
    std::vector<Patch> runner_patches;
    if (!select_output_mode() || !resolve_host_layout(runner, host_layout, output.super_ultrawide()) ||
        !resolve_game_layout(image, game_layout, host_layout.composite_arguments_verified) ||
        !host_patches(runner, runner_patches) ||
        !validate_patches(runner, runner_patches)) {
        std::fputs("cnf-ultrawide: layout not recognized; starting with original display and input settings\n", stderr);
        return module;
    }

    const auto code = allocate_game_code(image);
    if (!code) {
        std::fputs("cnf-ultrawide: could not allocate nearby code; starting with original display and input settings\n", stderr);
        return module;
    }
    const auto title_patches = game_patches(image, code);
    DWORD old_protection;
    if (!validate_patches(image, title_patches) ||
        !VirtualProtect(code, game_code_size, PAGE_EXECUTE_READ, &old_protection) ||
        !FlushInstructionCache(GetCurrentProcess(), code, game_code_size) || !prepare_controller_reader()) {
        VirtualFree(code, 0, MEM_RELEASE);
        std::fputs("cnf-ultrawide: setup failed; starting with original display and input settings\n", stderr);
        return module;
    }
    if (!SetEnvironmentVariableA("LARP_RESOLUTION", resolution) ||
        !apply_patches(image.base, title_patches) || !apply_patches(host, runner_patches)) {
        std::fputs("cnf-ultrawide: could not apply the prepared changes; startup stopped\n", stderr);
        FreeLibrary(module);
        SetLastError(ERROR_INVALID_DATA);
        return nullptr;
    }
    title_image = image.base;
    std::fprintf(stderr, "cnf-ultrawide: native %s applied to the mapped game\n", resolution);
    if (game_layout.ui_safe_area_branch) {
        std::fputs("cnf-ultrawide: the 32:9 UI uses the compositor for horizontal fitting\n", stderr);
    }
    if (game_layout.photo_capture_aspect.front()) {
        std::fputs("cnf-ultrawide: photo capture uses the ultrawide output aspect\n", stderr);
    }
    if (const auto worker = CreateThread(nullptr, 0, window_worker, nullptr, 0, nullptr)) CloseHandle(worker);
    return module;
}

template<class Function>
Function* import_slot(std::uint32_t imports, const char* library, const char* symbol) {
    const auto* import = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(host + imports);
    for (; import->Name; ++import) {
        if (_stricmp(reinterpret_cast<const char*>(host + import->Name), library) != 0) continue;
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(host + import->OriginalFirstThunk);
        auto* slots = reinterpret_cast<Function*>(host + import->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            const auto* name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(host + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(name->Name), symbol) == 0) return slots;
        }
    }
    return nullptr;
}

bool install_hooks() {
    host = reinterpret_cast<Byte*>(GetModuleHandleW(nullptr));
    const MappedImage image(host);
    if (!image.header) return false;

    const auto imports = image.header->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!imports) return false;
    const auto loader = import_slot<LoadImage>(imports, "kernel32.dll", "LoadLibraryExW");
    const auto raw_input = import_slot<GetRawInput>(imports, "user32.dll", "GetRawInputData");
    if (!loader || !raw_input) return false;
    load_image = *loader;
    get_raw_input = *raw_input;
    const LoadImage loader_hook = map_image;
    const GetRawInput raw_input_hook = track_mouse;
    return write_memory(raw_input, &raw_input_hook, sizeof(raw_input_hook)) &&
        write_memory(loader, &loader_hook, sizeof(loader_hook));
}

FARPROC system_dxgi(const char* symbol) {
    static const HMODULE library = []() -> HMODULE {
        wchar_t path[MAX_PATH];
        const auto len = GetSystemDirectoryW(path, MAX_PATH);
        if (!len || len + 10 >= MAX_PATH) return nullptr;
        std::memcpy(path + len, L"\\dxgi.dll", sizeof(L"\\dxgi.dll"));
        return LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }();
    return library && library != self ? GetProcAddress(library, symbol) : nullptr;
}

} // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    self = instance;
    wchar_t enabled[2]{};
    if (GetEnvironmentVariableW(L"CNF_ULTRAWIDE", enabled, 2) != 1 || enabled[0] != L'1') return TRUE;
    if (!install_hooks()) {
        constexpr char message[] = "cnf-ultrawide: CNF imports not recognized; mod inactive\n";
        DWORD written;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), message, sizeof(message) - 1, &written, nullptr);
    }
    return TRUE;
}

#define FORWARD(name, params, args) \
    extern "C" __declspec(dllexport) HRESULT WINAPI name params { \
        using Function = HRESULT (WINAPI*) params; \
        const auto function = reinterpret_cast<Function>(system_dxgi(#name)); \
        return function ? function args : E_FAIL; \
    }

FORWARD(CreateDXGIFactory, (REFIID iid, void** out), (iid, out))
FORWARD(CreateDXGIFactory1, (REFIID iid, void** out), (iid, out))
FORWARD(CreateDXGIFactory2, (UINT flags, REFIID iid, void** out), (flags, iid, out))
FORWARD(DXGIGetDebugInterface1, (UINT flags, REFIID iid, void** out), (flags, iid, out))
FORWARD(DXGIDeclareAdapterRemovalSupport, (), ())
