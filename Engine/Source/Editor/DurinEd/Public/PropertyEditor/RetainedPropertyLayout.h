#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyEditor/NumericPropertyEdit.h"
#include "PropertyEditor/DetailGroup.h"
#include "PropertyEditor/DetailWidgetRow.h"

namespace Durin { class IDetailLayoutBuilder; }

namespace Durin::PropertyEditor
{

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
		FRetainedPropertyRow(DObject& InOwner, const std::vector<FDetailGroup>& InGroups, std::string_view InLabel, FBinding InBinding);
		auto GetMemberProperty() const -> const FProperty*
		{
			return std::visit([](const auto& Edit) { return Edit->GetMemberProperty(); }, Binding);
		}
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
	// Rows borrow their layout handles. Multiple layouts intersect by reflected identity and placement.
	DURINED_API auto BuildDetailRows(std::span<const std::shared_ptr<IDetailLayoutBuilder>> Layouts) -> std::vector<FRetainedDetailRow>;
}
