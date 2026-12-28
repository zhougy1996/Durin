#include "Widgets/DocumentTabWell.h"

#include "Docking/MTabButton.h"
#include "EditorToolbar.h"
#include "Misc/Clipboard.h"
#include "Toolkits/AssetEditorToolkit.h"

namespace Durin
{
	auto MDocumentTabWell::Refresh(FAssetEditorToolkit& Owner, DObject& Active, float Width) -> bool
	{
		const auto Assets = Owner.GetEditingObjects();
		const auto It = std::ranges::find(Assets, &Active);
		if (It == Assets.end()) return false;
		const auto Index = size_t(It - Assets.begin());
		const FObjectKey Key(&Active);
		const auto Document = [](DObject* Asset) {
			return FDocument{FObjectKey(Asset), Asset->GetFName()};
		};
		constexpr float MinTab = 164.f, MaxTab = 228.f;
		const float MenuWidth = Overflow ? Overflow->GetCachedDesiredSize().x : 116.f;
		const auto Available = std::max(1.f, Width - MenuWidth);
		const auto Count = std::clamp(size_t(Available / MinTab), size_t(1), Assets.size());
		const auto First = std::min(Index / Count * Count, Assets.size() - Count);
		const bool Locked = Owner.IsReadOnly();
		if (!Track) Track = std::make_shared<MSizeBox>();
		Track->SetConstraints({.Override = std::min(Available, MaxTab * Count)}, {});
		if (Documents && Selected == Key && DirtyMarkers.size() == Count && Locked == ReadOnly
			&& std::ranges::equal(Assets, *Documents, {}, Document))
		{
			for (size_t I = 0; I < Count; ++I)
				DirtyMarkers[I]->SetCollapsed(!Owner.IsAssetDirty(*Assets[First + I]));
			if (Menu->IsOpen()) Menu->RefreshMenu();
			return false;
		}

		const bool Restore = HasFocusWithin();
		Selected = Key;
		auto Next = std::make_shared<std::vector<FDocument>>();
		Next->reserve(Assets.size());
		for (auto* Asset : Assets) Next->push_back(Document(Asset));
		Documents = std::move(Next);
		DirtyMarkers.clear();
		ReadOnly = Locked;
		const auto Weak = Owner.weak_from_this();
		auto Select = [Weak](FObjectKey Target) {
			if (auto Editor = Weak.lock(); Editor && Editor->IsActiveEditor())
				if (auto* Object = Target.ResolveObjectPtr()) Editor->ActivateAsset(*Object);
		};
		auto Tabs = std::make_shared<MHorizontalBox>();
		std::shared_ptr<MTabButton> Foreground;
		for (size_t I = First; I < First + Count; ++I)
		{
			const auto& Item = Documents->at(I);
			const bool Current = I == Index;
			auto Tab = std::make_shared<MTabButton>(Current, [Select, Target = Item.Key] { Select(Target); });
			Tab->SetName(Current ? "ActiveDocument" : "Document");
			auto Label = std::make_shared<MHorizontalBox>();
			auto Marker = std::make_shared<MLabel>("*", &FMonaStyles::Alert);
			Marker->SetCollapsed(!Owner.IsAssetDirty(*Assets[I]));
			Label->AddChild(Marker);
			DirtyMarkers.push_back(std::move(Marker));
			if (Current && Locked) Label->AddChild(std::make_shared<MLabel>("Read-only", &FMonaStyles::Caption));
			Label->AddChild(std::make_shared<MEllipsisLabel>(Item.Name.ToString()), FMonaBoxSize::Fill());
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
			[Snapshot, Key, Weak](size_t I) {
				if (I == Snapshot->size()) return FMonaMenuEntry{"Copy active path", {}, Key.ResolveObjectPtr() != nullptr};
				const auto& Entry = Snapshot->at(I);
				auto* Object = Entry.Key.ResolveObjectPtr();
				auto Editor = Weak.lock();
				return FMonaMenuEntry{(Editor && Object && Editor->IsAssetDirty(*Object) ? "* " : "") + Entry.Name.ToString(),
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
