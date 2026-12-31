#pragma once

#include "CoreMinimal.h"
#include "Math/Color.h"
#include "DObject/ObjectKey.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyEditor/NumericPropertyEdit.h"
#include "PropertyEditor/DetailWidgetRow.h"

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
		auto ReadState() const -> TPropertyRead<T> { return Handle->Read<T>(); }
		auto Read() const -> std::optional<T> { return ReadState().Common(); }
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

	class FColorPropertyEdit : public TDiscretePropertyEdit<FLinearColor>
	{
	public:
		using TDiscretePropertyEdit::TDiscretePropertyEdit;
		DURINED_API auto ShowAlpha() const -> bool;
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
		FObjectPropertyEdit(std::shared_ptr<IPropertyHandle> InHandle, const FObjectPropertyBase& Field)
			: Handle(std::move(InHandle)), Leaf(&Field) {}
		auto GetMemberProperty() const -> const FProperty* { return Handle->GetMemberProperty(); }
		auto GetLeaf() const -> const FObjectPropertyBase* { return Leaf; }
		auto GetHandle() const -> const std::shared_ptr<IPropertyHandle>& { return Handle; }
		auto IsEditable() const -> bool { return Handle->IsEditable(); }
		DURINED_API auto ReadState() const -> TPropertyRead<FReferenceDisplay>;
		auto Read() const -> std::optional<FReferenceDisplay> { return ReadState().Common(); }
		DURINED_API auto Submit(const FReferenceValue& Value, std::string& Error) -> bool;
		DURINED_API auto Load(std::string& Error) const -> bool;

	private:
		std::shared_ptr<IPropertyHandle> Handle;
		const FObjectPropertyBase* Leaf;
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

	struct FDetailPropertyBinding
	{
		using FBinding = std::variant<std::shared_ptr<FNumericPropertyEdit>, std::shared_ptr<FBoolPropertyEdit>,
			std::shared_ptr<FColorPropertyEdit>, std::shared_ptr<FEnumPropertyEdit>, std::shared_ptr<FObjectPropertyEdit>,
			std::shared_ptr<FNamePropertyEdit>, std::shared_ptr<FStringPropertyEdit>, std::shared_ptr<FCollectionPropertyEdit>>;
		FDetailPropertyBinding(DObject& InOwner, std::string_view InLabel, FBinding InBinding);
		auto GetMemberProperty() const -> const FProperty*
		{
			return std::visit([](const auto& Edit) { return Edit->GetMemberProperty(); }, Binding);
		}
		auto GetHandle() const -> std::shared_ptr<IPropertyHandle>
		{
			return std::visit([](const auto& Edit) { return Edit->GetHandle(); }, Binding);
		}
		std::string Label;
		std::string ToolTip;
		FBinding Binding;
		// Parent of each inline axis, or the first channel of a color editor.
		std::shared_ptr<IPropertyHandle> StructHandle;
		TWeakObjectPtr<DObject> Owner;
	};
}
