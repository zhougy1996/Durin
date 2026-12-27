#include "Widgets/MMaterialParameterCollectionEditor.h"
#include "Materials/MaterialParameterCollection.h"

namespace Durin::MaterialEditor
{
	auto MMaterialParameterCollectionEditor::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		static const FAssetEditorToolkitId Type("MaterialParameterCollectionEditor");
		return Type;
	}

	auto MMaterialParameterCollectionEditor::OnOpenAsset(DObject& Object) -> bool
	{
		return Cast<DMaterialParameterCollection>(&Object) != nullptr;
	}

	auto MMaterialParameterCollectionEditor::DescribeAsset(DObject& Asset) -> std::string
	{
		auto& Collection = *Cast<DMaterialParameterCollection>(&Asset);
		const auto Layout = Collection.BuildLayout();
		if (!Layout) return Layout.error().Message;
		return std::format("{} / {} declarations (unique names, ignoring case)    {} uniform bytes    Schema {}    Defaults {}",
			Collection.GetDeclarations().size(), MaterialParameterCollectionMaxDeclarationCount,
			Layout->UniformLayout.UniformPayloadSize, Collection.GetSchemaRevision(), Collection.GetDefaultsRevision());
	}
}
