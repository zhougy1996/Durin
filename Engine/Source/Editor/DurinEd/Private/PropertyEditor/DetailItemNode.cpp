#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/DetailLayoutNode.h"
#include "PropertyEditor/ObjectPropertyNode.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyEditor/StructPropertyChildren.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Property.h"

namespace Durin
{
	using namespace PropertyEditor;
	namespace
	{
		auto BindScalar(const std::shared_ptr<IPropertyHandle>& Handle) -> std::optional<FDetailPropertyBinding::FBinding>
		{
			const auto* Property = Handle->GetProperty();
			if (!Property) return {};
			FDetailPropertyBinding::FBinding Binding;
			using DurinCodeGen::EPropertyGenFlags;
			if ((Property->GetKind() == EPropertyGenFlags::Object || Property->GetKind() == EPropertyGenFlags::SoftObject
				|| Property->GetKind() == EPropertyGenFlags::WeakObject) && Property->GetReferencedClass())
				Binding = std::make_shared<FObjectPropertyEdit>(Handle, *Property);
			else if (Property->GetKind() == EPropertyGenFlags::Enum)
			{
				const auto* Enum = static_cast<const FEnumProperty*>(Property)->GetEnum();
				if (!Enum || Enum->GetValues().empty()) return {};
				Binding = std::make_shared<FEnumPropertyEdit>(Handle, *Property);
			}
			else if (Property->GetKind() == EPropertyGenFlags::Bool)
				Binding = std::make_shared<FBoolPropertyEdit>(Handle, *Property);
			else if (Property->GetKind() == EPropertyGenFlags::String)
				Binding = std::make_shared<FStringPropertyEdit>(Handle, *Property);
			else if (Property->GetKind() == EPropertyGenFlags::Name)
				Binding = std::make_shared<FNamePropertyEdit>(Handle, *Property);
			// Multi-selection keeps per-channel editing so distinct alpha values survive RGB changes.
			else if (GetChildStruct(*Property) == Z_Construct_DStruct_FLinearColor() && Handle->GetNumPerObjectValues() == 1)
				Binding = std::make_shared<FColorPropertyEdit>(Handle, *Property);
			else if (auto Numeric = FNumericPropertyEdit::BindScalar(Handle))
				Binding = std::move(Numeric);
			else return {};

			return Binding;
		}
	}

	auto FDetailItemNode::AddChild() const -> FDetailItemNode&
	{
		auto Child = std::make_shared<FDetailItemNode>(Roots);
		Children.push_back(Child);
		return *Child;
	}

	auto FDetailItemNode::ClearChildren() const -> void
	{
		bRebuildRow = true;
		Children.clear();
		FilteredChildren.clear();
		Editor.reset();
		PermissionEpoch.reset();
		Branch.reset();
		CustomWidget.reset();
		PropertyGroup = {};
	}

	auto FDetailItemNode::ResetGeneratedContent() const -> void
	{
		Generated.reset();
		ClearChildren();
	}

	auto FDetailItemNode::RequestRebuildChildren() const -> void
	{
		if (GetNodeType() == EDetailNodeType::Object)
			return FDetailTreeNode::RequestRebuildChildren();
		++RebuildRevision;
		if (auto Root = Roots.lock()) Root->bRebuildRequested = true;
	}

	auto FDetailItemNode::ResolveHandle() const -> std::shared_ptr<IPropertyHandle>
	{
		if (Generated->Matches.size() == 1) return GetRow()->GetPropertyHandle();
		std::vector<std::shared_ptr<IPropertyHandle>> Handles;
		for (auto* Item : Generated->Matches) Handles.push_back(Item->GetRow()->GetPropertyHandle());
		return FPropertyHandleBase::Combine(Handles);
	}

