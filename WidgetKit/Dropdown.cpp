#include "WidgetKit.h"
#include <algorithm>
#include <cwctype>
#include <initializer_list>
#include <vector>

namespace {
    void AddChild(TLBSWidget* Parent, TLBSWidget* Child) {
        Child->parent = Parent;
        Parent->childrenList->push_back(Child);
    }
}

namespace {
    constexpr int16_t DropdownRowHeight = TEWButtonWidget::RowHeight;
    constexpr int16_t DropdownArrowWidth = 17;
    constexpr int16_t DropdownFilterHeight = 20;
    constexpr int16_t PagerArrowWidth = 12;
    constexpr int16_t PagerHeight = 19;
    constexpr int WheelRows = 3;

    std::vector<WidgetKit::Dropdown*>& AllDropdowns() {
        static std::vector<WidgetKit::Dropdown*> List;
        return List;
    }

    void RemoveChild(TLBSWidget* Child) {
        TLBSWidget* Parent = Child ? Child->parent : nullptr;
        if (Parent && Parent->childrenList && Parent->childrenList->index_of(Child) >= 0) Parent->childrenList->remove(Child);
        if (Child) Child->parent = nullptr;
    }

    bool ScreenOrigin(const TLBSWidget* Widget, int32_t& Left, int32_t& Top, TLBSWidget*& Screen) {
        Left = 0;
        Top = 0;
        Screen = nullptr;
        for (const TLBSWidget* At = Widget; At; At = At->parent) {
            if (!At->isVisible) return false;
            if (!At->parent) {
                Screen = const_cast<TLBSWidget*>(At);
                break;
            }
            Left += At->rect.left;
            Top += At->rect.top;
            if (At->parent->childrenList && At->parent->childrenList->index_of(const_cast<TLBSWidget*>(At)) < 0) return false;
        }
        return Screen != nullptr && Screen != Widget;
    }

    void SetVisible(TLBSWidget* Widget, const bool Visible) {
        if (Widget && Widget->isVisible != Visible) Widget->isVisible = Visible;
    }

    void Place(TLBSWidget* Widget, const int16_t X, const int16_t Y, const int16_t Width, const int16_t Height) {
        if (Widget) Widget->rect = {X, Y, static_cast<int16_t>(X + Width), static_cast<int16_t>(Y + Height)};
    }

    TEWGraphicButtonWidget* CreateSpriteButton(const ModHost* Host, const int32_t ImageName,
                                               std::initializer_list<AtlasFrame> Frames) {
        TEWGraphicButtonWidget* Button = Widget::Create<TEWGraphicButtonWidget>(Host);
        if (!Button) return nullptr;
        delete[] Button->imageData.atlasFrames;
        Button->imageData.imageName = ImageName;
        Button->imageData.imageWidth = 512;
        Button->imageData.imageHeight = 512;
        Button->imageData.frameCount = static_cast<int16_t>(Frames.size());
        Button->imageData.atlasFrames = new AtlasFrame[Frames.size()];
        std::copy(Frames.begin(), Frames.end(), Button->imageData.atlasFrames);
        Button->drawMode = 0;
        return Button;
    }

    bool ContainsIgnoreCase(const std::wstring& Text, const std::wstring& Needle) {
        if (Needle.empty()) return true;
        return std::search(Text.begin(), Text.end(), Needle.begin(), Needle.end(),
                           [](const wchar_t A, const wchar_t B) { return std::towlower(A) == std::towlower(B); })
               != Text.end();
    }
}

