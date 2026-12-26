#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"

#include "RHIAPI.h"
#include "Tasks/Task.h"
#include "PipelineStateCache.h"
#include "DynamicRHI.h"
#include "RHIDefinitions.h"
#include "RHIResources.h"
#include "RHIBufferUploadData.h"
#include "RHIShaderParameters.h"
#include "RHIGPUReadback.h"
#include "RHITextureReadback.h"

namespace Durin
{
	RHI_API auto IsExecutingRHICommands() -> bool;
	struct FRHITextureCreateDesc;
	struct FRHIRenderPassInfo;

	class FRHITexture;
	class IRHICommandContext;
	class FRHITextureUploadData;
	class FRHICommandListExecutor;
	class FRHIViewport;
	class FRHIGraphicsPipelineState;
	class FRHIComputePipelineState;
	class FRHICommandStorage;
	struct FRHIReplayResources;
	namespace RHIPrivate { class FTranslationExecutor; }
	struct FRHIChildRecordingCounts;
	struct FRHIChildPublication;

	inline constexpr int32 DefaultMaxCommandsPerTranslate = 256;

	// Install or remove only with replay drained. Report runs on the parent replay thread after execution is recorded.
	struct FRHIRenderPassTranslationProbe
	{
		bool bForceSerial = false;
		void (*Report)(FName Name, size_t Children, size_t NativeContexts, uint64 Draws, double Microseconds) = nullptr;
		// Target RHI commands per job. Zero combines all compatible lists, negative splits every list.
		int32 MaxCommandsPerTranslate = DefaultMaxCommandsPerTranslate;
		// Optional concurrency probe, called inside each isolated primary translation.
		std::function<void(size_t)> OnPrimary = {};
		// Called on the producer just before waiting for unfinished recording work.
		std::function<void()> OnRecordingWait = {};
		// Observation after normal list destruction and before chain close.
		enum class ERetiredList { Root, Prefix, Child };
		std::function<void(ERetiredList)> OnListRetired = {};
		// Positive deltas on allocation, negative on release. Arm for the full fixture lifetime.
		std::function<void(int)> OnStorage = {};
		std::function<void(int64)> OnBlockBytes = {};
		// Last list index in the finalized primary chain, before ordered collection.
		std::function<void(size_t)> OnPrimaryFinalized = {};
	};
	RHI_API auto SetRenderPassTranslationProbe(const FRHIRenderPassTranslationProbe* Probe) -> void;

	// Immutable pass identity shared by the parent and every child recorder.
	class FRHIParallelRenderPassInfo final
	{
	public:
		RHI_API FRHIParallelRenderPassInfo(const FRHIRenderPassInfo& InInfo, FName InName);
		FRHIParallelRenderPassInfo(const FRHIParallelRenderPassInfo&) = delete;
		auto operator=(const FRHIParallelRenderPassInfo&) -> FRHIParallelRenderPassInfo& = delete;
		const FRHIRenderPassInfo Info;
		const FName Name;
		auto HasExternalTargets() const -> bool { return bExternalTargets; }

	private:
		bool bExternalTargets = false;
		std::array<FTextureRHIRef, MaxSimultaneousRenderTargets> ColorRenderTargets, ColorResolveTargets;
		FTextureRHIRef DepthStencilRenderTarget;
	};

	using FRHIParallelRenderPassRef = std::shared_ptr<const FRHIParallelRenderPassInfo>;

	struct FRHIStaticUniformBufferBinding
	{
		TRefCountPtr<FRHIUniformBuffer> Uniform;
		uint64 ByteOffset = 0;
		FShaderResourceViewRHIRef NativeView;
		// Resolve an aligned native descriptor and its remaining shader byte offset.
		RHI_API auto ResolveStorageView(uint32 MemberIndex, uint32 ElementSize, FRHIAlignedBufferRange& Range,
			uint32& ShaderByteOffset) const -> bool;
	};

	// Provides backend-neutral command recording shared by regular and immediate lists.
	class FRHICommandListBase
	{
	public:
		auto CreateShaderResourceView(FRHIViewableResource* Resource, const FRHIViewDesc& Desc) -> FShaderResourceViewRHIRef
		{
			return GDynamicRHI->RHICreateShaderResourceView(*this, Resource, Desc);
		}
		auto CreateUnorderedAccessView(FRHIViewableResource* Resource, const FRHIViewDesc& Desc) -> FUnorderedAccessViewRHIRef
		{
			return GDynamicRHI->RHICreateUnorderedAccessView(*this, Resource, Desc);
		}
		RHI_API virtual ~FRHICommandListBase();

