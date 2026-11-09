#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include "ModContract.h"

namespace Chat {
    inline std::string ToGameText(const char* Utf8) {
        const int Wide = MultiByteToWideChar(CP_UTF8, 0, Utf8, -1, nullptr, 0);
        if (Wide <= 1) return {};
        std::wstring W(Wide - 1, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Utf8, -1, W.data(), Wide);
        const int Narrow = WideCharToMultiByte(CP_THREAD_ACP, 0, W.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string Out(Narrow > 0 ? Narrow - 1 : 0, '\0');
        if (Narrow > 1) WideCharToMultiByte(CP_THREAD_ACP, 0, W.c_str(), -1, Out.data(), Narrow, nullptr, nullptr);
        return Out;
    }

    inline void Post(const ModHost* Host, const char* ModName, const char* Utf8Text) {
        if (!Host || !Utf8Text) return;
        using PostFn = void (*)(const char*, const char*);
        if (const auto Fn = reinterpret_cast<PostFn>(Host->GetModExport("Chat", "ChatPost"))) {
            Fn(ModName, Utf8Text);
            return;
        }
        const std::string Line = "say 1 -1 10 [" + std::string(ModName ? ModName : "") + "] " + ToGameText(Utf8Text);
        Host->InjectReceiveRawPacket(Line.c_str());
    }
}