namespace WidgetKit {
    Dropdown* Dropdown::Create(const ModHost* Host, const Desc& Desc) {
        auto* Self = new Dropdown();
        Self->Settings = Desc;
        Self->Settings.VisibleRows = std::max(1, Desc.VisibleRows);
        const int16_t Width = std::max<int16_t>(Desc.Width, DropdownArrowWidth + 20);
        Self->Settings.Width = Width;
        const auto CaptionWidth = static_cast<int16_t>(Width - DropdownArrowWidth);

        Self->Root = Widget::Create<TLBSWidget>(Host);
        Self->Popup = Widget::Create<TLBSWidget>(Host);
        Self->Header = Widget::Create<TEWButtonWidget>(Host);
        Self->Arrow = CreateSpriteButton(Host, TEWButtonWidget::RowImageName, {{476, 381, 17, 18}, {494, 381, 17, 18}});
        if (!Self->Root || !Self->Popup || !Self->Header || !Self->Arrow) {
            delete Self;
            return nullptr;
        }
        Place(Self->Root, Desc.X, Desc.Y, Width, 18);
        Place(Self->Popup, 0, 0, Width, 0);
        Self->Popup->isVisible = false;

        Self->Header->UseHeaderLook();
        Self->Header->SetWidth(CaptionWidth);
        SetOnClick(Self->Header, &OnToggle, Self);
        AddChild(Self->Root, Self->Header);

        Place(Self->Arrow, CaptionWidth, 0, DropdownArrowWidth, 18);
        SetOnClick(Self->Arrow, &OnToggle, Self);
        AddChild(Self->Root, Self->Arrow);

        if (Desc.Filterable) {
            Self->Filter = CreateEditBox(Host, 0, 0, Width, DropdownFilterHeight);
            if (Self->Filter.Frame) {
                AddChild(Self->Popup, Self->Filter.Frame);
            }
        }

        for (int i = 0; i < Self->Settings.VisibleRows; i++) {
            TEWButtonWidget* Row = Widget::Create<TEWButtonWidget>(Host);
            if (!Row) continue;
            Row->isVisible = false;
            auto* Binding = new RowBinding{Self, i};
            SetOnClick(Row, &OnRow, Binding);
            AddChild(Self->Popup, Row);
            Self->Rows.push_back(Row);
            Self->Bindings.push_back(Binding);
        }

        // the game's pure white pixel, tinted dark: added first so the arrows and the count draw over it
        if ((Self->PageBack = Widget::Create<TEWControlWidget>(Host))) {
            delete[] Self->PageBack->imageData.atlasFrames;
            Self->PageBack->imageData.imageName = 1593835568;
            Self->PageBack->imageData.imageWidth = 512;
            Self->PageBack->imageData.imageHeight = 512;
            Self->PageBack->imageData.frameCount = 1;
            Self->PageBack->imageData.atlasFrames = new AtlasFrame[1]{{510, 1, 1, 1}};
            Self->PageBack->color = Color(240, 22, 22, 22);
            Self->PageBack->isInteractable = false;
            Self->PageBack->isVisible = false;
            AddChild(Self->Popup, Self->PageBack);
        }
        Self->PrevPage = CreateSpriteButton(Host, 1593835585, {{476, 71, 12, 19}, {476, 49, 12, 19}, {476, 71, 12, 19}});
        Self->NextPage = CreateSpriteButton(Host, 1593835585, {{495, 71, 12, 19}, {495, 49, 12, 19}, {495, 71, 12, 19}});
        Self->PageLabel = Widget::Create<TEWLabel>(Host);
        for (TLBSWidget* Part : {static_cast<TLBSWidget*>(Self->PrevPage), static_cast<TLBSWidget*>(Self->NextPage),
                                 static_cast<TLBSWidget*>(Self->PageLabel)}) {
            if (!Part) continue;
            Part->isVisible = false;
            AddChild(Self->Popup, Part);
        }
        if (Self->PrevPage) SetOnClick(Self->PrevPage, &OnPrevPage, Self);
        if (Self->NextPage) SetOnClick(Self->NextPage, &OnNextPage, Self);
        if (Self->PageLabel) {
            Self->PageLabel->textAlignment = 3;
            Self->PageLabel->pxPerLine = static_cast<int16_t>(Width - 2 * PagerArrowWidth);
            Self->PageLabel->SetText(L"");
        }

        Self->SetSelected(-1);
        Self->LayOut();
        AllDropdowns().push_back(Self);
        return Self;
    }

    void Dropdown::SetItems(std::vector<std::wstring> NewItems) {
        Items = std::move(NewItems);
        SetSelected(SelectedIndex < static_cast<int>(Items.size()) ? SelectedIndex : -1);
        Refilter();
    }

    void Dropdown::SetSelected(const int Index) {
        SelectedIndex = Index >= 0 && Index < static_cast<int>(Items.size()) ? Index : -1;
        Header->SetCaption(SelectedIndex >= 0 ? Items[SelectedIndex].c_str() : Settings.Placeholder);
    }

    void Dropdown::SetOpen(const bool NowOpen) {
        if (Open == NowOpen) return;
        Open = NowOpen;
        if (Open) {
            Scroll = 0;
            LayOut();
            if (!PlacePopup()) {
                Open = false;
                LayOut();
            }
            return;
        }
        RemoveChild(Popup);
        PopupHost = nullptr;
        SetVisible(Popup, false);
        LayOut();
    }

    void Dropdown::CloseAll() {
        for (Dropdown* Each : AllDropdowns()) Each->SetOpen(false);
    }

    bool Dropdown::PlacePopup() {
        int32_t Left = 0, Top = 0;
        TLBSWidget* Screen = nullptr;
        if (!ScreenOrigin(Root, Left, Top, Screen) || !Screen->childrenList) return false;
        const auto X = static_cast<int16_t>(Left);
        const auto Y = static_cast<int16_t>(Top + DropdownRowHeight);
        if (PopupHost != Screen) {
            RemoveChild(Popup);
            AddChild(Screen, Popup);
            PopupHost = Screen;
        }
        TLBSWidget* Window = Root;
        while (Window->parent && Window->parent != Screen) Window = Window->parent;
        if (TLBSWidgetList* List = Screen->childrenList; Window->parent == Screen) {
            int32_t Wanted = List->index_of(Window) + 1;
            const int32_t At = List->index_of(Popup);
            if (At >= 0 && At < Wanted) Wanted--;
            if (At >= 0 && At != Wanted) List->move_to_index(Popup, static_cast<uint32_t>(Wanted));
        }
        if (Popup->rect.left != X || Popup->rect.top != Y) {
            const int16_t Height = Popup->rect.bottom - Popup->rect.top;
            Popup->rect = {X, Y, static_cast<int16_t>(X + Settings.Width), static_cast<int16_t>(Y + Height)};
        }
        SetVisible(Popup, true);
        return true;
    }

