#pragma once

#include "PropertyEditor/RetainedPropertyLayout.h"
#include "DObject/ObjectKey.h"

namespace Durin { class MWidget; }

namespace Durin::PropertyEditor
{
	// A mounted editor keeps its subscriptions and snapshots across sibling changes.
	class FDetailBindingSet
	{
	public:
		// Controls sample this snapshot. Only the notification queue and live rows
		// read the property again. Availability changes require a different widget.
		template<typename TBinding, typename T, typename F>
		auto Observe(const std::shared_ptr<TBinding>& Binding, TPropertyRead<T> Initial, F Changed)
			-> std::shared_ptr<const TPropertyRead<T>>
		{
			auto State = std::make_shared<TPropertyRead<T>>(std::move(Initial));
			Changed(*State);
			Bind(Binding->GetHandle(), [Binding, State, Changed = std::move(Changed)](bool Force) {
				auto Next = Binding->ReadState();
				if (Next.IsAvailable() != State->IsAvailable()) return false;
				if (!Force && Next.Access == State->Access)
				{
					if constexpr (std::is_same_v<T, FName>)
					{
						if (Next.Value.Equals(State->Value, ENameCase::CaseSensitive)) return true;
					}
					else if (Next.Value == State->Value) return true;
				}
				*State = std::move(Next);
				Changed(*State);
				return true;
			}, std::is_same_v<TBinding, FObjectPropertyEdit>);
			return State;
		}

		FDetailBindingSet() = default;
		FDetailBindingSet(const FDetailBindingSet&) = delete;
		auto operator=(const FDetailBindingSet&) -> FDetailBindingSet& = delete;
		auto NeedsRebuild() const -> bool { return bRebuild; }
		bool Current = true;

		// A hidden row only depends on permissions. A filtered row may also need
		// to re-evaluate its predicate even though it has no display widget.
		auto Bind(const std::shared_ptr<IPropertyHandle>& Handle, std::function<bool(bool)> Update = {}, bool Live = false) -> void;

	private:
		friend class FDetailRowBindings;
		bool bRebuild = false;
		bool Indexed = false;
		struct FRow
		{
			std::shared_ptr<IPropertyHandle> Handle;
			const FProperty* Member;
			EPropertyEditState State;
			std::function<bool(bool)> Publish;
			FDetailBindingSet& Owner;
			bool Live;
			bool Dirty = false;
		};
		std::deque<FRow> Rows;
	};

	// The view owns transient filter watches and indexes the surviving editor bindings.
	class FDetailRowBindings
	{
	public:
		auto Invalidate(DObject& Owner, const FProperty* Member = nullptr) -> void;
		auto Update() -> bool;
		auto Clear() -> void;
		auto Include(FDetailBindingSet& Set) -> void;
		auto FinishRefresh() -> void;
		auto Watches() -> FDetailBindingSet& { return *NextWatches; }

	private:
		using FRow = FDetailBindingSet::FRow;
		std::unique_ptr<FDetailBindingSet> ActiveWatches;
		std::unique_ptr<FDetailBindingSet> NextWatches = std::make_unique<FDetailBindingSet>();
		std::vector<FRow*> Observed;
		std::unordered_multimap<FObjectKey, FRow*, FObjectKeyHash> ByOwner;
		std::vector<FRow*> Pending;
		std::vector<FRow*> LiveRows;
		uint64 EditStateEpoch = 0;
	};
}
