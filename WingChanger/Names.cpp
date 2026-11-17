#define NOMINMAX
#include <windows.h>
#include <psapi.h>

#include "Names.h"
#include "Nos.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>

namespace Names {
    namespace {
        uintptr_t FindPattern(const uint8_t* Pattern, const char* Mask) {
            MODULEINFO Info{};
            if (!GetModuleInformation(GetCurrentProcess(), GetModuleHandleA(nullptr), &Info, sizeof(Info))) return 0;
            const auto* Base = static_cast<const uint8_t*>(Info.lpBaseOfDll);
            const size_t Length = std::strlen(Mask);
            for (size_t i = 0; i + Length <= Info.SizeOfImage; i++) {
                size_t j = 0;
                while (j < Length && (Mask[j] == '?' || Base[i + j] == Pattern[j])) j++;
                if (j == Length) return reinterpret_cast<uintptr_t>(Base + i);
            }
            return 0;
        }

        const uint8_t* LanguageByte = nullptr;
        const uint32_t* CodePage = nullptr;

        void Resolve() {
            const uint8_t LanguagePattern[] = {0xA1, 0, 0, 0, 0, 0x80, 0x38, 0x08, 0x75, 0, 0xB2, 0x01, 0xB0, 0x1F};
            if (const uintptr_t Match = FindPattern(LanguagePattern, "x????xxxx?xxxx")) {
                LanguageByte = **reinterpret_cast<const uint8_t* const* const*>(Match + 1);
            }
            const uint8_t CodePagePattern[] = {0x66, 0x83, 0xF8, 0x04, 0x76, 0, 0xC7, 0x05, 0, 0, 0, 0, 0x03, 0x00, 0x00, 0x00};
            if (const uintptr_t Match = FindPattern(CodePagePattern, "xxxxx?xx????xxxx")) {
                CodePage = *reinterpret_cast<const uint32_t* const*>(Match + 8);
            }
        }

        std::string LanguageCode() {
            if (!LanguageByte) return "UK";
            switch (*LanguageByte) {
                case 1: return "DE";
                case 2: return "FR";
                case 3: return "IT";
                case 4: return "PL";
                case 5: return "ES";
                case 7: return "CZ";
                case 8: return "TR";
                default: return "UK";
            }
        }

        std::wstring FromGame(const std::string& Text) {
            const UINT Page = CodePage && *CodePage && IsValidCodePage(*CodePage) ? *CodePage : CP_THREAD_ACP;
            const int Size = MultiByteToWideChar(Page, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
            std::wstring Out(Size > 0 ? Size : 0, L'\0');
            if (Size > 0) MultiByteToWideChar(Page, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Size);
            return Out;
        }

        constexpr char Digits[] = {0x00, 0x20, 0x2D, 0x2E, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x0A, 0x00};

        std::string DecryptDat(const std::string& Data) {
            std::string Result;
            size_t i = 0;
            while (i < Data.size()) {
                const auto Control = static_cast<uint8_t>(Data[i++]);
                if (Control == 0xFF) {
                    Result += '\r';
                    continue;
                }
                int Count = Control & 0x7F;
                if (Control & 0x80) {
                    while (Count > 0 && i < Data.size()) {
                        const auto Byte = static_cast<uint8_t>(Data[i++]);
                        Result += Digits[Byte >> 4];
                        if (--Count == 0) break;
                        Result += Digits[Byte & 0x0F];
                        Count--;
                    }
                } else {
                    for (; Count > 0 && i < Data.size(); Count--) Result += static_cast<char>(Data[i++] ^ 0x33);
                }
            }
            return Result;
        }

        std::string ReadNosFile(const std::string& Archive, const std::string& Wanted) {
            std::ifstream File(Nos::DataDirectory() + Archive, std::ios::binary);
            int32_t Files = 0;
            File.read(reinterpret_cast<char*>(&Files), 4);
            for (int i = 0; i < Files && File; i++) {
                int32_t Header[2]{};
                File.read(reinterpret_cast<char*>(Header), 8);
                std::string Name(static_cast<size_t>(std::max(0, Header[1])), '\0');
                File.read(Name.data(), static_cast<std::streamsize>(Name.size()));
                int32_t Info[2]{};
                File.read(reinterpret_cast<char*>(Info), 8);
                if (Name != Wanted) {
                    File.seekg(Info[1], std::ios::cur);
                    continue;
                }
                std::string Data(static_cast<size_t>(std::max(0, Info[1])), '\0');
                File.read(Data.data(), static_cast<std::streamsize>(Data.size()));
                return Info[0] ? DecryptDat(Data) : Data;
            }
            return {};
        }

        std::vector<std::string> Lines(const std::string& Text) {
            std::vector<std::string> Out;
            size_t Start = 0;
            while (Start < Text.size()) {
                size_t End = Text.find_first_of("\r\n", Start);
                if (End == std::string::npos) End = Text.size();
                if (End > Start) Out.push_back(Text.substr(Start, End - Start));
                Start = End + 1;
            }
            return Out;
        }

        std::vector<std::string> Fields(const std::string& Line) {
            std::vector<std::string> Out;
            std::string Field;
            std::istringstream In(Line);
            while (std::getline(In, Field, '\t')) {
                while (!Field.empty() && (Field.back() == '\r' || Field.back() == ' ')) Field.pop_back();
                if (!Field.empty()) Out.push_back(Field);
            }
            return Out;
        }

        bool Loaded = false;
        std::map<int, std::wstring> Table;

        void Load() {
            Loaded = true;
            Resolve();
            const std::string Code = LanguageCode();
            std::string Lang = Code;
            std::ranges::transform(Lang, Lang.begin(), [](const char C) { return static_cast<char>(std::tolower(C)); });
            std::string Texts = ReadNosFile("NSlangData_" + Code + ".NOS", "_code_" + Lang + "_Item.txt");
            if (Texts.empty()) Texts = ReadNosFile("NSlangData_UK.NOS", "_code_uk_Item.txt");
            std::unordered_map<std::string, std::string> Words;
            for (const std::string& Line : Lines(Texts)) {
                const std::vector<std::string> F = Fields(Line);
                if (F.size() >= 2) Words[F[0]] = F[1];
            }
            std::string Name;
            for (const std::string& Line : Lines(ReadNosFile("NSgtdData.NOS", "Item.dat"))) {
                const std::vector<std::string> F = Fields(Line);
                if (F.empty()) continue;
                if (F[0] == "VNUM") Name.clear();
                else if (F[0] == "NAME" && F.size() >= 2) Name = F[1];
                else if (F[0] == "DATA" && F.size() >= 4 && F[1] == "650") {
                    const int Design = std::atoi(F[3].c_str());
                    const auto Word = Words.find(Name);
                    if (Word != Words.end() && !Table.contains(Design)) Table[Design] = FromGame(Word->second);
                }
            }
        }
    }

    const std::wstring& Wing(const int Design) {
        static const std::wstring None;
        if (!Loaded) Load();
        const auto Found = Table.find(Design);
        return Found != Table.end() ? Found->second : None;
    }
}
