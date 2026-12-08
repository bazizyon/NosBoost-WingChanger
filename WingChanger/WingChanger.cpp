#define NOMINMAX
#include <windows.h>

#include "ModContract.h"
#include "ModPinsClient.h"
#include "CModePacket.h"
#include "CInfoPacket.h"
#include "EntityType.h"
#include "TEWLabel.h"
#include "WidgetKit.h"
#include "GameHint.h"
#include "Wings.h"
#include "Library.h"
#include "Render.h"
#include "Names.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>
#include "TSceneManager.h"
#include "TMapObjBase.h"
#include "TMapMoveObjBase.h"
#include "TMapPlayerObj.h"
#include "TNTHintWidget.h"

namespace {
    struct Settings {
        bool OverrideUpgrade = false;
        int Upgrade = 0;
        bool OverrideDesign = false;
        int Design = 0;
    };

    constexpr uint32_t EffectTextureCache = 1;
    constexpr uint32_t UiCache = 2;
    constexpr int FirstCustomEffect = 1900;

    const ModHost* CachedHost = nullptr;
    uint32_t CachedHostSize = 0;
    Settings Config;

    long LocalId = 0;
    bool SpMode = false;
    int LastMorph = 0;

    uintptr_t AppliedPlayer = 0;
    bool HasApplied = false;
    Wings::Shown Applied{};
    Wings::Shown Real{};
    bool RestorePending = false;
    bool Dirty = false;

    std::vector<Library::SavedWing> Saved;
    std::map<int, std::array<int, Wings::MaxUpgrade + 1>> CustomEffects;
    int NextEffect = FirstCustomEffect;
    std::string Status;

    bool Same(const Wings::Shown& A, const Wings::Shown& B) {
        return A.Upgrade == B.Upgrade && A.Design == B.Design && A.DragonUpgrade == B.DragonUpgrade;
    }

    bool Overriding() {
        return Config.OverrideUpgrade || Config.OverrideDesign;
    }

    std::string SettingsPath() {
        char Path[MAX_PATH];
        GetModuleFileNameA(nullptr, Path, MAX_PATH);
        std::string Mods(Path);
        Mods = Mods.substr(0, Mods.find_last_of("\\/") + 1) + "mods\\";
        const std::string Shared = Mods + "WingChanger.ini";
        const char* Account = CachedHost && CachedHost->AccountName ? CachedHost->AccountName() : "";
        if (!*Account) return Shared;
        const std::string Folder = Mods + "WingChanger\\accounts\\" + Account + "\\";
        CreateDirectoryA((Mods + "WingChanger").c_str(), nullptr);
        CreateDirectoryA((Mods + "WingChanger\\accounts").c_str(), nullptr);
        CreateDirectoryA(Folder.c_str(), nullptr);
        const std::string Own = Folder + "WingChanger.ini";
        if (GetFileAttributesA(Own.c_str()) == INVALID_FILE_ATTRIBUTES) CopyFileA(Shared.c_str(), Own.c_str(), TRUE);
        return Own;
    }

    int ReadInt(const char* Key, const int Default) {
        return static_cast<int>(GetPrivateProfileIntA("WingChanger", Key, Default, SettingsPath().c_str()));
    }

    void WriteInt(const char* Key, const int Value) {
        WritePrivateProfileStringA("WingChanger", Key, std::to_string(Value).c_str(), SettingsPath().c_str());
    }

    std::string SpSection() {
        return "Sp" + std::to_string(LastMorph);
    }

    int ReadSp(const char* Key, const int Default) {
        const std::string Path = SettingsPath();
        const int Shared = static_cast<int>(GetPrivateProfileIntA("WingChanger", Key, Default, Path.c_str()));
        return static_cast<int>(GetPrivateProfileIntA(SpSection().c_str(), Key, Shared, Path.c_str()));
    }

    void WriteSp(const char* Key, const int Value) {
        WritePrivateProfileStringA(SpSection().c_str(), Key, std::to_string(Value).c_str(), SettingsPath().c_str());
    }

    void LoadSettings() {
        Config.OverrideUpgrade = ReadSp("OverrideUpgrade", 0) != 0;
        Config.Upgrade = std::clamp(ReadSp("Upgrade", 0), 0, Wings::MaxUpgrade);
        Config.OverrideDesign = ReadSp("OverrideDesign", 0) != 0;
        Config.Design = std::clamp(ReadSp("Design", 0), 0, Wings::MaxCustomDesign);
    }

    void SaveSettings() {
        WriteSp("OverrideUpgrade", Config.OverrideUpgrade ? 1 : 0);
        WriteSp("Upgrade", Config.Upgrade);
        WriteSp("OverrideDesign", Config.OverrideDesign ? 1 : 0);
        WriteSp("Design", Config.Design);
    }

    void SetMorph(const int Morph) {
        if (Morph == LastMorph) return;
        LastMorph = Morph;
        LoadSettings();
        Dirty = true;
    }


    int AllocateEffect() {
        while (Library::EffectExists(NextEffect)) NextEffect++;
        return NextEffect++;
    }

    void Put32(std::vector<uint8_t>& Bytes, size_t At, uint32_t Value) {
        std::memcpy(Bytes.data() + At, &Value, 4);
    }

