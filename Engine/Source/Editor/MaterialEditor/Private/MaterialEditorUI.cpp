#include "MaterialEditorUI.h"

#include "Asset/Load.h"
#include "DObject/Class.h"
#include "FMaterialEditor.h"
#include "Materials/MaterialFunction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "Widgets/MaterialParameterPanelModel.h"

namespace Durin::MaterialEditor
{
	static auto FindOrAddGroup(
		FMaterialParameterGroup& Parent,
		std::string_view Label,
		std::string Path
	) -> FMaterialParameterGroup&
	{
		const auto Existing = std::ranges::find(Parent.Children, Path, &FMaterialParameterGroup::Path);
		if (Existing != Parent.Children.end()) return *Existing;
		return Parent.Children.emplace_back(std::string(Label), std::move(Path));
	}

	auto AddParameterToGroupTree(
		FMaterialParameterGroup& Root,
		const FMaterialParameterPanelEntry& Entry,
		size_t EntryIndex
	) -> void
	{
		if (!Entry.Definition || Entry.Definition->GroupName.IsNone())
		{
			Root.EntryIndices.push_back(EntryIndex);
			return;
		}

		const std::string GroupName = Entry.Definition->GroupName.ToString();
		FMaterialParameterGroup* Group = &Root;
		std::string Path;
		for (size_t Begin = 0; Begin < GroupName.size();)
		{
			const size_t End = GroupName.find('/', Begin);
			const std::string_view Label(GroupName.data() + Begin,
				(End == std::string::npos ? GroupName.size() : End) - Begin);
			if (!Label.empty())
			{
				if (!Path.empty()) Path += '/';
				Path += Label;
				Group = &FindOrAddGroup(*Group, Label, Path);
			}
			if (End == std::string::npos) break;
			Begin = End + 1;
		}
		Group->EntryIndices.push_back(EntryIndex);
	}

	auto OpenReferencedMaterialAsset(FAssetEditorToolkit& Toolkit, std::string_view Path, std::string_view ClassName) -> bool
	{
		auto* Editors = Toolkit.GetAssetEditorSubsystem();
		FSoftObjectPath Target;
		return Editors && Toolkit.IsEditorOpen() && FSoftObjectPath::TryCreate(Path, Target)
			&& Editors->OpenAssets({.AssetEditors = Editors, .Assets = {{Target, std::string(ClassName)}},
				.OpenMethod = Toolkit.GetOpenMethod(), .ToolkitMode = Toolkit.GetToolkitMode()});
	}

	auto NavigateToFunctionNode(FAssetEditorToolkit& From, std::string_view Resource, const FGuid& NodeId) -> bool
	{
		if (!OpenReferencedMaterialAsset(From, Resource, DMaterialFunction::StaticClass()->GetQualifiedName().ToString())) return false;
		FSoftObjectPath Path;
		if (!FSoftObjectPath::TryCreate(Resource, Path)) return false;
		auto* Source = LoadObject<DMaterialFunction>(Path);
		auto* Editors = From.GetAssetEditorSubsystem();
		if (!Source || !Editors) return false;
		for (auto* Instance : Editors->FindEditorsForAsset(Source))
		{
			if (!Instance->IsPrimaryEditor() || Instance->GetOpenMethod() != From.GetOpenMethod()) continue;
			const auto* Owner = dynamic_cast<DAssetEditor*>(Instance);
			const auto Toolkit = Owner ? std::dynamic_pointer_cast<FMaterialEditor>(Owner->GetToolkit()) : nullptr;
			if (!Toolkit || Toolkit->GetToolkitMode() != From.GetToolkitMode()) continue;
			return Toolkit->NavigateToNode(NodeId);
		}
		return false;
	}

}
