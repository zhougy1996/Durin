#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/EditorFunctionAction.h"
#include "PropertyEditor/RetainedPropertyLayout.h"

namespace Durin
{
	namespace PropertyEditor
	{
		struct FRootPropertyNodeList;
		struct FDetailRowInstance;
		class MDetailGroupRow;
	}
	class FDetailLayoutBuilderImpl;
	class FDetailItemNode;
	class FDetailIntersection;

	// One generation scope per sibling list. Fixed slots cannot cross layout groups.
	struct FDetailNodeGeneration
	{
		const FDetailIntersection& Selection;
		FDetailTreeNodes Matches;
		std::vector<const FDetailItemNode*> FixedSlots;
		auto FlushFixed() -> void;
	};

	class FDetailLayoutNode : public IDetailTreeNode
	{
	public:
		auto RequestRebuildChildren() const -> void override;
		auto GenerateChildren(FDetailNodeGeneration& Generation) const -> void override;
		auto GetPropertyEditor() const -> const PropertyEditor::FRetainedPropertyRow* override { return nullptr; }
		auto GenerateWidgetForTableView(PropertyEditor::FDetailRowContext& Context) const -> void override;
		auto GetChildren() const -> FDetailTreeNodes override { return {}; }
		auto GetRow() const -> const IDetailPropertyRow* override { return nullptr; }
		auto GetWidgetRow() const -> const FDetailWidgetRow* override { return nullptr; }
		auto GetObject() const -> DObject* override { return nullptr; }
		auto GetGroup() const -> FDetailGroup override { return {}; }
		auto GetChildFilter() const -> std::string_view override { return {}; }

	protected:
		mutable std::weak_ptr<PropertyEditor::MDetailGroupRow> GroupWidget;
	};