	auto FDetailItemNode::RefreshSubtree() const -> void
	{
		// Generated descendants belong to one placement. Layout nodes can be matched
		// by several owners and keep their monotonic request revisions.
		const bool Requested = !Generated && std::exchange(RebuildRevision, 0) != 0;
		if (Branch && (Requested || (Branch->Count && !Branch->Count->Read())))
		{
			const auto Source = std::move(Branch);
			ClearChildren();
			if (auto* Owner = Source->Owner.Get())
				GenerateProperty(*Owner, Source->Handle, Source->Label, Source->Filter, Source->Depth);
			return;
		}
		if (Requested)
		{
			bRebuildRow = true;
		}
		for (const auto& Child : Children) static_cast<FDetailItemNode&>(*Child).RefreshSubtree();
	}

	auto FDetailNodeGeneration::FlushFixed() -> void
	{
		if (FixedSlots.empty()) return;
		const auto* First = FixedSlots.front();
		auto& Slots = First->Generated->Slots;
		if (Slots != FixedSlots || std::ranges::any_of(FixedSlots, [](auto* Slot) { return Slot->Generated->Rebuild; }))
		{
			for (auto* Slot : FixedSlots)
			{
				Slot->ClearChildren();
				Slot->Generated->Slots.clear();
				Slot->Generated->Rebuild = false;
				if (auto Handle = Slot->ResolveHandle())
					First->GenerateFixedArray(*Slot->GetObject(), Handle, Slot->ChildFilter, 0, Slot->GetRow().get());
			}
			Slots = FixedSlots;
		}
		else First->RefreshSubtree();
		FixedSlots.clear();
	}

	auto FDetailItemNode::GenerateChildren(FDetailNodeGeneration& Generation) const -> void
	{
		if (GetNodeType() == EDetailNodeType::Object) return FDetailTreeNode::GenerateChildren(Generation);
		auto* Owner = GetObject();
		if (Generation.Matches.empty() || !IsValid(Owner))
		{
			ResetGeneratedContent();
			return;
		}
		if (!Generated) Generated = std::make_unique<FGeneration>();
		uint64 Revision = 0;
		for (const auto* Match : Generation.Matches) Revision += Match->GetRebuildRevision();
		if (std::exchange(Generated->Revision, Revision) != Revision) Generated->Rebuild = true;
		const bool SameSelection = std::ranges::equal(Generated->Matches, Generation.Matches);
		if (SameSelection && Generated->Filter != ChildFilter && !Generated->Rebuild && Branch)
		{
			if (GetChildStruct(*Branch->Handle->GetProperty()) && !PropertyGroup.bInlineComponents
				&& Branch->Handle->GetProperty()->GetArrayDim() == 1)
			{
				Generation.FlushFixed();
				Generated->Filter = Branch->Filter = ChildFilter;
				GenerateStructChildren();
				return;
			}
		}
		if (!SameSelection || Generated->Filter != ChildFilter)
		{
			Generated->Matches.assign(Generation.Matches.begin(), Generation.Matches.end());
			Generated->Filter = ChildFilter;
			Generated->Rebuild = true;
		}
		const auto Row = GetRow();
		const auto* Field = Row ? Row->GetPropertyHandle()->GetProperty() : nullptr;
		if (Field && Field->GetArrayDim() > 1 && !Row->GetPropertyHandle()->GetIndexInArray() && !Field->HasValueAccessors())
		{
			auto& Slots = Generation.FixedSlots;
			if (!Slots.empty() && (Slots.front()->GetObject() != Owner ||
				Slots.front()->GetRow()->GetPropertyHandle()->GetProperty() != Field))
				Generation.FlushFixed();
			Slots.push_back(this);
			return;
		}
		Generation.FlushFixed();
		if (!std::exchange(Generated->Rebuild, false)) return RefreshSubtree();
		ClearChildren();
		if (Row)
		{
			if (!Field || Field->HasValueAccessors()) return;
			GenerateProperty(*Owner, ResolveHandle(), Row->GetOptions().Label, ChildFilter, 0);
			return;
		}
		const auto* Declaration = GetWidgetRow();
		if (!Declaration || !Declaration->HasContent()) return;
		if (Generation.Matches.size() == 1) CustomWidget = std::make_unique<FDetailWidgetRow>(*Declaration);
		else
		{
			std::vector<const FDetailWidgetRow*> Widgets;
			for (auto* Item : Generation.Matches) Widgets.push_back(Item->GetWidgetRow());
			CustomWidget = std::make_unique<FDetailWidgetRow>(FDetailWidgetRow::Combine(Widgets));
		}
		if (CustomWidget->HasContent()) CustomWidget->SetChildFilter(ChildFilter);
		else CustomWidget.reset();
	}

