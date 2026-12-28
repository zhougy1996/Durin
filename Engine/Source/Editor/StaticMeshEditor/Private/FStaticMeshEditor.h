#pragma once

#include "CoreMinimal.h"

#include "Toolkits/MonaAssetEditorToolkit.h"
#include "StaticMeshEditorAPI.h"
#include "StaticMesh/StaticMesh.h"
#include "DObject/ObjectKey.h"
#include "Widgets/StaticMeshPreview.h"

namespace Durin::StaticMeshEditor
{
	// Hosts read-only StaticMesh inspection and previews.
	class FStaticMeshEditor final : public FMonaAssetEditorToolkit
	{
	public:
		auto OnResourceIdRemapped(std::string_view Source, std::string_view Destination) -> void override;
		FStaticMeshEditor();
		STATICMESHEDITOR_API ~FStaticMeshEditor() override;
		STATICMESHEDITOR_API auto OnClose() -> void override;
		STATICMESHEDITOR_API auto GetToolkitId() const -> const FAssetEditorToolkitId& override;
		STATICMESHEDITOR_API auto OnOpenAsset(DObject& Object) -> bool override;
		STATICMESHEDITOR_API auto OnCloseAsset(DObject& Object) -> void override;
		auto CreatePanels() -> FAssetEditorPanels override;
		auto Tick(float DeltaSeconds) -> void override;
		auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override;
		STATICMESHEDITOR_API auto ResetLayout() -> void override;
	protected:
		auto CanEditAssets() const -> bool override { return false; }

	private:
		struct FMeshPreviewState
		{
			std::shared_ptr<FStaticMeshPreview> Preview;
			uint32 SelectedLOD = 0;
			bool bShowStats = true;
			uint64 PreviewId = 0;
		};

		auto CurrentState() -> FMeshPreviewState*;
		auto UpdateStatistics(FMeshPreviewState& State, const DStaticMesh& Mesh) -> void;
		FObjectKey PresentedMesh;
		FStaticMeshRenderResourceStatus PresentedResources;
		std::unordered_map<std::string, FMeshPreviewState> MeshPreviews;
		std::weak_ptr<FStaticMeshPreview> VisiblePreview;
		std::shared_ptr<MBorder> Canvas, LODPicker;
		std::shared_ptr<MLabel> Message, Statistics;
		std::shared_ptr<MCheckBox> Wireframe, ShowStats;
		std::shared_ptr<MComboBox> LOD;
		uint32 LODCount = 0;
	};
}
