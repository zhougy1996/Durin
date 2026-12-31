#pragma once

#include "PropertyEditor/IDetailTreeNode.h"

namespace Durin
{
	class FDetailTreeNode;
	class FDetailWidgetRow;
	class MDetailTableRowBase;
	class MTableViewBase;
	class MDetailsViewBase;
	struct FDetailFilter;
	struct FDetailNodeGeneration;
	namespace PropertyEditor { struct FDetailPropertyBinding; }
	using FDetailNodeList = std::vector<std::shared_ptr<FDetailTreeNode>>;
	enum class ENodeVisibility : uint8 { Visible, HiddenDueToFiltering, ForcedHidden };

	class FDetailTreeNode : public IDetailTreeNode, public std::enable_shared_from_this<FDetailTreeNode>
	{
	public:
		DURINED_API auto GetNodeName() const -> FName override;
		DURINED_API auto CreatePropertyHandle() const -> std::shared_ptr<PropertyEditor::IPropertyHandle> override;
		auto GetInitiallyCollapsed() const -> bool override { return GetGroup().bInitiallyCollapsed; }
		auto GetRow() const -> std::shared_ptr<IDetailPropertyRow> override { return {}; }
		auto GetChildren(FDetailTreeNodes& Out, bool Ignore = false) const -> void override { AppendChildren(Out, Ignore); }
		auto GetChildren(FDetailNodeList& Out, bool Ignore = false) const -> void { AppendChildren(Out, Ignore); }
		virtual auto GetGroup() const -> FDetailGroup { return {}; }
		virtual auto GetObject() const -> DObject* { return nullptr; }
		virtual auto GetWidgetRow() const -> const FDetailWidgetRow* { return nullptr; }
		virtual auto GetPropertyBinding() const -> const PropertyEditor::FDetailPropertyBinding* { return nullptr; }
		virtual auto GetRebuildRevision() const -> uint64 { return 0; }
		auto RequestRebuildChildren() const -> void override;
		virtual auto GenerateChildren(FDetailNodeGeneration& Generation) const -> void;
		virtual auto FilterNode(const FDetailFilter& Filter) -> void;
		auto GetVisibility() const -> ENodeVisibility { return Visibility; }
		auto ShouldShowOnlyChildren() const -> bool { return GetNodeType() == EDetailNodeType::Object && GetGroup().Id.empty(); }
		auto ShouldBeExpanded() const -> bool;
		auto IsFavoriteGroup() const -> bool;
		auto OnItemExpansionChanged(bool Expanded, bool Save) -> void;
		virtual auto GenerateWidgetForTableView(const std::shared_ptr<MTableViewBase>& OwnerTable, bool AllowFavorites)
			-> std::shared_ptr<MDetailTableRowBase>;

		auto MatchesSearch() const -> bool { return bMatchesSearch; }
		auto GetAllChildren() const -> const FDetailNodeList& { return Children; }

	protected:
		friend class FDetailLayoutBuilderImpl;
		friend class FDetailItemNode;
		friend class MDetailsViewBase;
		friend struct FDetailLayoutData;
		// The builder owns declaration order. Filtering selects references to those same nodes.
		bool bMatchesSearch = true;
		std::string EmptyMessage;
		mutable FDetailNodeList Children;
		mutable FDetailNodeList FilteredChildren;
		std::weak_ptr<FDetailTreeNode> Parent;
		std::weak_ptr<MDetailsViewBase> View;
		mutable bool bRebuildRow = false;
		std::vector<std::string> ExpansionPath;
		ENodeVisibility Visibility = ENodeVisibility::Visible;

	private:
		template<typename List>
		auto AppendChildren(List& Out, bool Ignore) const -> void
		{
			const auto& Source = Ignore ? Children : FilteredChildren;
			Out.insert(Out.end(), Source.begin(), Source.end());
		}
	};
}
