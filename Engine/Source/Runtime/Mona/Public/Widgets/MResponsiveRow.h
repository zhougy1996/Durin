#pragma once

#include "Widgets/MWidget.h"

namespace Durin
{
	// Keep the editable field mounted. Choose the first complete set of actions
	// that leaves it enough space. Hidden alternatives remain measurable.
	class MResponsiveRow final : public MFixedPanel
	{
	public:
		struct FChoice
		{
			std::shared_ptr<MWidget> Actions;
			float FieldMinimum = 0;
			std::shared_ptr<MWidget> Focus;
		};
		struct FArguments
		{
			std::shared_ptr<MWidget> Field;
			std::vector<FChoice> Choices;
			std::weak_ptr<MWidget> FallbackFocus;
		};

	private:
		friend struct FMonaBuilder;
		MResponsiveRow() = default;
		auto Construct(FArguments Args) -> bool
		{
			if (Args.Choices.empty() || (Args.Field && !AppendChild(Args.Field))) return false;
			for (const auto& Choice : Args.Choices)
				if (!std::isfinite(Choice.FieldMinimum) || Choice.FieldMinimum < 0 || !AppendChild(Choice.Actions)) return false;
			Slots = std::move(Args);
			return true;
		}

		static constexpr float Gap = 4;
		FArguments Slots;
		size_t Active = 0;
		bool Wrapped = false;

		auto ComputeDesiredSize() const -> FVector2f override
		{
			// Keep a one-unit spacer in layout so a wider parent can arrange this row again.
			if (Active == Slots.Choices.size()) return {0, 1};
			const auto Actions = Slots.Choices[Active].Actions->GetCachedDesiredSize();
			if (!Slots.Field) return Actions;
			const auto Field = Slots.Field->GetCachedDesiredSize();
			if (Wrapped) return {std::max(Field.x, Actions.x), Field.y + Gap + Actions.y};
			return {Field.x + Gap + Actions.x, std::max(Field.y, Actions.y)};
		}

		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			const float Width = GetArrangedGeometry().GetLocalSize().x;
			size_t Next = 0;
			for (const auto& Choice : Slots.Choices)
			{
				if (Choice.Actions->GetCachedDesiredSize().x + (Slots.Field ? Gap + Choice.FieldMinimum : 0) <= Width) break;
				++Next;
			}
			// A standalone shortcut row can disappear into an existing menu.
			const bool Wrap = Slots.Field && Next == Slots.Choices.size();
			if (Wrap) --Next;
			bool Restore = false;
			for (size_t I = 0; I < Slots.Choices.size(); ++I)
			{
				auto& Actions = Slots.Choices[I].Actions;
				if (Actions->IsVisible() == (I == Next)) continue;
				Restore |= Actions->HasFocusWithin();
				Actions->SetVisibility(I == Next ? EMonaVisibility::Visible : EMonaVisibility::Hidden);
			}
			if (Active == Next && Wrapped == Wrap) return;
			Active = Next;
			Wrapped = Wrap;
			Invalidate(EMonaInvalidateWidgetReason::Layout);
			if (Restore)
			{
				auto Target = Slots.FallbackFocus.lock();
				if (Active < Slots.Choices.size())
				{
					const auto& Choice = Slots.Choices[Active];
					Target = Choice.Focus ? Choice.Focus : Choice.Actions;
				}
				if (Target) Target->RequestFocus();
			}
		}

		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			if (Active == Slots.Choices.size()) return;
			auto& Actions = *Slots.Choices[Active].Actions;
			if (Slots.Field)
			{
				auto Field = Bounds;
				Bounds.Min.x = std::max(Bounds.Min.x, Bounds.Max.x - Actions.GetCachedDesiredSize().x);
				if (Wrapped)
				{
					Field.Max.y = std::min(Field.Max.y, Field.Min.y + Slots.Field->GetCachedDesiredSize().y);
					Bounds.Min.y = std::min(Bounds.Max.y, Field.Max.y + Gap);
				}
				else Field.Max.x = std::max(Field.Min.x, Bounds.Min.x - Gap);
				Arrange(*Slots.Field, Field);
			}
			Arrange(Actions, Bounds);
		}
	};
}
