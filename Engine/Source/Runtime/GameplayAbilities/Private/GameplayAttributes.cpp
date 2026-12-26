#include "GameplayAttributes.h"

namespace Durin
{
	auto FGameplayAttributes::Initialize(const FGameplayTagDictionary& Tags, std::span<const FAttributeSpec> Schema) -> bool
	{
		if (!Values.empty() || Schema.empty()) return false;
		std::set<std::string_view> Seen;
		for (const auto& Spec : Schema)
		{
			auto Name = Spec.Attribute.GetText();
			if (!Tags.Find(Name).GetParent().MatchesTag(Tags.Find("Attribute")) || !Seen.insert(Name).second
				|| (Spec.Kind != EAttributeKind::Parameter && Spec.Kind != EAttributeKind::Resource)
				|| !std::isfinite(Spec.Min) || !std::isfinite(Spec.Max) || !std::isfinite(Spec.Base)
				|| Spec.Min > Spec.Base || Spec.Base > Spec.Max || !std::isfinite(Spec.Max - Spec.Min)) return false;
		}
		Values.assign(Schema.begin(), Schema.end());
		return true;
	}

	auto FGameplayAttributes::Find(FGameplayTag Attribute) const -> const FAttributeSpec*
	{
		for (const auto& Spec : Values)
			if (Spec.Attribute == Attribute) return &Spec;
		return nullptr;
	}

	auto FGameplayAttributes::Evaluate(FGameplayTag Attribute, std::span<const FModifierGroup> Groups) const
		-> std::optional<FAttributeValue>
	{
		const auto* Spec = Find(Attribute);
		if (!Spec) return {};
		double Added = 0, Factor = 1;
		for (const auto& Group : Groups)
		{
			for (const auto& Mod : Group.Modifiers)
			{
				if (Mod.Attribute != Attribute) continue;
				if (Spec->Kind != EAttributeKind::Parameter || !Group.Count || !std::isfinite(Mod.Magnitude)) return {};
				if (Mod.Op == EAttributeOp::Add && Mod.Magnitude >= 0)
					Added += Group.Count * Mod.Magnitude;
				else if (Mod.Op == EAttributeOp::Multiply && Mod.Magnitude >= 1)
					Factor += Group.Count * (Mod.Magnitude - 1);
				else return {};
			}
		}
		const double Raw = (Spec->Base + Added) * Factor;
		// Removing additions must also remain safe for negative bases.
		if (!std::isfinite(Raw) || !std::isfinite(Spec->Base * Factor)) return {};
		return FAttributeValue{Spec->Base, std::clamp(Raw, Spec->Min, Spec->Max)};
	}

	auto FGameplayAttributes::Adjust(FGameplayTag Attribute, double Delta, std::span<const FModifierGroup> Groups)
		-> std::optional<double>
	{
		if (!std::isfinite(Delta)) return {};
		for (auto& Spec : Values)
		{
			if (Spec.Attribute != Attribute) continue;
			const double Before = Spec.Base;
			const double Raw = Before + Delta;
			if (!std::isfinite(Raw)) return {};
			Spec.Base = std::clamp(Raw, Spec.Min, Spec.Max);
			if (!Evaluate(Attribute, Groups))
			{
				Spec.Base = Before;
				return {};
			}
			return Spec.Base - Before;
		}
		return {};
	}

	// Restore the exact captured balance. Adding back a rounded cost can lose precision.
	auto FGameplayAttributes::RestoreResource(FGameplayTag Attribute, double Before) -> void
	{
		for (auto& Spec : Values)
			if (Spec.Attribute == Attribute && Spec.Kind == EAttributeKind::Resource) Spec.Base = Before;
	}

	auto FGameplayAttributes::CanSpend(FGameplayTag Attribute, double Cost) const -> bool
	{
		const auto* Spec = Find(Attribute);
		return Spec && Spec->Kind == EAttributeKind::Resource && std::isfinite(Cost) && Cost >= 0
			&& Spec->Base - Cost >= Spec->Min && (Cost == 0 || Spec->Base - Cost < Spec->Base);
	}
}
