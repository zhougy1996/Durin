#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGDefinitions.h"
#include "Shader/ShaderParameterMetadata.h"

namespace Durin
{
	struct FRDGTextureParameter;

	// Matched against stored texture writes in declaration order within the current name scope.
	struct FRDGTextureCaptureRequest final
	{
		std::string Name;
		std::optional<uint32> WriteIndex; // Zero-based. Omit to observe every matching write.
		bool bReadback = false;
		std::function<void(FRDGBuilder&, const FRDGTextureParameter&, uint32 WriteIndex)> CreateContentCapturePass;
	};

	// Records one pointer-free declared resource and its preparation outcome.
	struct FRDGResourceCapture final
	{
		uint32 ResourceId = 0;
		std::string Name;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		bool bExternal = false;
		std::string AllocationDisposition;
		uint64 PhysicalAllocationId = 0;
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
		EShaderParameterType Type = EShaderParameterType::DirectTexture;
		ERDGResourceKind ResourceKind =
			ERDGResourceKind::Texture;
		bool bPresent = false;
		// Absent optional fields use max uint32 and never name a synthetic resource.
		uint32 ResourceId = std::numeric_limits<uint32>::max();
		ERHIAccess Access = ERHIAccess::None;
		FRHITextureSubresourceRange TextureRange{};
		uint64 BufferOffset = 0;
		uint64 BufferSize = 0;
		bool bDiscard = false;
		std::string ShaderBindingName;
		// Populated only for statically annotated shader fields.
		std::optional<ERHIBindingType> ShaderBindingType;
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction = ERHIRenderTargetStoreAction::Store;
	};

	// CPU time in the two public execution phases. No graph traversal is needed.
	struct FRDGTiming final
	{
		// Both durations are zero unless capture or timing is requested.
		uint64 CompileMicroseconds = 0;
		// Includes preparation and recording; excludes compilation and authoring.
		uint64 ExecuteMicroseconds = 0;
	};

	// Records one immutable dependency edge in compiler diagnostics.
	struct FRDGDependency final
	{
		uint32 BeforePass = 0;
		uint32 AfterPass = 0;
		// Explicit pass dependencies have no originating resource.
		std::optional<uint32> ResourceId;

		auto operator==(const FRDGDependency&) const -> bool = default;
	};

	// Pointer-free pass record suitable for persistence and tooling.
	struct FRDGPassCapture final
	{
		std::string Name;
		ERDGAccessDomain Type = ERDGAccessDomain::Graphics;
		uint32 DeclarationIndex = 0;
		std::string ParameterStructName;
		ERDGQueueAssignment RequestedQueue = ERDGQueueAssignment::Graphics;
		ERDGQueueAssignment ResolvedQueue = ERDGQueueAssignment::Graphics;
	};

	// Owns an immutable diagnostic snapshot independent of graph/RHI lifetimes.
	struct FRDGCapture final
	{
		FRDGTiming Timing;
		uint32 DeclaredPasses = 0;
		// Retained user passes in declaration order, excluding internal graph operations.
		std::vector<FRDGPassCapture> Passes;
		std::vector<FRDGResourceCapture> Resources;
		std::vector<FRDGParameterCapture> Parameters;
		std::vector<FRDGDependency> Dependencies;
	};
} // namespace Durin