		// Records a completion point without dispatching or reserving native work.
		RHI_API auto BeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> FRHIGPUSyncPointRef;
		RHI_API auto EndGPUSubmission() -> void;
		// Records an ordered copy without waiting for RHI replay or GPU completion.
		// Record PollTextureReadbacks in later frames until the result is terminal.
		RHI_API auto EnqueueTextureReadback(FRHITexture* Texture, uint32 MipIndex = 0,
			uint32 ArraySlice = 0, std::shared_ptr<FRHITextureReadback> Request = {}) -> std::shared_ptr<FRHITextureReadback>;
		RHI_API auto PollTextureReadbacks() -> void;
		RHI_API auto PollReadbacks() -> void;

		FRHICommandListBase(const FRHICommandListBase&) = delete;
		auto operator=(const FRHICommandListBase&) -> FRHICommandListBase& = delete;

		// Enable when replay changes resource state visible to later translations.
		// Owner affinity alone does not require a mutation fence.
		enum class EThreadFence : uint8 { Disabled, Enabled };

		// Stores an owned callable in the command arena. Captures must own every
		// value they need when the callable eventually replays. Native work must
		// retain its own GPU dependencies beyond that CPU batch. Callers must report
		// heap storage exclusively owned by the capture so queue byte limits remain
		// accurate; retained external resource objects are not payload bytes.
		template<typename CallableType>
		requires std::is_trivially_copyable_v<std::remove_cvref_t<CallableType>>
		auto EnqueueLambda(CallableType&& Callable) -> void
		{
			EnqueueLambda(std::forward<CallableType>(Callable), 0);
		}

		template<typename CallableType>
		auto EnqueueLambda(
			CallableType&& Callable,
			size_t OwnedPayloadBytes) -> void
		{
			EnqueueLambda(EThreadFence::Disabled, std::forward<CallableType>(Callable), OwnedPayloadBytes);
		}

		template<typename CallableType>
		auto EnqueueLambda(EThreadFence ThreadFence, CallableType&& Callable, size_t OwnedPayloadBytes) -> void
		{
			using FStoredCallable = std::remove_cvref_t<CallableType>;
			static_assert(std::is_invocable_r_v<void, FStoredCallable&>);
			struct FLambdaCommand
			{
				FStoredCallable Function;
				auto Execute(FRHICommandListBase&) -> void { std::invoke(Function); }
			};
			auto* Node = ConstructCommand<FLambdaCommand>(ECommandAccess::Serial, std::forward<CallableType>(Callable));
			CommitCommand(*Node, sizeof(FStoredCallable), OwnedPayloadBytes);
			if (ThreadFence == EThreadFence::Enabled) MarkMutationFence();
		}

		RHI_API auto IsRecording() const -> bool;
		// Recorder owner only. Commands cover the current segment, draws accumulate across seals.
		// Polling returns no value until every contributing child has published its counts.
		RHI_API auto TryGetNumRecordedCommands() const -> std::optional<size_t>;
		RHI_API auto TryGetNumRecordedDrawCommands() const -> std::optional<uint64>;
		// Producers must be able to finish independently. Neither read waits for PSOs or replay.
		RHI_API auto WaitAndGetNumRecordedCommands() const -> size_t;
		RHI_API auto WaitAndGetNumRecordedDrawCommands() const -> uint64;
		auto IsInsideRenderPass() const -> bool { return bool(ActiveRenderPass); }
		auto GetDiagnosticRegionDepth() const -> uint32 { return DiagnosticRegionDepth; }
		RHI_API static auto GetInvalidDiagnosticRegionCount() -> uint64;
		RHI_API static auto ResetInvalidDiagnosticRegionCount() -> void;

		// Select one execution pipeline (or None) and return the previous selection.
		RHI_API auto SwitchPipeline(ERHIPipeline Pipeline) -> ERHIPipeline;
		auto GetPipeline() const -> ERHIPipeline { return ActivePipeline; }
		RHI_API auto BeginDiagnosticRegion(std::string_view Name) -> void;
		RHI_API auto EndDiagnosticRegion() -> void;
		RHI_API auto BeginGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void;
		RHI_API auto EndGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void;

