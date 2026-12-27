#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/EditorFunctionAction.h"

namespace Durin
{
	class FDetailLayoutBuilderImpl;

	class FDetailTreeNode : public IDetailTreeNode
	{
	public:
		auto GetChildren() const -> FDetailTreeNodes override { return {}; }
		auto GetRow() const -> const IDetailPropertyRow* override { return nullptr; }
		auto GetWidgetRow() const -> const FDetailWidgetRow* override { return nullptr; }
		auto GetObject() const -> DObject* override { return nullptr; }
		auto GetGroup() const -> FDetailGroup override { return {}; }
		auto GetChildFilter() const -> std::string_view override { return {}; }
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

	class FDetailItemNode final : public FDetailTreeNode
	{
	public:
		using FContent = std::variant<FDetailPropertyRow, FCustomRow, FFunctionGroup, FChildLayoutRow>;
		FDetailItemNode(const FDetailCategoryImpl* InCategory, std::string_view Keywords, FContent InContent)
			: Category(InCategory), SearchText(Keywords), Content(std::move(InContent)) {}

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

		const FDetailCategoryImpl* Category;
		std::string SearchText;
		FContent Content;
		mutable std::string_view ChildFilter;
	};
}
