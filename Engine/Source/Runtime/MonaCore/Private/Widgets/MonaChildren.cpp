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
		if (Root && Root->DefersEdits()) return false;
		std::unordered_set<MWidget*> Seen;
		for (const auto& Slot : Batch)
			if (!Slot->IsValid() || !CanAttach(Slot->Content)
				|| (Batch.size() > 1 && !Seen.insert(Slot->Content.get()).second)) return false;

		// Reserve the complete batch before any root-change callback can adopt a sibling.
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

	auto MContainerWidget::Edit(EEdit Operation, std::shared_ptr<FMonaChildSlot> Slot) -> bool
	{
		if (Operation == EEdit::Replace && !Slot->IsValid()) return false;
		auto& Child = Slot->Content;
		const bool TargetsSlot = Operation == EEdit::Remove;
		if (TargetsSlot && (!Child || Child->GetParent().get() != this)) return false;
		if (Root && Root->DefersEdits())
		{
			const bool Existing = TargetsSlot || (Operation == EEdit::Replace && Child && Child->GetParent().get() == this);
			if (!Existing && Child && !CanAttach(Child)) return false;
			auto Expected = Existing ? Child->Incoming : std::weak_ptr<FMonaChildSlot>{};
			DeferEdit([this, Operation, Slot, Expected, Existing, Mount = Child ? Child->MountGeneration : 0] {
				if (Slot->Content && Slot->Content->MountGeneration != Mount) return;
				if (Existing && (Expected.expired() || Expected.lock() != Slot->Content->Incoming.lock())) return;
				Edit(Operation, Slot);
			});
			return true;
		}
		if (Operation == EEdit::Append) return Attach({Slot});
		if (Operation == EEdit::Replace && Child && Child->GetParent().get() == this)
		{
			auto Live = Child->Incoming.lock();
			SlotChanged(Live->ApplyLayout(Slot->Layout));
			return true;
		}

		// Reserve the replacement before sending capture and focus loss to the outgoing child.
		if (Operation == EEdit::Replace && Child)
		{
			if (!CanAttach(Child)) return false;
			Slot->Owner = weak_from_this();
			Child->Incoming = Slot;
		}
		auto It = Operation == EEdit::Remove ? std::ranges::find(Slots, Child->Incoming.lock()) : Slots.begin();
		if (It != Slots.end())
		{
			auto Old = (*It)->Content;
			if (Root) Root->LoseOwnership(Old.get());
			Old->SetRoot(nullptr);
			UnbindAttribute(It->get());
			(*It)->Owner.reset();
			Old->Incoming.reset();
			Slots.erase(It);
		}
		else if (!Child) return true;
		if (Operation == EEdit::Replace && Child)
		{
			Slots.push_back(Slot);
			Child->SetRoot(Root);
		}
		SlotChanged();
		if (Root) Root->FlushEdits();
		return true;
	}

	auto MContainerWidget::SetChildOrder(std::vector<std::shared_ptr<MWidget>> Order) -> bool
	{
		if (Root && Root->DefersEdits()) return false;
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