    int Clone(int BaseEffect, const std::map<uint32_t, uint32_t>& Images) {
        std::vector<uint8_t> Source;
        std::vector<Library::Part> Parts;
        if (!Library::ReadEffect(BaseEffect, Source) || !Library::ParseParts(Source, Parts)) return 0;
        const size_t TracksStart = Parts.empty() ? Source.size() : Parts.front().TracksStart;
        std::vector<uint8_t> Definition(Source.begin(), Source.begin() + static_cast<std::ptrdiff_t>(TracksStart));
        for (const Library::Part& Entry : Parts) {
            const auto Begin = Source.begin();
            const auto Base = Images.find(Entry.Base);
            if (!Entry.FrameCount && Entry.Base != 0xFFFFFFFF && Base != Images.end()) {
                Definition.insert(Definition.end(), Begin + static_cast<std::ptrdiff_t>(Entry.TracksStart),
                                  Begin + static_cast<std::ptrdiff_t>(Entry.Frames));
                const uint8_t Frame[6] = {0, 0, static_cast<uint8_t>(Base->second), static_cast<uint8_t>(Base->second >> 8),
                                          static_cast<uint8_t>(Base->second >> 16), static_cast<uint8_t>(Base->second >> 24)};
                Definition.insert(Definition.end(), Frame, Frame + 6);
                Definition.insert(Definition.end(), Begin + static_cast<std::ptrdiff_t>(Entry.Frames),
                                  Begin + static_cast<std::ptrdiff_t>(Entry.TracksEnd));
                Definition[Entry.Offset + 0x90] = 1;
                continue;
            }
            const size_t Start = Definition.size();
            Definition.insert(Definition.end(), Begin + static_cast<std::ptrdiff_t>(Entry.TracksStart),
                              Begin + static_cast<std::ptrdiff_t>(Entry.TracksEnd));
            const size_t Values = Start + (Entry.Frames - Entry.TracksStart) + Entry.FrameCount * 2;
            for (int i = 0; i < Entry.FrameCount; i++) {
                uint32_t Value = 0;
                std::memcpy(&Value, Definition.data() + Values + i * 4, 4);
                const auto Found = Images.find(Value);
                if (Found != Images.end()) Put32(Definition, Values + i * 4, Found->second);
            }
        }
        const int Effect = AllocateEffect();
        Put32(Definition, 0, static_cast<uint32_t>(Effect));
        return CachedHost->RegisterEffect(Definition.data(), static_cast<uint32_t>(Definition.size())) ? Effect : 0;
    }

    bool Install(const Library::SavedWing& Wing, std::string& Problem) {
        std::map<uint32_t, uint32_t> Images;
        for (const auto& [Id, File] : Wing.Textures) {
            std::ifstream Png(File, std::ios::binary);
            const std::vector<char> Bytes((std::istreambuf_iterator<char>(Png)), std::istreambuf_iterator<char>());
            if (Bytes.empty()) continue;
            const int32_t NewId = CachedHost->LoadGameImage(EffectTextureCache, Bytes.data(), static_cast<uint32_t>(Bytes.size()),
                                                           nullptr, nullptr);
            if (NewId) Images[Id] = static_cast<uint32_t>(NewId);
        }
        if (Images.empty()) {
            Problem = "none of its PNGs could be loaded";
            return false;
        }
        std::array<int, Wings::MaxUpgrade + 1> Levels{};
        std::map<int, int> Cloned;
        for (int Upgrade = 1; Upgrade <= Wings::MaxUpgrade; Upgrade++) {
            const int Base = Wing.Levels[Upgrade];
            if (!Base) continue;
            if (!Cloned.contains(Base)) Cloned[Base] = Clone(Base, Images);
            Levels[Upgrade] = Cloned[Base];
        }
        if (std::ranges::all_of(Levels, [](int E) { return E == 0; })) {
            Problem = "no level could be made (missing effects in its wing.ini?)";
            return false;
        }
        CustomEffects[Wing.Design] = Levels;
        return true;
    }

    void InstallAll() {
        CustomEffects.clear();
        Saved = Library::List();
        if (!CachedHost || !Library::Loaded()) return;
        int Failed = 0;
        std::string Problem;
        for (const auto& Wing : Saved) {
            if (!Wing.Design || Install(Wing, Problem)) continue;
            Failed++;
            Status = std::format("\"{}\" not loaded: {}.", Wing.Name, Problem);
        }
        if (!Failed) Status.clear();
        Dirty = true;
    }


    bool IsSpMorph(const long Morph) {
        return Morph > 0 && Morph <= 54 && (Morph < 42 || Morph > 44);
    }

    long CurrentLocalId() {
        return LocalId ? LocalId : Wings::LocalPlayerId();
    }

    bool OnCInfo(const Packet::CInfoPacket& Packet) {
        LocalId = Packet.characterID;
        SetMorph(static_cast<int>(Packet.morphVNum));
        SpMode = IsSpMorph(Packet.morphVNum);
        return true;
    }

    bool OnCMode(const Packet::CModePacket& Packet) {
        if (Packet.entityType != EntityType::Player || Packet.entityID != CurrentLocalId()) return true;
        SetMorph(static_cast<int>(Packet.morphVNum));
        SpMode = Packet.spMode;
        return true;
    }

    void Apply() {
        const uintptr_t Player = Wings::LocalPlayer();
        if (!Player) {
            HasApplied = false;
            AppliedPlayer = 0;
            return;
        }

        Wings::Shown Now{};
        Wings::Read(Player, Now);
        if (!HasApplied || Player != AppliedPlayer || !Same(Now, Applied)) {
            Real = Now;
            HasApplied = false;
        }

        if (Overriding()) {
            if (!SpMode || !Now.CanHaveWings) return;
            if (Real.Upgrade > Wings::MaxUpgrade && !Config.OverrideDesign) return;
            const int Upgrade = Config.OverrideUpgrade ? Config.Upgrade : std::min<int>(Real.Upgrade, Wings::MaxUpgrade);
            const int Design = Config.OverrideDesign ? Config.Design : Real.Design;
            int Custom = 0;
            if (Design > Wings::MaxDesign) {
                const auto Found = CustomEffects.find(Design);
                if (Found == CustomEffects.end()) return;
                Custom = Found->second[Upgrade];
                if (!Custom && Upgrade) return;
            }
            if (!Dirty && Now.Upgrade == Upgrade && Now.Design == Design && Now.DragonUpgrade == Upgrade) return;
            Wings::Rebuild(Player, Upgrade, Design, Custom);
            Dirty = false;
        } else if (RestorePending) {
            RestorePending = false;
            if (!HasApplied) return;
            Wings::Rebuild(Player, Real.Upgrade, Real.Design);
            HasApplied = false;
            return;
        } else {
            return;
        }

        Wings::Read(Player, Applied);
        AppliedPlayer = Player;
        HasApplied = true;
    }