		// Owns the source through replay; leaves the written range in TransferWrite.
		RHI_API auto WriteBuffer(FRHIBuffer* Buffer, uint32 Offset, FByteView Data) -> void;
		RHI_API auto WriteBuffer(FRHIBuffer* Buffer, const void* Data, uint32 Size, uint32 OffsetBytes) -> void;
		RHI_API auto WriteBuffer(FRHIBuffer* Buffer, uint32 Offset,
			std::shared_ptr<const FRHIBufferUploadData> Data) -> void;
		// Owning logical range safe across preparation and recording lists.
		RHI_API auto CreateUniformBufferRange(const void* Data, uint32 Size) -> FRHIUniformBufferRange;
		RHI_API auto CreateUniformBuffer(const FRHIUniformBufferLayout& Layout,
			ERHIBufferLifetimeUsage Usage, FByteView InitialData,
			std::span<FRHIResource* const> References = {})
			-> TRefCountPtr<FRHIUniformBuffer>;
		// Updates are ordered on replay. Rebind shader parameters to select the new contents;
		// existing bindings retain the physical contents captured at their last bind.
		RHI_API auto UpdateUniformBuffer(FRHIUniformBuffer* Buffer, FByteView Data,
			std::span<FRHIResource* const> References = {})
			-> void;
		RHI_API auto InitializeTexture(FRHITexture* Texture) -> void;
		// Uploads leave the affected mip/slice in TransferWrite; callers transition to its next use.
		RHI_API auto UpdateTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& UpdateRegion, uint32 SourcePitch, FByteView SourceData) -> void;
		RHI_API auto UpdateTexture3D(FRHITexture* Texture, uint32 MipIndex,
			const FUpdateTextureRegion3D& UpdateRegion, uint32 SourceRowPitch,
			uint32 SourceDepthPitch, FByteView SourceData) -> void;
		// Packed uploads consume a caller-provided TransferWrite barrier (RDG).
		RHI_API auto UpdateTexture2D(FRHITexture* Texture,
			std::shared_ptr<const FRHITextureUploadData> Data) -> void;
		RHI_API auto UpdateTexture3D(FRHITexture* Texture,
			std::shared_ptr<const FRHITextureUploadData> Data) -> void;

	protected:
		RHI_API FRHICommandListBase();
		RHI_API FRHICommandListBase(FRHICommandListBase&& Other) noexcept;
		RHI_API auto operator=(FRHICommandListBase&& Other) noexcept -> FRHICommandListBase&;

	private:
		friend class FRHIGPUBufferReadback;
		RHI_API auto EnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 NumBytes, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void;

		enum class ERecordingState : uint8
		{
			Recording,
			Finished,
			Canceled,
			Admitted,
			MovedFrom
		};

		friend class FRHICommandStorage;

		struct FRHICommandBase
		{
			FRHICommandBase* Next = nullptr;
			virtual auto ExecuteAndDestruct(FRHICommandListBase& Context) -> void = 0;
			virtual ~FRHICommandBase() = default;
		};
		static_assert(sizeof(FRHICommandBase) == 2 * sizeof(void*));

		template<typename CommandType>
		struct TRHICommand final : FRHICommandBase
		{
			template<typename... ArgumentTypes>
			explicit TRHICommand(ArgumentTypes&&... Arguments)
				: Payload(std::forward<ArgumentTypes>(Arguments)...) {}

			auto ExecuteAndDestruct(FRHICommandListBase& Context) -> void override
			{
				Payload.Execute(Context);
				std::destroy_at(this);
			}

			CommandType Payload;
		};

		enum class ECommandAccess : uint8 { Serial, Graphics, Primary, Transfer };
		RHI_API auto AllocateCommand(size_t Size, size_t Alignment, ECommandAccess Access) -> void*;
		RHI_API auto CommitCommand(FRHICommandBase& Command, size_t PayloadSize, size_t OwnedPayloadBytes) -> void;

		template<typename CommandType, typename... ArgumentTypes>
		auto ConstructCommand(ECommandAccess Access, ArgumentTypes&&... Arguments) -> TRHICommand<CommandType>*
		{
			using FRecord = TRHICommand<CommandType>;
			static_assert(alignof(FRecord) <= alignof(std::max_align_t));
			void* Memory = AllocateCommand(sizeof(FRecord), alignof(FRecord), Access);
			return std::construct_at(static_cast<FRecord*>(Memory), std::forward<ArgumentTypes>(Arguments)...);
		}

		template<typename CommandType, ECommandAccess Access = ECommandAccess::Serial, typename... ArgumentTypes>
		auto RecordCommand(ArgumentTypes&&... Arguments) -> CommandType*
		{
			auto* Node = ConstructCommand<CommandType>(Access, std::forward<ArgumentTypes>(Arguments)...);
			size_t OwnedPayloadBytes = 0;
			if constexpr (requires(const CommandType& Command) { Command.GetOwnedPayloadBytes(); })
				OwnedPayloadBytes = Node->Payload.GetOwnedPayloadBytes();
			CommitCommand(*Node, sizeof(CommandType), OwnedPayloadBytes);
			return &Node->Payload;
		}
		RHI_API auto MarkMutationFence() -> void;
		template<typename CommandType, typename... ArgumentTypes>
		auto RecordMutation(ArgumentTypes&&... Arguments) -> void
		{
			RecordCommand<CommandType>(std::forward<ArgumentTypes>(Arguments)...);
			MarkMutationFence();
		}

