#include "Widgets/DocumentTabWell.h"

#include "Docking/MTabButton.h"
#include "EditorToolbar.h"
#include "Misc/Clipboard.h"
#include "Toolkits/AssetEditorToolkit.h"

namespace Durin
{
	auto MDocumentTabWell::Refresh(FAssetEditorToolkit& Owner, DObject& Active, float Width) -> bool
	{
		std::vector<FDocument> Next;
		for (auto* Asset : Owner.GetEditingObjects())
			Next.push_back({FObjectKey(Asset), Asset->GetName(), Owner.IsAssetDirty(*Asset)});
		const FObjectKey Key(&Active);
		const auto It = std::ranges::find(Next, Key, &FDocument::Key);
		if (It == Next.end()) return false;
		const auto Index = size_t(It - Next.begin());
		constexpr float MinTab = 164.f, MaxTab = 228.f;
		const float MenuWidth = Overflow ? Overflow->GetCachedDesiredSize().x : 116.f;
		const auto Available = std::max(1.f, Width - MenuWidth);
		const auto Count = std::clamp(size_t(Available / MinTab), size_t(1), Next.size());
		const bool Locked = Owner.IsReadOnly();
		if (!Track) Track = std::make_shared<MSizeBox>();
		Track->SetConstraints({.Override = std::min(Available, MaxTab * Count)}, {});
		if (Documents && Next == *Documents && Selected == Key && Visible == Count && Locked == ReadOnly)
		{
			Menu->RefreshMenu();
			return false;
		}

		const bool Restore = HasFocusWithin();
		Selected = Key;
		Documents = std::make_shared<const std::vector<FDocument>>(std::move(Next));
		Visible = Count;
		ReadOnly = Locked;
		const auto Weak = Owner.weak_from_this();
		auto Select = [Weak](FObjectKey Target) {
			if (auto Editor = Weak.lock(); Editor && Editor->IsActiveEditor())
				if (auto* Object = Target.ResolveObjectPtr()) Editor->ActivateAsset(*Object);
		};
		auto Tabs = std::make_shared<MHorizontalBox>();
		const auto First = std::min(Index / Count * Count, Documents->size() - Count);
		std::shared_ptr<MTabButton> Foreground;
		for (size_t I = First; I < First + Count; ++I)
		{
			const auto& Item = Documents->at(I);
			const bool Current = I == Index;
			auto Tab = std::make_shared<MTabButton>(Current, [Select, Target = Item.Key] { Select(Target); });
			Tab->SetName(Current ? "ActiveDocument" : "Document");
			auto Label = std::make_shared<MHorizontalBox>();
			if (Item.Dirty) Label->AddChild(std::make_shared<MLabel>("*", &FMonaStyles::Alert));
			if (Current && Locked) Label->AddChild(std::make_shared<MLabel>("Read-only", &FMonaStyles::Caption));
			Label->AddChild(std::make_shared<MEllipsisLabel>(Item.Name), FMonaBoxSize::Fill());
			Tab->SetContent(Label, {.Padding = {6, 2, 4, 2}, .Vertical = EMonaAlign::Center});
			Tabs->AddChild(Tab, FMonaBoxSize::Fill());
			if (Current) Foreground = Tab;
			auto Close = std::make_shared<MTabCloseButton>([Weak, Target = Item.Key] {
				if (auto Editor = Weak.lock(); Editor && Editor->IsActiveEditor())
					if (auto* Object = Target.ResolveObjectPtr()) Editor->RequestCloseAsset(*Object);
			});
			Close->SetName("CloseDocument");
			Tabs->AddChild(Close, {}, {.Padding = {0, 0, 4, 0}, .Vertical = EMonaAlign::Center});
		}
		Track->SetContent(Tabs);
		// Resolve paths only while disclosing the complete document list.
		const auto Snapshot = Documents;
		Menu = MMenuAnchor::CreateMenu("Documents", Snapshot->size() + 1,
			[Snapshot, Key](size_t I) {
				if (I == Snapshot->size()) return FMonaMenuEntry{"Copy active path", {}, Key.ResolveObjectPtr() != nullptr};
				const auto& Entry = Snapshot->at(I);
				auto* Object = Entry.Key.ResolveObjectPtr();
				return FMonaMenuEntry{(Entry.Dirty ? "* " : "") + Entry.Name,
					Object ? Object->GetObjectPath() : "", Object != nullptr, Entry.Key == Key};
			}, [Snapshot, Select, Key](size_t I) {
				if (I < Snapshot->size()) Select(Snapshot->at(I).Key);
				else if (auto* Object = Key.ResolveObjectPtr()) Clipboard::Copy(Object->GetObjectPath());
			}, [Weak] {
				if (auto Editor = Weak.lock()) return Editor->CaptureCommandTarget();
				return FMonaUICommandList::FGuard([] { return false; });
			});
		Menu->SetName("Documents");
		if (!Track->GetParent())
		{
			auto Row = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
			Row->AddChild(Track);
			Row->AddChild(Overflow = std::make_shared<MBorder>(), {}, {.Vertical = EMonaAlign::Center});
			SetContent(Row);
		}
		Overflow->SetContent(Menu);
		if (Restore && Foreground) Foreground->RequestFocus();
		return true;
	}
}