    constexpr uint16_t WindowWidth = 591;
    constexpr uint16_t WindowHeight = 368;
    constexpr int16_t Pad = 12;
    constexpr int16_t LeftWidth = 232;
    constexpr int16_t GridX = 256, GridY = 42, GridW = 323, GridH = 286;
    constexpr int16_t CardX0 = 12, CardY0 = 10, CardW = 96, CardH = 62, CardGap = 6;
    constexpr int Columns = 3, Rows = 4, PerPage = Columns * Rows;
    constexpr int16_t PagerY = 332;
    constexpr int16_t PreviewY = 42, PreviewW = 232, PreviewH = 152;
    constexpr int16_t TextY = PreviewY + PreviewH + 6;

    constexpr int ThumbW = 94, ThumbH = 60, ThumbColumns = 10, ThumbSheetW = 1024, ThumbSheetH = 512;
    constexpr int ThumbSlots = ThumbColumns * (ThumbSheetH / ThumbH);
    constexpr int FrameW = 226, FrameH = 146, FrameColumns = 4, FrameCount = 24, PreviewSheetW = 1024, PreviewSheetH = 1024;
    constexpr ULONGLONG RedrawDelayMs = 250;

    constexpr int32_t FillImage = 1593835568;
    constexpr AtlasFrame WhitePixel{510, 1, 1, 1};
    const Color HelpColor(255, 150, 200, 255);
    const Color GreyText(255, 170, 170, 170);
    const Color GoldFrame(255, 232, 192, 80);

    struct Card {
        TEWControlWidget* Back = nullptr;
        TEWControlWidget* Thumb = nullptr;
        TEWGraphicButtonWidget* Hit = nullptr;
        int Shown = -2;
    };

    struct Help {
        TEWGraphicButtonWidget* Hit;
        std::vector<std::wstring> Lines;
    };

    TEWCustomPanelWidget* Window = nullptr;
    TLBSWidget* AttachedRoot = nullptr;
    TEWControlWidget* PreviewImage = nullptr;
    TEWLabel* PreviewEmpty = nullptr;
    TEWLabel* NameLabel = nullptr;
    TEWLabel* InfoLabel = nullptr;
    TEWLabel* StatusLines[2]{};
    WidgetKit::Slider* UpgradeSlider = nullptr;
    TEWGraphicButtonWidget* GridHit = nullptr;
    TEWControlWidget* HoverFill = nullptr;
    TEWControlWidget* WornEdges[4]{};
    TEWLabel* AddLabel = nullptr;
    TEWGraphicButtonWidget* PrevPage = nullptr;
    TEWGraphicButtonWidget* NextPage = nullptr;
    TEWLabel* PageLabel = nullptr;
    std::array<Card, PerPage> Cards;
    std::vector<Help> Helps;
    bool HintShown = false;
    bool PendingToggle = false;
    int16_t SavedX = 260, SavedY = 120;
    ULONGLONG PlaceChecked = 0;

    int SliderValue = 0;
    int Page = 0;
    int ShownPage = -1;
    int ShownWorn = -2;
    int ShownHover = -2;
    std::wstring ShownTexts[7];
    bool HiddenForLoad = false;
    bool OpenBeforeLoad = false;

    int32_t ThumbImage = 0, PreviewImageId = 0;
    int ThumbUpgrade = -1;
    size_t ThumbWings = 0;
    int PreviewDesign = -1, PreviewUpgrade = -1;
    int PreviewLoop = 2000;
    bool PreviewHasWing = false;
    int ShownFrame = -1;
    ULONGLONG UpgradeChangedAt = 0;

    struct Entry {
        int Design;
        std::wstring Name;
    };
    std::vector<Entry> List;

