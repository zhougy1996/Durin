#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyEditor/NumericPropertyEdit.h"
#include "PropertyEditor/DetailGroup.h"
#include "PropertyEditor/DetailWidgetRow.h"

namespace Durin { class IDetailLayoutBuilder; class MDetailsViewBase; }

namespace Durin::PropertyEditor
{
	class FPropertyEditor;

	template<typename T>
	class TDiscretePropertyEdit
	{
	public:
		TDiscretePropertyEdit(std::shared_ptr<IPropertyHandle> InHandle, const FProperty& Field)
			: Handle(std::move(InHandle)), Leaf(&Field) {}
		auto GetMemberProperty() const -> const FProperty* { return Handle->GetMemberProperty(); }
		auto GetLeaf() const -> const FProperty* { return Leaf; }
		auto GetHandle() const -> const std::shared_ptr<IPropertyHandle>& { return Handle; }
		auto IsEditable() const -> bool { return Handle->IsEditable(); }
		auto Read() const -> std::optional<T>
		{
			T Value;
			if (Handle->GetValue(Value) == FPropertyAccess::Success) return Value;
			return {};
		}
		auto IsMixed() const -> bool
		{
			T Value{};
			return Handle->GetValue(Value) == FPropertyAccess::MultipleValues;
		}
		auto Submit(T Proposal, std::string& Error) -> bool
		{
			if (Handle->SetValue(Proposal) == FPropertyAccess::Success) return true;
			Error = Handle->GetLastError();
			return false;
		}

	private:
		std::shared_ptr<IPropertyHandle> Handle;
		const FProperty* Leaf;
	};

	using FBoolPropertyEdit = TDiscretePropertyEdit<bool>;
	using FStringPropertyEdit = TDiscretePropertyEdit<std::string>;
	using FNamePropertyEdit = TDiscretePropertyEdit<FName>;

	using FReferenceValue = std::variant<FObjectKey, FSoftObjectPath, FWeakObjectPtr>;

	// Retain the identity and presentation, never a resolved object pointer.
	struct FReferenceDisplay
	{
		FReferenceValue Value;
		std::string Label;
		bool bCanLoad = false;
		bool bCanClear = false;
		DURINED_API auto operator==(const FReferenceDisplay& Other) const -> bool;
	};

	class FObjectPropertyEdit
	{
	public:
		FObjectPropertyEdit(std::shared_ptr<IPropertyHandle> InHandle, const FProperty& Field)
			: Handle(std::move(InHandle)), Leaf(&Field) {}
		auto GetMemberProperty() const -> const FProperty* { return Handle->GetMemberProperty(); }
		auto GetLeaf() const -> const FProperty* { return Leaf; }
		auto GetHandle() const -> const std::shared_ptr<IPropertyHandle>& { return Handle; }
		auto IsEditable() const -> bool { return Handle->IsEditable(); }
		DURINED_API auto Read() const -> std::optional<FReferenceDisplay>;
		DURINED_API auto Submit(const FReferenceValue& Value, std::string& Error) -> bool;
		DURINED_API auto Load(std::string& Error) const -> bool;

	private:
		std::shared_ptr<IPropertyHandle> Handle;
		const FProperty* Leaf;
	};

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

	// A count row or one indexed set of actions, bound to a single layout generation.
	class FCollectionPropertyEdit
	{
	public:
		FCollectionPropertyEdit(std::shared_ptr<IPropertyHandle> InHandle, std::shared_ptr<IPropertyHandleCollection> InCollection,
			FCollectionSize InSize, std::optional<uint64> InIndex = {})
			: Handle(std::move(InHandle)), Collection(std::move(InCollection)), Size(InSize), Index(InIndex), Revision(Collection->GetRevision()) {}
		auto GetMemberProperty() const -> const FProperty* { return Handle->GetMemberProperty(); }
		auto GetLeaf() const -> const FProperty* { return Handle->GetProperty(); }
		auto GetHandle() const -> const std::shared_ptr<IPropertyHandle>& { return Handle; }
		auto IsEditable() const -> bool { return EditableCollection() != nullptr; }
		auto Read() const -> std::optional<FCollectionSize>
		{
			if (Collection->GetSize() != Size || Revision != Collection->GetRevision()) return {};
			return Size;
		}
		auto GetRevision() const -> uint64 { return Revision; }
		auto IsMap() const -> bool { return dynamic_cast<IPropertyHandleMap*>(Collection.get()) != nullptr; }
		auto GetIndex() const -> std::optional<uint64> { return Index; }
		enum class EAction { Add, Clear, Insert, Remove, Up, Down };
		DURINED_API auto Submit(EAction Action, std::string& Error) -> bool;

	private:
		std::shared_ptr<IPropertyHandle> Handle;
		auto EditableCollection() const -> IResizablePropertyHandleCollection*
		{
			auto* Resizable = dynamic_cast<IResizablePropertyHandleCollection*>(Collection.get());
			return Resizable && Handle->IsEditable() && Read().has_value() ? Resizable : nullptr;
		}
		std::shared_ptr<IPropertyHandleCollection> Collection;
		FCollectionSize Size;
		std::optional<uint64> Index;
		uint64 Revision;
	};

