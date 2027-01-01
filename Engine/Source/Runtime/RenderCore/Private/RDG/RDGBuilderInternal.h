#pragma once

#include "CoreMinimal.h"

#include "RDGInternal.h"
#include "RHICompletion.h"

namespace Durin
{
	struct FRDGBuilder::FState
	{
		auto ResolveRasterPassInfo(uint32 Index) const -> FRHIRenderPassInfo;
		auto BeginRasterPass(FRHICommandList& Commands, uint32 Index) const -> void;
		// Declared before all borrowers so their destructors run before arena release.
		RDGPrivate::FRDGAllocator Root;
		uint64 ExecuteMicroseconds = 0;
		struct FTextureCapture
		{
			FRDGTextureCaptureRequest Request;
			uint32 WriteCount = 0;
		};
		std::vector<FTextureCapture> TextureCaptures;
		bool bInCapturePass = false;
		auto RequiresTextureReadback(std::string_view Name) const -> bool;
		std::string NameScope;
		auto Qualify(std::string_view Name) const -> std::string
		{
			return Name.empty() || NameScope.empty() ? std::string(Name) : std::format("{}/{}", NameScope, Name);
		}
		bool bMeasureTime = false;
		uint64 CompileMicroseconds = 0;
		uint64 Owner = 0;
		struct FViewState
		{
			explicit FViewState(FRHIView*& InBinding) : Binding(InBinding) {}

			void Bind(TRefCountPtr<FRHIView> View)
			{
				Native = std::move(View);
				Binding = Native.GetReference();
				bPrepared = true;
			}

			// The arena owns the logical view. Only this table owns its recording reference.
			FRHIView*& Binding;
			uint32 LastPass = UINT32_MAX;
			bool bPrepared = false;
			TRefCountPtr<FRHIView> Native;
		};
		std::vector<FViewState> Views;
		std::vector<RDGPrivate::FGraphResource> Resources;
		std::unordered_map<const void*, uint32> ExternalResources;
		std::vector<std::pair<uint32, FTextureRHIRef*>> ExtractedTextures;
		std::vector<std::pair<uint32, FBufferRHIRef*>> ExtractedBuffers;
		RDGPrivate::TRDGArray<RDGPrivate::FPassPtr> Passes{Root.GetArrayAllocator()};

		auto SetupPassResources(uint32 PassIndex, FRDGPass& Pass) -> void;
		template<typename T, typename... Args>
		auto AllocView(Args&&... Values) -> T*
		{
			static_assert(std::is_trivially_destructible_v<T>);
			require(Views.size() < UINT32_MAX);
			auto* View = ::new (Root.Alloc(sizeof(T), alignof(T))) T(std::forward<Args>(Values)...);
			View->Index = static_cast<uint32>(Views.size());
			Views.emplace_back(View->ViewRHI);
			return View;
		}

		auto RegisterExternalResource(RDGPrivate::FGraphResource Resource, const void* Identity) -> uint32;

		auto AddResource(RDGPrivate::FGraphResource Resource) -> void
		{
			requiref(Resources.size() < UINT32_MAX, "RDG resource index overflow");
			checkf(!Resource.Name.empty(), "resource name empty");
			requiref(!Resource.bExternal || Resource.Texture || Resource.Buffer, "physical resource missing: {}", Resource.Name);
			requiref(!Resource.bExternal || Resource.FinalAccess != ERHIAccess::None, "external final access missing: {}", Resource.Name);
			requiref(!EnumHasAnyFlags(Resource.FinalAccess, ERHIAccess::Discard | ERHIAccess::Tracked),
				"final access invalid: {}", Resource.Name);
			Resources.push_back(std::move(Resource));
		}

		ERDGBuilderState Lifecycle = ERDGBuilderState::Building;
		std::vector<Tasks::FTask> SetupTasks;
		// Declarations precede consumers, so a single forward walk resolves all projections and checks.
		std::vector<TMoveOnlyFunction<void()>> BufferFinalizers;
		uint32 PendingConstructions = 0;
		std::unique_ptr<const FCompiledState> Compiled;
		// Destroy blackboard entries before the graph storage they may reference.
		FRDGBlackboard Blackboard;
	};

	namespace RDGPrivate
	{
		// Freeze only the values used by compilation and recording. No device or allocator borrow.
		struct FQueuePolicy
		{
			std::optional<FRHIQueueId> Graphics;
			std::optional<FRHIQueueId> Compute;
			bool bSplitBarriers = false;

			bool IsAsync() const { return Compute.has_value(); }
			auto Resolve(ERDGQueueAssignment Queue) const -> ERDGQueueAssignment
			{
				return IsAsync() ? Queue : ERDGQueueAssignment::Graphics;
			}
			auto PhysicalQueue(ERDGQueueAssignment Queue) const -> FRHIQueueId
			{
				return Queue == ERDGQueueAssignment::AsyncCompute ? *Compute : *Graphics;
			}
		};

		struct FUseDependency final
		{
			uint32 ResourceId = 0;
			uint32 PassIndex = std::numeric_limits<uint32>::max();
			ERHIAccess Before = ERHIAccess::None;
			ERHIAccess After = ERHIAccess::None;
			FRHITextureSubresourceRange TextureRange{};
			bool bDiscard = false;
			uint32 Producer = UINT32_MAX;
			bool bTexture = false;
		};

		// Physical owners for a scheduled pass. A standalone pass owns both boundaries.
		struct FRasterPassInterval
		{
			uint32 First;
			uint32 Last;
		};

		// Graphics positions are one-based so zero precedes every pass.
		struct FAllocationWindow
		{
			uint32 Begin = 0;
			uint32 End = UINT32_MAX;
			bool bAsync = false;
		};

		struct FPassBoundary
		{
			bool bAcquire = false;
			bool bRelease = false;
			uint32 RequiredPrefix = 0; // One past the last required pass on the other queue.
			uint32 GraphicsFork = 0;
			uint32 GraphicsJoin = UINT32_MAX;
		};
	}

	struct FRDGBuilder::FSchedule
	{
		void Build(FCompiledState& Graph);
		auto GetRequests() const -> std::span<const FRDGAllocationRequest> { return Requests; }
		void ResolvePooledState(FCompiledState& Graph, const FRDGPlacementPlan& Placements,
			std::vector<FRHITrackedAccessInfo>& Publications) const;
		void EmitBarriers(FCompiledState& Graph, const FRDGPlacementPlan& Placements) const;

	private:
		std::vector<RDGPrivate::FUseDependency> Dependencies;
		std::vector<RDGPrivate::FPassBoundary> Boundaries;
		std::vector<FRDGSubmissionId> PassToSubmission;
		std::vector<RDGPrivate::FRasterPassInterval> Intervals;
		std::vector<RDGPrivate::FAllocationWindow> Windows;
		std::vector<FRDGAllocationRequest> Requests;
	};

	struct FRDGBuilder::FCompiledState
	{
		// Borrows declarations from the enclosing graph state.
		std::span<RDGPrivate::FGraphResource> Resources;
		std::vector<FRDGCompiledPass> Passes;
		std::vector<bool> Retained;
		std::span<const RDGPrivate::FPassPtr> Declarations;
		std::vector<FRDGResourceLifetime> ResourceLifetimes;
		FRDGBarrierBatch FinalBarriers;
		RDGPrivate::FQueuePolicy Queues;
		FRDGExecutionPlan ExecutionPlan;
		auto GetPass(uint32 Index) const -> const FRDGPass& { return *Declarations[Passes[Index].DeclarationIndex]; }
	};

}
