#pragma once
#include "ModContract.h"

#include <windows.h>
#include <string>

namespace Pins {
    constexpr uint32_t Green = 0x4CC98A;
    constexpr uint32_t Blue = 0x4FA3E0;
    constexpr uint32_t Yellow = 0xE8C547;
    constexpr uint32_t Red = 0xE04A3C;

    using SetIconFn = void(*)(const char* ModName, int32_t ItemVnum, const void* PngData, uint32_t Size);
    using SetLightFn = void(*)(const char* ModName, uint32_t Rgb, uint8_t Strength, const char* Text);

    namespace Detail {
        inline const ModHost* Host = nullptr;
        inline const char* Name = nullptr;
        inline int32_t Vnum = 0;
        inline const void* Png = nullptr;
        inline uint32_t PngSize = 0;
        inline uint32_t Rgb = 0;
        inline uint8_t Strength = 0;
        inline std::string Text;
        inline ULONGLONG LastResend = 0;

        inline void SendIcon() {
            if (!Host || !Name) return;
            if (const auto Fn = reinterpret_cast<SetIconFn>(Host->GetModExport("ModPins", "ModPinsSetIcon"))) Fn(Name, Vnum, Png, PngSize);
        }

        inline void SendLight() {
            if (!Host || !Name) return;
            if (const auto Fn = reinterpret_cast<SetLightFn>(Host->GetModExport("ModPins", "ModPinsSetLight"))) {
                Fn(Name, Rgb, Strength, Text.empty() ? nullptr : Text.c_str());
            }
        }
    }

    inline void SetIcon(const ModHost* Host, const char* ModName, const int32_t ItemVnum, const void* PngData = nullptr, const uint32_t Size = 0) {
        Detail::Host = Host;
        Detail::Name = ModName;
        Detail::Vnum = ItemVnum;
        Detail::Png = PngData;
        Detail::PngSize = Size;
        Detail::SendIcon();
    }

    inline void SetLight(const uint32_t Rgb, const uint8_t Strength, const char* Text = nullptr) {
        const char* Hint = Text ? Text : "";
        if (Detail::Rgb == Rgb && Detail::Strength == Strength && Detail::Text == Hint) return;
        Detail::Rgb = Rgb;
        Detail::Strength = Strength;
        Detail::Text = Hint;
        Detail::SendLight();
    }

    inline void Tick() {
        const ULONGLONG Now = GetTickCount64();
        if (Now - Detail::LastResend < 1000) return;
        Detail::LastResend = Now;
        Detail::SendIcon();
        Detail::SendLight();
    }
}