	struct FRetainedPropertyRow
	{
		using FBinding = std::variant<std::shared_ptr<FNumericPropertyEdit>, std::shared_ptr<FBoolPropertyEdit>,
			std::shared_ptr<FEnumPropertyEdit>, std::shared_ptr<FObjectPropertyEdit>,
			std::shared_ptr<FNamePropertyEdit>, std::shared_ptr<FStringPropertyEdit>, std::shared_ptr<FCollectionPropertyEdit>>;
		DURINED_API FRetainedPropertyRow(std::string_view InGroup, std::string_view InLabel, FBinding InBinding);
		auto GetMemberProperty() const -> const FProperty*
		{
			return std::visit([](const auto& Edit) { return Edit->GetMemberProperty(); }, Binding);
		}
		DURINED_API auto GroupPath() const -> std::string;
		auto GetHandle() const -> std::shared_ptr<IPropertyHandle>
		{
			return std::visit([](const auto& Edit) { return Edit->GetHandle(); }, Binding);
		}
		std::vector<FDetailGroup> Groups;
		std::string Label;
		std::string ToolTip;
		FBinding Binding;
		// Parent of each inline axis, or the first channel of a color editor.
		std::shared_ptr<IPropertyHandle> StructHandle;
		TWeakObjectPtr<DObject> Owner;
	};

	struct FRetainedCustomRow
	{
		TWeakObjectPtr<DObject> Owner;
		std::vector<FDetailGroup> Groups;
		FDetailWidgetRow Content;
	};
	using FRetainedDetailRow = std::variant<FRetainedPropertyRow, FRetainedCustomRow>;
	DURINED_API auto BuildVisibleDetailRows(const IDetailLayoutBuilder& Layout) -> std::vector<FRetainedDetailRow>;

	// Intersect customized layouts by reflected identity and placement, never by caption.
	DURINED_API auto BuildCommonDetailRows(std::span<const IDetailLayoutBuilder* const> Layouts) -> std::vector<FRetainedDetailRow>;

	DURINED_API auto BuildVisiblePropertyRows(const IDetailLayoutBuilder& Layout) -> std::vector<FRetainedPropertyRow>;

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
			const auto& Handle = Binding->GetHandle();
			const auto State = Handle ? Handle->GetEditState() : EPropertyEditState::ReadOnly;
			auto Update = [Binding, Last = Initial, Publish = std::move(Publish)]
				(bool Force, std::optional<double> Angle) mutable {
				const auto Value = [&] {
					if constexpr (std::is_same_v<decltype(Binding->Read()), std::optional<FNumericValue>>)
						if (Angle) return std::optional<FNumericValue>(*Angle);
					return Binding->Read();
				}();
				if (Value.has_value() != Last.has_value()) return false;
				if (!Value) return true;
				if (!Force)
				{
					if constexpr (std::is_same_v<decltype(Last), std::optional<FName>>)
					{
						if (Value->Equals(*Last, ENameCase::CaseSensitive)) return true;
					}
					else if (Value == Last) return true;
				}
				Last = Value;
				InvalidateSamples();
				Publish(*Value);
				return true;
			};
			std::optional<uint64> Revision;
			if constexpr (std::is_same_v<TBinding, FCollectionPropertyEdit>)
				if (Initial && !Binding->IsMap()) Revision = Binding->GetRevision();
			AddRow(Owner, Handle, Binding->GetMemberProperty(), Handle ? Handle->GetStorageProperty() : Binding->GetLeaf(),
				State, Revision, std::move(Update));
		}
		DURINED_API auto Invalidate(DObject& Owner, const FPropertyChangedEvent& Event) -> void;
		auto InvalidateAll() -> void { InvalidateSamples(); bAll = true; }
		// False requests a form rebuild after a change in availability or edit permission.
		DURINED_API auto Refresh(const DObject* LiveOwner = nullptr) -> bool;
		// The host validates layout dependencies before sampling every displayed owner.
		DURINED_API auto RefreshVisibleOwners() -> bool;
		DURINED_API auto Clear() -> void;

	private:
		friend class Durin::MDetailsViewBase;
		auto RefreshValidatedOwners() -> bool;
		static DURINED_API auto InvalidateSamples() -> void;
		DURINED_API auto AddRow(DObject& Owner, const std::shared_ptr<IPropertyHandle>& Handle,
			const FProperty* Member, const FProperty* Leaf, EPropertyEditState State, std::optional<uint64> Revision,
			std::function<bool(bool, std::optional<double>)> Update) -> void;
		struct FRow
		{
			const FProperty* Member;
			const FProperty* Leaf;
			std::shared_ptr<FPropertyEditor> Editor;
			std::function<bool(bool, std::optional<double>)> ReadAndPublish;
			auto Update(bool Force) -> bool;
			bool bDirty = false;
		};
		std::unordered_multimap<FObjectKey, FRow, FObjectKeyHash> ByOwner;
		// Node addresses survive rehash. Clear pending work before destroying the rows.
		std::vector<FRow*> Pending;
		bool bAll = false;
	};
}
