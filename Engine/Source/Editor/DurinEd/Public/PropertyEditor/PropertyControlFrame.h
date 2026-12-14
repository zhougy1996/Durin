#pragma once

#include "CoreMinimal.h"

#include "Templates/GuardValue.h"
#include "Widgets/MonaImGuiPropertyTable.h"

namespace Durin::PropertyEditor
{
	enum class EEditEndReason
	{
		Commit, Handoff, Escape, Cancel, Missing, ReadOnly, OwnerChanged, WriteFailed
	};

	constexpr auto ShouldRestorePreview(EEditEndReason Reason) -> bool
	{
		return Reason != EEditEndReason::Commit && Reason != EEditEndReason::Handoff && Reason != EEditEndReason::Escape;
	}

	// Collects control observations and settles the old edit before starting the next.
	// The caller owns the edit session and supplies its domain operations.
	template<typename TId, typename TTarget, typename TValue>
	class TPropertyControlFrame
	{
	public:
		using EEnd = MonaImGui::PropertyEdit::EPropertyInteractionEnd;

		auto IsActive() const -> bool { return ActiveId.has_value(); }
		auto GetActiveId() const -> const std::optional<TId>& { return ActiveId; }
		auto Matches(const TId& Id) const -> bool { return ActiveId == Id; }

		auto HasObservations() const -> bool { return ActiveObservation.has_value() || NewProposal.has_value(); }
		auto IsSettling() const -> bool { return bSettling; }

		auto Observe(const TId& Id, const TTarget& Target, EEnd End, std::optional<TValue> Value,
			bool bSameTarget = true) -> void
		{
			if (bSettling) return;
			if (Matches(Id) && bSameTarget) ActiveObservation = {End, std::move(Value)};
			else if (Value && End != EEnd::Cancel) NewProposal = {Id, Target, std::move(*Value), End};
		}

		// Host teardown discards observations. A callback during settlement must wait
		// for the outer write to return and suppress any incoming handoff.
		auto Finish(EEditEndReason Reason, auto&& FinishEdit) -> bool
		{
			if (bSettling)
			{
				PendingEnd = Reason;
				return false;
			}
			ActiveObservation.reset();
			NewProposal.reset();
			const TGuardValue Guard(bSettling, true);
			return Close(Reason, FinishEdit);
		}

		// Synchronous writes need the same callback guard, but have no widget identity.
		auto Apply(auto&& Write, auto&& FinishEdit) -> bool
		{
			const TGuardValue Guard(bSettling, true);
			if (Write() && !PendingEnd) return true;
			Close(PendingEnd.value_or(EEditEndReason::WriteFailed), FinishEdit);
			return false;
		}

		auto EndFrame(auto&& BeginEdit, auto&& ApplyValue, auto&& FinishEdit) -> bool
		{
			if (bSettling) return false;
			const TGuardValue Guard(bSettling, true);
			const auto Previous = std::exchange(ActiveObservation, {});
			const auto Next = std::exchange(NewProposal, {});
			const auto Publish = [&](const TValue& Value) {
				return Apply([&] { return ApplyValue(Value); }, FinishEdit);
			};

			if (ActiveId)
			{
				if (!Previous || Previous->End == EEnd::Cancel)
				{
					if (!Close(Previous ? EEditEndReason::Cancel : EEditEndReason::Missing, FinishEdit)) return false;
				}
				else
				{
					if (Previous->Value && !Publish(*Previous->Value)) return false;
					if (Previous->End == EEnd::Commit || Next)
						if (!Close(Previous->End == EEnd::Commit ? EEditEndReason::Commit : EEditEndReason::Handoff, FinishEdit)) return false;
				}
			}
			if (!Next) return true;
			if (!BeginEdit(Next->Id, Next->Target))
			{
				PendingEnd.reset();
				return false;
			}
			ActiveId = Next->Id;
			if (PendingEnd)
			{
				Close(*PendingEnd, FinishEdit);
				return false;
			}
			if (!Publish(Next->Value)) return false;
			return Next->End != EEnd::Commit || Close(EEditEndReason::Commit, FinishEdit);
		}

	private:
		// FinishEdit releases the session even on failure. Failure blocks the next proposal.
		auto Close(EEditEndReason Reason, auto&& FinishEdit) -> bool
		{
			ActiveId.reset();
			PendingEnd.reset();
			const bool bSucceeded = FinishEdit(Reason);
			return !std::exchange(PendingEnd, {}) && bSucceeded;
		}

		bool bSettling = false;
		std::optional<EEditEndReason> PendingEnd;
		struct FObservation
		{
			EEnd End;
			std::optional<TValue> Value;
		};

		struct FProposal
		{
			TId Id;
			TTarget Target;
			TValue Value;
			EEnd End;
		};

		std::optional<TId> ActiveId;
		std::optional<FObservation> ActiveObservation;
		std::optional<FProposal> NewProposal;
	};
}