    void Dropdown::Tick(const TickContext& Context) {
        if (!Open) return;
        if (!PlacePopup()) {
            SetOpen(false);
            return;
        }
        if (Filter.Edit) {
            const std::wstring Text = Filter.Edit->GetText();
            if (Text != FilterText) {
                FilterText = Text;
                Refilter();
            }
        }
        if (Context.mouseWheel != 0 && IsCursorOverList(Context.mouseX, Context.mouseY)) {
            ScrollBy(Context.mouseWheel > 0 ? -WheelRows : WheelRows);
        }
    }

    void Dropdown::Refilter() {
        Matches.clear();
        for (int i = 0; i < static_cast<int>(Items.size()); i++) {
            if (ContainsIgnoreCase(Items[i], FilterText)) Matches.push_back(i);
        }
        Scroll = 0;
        LayOut();
    }

    void Dropdown::ScrollBy(const int Rows) {
        const int MaxScroll = std::max(0, static_cast<int>(Matches.size()) - Settings.VisibleRows);
        const int NewScroll = std::clamp(Scroll + Rows, 0, MaxScroll);
        if (NewScroll == Scroll) return;
        Scroll = NewScroll;
        LayOut();
    }

    bool Dropdown::IsCursorOverList(const int32_t MouseX, const int32_t MouseY) const {
        const int32_t Left = Popup->rect.left, Top = Popup->rect.top;
        const int32_t Right = Popup->rect.right, Bottom = Popup->rect.bottom;
        return MouseX >= Left && MouseX < Right && MouseY >= Top && MouseY < Bottom;
    }

    void Dropdown::LayOut() {
        const int16_t Width = Settings.Width;
        int16_t Y = 0;
        if (Filter.Frame) Y += DropdownFilterHeight;

        const int First = Scroll;
        int Shown = 0;
        for (int i = 0; i < static_cast<int>(Rows.size()); i++) {
            const int Match = First + i;
            const bool Visible = Open && Match < static_cast<int>(Matches.size());
            SetVisible(Rows[i], Visible);
            if (!Visible) continue;
            Rows[i]->rect.left = 0;
            Rows[i]->rect.top = static_cast<int16_t>(Y + Shown * DropdownRowHeight);
            Rows[i]->SetWidth(Width);
            Rows[i]->SetCaption(Items[Matches[Match]].c_str());
            Shown++;
        }
        Y += static_cast<int16_t>(Shown * DropdownRowHeight);

        const int Total = static_cast<int>(Matches.size());
        const bool Paged = Open && Total > Settings.VisibleRows;
        SetVisible(PrevPage, Paged && Scroll > 0);
        SetVisible(NextPage, Paged && Scroll + Settings.VisibleRows < Total);
        SetVisible(PageLabel, Paged);
        SetVisible(PageBack, Paged);
        if (Paged) {
            Place(PageBack, 0, Y, Width, static_cast<int16_t>(PagerHeight + 2));
            Place(PrevPage, 0, static_cast<int16_t>(Y + 1), PagerArrowWidth, PagerHeight);
            Place(NextPage, static_cast<int16_t>(Width - PagerArrowWidth), static_cast<int16_t>(Y + 1), PagerArrowWidth, PagerHeight);
            Place(PageLabel, PagerArrowWidth, static_cast<int16_t>(Y + 1), static_cast<int16_t>(Width - 2 * PagerArrowWidth), 30);
            if (PageLabel) {
                PageLabel->SetText((std::to_wstring(Scroll + 1) + L"-" + std::to_wstring(Scroll + Shown) + L" / "
                                    + std::to_wstring(Total)).c_str());
            }
            Y += PagerHeight + 2;
        }

        Popup->rect.right = static_cast<int16_t>(Popup->rect.left + Width);
        Popup->rect.bottom = static_cast<int16_t>(Popup->rect.top + Y);
    }

    void __cdecl Dropdown::OnToggle(void* Argument) {
        auto* Self = static_cast<Dropdown*>(Argument);
        Self->SetOpen(!Self->Open);
    }

    void __cdecl Dropdown::OnRow(void* Argument) {
        const auto* Binding = static_cast<RowBinding*>(Argument);
        Dropdown* Self = Binding->Owner;
        const int Match = Self->Scroll + Binding->Slot;
        if (Match >= static_cast<int>(Self->Matches.size())) return;
        const int Index = Self->Matches[Match];
        Self->SetSelected(Index);
        Self->SetOpen(false);
        if (Self->Settings.OnPick) Self->Settings.OnPick(Self->Settings.Argument, Index);
    }

    void __cdecl Dropdown::OnPrevPage(void* Argument) {
        auto* Self = static_cast<Dropdown*>(Argument);
        Self->ScrollBy(-Self->Settings.VisibleRows);
    }

    void __cdecl Dropdown::OnNextPage(void* Argument) {
        auto* Self = static_cast<Dropdown*>(Argument);
        Self->ScrollBy(Self->Settings.VisibleRows);
    }
}