    std::wstring Widen(const std::string& Utf8) {
        const int Size = MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), -1, nullptr, 0);
        std::wstring Out(Size > 1 ? Size - 1 : 0, L'\0');
        if (Size > 1) MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), -1, Out.data(), Size);
        return Out;
    }

    std::wstring NameOf(const int Design) {
        for (const Entry& E : List) {
            if (E.Design == Design) return E.Name;
        }
        return std::format(L"Design {}", Design);
    }

    void BuildList() {
        List.clear();
        for (int d = 0; d <= Wings::MaxDesign; d++) {
            const std::wstring& Name = Names::Wing(d);
            List.push_back({d, d == 0 ? L"Default wings" : Name.empty() ? std::format(L"Design {}", d) : Name});
        }
        for (const auto& Wing : Saved) {
            if (Wing.Design > Wings::MaxDesign && CustomEffects.contains(Wing.Design)) List.push_back({Wing.Design, Widen(Wing.Name)});
        }
    }

    int ShownDesign() {
        return Config.OverrideDesign ? Config.Design : Real.Design;
    }

    int ShownUpgrade() {
        return Config.OverrideUpgrade ? Config.Upgrade : std::min<int>(Real.Upgrade, Wings::MaxUpgrade);
    }

    int EffectOf(const int Design, const int Upgrade, Render::Overrides& Textures) {
        Textures.clear();
        if (Design <= Wings::MaxDesign) return Library::EffectFor(Design, Upgrade);
        for (const auto& Wing : Saved) {
            if (Wing.Design != Design) continue;
            Textures = Render::Overrides(Wing.Textures.begin(), Wing.Textures.end());
            return Wing.Levels[Upgrade];
        }
        return 0;
    }

    void Attach(TLBSWidget* Parent, TLBSWidget* Child) {
        if (!Parent || !Child) return;
        Child->parent = Parent;
        Parent->childrenList->push_back(Child);
    }

    void Detach(TLBSWidget* Widget) {
        if (!Widget) return;
        Widget->isVisible = false;
        if (TLBSWidget* Parent = Widget->parent; Parent && Parent->childrenList && Parent->childrenList->index_of(Widget) >= 0) {
            Parent->childrenList->remove(Widget);
        }
    }

    void Show(TLBSWidget* Widget, const bool Visible) {
        if (Widget && Widget->isVisible != Visible) Widget->isVisible = Visible;
    }

    void Place(TLBSWidget* Widget, const int16_t X, const int16_t Y, const int16_t W, const int16_t H) {
        if (!Widget) return;
        const Rect Wanted{X, Y, static_cast<int16_t>(X + W), static_cast<int16_t>(Y + H)};
        if (Widget->rect.left != Wanted.left || Widget->rect.top != Wanted.top || Widget->rect.right != Wanted.right ||
            Widget->rect.bottom != Wanted.bottom) {
            Widget->rect = Wanted;
        }
    }

    void SetText(TEWLabel* Label, std::wstring& Shown, const std::wstring& Text) {
        if (!Label || Shown == Text) return;
        Shown = Text;
        Label->SetText(Text.c_str());
    }

    TEWLabel* AddText(TLBSWidget* Parent, const int16_t X, const int16_t Y, const int16_t Width, const wchar_t* Text,
                      const uint8_t Alignment = 1) {
        TEWLabel* Label = Widget::Create<TEWLabel>(CachedHost);
        if (!Label) return nullptr;
        Label->rect = {X, Y, static_cast<int16_t>(X + Width), static_cast<int16_t>(Y + 30)};
        Label->textAlignment = Alignment;
        Label->pxPerLine = Width;
        Label->SetText(Text);
        Attach(Parent, Label);
        return Label;
    }

    TEWControlWidget* AddImage(TLBSWidget* Parent, const int32_t Image, const int16_t ImageW, const int16_t ImageH,
                               const AtlasFrame Frame, const int16_t X, const int16_t Y, const int16_t W, const int16_t H) {
        auto* Widget = Widget::Create<TEWControlWidget>(CachedHost);
        if (!Widget) return nullptr;
        Widget->isInteractable = false;
        delete[] Widget->imageData.atlasFrames;
        Widget->imageData.imageName = Image;
        Widget->imageData.imageWidth = ImageW;
        Widget->imageData.imageHeight = ImageH;
        Widget->imageData.frameCount = 1;
        Widget->imageData.atlasFrames = new AtlasFrame[1]{Frame};
        Widget->currentImage = 0;
        Place(Widget, X, Y, W, H);
        Attach(Parent, Widget);
        return Widget;
    }

    TEWControlWidget* AddFill(TLBSWidget* Parent, const int16_t X, const int16_t Y, const int16_t W, const int16_t H, const Color Fill) {
        TEWControlWidget* Widget = AddImage(Parent, FillImage, 512, 512, WhitePixel, X, Y, W, H);
        if (Widget) Widget->color = Fill;
        return Widget;
    }

    void SetFrame(TEWControlWidget* Widget, const AtlasFrame Frame) {
        if (!Widget || !Widget->imageData.atlasFrames) return;
        AtlasFrame& Now = Widget->imageData.atlasFrames[0];
        if (Now.topLeftX == Frame.topLeftX && Now.topLeftY == Frame.topLeftY && Now.width == Frame.width && Now.height == Frame.height) return;
        Now = Frame;
    }

    TEWGraphicButtonWidget* AddHitArea(TLBSWidget* Parent, const int16_t X, const int16_t Y, const int16_t W, const int16_t H) {
        auto* Area = Widget::Create<TEWGraphicButtonWidget>(CachedHost);
        if (!Area) return nullptr;
        delete[] Area->imageData.atlasFrames;
        Area->imageData.imageName = FillImage;
        Area->imageData.imageWidth = 512;
        Area->imageData.imageHeight = 512;
        Area->imageData.frameCount = 3;
        Area->imageData.atlasFrames = new AtlasFrame[3]{{279, 1, 1, 1}, {279, 1, 1, 1}, {279, 1, 1, 1}};
        Area->drawMode = 0;
        Area->color = Color(0, 255, 255, 255);
        Place(Area, X, Y, W, H);
        Attach(Parent, Area);
        return Area;
    }

    TEWGraphicButtonWidget* AddSpriteButton(TLBSWidget* Parent, std::initializer_list<AtlasFrame> Frames, const int16_t X,
                                            const int16_t Y, const int16_t W, const int16_t H) {
        auto* Button = Widget::Create<TEWGraphicButtonWidget>(CachedHost);
        if (!Button) return nullptr;
        delete[] Button->imageData.atlasFrames;
        Button->imageData.imageName = 1593835585;
        Button->imageData.imageWidth = 512;
        Button->imageData.imageHeight = 512;
        Button->imageData.frameCount = static_cast<int16_t>(Frames.size());
        Button->imageData.atlasFrames = new AtlasFrame[Frames.size()];
        std::copy(Frames.begin(), Frames.end(), Button->imageData.atlasFrames);
        Button->drawMode = 0;
        Place(Button, X, Y, W, H);
        Attach(Parent, Button);
        return Button;
    }

    TEWCustomPanelWidget* AddPanel(TLBSWidget* Parent, std::initializer_list<AtlasFrame> Frames, const uint16_t L, const uint16_t T,
                                   const uint16_t R, const uint16_t B, const int16_t X, const int16_t Y, const int16_t W, const int16_t H) {
        auto* Frame = Widget::Create<TEWCustomPanelWidget>(CachedHost);
        if (!Frame) return nullptr;
        delete[] Frame->imageData.atlasFrames;
        Frame->imageData.imageName = 1593835585;
        Frame->imageData.imageWidth = 512;
        Frame->imageData.imageHeight = 512;
        Frame->imageData.frameCount = 9;
        Frame->imageData.atlasFrames = new AtlasFrame[9];
        std::copy(Frames.begin(), Frames.end(), Frame->imageData.atlasFrames);
        const auto MiddleW = static_cast<uint16_t>(W - L - R);
        const auto MiddleH = static_cast<uint16_t>(H - T - B);
        Frame->nineSliceInfo = {MiddleW, MiddleH, static_cast<uint16_t>(L + MiddleW), static_cast<uint16_t>(T + MiddleH), L, T, R, B};
        Frame->sliceCount = 1;
        Frame->drawMode = 5;
        Place(Frame, X, Y, W, H);
        Attach(Parent, Frame);
        return Frame;
    }

    bool Hovered(const TEWGraphicButtonWidget* Area) {
        if (!Area || !Area->hovered) return false;
        for (const TLBSWidget* At = Area; At; At = At->parent) {
            if (!At->isVisible) return false;
        }
        return true;
    }

    void AddHelp(TLBSWidget* Parent, const int16_t X, const int16_t Y, std::vector<std::wstring> Lines) {
        if (TEWLabel* Mark = AddText(Parent, X, Y, 22, L"(?)")) Mark->textColor = HelpColor;
        Helps.push_back({AddHitArea(Parent, X, Y, 18, 15), std::move(Lines)});
    }

    int32_t BlankImage(const int W, const int H, const uint32_t Mark) {
        Render::Sheet Blank;
        Blank.Reset(W, H);
        Blank.Pixels[0] = Mark;
        const std::vector<uint8_t> Png = Render::EncodePng(Blank);
        return CachedHost->LoadUiImage(Png.data(), static_cast<uint32_t>(Png.size()), nullptr, nullptr);
    }

    void Upload(const int32_t Image, const Render::Sheet& Sheet) {
        if (!Image) return;
        const std::vector<uint8_t> Png = Render::EncodePng(Sheet);
        CachedHost->ReplaceGameTexture(UiCache, Image, Png.data(), static_cast<uint32_t>(Png.size()));
    }

    void DrawThumbs(const int Upgrade) {
        Render::Sheet Sheet;
        Sheet.Reset(ThumbSheetW, ThumbSheetH);
        const int At = std::max(1, Upgrade);
        Render::Overrides Textures;
        for (size_t i = 0; i < List.size() && static_cast<int>(i) < ThumbSlots; i++) {
            const int Effect = EffectOf(List[i].Design, At, Textures);
            if (Effect) Render::Draw(Effect, Textures, Sheet, static_cast<int>(i), 1, ThumbColumns, ThumbW, ThumbH, 1, 0.96f);
        }
        Render::ForgetTextures();
        Upload(ThumbImage, Sheet);
        ThumbUpgrade = Upgrade;
        ThumbWings = List.size();
    }

    void DrawPreview(const int Design, const int Upgrade) {
        PreviewDesign = Design;
        PreviewUpgrade = Upgrade;
        Render::Overrides Textures;
        const int Effect = Upgrade > 0 ? EffectOf(Design, Upgrade, Textures) : 0;
        Render::Sheet Sheet;
        Sheet.Reset(PreviewSheetW, PreviewSheetH);
        PreviewLoop = Effect ? Render::LoopMs(Effect) : 2000;
        PreviewHasWing = Effect && Render::Draw(Effect, Textures, Sheet, 0, FrameCount, FrameColumns, FrameW, FrameH, PreviewLoop, 0.98f);
        Render::ForgetTextures();
        if (PreviewHasWing) Upload(PreviewImageId, Sheet);
        ShownFrame = -1;
    }

    void __cdecl OnCard(void* Argument) {
        const int Slot = static_cast<int>(reinterpret_cast<intptr_t>(Argument));
        const int Index = Page * PerPage + Slot;
        if (Index >= static_cast<int>(List.size())) return;
        Config.OverrideDesign = true;
        Config.Design = List[Index].Design;
        Dirty = true;
        SaveSettings();
    }

    void __cdecl OnUpgrade(void*, const int Value) {
        Config.OverrideUpgrade = true;
        Config.Upgrade = std::clamp(Value, 0, Wings::MaxUpgrade);
        Dirty = true;
        UpgradeChangedAt = GetTickCount64();
        SaveSettings();
    }

    void __cdecl OnOwnWings(void*) {
        if (!Overriding()) return;
        Config.OverrideDesign = false;
        Config.OverrideUpgrade = false;
        RestorePending = true;
        SaveSettings();
    }

    int PageCount() {
        return static_cast<int>(List.size()) / PerPage + 1;
    }

    void __cdecl OnPrevPage(void*) {
        Page = std::max(0, Page - 1);
    }

    void __cdecl OnNextPage(void*) {
        Page = std::min(PageCount() - 1, Page + 1);
    }

    void PageOf(const int Design) {
        for (size_t i = 0; i < List.size(); i++) {
            if (List[i].Design == Design) Page = static_cast<int>(i) / PerPage;
        }
    }

    void CreateWindow_(TLBSWidget* Root) {
        const int ScreenW = Root->rect.right - Root->rect.left;
        const int ScreenH = Root->rect.bottom - Root->rect.top;
        const auto X = static_cast<int16_t>(std::clamp<int>(SavedX, 0, std::max(0, ScreenW - WindowWidth)));
        const auto Y = static_cast<int16_t>(std::clamp<int>(SavedY, 0, std::max(0, ScreenH - WindowHeight)));
        const WidgetKit::WindowDesc Desc{WidgetKit::WindowStyle::Plain, X, Y, WindowWidth, WindowHeight, L"Wing Changer", true};
        Window = WidgetKit::CreateGameWindow(CachedHost, Desc);
        if (!Window) return;
        Window->isRestrictedToScreen = true;
        WidgetKit::CloseOnEscape(CachedHost, Window);
        Window->isVisible = false;

        AddPanel(Window, {{502, 24, 6, 6}, {499, 21, 3, 3}, {502, 21, 6, 3}, {508, 21, 3, 3}, {508, 24, 3, 6},
                          {508, 30, 3, 3}, {502, 30, 6, 3}, {499, 30, 3, 3}, {499, 24, 3, 6}},
                 3, 3, 3, 3, Pad, PreviewY, PreviewW, PreviewH);
        PreviewImage = AddImage(Window, PreviewImageId, PreviewSheetW, PreviewSheetH, {0, 0, FrameW, FrameH},
                                static_cast<int16_t>(Pad + (PreviewW - FrameW) / 2), static_cast<int16_t>(PreviewY + (PreviewH - FrameH) / 2),
                                FrameW, FrameH);
        PreviewEmpty = AddText(Window, Pad, static_cast<int16_t>(PreviewY + PreviewH / 2 - 8), LeftWidth, L"", 3);
        if (PreviewEmpty) PreviewEmpty->textColor = GreyText;
        NameLabel = AddText(Window, Pad, TextY, LeftWidth, L"", 3);
        InfoLabel = AddText(Window, Pad, TextY + 16, LeftWidth, L"", 3);
        if (InfoLabel) InfoLabel->textColor = GreyText;

        constexpr int16_t UpgradeY = TextY + 44;
        AddText(Window, Pad, UpgradeY, static_cast<int16_t>(WidgetKit::MeasureText(1, L"Upgrade") + 2), L"Upgrade");
        AddHelp(Window, static_cast<int16_t>(Pad + WidgetKit::MeasureText(1, L"Upgrade") + 3), UpgradeY, {
            L"Upgrade",
            L"The wing level, +0 to +20. Higher levels change",
            L"how the wing looks, and +0 is no wings.",
            L"The pictures show this level too.",
        });
        SliderValue = ShownUpgrade();
        WidgetKit::Slider::Desc SliderDesc;
        SliderDesc.X = 88;
        SliderDesc.Y = UpgradeY;
        SliderDesc.Width = 108;
        SliderDesc.Min = 0;
        SliderDesc.Max = Wings::MaxUpgrade;
        SliderDesc.Value = &SliderValue;
        SliderDesc.ValueWidth = 30;
        SliderDesc.OnChange = &OnUpgrade;
        UpgradeSlider = WidgetKit::Slider::Create(CachedHost, SliderDesc);
        if (UpgradeSlider) Attach(Window, UpgradeSlider->Widget());

        if (auto* Own = Widget::Create<TEWButtonWidget>(CachedHost)) {
            const auto OwnW = static_cast<int16_t>(WidgetKit::MeasureText(1, L"Use my own wings") + 12);
            Own->rect.left = Pad;
            Own->rect.top = UpgradeY + 26;
            Own->SetWidth(OwnW);
            Own->SetCaption(L"Use my own wings");
            Own->textY = 0;
            WidgetKit::SetOnClick(Own, &OnOwnWings, nullptr);
            Attach(Window, Own);
            AddHelp(Window, static_cast<int16_t>(Pad + OwnW + 4), UpgradeY + 27, {
                L"Use my own wings",
                L"Stops changing your wings: your real design",
                L"and upgrade come back.",
            });
        }
        for (int i = 0; i < 2; i++) {
            StatusLines[i] = AddText(Window, Pad, static_cast<int16_t>(UpgradeY + 54 + i * 16), LeftWidth, L"");
            if (StatusLines[i]) StatusLines[i]->textColor = GreyText;
        }

        TEWCustomPanelWidget* Grid = AddPanel(Window, {{169, 7, 34, 35}, {161, 1, 8, 6}, {169, 1, 34, 6}, {203, 1, 22, 6}, {203, 7, 22, 35},
                                                       {203, 42, 22, 6}, {169, 42, 34, 6}, {161, 42, 8, 6}, {161, 7, 8, 35}},
                                              8, 6, 22, 6, GridX, GridY, GridW, GridH);
        if (Grid) {
            GridHit = AddHitArea(Grid, 0, 0, GridW, GridH);
            for (int i = 0; i < PerPage; i++) {
                const auto Cx = static_cast<int16_t>(CardX0 + i % Columns * (CardW + CardGap));
                const auto Cy = static_cast<int16_t>(CardY0 + i / Columns * (CardH + CardGap));
                Cards[i].Back = AddFill(Grid, Cx, Cy, CardW, CardH, Color(20, 255, 255, 255));
                Cards[i].Thumb = AddImage(Grid, ThumbImage, ThumbSheetW, ThumbSheetH, {0, 0, ThumbW, ThumbH},
                                          static_cast<int16_t>(Cx + 1), static_cast<int16_t>(Cy + 1), ThumbW, ThumbH);
            }
            HoverFill = AddFill(Grid, 0, 0, CardW, CardH, Color(36, 255, 255, 255));
            Show(HoverFill, false);
            for (auto*& Edge : WornEdges) {
                Edge = AddFill(Grid, 0, 0, 1, 1, GoldFrame);
                Show(Edge, false);
            }
            AddLabel = AddText(Grid, 0, 0, CardW, L"+", 3);
            if (AddLabel) {
                AddLabel->fontStyle = 3;
                AddLabel->textColor = Color(255, 138, 150, 168);
                Show(AddLabel, false);
            }
            for (int i = 0; i < PerPage; i++) {
                Cards[i].Hit = AddHitArea(Grid, static_cast<int16_t>(CardX0 + i % Columns * (CardW + CardGap)),
                                          static_cast<int16_t>(CardY0 + i / Columns * (CardH + CardGap)), CardW, CardH);
                if (Cards[i].Hit) WidgetKit::SetOnClick(Cards[i].Hit, &OnCard, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
            }
        }
        PrevPage = AddSpriteButton(Window, {{476, 71, 12, 19}, {476, 49, 12, 19}, {476, 71, 12, 19}}, GridX, PagerY, 12, 19);
        NextPage = AddSpriteButton(Window, {{495, 71, 12, 19}, {495, 49, 12, 19}, {495, 71, 12, 19}},
                                   static_cast<int16_t>(GridX + GridW - 12), PagerY, 12, 19);
        if (PrevPage) WidgetKit::SetOnClick(PrevPage, &OnPrevPage, nullptr);
        if (NextPage) WidgetKit::SetOnClick(NextPage, &OnNextPage, nullptr);
        PageLabel = AddText(Window, static_cast<int16_t>(GridX + 14), static_cast<int16_t>(PagerY + 2), GridW - 28, L"", 3);
        Attach(Root, Window);
    }

    void ForgetWindow() {
        Window = nullptr;
        PreviewImage = nullptr;
        PreviewEmpty = NameLabel = InfoLabel = nullptr;
        StatusLines[0] = StatusLines[1] = nullptr;
        UpgradeSlider = nullptr;
        GridHit = nullptr;
        HoverFill = nullptr;
        for (auto*& Edge : WornEdges) Edge = nullptr;
        AddLabel = nullptr;
        PrevPage = NextPage = nullptr;
        PageLabel = nullptr;
        Cards = {};
        Helps.clear();
        ShownPage = ShownWorn = ShownHover = -2;
        ShownFrame = -1;
        for (std::wstring& Text : ShownTexts) Text.clear();
        if (HintShown) GameHint::Hide();
        HintShown = false;
        GameHint::Destroy();
    }

    void RememberPlace() {
        const ULONGLONG Now = GetTickCount64();
        if (!Window || Now - PlaceChecked < 500) return;
        PlaceChecked = Now;
        if (Window->rect.left == SavedX && Window->rect.top == SavedY) return;
        SavedX = Window->rect.left;
        SavedY = Window->rect.top;
        WriteInt("WindowX", SavedX);
        WriteInt("WindowY", SavedY);
    }

    void LayOutCards() {
        const int Worn = ShownDesign();
        if (ShownPage != Page || ThumbWings != List.size()) {
            ShownPage = Page;
            for (int i = 0; i < PerPage; i++) {
                const int Index = Page * PerPage + i;
                Card& C = Cards[i];
                const int Wanted = Index < static_cast<int>(List.size()) ? Index : Index == static_cast<int>(List.size()) ? -1 : -2;
                C.Shown = Wanted;
                Show(C.Back, Wanted != -2);
                Show(C.Hit, Wanted != -2);
                Show(C.Thumb, Wanted >= 0 && Wanted < ThumbSlots);
                if (Wanted >= 0) SetFrame(C.Thumb, {static_cast<int16_t>(Wanted % ThumbColumns * ThumbW),
                                                    static_cast<int16_t>(Wanted / ThumbColumns * ThumbH), ThumbW, ThumbH});
                if (Wanted == -1 && AddLabel) {
                    Place(AddLabel, static_cast<int16_t>(CardX0 + i % Columns * (CardW + CardGap)),
                          static_cast<int16_t>(CardY0 + i / Columns * (CardH + CardGap) + CardH / 2 + 4 - 10), CardW, 30);
                }
            }
            Show(AddLabel, static_cast<int>(List.size()) / PerPage == Page);
            Show(PrevPage, Page > 0);
            Show(NextPage, Page < PageCount() - 1);
            const int First = Page * PerPage + 1;
            const int Last = std::min<int>(static_cast<int>(List.size()), (Page + 1) * PerPage);
            SetText(PageLabel, ShownTexts[4], First <= Last ? std::format(L"{} - {} of {}", First, Last, List.size())
                                                            : std::format(L"{} wings", List.size()));
            ShownWorn = -2;
        }
        int WornSlot = -1;
        for (int i = 0; i < PerPage; i++) {
            if (Cards[i].Shown >= 0 && List[Cards[i].Shown].Design == Worn) WornSlot = i;
        }
        if (WornSlot != ShownWorn) {
            ShownWorn = WornSlot;
            if (WornSlot >= 0) {
                const auto X = static_cast<int16_t>(CardX0 + WornSlot % Columns * (CardW + CardGap));
                const auto Y = static_cast<int16_t>(CardY0 + WornSlot / Columns * (CardH + CardGap));
                Place(WornEdges[0], X, Y, CardW, 1);
                Place(WornEdges[1], X, static_cast<int16_t>(Y + CardH - 1), CardW, 1);
                Place(WornEdges[2], X, Y, 1, CardH);
                Place(WornEdges[3], static_cast<int16_t>(X + CardW - 1), Y, 1, CardH);
            }
            for (auto* Edge : WornEdges) Show(Edge, WornSlot >= 0);
        }
        int HoverSlot = -1;
        for (int i = 0; i < PerPage; i++) {
            if (Cards[i].Shown != -2 && Hovered(Cards[i].Hit)) HoverSlot = i;
        }
        if (HoverSlot != ShownHover) {
            ShownHover = HoverSlot;
            if (HoverSlot >= 0) Place(HoverFill, static_cast<int16_t>(CardX0 + HoverSlot % Columns * (CardW + CardGap)),
                                      static_cast<int16_t>(CardY0 + HoverSlot / Columns * (CardH + CardGap)), CardW, CardH);
            Show(HoverFill, HoverSlot >= 0);
        }
    }

    void UpdateTexts() {
        const int Design = ShownDesign(), Upgrade = ShownUpgrade();
        SetText(NameLabel, ShownTexts[0], NameOf(Design));
        SetText(InfoLabel, ShownTexts[1], std::format(L"Design {} at +{}", Design, Upgrade));
        std::wstring First, Second;
        if (!SpMode) First = L"Wings only show in specialist form.";
        else if (Overriding()) First = std::format(L"Wearing {} +{}.", NameOf(Design), Upgrade);
        else First = L"Wearing your own wings.";
        if (!Status.empty()) Second = Widen(Status);
        else if (Overriding()) Second = std::format(L"Your own: {} +{}.", NameOf(Real.Design), std::min<int>(Real.Upgrade, Wings::MaxUpgrade));
        SetText(StatusLines[0], ShownTexts[5], First);
        SetText(StatusLines[1], ShownTexts[6], Second);
        SetText(PreviewEmpty, ShownTexts[2], PreviewHasWing ? L"" : Upgrade == 0 ? L"+0 is no wings" : L"No picture for this wing");
        Show(PreviewImage, PreviewHasWing);
    }

    void UpdatePictures() {
        const int Upgrade = ShownUpgrade();
        if (UpgradeSlider && UpgradeSlider->Value() != Upgrade && GetTickCount64() - UpgradeChangedAt > RedrawDelayMs) UpgradeSlider->SetValue(Upgrade);
        const bool Settled = GetTickCount64() - UpgradeChangedAt > RedrawDelayMs;
        if (Settled && (ThumbUpgrade != std::max(1, Upgrade) || ThumbWings != List.size())) DrawThumbs(std::max(1, Upgrade));
        if (Settled && (PreviewDesign != ShownDesign() || PreviewUpgrade != Upgrade)) DrawPreview(ShownDesign(), Upgrade);
        if (!PreviewHasWing || !PreviewImage) return;
        const int Frame = static_cast<int>(GetTickCount64() % static_cast<ULONGLONG>(PreviewLoop) * FrameCount / PreviewLoop);
        if (Frame == ShownFrame) return;
        ShownFrame = Frame;
        SetFrame(PreviewImage, {static_cast<int16_t>(Frame % FrameColumns * FrameW), static_cast<int16_t>(Frame / FrameColumns * FrameH),
                                FrameW, FrameH});
    }

    void UpdateHint(const TickContext& Context, TLBSWidget* Root) {
        std::vector<std::wstring> Card;
        const std::vector<std::wstring>* Lines = nullptr;
        for (const Help& Entry : Helps) {
            if (Hovered(Entry.Hit)) Lines = &Entry.Lines;
        }
        if (!Lines && ShownHover >= 0) {
            const int Index = Cards[ShownHover].Shown;
            if (Index == -1) Card = {L"Add a wing", L"Not ready yet: making new wings comes later."};
            else if (Index >= 0) {
                Card = {List[Index].Name, std::format(L"Design {}", List[Index].Design)};
                Card.emplace_back(List[Index].Design == ShownDesign() ? L"You're wearing it." : L"Click to wear it.");
            }
            if (!Card.empty()) Lines = &Card;
        }
        if (Lines) {
            if (GameHint::Create(CachedHost, Root)) GameHint::Show(*Lines, Context.mouseX, Context.mouseY);
            HintShown = true;
        } else if (HintShown) {
            GameHint::Hide();
            HintShown = false;
        }
    }

    void TickWindow(TLBSWidget* Root, const TickContext& Context) {
        if (Root != AttachedRoot) {
            ForgetWindow();
            AttachedRoot = Root;
            if (!ThumbImage) ThumbImage = BlankImage(ThumbSheetW, ThumbSheetH, 0x01000000u);
            if (!PreviewImageId) PreviewImageId = BlankImage(PreviewSheetW, PreviewSheetH, 0x02000000u);
            ThumbUpgrade = PreviewDesign = PreviewUpgrade = -1;
            CreateWindow_(Root);
        }
        if (!Window) return;
        if (HiddenForLoad) {
            HiddenForLoad = false;
            Show(Window, OpenBeforeLoad);
        }
        if (PendingToggle) {
            PendingToggle = false;
            const bool Open = !Window->isVisible;
            Show(Window, Open);
            if (Open) {
                PageOf(ShownDesign());
                Window->BubbleUp();
            }
        }
        RememberPlace();
        if (!Window->isVisible) {
            if (HintShown) GameHint::Hide();
            HintShown = false;
            return;
        }
        if (UpgradeSlider) UpgradeSlider->Tick(Context);
        if (Context.mouseWheel != 0 && (Hovered(GridHit) || ShownHover >= 0)) {
            Page = std::clamp(Page + (Context.mouseWheel < 0 ? 1 : -1), 0, PageCount() - 1);
        }
        LayOutCards();
        UpdatePictures();
        UpdateTexts();
        UpdateHint(Context, Root);
    }
}

