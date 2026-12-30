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
	}
	class FDetailLayoutBuilderImpl;
	class FDetailItemNode;
	class FDetailIntersection;

	// One generation scope per sibling list. Fixed slots cannot cross layout groups.
	struct FDetailNodeGeneration
	{
		const FDetailIntersection& Selection;
		std::span<const FDetailTreeNode* const> Matches;
		std::vector<const FDetailItemNode*> FixedSlots;
		auto FlushFixed() -> void;
	};

	// Stores category presentation and forwards its rows to the host layout.
	class FDetailCategoryImpl final : public IDetailCategoryBuilder, public FDetailTreeNode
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
		std::vector<FDetailCategoryImpl*> Path;
		auto GetNodeType() const -> EDetailNodeType override { return EDetailNodeType::Category; }
		auto GetGroup() const -> FDetailGroup override { return {"Category:" + Name, Label, bInitiallyCollapsed}; }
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

	using FDetailLayoutCustomization = std::variant<std::monostate, std::shared_ptr<FDetailPropertyRow>, FCustomRow, FFunctionGroup, FChildLayoutRow>;

	class FDetailItemNode final : public FDetailTreeNode
	{
	public:
		explicit FDetailItemNode(std::weak_ptr<PropertyEditor::FRootPropertyNodeList> InRoots) : Roots(InRoots) {}
		FDetailItemNode(std::weak_ptr<PropertyEditor::FRootPropertyNodeList> InRoots, const FDetailCategoryImpl* InCategory, std::string_view Keywords, FDetailLayoutCustomization InContent)
			: Category(InCategory), SearchText(Keywords), Content(std::move(InContent)), Roots(InRoots) {}

		auto GetNodeType() const -> EDetailNodeType override
		{
			return std::holds_alternative<FChildLayoutRow>(Content) ? EDetailNodeType::Object : EDetailNodeType::Item;
		}
		auto GetRow() const -> std::shared_ptr<IDetailPropertyRow> override
		{
			if (auto* Row = std::get_if<std::shared_ptr<FDetailPropertyRow>>(&Content)) return *Row;
			return {};
		}
		auto GetWidgetRow() const -> const FDetailWidgetRow* override;
		auto GetObject() const -> DObject* override;
		auto GetGroup() const -> FDetailGroup override;

		auto GetPropertyBinding() const -> const PropertyEditor::FDetailPropertyBinding* override
		{
			return Editor ? &*Editor : nullptr;
		}
		auto FilterNode(const FDetailFilter& Filter) -> void override;
		auto GenerateWidgetForTableView(const std::shared_ptr<MTableViewBase>& OwnerTable, bool AllowFavorites)
			-> std::shared_ptr<MDetailTableRowBase> override;
		auto IsHeadingCell() const -> bool { return bCollectionHeader; }
		bool Starred = false;
		auto RefreshPermission(uint64 Epoch) -> bool;
		auto MakeValue(const std::shared_ptr<MDetailTableRowBase>& Row, size_t Depth,
			const FDetailGroup* Group, bool AllowFavorites) -> std::shared_ptr<MWidget>;
		auto ResetGeneratedContent() const -> void;
		auto GetRebuildRevision() const -> uint64 override { return RebuildRevision; }
		auto RequestRebuildChildren() const -> void override;
		auto GenerateChildren(FDetailNodeGeneration& Generation) const -> void override;

		const FDetailCategoryImpl* Category = nullptr;
		std::string SearchText;
		FDetailLayoutCustomization Content;
		mutable std::string_view ChildFilter;

	private:
		friend class FDetailTreeNode;
		friend struct FDetailNodeGeneration;
		auto RefreshSubtree() const -> void;
		auto AddChild() const -> FDetailItemNode&;
		auto AddPropertyChild(DObject& Owner, const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			std::string_view Label, std::string_view Filter, size_t Depth) const -> FDetailItemNode*;
		auto GenerateFixedArray(DObject& Owner, const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			std::string_view Filter, size_t Depth, const IDetailPropertyRow* Placement) const -> void;
		auto GenerateProperty(DObject& Owner, const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			std::string_view Label, std::string_view Filter, size_t Depth) const -> void;
		std::weak_ptr<PropertyEditor::FRootPropertyNodeList> Roots;
		struct FGeneration
		{
			std::vector<const FDetailTreeNode*> Matches;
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
		auto GenerateStructChildren() const -> void;
		mutable FDetailGroup PropertyGroup;
		bool bCollectionHeader = false;
		std::shared_ptr<PropertyEditor::FCollectionPropertyEdit> ElementActions;
		mutable std::optional<PropertyEditor::FDetailPropertyBinding> Editor;
		mutable std::optional<uint64> PermissionEpoch;
		EPropertyEditState EditState = EPropertyEditState::ReadOnly;
		bool bPermissionChanged = false;
		mutable std::unique_ptr<FDetailWidgetRow> CustomWidget;
	};
}
