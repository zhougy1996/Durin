#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto MContainerWidget::CanAttach(const std::shared_ptr<MWidget>& Child) const -> bool
	{
		if (!Child || !Child->CanBeChild() || weak_from_this().expired()) return false;
		for (auto Ancestor = shared_from_this(); Ancestor; Ancestor = Ancestor->GetParent())
			if (Ancestor == Child) return false;
		return true;
	}

	auto MContainerWidget::Attach(FSlots Batch) -> bool
	{
		if (Batch.empty()) return true;
		if (Root && Root->IsTreeLocked()) return false;
		std::unordered_set<MWidget*> Seen;
		for (const auto& Slot : Batch)
			if (!Slot->IsValid() || !CanAttach(Slot->Content)
				|| (Batch.size() > 1 && !Seen.insert(Slot->Content.get()).second)) return false;

		for (const auto& Slot : Batch)
		{
			Slot->Owner = weak_from_this();
			Slot->Content->Incoming = Slot;
		}
		Slots.insert(Slots.end(), Batch.begin(), Batch.end());
		for (const auto& Slot : Batch)
		{
			BindSlot(Slot);
			Slot->Content->SetRoot(Root);
		}
		SlotChanged();
		return true;
	}

	auto MContainerWidget::Detach(FSlots::iterator It) -> void
	{
		auto& Slot = *It;
		if (Root) Root->LoseOwnership(Slot->Content.get());
		Slot->Content->SetRoot(nullptr);
		UnbindAttribute(Slot.get());
		Slot->Owner.reset();
		Slot->Content->Incoming.reset();
		Slots.erase(It);
	}

	auto MContainerWidget::Remove(const std::shared_ptr<MWidget>& Child) -> bool
	{
		if ((Root && Root->IsTreeLocked()) || !Child || Child->GetParent().get() != this) return false;
		Detach(std::ranges::find(Slots, Child->Incoming.lock()));
		SlotChanged();
		if (Root) Root->FlushEdits();
		return true;
	}

	auto MCompoundWidget::ReplaceContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Layout) -> bool
	{
		if ((Root && Root->IsTreeLocked()) || !Layout.IsValid()) return false;
		if (Child && Child->GetParent().get() == this)
		{
			SlotChanged(Slots.front()->ApplyLayout(Layout));
			return true;
		}
		if (!Child) return Slots.empty() || Remove(Slots.front()->Content);
		if (!CanAttach(Child)) return false;
		auto Slot = std::make_shared<FMonaChildSlot>(Child, Layout);
		Slot->Owner = weak_from_this();
		Child->Incoming = Slot;
		if (!Slots.empty()) Detach(Slots.begin());
		Slots.push_back(Slot);
		Slot->Content->SetRoot(Root);
		SlotChanged();
		if (Root) Root->FlushEdits();
		return true;
	}

	auto MContainerWidget::SetChildOrder(std::vector<std::shared_ptr<MWidget>> Order) -> bool
	{
		if (Root && Root->IsTreeLocked()) return false;
		if (std::ranges::equal(View, Order)) return true;
		if (Slots.size() != Order.size()) return false;
		std::unordered_set<MWidget*> Seen;
		FSlots Next;
		Next.reserve(Order.size());
		for (const auto& Child : Order)
		{
			if (!Child || Child->GetParent().get() != this || !Seen.insert(Child.get()).second) return false;
			Next.push_back(Child->Incoming.lock());
		}
		Slots.swap(Next);
		SlotChanged();
		return true;
	}

	auto MContainerWidget::ComputeDesiredSize() const -> FVector2f
	{
		FVector2f Result{};
		for (const auto& Slot : Slots)
		{
			const auto& Child = Slot->Content;
			if (Child->IsCollapsed()) continue;
			const auto Size = Child->Desired + Slot->Layout.Padding.Size();
			Result.x = std::min(std::numeric_limits<float>::max(), std::max(Result.x, Size.x));
			Result.y = std::min(std::numeric_limits<float>::max(), std::max(Result.y, Size.y));
		}
		return Result;
	}

	auto FMonaSlot::Align(FVector2f Desired, FMonaRect Bounds) const -> FMonaRect
	{
		auto AlignAxis = [](float& Start, float& End, float Size, EMonaAlign Rule) {
			const float Space = std::max(0.f, End - Start);
			if (Rule == EMonaAlign::Fill || Size >= Space)
			{
				End = std::max(Start, End);
				return;
			}
			if (Rule == EMonaAlign::Center) Start += (Space - Size) * 0.5f;
			if (Rule == EMonaAlign::End) Start += Space - Size;
			End = Start + Size;
		};
		const auto& P = Padding;
		Bounds.Min.x = std::min(Bounds.Max.x, Bounds.Min.x + P.Left);
		Bounds.Min.y = std::min(Bounds.Max.y, Bounds.Min.y + P.Top);
		Bounds.Max -= FVector2f{P.Right, P.Bottom};
		AlignAxis(Bounds.Min.x, Bounds.Max.x, Desired.x, Horizontal);
		AlignAxis(Bounds.Min.y, Bounds.Max.y, Desired.y, Vertical);
		return Bounds;
	}

	auto MContainerWidget::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		for (const auto& Slot : Slots)
		{
			auto& Child = *Slot->Content;
			if (!Child.IsCollapsed()) Arrange(Child, Slot->Layout.Align(Child.GetCachedDesiredSize(), Bounds));
		}
	}
}