	auto FDetailItemNode::AddPropertyChild(DObject& Owner, const std::shared_ptr<IPropertyHandle>& Handle,
		std::string_view Label, std::string_view Filter, size_t Depth) const -> FDetailItemNode*
	{
		auto& Child = AddChild();
		Child.GenerateProperty(Owner, Handle, Label, Filter, Depth);
		if (Child.Editor || !Child.Children.empty()) return &Child;
		Children.pop_back();
		return nullptr;
	}

	auto FDetailItemNode::GenerateFixedArray(DObject& Owner, const std::shared_ptr<IPropertyHandle>& Handle,
		std::string_view Filter, size_t Depth, const IDetailPropertyRow* Placement) const -> void
	{
		const auto* Field = Handle->GetProperty();
		if (Children.empty())
		{
			auto Fixed = Handle->AsFixedArray();
			if (!Fixed) return;
			const auto Size = Fixed->GetSize();
			if (!Size) return;
			PropertyGroup = {"Fixed:" + Field->NamePrivate.ToString(), std::format("{} ({})", MakeMemberLabel(*Field), Size->Minimum),
				Field->GetMetaData("DefaultCollapsed") == "true"};
			auto& Summary = AddChild();
			Summary.bCollectionHeader = true;
			Summary.Editor.emplace(Owner, "Elements", std::make_shared<FCollectionPropertyEdit>(Handle, Fixed, *Size));
			if (!Placement)
			{
				for (uint64 Index = 0; Index < Size->Minimum; ++Index)
				{
					auto Element = Fixed->GetElement(Index);
					if (!Element) continue;
					const auto Slot = static_cast<uint32>(Element->GetIndexInArray().value());
					const auto Query = MatchesFixedSlot(*Field, Slot, Filter) ? std::string_view{} : Filter;
					AddPropertyChild(Owner, Element, MakePropertyLabel(*Field, Slot), Query, Depth + 1);
				}
			}
		}
		if (Placement)
			AddPropertyChild(Owner, static_cast<FPropertyHandleBase&>(*Handle).GetStaticArrayElement(Placement->GetArrayIndex()),
				Placement->GetOptions().Label, Filter, Depth + 1);
		if (Children.size() == 1) ClearChildren();
	}