	// Stores category presentation and forwards its rows to the host layout.
	class FDetailCategoryImpl final : public IDetailCategoryBuilder, public FDetailLayoutNode
	{
	public:
		FDetailCategoryImpl(FDetailLayoutBuilderImpl& InOwner, std::string_view InName, std::string_view InLabel,
			const FDetailCategoryImpl* Parent)
			: Owner(InOwner), Name(InName), Label(InLabel)
		{
			if (Parent) Path = Parent->Path;
			Path.push_back(this);
		}
		auto AddProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			const FDetailPropertyOptions& Options, std::string_view SearchKeywords) -> bool override;
		auto AddCustomRow(std::string_view SearchKeywords, FDetailRowSearchKeywords DynamicKeywords = {}) -> FDetailWidgetRow& override;
		auto AddFunction(const DFunction& Function) -> void override;
		auto SetSortOrder(int32 InOrder) -> void override;
		auto SetInitiallyCollapsed(bool bCollapsed) -> void override { bInitiallyCollapsed = bCollapsed; }
		FDetailLayoutBuilderImpl& Owner;
		std::string Name;
		std::string Label;
		std::vector<const FDetailCategoryImpl*> Path;
		auto GetNodeType() const -> EDetailNodeType override { return EDetailNodeType::Category; }
		auto GetGroup() const -> FDetailGroup override { return {"Category:" + Name, Label, bInitiallyCollapsed}; }
		auto GetChildren() const -> FDetailTreeNodes override { return FilteredChildren; }
		mutable std::vector<const IDetailTreeNode*> FilteredChildren;
		int32 SortOrder = 0;
		bool bInitiallyCollapsed = false;
	};

	struct FFunctionButton
	{
		FEditorFunctionRequest Request;
		std::string Label;
	};

	struct FFunctionGroup
	{
		std::shared_ptr<std::vector<FFunctionButton>> Buttons = std::make_shared<std::vector<FFunctionButton>>();
		FDetailWidgetRow Widget;
		auto Add(DObject& Owner, FFunctionButton Button) -> void;
	};

	struct FDetailPropertyRow final : IDetailPropertyRow
	{
		FDetailPropertyRow(DObject* InObject, FProperty* InProperty, uint32 Index, FDetailPropertyOptions InOptions,
			std::shared_ptr<PropertyEditor::IPropertyHandle> InHandle)
			: Object(InObject), Property(InProperty), ArrayIndex(Index), Options(std::move(InOptions)), Handle(std::move(InHandle)) {}

		auto GetPropertyHandle() const -> std::shared_ptr<PropertyEditor::IPropertyHandle> override { return Handle; }
		auto GetArrayIndex() const -> uint32 override { return ArrayIndex; }
		auto GetOptions() const -> const FDetailPropertyOptions& override { return Options; }
		DObject* Object;
		FProperty* Property;
		uint32 ArrayIndex;
		FDetailPropertyOptions Options;
		std::shared_ptr<PropertyEditor::IPropertyHandle> Handle;
	};

	struct FCustomRow
	{
		DObject* Owner;
		FDetailWidgetRow Widget;
		FDetailRowSearchKeywords DynamicKeywords;
	};

	struct FChildLayoutRow
	{
		std::shared_ptr<FDetailLayoutBuilderImpl> Layout;
		std::string GroupLabel;
	};

	class FDetailItemNode final : public FDetailLayoutNode
	{
	public:
		using FContent = std::variant<std::monostate, FDetailPropertyRow, FCustomRow, FFunctionGroup, FChildLayoutRow>;
		explicit FDetailItemNode(PropertyEditor::FRootPropertyNodeList& InRoots) : Roots(InRoots) {}
		FDetailItemNode(PropertyEditor::FRootPropertyNodeList& InRoots, const FDetailCategoryImpl* InCategory, std::string_view Keywords, FContent InContent)
			: Category(InCategory), SearchText(Keywords), Content(std::move(InContent)), Roots(InRoots) {}

		auto GetNodeType() const -> EDetailNodeType override
		{
			return std::holds_alternative<FChildLayoutRow>(Content) ? EDetailNodeType::Object : EDetailNodeType::Item;
		}
		auto GetChildren() const -> FDetailTreeNodes override;
		auto GetRow() const -> const IDetailPropertyRow* override { return std::get_if<FDetailPropertyRow>(&Content); }
		auto GetWidgetRow() const -> const FDetailWidgetRow* override;
		auto GetObject() const -> DObject* override;
		auto GetGroup() const -> FDetailGroup override;
		auto GetChildFilter() const -> std::string_view override { return ChildFilter; }

		auto GetPropertyEditor() const -> const PropertyEditor::FRetainedPropertyRow* override
		{
			return Editor ? &*Editor : nullptr;
		}
		auto GenerateWidgetForTableView(PropertyEditor::FDetailRowContext& Context) const -> void override;
		auto ResetGeneratedContent() const -> void;
		auto GetRebuildRevision() const -> uint64 override { return RebuildRevision; }
		auto RequestRebuildChildren() const -> void override;
		auto GenerateChildren(FDetailNodeGeneration& Generation) const -> void override;

		const FDetailCategoryImpl* Category = nullptr;
		std::string SearchText;
		FContent Content;
		mutable std::string_view ChildFilter;

	private:
		friend struct FDetailNodeGeneration;
		auto RefreshSubtree() const -> void;
		auto GeneratePropertyWidget(PropertyEditor::FDetailRowContext& Context) const -> void;
		auto GenerateCustomWidget(PropertyEditor::FDetailRowContext& Context) const -> void;
		auto AddChild() const -> FDetailItemNode&;
		auto AddPropertyChild(DObject& Owner, const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			std::string_view Label, std::string_view Filter, size_t Depth) const -> FDetailItemNode*;
		auto GenerateFixedArray(DObject& Owner, const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			std::string_view Filter, size_t Depth, const IDetailPropertyRow* Placement) const -> void;
		auto GenerateProperty(DObject& Owner, const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			std::string_view Label, std::string_view Filter, size_t Depth) const -> void;
		PropertyEditor::FRootPropertyNodeList& Roots;
		struct FGeneration
		{
			std::vector<const IDetailTreeNode*> Matches;
			std::string Filter;
			std::vector<const FDetailItemNode*> Slots;
			uint64 Revision = 0;
			bool Rebuild = true;
		};
		// A generated branch can refresh itself without regenerating its enclosing struct.
		struct FBranch
		{
			TWeakObjectPtr<DObject> Owner;
			std::shared_ptr<PropertyEditor::IPropertyHandle> Handle;
			std::string Label;
			std::string Filter;
			size_t Depth;
			std::shared_ptr<PropertyEditor::FCollectionPropertyEdit> Count;
		};
		mutable uint64 RebuildRevision = 0;
		mutable std::unique_ptr<FBranch> Branch;
		mutable std::unique_ptr<FGeneration> Generated;
		auto ResolveHandle() const -> std::shared_ptr<PropertyEditor::IPropertyHandle>;
		auto ClearChildren() const -> void;
		auto GenerateStructChildren(const DStruct* Type) const -> void;
		mutable std::weak_ptr<PropertyEditor::FDetailRowInstance> Widget;
		mutable FDetailGroup PropertyGroup;
		bool bArrayHeader = false;
		std::shared_ptr<PropertyEditor::FCollectionPropertyEdit> ElementActions;
		mutable std::optional<PropertyEditor::FRetainedPropertyRow> Editor;
		mutable std::unique_ptr<FDetailWidgetRow> CustomWidget;
		mutable std::vector<std::unique_ptr<FDetailItemNode>> Children;
		mutable std::vector<const IDetailTreeNode*> ChildNodes;
	};
}