extern "C" {
    __declspec(dllexport) const ModClassRequirement* ModGetRequirements(size_t* OutCount) {
        static constexpr ModClassRequirement Requirements[] = {
            {TSceneManager::ClassName, TSceneManager::Version, TSceneManager::ExpectedSize},
            {TMapObjBase::ClassName, TMapObjBase::Version, TMapObjBase::ExpectedSize},
            {TMapMoveObjBase::ClassName, TMapMoveObjBase::Version, TMapMoveObjBase::ExpectedSize},
            {TMapPlayerObj::ClassName, TMapPlayerObj::Version, TMapPlayerObj::ExpectedSize},
            {TNTHintWidget::ClassName, TNTHintWidget::Version, TNTHintWidget::ExpectedSize},
        };
        *OutCount = std::size(Requirements);
        return Requirements;
    }

    __declspec(dllexport) void ModStart(
        ImGuiContext*, const ImGuiMemAllocFunc, const ImGuiMemFreeFunc, void*, const ModHost* Host, const uint32_t HostSize
    ) {
        CachedHost = Host;
        CachedHostSize = HostSize;
        Pins::SetIcon(Host, "WingChanger", 1685);
        LoadSettings();
        SavedX = static_cast<int16_t>(ReadInt("WindowX", SavedX));
        SavedY = static_cast<int16_t>(ReadInt("WindowY", SavedY));
        if (Wings::Find()) Library::Load();
        InstallAll();
        BuildList();
        Packet::SubscribePacket(Host, &OnCInfo);
        Packet::SubscribePacket(Host, &OnCMode);
    }

    __declspec(dllexport) void ModShutdown() {
        if (CachedHost) {
            Packet::UnsubscribePacket(CachedHost, &OnCInfo);
            Packet::UnsubscribePacket(CachedHost, &OnCMode);
        }
        if (HasApplied) {
            if (const uintptr_t Player = Wings::LocalPlayer(); Player == AppliedPlayer) {
                Wings::Rebuild(Player, Real.Upgrade, Real.Design);
            }
        }
        HasApplied = false;
        Detach(Window);
        ForgetWindow();
        AttachedRoot = nullptr;
        CachedHost = nullptr;
    }

    __declspec(dllexport) void ModEarlyTick(TLBSWidget* RootWidget, const TickContext tickContext) {
        if (!CachedHost) return;
        static WidgetKit::WindowRaiser Raiser;
        Raiser.Tick(Window, tickContext);
        if (Wings::Found()) {
            if (!tickContext.isPlayerLoaded) {
                HasApplied = false;
                AppliedPlayer = 0;
            } else {
                Apply();
            }
        }
        if (!tickContext.isPlayerLoaded || !RootWidget || !RootWidget->childrenList) {
            if (HintShown) GameHint::Hide();
            HintShown = false;
            if (Window && !HiddenForLoad) {
                OpenBeforeLoad = Window->isVisible;
                HiddenForLoad = true;
                Show(Window, false);
            }
            return;
        }
        TickWindow(RootWidget, tickContext);
    }

    __declspec(dllexport) void ModTick(TLBSWidget*, TickContext) {
        const bool On = HasApplied && Overriding();
        Pins::SetLight(Pins::Green, On ? 160 : 0, On ? "Wing changes applied" : nullptr);
        Pins::Tick();
        if (CachedHost) {
            if (!Wings::Found()) CachedHost->ReportStatus(ModHealthLevel::Broken, "Wing code not found in the game (game update?).");
            else if (!Library::Loaded()) CachedHost->ReportStatus(ModHealthLevel::Warning, Library::LastError().c_str());
            else if (!Render::Open()) CachedHost->ReportStatus(ModHealthLevel::Warning, "Couldn't open NStgeData.NOS: no wing pictures.");
            else CachedHost->ReportStatus(ModHealthLevel::Ok, "");
        }
    }

    __declspec(dllexport) void ModToggleMainWindow() {
        PendingToggle = true;
    }
}