	auto FDetailItemNode::GenerateProperty(DObject& Owner, const std::shared_ptr<IPropertyHandle>& Handle,
		std::string_view Label, std::string_view Filter, size_t Depth) const -> void
	{
		if (!Handle || Depth >= PropertyIdentityMaxDepth) return;
		const auto* Field = Handle->GetProperty();
		if (!Field) return;
		if (Field->GetArrayDim() > 1 && !Handle->GetIndexInArray())
		{
			Branch = std::make_unique<FBranch>(FBranch{&Owner, Handle, std::string(Label), std::string(Filter), Depth});
			return GenerateFixedArray(Owner, Handle, Filter, Depth, nullptr);
		}
		const bool Collapsed = Field->GetMetaData("DefaultCollapsed") == "true";
		if (!MatchesChildSearch(*Field, Filter, Depth)) return;
		using Kind = DurinCodeGen::EPropertyGenFlags;
		const bool IsMap = Field->GetKind() == Kind::Map;
		if (IsMap || Field->GetKind() == Kind::Array)
		{
			std::shared_ptr<IPropertyHandleCollection> Collection;
			if (IsMap) Collection = Handle->AsMap();
			else Collection = Handle->AsArray();
			if (!Collection) return;
			const auto Size = Collection->GetSize();
			if (!Size) return;
			PropertyGroup = {(IsMap ? "Map:" : "Array:") + Field->NamePrivate.ToString(), std::string(Label), Collapsed};
			auto Count = std::make_shared<FCollectionPropertyEdit>(Handle, Collection, *Size);
			Branch = std::make_unique<FBranch>(FBranch{&Owner, Handle, std::string(Label), std::string(Filter), Depth, Count});
			auto& Summary = AddChild();
			Summary.bCollectionHeader = true;
			const bool CommonKeys = IsMap && Handle->GetNumPerObjectValues() > 1;
			PropertyGroup.Label += Size->IsMixed() ? std::format(" ({}–{}, mixed)", Size->Minimum, Size->Maximum)
				: CommonKeys ? std::format(" ({} common keys)", Size->Minimum) : std::format(" ({})", Size->Minimum);
			Summary.Editor.emplace(Owner, CommonKeys ? "Common keys" : "Elements", Count);
			const uint64 CommonCount = Size->IsMixed() ? 0 : Size->Minimum;
			for (uint64 Index = 0; Index < CommonCount; ++Index)
			{
				const auto Element = Collection->GetElement(Index);
				if (!Element) continue;
				const auto Item = std::format("[{}]", Index);
				auto Actions = std::make_shared<FCollectionPropertyEdit>(Handle, Collection, *Size, Index);
				auto& Row = AddChild();
				if (IsMap)
				{
					Row.PropertyGroup = {"Entry:" + Item, Item};
					auto& Menu = Row.AddChild();
					Menu.bCollectionHeader = true;
					Menu.Editor.emplace(Owner, Item, std::move(Actions));
					Row.AddPropertyChild(Owner, Element->GetKeyHandle(), "Key", {}, Depth + 1);
					Row.AddPropertyChild(Owner, Element, "Value", Filter, Depth + 1);
				}
				else if (auto Binding = BindScalar(Element))
				{
					Row.Editor.emplace(Owner, Item, std::move(*Binding));
					Row.ElementActions = std::move(Actions);
				}
				else
				{
					Row.Editor.emplace(Owner, Item, std::move(Actions));
					AddPropertyChild(Owner, Element, Item, Filter, Depth + 1);
				}
			}
		}
		else if (auto Binding = BindScalar(Handle)) Editor.emplace(Owner, Label, std::move(*Binding));
		else if (const auto* Type = GetChildStruct(*Field))
		{
			PropertyGroup = {"Member:" + Field->NamePrivate.ToString() + ":" + std::string(Label),
				std::string(Label), Collapsed, IsVectorStruct(Type) || Type == FPropertyRotation::StaticStruct()};
			Branch = std::make_unique<FBranch>(FBranch{&Owner, Handle, std::string(Label), std::string(Filter), Depth});
			GenerateStructChildren();
		}
	}

	auto FDetailItemNode::GenerateStructChildren() const -> void
	{
		const auto& Handle = Branch->Handle;
		auto* Owner = Branch->Owner.Get();
		if (!Owner) return;
		std::unordered_map<const FProperty*, std::shared_ptr<FDetailItemNode>> Previous;
		for (auto& Node : Children)
		{
			auto Child = std::static_pointer_cast<FDetailItemNode>(Node);
			if (!Child->Branch && !Child->Editor) continue;
			const auto* Field = Child->Branch ? Child->Branch->Handle->GetProperty() : Child->Editor->GetHandle()->GetProperty();
			Previous.emplace(Field, std::move(Child));
		}
		Children.clear();
		FilteredChildren.clear();
		VisitStructChildren(*Handle->GetProperty(), Branch->Filter, [&](const FProperty& Child, std::string_view Query) {
			const auto It = Previous.find(&Child);
			if (It != Previous.end())
			{
				auto& Old = It->second;
				if ((!Old->Branch && Query.empty()) || (Old->Branch && Old->Branch->Filter == Query))
				{
					Old->RefreshSubtree();
					Children.push_back(std::move(Old));
					return false;
				}
			}
			auto* Channel = AddPropertyChild(*Owner, Handle->GetChildHandle(Child.NamePrivate), MakeMemberLabel(Child), Query, Branch->Depth + 1);
			if (Channel && Channel->Editor && PropertyGroup.bInlineComponents)
			{
				Channel->Editor->StructHandle = Handle;
			}
			return false;
		});
	}
}