		// Only for commands whose replay reads immutable inputs and writes to its assigned context.
		template<typename CommandType, typename... ArgumentTypes>
		auto RecordIndependentGraphicsCommand(ArgumentTypes&&... Arguments) -> void
		{
			RecordCommand<CommandType, ECommandAccess::Graphics>(std::forward<ArgumentTypes>(Arguments)...);
		}
		static auto RecordInvalidDiagnosticRegion() -> void;
		friend auto PipelineStateCache::GetAndOrCreateGraphicsPipelineState(FRHICommandList&,
			const FGraphicsPipelineStateInitializer&, FName) -> FGraphicsPipelineStateRef;
		friend auto PipelineStateCache::GetAndOrCreateComputePipelineState(FRHIComputeCommandList&,
			const FComputePipelineStateInitializer&, FName) -> FComputePipelineStateRef;
		auto SetActivePipeline(ERHIPipeline Pipeline) -> void;
		auto RequirePipeline(const std::shared_ptr<FPipelineState>& Pipeline) -> void;
		auto AddDispatchPrerequisite(Tasks::FTask Task) -> void;
		auto MoveRecordingState(FRHICommandListBase& Other) noexcept -> void;
		auto Execute() -> void;
		auto IsFinished() const -> bool;
		auto MarkAdmitted() -> void;

		struct FCommands;
		friend class RHIPrivate::FTranslationExecutor;
		// Execution-side access for recorded commands. Recording never resolves native contexts.
		template<typename T>
		auto Retain(TRefCountPtr<T>& Reference) -> T*;
		template<typename T>
		auto Retain(const std::shared_ptr<T>& Owner) -> void;
		auto RetainBindings(FRHIShader* Shader, std::span<const FRHIShaderParameterResource> Parameters) -> void;
		auto SelectQueue(FRHIQueueId Queue) -> IRHICommandContext&;
		auto ExecuteBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc, ERHIPipeline Pipeline, ERHIPipeline Required) -> void;
		auto ExecuteEndGPUSubmission(const FRHIGPUSyncPointRef& Signal, ERHIPipeline Pipeline) -> void;
		auto ActivatePipelines(ERHIPipeline Pipeline) -> void;
		auto BindContext(ERHIPipeline Pipeline, IRHICommandContext* Context) -> void;
		auto GetContext() const -> IRHICommandContext&;
		auto GetComputeContext() const -> IRHIComputeContext&;
		auto GetQueueContext() -> IRHICommandContext&;
		auto ResolveContext(ERHIPipeline Pipeline) -> IRHICommandContext&;
		auto AttachStorage(IRHIComputeContext& Context) -> void;

		std::shared_ptr<FRHIReplayResources> StorageOwner;
		size_t* OpenTransitions = nullptr; // Bound only during serial replay.
		IRHICommandContext* SubmissionContext = nullptr;
		IRHICommandContext* GraphicsContextOverride = nullptr;
		ERHIPipeline RequiredPipeline = ERHIPipeline::None;
		FDynamicRHI::FRHIFinalizeContextsArgs* TranslationContexts = nullptr;
		const FRHIParallelRenderPassState* ChildPass = nullptr;
		bool bParallelTranslate = false;
		IRHICommandContext* ActiveContext = nullptr;

		std::unique_ptr<FRHICommandStorage> Storage;
		std::array<FShaderRHIRef, 2> GraphicsShaders;
		uint32 DirtyGraphicsSlots = 0;
		std::array<FRHIStaticUniformBufferBinding, static_cast<size_t>(ERHIUniformBufferStaticSlot::Count)> StaticUniformBuffers;
		ERecordingState RecordingState = ERecordingState::Recording;
		ERHIPipeline ActivePipeline = ERHIPipeline::None;
		bool bHasActiveGraphicsPipelineState = false;
		FRHIComputePipelineState* ActiveComputePipelineState = nullptr;
		std::shared_ptr<FPipelineState> ActiveGraphicsPipeline;
		std::shared_ptr<FPipelineState> ActiveComputePipeline;
		FRHIParallelRenderPassRef ActiveRenderPass;
		bool bRenderPassChild = false;
		std::shared_ptr<void> ActiveGPUSubmissionLease;
		uint32 DiagnosticRegionDepth = 0;
		std::vector<FRHIGPUTimingQuery*> ActiveGPUTimingQueries;
		std::vector<std::shared_ptr<void>> ActiveGPUTimingReservations;
		mutable uint64 NumRecordedDrawCommands = 0;
		mutable std::vector<std::shared_ptr<FRHIChildRecordingCounts>> PendingDrawCounts;

		friend class FRHIComputeCommandList;
		friend class FRHICommandList;
		friend class FRHISubCommandList;
		friend class FRHICommandListImmediate;
		friend class FRHICommandListExecutor;
	};

	// Compute commands are also available on every graphics command list.
	class FRHIComputeCommandList : public FRHICommandListBase
	{
	protected:
		FRHIComputeCommandList() = default;
		FRHIComputeCommandList(FRHIComputeCommandList&&) noexcept = default;
		auto operator=(FRHIComputeCommandList&&) noexcept -> FRHIComputeCommandList& = default;

	public:
		RHI_API auto SetComputePipelineState(FRHIComputePipelineState& State) -> void;
		RHI_API auto SetComputePipelineState(const FComputePipelineStateRef& Pipeline) -> void;
		RHI_API auto Dispatch(uint32 GroupCountX, uint32 GroupCountY,
			uint32 GroupCountZ) -> void;
		RHI_API auto DispatchIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset)
			-> void;
		RHI_API auto PushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void;
		RHI_API auto SetShaderParameters(FRHIShader* InShader, std::span<const FRHIShaderParameterResource> InResourceParameters) -> void;
		RHI_API auto SetStaticUniformBufferNativeView(ERHIUniformBufferStaticSlot Slot, FRHIShaderResourceView* View) -> bool;
		RHI_API auto SetStaticUniformBuffer(ERHIUniformBufferStaticSlot Slot, FRHIUniformBuffer* Uniform) -> void;
		RHI_API auto SetUniformBufferDynamicOffset(ERHIUniformBufferStaticSlot Slot, uint64 ByteOffset) -> void;
		RHI_API auto GetStaticUniformBuffer(ERHIUniformBufferStaticSlot Slot) const -> const FRHIStaticUniformBufferBinding&;
		RHI_API auto SetPreparedShaderParameters(std::shared_ptr<const FRHIShaderParameterBatch> Batch) -> void;
