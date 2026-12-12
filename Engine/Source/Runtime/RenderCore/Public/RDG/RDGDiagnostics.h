#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGExecution.h"

namespace Durin
{
	// Records one pointer-free declared resource and its preparation outcome.
	struct FRDGResourceCapture final
	{
		uint32 ResourceId = 0;
		std::string Name;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		bool bExternal = false;
		std::string Preparation;
		std::string AllocationDisposition;
		uint64 PhysicalAllocationId = 0;
		uint32 AliasSourceId = UINT32_MAX;
		EPixelFormat TextureFormat = EPixelFormat::Unknown;
		FIntPoint TextureExtent{0, 0};
		uint16 TextureArraySize = 0;
		uint8 TextureMips = 0;
		uint64 BufferSize = 0;
		uint32 BufferStride = 0;
	};

	// Records one submitted leaf parameter capability, including optional absence.
	struct FRDGParameterCapture final
	{
		uint32 PassDeclarationIndex = 0;
		std::string FieldPath;
		ERDGParameterMemberKind Kind =
			ERDGParameterMemberKind::Texture;
		ERDGResourceKind ResourceKind =
			ERDGResourceKind::Texture;
		bool bPresent = false;
		// Absent optional fields use max uint32 and never name a synthetic resource.
		uint32 ResourceId = std::numeric_limits<uint32>::max();
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		FRHITextureSubresourceRange TextureRange{};
		uint64 BufferOffset = 0;
		uint64 BufferSize = 0;
		bool bDiscard = false;
		bool bStore = true;
		bool bPassManagedTransition = false;
		ERHIAccess ResultAccess = ERHIAccess::None;
		std::string ShaderBindingName;
		// Populated only for statically annotated shader fields.
		std::optional<ERHIBindingType> ShaderBindingType;
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction = ERHIRenderTargetStoreAction::Store;
	};

	// Reports the retained scheduled interval of one declared resource.
	struct FRDGResourceLifetime final
	{
		uint32 FirstPass = UINT32_MAX;
		uint32 LastPass = 0;

		auto IsCulled() const -> bool { return FirstPass == UINT32_MAX; }
	};

	// Explains whether one declared pass survived explicit-root reachability.
	struct FRDGCullingDecision final
	{
		std::string Name;
		bool bCulled = false;
		std::string Reason;
	};

	// Reports graph shape and CPU cost without affecting execution correctness.
	struct FRDGStatistics final
	{
		uint32 DeclaredPasses = 0;
		uint32 CreatedViews = 0;
		uint32 ScheduledPasses = 0;
		uint32 CulledPasses = 0;
		uint32 Dependencies = 0;
		uint32 BufferTransitions = 0;
		// Executable entries after range compaction.
		uint32 TextureTransitions = 0;
		// Subresource barrier events before compaction, including repeated transitions.
		uint32 TextureTransitionSubresources = 0;
		// Both durations are zero unless capture or bMeasureTime is enabled.
		uint64 CompileMicroseconds = 0;
		// Includes preparation and recording; excludes compilation and authoring.
		uint64 ExecuteMicroseconds = 0;
	};

	// Pointer-free pass record suitable for persistence and tooling.
	struct FRDGPassCapture final
	{
		std::string Name;
		ERDGPassType Type = ERDGPassType::Graphics;
		uint32 DeclarationIndex = 0;
		std::string ParameterStructName;
		uint32 BufferTransitions = 0;
		uint32 TextureTransitions = 0;
		bool bRaster = false;
		bool bRasterBegin = false;
		bool bRasterEnd = false;
	};

	// Owns an immutable diagnostic snapshot independent of graph/RHI lifetimes.
	struct FRDGCapture final
	{
		// False before execution or after compilation failure; compiled arrays are empty.
		bool bCompiled = false;
		FRDGBudget Budget;
		FRDGStatistics Statistics;
		FRDGAllocationStatistics AllocationStatistics;
		std::vector<FRDGPassCapture> Passes;
		std::vector<FRDGResourceCapture> Resources;
		std::vector<FRDGParameterCapture> Parameters;
		std::vector<FRDGTransition> Transitions;
		std::vector<FRDGDependency> Dependencies;
		std::vector<FRDGResourceLifetime> ResourceLifetimes;
		std::vector<FRDGCullingDecision> CullingDecisions;
		FRDGExecutionPlan ExecutionPlan;
	};
} // namespace Durin
