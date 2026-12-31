#pragma once

#include "CoreMinimal.h"

#include "RDG/RDG.h"
#include "RDG/RDGParameters.h"
#include "RDGExecutionPlan.h"

#include <memory_resource>

namespace Durin::RDGPrivate
{
	struct FLoweredParameter;
	struct FGraphResource;
	using FRDGArrayAllocator = std::pmr::polymorphic_allocator<>;

	template<typename T>
	using TRDGArray = std::pmr::vector<T>;

	// Compilation links compatible readers directly to the first reader.
	// The declared access stays intact for validation and explicit capture.
	struct FMergeState
	{
		FMergeState* Local = nullptr;
		ERHIAccess Access = ERHIAccess::None;
		ERDGQueueAssignment Queue = ERDGQueueAssignment::Graphics;
	};
}

namespace Durin
{
	class FRDGPass final
	{
	public:
		// One resolved access per tracked subresource. A uniform texture range
		// shares a single state until distinct ranges require separate subresource states.
		struct FSubresourceState
		{
			const void* Address = nullptr;
			uint32 ResourceIndex = 0;
			ERHIAccess Access = ERHIAccess::None;
			ERDGResourceKind Kind = ERDGResourceKind::Texture;
			bool bDiscard = false;
			bool bStore = true;

			void Merge(const RDGPrivate::FLoweredParameter& Declaration);
			void Merge(const FSubresourceState& Other);
		};

		struct FPassTextureSubresource
		{
			FSubresourceState State;
			uint32 SubresourceIndex;
			bool bFirstInRange;
		};

		struct FTextureState
		{
			FTextureState(FRDGTextureRef Handle, RDGPrivate::FRDGArrayAllocator Allocator)
				: Texture(Handle), PassSubresources(Allocator) {}

			void AddAccess(const RDGPrivate::FLoweredParameter& Use);

			FRDGTextureRef Texture;
			FSubresourceState State;
			FRHITextureSubresourceRange Range{};
			RDGPrivate::TRDGArray<FPassTextureSubresource> PassSubresources;
			uint32* PassSlotBySubresource = nullptr;
			mutable RDGPrivate::FMergeState MergeState;
			mutable RDGPrivate::FMergeState* SubresourceMerges = nullptr;
			uint32 ReferenceCount = 0;
		};

		struct FBufferState
		{
			FRDGBufferRef Buffer;
			FSubresourceState State;
			mutable RDGPrivate::FMergeState MergeState;
			uint32 ReferenceCount = 0;
		};

		FRDGPass(FRHIEventNameView Event, ERDGPassFlags Flags, RDGPrivate::FRDGArrayAllocator Allocator,
			FRDGParameterStruct Parameters, const FRDGBufferTransfer* Transfer);
		~FRDGPass() { if (Recorder.Destroy) Recorder.Destroy(Recorder.Callback); }
		FRDGPass(const FRDGPass&) = delete;
		auto operator=(const FRDGPass&) -> FRDGPass& = delete;

		auto RecordsOwnedList() const -> bool { return Recorder.bOwnedList; }
		auto GetParameters() const -> const FRDGParameterStruct& { return Parameters; }

		template<typename F>
		void EnumerateResources(F&& Visit) const
		{
			for (const auto& State : TextureStates)
				Visit(State.State.ResourceIndex, ERDGResourceKind::Texture, State.ReferenceCount);
			for (const auto& State : BufferStates)
				Visit(State.State.ResourceIndex, ERDGResourceKind::Buffer, State.ReferenceCount);
		}

		const FRHIEventNameView Event;
		const ERDGAccessDomain Type;
		const ERDGQueueAssignment RequestedQueue = ERDGQueueAssignment::Graphics;
		const bool bManagedRaster = false;
		bool bRenderPassOnlyWrites = true;

		RDGPrivate::TRDGArray<FTextureState> TextureStates;
		RDGPrivate::TRDGArray<FBufferState> BufferStates;
		RDGPrivate::TRDGArray<const FRDGTextureView*> TextureViews;
		RDGPrivate::TRDGArray<const FRDGBufferView*> BufferViews;
		RDGPrivate::TRDGArray<FGraphUniformBuffer*> UniformBuffers;
		auto ApplyStaticUniformBuffers(FRHIComputeCommandList& Target) const -> void;

		RDGPrivate::TRDGArray<uint32> ExplicitDependencies;
		const FRDGBufferTransfer* BufferTransfer = nullptr;
		FGPUTimingQueryRHIRef TimingQuery;
		bool bRoot = false;


	private:
		friend class FRDGBuilder;
		auto AddAccess(uint32 PassIndex, const RDGPrivate::FLoweredParameter& Use, RDGPrivate::FGraphResource& Resource) -> uint32;
		const FRDGParameterStruct Parameters;
		RDGPrivate::FPassRecorder Recorder{};
		void Execute(FRHICommandList& Commands) const;
	};
} // namespace Durin