#if ENABLE_RHI_VALIDATION
		RHI_API void ValidatePoolEvent(FRHIResource* Resource, RHIValidation::EPoolEvent Event);
#endif
		// Acquire a transient root, transfer its allocation or discard its last owner.
		RHI_API auto AliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void;
		// Manual transitions publish whole resources. Internal barriers and
		// split Begin/End do not publish access.
		RHI_API void Transition(std::span<const FRHITransitionInfo> Infos);
		void Transition(const FRHITransitionInfo& Info) { Transition(std::span{&Info, 1}); }
		RHI_API void TransitionInternal(std::span<const FRHITransitionInfo> Infos);
		void TransitionInternal(const FRHITransitionInfo& Info) { TransitionInternal(std::span{&Info, 1}); }
		RHI_API void SetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos);
		RHI_API auto BeginTransition(std::shared_ptr<FRHITransition> Transition) -> void;
		RHI_API auto EndTransition(std::shared_ptr<FRHITransition> Transition) -> void;
	};

	class FRHISubCommandList;
	class FRHIIndependentSubCommandList;

	// A finite movable recorder. FinishRecording seals it without submitting it.
	class FRHICommandList : public FRHIComputeCommandList
	{
	public:
		RHI_API FRHICommandList();
		RHI_API ~FRHICommandList() override;
		RHI_API FRHICommandList(FRHICommandList&& Other) noexcept;
		RHI_API auto operator=(FRHICommandList&& Other) noexcept -> FRHICommandList&;

		FRHICommandList(const FRHICommandList&) = delete;
		auto operator=(const FRHICommandList&) -> FRHICommandList& = delete;

		auto GetActiveRenderTargetLayout() const -> const FRHIRenderTargetLayout* { return ActiveRenderPass ? &ActiveRenderPass->Info.RenderTargetLayout : nullptr; }
		auto ApplyCachedRenderTargets(FGraphicsPipelineStateInitializer& Initializer) const -> void
		{
			require(ActiveRenderPass);
			Initializer.SetRenderTargets(ActiveRenderPass->Info.RenderTargetLayout);
		}
		RHI_API auto BeginRenderPass(const FRHIRenderPassInfo& Info, FName Name) -> void;
		RHI_API auto EndRenderPass() -> void;
		RHI_API auto BeginDrawingViewport(FRHIViewport* Viewport, FRHITexture* RenderTargetTexture) -> void;
		RHI_API auto SetGraphicsPipelineState(FRHIGraphicsPipelineState& State) -> void;
		RHI_API auto SetGraphicsPipelineState(const FGraphicsPipelineStateRef& Pipeline) -> void;
		RHI_API auto BindVertexBuffer(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset) -> void;
		RHI_API auto BindIndexBuffer(FRHIBuffer* Buffer, uint32 Offset) -> void;
		RHI_API auto CopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination,
			std::span<const FRHIBufferCopyRegion> Regions) -> void;
		RHI_API auto CopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void;
		RHI_API auto CopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void;
		RHI_API auto CopyTexture(FRHITexture* Source, FRHITexture* Destination,
			std::span<const FRHITextureCopyRegion> Regions) -> void;
		RHI_API auto Draw(const FRHIDrawArguments& Arguments) -> void;
		RHI_API auto DrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void;
		RHI_API auto DrawIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset)
			-> void;
		RHI_API auto DrawIndexedIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset)
			-> void;
		RHI_API auto DrawIndexed(uint32 IndexCount, uint32 StartIndexLocation,
			int32 VertexOffset) -> void;
		RHI_API auto SetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ) -> void;
		RHI_API auto SetScissor(float MinX, float MinY, float Width, float Height) -> void;
		RHI_API auto SetDepthBias(float ConstantFactor, float Clamp,
			float SlopeFactor) -> void;
		// Borrow until the next request on this list. SetShaderParameters copies the submitted span.
		RHI_API auto GetScratchShaderParameters() -> std::vector<FRHIShaderParameterResource>&;
		RHI_API auto UsesGraphicsStaticSlot(ERHIUniformBufferStaticSlot Slot) const -> bool;

		// An owner may be dropped before publication. Once finished, a nonempty
		// ordinary list must be submitted, including lists owned by value.
		struct FRelease
		{
			RHI_API auto operator()(FRHICommandList* List) const noexcept -> void;
		private:
			static void Release(FRHICommandList* List, bool bAbandoned);
		};
		using FOwner = std::unique_ptr<FRHICommandList, FRelease>;

		// Capture by move in the producing task. FinishRecording is the final list access.
		template<class T>
		class TWriter
		{
		public:
			TWriter(TWriter&& Other) noexcept : List(std::exchange(Other.List, nullptr)), Done(std::move(Other.Done)) {}
			~TWriter() { if (List && !Done.IsCompleted()) List->CancelRecording(); }
			auto Get() const -> T& { require(List && !Done.IsCompleted()); return *List; }
		private:
			friend class FRHICommandList;
			friend class FRHISubCommandList;
			friend class FRHIIndependentSubCommandList;
			explicit TWriter(T& InList) : List(&InList), Done(InList.DispatchEvent)
			{
				require(!Done.IsCompleted());
				if constexpr (!std::is_same_v<T, FRHICommandList>) InList.PreparePublication();
			}
			T* List;
			Tasks::FTask Done;
		};
		RHI_API static auto CreateRecording() -> std::pair<FOwner, TWriter<FRHICommandList>>;
		RHI_API auto FinishRecording() -> void;
		RHI_API auto IsFinished() const -> bool;
		using FChildren = std::vector<std::unique_ptr<FRHISubCommandList>>;
		using FIndependentChildren = std::vector<std::unique_ptr<FRHIIndependentSubCommandList>>;
		// Records one complete graphics pass outside any existing pass. Each child establishes its own
		// draw bindings and dynamic state. Insertion transfers ownership immediately; recorders must
		// call FinishRecording as their last access. Native results execute in input order.
		RHI_API auto InsertParallelRenderPass(FRHIParallelRenderPassRef Pass, FChildren&& Children) -> void;
		// Each restricted child may start translating as soon as it publishes.
		RHI_API auto InsertIndependentRenderPass(FRHIParallelRenderPassRef Pass, FIndependentChildren&& Children) -> void;
		// Records an ordered group inside a pass whose begin/end are already owned by the caller.
		RHI_API auto ExecuteRenderPassChildren(FChildren&& Children) -> void;
		auto GetActiveRenderPass() const -> FRHIParallelRenderPassRef { return ActiveRenderPass; }

	private:
		auto ValidateIndirectDrawRecording(const char* OperationName, FRHIBuffer* ArgumentBuffer,
			uint64 Offset, size_t ArgumentSize) -> void;
		auto ApplyGraphicsStaticSlots() -> void;
		auto CountRecordedDrawCommand() -> void;

		friend class FRHISubCommandList;
		friend class FRHICommandListExecutor;
		friend class FRHICommandListImmediate;
		auto GatherPendingRecordings(std::vector<Tasks::FTask>& Out) const -> void;
		bool bRootRecording = false;
		Tasks::FTask DispatchEvent;
		Tasks::FTask PendingRecordings;
		RHI_API auto CancelRecording() -> void;
		auto PublishRecording() -> void;
		explicit FRHICommandList(FRHIComputeCommandList&& Prefix) noexcept;
		friend class RHIPrivate::FTranslationExecutor;
		friend class FRHICommandStorage;
		auto RecordRenderPassChildren(const FRHIParallelRenderPassRef& Pass, FChildren&& Children, bool bCompletePass) -> void;
	};

	// A graphics recorder for one shared pass identity. It cannot end
	// that pass or be queued as an independent command list.
	class FRHISubCommandList : public FRHICommandList
	{
	public:
		RHI_API explicit FRHISubCommandList(FRHIParallelRenderPassRef Pass);
		auto AcquireWriter() -> TWriter<FRHISubCommandList> { return TWriter<FRHISubCommandList>(*this); }
		// Inspect only on the recording owner or after publication.
		RHI_API auto AllowsIndependentTranslation() const -> bool;
		FRHISubCommandList(const FRHISubCommandList&) = delete;
		auto operator=(const FRHISubCommandList&) -> FRHISubCommandList& = delete;
	private:
		friend class FRHIIndependentSubCommandList;
		friend class FRHICommandList;
		template<class> friend class FRHICommandList::TWriter;
		RHI_API auto PreparePublication() -> void;
		auto GetPublication() const -> FRHIChildPublication;
		std::shared_ptr<FRHIChildPublication> Publication;
		RHI_API FRHISubCommandList(FRHIParallelRenderPassRef Pass, bool bRequireIndependent);
	};

	// A self-contained graphics recorder. The parent retains the same object across insertion.
	class FRHIIndependentSubCommandList final : private FRHISubCommandList
	{
	public:
		explicit FRHIIndependentSubCommandList(FRHIParallelRenderPassRef Pass)
			: FRHISubCommandList(std::move(Pass), true) {}
		using FRHISubCommandList::BindVertexBuffer;
		using FRHISubCommandList::BindIndexBuffer;
		using FRHISubCommandList::SetViewport;
		using FRHISubCommandList::SetScissor;
		using FRHISubCommandList::SetDepthBias;
		using FRHISubCommandList::Draw;
		using FRHISubCommandList::DrawIndexed;
		using FRHISubCommandList::DrawIndirect;
		using FRHISubCommandList::DrawIndexedIndirect;
		using FRHISubCommandList::FinishRecording;
		auto AcquireWriter() -> TWriter<FRHIIndependentSubCommandList> { return TWriter<FRHIIndependentSubCommandList>(*this); }
		auto SetGraphicsPipelineState(FRHIGraphicsPipelineState& State) -> void
		{ FRHISubCommandList::SetGraphicsPipelineState(State); }
		RHI_API auto SetPreparedShaderParameters(std::shared_ptr<const FRHIShaderParameterBatch> Batch) -> void;
	private:
		friend class FRHICommandList;
		friend class FRHICommandList::TWriter<FRHIIndependentSubCommandList>;
	};

	// Selects how far an immediate command-list flush advances queued RHI work.
	enum class EImmediateFlushType
	{
		WaitForOutstandingTasksOnly,
		DispatchToRHIThread,
		FlushRHIThread,
		FlushRHIThreadFlushResources
	};

	// Combines submission, resource cleanup, and frame-boundary work for an immediate flush.
	enum class ERHISubmitFlags
	{
		None = 0,
		SubmitToGPU = 1 << 0,
		DeleteResources = 1 << 1,
		FlushRHIThread = 1 << 2,
		EndFrame = 1 << 3,
		BeginFrame = 1 << 4,
	};

	ENUM_CLASS_FLAGS(ERHISubmitFlags)

	// Owns the primary timeline and immediate-only coordination operations.
	class FRHICommandListImmediate final : public FRHICommandList
	{
	public:
		// Source must be in TransferRead. The private snapshot may wait for readback
		// capacity without observing later writes to Source. Empty bytes indicate failure.
		RHI_API void EnqueueTextureSnapshot(FRHITexture* Source, FRHITextureOffset3D Offset,
			FRHITextureExtent3D Extent, std::function<void(FByteBuffer)> Completion);
		FRHICommandListImmediate(const FRHICommandListImmediate&) = delete;
		auto operator=(const FRHICommandListImmediate&)
			-> FRHICommandListImmediate& = delete;
		FRHICommandListImmediate(FRHICommandListImmediate&&) = delete;
		auto operator=(FRHICommandListImmediate&&)
			-> FRHICommandListImmediate& = delete;

		RHI_API static auto Get() -> FRHICommandListImmediate&;
		RHI_API ~FRHICommandListImmediate() override;
		RHI_API auto EndDrawingViewport(FRHIViewport* Viewport, bool bPresent, bool bLockToVsync) -> void;
		RHI_API auto QueueCommandList(FRHICommandList&& CommandList) -> void;
		// Reserve the ordered position of a CreateRecording owner, even before finish.
		RHI_API auto QueueCommandList(FOwner CommandList) -> void;
		auto GetExecutor() const -> FRHICommandListExecutor& { return *Executor; }
		// Dispatch now and return the open submission's event. Close before waiting.
		// This consumes zero frame slots. Inline mode replays locally.
		RHI_API auto DispatchToRHIThread() -> Tasks::FTask;
		RHI_API auto IsRHIThreadEnabled() const -> bool;
		// Diagnostic regions may span dispatch. Render passes, timing queries, buffer locks and GPU submissions block it.
		RHI_API auto CanDispatchToRHIThread() const -> bool;
		RHI_API auto ImmediateFlush(
			EImmediateFlushType FlushType,
			ERHISubmitFlags SubmitFlags = ERHISubmitFlags::None) -> void;
		// WriteOnly preserves untouched bytes. WriteOnlyDiscard makes them undefined
		// and may acquire an idle native version when CPUWriteDiscard was requested.
		// Unsupported mappings and exhausted pools use command-owned temporary bytes.
		RHI_API auto LockBuffer(FRHIBuffer* Buffer, uint32 Offset, uint32 Size, EResourceLockMode LockMode) -> void*;
		RHI_API auto UnlockBuffer(FRHIBuffer* Buffer) -> void;
		RHI_API auto ReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool;
		RHI_API auto BlockUntilGPUIdle() -> void;

		auto FinishRecording() -> void = delete;

	private:
		class FLockState;

		explicit FRHICommandListImmediate(FRHICommandListExecutor& InExecutor);
		auto HasOpenBufferLocks() const -> bool;

		FRHICommandListExecutor* Executor = nullptr;
		std::unique_ptr<FLockState> LockState;

		friend class FRHICommandListExecutor;
		friend class FDynamicRHI;
		friend class FRHIGPUBufferReadback;
	};

	// CPU completion of a closed submission. The event outlives its executor.
	class FRHICommandListFence
	{
	public:
		FRHICommandListFence() = default;
		auto IsComplete() const -> bool { return Completion.IsCompleted(); }
		RHI_API auto Wait() const -> void;

	private:
		explicit FRHICommandListFence(Tasks::FTask Event) : Completion(std::move(Event)) {}
		Tasks::FTask Completion;
		friend class FRHICommandListExecutor;
	};

	class FRHIThread;

	// Owns the immediate command list and replays immutable batches inline or on the RHI thread.
	class FRHICommandListExecutor
	{
	public:
		RHI_API FRHICommandListExecutor();
		RHI_API explicit FRHICommandListExecutor(IRHICommandContext& InGraphicsContext);
		RHI_API FRHICommandListExecutor(
			IRHICommandContext& InGraphicsContext,
			FRHIThread& InRHIThread);
		RHI_API ~FRHICommandListExecutor();

		FRHICommandListExecutor(const FRHICommandListExecutor&) = delete;
		auto operator=(const FRHICommandListExecutor&) -> FRHICommandListExecutor& = delete;

		RHI_API auto GetImmediateCommandList() -> FRHICommandListImmediate&;
		// None dispatches now. Its event completes when the shared submission closes.
		RHI_API auto Submit(ERHISubmitFlags SubmitFlags) -> Tasks::FTask;
		RHI_API auto SubmitBeginFrame() -> void;
		RHI_API auto SubmitEndFrame() -> void;
		// Seal the immediate prefix and return the CPU fence for that exact submission.
		RHI_API auto SubmitFence(ERHISubmitFlags SubmitFlags) -> FRHICommandListFence;
		// Close only previously dispatched work, leaving the current recorder untouched.
		RHI_API auto CreateFence() -> FRHICommandListFence;
		RHI_API auto GetLastSubmittedSerial() const -> uint64;
		RHI_API auto GetCompletedSerial() const -> uint64;
		RHI_API auto GetFrameNumber() const -> uint64;
		RHI_API auto GetStats() const -> FRHICommandListExecutorStats;
		RHI_API auto SetThreadedMode(FRHIThread& InRHIThread) -> void;
		RHI_API auto SetInlineMode() -> void;
		// Runs one ordered operation on the active replay owner. Threaded callers
		// block for the exact queue serial; inline diagnostics execute locally.
		// Callers report heap storage exclusively owned by the queued callback so
		// the RHI queue accounts it together with command payloads.
		RHI_API auto ExecuteSynchronousOperation(
			bool bFlushRecordedCommands,
			std::function<void()> Operation,
			size_t OwnedPayloadBytes = 0) -> void;

	private:
		class FState;

		auto Dispatch(ERHISubmitFlags SubmitFlags) -> Tasks::FTask;
		auto PrepareSynchronousOperation(bool bFlushRecordedCommands) -> void;
		auto SubmitContextOperation(std::function<void(IRHICommandContext&)> Operation,
			size_t OwnedPayloadBytes = 0) -> FRHICommandListFence;
		auto QueueCommandList(FRHICommandList::FOwner CommandList) -> void;
		auto SealImmediateSegment() -> void;
		auto WaitForCompletion(const Tasks::FTask& Completion) const -> void;
		auto ExecuteSynchronousContextOperation(
			bool bFlushRecordedCommands,
			std::function<void(IRHICommandContext&)> Operation,
			size_t OwnedPayloadBytes = 0) -> void;
		std::unique_ptr<FState> State;
		FRHICommandListImmediate CommandListImmediate;

		friend class FRHICommandListBase;
		friend class FRHICommandListImmediate;
		friend class FRHIGPUBufferReadback;
	};

	extern RHI_API FRHICommandListExecutor GCommandListExecutor;
	RHI_API auto RHIFlushDeferredResources() -> void;

	FORCEINLINE TRefCountPtr<FRHITexture> RHICreateTexture(const FRHITextureCreateDesc& CreateDesc)
	{
		return GDynamicRHI->RHICreateTexture(FRHICommandListImmediate::Get(), CreateDesc);
	}

	FORCEINLINE TRefCountPtr<FRHISampler> RHICreateSampler(const FRHISamplerDesc& CreateDesc)
	{
		return GDynamicRHI->RHICreateSampler(CreateDesc);
	}

	FORCEINLINE TRefCountPtr<FRHIBuffer> RHICreateBuffer(const FRHIBufferCreateDesc& CreateDesc)
	{
		return GDynamicRHI->RHICreateBuffer(FRHICommandListImmediate::Get(), CreateDesc);
	}
} // namespace Durin
