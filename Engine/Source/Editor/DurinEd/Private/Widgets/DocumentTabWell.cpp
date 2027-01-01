#include "Widgets/DocumentTabWell.h"

#include "Framework/Application/SlateApplication.h"
#include "Misc/Clipboard.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MLabel.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin
{
	namespace
	{
		constexpr float MinTabWidth = 164.f;
		constexpr float MaxTabWidth = 228.f;

		auto Activate(std::weak_ptr<FAssetEditorToolkit> Editor, FObjectKey Key) -> void
		{
			if (auto Owner = Editor.lock(); Owner && Owner->IsActiveEditor())
				if (auto* Asset = Key.ResolveObjectPtr()) Owner->ActivateAsset(*Asset);
		}
	}

	class MDocumentTab final : public MTab
	{
	public:
		struct FArguments
		{
			std::weak_ptr<FAssetEditorToolkit> Editor;
			DObject& Asset;
		};
		auto Construct(FArguments Args) -> void
		{
			Key = FObjectKey(&Args.Asset);
			Editor = std::move(Args.Editor);
			auto Select = MNew<MTabButton>({.OnSelect = [Editor = Editor, Key = Key] { Activate(Editor, Key); }});
			Select->SetName("Document");
			auto Label = MNew<MHorizontalBox>({});
			Dirty = MNew<MLabel>({.Text = "*", .Role = "Alert"});
			Dirty->SetCollapsed(true);
			Label->AddSlot({.Content = Dirty});
			Locked = MNew<MLabel>({.Text = "Read-only", .Role = "Caption"});
			Locked->SetCollapsed(true);
			Label->AddSlot({.Content = Locked});
			Title = MNew<MEllipsisLabel>({.Text = Args.Asset.GetName()});
			Label->AddSlot({.Content = Title, .Placement = FMonaBoxSize::Fill()});
			Select->SetContent(Label, {.Padding = {6, 2, 4, 2}, .Vertical = EMonaAlign::Center});
			auto Close = MNew<MTabCloseButton>({.OnClose = [Editor = Editor, Key = Key] {
				Mona::FSlateApplication::Get().Defer([Editor, Key] {
					if (auto Owner = Editor.lock(); Owner && Owner->IsActiveEditor())
						if (auto* Object = Key.ResolveObjectPtr()) Owner->RequestCloseAsset(*Object);
				});
			}});
			Close->SetName("CloseDocument");
			SetButtons(Select, Close, FMonaBoxSize::Fill());
			SetEnabled(false);
		}

		using FKeyHash = FObjectKeyHash;
		FObjectKey Key;

		auto SetPresented(bool Visible) -> void
		{
			SetEnabled(Visible);
			if (!Visible)
			{
				Presentation.Assign(*this, Presentation.Get());
				return;
			}

			auto Source = TAttribute<FPresentation>::CreateLambda([this] {
				auto Owner = Editor.lock();
				auto* Object = Key.ResolveObjectPtr();
				if (!Owner || !Object) return FPresentation{};
				return FPresentation{Object->GetFName(), Owner->IsAssetDirty(*Object),
					Owner->GetActiveAsset() == Object && Owner->IsReadOnly()};
			});
			auto Apply = [this](const FPresentation& Value) {
				Title->SetText(Value.Name.ToString());
				Dirty->SetCollapsed(!Value.Dirty);
				Locked->SetCollapsed(!Value.ReadOnly);
			};
			// A newly exposed page must paint correctly before the next attribute pass.
			Presentation.Assign(*this, Source.Get(), Apply);
			Presentation.Assign(*this, std::move(Source), Apply);
		}

	private:
		struct FPresentation
		{
			FName Name;
			bool Dirty = false, ReadOnly = false;
			auto operator==(const FPresentation&) const -> bool = default;
		};
		std::weak_ptr<FAssetEditorToolkit> Editor;
		std::shared_ptr<MLabel> Dirty, Locked;
		std::shared_ptr<MEllipsisLabel> Title;
		TMonaAttribute<FPresentation, EMonaInvalidateWidgetReason::None> Presentation;
	};

	auto MDocumentTabWell::Construct(FArguments Args) -> void
	{
		MEditorStrip::Construct({});
		Editor = Args.Owner.weak_from_this();
		Menu = MNew<SMenuAnchor>({.Caption = "Documents", .OnGetEntries = [Weak = weak_from_this()] {
			auto Self = std::static_pointer_cast<MDocumentTabWell>(Weak.lock());
			return Self ? Self->MakeMenu() : FMenuEntries{};
		}, .Capture = [Weak = Editor] {
			if (auto Owner = Weak.lock()) return Owner->CaptureCommandTarget();
			return FUICommandList::FGuard([] { return false; });
		}});
		Menu->SetName("Documents");
		AddSlot({.Content = Menu, .Layout = {.Vertical = EMonaAlign::Center}});
		Active.Assign(*this, TAttribute<FObjectKey>::CreateLambda([Weak = Editor] {
			auto Owner = Weak.lock();
			auto* Asset = Owner ? Owner->GetActiveAsset() : nullptr;
			return Asset ? FObjectKey(Asset) : FObjectKey{};
		}), [this](FObjectKey Key) {
			RestoreFocus |= HasFocusWithin() && !Menu->HasFocusWithin();
			BringTabToFront(FindTab(Key));
		});
		SetDocuments(Args.Owner.GetEditingObjects());
	}

	auto MDocumentTabWell::SetDocuments(std::span<DObject* const> Objects) -> void
	{
		// The subsystem publishes the ordered set after close and package replacement.
		auto Next = PrepareTabs(Objects, [this](DObject* Object) {
			return MNew<MDocumentTab>({.Editor = Editor, .Asset = *Object});
		}, [](DObject* Object) { return FObjectKey(Object); });
		RestoreFocus |= SetTabs(std::move(Next), Menu);
		BringTabToFront(FindTab(Active.Get()));
	}

	auto MDocumentTabWell::ComputeDesiredSize() const -> FVector2f
	{
		auto Size = Menu->GetCachedDesiredSize();
		for (const auto& Tab : Tabs)
		{
			const auto Desired = Tab->GetCachedDesiredSize();
			Size.x += std::clamp(Desired.x, MinTabWidth, MaxTabWidth);
			Size.y = std::max(Size.y, Desired.y);
		}
		return Size;
	}

	auto MDocumentTabWell::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		const float Width = std::max(0.f, Bounds.Max.x - Bounds.Min.x);
		const float MenuWidth = std::min(Width, Menu->GetCachedDesiredSize().x);
		const float Available = Width - MenuWidth;
		if (!Tabs.empty() && Available > 0.f)
		{
			const auto Count = std::clamp(size_t(Available / MinTabWidth), size_t(1), Tabs.size());
			const auto Index = Foreground ? Foreground->Index : 0;
			const auto First = std::min(Index / Count * Count, Tabs.size() - Count);
			const float TabWidth = std::min(MaxTabWidth, Available / float(Count));
			for (size_t I = First; I < First + Count; ++I)
			{
				Bounds.Max.x = Bounds.Min.x + TabWidth;
				Arrange(*Tabs[I], Bounds);
				Bounds.Min.x = Bounds.Max.x;
			}
		}
		Bounds.Max.x = Bounds.Min.x + MenuWidth;
		Arrange(*Menu, Align(*Menu, Bounds));
	}

	auto MDocumentTabWell::UpdateChildrenAfterLayout() -> void
	{
		// Sequential navigation also visits children omitted from arrangement.
		for (const auto& Tab : Tabs)
		{
			const bool Visible = Tab->GetArrangedGeometry().IsArranged();
			if (Tab->IsEnabled() == Visible) continue;
			RestoreFocus |= !Visible && Tab->HasFocusWithin();
			Tab->SetPresented(Visible);
		}
		if (!std::exchange(RestoreFocus, false) || !GetArrangedGeometry().IsArranged()) return;
		if (Foreground && Foreground->IsEnabled()) Foreground->Button->RequestFocus();
		else Menu->RequestFocus();
	}

	auto MDocumentTabWell::MakeMenu() const -> FMenuEntries
	{
		auto Owner = Editor.lock();
		if (!Owner || !Owner->IsActiveEditor()) return {};
		FMenuEntries Entries;
		for (const auto& Tab : Tabs)
		{
			const auto Key = Tab->Key;
			Entries.push_back({
				.Label = TAttribute<std::string>::CreateLambda([Weak = Editor, Key] {
					auto Self = Weak.lock();
					auto* Asset = Key.ResolveObjectPtr();
					if (!Self || !Asset) return std::string{};
					return (Self->IsAssetDirty(*Asset) ? "* " : "") + Asset->GetName();
				}),
				.Action = {
					.Execute = [Weak = Editor, Key] { Activate(Weak, Key); },
					.CanExecute = [Weak = std::weak_ptr(Tab), Key] { return !Weak.expired() && Key.ResolveObjectPtr(); },
					.IsChecked = [Weak = Editor, Key] {
						auto Self = Weak.lock();
						return Self && Self->GetActiveAsset() == Key.ResolveObjectPtr();
					}},
				.Shortcut = TAttribute<std::string>::CreateLambda([Key] {
					auto* Asset = Key.ResolveObjectPtr();
					return Asset ? Asset->GetObjectPath() : "";
				})});
		}
		if (auto* Asset = Owner->GetActiveAsset())
			Entries.push_back({"Copy active path", {[Key = FObjectKey(Asset)] {
				if (auto* Object = Key.ResolveObjectPtr()) Clipboard::Copy(Object->GetObjectPath());
			}}});
		return Entries;
	}
}
