#pragma once

#include "PropertyEditor/NumericPropertyEdit.h"

namespace Durin::PropertyEditor
{
	template<typename T>
	class TDiscretePropertyEdit
	{
	public:
		TDiscretePropertyEdit(std::shared_ptr<IPropertyHandle> InHandle, const FProperty& Field)
			: Handle(std::move(InHandle)), Member(&Field) {}
		auto GetMemberProperty() const -> const FProperty* { return Member; }
		auto GetLeaf() const -> const FProperty* { return Member; }
		auto IsEditable(const DObject* = nullptr) const -> bool { return Handle->IsEditable(); }
		auto Read() const -> std::optional<T>
		{
			T Value;
			if (Handle->GetValue(Value) == FPropertyAccess::Success) return Value;
			return {};
		}
		auto ReadLive(const DObject&, T) const -> std::optional<T> { return Read(); }
		auto Submit(T Proposal, std::string& Error) -> bool
		{
			if (Handle->SetValue(Proposal) == FPropertyAccess::Success) return true;
			Error = Handle->GetLastError();
			return false;
		}

	private:
		std::shared_ptr<IPropertyHandle> Handle;
		const FProperty* Member;
	};

	using FBoolPropertyEdit = TDiscretePropertyEdit<bool>;

	class FEnumPropertyEdit final : public TDiscretePropertyEdit<FPropertyEnumValue>
	{
	public:
		struct FOption
		{
			FPropertyEnumValue Value;
			std::string Label;
		};
		DURINED_API FEnumPropertyEdit(std::shared_ptr<IPropertyHandle> Handle, const FProperty& Field);
		auto GetOptions() const -> const std::vector<FOption>& { return Options; }
		DURINED_API auto IndexOf(FPropertyEnumValue Value) const -> std::optional<size_t>;
		DURINED_API auto Display(FPropertyEnumValue Value) const -> std::string;

	private:
		std::vector<FOption> Options;
	};

	struct FRetainedPropertyRow
	{
		using FBinding = std::variant<std::shared_ptr<FNumericPropertyEdit>, std::shared_ptr<FBoolPropertyEdit>,
			std::shared_ptr<FEnumPropertyEdit>>;
		DURINED_API FRetainedPropertyRow(std::string_view InGroup, std::string_view InLabel, FBinding InBinding);
		auto GetMemberProperty() const -> const FProperty*
		{
			return std::visit([](const auto& Edit) { return Edit->GetMemberProperty(); }, Binding);
		}
		std::string Group;
		std::string Label;
		std::string ToolTip;
		FBinding Binding;
	};

	// Custom rows stay first and claim their members before default grouping.
	DURINED_API auto BuildRetainedPropertyRows(DObject& Owner, std::vector<FRetainedPropertyRow> Custom = {})
		-> std::vector<FRetainedPropertyRow>;

	// Rows live until the form is rebuilt. An object can expose several leaves of one member.
	class FRetainedPropertyRefresh
	{
	public:
		FRetainedPropertyRefresh() = default;
		DURIN_NONCOPYABLE(FRetainedPropertyRefresh)
		// Publish only to a passive display. Do not edit the source or rebuild rows during refresh.
		template<typename TBinding, typename TPublish>
		auto Add(DObject& Owner, const std::shared_ptr<TBinding>& Binding, decltype(Binding->Read()) Initial, TPublish Publish) -> void
		{
			auto Update = [Binding, Last = Initial, Editable = Binding->IsEditable(), Publish = std::move(Publish)]
				(const DObject* LiveOwner, bool Force) mutable {
				const auto Value = !Force && Last ? Binding->ReadLive(*LiveOwner, *Last) : Binding->Read();
				if (Value.has_value() != Last.has_value()) return false;
				if (!Value) return true;
				if (Binding->IsEditable(LiveOwner) != Editable) return false;
				if (!Force && Value == Last) return true;
				Last = Value;
				Publish(*Value);
				return true;
			};
			ByOwner.emplace(&Owner, FRow{Binding->GetMemberProperty(), Binding->GetLeaf(), std::move(Update)});
		}
		DURINED_API auto Invalidate(DObject& Owner, const FPropertyChangedEvent& Event) -> void;
		auto InvalidateAll() -> void { bAll = true; }
		// False requests a form rebuild after a change in availability or edit permission.
		DURINED_API auto Refresh(const DObject* LiveOwner = nullptr) -> bool;
		DURINED_API auto Clear() -> void;

	private:
		struct FRow
		{
			const FProperty* Member;
			const FProperty* Leaf;
			std::function<bool(const DObject*, bool)> Update;
			bool bDirty = false;
		};
		std::unordered_multimap<const DObject*, FRow> ByOwner;
		// Node addresses survive rehash. Clear pending work before destroying the rows.
		std::vector<FRow*> Pending;
		bool bAll = false;
	};
}
