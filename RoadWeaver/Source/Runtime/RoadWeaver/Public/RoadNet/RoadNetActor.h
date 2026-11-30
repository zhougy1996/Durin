#pragma once

#include "CoreMinimal.h"

#include "Engine/Actor.h"
#include "DObject/WeakObjectPtr.h"
#include "RoadNet/RoadSurface.h"
#include "RoadNetActor.gen.h"

namespace Durin { class DStaticMesh; class DLevelStreaming; }

namespace Durin::RoadNet
{
	// Validates reflected placement and signals changes through the native construction path.
	DCLASS()
	class DRoadSceneRoot : public DSceneComponent
	{
		GENERATED_BODY()
	public:
		ROADWEAVER_API auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError> override;
	protected:
		ROADWEAVER_API auto OnUpdateTransform() -> void override;
	};

	// Owns transient constant-width previews of one asset; source graph editing remains on DRoadNet.
	DCLASS(DisplayName = "Road Net Preview", DefaultObjectName = "RoadNetPreview")
	class ARoadNetActor : public AActor
	{
		GENERATED_BODY()
	public:
		ROADWEAVER_API explicit ARoadNetActor(const FObjectInitializer& ObjectInitializer);
		// Stream a pre-sectioned network with its spatial actor bounds.
		DPROPERTY(Category = "Road", Edit)
		bool bStreamAsWholeActor = false;
		ROADWEAVER_API auto SetRoadNet(DRoadNet* Asset) -> void;
		ROADWEAVER_API auto SetPreviewMesh(DStaticMesh* Mesh) -> void;
		auto GetRoadNet() const -> DRoadNet* { return RoadNet.Get(); }
		ROADWEAVER_API auto BeginDestroy() -> void override;
		ROADWEAVER_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		auto GetGenerationState() const -> const std::string& { return GenerationState; }
		auto GetDiagnostic() const -> const std::string& { return Diagnostic; }
		auto GetAlignments() const -> const std::vector<std::shared_ptr<const FRoadAlignment>>& { return Alignments; }

	protected:
		ROADWEAVER_API auto OnConstruction(const FTransform& Transform) -> void override;
		auto RequiresConstructionOnPIEDuplicate() const -> bool override { return true; }

	private:
		friend class FRoadPartitionFragments;
		auto BindAsset() -> void;
		DPROPERTY(Category = "Road", Edit)
		TObjectPtr<DRoadNet> RoadNet;

		DPROPERTY(Category = "Preview", Edit)
		TObjectPtr<DStaticMesh> PreviewMesh;

		// Last construction result: Empty, Ready, or Error. Failure discards all generated preview output.
		DPROPERTY(Category = "Diagnostics", Edit, ReadOnly, Transient)
		std::string GenerationState = "Empty";

		DPROPERTY(Category = "Diagnostics", Edit, ReadOnly, Transient)
		std::string Diagnostic;

		TWeakObjectPtr<DRoadNet> BoundAsset;
		uint64 ListenerId = 0;
		std::vector<std::shared_ptr<const FRoadAlignment>> Alignments;
	};
}
