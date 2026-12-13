#include "RoadNet/RoadPropertyEditValidation.h"
#include "RoadNet/RoadNetActor.h"
#include "RoadPreviewIntervals.h"

#include "Components/SplineMeshComponent.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/Property.h"
#include "StaticMesh/StaticMesh.h"
#include "Math/Operations.h"

namespace Durin::RoadNet
{
	auto DRoadSceneRoot::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::PreEditChangeProperty(Proposal); !Result) return Result;
		if (Proposal.MemberProperty && IsRelativeTransformProperty(Proposal.MemberProperty->NamePrivate)
			&& Proposal.DraftRootProperty == Proposal.MemberProperty && Proposal.DraftRootContainer)
		{
			FTransform Placement = GetRelativeTransform();
			const auto* Property = Proposal.DraftRootProperty;
			if (Property->NamePrivate == FName("RelativeRotation"))
				Placement.Rotation = *Property->ContainerPtrToValuePtr<FQuat>(Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
			else
			{
				const auto& Value = *Property->ContainerPtrToValuePtr<FVector3>(Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
				if (Property->NamePrivate == FName("RelativeLocation")) Placement.Translation = Value;
				else Placement.Scale3D = Value;
			}
			const auto Validation = ValidateRoadPlacement(Placement);
			if (!Validation)
			{
				return RejectRoadPropertyEdit(*this, Proposal, Validation.Error);
			}
		}
		return {};
	}

	auto DRoadSceneRoot::OnUpdateTransform() -> void
	{
		Super::OnUpdateTransform();
		auto* Actor = Cast<ARoadNetActor>(GetOwner());
		if (!Actor || Actor->IsBeingDestroyed()) return;
		// Preview intervals are in road-local space. Attached components inherit a valid placement.
		if (Actor->GetGenerationState() == "Ready" && ValidateRoadPlacement(GetWorldTransform())) return;
		Actor->RerunConstructionScripts();
	}

	ARoadNetActor::ARoadNetActor(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer)
	{
		SetRootComponent(CreateDefaultComponent<DRoadSceneRoot>("RoadRoot"));
	}

	auto ARoadNetActor::BindAsset() -> void
	{
		if (BoundAsset.Get() == RoadNet.Get()) return;
		if (BoundAsset.Get()) BoundAsset.Get()->RemoveMutationListener(ListenerId);
		BoundAsset = RoadNet.Get();
		ListenerId = RoadNet ? RoadNet->AddMutationListener([Weak = TWeakObjectPtr<ARoadNetActor>(this)] {
			if (auto* Actor = Weak.Get(); Actor && !Actor->IsBeingDestroyed()) Actor->RerunConstructionScripts();
		}) : 0;
	}

	auto ARoadNetActor::SetRoadNet(DRoadNet* Asset) -> void
	{
		RoadNet = Asset;
		BindAsset();
		MarkPackageDirty();
		RerunConstructionScripts();
	}

	auto ARoadNetActor::SetPreviewMesh(DStaticMesh* Mesh) -> void
	{
		PreviewMesh = Mesh;
		MarkPackageDirty();
		RerunConstructionScripts();
	}

	auto ARoadNetActor::BeginDestroy() -> void
	{
		if (BoundAsset.Get()) BoundAsset.Get()->RemoveMutationListener(ListenerId);
		BoundAsset = nullptr;
		ListenerId = 0;
		Alignments.clear();
		Super::BeginDestroy();
	}

	auto ARoadNetActor::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		BindAsset();
		RerunConstructionScripts();
	}

	auto ARoadNetActor::OnConstruction(const FTransform& Transform) -> void
	{
		BindAsset();
		auto Fail = [&](std::string Message) -> void {
			Alignments.clear();
			Diagnostic = std::move(Message);
			GenerationState = "Error";
			throw std::runtime_error(Diagnostic);
		};
		Super::OnConstruction(Transform);
		if (!RoadNet)
		{
			Alignments.clear();
			GenerationState = "Empty";
			Diagnostic.clear();
			return;
		}
		if (RoadNet->GetSchemaVersion() != RoadNetSchemaVersion) return Fail("Road asset has an unsupported schema.");
		const auto PlacementValidation = ValidateRoadPlacement(GetActorTransform());
		if (!PlacementValidation) return Fail(FormatRoadPlacementError(PlacementValidation.Error));
		if (!PreviewMesh) return Fail("Assign a preview StaticMesh with nonzero X and Y extent.");
		// Package loading submits mesh compilation asynchronously; construction needs its published CPU geometry.
		FAssetCompilingManager::Get().FinishCompilationForObject(*PreviewMesh);
		const auto Loaded = PreviewMesh->EnsureRenderDataLoadedBlocking();
		if (!Loaded) return Fail(FormatCookedMeshLoadError(Loaded.error()));
		const auto Bounds = PreviewMesh->GetLOD0LocalBounds();
		if (!Bounds || Bounds->Max.x - Bounds->Min.x <= 1.e-6 || Bounds->Max.y - Bounds->Min.y <= 1.e-6)
			return Fail("Preview mesh CPU data is unavailable or its X/Y extent is degenerate.");
		std::vector<std::shared_ptr<const FRoadAlignment>> Candidates;
		std::vector<FRoadPreviewInterval> Specs;
		try { BuildRoadPreviewIntervals(*RoadNet, *Bounds, Specs, Candidates); }
		catch (const std::runtime_error& Error) { return Fail(Error.what()); }
		std::vector<DSplineMeshComponent*> Components;
		for (const auto& Spec : Specs)
		{
			auto* Component = Cast<DSplineMeshComponent>(AddComponentByClass(DSplineMeshComponent::StaticClass(), false, FTransform(), true,
				Spec.Key, FName("RoadInterval")));
			if (!Component) return Fail("Road component creation failed.");
			Components.push_back(Component);
		}
		for (size_t Index = 0; Index < Specs.size(); ++Index)
		{
			auto* Component = Components[Index];
			Component->SetSplineMeshParams(Specs[Index].Params, false);
			Component->SetStaticMesh(PreviewMesh.Get());
			if (Component->IsMeshDirty()) Component->UpdateMesh();
			const auto State = Component->GetDerivedState();
			if (!State || !State->IsValid())
				return Fail("Road preview generation failed: a spline mesh is unavailable.");
			Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Component->SetVisible(true);
			FinishAddComponent(Component, false, FTransform());
		}
		Alignments = std::move(Candidates);
		GenerationState = "Ready";
		Diagnostic.clear();
		return;
	}
}
