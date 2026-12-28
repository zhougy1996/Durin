#pragma once

#include "PropertyEditor/RetainedPropertyLayout.h"
#include "DObject/ObjectKey.h"

namespace Durin { class MWidget; }

namespace Durin::PropertyEditor
{
	// Bindings belong to the projected rows, not to the underlying layout.
	class FDetailRowBindings
	{
	public:
		template<typename TBinding, typename TPublish>
		auto Add(const std::shared_ptr<TBinding>& Binding, decltype(Binding->Read()) Initial, TPublish Publish,
			std::function<void()> ShowMixed = {}) -> void
		{
			Bind(Binding->GetHandle(), [Binding, Last = std::move(Initial), Publish = std::move(Publish), ShowMixed = std::move(ShowMixed)](bool Force) mutable {
				const auto Value = Binding->Read();
				if (!Value)
				{
					if (!ShowMixed) return !Last;
					if constexpr (std::is_same_v<TBinding, FNumericPropertyEdit>)
					{
						if (!Binding->MixedSample()) return false;
					}
					else if constexpr (requires { Binding->IsMixed(); })
						if (!Binding->IsMixed()) return false;
					if (Last || Force) ShowMixed();
					Last.reset();
					return true;
				}
				if (!Last && !ShowMixed) return false;
				if (!Force && Last)
				{
					if constexpr (std::is_same_v<decltype(Last), std::optional<FName>>)
					{
						if (Value->Equals(*Last, ENameCase::CaseSensitive)) return true;
					}
					else if (Value == Last) return true;
				}
				Last = Value;
				Publish(*Value);
				return true;
			}, std::is_same_v<TBinding, FObjectPropertyEdit>);
		}

		auto Invalidate(DObject& Owner, const FProperty* Member = nullptr) -> void;
		auto Update() -> bool;
		auto Clear() -> void;
		auto WatchObjectChanges(const std::shared_ptr<MWidget>& Widget) -> void { ObjectAttributes.emplace_back(Widget); }

		// A hidden row only depends on permissions. A filtered row may also need
		// to re-evaluate its predicate even though it has no display widget.
		auto Bind(const std::shared_ptr<IPropertyHandle>& Handle, std::function<bool(bool)> Update = {}, bool Live = false) -> void;

	private:
		struct FRow
		{
			std::shared_ptr<IPropertyHandle> Handle;
			const FProperty* Member;
			EPropertyEditState State;
			std::function<bool(bool)> Publish;
			bool Dirty = false;
		};
		std::vector<std::weak_ptr<MWidget>> ObjectAttributes;
		std::deque<FRow> Rows;
		std::unordered_multimap<FObjectKey, FRow*, FObjectKeyHash> ByOwner;
		std::vector<FRow*> Pending;
		std::vector<FRow*> LiveRows;
		uint64 EditStateEpoch = 0;
	};
}
