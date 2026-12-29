#pragma once

#include "RDGRecordingScope.h"

#include "CoreMinimal.h"

#include "RDGInternal.h"

namespace Durin
{
	struct FRDGBuilder::FState
	{
		auto ResolveRasterPassInfo(uint32 Index) const -> FRHIRenderPassInfo;
		auto BeginRasterPass(FRHICommandList& Commands, uint32 Index) const -> void;
		struct FExecutionState final
		{
			struct FBarrierMask
			{
				std::vector<bool> Buffers, Textures;
			};
			std::vector<FBarrierMask> Lowered;
			std::vector<FRDGResourceBacking> Backings;
			std::vector<FRHIGPUSyncPointRef> SubmissionSyncPoints;
			uint64 Microseconds = 0;
		};

		// Declared before all borrowers so their destructors run before arena release.
		RDGPrivate::FRDGAllocator Root;
		FExecutionState Execution;
		struct FTextureCapture
		{
			FRDGTextureCaptureRequest Request;
			uint32 VersionCount = 0;

			auto ShouldCapture(std::string_view Name) -> std::optional<uint32>
			{
				if (Request.Name != Name) return {};
				const uint32 Version = VersionCount++;
				if (Request.Version && *Request.Version != Version) return {};
				return Version;
			}
		};
		std::vector<FTextureCapture> TextureCaptures;
		bool bInCapturePass = false;
		std::string NameScope;
		FRHIDrawCounter* DrawCounter = nullptr;
		auto Qualify(std::string_view Name) const -> std::string
		{
			return Name.empty() || NameScope.empty() ? std::string(Name) : std::format("{}/{}", NameScope, Name);
		}
		bool bMeasureTime = false;
		uint64 CompileMicroseconds = 0;
		uint64 Owner = 0;
		struct FViewState
		{
			uint32 LastPass = UINT32_MAX;
			FRHIView* Native = nullptr;
			bool bPrepared = false;
		};
		std::vector<FViewState> Views;
		std::vector<RDGPrivate::FGraphResource> Resources;
		std::unordered_map<const void*, uint32> ExternalResources;
		RDGPrivate::TRDGArray<RDGPrivate::FPassPtr> Passes{Root.GetArrayAllocator()};

		auto SetupPassResources(uint32 PassIndex, FRDGPass& Pass) -> void;
		template<typename T, typename... Args>
		auto AllocView(Args&&... Values) -> T*
		{
			static_assert(std::is_trivially_destructible_v<T>);
			require(Views.size() < UINT32_MAX);
			auto* View = ::new (Root.Alloc(sizeof(T), alignof(T))) T(std::forward<Args>(Values)...);
			View->Index = static_cast<uint32>(Views.size());
			Views.emplace_back();
			return View;
		}

		auto RegisterExternalResource(RDGPrivate::FGraphResource Resource, const void* Identity) -> uint32;

		auto AddResource(RDGPrivate::FGraphResource Resource) -> void
		{
			requiref(Resources.size() < UINT32_MAX, "RDG resource index overflow");
			checkf(!Resource.Name.empty(), "resource name empty");
			requiref(!Resource.bExternal || Resource.Texture || Resource.Buffer, "physical resource missing: {}", Resource.Name);
			requiref(!Resource.bExternal || Resource.DeclaredFinalAccess != ERHIAccess::None, "external final access missing: {}", Resource.Name);
			requiref(!EnumHasAnyFlags(Resource.DeclaredFinalAccess, ERHIAccess::Discard | ERHIAccess::Tracked),
				"final access invalid: {}", Resource.Name);
			Resources.push_back(std::move(Resource));
		}

		ERDGBuilderState Lifecycle = ERDGBuilderState::Building;
		std::vector<Tasks::FTask> CompileSetupTasks;
		std::vector<Tasks::FTask> ResourceSetupTasks;
		std::vector<Tasks::FTask> ExecuteSetupTasks;
		// Declarations precede consumers, so a single forward walk resolves all projections and checks.
		std::vector<TMoveOnlyFunction<void()>> BufferFinalizers;
		uint32 PendingConstructions = 0;
		std::unique_ptr<const FCompiledState> Compiled;
		// Destroy blackboard entries before the graph storage they may reference.
		FRDGBlackboard Blackboard;
	};

	namespace RDGPrivate
	{
		enum class EQueueMode : uint8 { GraphicsOnly, Independent, IndependentSharedReads };

		// Freeze only the values used by compilation and recording. No device or allocator borrow.
		struct FQueuePolicy
		{
			EQueueMode Mode = EQueueMode::GraphicsOnly;
			std::optional<FRHIQueueId> Graphics;
			FRHIQueueId Compute;
			bool bSplitBarriers = false;
			bool bExecutionTransitions = false;

			bool IsAsync() const { return Mode != EQueueMode::GraphicsOnly; }
			auto PhysicalQueue(ERDGQueueAssignment Queue) const -> FRHIQueueId
			{
				return IsAsync() && Queue == ERDGQueueAssignment::AsyncCompute ? Compute : *Graphics;
			}
			auto Pipeline(ERDGQueueAssignment Queue) const -> ERHIPipeline;
			bool UsesResourceBatch(const FRDGResourceTransitionBatch& Batch) const;
		};
	}

	struct FRDGBuilder::FCompiledState
	{
		uint64 Owner = 0;
		// Borrows declarations from the enclosing graph state.
		std::span<RDGPrivate::FGraphResource> Resources;
		std::vector<FRDGCompiledPass> Passes;
		RDGPrivate::FGraphPassView Declarations;
		std::vector<RDGPrivate::FRasterPassInterval> RasterIntervals;
		std::vector<FRDGResourceLifetime> ResourceLifetimes;
		std::vector<std::optional<ERDGQueueAssignment>> ScheduledQueues;
		FRDGPass ExportPass;
		FRDGBarrierBatch FinalBarriers;
		RDGPrivate::FQueuePolicy Queues;
		FRDGExecutionPlan ExecutionPlan;
		std::vector<FRDGAllocationRequest> AllocationRequests;
		std::vector<uint32> AllocationRequestIndices;
		auto GetPass(uint32 Index) const -> const FRDGPass& { return Declarations[Passes[Index].DeclarationIndex]; }
		auto PrepareBarriers(std::span<const uint32> DeclarationToPass) -> std::vector<FRDGSubmissionId>;
		auto PrepareResourceSchedule(std::span<const FRDGSubmissionId> PassToSubmission) -> void;
	};

}
