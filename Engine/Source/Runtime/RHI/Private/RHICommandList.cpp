#include "Backend/RHIShaderBufferBinding.h"
#include "Backend/RHITextureUpload.h"
#include "Backend/RHIDynamicBufferWrite.h"
#include "RHICommandList.h"
#include "Backend/RHICreation.h"
#include "Backend/RHIValidation.h"
#include "Backend/RHICompletionBackend.h"
#include "Backend/RHIPipelineStateCacheBackend.h"

#include "DynamicRHI.h"
#include "RHIContext.h"
#include "RHIThread.h"
#include "Threading/RunnableThread.h"
#include "Threading/Task.h"
#include "Templates/GuardValue.h"
#include <exception>
#include "Profiling/Profiling.h"

namespace Durin
{
	static thread_local bool GExecutingRHICommands = false;
	auto IsExecutingRHICommands() -> bool { return GExecutingRHICommands; }
	namespace
	{
		std::atomic<uint64> GInvalidDiagnosticRegionCount = 0;

		auto BufferTransitionsOverlap(const FRHIBufferTransition& A,
			const FRHIBufferTransition& B) -> bool
		{
			return A.Buffer == B.Buffer && A.Offset < B.Offset + B.Size
				&& B.Offset < A.Offset + A.Size;
		}

		auto TextureTransitionsOverlap(const FRHITextureTransition& A,
			const FRHITextureTransition& B) -> bool
		{
			return A.Texture == B.Texture
				&& EnumHasAnyFlags(A.Range.Aspects, B.Range.Aspects)
				&& A.Range.FirstMip < B.Range.FirstMip + B.Range.NumMips
				&& B.Range.FirstMip < A.Range.FirstMip + A.Range.NumMips
				&& A.Range.FirstArrayLayer < B.Range.FirstArrayLayer + B.Range.NumArrayLayers
				&& B.Range.FirstArrayLayer < A.Range.FirstArrayLayer + A.Range.NumArrayLayers;
		}

		[[noreturn]] auto FatalPayloadSizeOverflow() -> void
		{
			DURIN_FATAL("Recorded RHI command payload byte count overflowed.");
			std::terminate();
		}

		auto CheckedAddPayloadBytes(size_t Left, size_t Right) -> size_t
		{
			if (Right > std::numeric_limits<size_t>::max() - Left)
			{
				FatalPayloadSizeOverflow();
			}
			return Left + Right;
		}

		auto CanonicalizeShaderParameters(
			std::span<const FRHIShaderParameterResource> Input,
			std::vector<FRHIShaderParameterResource>& Output,
			bool bFallible = false) -> bool
		{
			auto Fail = [bFallible](const char* Message) -> bool {
				if (!bFallible) checkf(false, "{}", Message);
				return false;
			};
			Output.assign(Input.begin(), Input.end());
			for (FRHIShaderParameterResource& Parameter : Output)
			{
				if (Parameter.ResourceIndex != INDEX_NONE_U32)
				{
					if (!Parameter.Resource || Parameter.Resource->GetResourceType() != ERHIResourceType::UniformBuffer)
						return Fail("Resource table binding requires a logical Uniform Buffer.");
					const auto* Uniform = static_cast<const FRHIUniformBuffer*>(Parameter.Resource);
					const auto Table = Uniform->GetResourceTable();
					const auto Index = Parameter.ResourceIndex;
					if (Index >= Table.size() || Index >= Uniform->GetLayout().Resources.size())
						return Fail("Uniform resource member is outside its layout.");
					const auto& Member = Uniform->GetLayout().Resources[Index];
					const auto IsUniform = [](ERHIBindingType Type) { return Type == ERHIBindingType::UniformBuffer || Type == ERHIBindingType::UniformBufferDynamic; };
					if (Member.Type != Parameter.Type && !(IsUniform(Member.Type) && IsUniform(Parameter.Type)))
						return Fail("Uniform resource member type does not match its shader binding.");
					Parameter.Resource = Table[Index].GetReference();
					Parameter.ResourceIndex = INDEX_NONE_U32;
					if (Parameter.Type == ERHIBindingType::Texture)
					{
						if (Parameter.Resource && Parameter.Resource->GetResourceType() == ERHIResourceType::TextureReference)
							Parameter.Resource = static_cast<FRHITextureReference*>(Parameter.Resource)->GetReferencedTexture_RenderThread();
						if (!Parameter.Resource && Member.FallbackResourceIndex < Table.size()) Parameter.Resource = Table[Member.FallbackResourceIndex].GetReference();
					}
					if (!Parameter.Resource) return Fail("Uniform resource member has no resource or fallback.");
				}
				if (Parameter.Resource == nullptr || Parameter.Type == ERHIBindingType::Sampler) continue;
				if (Parameter.Type == ERHIBindingType::Texture || Parameter.Type == ERHIBindingType::StorageImage)
				{
					if (Parameter.Resource->GetResourceType() == ERHIResourceType::TextureView) continue;
					auto* TextureResource = Parameter.Resource;
					if (TextureResource->GetResourceType() == ERHIResourceType::TextureReference)
					{
						TextureResource = static_cast<FRHITextureReference*>(TextureResource)->GetReferencedTexture_RenderThread();
					}
					if (!TextureResource || TextureResource->GetResourceType() != ERHIResourceType::Texture)
						return Fail("Shader texture binding requires a texture or texture view.");
					auto* Texture = static_cast<FRHITexture*>(TextureResource);
					const auto Usage = Parameter.Type == ERHIBindingType::StorageImage
						? ERHITextureViewUsage::Storage : ERHITextureViewUsage::Sampled;
					if (!IsTextureViewDescValid(Texture, MakeDefaultTextureViewDesc(*Texture, Usage)))
						return Fail("Shader texture does not support the requested binding.");
					Parameter.Resource = Texture;
					continue;
				}

				if (Parameter.Type == ERHIBindingType::UniformBuffer
					|| Parameter.Type == ERHIBindingType::UniformBufferDynamic
					|| Parameter.Type == ERHIBindingType::StorageBuffer)
				{
					if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer)
					{
						if (Parameter.Type == ERHIBindingType::StorageBuffer)
							return Fail("Uniform parameters cannot be bound as storage.");
						const auto* Buffer = static_cast<const FRHIUniformBuffer*>(Parameter.Resource);
						if (Parameter.Offset > Buffer->GetSize()) return Fail("Uniform offset exceeds its size.");
						if (!Parameter.Size) Parameter.Size = Buffer->GetSize() - Parameter.Offset;
						const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
						const auto Alignment = std::max(16u, Caps ? Caps->MinUniformBufferOffsetAlignment : 0u);
						if (!Parameter.Size || Parameter.Size % 16 != 0 || Parameter.Offset % Alignment != 0
							|| Parameter.Size > Buffer->GetSize() - Parameter.Offset
							|| (Caps && Caps->MaxUniformBufferRange && Parameter.Size > Caps->MaxUniformBufferRange))
							return Fail("Uniform parameter range exceeds native binding limits.");
						continue;
					}
					const bool bView = Parameter.Resource->GetResourceType() == ERHIResourceType::BufferView;
					if (!bView && !IsBufferResource(Parameter.Resource))
						return Fail("Shader buffer binding requires a buffer or buffer view.");
					const auto [Buffer, Range] = ResolveShaderBufferBinding(Parameter);
					const bool bDynamic = Parameter.Type == ERHIBindingType::UniformBufferDynamic;
					const uint64 DynamicOffset = bDynamic ? Parameter.Offset : 0;
					const bool bStorage = Range.Type == ERHIBufferViewType::StructuredStorage
						|| Range.Type == ERHIBufferViewType::ByteAddressStorage;
					if (!(Parameter.Type == ERHIBindingType::StorageBuffer ? bStorage : Range.Type == ERHIBufferViewType::Uniform)
						|| !ValidateBufferViewDesc(Buffer, Range))
						return Fail("Shader buffer range is incompatible with its binding.");
					if (DynamicOffset > Buffer->GetSize() - Range.Offset
						|| Range.Size > Buffer->GetSize() - Range.Offset - DynamicOffset)
						return Fail("Dynamic uniform range exceeds its parent buffer.");
					continue;
				}
				return Fail("Unsupported shader parameter binding type.");
			}
			return true;
		}
	}

	auto FRHIShaderUniformBufferBinding::Prepare(FRHIShader* Shader, FRHIUniformBuffer* Uniform) const
		-> std::shared_ptr<const FRHIShaderParameterBatch>
	{
		if (!Uniform) return {};
		std::vector<FRHIShaderParameterResource> Parameters;
		Parameters.reserve(Slots.size());
		for (const auto& Slot : Slots)
			Parameters.push_back({.Resource = Uniform, .SetIndex = Slot.SetIndex, .BindingIndex = Slot.BindingIndex,
				.Type = Slot.Type, .ResourceIndex = Slot.ResourceIndex});
		return FRHIShaderParameterBatch::Create(Shader, Parameters);
	}

	auto FRHIShaderParameterBatch::Create(FRHIShader* InShader, std::span<const FRHIShaderParameterResource> InParameters)
		-> std::shared_ptr<const FRHIShaderParameterBatch>
	{
		if (!InShader || std::ranges::any_of(InParameters, [](const auto& Parameter) { return !Parameter.Resource; })) return {};
		auto Batch = std::shared_ptr<FRHIShaderParameterBatch>(new FRHIShaderParameterBatch);
		if (!CanonicalizeShaderParameters(InParameters, Batch->Parameters, true)) return {};
		Batch->Shader = InShader;
		Batch->Resources.reserve(Batch->Parameters.size());
		for (const auto& Parameter : Batch->Parameters) Batch->Resources.emplace_back(Parameter.Resource);
		return Batch;
	}

	auto FRHIShaderParameterBatch::GetRetainedPayloadBytes() const -> size_t
	{
		return CheckedAddPayloadBytes(Parameters.capacity() * sizeof(FRHIShaderParameterResource),
			Resources.capacity() * sizeof(TRefCountPtr<FRHIResource>));
	}

	class FRHICommandReplayContext
	{
	public:
		static auto SubmitPendingCommands(IRHICommandContext& Context) -> void
		{
			auto Batch = Context.RHIFinalizePendingCommands();
			Context.RHISubmitCommandLists(std::move(Batch));
		}

		explicit FRHICommandReplayContext(IRHICommandContext* InGraphicsContext = nullptr)
			: GraphicsContextOverride(InGraphicsContext)
		{
		}

		auto SetStorageOwner(std::shared_ptr<void> Owner) -> void
		{
			for (auto* Context : StorageContexts) Context->RHISetReplayStorageOwner({});
			StorageContexts.clear();
			StorageOwner = std::move(Owner);
			if (StorageOwner) AttachStorage(GetOperationContext("Replay storage"));
		}

		auto BeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void
		{
			require(!SubmissionContext);
			auto* Context = GetOperationContext("BeginGPUSubmission").RHIGetQueueContext(Desc.Queue);
			require(Context);
			AttachStorage(*Context);
			Context->RHIBeginGPUSubmission(Desc);
			SubmissionContext = Context;
			if (ActivePipeline != ERHIPipeline::None) ActiveContext = Context;
		}

		auto EndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void
		{
			require(SubmissionContext);
			SubmissionContext->RHIEndGPUSubmission(Signal);
			SubmissionContext = nullptr;
			SwitchPipeline(ActivePipeline);
		}

		auto SwitchPipeline(ERHIPipeline Pipeline) -> void
		{
			ActivePipeline = Pipeline;
			switch (Pipeline)
			{
			case ERHIPipeline::Graphics:
			case ERHIPipeline::Compute:
				if (SubmissionContext)
				{
					ActiveContext = SubmissionContext;
				}
				else if (GraphicsContextOverride)
				{
					ActiveContext = GraphicsContextOverride;
				}
				else
				{
					checkf(GDynamicRHI,
						"SwitchPipeline replay requires an initialized dynamic RHI.");
					ActiveContext = GDynamicRHI->RHIGetDefaultContext();
				}
				checkf(ActiveContext,
					"SwitchPipeline replay could not resolve a shared command context.");
				break;
			case ERHIPipeline::None:
				ActiveContext = nullptr;
				break;
			default:
				ActiveContext = nullptr;
				checkf(false, "SwitchPipeline replay encountered an unsupported pipeline.");
				break;
			}
		}

		auto GetGraphicsContext(const char* CommandName) const
			-> IRHICommandContext&
		{
			checkf(ActivePipeline == ERHIPipeline::Graphics && ActiveContext,
				"%s replay requires an active graphics pipeline.", CommandName);
			return *ActiveContext;
		}

		auto GetComputeContext(const char* CommandName) const
			-> IRHICommandContext&
		{
			checkf(ActivePipeline == ERHIPipeline::Compute && ActiveContext,
				"%s replay requires an active compute pipeline.", CommandName);
			return *ActiveContext;
		}

		auto GetPipelineContext(const char* CommandName) const
			-> IRHICommandContext&
		{
			checkf((ActivePipeline == ERHIPipeline::Graphics
				|| ActivePipeline == ERHIPipeline::Compute) && ActiveContext,
				"%s replay requires an active graphics or compute pipeline.", CommandName);
			return *ActiveContext;
		}

		auto GetOperationContext(const char* OperationName) const
			-> IRHICommandContext&
		{
			if (SubmissionContext) return *SubmissionContext;
			IRHICommandContext* Context = GraphicsContextOverride;
			if (!Context)
			{
				checkf(GDynamicRHI,
					"%s requires an initialized dynamic RHI.", OperationName);
				Context = GDynamicRHI->RHIGetDefaultContext();
			}
			checkf(Context, "%s could not resolve an RHI context.", OperationName);
			return *Context;
		}


		auto HasGraphicsContextOverride() const -> bool
		{
			return GraphicsContextOverride != nullptr;
		}

	private:
		auto AttachStorage(IRHICommandContext& Context) -> void
		{
			if (StorageOwner && !std::ranges::contains(StorageContexts, &Context))
			{
				StorageContexts.push_back(&Context);
				Context.RHISetReplayStorageOwner(StorageOwner);
			}
		}
		std::shared_ptr<void> StorageOwner;
		std::vector<IRHICommandContext*> StorageContexts;
		IRHICommandContext* SubmissionContext = nullptr;
		IRHICommandContext* GraphicsContextOverride = nullptr;
		IRHICommandContext* ActiveContext = nullptr;
		ERHIPipeline ActivePipeline = ERHIPipeline::None;
	};

	struct FReplayStorageScope
	{
		FRHICommandReplayContext* Context = nullptr;
		~FReplayStorageScope() { if (Context) Context->SetStorageOwner({}); }
	};

	struct FRHIChildRecordingCounts
	{
		struct FCounts { size_t Commands = 0, Bytes = 0; uint64 Draws = 0; };
		std::once_flag PublishOnce;
		std::atomic<bool> Published = false;
		FCounts Counts;
		FRHICommandList::FParallelPassTranslation* Translation = nullptr;
		auto Get() -> const FCounts&;
	};

	class FRHICommandStorage
	{
	public:
		using FCommandFunction = void (*)(void*, FRHICommandReplayContext&);
		using FCommandDestroyFunction = void (*)(void*);

		struct FAllocation
		{
			void* Node = nullptr;
			void* Payload = nullptr;
		};

		bool bRequireIndependentGraphics = false;
		bool bIndependentGraphicsOnly = true;
		auto TrackIndependentGraphics(bool bSupported) -> void
		{
			requiref(bSupported || !bRequireIndependentGraphics,
				"Independent child recording requires independently replayable graphics commands and bindings.");
			bIndependentGraphicsOnly &= bSupported;
		}
		// Binding commands own the references. Parent replay prepares each list before dispatching it.
		std::vector<FRHIShaderParameterResource> LogicalUniforms;
		auto TrackChildBindings(std::span<const FRHIShaderParameterResource> Parameters) -> void
		{
			TrackIndependentGraphics(GDynamicRHI && GDynamicRHI->RHICanTranslateShaderParameters(Parameters));
			if (bIndependentGraphicsOnly)
				for (const auto& Parameter : Parameters)
					if (IsUniformBufferResource(Parameter.Resource)) LogicalUniforms.push_back(Parameter);
		}
		std::vector<std::shared_ptr<FRHIChildRecordingCounts>> LateCounts;
		auto GetLateCounts() const -> FRHIChildRecordingCounts::FCounts
		{
			FRHIChildRecordingCounts::FCounts Total;
			for (const auto& Entry : LateCounts)
			{
				const auto& Part = Entry->Get();
				Total.Commands = CheckedAddPayloadBytes(Total.Commands, Part.Commands);
				Total.Bytes = CheckedAddPayloadBytes(Total.Bytes, Part.Bytes);
			}
			return Total;
		}
		FRHICommandStorage() = default;
		auto CountChildCommands(size_t Count) -> void { CommandCount = CheckedAddPayloadBytes(CommandCount, Count); }
		FRHICommandStorage(const FRHICommandStorage&) = delete;
		auto operator=(const FRHICommandStorage&) -> FRHICommandStorage& = delete;

		~FRHICommandStorage()
		{
			DestroyCommands();
		}

		auto Allocate(
			size_t PayloadSize,
			size_t PayloadAlignment,
			FCommandFunction Execute,
			FCommandDestroyFunction Destroy) -> FAllocation
		{
			check(PendingNode == nullptr);
			check(PayloadSize > 0);
			check(PayloadAlignment > 0);
			check(PayloadAlignment <= alignof(std::max_align_t));
			check((PayloadAlignment & (PayloadAlignment - 1)) == 0);

			const size_t AllocationSize = sizeof(FCommandNode)
				+ PayloadAlignment - 1 + PayloadSize;
			void* Allocation = AllocateBytes(
				AllocationSize, alignof(FCommandNode));
			auto* Node = std::construct_at(
				static_cast<FCommandNode*>(Allocation));
			std::byte* PayloadBegin = reinterpret_cast<std::byte*>(Node)
				+ sizeof(FCommandNode);
			const uintptr_t AlignedPayload =
				(reinterpret_cast<uintptr_t>(PayloadBegin)
					+ PayloadAlignment - 1)
				& ~(static_cast<uintptr_t>(PayloadAlignment) - 1);
			Node->Payload = reinterpret_cast<void*>(AlignedPayload);
			Node->PayloadSize = PayloadSize;
			Node->Execute = Execute;
			Node->Destroy = Destroy;
			PendingNode = Node;
			return {Node, Node->Payload};
		}

		auto Commit(void* OpaqueNode, size_t OwnedPayloadBytes) -> void
		{
			auto* Node = static_cast<FCommandNode*>(OpaqueNode);
			check(Node != nullptr && Node == PendingNode);
			Node->OwnedPayloadBytes = OwnedPayloadBytes;
			if (Tail)
			{
				Tail->Next = Node;
			}
			else
			{
				Head = Node;
			}
			Tail = Node;
			PendingNode = nullptr;
			++CommandCount;
			PayloadBytes = CheckedAddPayloadBytes(
				PayloadBytes,
				CheckedAddPayloadBytes(
					Node->PayloadSize, Node->OwnedPayloadBytes));
		}

		auto Replay(FRHICommandReplayContext& ReplayContext) -> void
		{
			check(PendingNode == nullptr);
			for (FCommandNode* Node = Head; Node; Node = Node->Next)
			{
				Node->Execute(Node->Payload, ReplayContext);
			}
		}

		auto GetCommandCount() const -> size_t
		{
			return CommandCount;
		}

		auto GetPayloadBytes() const -> size_t
		{
			return CheckedAddPayloadBytes(PayloadBytes, LogicalUniforms.capacity() * sizeof(FRHIShaderParameterResource));
		}

	private:
		struct alignas(std::max_align_t) FCommandNode
		{
			FCommandNode* Next = nullptr;
			void* Payload = nullptr;
			size_t PayloadSize = 0;
			size_t OwnedPayloadBytes = 0;
			FCommandFunction Execute = nullptr;
			FCommandDestroyFunction Destroy = nullptr;
		};

		struct FBlock
		{
			FBlock() = default;

			explicit FBlock(size_t InSize)
				: Data(static_cast<std::byte*>(::operator new(
					InSize,
					std::align_val_t{alignof(std::max_align_t)})))
				, Size(InSize)
			{
			}

			FBlock(const FBlock&) = delete;
			auto operator=(const FBlock&) -> FBlock& = delete;

			FBlock(FBlock&& Other) noexcept
				: Data(std::exchange(Other.Data, nullptr))
				, Size(std::exchange(Other.Size, 0))
				, Used(std::exchange(Other.Used, 0))
			{
			}

			auto operator=(FBlock&& Other) noexcept -> FBlock&
			{
				if (this != &Other)
				{
					Release();
					Data = std::exchange(Other.Data, nullptr);
					Size = std::exchange(Other.Size, 0);
					Used = std::exchange(Other.Used, 0);
				}
				return *this;
			}

			~FBlock()
			{
				Release();
			}

			auto Release() -> void
			{
				if (Data)
				{
					::operator delete(
						Data,
						std::align_val_t{alignof(std::max_align_t)});
					Data = nullptr;
				}
			}

			std::byte* Data = nullptr;
			size_t Size = 0;
			size_t Used = 0;
		};

		static constexpr size_t DefaultBlockSize = 16 * 1024;

		auto AllocateBytes(size_t Size, size_t Alignment) -> void*
		{
			check(Alignment <= alignof(std::max_align_t));
			auto TryAllocate = [Size, Alignment](FBlock& Block) -> void* {
				const uintptr_t Begin = reinterpret_cast<uintptr_t>(Block.Data)
					+ Block.Used;
				const uintptr_t Aligned = (Begin + Alignment - 1)
					& ~(static_cast<uintptr_t>(Alignment) - 1);
				const size_t NewUsed = static_cast<size_t>(
					Aligned - reinterpret_cast<uintptr_t>(Block.Data)) + Size;
				if (NewUsed > Block.Size)
				{
					return nullptr;
				}
				Block.Used = NewUsed;
				return reinterpret_cast<void*>(Aligned);
			};

			if (!Blocks.empty())
			{
				if (void* Allocation = TryAllocate(Blocks.back()))
				{
					return Allocation;
				}
			}

			Blocks.emplace_back(std::max(DefaultBlockSize, Size + Alignment));
			void* Allocation = TryAllocate(Blocks.back());
			check(Allocation);
			return Allocation;
		}

		auto DestroyCommands() -> void
		{
			check(PendingNode == nullptr);
			for (FCommandNode* Node = Head; Node;)
			{
				FCommandNode* Next = Node->Next;
				Node->Destroy(Node->Payload);
				std::destroy_at(Node);
				Node = Next;
			}
			Head = nullptr;
			Tail = nullptr;
			CommandCount = 0;
			PayloadBytes = 0;
		}

		std::vector<FBlock> Blocks;
		FCommandNode* Head = nullptr;
		FCommandNode* Tail = nullptr;
		FCommandNode* PendingNode = nullptr;
		size_t CommandCount = 0;
		size_t PayloadBytes = 0;
	};

	namespace
	{
		// Begin/end command nodes and the recorder share this lease. An early
		// payload retirement cannot cancel an end marker still waiting for replay.
		struct FGPUSubmissionRecordingLease final
		{
			FRHIQueueId Queue;
			FRHIGPUSyncPointRef Signal = FRHIGPUSyncPoint::Create();
			~FGPUSubmissionRecordingLease() { FRHIGPUSyncPointBackend::CancelUnassociated(Signal); }
		};

		struct FBeginGPUSubmissionCommand final
		{
			FRHIGPUSubmissionDesc Desc;
			std::shared_ptr<FGPUSubmissionRecordingLease> Lease;
			auto Execute(FRHICommandReplayContext& Context) -> void
			{ Context.BeginGPUSubmission(Desc); }
			auto GetOwnedPayloadBytes() const -> size_t
			{ return Desc.Waits.capacity() * sizeof(FRHIGPUSyncPointRef); }
		};
		struct FEndGPUSubmissionCommand final
		{
			std::shared_ptr<FGPUSubmissionRecordingLease> Lease;
			auto Execute(FRHICommandReplayContext& Context) -> void
			{ Context.EndGPUSubmission(Lease->Signal); }
		};

		struct FQueueOwnershipCommand
		{
			std::shared_ptr<FRHIQueueTransfer> Transfer;
			bool bRelease;
			auto Execute(FRHICommandReplayContext& Context) -> void
			{
				auto& RHIContext = Context.GetOperationContext("QueueOwnership");
				if (bRelease) RHIContext.RHIReleaseQueueOwnership(Transfer);
				else RHIContext.RHIAcquireQueueOwnership(Transfer);
			}
		};

		struct FSwitchPipelineCommand
		{
			explicit FSwitchPipelineCommand(ERHIPipeline InPipeline)
				: Pipeline(InPipeline)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.SwitchPipeline(Pipeline);
			}

			ERHIPipeline Pipeline;
		};

		struct FBeginRenderPassCommand
		{
			FRHIParallelRenderPassRef Pass;
			auto Execute(FRHICommandReplayContext& Context) -> void
			{
				Context.GetGraphicsContext("BeginRenderPass").RHIBeginRenderPass(Pass->Info, Pass->Name);
			}
			auto GetOwnedPayloadBytes() const -> size_t { return sizeof(FRHIParallelRenderPassInfo); }
		};
		struct FBeginDiagnosticRegionCommand
		{
			explicit FBeginDiagnosticRegionCommand(std::string_view InName)
				: Name(InName)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetOperationContext("BeginDiagnosticRegion")
					.RHIBeginDiagnosticRegion(Name);
			}

			auto GetOwnedPayloadBytes() const -> size_t { return Name.size(); }

			std::string Name;
		};

		struct FEndDiagnosticRegionCommand
		{
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetOperationContext("EndDiagnosticRegion")
					.RHIEndDiagnosticRegion();
			}
		};

		struct FGPUTimingRecordingReservation
		{
			explicit FGPUTimingRecordingReservation(FRHIGPUTimingQuery* InQuery)
				: Query(InQuery) {}
			~FGPUTimingRecordingReservation()
			{
				if (Query) Query->CancelRecording();
			}
			TRefCountPtr<FRHIGPUTimingQuery> Query;
		};

		struct FBeginGPUTimingQueryCommand
		{
			explicit FBeginGPUTimingQueryCommand(
				std::shared_ptr<FGPUTimingRecordingReservation> InReservation)
				: Reservation(std::move(InReservation)) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetOperationContext("BeginGPUTimingQuery")
					.RHIBeginGPUTimingQuery(Reservation->Query.GetReference());
			}
			std::shared_ptr<FGPUTimingRecordingReservation> Reservation;
		};

		struct FEndGPUTimingQueryCommand
		{
			explicit FEndGPUTimingQueryCommand(
				std::shared_ptr<FGPUTimingRecordingReservation> InReservation)
				: Reservation(std::move(InReservation)) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetOperationContext("EndGPUTimingQuery")
					.RHIEndGPUTimingQuery(Reservation->Query.GetReference());
			}
			std::shared_ptr<FGPUTimingRecordingReservation> Reservation;
		};

		struct FEndRenderPassCommand
		{
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("EndRenderPass")
					.RHIEndRenderPass();
			}
		};

		struct FBeginDrawingViewportCommand
		{
			FBeginDrawingViewportCommand(
				FRHIViewport* InViewport,
				FRHITexture* InRenderTargetTexture)
				: Viewport(InViewport)
				, RenderTargetTexture(InRenderTargetTexture)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				auto& Context = ReplayContext.GetGraphicsContext("BeginDrawingViewport");
				if (auto Batch = Context.RHIFinalizeBeforeBeginDrawingViewport())
					Context.RHISubmitCommandLists(std::move(Batch));
				Context.RHIBeginDrawingViewport(Viewport, RenderTargetTexture);
			}

			TRefCountPtr<FRHIViewport> Viewport;
			TRefCountPtr<FRHITexture> RenderTargetTexture;
		};

		struct FEndDrawingViewportCommand
		{
			FEndDrawingViewportCommand(
				FRHIViewport* InViewport,
				bool bInPresent,
				bool bInLockToVsync)
				: Viewport(InViewport)
				, bPresent(bInPresent)
				, bLockToVsync(bInLockToVsync)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				auto& Context = ReplayContext.GetGraphicsContext("EndDrawingViewport");
				if (bPresent)
				{
					if (auto Batch = Context.RHIFinalizeForPresent(Viewport))
						Context.RHISubmitCommandLists(std::move(Batch));
				}
				Context.RHIEndDrawingViewport(Viewport, bPresent, bLockToVsync);
			}

			TRefCountPtr<FRHIViewport> Viewport;
			bool bPresent;
			bool bLockToVsync;
		};

		struct FSetGraphicsPipelineStateCommand
		{
			explicit FSetGraphicsPipelineStateCommand(
				FRHIGraphicsPipelineState& InState)
				: State(&InState)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("SetGraphicsPipelineState")
					.RHISetGraphicsPipelineState(*State);
			}

			TRefCountPtr<FRHIGraphicsPipelineState> State;
		};

		struct FSetComputePipelineStateCommand
		{
			explicit FSetComputePipelineStateCommand(
				FRHIComputePipelineState& InState)
				: State(&InState)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetComputeContext("SetComputePipelineState")
					.RHISetComputePipelineState(*State);
			}

			TRefCountPtr<FRHIComputePipelineState> State;
		};
		struct FWaitForPipelineCommand
		{
			FPipelineCompilation Request;
			auto Execute(FRHICommandReplayContext&) -> void { FRHIPipelineStateCacheBackend::WaitForRequiredPipeline(Request); }
		};

		struct FSetCachedPipelineStateCommand
		{
			explicit FSetCachedPipelineStateCommand(FPipelineCompilation InRequest, std::shared_ptr<FPipelineState> InPipeline)
				: Request(std::move(InRequest)), Pipeline(std::move(InPipeline)) {}
			auto Execute(FRHICommandReplayContext& Context) -> void
			{
				FRHIPipelineStateCacheBackend::WaitForRequiredPipeline(Request);
				if (Request.IsCompute())
				{
					auto Native = FRHIPipelineStateCacheBackend::GetComputePipeline(Request);
					if (!Native) RHITerminateOnFailure("Compute PSO", "Required pipeline is not ready for replay");
					Context.GetComputeContext("SetComputePipelineState").RHISetComputePipelineState(*Native);
				}
				else
				{
					auto Native = FRHIPipelineStateCacheBackend::GetGraphicsPipeline(Request);
					if (!Native) RHITerminateOnFailure("Graphics PSO", "Required pipeline is not ready for replay");
					Context.GetGraphicsContext("SetGraphicsPipelineState").RHISetGraphicsPipelineState(*Native);
				}
			}
			FPipelineCompilation Request;
			std::shared_ptr<FPipelineState> Pipeline;
		};

		struct FBindVertexBufferCommand
		{
			FBindVertexBufferCommand(
				uint32 InStreamIndex,
				FRHIBuffer* InBuffer,
				uint32 InOffset)
				: StreamIndex(InStreamIndex), Buffer(InBuffer), Offset(InOffset)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("BindVertexBuffer")
					.RHIBindVertexBuffer(StreamIndex, Buffer.GetReference(), Offset);
			}

			uint32 StreamIndex;
			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset;
		};

		struct FBindIndexBufferCommand
		{
			FBindIndexBufferCommand(FRHIBuffer* InBuffer, uint32 InOffset)
				: Buffer(InBuffer), Offset(InOffset)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("BindIndexBuffer")
					.RHIBindIndexBuffer(Buffer.GetReference(), Offset);
			}

			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset;
		};

		struct FBufferTransitionCommand
		{
			explicit FBufferTransitionCommand(
				std::span<const FRHIBufferTransition> InTransitions)
				: Transitions(InTransitions.begin(), InTransitions.end())
			{
				Resources.reserve(Transitions.size());
				for (const FRHIBufferTransition& Transition : Transitions)
				{
					Resources.emplace_back(Transition.Buffer);
				}
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetOperationContext("TransitionBuffers")
					.RHITransitionBuffers(Transitions);
			}

			auto GetOwnedPayloadBytes() const -> size_t
			{
				return CheckedAddPayloadBytes(
					Transitions.capacity() * sizeof(Transitions.front()),
					Resources.capacity() * sizeof(Resources.front()));
			}

			std::vector<FRHIBufferTransition> Transitions;
			std::vector<TRefCountPtr<FRHIBuffer>> Resources;
		};

		struct FTextureTransitionCommand
		{
			explicit FTextureTransitionCommand(
				std::span<const FRHITextureTransition> InTransitions)
				: Transitions(InTransitions.begin(), InTransitions.end())
			{
				Resources.reserve(Transitions.size());
				for (const FRHITextureTransition& Transition : Transitions)
				{
					Resources.emplace_back(Transition.Texture);
				}
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetOperationContext("TransitionTextures")
					.RHITransitionTextures(Transitions);
			}

			auto GetOwnedPayloadBytes() const -> size_t
			{
				return CheckedAddPayloadBytes(
					Transitions.capacity() * sizeof(Transitions.front()),
					Resources.capacity() * sizeof(Resources.front()));
			}

			std::vector<FRHITextureTransition> Transitions;
			std::vector<TRefCountPtr<FRHITexture>> Resources;
		};

		struct FBeginTransitionCommand
		{
			explicit FBeginTransitionCommand(std::shared_ptr<FRHITransition> InTransition)
				: Transition(std::move(InTransition)) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("BeginTransition")
					.RHIBeginTransition(Transition);
			}
			std::shared_ptr<FRHITransition> Transition;
		};

		struct FAliasingBarrierCommand
		{
			FAliasingBarrierCommand(FRHIResource* InBefore, FRHIResource* InAfter)
				: Before(InBefore), After(InAfter) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("AliasingBarrier")
					.RHIAliasingBarrier({Before.GetReference(), After.GetReference()});
			}
			TRefCountPtr<FRHIResource> Before, After;
		};

		struct FEndTransitionCommand
		{
			explicit FEndTransitionCommand(std::shared_ptr<FRHITransition> InTransition)
				: Transition(std::move(InTransition)) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("EndTransition")
					.RHIEndTransition(Transition);
			}
			std::shared_ptr<FRHITransition> Transition;
		};

		template<typename RegionType>
		auto GetRegionPayloadBytes(const std::vector<RegionType>& Regions) -> size_t
		{
			return Regions.capacity() * sizeof(Regions.front());
		}

		struct FCopyBufferCommand
		{
			FCopyBufferCommand(FRHIBuffer* InSource, FRHIBuffer* InDestination,
				std::span<const FRHIBufferCopyRegion> InRegions)
				: Source(InSource), Destination(InDestination), Regions(InRegions.begin(), InRegions.end()) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("CopyBuffer")
					.RHICopyBuffer(Source.GetReference(), Destination.GetReference(), Regions);
			}
			auto GetOwnedPayloadBytes() const -> size_t { return GetRegionPayloadBytes(Regions); }
			TRefCountPtr<FRHIBuffer> Source;
			TRefCountPtr<FRHIBuffer> Destination;
			std::vector<FRHIBufferCopyRegion> Regions;
		};

		struct FCopyBufferToTextureCommand
		{
			FCopyBufferToTextureCommand(FRHIBuffer* InSource, FRHITexture* InDestination,
				std::span<const FRHIBufferTextureCopyRegion> InRegions)
				: Source(InSource), Destination(InDestination), Regions(InRegions.begin(), InRegions.end()) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("CopyBufferToTexture")
					.RHICopyBufferToTexture(Source.GetReference(), Destination.GetReference(), Regions);
			}
			auto GetOwnedPayloadBytes() const -> size_t { return GetRegionPayloadBytes(Regions); }
			TRefCountPtr<FRHIBuffer> Source;
			TRefCountPtr<FRHITexture> Destination;
			std::vector<FRHIBufferTextureCopyRegion> Regions;
		};

		struct FCopyTextureToBufferCommand
		{
			FCopyTextureToBufferCommand(FRHITexture* InSource, FRHIBuffer* InDestination,
				std::span<const FRHIBufferTextureCopyRegion> InRegions)
				: Source(InSource), Destination(InDestination), Regions(InRegions.begin(), InRegions.end()) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("CopyTextureToBuffer")
					.RHICopyTextureToBuffer(Source.GetReference(), Destination.GetReference(), Regions);
			}
			auto GetOwnedPayloadBytes() const -> size_t { return GetRegionPayloadBytes(Regions); }
			TRefCountPtr<FRHITexture> Source;
			TRefCountPtr<FRHIBuffer> Destination;
			std::vector<FRHIBufferTextureCopyRegion> Regions;
		};

		struct FCopyTextureCommand
		{
			FCopyTextureCommand(FRHITexture* InSource, FRHITexture* InDestination,
				std::span<const FRHITextureCopyRegion> InRegions)
				: Source(InSource), Destination(InDestination), Regions(InRegions.begin(), InRegions.end()) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("CopyTexture")
					.RHICopyTexture(Source.GetReference(), Destination.GetReference(), Regions);
			}
			auto GetOwnedPayloadBytes() const -> size_t { return GetRegionPayloadBytes(Regions); }
			TRefCountPtr<FRHITexture> Source;
			TRefCountPtr<FRHITexture> Destination;
			std::vector<FRHITextureCopyRegion> Regions;
		};

		struct FDrawCommand
		{
			explicit FDrawCommand(FRHIDrawArguments InArguments)
				: Arguments(InArguments) {}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("Draw")
					.RHIDraw(Arguments);
			}

			FRHIDrawArguments Arguments;
		};

		struct FDrawIndexedCommand
		{
			explicit FDrawIndexedCommand(FRHIDrawIndexedArguments InArguments)
				: Arguments(InArguments) {}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("DrawIndexed")
					.RHIDrawIndexed(Arguments);
			}

			FRHIDrawIndexedArguments Arguments;
		};

		struct FDrawIndirectCommand
		{
			FDrawIndirectCommand(FRHIBuffer* InBuffer, uint64 InOffset)
				: Buffer(InBuffer), Offset(InOffset) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetGraphicsContext("DrawIndirect")
					.RHIDrawIndirect(Buffer.GetReference(), Offset);
			}
			TRefCountPtr<FRHIBuffer> Buffer;
			uint64 Offset = 0;
		};

		struct FDrawIndexedIndirectCommand
		{
			FDrawIndexedIndirectCommand(FRHIBuffer* InBuffer, uint64 InOffset)
				: Buffer(InBuffer), Offset(InOffset) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetGraphicsContext("DrawIndexedIndirect")
					.RHIDrawIndexedIndirect(Buffer.GetReference(), Offset);
			}
			TRefCountPtr<FRHIBuffer> Buffer;
			uint64 Offset = 0;
		};

		struct FDispatchCommand
		{
			FDispatchCommand(uint32 InX, uint32 InY, uint32 InZ)
				: X(InX), Y(InY), Z(InZ) {}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetComputeContext("Dispatch")
					.RHIDispatch(X, Y, Z);
			}

			uint32 X;
			uint32 Y;
			uint32 Z;
		};

		struct FDispatchIndirectCommand
		{
			FDispatchIndirectCommand(FRHIBuffer* InBuffer, uint64 InOffset)
				: Buffer(InBuffer), Offset(InOffset) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetComputeContext("DispatchIndirect")
					.RHIDispatchIndirect(Buffer.GetReference(), Offset);
			}
			TRefCountPtr<FRHIBuffer> Buffer;
			uint64 Offset = 0;
		};

		struct FSetViewportCommand
		{
			FSetViewportCommand(float A, float B, float C, float D, float E, float F)
				: MinX(A), MinY(B), MinZ(C), MaxX(D), MaxY(E), MaxZ(F)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("SetViewport")
					.RHISetViewport(MinX, MinY, MinZ, MaxX, MaxY, MaxZ);
			}

			float MinX, MinY, MinZ, MaxX, MaxY, MaxZ;
		};

		struct FSetScissorCommand
		{
			FSetScissorCommand(float A, float B, float C, float D)
				: MinX(A), MinY(B), Width(C), Height(D)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("SetScissor")
					.RHISetScissor(MinX, MinY, Width, Height);
			}

			float MinX, MinY, Width, Height;
		};

		struct FSetDepthBiasCommand
		{
			FSetDepthBiasCommand(float InConstantFactor, float InClamp,
				float InSlopeFactor)
				: ConstantFactor(InConstantFactor), Clamp(InClamp),
				  SlopeFactor(InSlopeFactor)
			{
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetGraphicsContext("SetDepthBias")
					.RHISetDepthBias(ConstantFactor, Clamp, SlopeFactor);
			}

			float ConstantFactor, Clamp, SlopeFactor;
		};

		struct FPushConstantsCommand
		{
			FPushConstantsCommand(
				EShaderStageFlags InStageFlags,
				uint32 InOffset,
				uint32 InSize,
				const void* InData)
				: StageFlags(InStageFlags), Offset(InOffset), Data(InSize)
			{
				check(InSize == 0 || InData);
				if (InSize != 0)
				{
					std::memcpy(Data.data(), InData, InSize);
				}
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetPipelineContext("PushConstants")
					.RHIPushConstants(
						StageFlags, Offset, static_cast<uint32>(Data.size()), Data.data());
			}

			auto GetOwnedPayloadBytes() const -> size_t
			{
				return Data.capacity() * sizeof(Data.front());
			}

			EShaderStageFlags StageFlags;
			uint32 Offset;
			FByteBuffer Data;
		};

		struct FBufferWriteCommand
		{
			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset;
			std::shared_ptr<const FRHIBufferUploadData> Data;
			bool bDiscard = false;
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				auto& Context = ReplayContext.GetOperationContext("WriteBuffer");
				if (bDiscard) Buffer->PrepareDiscardWrite(Context);
				Context.RHIWriteBuffer(Buffer.GetReference(), Offset, Data->GetData(), FRHICommandReplayContext::SubmitPendingCommands);
			}
			auto GetOwnedPayloadBytes() const -> size_t { return Data->GetOwnedPayloadBytes(); }
		};

		struct FBufferMappedWriteCommand
		{
			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset;
			uint32 Size;
			std::shared_ptr<FRHIBufferMappedWrite> Write;
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				Write->Commit(ReplayContext.GetOperationContext("MappedWriteBuffer"),
					Buffer.GetReference(), Offset, Size);
			}
		};

		struct FTextureReadbackCommand
		{
			TRefCountPtr<FRHITexture> Texture;
			uint32 MipIndex;
			uint32 ArraySlice;
			std::shared_ptr<RHIPrivate::FReadbackState> Request;
			bool bReplayed = false;
			~FTextureReadbackCommand() { if (!bReplayed) Request->Abandon(); }
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("TextureReadback")
					.RHIEnqueueTextureReadback(Texture.GetReference(), MipIndex, ArraySlice, Request, FRHICommandReplayContext::SubmitPendingCommands);
				bReplayed = true;
			}
		};
		struct FBufferReadbackCommand
		{
			TRefCountPtr<FRHIBuffer> Source;
			uint32 Offset, NumBytes;
			std::shared_ptr<RHIPrivate::FReadbackState> Request;
			bool bReplayed = false;
			~FBufferReadbackCommand() { if (!bReplayed) Request->Abandon(); }
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("BufferReadback").RHIEnqueueBufferReadback(
					Source.GetReference(), Offset, NumBytes, Request, FRHICommandReplayContext::SubmitPendingCommands);
				bReplayed = true;
			}
		};
		struct FPollReadbacksCommand
		{
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetOperationContext("PollReadbacks")
					.RHIPollReadbacks();
			}
		};

		struct FInitializeTextureCommand
		{
			explicit FInitializeTextureCommand(FRHITexture* InTexture)
				: Texture(InTexture)
			{
				check(Texture);
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetOperationContext("InitializeTexture")
					.RHIInitializeTexture(Texture.GetReference());
			}

			TRefCountPtr<FRHITexture> Texture;
		};


		struct FUpdateTextureCommand
		{
			TRefCountPtr<FRHITexture> Texture;
			std::shared_ptr<const FRHITextureUploadData> Data;
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				auto& Context = ReplayContext.GetOperationContext(
					Data->IsVolume() ? "UpdateTexture3D" : "UpdateTexture2D");
				if (Data->IsVolume())
					Context.RHIUpdateTexture3D(Texture, Data->GetMip(), Data->GetRegion3D(),
						Data->GetLayout().RowPitch, Data->GetLayout().DepthPitch, Data->GetData(), FRHICommandReplayContext::SubmitPendingCommands);
				else
					Context.RHIUpdateTexture2D(Texture, Data->GetMip(), Data->GetLayer(),
						Data->GetRegion2D(), Data->GetLayout().RowPitch, Data->GetData(), FRHICommandReplayContext::SubmitPendingCommands);
			}
			auto GetOwnedPayloadBytes() const -> size_t { return Data->GetData().size(); }
		};

		struct FSetPreparedShaderParametersCommand
		{
			explicit FSetPreparedShaderParametersCommand(std::shared_ptr<const FRHIShaderParameterBatch> InBatch)
				: Batch(std::move(InBatch)) {}
			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext.GetPipelineContext("SetPreparedShaderParameters")
					.RHISetShaderParameters(Batch->GetShader(), Batch->GetParameters());
			}
			auto GetOwnedPayloadBytes() const -> size_t
			{
				// Conservative per-reference charge preserves queue admission bounds.
				return Batch->GetRetainedPayloadBytes();
			}
			std::shared_ptr<const FRHIShaderParameterBatch> Batch;
		};

		struct FSetShaderParametersCommand
		{
			FSetShaderParametersCommand(
				FRHIShader* InShader,
				std::span<const FRHIShaderParameterResource> InParameters)
				: Shader(InShader)
				, Parameters(InParameters.begin(), InParameters.end())
			{
				Resources.reserve(Parameters.size());
				for (FRHIShaderParameterResource& Parameter : Parameters)
				{
					Resources.emplace_back(Parameter.Resource);
					Parameter.Resource = Resources.back().GetReference();
				}
			}

			auto Execute(FRHICommandReplayContext& ReplayContext) -> void
			{
				ReplayContext
					.GetPipelineContext("SetShaderParameters")
					.RHISetShaderParameters(Shader.GetReference(), Parameters);
			}

			auto GetOwnedPayloadBytes() const -> size_t
			{
				const size_t ParameterBytes = Parameters.capacity()
					* sizeof(Parameters.front());
				const size_t ResourceBytes = Resources.capacity()
					* sizeof(Resources.front());
				return CheckedAddPayloadBytes(ParameterBytes, ResourceBytes);
			}

			TRefCountPtr<FRHIShader> Shader;
			std::vector<FRHIShaderParameterResource> Parameters;
			std::vector<TRefCountPtr<FRHIResource>> Resources;
		};

		auto DeleteDeferredResources() -> void
		{
			std::vector<FRHIResource*> ResourcesToDelete;
			while (true)
			{
				FRHIResource::GatherResourcesToDelete(ResourcesToDelete);
				if (ResourcesToDelete.empty())
				{
					break;
				}
				FRHIResource::DeleteResources(ResourcesToDelete);
				ResourcesToDelete.clear();
			}
		}
	}

	auto RHIFlushDeferredResources() -> void
	{
		DeleteDeferredResources();
	}

	class FRHICommandListExecutor::FState
	{
	public:
		class FBatch
		{
		public:
			explicit FBatch(std::unique_ptr<FRHICommandStorage>&& InStorage, bool bInFiniteList)
				: Storage(std::move(InStorage)), bFiniteList(bInFiniteList)
			{
				check(Storage);
			}

			FBatch(Tasks::TTask<FRHICommandList>&& InRecording, ERHIPipeline InParentPipeline)
				: Recording(std::move(InRecording)), ParentPipeline(InParentPipeline) {}

			FBatch(FBatch&&) noexcept = default;
			auto operator=(FBatch&&) noexcept -> FBatch& = default;
			FBatch(const FBatch&) = delete;
			auto operator=(const FBatch&) -> FBatch& = delete;

			auto GetRecordingTask() const -> Tasks::FTask { return Recording; }

			auto GetLateCounts() const -> FRHIChildRecordingCounts::FCounts
			{
				auto Counts = Storage->GetLateCounts();
				if (Recording.IsValid())
				{
					Counts.Commands = CheckedAddPayloadBytes(Counts.Commands, Storage->GetCommandCount());
					Counts.Bytes = CheckedAddPayloadBytes(Counts.Bytes, Storage->GetPayloadBytes());
				}
				return Counts;
			}

			auto Replay(FRHICommandReplayContext& ReplayContext, const std::shared_ptr<void>& Owner) -> void
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Batch.Replay");
				check(State == EState::Submitted);
				bool bRestorePipeline = false;
				if (Recording.IsValid())
				{
					require(Recording.IsCompleted());
					auto& List = Recording.GetResult();
					requiref(List.IsFinished() && !List.bRenderPassChild,
						"Async command-list task must publish one finished independent list.");
					Storage = List.DetachStorage();
					List.MarkAdmitted();
					bRestorePipeline = Storage->GetCommandCount() && List.ActivePipeline != ParentPipeline;
				}

				std::unique_ptr<IRHICommandContext> Primary;
				if (bFiniteList && Storage->GetCommandCount() && (GDynamicRHI || ReplayContext.HasGraphicsContextOverride()))
					Primary = ReplayContext.GetOperationContext("AcquirePrimaryContext").RHIAcquirePrimaryContext();
				if (Primary)
				{
					FRHICommandReplayContext Translation(Primary.get());
					FReplayStorageScope Retention{&Translation};
					Translation.SetStorageOwner(Owner);
					Storage->Replay(Translation);
					Primary->RHIFinishPrimaryTranslation();
				}
				else
				{
					Storage->Replay(ReplayContext);
					if (bRestorePipeline) ReplayContext.SwitchPipeline(ParentPipeline);
				}
				State = EState::Consumed;
			}

			auto GetCommandCount() const -> size_t
			{
				return Storage ? Storage->GetCommandCount() : 0;
			}

			auto GetPayloadBytes() const -> size_t
			{
				return Storage ? Storage->GetPayloadBytes() : 0;
			}

		private:
			enum class EState : uint8
			{
				Submitted,
				Consumed
			};

			std::unique_ptr<FRHICommandStorage> Storage;
			Tasks::TTask<FRHICommandList> Recording;
			ERHIPipeline ParentPipeline = ERHIPipeline::None;
			bool bFiniteList = true;
			EState State = EState::Submitted;
		};

		class FSubmissionGroup
		{
		public:
			FSubmissionGroup(
				ERHISubmitFlags InFlags,
				std::vector<FBatch>&& InBatches)
				: Flags(InFlags)
				, Batches(std::make_shared<std::vector<FBatch>>(std::move(InBatches)))
			{
				BatchCount = Batches->size();
				for (FBatch& Batch : *Batches)
				{
					CommandCount = CheckedAddPayloadBytes(
						CommandCount, Batch.GetCommandCount());
					PayloadBytes = CheckedAddPayloadBytes(
						PayloadBytes, Batch.GetPayloadBytes());
				}
			}
			FSubmissionGroup(FSubmissionGroup&&) noexcept = default;
			FSubmissionGroup(const FSubmissionGroup&) = delete;
			auto operator=(const FSubmissionGroup&)
				-> FSubmissionGroup& = delete;

			auto GetRecordingTask(size_t Index) const -> Tasks::FTask { return (*Batches)[Index].GetRecordingTask(); }

			auto Translate(FRHICommandReplayContext& ReplayContext, size_t Begin, size_t End)
				-> FRHIChildRecordingCounts::FCounts
			{
				FRHIChildRecordingCounts::FCounts Total;
				for (size_t Index = Begin; Index < End; ++Index)
				{
					auto& Batch = (*Batches)[Index];
					Batch.Replay(ReplayContext, Batches);
					const auto Counts = Batch.GetLateCounts();
					Total.Commands += Counts.Commands;
					Total.Bytes += Counts.Bytes;
				}
				return Total;
			}

			auto ReleaseBatches() -> void
			{
				Batches.reset();
			}

			auto GetStorageOwner() const -> std::shared_ptr<void> { return Batches; }
			auto GetFlags() const -> ERHISubmitFlags { return Flags; }
			auto GetBatchCount() const -> size_t { return BatchCount; }
			auto GetCommandCount() const -> size_t { return CommandCount; }
			auto GetPayloadBytes() const -> size_t { return PayloadBytes; }

		private:
			const ERHISubmitFlags Flags;
			std::shared_ptr<std::vector<FBatch>> Batches;
			size_t BatchCount = 0;
			size_t CommandCount = 0;
			size_t PayloadBytes = 0;
		};

		explicit FState(
			IRHICommandContext* GraphicsContext = nullptr,
			FRHIThread* InRHIThread = nullptr)
			: ReplayContext(GraphicsContext)
			, RHIThread(InRHIThread)
		{
		}

		std::vector<FBatch> PendingBatches;
		FRHICommandReplayContext ReplayContext;
		FRHIThread* RHIThread = nullptr;
		std::atomic<uint64> LastSubmittedSerial = 0;
		std::atomic<uint64> CompletedSerial = 0;
		std::atomic<uint64> FrameNumber = 0;
		std::atomic<uint64> RecordedCommandCount = 0;
		std::atomic<uint64> RecordedPayloadBytes = 0;
		std::atomic<uint64> SubmittedBatchCount = 0;
		std::atomic<uint64> SubmissionGroupCount = 0;
		std::atomic<uint64> ReplayDurationNanoseconds = 0;
		mutable std::atomic<uint64> WaitCount = 0;
		std::atomic<uint64> SynchronousOperationCount = 0;
		mutable std::atomic<uint64> WaitDurationNanoseconds = 0;
		mutable std::mutex CompletionMutex;
		mutable std::condition_variable CompletionCV;
	};

	class FRHICommandListImmediate::FLockState
	{
	public:
		struct FPendingLock
		{
			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset = 0;
			uint32 Size = 0;
			std::shared_ptr<FRHIBufferMappedWrite> MappedWrite;
			bool bDiscard = false;
			FByteBuffer Data;
		};

		std::unordered_map<FRHIBuffer*, std::unique_ptr<FPendingLock>> PendingLocks;
	};

	FRHICommandListExecutor GCommandListExecutor;

	FRHICommandListBase::FRHICommandListBase()
		: Storage(std::make_unique<FRHICommandStorage>())
	{
	}

	FRHICommandListBase::~FRHICommandListBase() = default;

	FRHICommandListBase::FRHICommandListBase(FRHICommandListBase&& Other) noexcept
		: Storage(std::move(Other.Storage))
		, GraphicsShaders(std::move(Other.GraphicsShaders))
		, StaticUniformBuffers(std::move(Other.StaticUniformBuffers))
		, RecordingState(Other.RecordingState)
		, ActivePipeline(Other.ActivePipeline)
		, bHasActiveGraphicsPipelineState(Other.bHasActiveGraphicsPipelineState)
		, ActiveComputePipelineState(Other.ActiveComputePipelineState)
		, ActiveGraphicsPipeline(std::move(Other.ActiveGraphicsPipeline))
		, ActiveComputePipeline(std::move(Other.ActiveComputePipeline))
		, ActiveRenderPass(std::move(Other.ActiveRenderPass))
		, bRenderPassChild(Other.bRenderPassChild)
		, ActiveGPUSubmissionLease(std::move(Other.ActiveGPUSubmissionLease))
		, DiagnosticRegionDepth(Other.DiagnosticRegionDepth)
		, ActiveGPUTimingQueries(std::move(Other.ActiveGPUTimingQueries))
		, ActiveGPUTimingReservations(
			std::move(Other.ActiveGPUTimingReservations))
		, ActiveTransitions(std::move(Other.ActiveTransitions))
		, NumRecordedDrawCommands(Other.NumRecordedDrawCommands)
		, PendingDrawCounts(std::move(Other.PendingDrawCounts))
	{
		Other.RecordingState = ERecordingState::MovedFrom;
		Other.ActivePipeline = ERHIPipeline::None;
		Other.bHasActiveGraphicsPipelineState = false;
		Other.ActiveComputePipelineState = nullptr;
		Other.DiagnosticRegionDepth = 0;
		Other.ActiveGPUTimingQueries.clear();
		Other.ActiveGPUTimingReservations.clear();
		Other.ActiveTransitions.clear();
		Other.NumRecordedDrawCommands = 0;
	}

	auto FRHICommandListBase::operator=(FRHICommandListBase&& Other) noexcept
		-> FRHICommandListBase&
	{
		if (this != &Other)
		{
			check(RecordingState == ERecordingState::MovedFrom
				|| (RecordingState == ERecordingState::Recording
					&& Storage && Storage->GetCommandCount() == 0));
			Storage = std::move(Other.Storage);
			GraphicsShaders = std::move(Other.GraphicsShaders);
			StaticUniformBuffers = std::move(Other.StaticUniformBuffers);
			RecordingState = Other.RecordingState;
			ActivePipeline = Other.ActivePipeline;
			bHasActiveGraphicsPipelineState = Other.bHasActiveGraphicsPipelineState;
			ActiveComputePipelineState = Other.ActiveComputePipelineState;
			ActiveGraphicsPipeline = std::move(Other.ActiveGraphicsPipeline);
			ActiveComputePipeline = std::move(Other.ActiveComputePipeline);
			ActiveRenderPass = std::move(Other.ActiveRenderPass);
			bRenderPassChild = Other.bRenderPassChild;
			ActiveGPUSubmissionLease = std::move(Other.ActiveGPUSubmissionLease);
			DiagnosticRegionDepth = Other.DiagnosticRegionDepth;
			ActiveGPUTimingQueries = std::move(Other.ActiveGPUTimingQueries);
			ActiveGPUTimingReservations =
				std::move(Other.ActiveGPUTimingReservations);
			ActiveTransitions = std::move(Other.ActiveTransitions);
			NumRecordedDrawCommands = Other.NumRecordedDrawCommands;
			PendingDrawCounts = std::move(Other.PendingDrawCounts);
			Other.RecordingState = ERecordingState::MovedFrom;
			Other.ActivePipeline = ERHIPipeline::None;
			Other.bHasActiveGraphicsPipelineState = false;
			Other.ActiveComputePipelineState = nullptr;
			Other.DiagnosticRegionDepth = 0;
			Other.ActiveGPUTimingQueries.clear();
			Other.ActiveGPUTimingReservations.clear();
			Other.ActiveTransitions.clear();
			Other.NumRecordedDrawCommands = 0;
		}
		return *this;
	}

	auto FRHICommandListBase::AllocateCommand(
		size_t PayloadSize,
		size_t PayloadAlignment,
		FCommandFunction Execute,
		FCommandDestroyFunction Destroy, bool bIndependentGraphics) -> FCommandAllocation
	{
		checkf(RecordingState == ERecordingState::Recording,
			"RHI commands can only be recorded into a recording command list.");
		check(Storage);
		Storage->TrackIndependentGraphics(bIndependentGraphics);
		const FRHICommandStorage::FAllocation Allocation = Storage->Allocate(
			PayloadSize, PayloadAlignment, Execute, Destroy);
		return {Allocation.Node, Allocation.Payload};
	}

	auto FRHICommandListBase::CommitCommand(
		void* Node,
		size_t OwnedPayloadBytes) -> void
	{
		check(Storage);
		Storage->Commit(Node, OwnedPayloadBytes);
	}


	auto FRHICommandListBase::DetachStorage()
		-> std::unique_ptr<FRHICommandStorage>
	{
		check(Storage);
		return std::exchange(Storage, std::make_unique<FRHICommandStorage>());
	}

	auto FRHICommandListBase::IsFinished() const -> bool
	{
		return RecordingState == ERecordingState::Finished;
	}

	auto FRHICommandListBase::MarkAdmitted() -> void
	{
		check(RecordingState == ERecordingState::Finished);
		RecordingState = ERecordingState::Admitted;
		GraphicsShaders = {};
		StaticUniformBuffers = {};
	}

	auto FRHICommandListBase::IsRecording() const -> bool
	{
		return RecordingState == ERecordingState::Recording;
	}

	auto FRHICommandListBase::GetNumRecordedCommands() const -> size_t
	{
		return Storage ? CheckedAddPayloadBytes(Storage->GetCommandCount(), Storage->GetLateCounts().Commands) : 0;
	}

	auto FRHICommandListBase::GetNumRecordedDrawCommands() const -> uint64
	{
		if (PendingDrawCounts.empty()) return NumRecordedDrawCommands;
		for (const auto& Entry : PendingDrawCounts)
			NumRecordedDrawCommands = CheckedAddPayloadBytes(NumRecordedDrawCommands, Entry->Get().Draws);
		PendingDrawCounts.clear();
		return NumRecordedDrawCommands;
	}

	auto FRHICommandListBase::RecordInvalidDiagnosticRegion() -> void
	{
		uint64 Current = GInvalidDiagnosticRegionCount.load(
			std::memory_order_relaxed);
		while (Current != std::numeric_limits<uint64>::max()
			&& !GInvalidDiagnosticRegionCount.compare_exchange_weak(
				Current, Current + 1, std::memory_order_relaxed,
				std::memory_order_relaxed)) {}
	}

	auto FRHICommandListBase::GetInvalidDiagnosticRegionCount() -> uint64
	{
		return GInvalidDiagnosticRegionCount.load(std::memory_order_relaxed);
	}

	auto FRHICommandListBase::ResetInvalidDiagnosticRegionCount() -> void
	{
		GInvalidDiagnosticRegionCount.store(0, std::memory_order_relaxed);
	}

	FRHICommandList::FRHICommandList() = default;
	FRHICommandList::~FRHICommandList()
	{
		// An unadmitted recorder can be discarded without publishing any commands.
		if (DispatchEvent.IsValid() && !DispatchEvent.IsCompleted())
			Private::FTaskRuntimeAccess::TriggerTaskEvent(DispatchEvent);
	}
	FRHICommandList::FRHICommandList(FRHICommandList&& Other) noexcept = default;
	auto FRHICommandList::operator=(FRHICommandList&& Other) noexcept
		-> FRHICommandList&
	{
		if (this != &Other)
		{
			if (DispatchEvent.IsValid() && !DispatchEvent.IsCompleted())
				Private::FTaskRuntimeAccess::TriggerTaskEvent(DispatchEvent);
			FRHICommandListBase::operator=(std::move(Other));
			DispatchEvent = std::move(Other.DispatchEvent);
		}
		return *this;
	}

	auto FRHICommandList::FinishRecording() -> void
	{
		checkf(RecordingState == ERecordingState::Recording,
			"FinishRecording requires a recording regular command list.");
		checkf(!ActiveRenderPass || bRenderPassChild,
			"FinishRecording cannot seal a command list inside a render pass.");
		requiref(!ActiveGPUSubmissionLease, "FinishRecording requires a closed GPU submission.");
		if (DiagnosticRegionDepth != 0) RecordInvalidDiagnosticRegion();
		while (DiagnosticRegionDepth != 0) EndDiagnosticRegion();
		checkf(ActiveGPUTimingQueries.empty(),
			"FinishRecording cannot seal a command list with an open GPU timing query.");
		checkf(ActiveTransitions.empty(),
			"FinishRecording cannot seal a command list with an open split transition.");
		RecordingState = ERecordingState::Finished;
		if (DispatchEvent.IsValid()) Private::FTaskRuntimeAccess::TriggerTaskEvent(DispatchEvent);
	}

	auto FRHICommandList::IsFinished() const -> bool
	{
		return FRHICommandListBase::IsFinished();
	}

	FRHIParallelRenderPassInfo::FRHIParallelRenderPassInfo(const FRHIRenderPassInfo& InInfo, FName InName)
		: Info(InInfo), Name(InName)
	{
		for (uint32 Index = 0; Index < MaxSimultaneousRenderTargets; ++Index)
		{
			ColorRenderTargets[Index] = Info.ColorRenderTargets[Index];
			ColorResolveTargets[Index] = Info.ColorResolveTargets[Index];
			ColorRenderTargetViews[Index] = Info.ColorRenderTargetViews[Index];
			ColorResolveTargetViews[Index] = Info.ColorResolveTargetViews[Index];
		}
		DepthStencilRenderTarget = Info.DepthStencilRenderTarget;
		DepthStencilRenderTargetView = Info.DepthStencilRenderTargetView;
	}

	FRHISubCommandList::FRHISubCommandList(FRHIParallelRenderPassRef Pass)
		: FRHISubCommandList(std::move(Pass), false) {}

	FRHISubCommandList::FRHISubCommandList(FRHIParallelRenderPassRef Pass, bool bRequireIndependent)
	{
		Storage->bRequireIndependentGraphics = bRequireIndependent;
		require(Pass);
		ActiveRenderPass = std::move(Pass);
		ActivePipeline = ERHIPipeline::Graphics;
		bRenderPassChild = true;
		DispatchEvent = Private::FTaskRuntimeAccess::CreateTaskEvent("RHI.SubCommandList.Recording");
	}

	auto FRHIIndependentSubCommandList::SetPreparedShaderParameters(std::shared_ptr<const FRHIShaderParameterBatch> Batch) -> void
	{
		require(Batch && Batch->GetShader());
		const auto Stage = Batch->GetShader()->GetFrequency();
		require(Stage == EShaderFrequency::Vertex || Stage == EShaderFrequency::Fragment);
		FRHISubCommandList::SetPreparedShaderParameters(std::move(Batch));
	}

	auto FRHISubCommandList::AllowsIndependentTranslation() const -> bool
	{
		return Storage->bIndependentGraphicsOnly;
	}

	namespace
	{
		std::atomic<const FRHIRenderPassTranslationProbe*> GTranslationProbe = nullptr;
	}
	auto SetRenderPassTranslationProbe(const FRHIRenderPassTranslationProbe* Probe) -> void
	{
		GTranslationProbe.store(Probe);
	}

	struct FRHICommandList::FRenderPassChildrenCommand
	{
		FChildren Children;
		size_t OwnedBytes;

		auto GetOwnedPayloadBytes() const -> size_t { return OwnedBytes; }
		auto Execute(FRHICommandReplayContext& Context) -> void
		{
			for (auto& Child : Children) Child->Storage->Replay(Context);
		}
	};

	struct FRHICommandList::FParallelPassTranslation
	{
		FRHIParallelRenderPassRef Info;
		std::shared_ptr<FChildren> ChildStorage;
		FChildren& Children;
		size_t OwnedBytes;
		std::vector<Tasks::FTask> Recordings;
		std::shared_ptr<FRHIChildRecordingCounts> Counts;
		struct FJob
		{
			std::unique_ptr<IRHICommandContext> Context;
			std::exception_ptr Failure;
			Tasks::FTask Tail;
		};
		std::vector<FJob> Jobs;
		size_t CommandsInJob = 0;
		Tasks::FTask DispatchTail;
		std::exception_ptr DispatchFailure;
		std::vector<std::unique_ptr<IRHIPlatformRenderPassChild>> Results;
		std::unique_ptr<FRHIParallelRenderPassState> Native;
		FParallelPassTranslation(FRHIParallelRenderPassRef Pass, FChildren&& Inputs, size_t Bytes, std::vector<Tasks::FTask>&& Completions)
			: Info(std::move(Pass)), ChildStorage(std::make_shared<FChildren>(std::move(Inputs))),
			  Children(*ChildStorage), OwnedBytes(Bytes), Recordings(std::move(Completions)) {}
		const FRHIRenderPassTranslationProbe* Probe = nullptr;
		std::chrono::steady_clock::time_point Start;

		auto GetOwnedPayloadBytes() const -> size_t { return OwnedBytes; }

		auto ReadCounts() const -> FRHIChildRecordingCounts::FCounts
		{
			require(Tasks::Wait(Recordings));
			FRHIChildRecordingCounts::FCounts Result;
			for (const auto& Child : Children)
			{
				require(Child->IsFinished());
				Result.Commands = CheckedAddPayloadBytes(Result.Commands, Child->GetNumRecordedCommands());
				Result.Draws = CheckedAddPayloadBytes(Result.Draws, Child->GetNumRecordedDrawCommands());
				Result.Bytes = CheckedAddPayloadBytes(Result.Bytes, Child->Storage->GetPayloadBytes());
			}
			return Result;
		}

		auto WaitForJobs() const -> void
		{
			if (!DispatchTail.IsCompleted())
			{
				// Only service local tasks. Later RHI submissions must stay behind this pass.
				TGuardValue Executing(GExecutingRHICommands, false);
				require(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(DispatchTail,
					std::numeric_limits<double>::infinity(), Tasks::ETaskThread::RHIThread_Local));
			}
			for (const auto& Job : Jobs) if (Job.Tail.IsValid()) require(Job.Tail.Wait());
		}

		~FParallelPassTranslation()
		{
			WaitForJobs();
			if (Counts) Counts->Get();
			else require(Tasks::Wait(Recordings));
		}

		auto CloseJob() -> void
		{
			auto& Job = Jobs.back();
			auto& Result = Results[Jobs.size() - 1];
			Job.Tail = Tasks::Launch("RHI.CloseTranslateChain", [&Job, &Result] {
				if (Job.Failure) return;
				TGuardValue Executing(GExecutingRHICommands, true);
				try
				{
					Result = GDynamicRHI->RHIFinalizeRenderPassChild(Job.Context);
					require(Result);
				}
				catch (...) { Job.Failure = std::current_exception(); }
			}, Tasks::Prerequisites(Job.Tail));
		}

		auto DispatchChild(size_t Index) -> void
		{
			const auto& Child = Children[Index];
			const int32 Budget = Probe ? Probe->MaxCommandsPerTranslate : DefaultMaxCommandsPerTranslate;
			requiref(Child->IsFinished() && Child->AllowsIndependentTranslation(),
				"Independent graphics translation requires a finished list of independently replayable commands.");
			const size_t Count = Child->GetNumRecordedCommands();
			if (Jobs.empty() || Budget < 0 || (Budget > 0 && (CommandsInJob > size_t(Budget) || Count > size_t(Budget) - CommandsInJob)))
			{
				if (!Jobs.empty()) CloseJob();
				auto& Job = Jobs.emplace_back();
				Job.Context = GDynamicRHI->RHIGetParallelCommandContext(*Native);
				require(Job.Context);
				CommandsInJob = 0;
			}
			CommandsInJob += Count;
			GDynamicRHI->RHIPrepareParallelUniforms(Child->Storage->LogicalUniforms);
			auto& Job = Jobs.back();
			Job.Tail = Tasks::Launch("RHI.TranslateCommandList", [this, &Job, List = Child.get()] {
				if (Job.Failure) return;
				TGuardValue Executing(GExecutingRHICommands, true);
				try
				{
					FRHICommandReplayContext Replay(Job.Context.get());
					Replay.SwitchPipeline(ERHIPipeline::Graphics);
					FReplayStorageScope Lease{&Replay};
					Replay.SetStorageOwner(ChildStorage);
					List->Storage->Replay(Replay);
				}
				catch (...) { Job.Failure = std::current_exception(); }
			}, Tasks::Prerequisites(Job.Tail));
			if (Index + 1 == Children.size()) CloseJob();
		}

		auto TranslateChildren() -> void
		{
			// Workers retain pointers to their job and ordered result slot.
			Jobs.reserve(Children.size());
			Results.resize(Children.size());
			for (size_t Index = 0; Index < Children.size(); ++Index)
			{
				const auto& Published = Children[Index]->DispatchEvent;
				if (!DispatchTail.IsValid() && Published.IsCompleted())
				{
					DispatchChild(Index);
				}
				else if (IsInRHIThread())
				{
					// Keep context acquisition and uniform preparation on the replay owner.
					// A later publication cannot overtake an earlier budget decision.
					DispatchTail = Tasks::Launch("RHI.DispatchRecordedChild", [this, Index] {
						if (DispatchFailure) return;
						TGuardValue Executing(GExecutingRHICommands, true);
						try { DispatchChild(Index); }
						catch (...) { DispatchFailure = std::current_exception(); }
					}, Tasks::Prerequisites(DispatchTail, Published), Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPriLocalQueue);
				}
				else
				{
					// Inline replay has no dedicated RHI queue.
					require(Published.Wait());
					DispatchChild(Index);
				}
			}
		}

		// A native child can retain the enclosing batch. Release every local result on the
		// replay owner to break that ownership cycle.
		auto DiscardContexts() -> void
		{
			Results.clear();
			for (auto& Job : Jobs) Job.Context.reset();
			Native.reset();
		}

		auto Execute(FRHICommandReplayContext& Replay) -> void
		{
			auto& Parent = Replay.GetGraphicsContext("BeginParallelPass");
			Probe = GTranslationProbe.load();
			if (Probe && Probe->Report) Start = std::chrono::steady_clock::now();
			bool Eligible = Children.size() >= 2 && GetTaskSchedulerWorkerCount() >= 2 && !(Probe && Probe->bForceSerial);
			if (Eligible && !std::ranges::all_of(Children, [](const auto& Child) { return Child->Storage->bRequireIndependentGraphics; }))
			{
				require(Tasks::Wait(Recordings));
				Eligible = std::ranges::all_of(Children, [](const auto& Child) { return Child->AllowsIndependentTranslation(); });
			}
			if (Eligible) Native = Parent.RHIBeginParallelRenderPass(Info->Info, Info->Name);
			if (Native)
			{
				try { TranslateChildren(); }
				catch (...)
				{
					WaitForJobs();
					Parent.RHIEndParallelRenderPass(*Native, {});
					DiscardContexts();
					throw;
				}
				return;
			}
			Parent.RHIBeginRenderPass(Info->Info, Info->Name);
			try
			{
				for (auto& Child : Children)
				{
					require(Child->DispatchEvent.Wait() && Child->IsFinished());
					Child->Storage->Replay(Replay);
				}
			}
			catch (...) { Parent.RHIEndRenderPass(); throw; }
		}

		auto End(FRHICommandReplayContext& Context) -> void
		{
			auto& Parent = Context.GetGraphicsContext("EndParallelPass");
			WaitForJobs();
			struct FCleanup
			{
				FParallelPassTranslation& Pass;
				~FCleanup() { Pass.DiscardContexts(); Pass.Jobs.clear(); }
			} Cleanup{*this};
			if (Native)
			{
				if (DispatchFailure)
				{
					Parent.RHIEndParallelRenderPass(*Native, {});
					std::rethrow_exception(DispatchFailure);
				}
				for (const auto& Job : Jobs)
					if (Job.Failure)
					{
						Parent.RHIEndParallelRenderPass(*Native, {});
						std::rethrow_exception(Job.Failure);
					}
				Parent.RHIEndParallelRenderPass(*Native, std::span(Results).first(Jobs.size()));
			}
			else Parent.RHIEndRenderPass();
			if (Probe && Probe->Report)
			{
				const auto Elapsed = std::chrono::steady_clock::now() - Start;
				uint64 Draws = 0;
				for (const auto& Child : Children) Draws += Child->GetNumRecordedDrawCommands();
				Probe->Report(Info->Name, Children.size(), Native ? Jobs.size() : 0, Draws,
					std::chrono::duration<double, std::micro>(Elapsed).count());
			}
		}
	};

	auto FRHIChildRecordingCounts::Get() -> const FCounts&
	{
		std::call_once(PublishOnce, [this] {
			Counts = Translation->ReadCounts();
			Translation = nullptr;
			Published.store(true, std::memory_order_release);
		});
		return Counts;
	}

	auto FRHICommandList::InsertIndependentRenderPass(FRHIParallelRenderPassRef Pass, FIndependentChildren&& Children) -> void
	{
		FChildren Owned;
		Owned.reserve(Children.size());
		for (auto& Child : Children) Owned.emplace_back(static_cast<FRHISubCommandList*>(Child.release()));
		InsertParallelRenderPass(std::move(Pass), std::move(Owned));
	}

	auto FRHICommandList::InsertParallelRenderPass(FRHIParallelRenderPassRef Pass, FChildren&& Children) -> void
	{
		requiref(Pass && !ActiveRenderPass && ActivePipeline == ERHIPipeline::Graphics,
			"Parallel pass insertion requires a graphics list outside a render pass.");
		RecordRenderPassChildren(Pass, std::move(Children), true);
	}

	auto FRHICommandList::ExecuteRenderPassChildren(FChildren&& Children) -> void
	{
		requiref(ActiveRenderPass && !bRenderPassChild, "Child execution requires an open parent pass.");
		RecordRenderPassChildren(ActiveRenderPass, std::move(Children), false);
	}

	auto FRHICommandList::RecordRenderPassChildren(const FRHIParallelRenderPassRef& Pass, FChildren&& Children, bool bCompletePass) -> void
	{
		require(IsRecording());
		std::vector<Tasks::FTask> Recordings;
		for (const auto& Child : Children)
		{
			require(Child && Child->ActiveRenderPass == Pass);
			if (!Child->DispatchEvent.IsCompleted())
			{
				require(bCompletePass);
				Recordings.push_back(Child->DispatchEvent);
			}
		}
		size_t OwnedBytes = Children.capacity() * sizeof(FChildren::value_type);
		OwnedBytes = CheckedAddPayloadBytes(OwnedBytes, Recordings.capacity() * sizeof(Tasks::FTask));
		if (bCompletePass) OwnedBytes = CheckedAddPayloadBytes(OwnedBytes, sizeof(FRHIParallelRenderPassInfo));
		size_t ChildCommands = 0;
		std::erase_if(PendingDrawCounts, [&](const auto& Entry) {
			if (!Entry->Published.load(std::memory_order_acquire)) return false;
			NumRecordedDrawCommands = CheckedAddPayloadBytes(NumRecordedDrawCommands, Entry->Counts.Draws);
			return true;
		});
		auto DrawCount = NumRecordedDrawCommands;
		for (const auto& Child : Children)
		{
			requiref(Child && (!Recordings.empty() || Child->IsFinished()) && Child->ActiveRenderPass == Pass,
				"Child must be finished and belong to the inserted render pass.");
			OwnedBytes = CheckedAddPayloadBytes(OwnedBytes, sizeof(FRHISubCommandList) + sizeof(FRHICommandStorage));
			if (!Recordings.empty()) continue;
			ChildCommands = CheckedAddPayloadBytes(ChildCommands, Child->GetNumRecordedCommands());
			DrawCount = CheckedAddPayloadBytes(DrawCount, Child->GetNumRecordedDrawCommands());
			OwnedBytes = CheckedAddPayloadBytes(OwnedBytes, Child->Storage->GetPayloadBytes());
		}
		if (bCompletePass)
		{
			auto* Translation = RecordCommand<FParallelPassTranslation>(Pass, std::move(Children), OwnedBytes, std::move(Recordings));
			if (!Translation->Recordings.empty())
			{
				auto Counts = std::make_shared<FRHIChildRecordingCounts>();
				Counts->Translation = Translation;
				Translation->Counts = Counts;
				Storage->LateCounts.push_back(Counts);
				PendingDrawCounts.push_back(std::move(Counts));
			}
			struct FEnd
			{
				FParallelPassTranslation* Translation;
				auto Execute(FRHICommandReplayContext& Context) -> void { Translation->End(Context); }
			};
			RecordCommand<FEnd>(Translation);
		}
		else RecordCommand<FRenderPassChildrenCommand>(std::move(Children), OwnedBytes);
		Storage->CountChildCommands(ChildCommands);
		NumRecordedDrawCommands = DrawCount;
		bHasActiveGraphicsPipelineState = false;
		ActiveGraphicsPipeline = {};
	}

	auto FRHICommandListBase::BeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc)
		-> FRHIGPUSyncPointRef
	{
		requiref(!ActiveRenderPass && !ActiveGPUSubmissionLease, "GPU submissions cannot nest or begin inside a render pass.");
		FRHIGPUSubmissionDesc Recorded{.Queue = Desc.Queue};
		Recorded.Waits.reserve(Desc.Waits.size());
		for (const auto& Wait : Desc.Waits)
		{
			requiref(Wait.GetState() != ERHIGPUSubmissionState::Invalid, "GPU submission has an invalid dependency.");
			if (!std::ranges::contains(Recorded.Waits, Wait))
				Recorded.Waits.push_back(Wait);
		}
		auto Lease = std::make_shared<FGPUSubmissionRecordingLease>();
		Lease->Queue = Desc.Queue;
		RecordCommand<FBeginGPUSubmissionCommand>(std::move(Recorded), Lease);
		ActiveGPUSubmissionLease = Lease;
		return Lease->Signal;
	}

	auto FRHICommandListBase::EndGPUSubmission() -> void
	{
		requiref(!ActiveRenderPass && ActiveGPUSubmissionLease, "GPU submission end requires a matching begin outside a render pass.");
		RecordCommand<FEndGPUSubmissionCommand>(
			std::static_pointer_cast<FGPUSubmissionRecordingLease>(ActiveGPUSubmissionLease));
		ActiveGPUSubmissionLease.reset();
	}

	auto FRHICommandListBase::ReleaseQueueOwnership(std::shared_ptr<FRHIQueueTransfer> Transfer) -> void
	{
		requiref(Transfer && !ActiveRenderPass, "Queue release requires a transfer outside a render pass.");
		if (ActiveGPUSubmissionLease)
			requiref(std::static_pointer_cast<FGPUSubmissionRecordingLease>(ActiveGPUSubmissionLease)->Queue == Transfer->GetSourceQueue(),
				"Queue release must belong to the active GPU submission queue.");
		RecordCommand<FQueueOwnershipCommand>(std::move(Transfer), true);
	}

	auto FRHICommandListBase::AcquireQueueOwnership(std::shared_ptr<FRHIQueueTransfer> Transfer) -> void
	{
		requiref(Transfer && !ActiveRenderPass, "Queue acquire requires a transfer outside a render pass.");
		if (ActiveGPUSubmissionLease)
			requiref(std::static_pointer_cast<FGPUSubmissionRecordingLease>(ActiveGPUSubmissionLease)->Queue == Transfer->GetDestinationQueue(),
				"Queue acquire must belong to the active GPU submission queue.");
		RecordCommand<FQueueOwnershipCommand>(std::move(Transfer), false);
	}

	auto FRHICommandListBase::SwitchPipeline(ERHIPipeline Pipeline) -> void
	{
		checkf(!ActiveRenderPass,
			"SwitchPipeline cannot be recorded inside a render pass.");
		if (Pipeline == ERHIPipeline::None)
		{
			GraphicsShaders = {};
			StaticUniformBuffers = {};
		}
		if (ActivePipeline == Pipeline)
		{
			return;
		}
		RecordCommand<FSwitchPipelineCommand>(Pipeline);
		ActivePipeline = Pipeline;
		bHasActiveGraphicsPipelineState = false;
		ActiveComputePipelineState = nullptr;
		ActiveGraphicsPipeline = {};
		ActiveComputePipeline = {};
	}

	auto FRHICommandListBase::BeginDiagnosticRegion(std::string_view Name) -> void
	{
		RecordCommand<FBeginDiagnosticRegionCommand>(Name.empty() ? std::string_view("Unnamed") : Name);
		++DiagnosticRegionDepth;
	}

	auto FRHICommandListBase::EndDiagnosticRegion() -> void
	{
		if (DiagnosticRegionDepth == 0)
		{
			RecordInvalidDiagnosticRegion();
			return;
		}
		RecordCommand<FEndDiagnosticRegionCommand>();
		--DiagnosticRegionDepth;
	}

	auto FRHICommandListBase::BeginGPUTimingQuery(
		FRHIGPUTimingQuery* Query) -> void
	{
		requiref(Query, "BeginGPUTimingQuery requires a query.");
		requiref(Query->TryReserveRecording(),
			"GPU timing query is already recording or pending.");
		auto Reservation = std::make_shared<FGPUTimingRecordingReservation>(Query);
		RecordCommand<FBeginGPUTimingQueryCommand>(Reservation);
		ActiveGPUTimingQueries.push_back(Query);
		ActiveGPUTimingReservations.push_back(std::move(Reservation));
	}

	auto FRHICommandListBase::EndGPUTimingQuery(
		FRHIGPUTimingQuery* Query) -> void
	{
		if (!Query || ActiveGPUTimingQueries.empty()
			|| ActiveGPUTimingQueries.back() != Query)
			FRHIGPUTimingQuery::RecordInvalidRecording();
		checkf(Query && !ActiveGPUTimingQueries.empty()
			&& ActiveGPUTimingQueries.back() == Query,
			"EndGPUTimingQuery requires the innermost active query on this command list.");
		auto Reservation = std::static_pointer_cast<FGPUTimingRecordingReservation>(
			ActiveGPUTimingReservations.back());
		RecordCommand<FEndGPUTimingQueryCommand>(std::move(Reservation));
		ActiveGPUTimingQueries.pop_back();
		ActiveGPUTimingReservations.pop_back();
	}

	auto FRHICommandListBase::BeginRenderPass(const FRHIRenderPassInfo& Info, FName Name) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BeginRenderPass requires an active graphics pipeline while recording.");
		checkf(!ActiveRenderPass,
			"BeginRenderPass cannot be nested while recording.");
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(Info, Name);
		RecordCommand<FBeginRenderPassCommand>(Pass);
		ActiveRenderPass = std::move(Pass);
	}

	auto FRHICommandListBase::EndRenderPass() -> void
	{
		requiref(!bRenderPassChild, "A subcommand list cannot end its parent's render pass.");
		checkf(ActiveRenderPass,
			"EndRenderPass requires a matching BeginRenderPass while recording.");
		RecordCommand<FEndRenderPassCommand>();
		ActiveRenderPass.reset();
	}

	auto FRHICommandListBase::BeginDrawingViewport(FRHIViewport* Viewport, FRHITexture* RenderTargetTexture) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BeginDrawingViewport requires an active graphics pipeline while recording.");
		RecordCommand<FBeginDrawingViewportCommand>(Viewport, RenderTargetTexture);
	}

	auto FRHICommandListExecutor::EndDrawingViewport(FRHIViewport* Viewport, bool bPresent, bool bLockToVsync) -> void
	{
		checkf(CommandListImmediate.ActivePipeline == ERHIPipeline::Graphics,
			"EndDrawingViewport requires an active graphics pipeline while recording.");
		CommandListImmediate.RecordCommand<FEndDrawingViewportCommand>(Viewport, bPresent, bLockToVsync);
	}

	auto FRHICommandListBase::SetGraphicsPipelineState(FRHIGraphicsPipelineState& State) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetGraphicsPipelineState requires an active graphics pipeline while recording.");
		GraphicsShaders = State.GetShaders();
		RecordIndependentGraphicsCommand<FSetGraphicsPipelineStateCommand>(State);
		bHasActiveGraphicsPipelineState = true;
		ActiveGraphicsPipeline = {};
	}

	auto FRHICommandListBase::SetComputePipelineState(
		FRHIComputePipelineState& State) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Compute,
			"SetComputePipelineState requires an active compute pipeline while recording.");
		checkf(!ActiveRenderPass,
			"SetComputePipelineState cannot be recorded inside a render pass.");
		RecordCommand<FSetComputePipelineStateCommand>(State);
		ActiveComputePipelineState = &State;
		ActiveComputePipeline = {};
	}
	auto FRHICommandListBase::RecordPipelineWait(const std::shared_ptr<FPipelineState>& Pipeline) -> void
	{
		require(IsRecording() && Pipeline);
		const auto& Request = *Pipeline->Compilation;
		if (Request.GetState() != ERHIPipelineState::Ready)
			RecordCommand<FWaitForPipelineCommand>(Request);
	}
	auto FRHICommandListBase::SetGraphicsPipelineState(const FGraphicsPipelineStateRef& Pipeline) -> void
	{
		check(Pipeline);
		const auto& Request = *Pipeline->Compilation;
		check(ActivePipeline == ERHIPipeline::Graphics && Request.IsValid() && !Request.IsCompute());
		if (bRenderPassChild && Request.GetState() == ERHIPipelineState::Ready)
			RecordIndependentGraphicsCommand<FSetGraphicsPipelineStateCommand>(*FRHIPipelineStateCacheBackend::GetGraphicsPipeline(Request));
		else
			RecordCommand<FSetCachedPipelineStateCommand>(Request, Pipeline);
		bHasActiveGraphicsPipelineState = true;
		ActiveGraphicsPipeline = Pipeline;
		GraphicsShaders = Pipeline->GetShaders();
	}
	auto FRHICommandListBase::SetComputePipelineState(const FComputePipelineStateRef& Pipeline) -> void
	{
		check(Pipeline);
		const auto& Request = *Pipeline->Compilation;
		check(ActivePipeline == ERHIPipeline::Compute && !ActiveRenderPass && Request.IsCompute());
		check(Request.GetPipelineLayout());
		RecordCommand<FSetCachedPipelineStateCommand>(Request, Pipeline);
		ActiveComputePipelineState = nullptr;
		ActiveComputePipeline = Pipeline;
	}

	auto FRHICommandListBase::BindVertexBuffer(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BindVertexBuffer requires an active graphics pipeline while recording.");
		RecordIndependentGraphicsCommand<FBindVertexBufferCommand>(StreamIndex, VertexBuffer, Offset);
	}

	auto FRHICommandListBase::BindIndexBuffer(FRHIBuffer* Buffer, uint32 Offset) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BindIndexBuffer requires an active graphics pipeline while recording.");
		RecordIndependentGraphicsCommand<FBindIndexBufferCommand>(Buffer, Offset);
	}

	auto FRHICommandListBase::TransitionBuffers(
		std::span<const FRHIBufferTransition> Transitions) -> void
	{
		for (const auto& Transition : Transitions)
		{
			for (const auto& Active : ActiveTransitions)
				for (const auto& Pending : Active->GetBufferTransitions())
					requiref(!BufferTransitionsOverlap(Transition, Pending),
						"A resource range cannot be transitioned while its split transition is open.");
		}
		if (Transitions.empty()) return;
		checkf(!ActiveRenderPass,
			"Buffer transitions cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateBufferTransitions(Transitions);
		checkf(ValidationResult,
			"Invalid RHI buffer transition batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FBufferTransitionCommand>(Transitions);
	}

	auto FRHICommandListBase::TransitionTextures(
		std::span<const FRHITextureTransition> Transitions) -> void
	{
		if (Transitions.empty()) return;
		for (const auto& Transition : Transitions)
			for (const auto& Active : ActiveTransitions)
				for (const auto& Pending : Active->GetTextureTransitions())
					requiref(!TextureTransitionsOverlap(Transition, Pending),
						"A subresource range cannot be transitioned while its split transition is open.");
		checkf(!ActiveRenderPass,
			"Texture transitions cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateTextureTransitions(Transitions);
		checkf(ValidationResult,
			"Invalid RHI texture transition batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FTextureTransitionCommand>(Transitions);
	}

	auto FRHICommandListBase::AliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void
	{
		const auto [Before, After] = Barrier;
		requiref(After && Before != After && !ActiveRenderPass,
			"Aliasing requires distinct resources outside render passes.");
		RecordCommand<FAliasingBarrierCommand>(Before, After);
	}

	auto FRHICommandListBase::BeginTransition(
		std::shared_ptr<FRHITransition> Transition) -> void
	{
		requiref(Transition && !ActiveRenderPass,
			"Split transition begin requires a valid object outside a render pass.");
		requiref(!std::ranges::contains(ActiveTransitions, Transition),
			"Split transition begin cannot record the same object twice.");
		for (const auto& Active : ActiveTransitions)
		{
			for (const auto& A : Active->GetBufferTransitions())
				for (const auto& B : Transition->GetBufferTransitions())
					requiref(!BufferTransitionsOverlap(A, B),
						"Open split transitions cannot overlap one buffer range.");
			for (const auto& A : Active->GetTextureTransitions())
				for (const auto& B : Transition->GetTextureTransitions())
					requiref(!TextureTransitionsOverlap(A, B),
						"Open split transitions cannot overlap one texture range.");
		}
		ActiveTransitions.push_back(Transition);
		RecordCommand<FBeginTransitionCommand>(std::move(Transition));
	}

	auto FRHICommandListBase::EndTransition(
		std::shared_ptr<FRHITransition> Transition) -> void
	{
		requiref(Transition && !ActiveRenderPass,
			"Split transition end requires a valid object outside a render pass.");
		const auto It = std::ranges::find(ActiveTransitions, Transition);
		requiref(It != ActiveTransitions.end(),
			"Split transition end requires a matching begin on this command list.");
		ActiveTransitions.erase(It);
		RecordCommand<FEndTransitionCommand>(std::move(Transition));
	}

	auto FRHICommandListBase::CopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination,
		std::span<const FRHIBufferCopyRegion> Regions) -> void
	{

		if (Regions.empty()) return;
		checkf(!ActiveRenderPass, "Buffer copies cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateBufferCopies(Source, Destination, Regions);
		checkf(ValidationResult,
			"Invalid RHI buffer copy batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCopyBufferCommand>(Source, Destination, Regions);
	}

	auto FRHICommandListBase::CopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination,
		std::span<const FRHIBufferTextureCopyRegion> Regions) -> void
	{
		if (Regions.empty()) return;
		checkf(!ActiveRenderPass, "Buffer-to-texture copies cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateBufferToTextureCopies(Source, Destination, Regions);
		checkf(ValidationResult,
			"Invalid RHI buffer-to-texture copy batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCopyBufferToTextureCommand>(Source, Destination, Regions);
	}

	auto FRHICommandListBase::CopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination,
		std::span<const FRHIBufferTextureCopyRegion> Regions) -> void
	{
		if (Regions.empty()) return;
		checkf(!ActiveRenderPass, "Texture-to-buffer copies cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateTextureToBufferCopies(Source, Destination, Regions);
		checkf(ValidationResult,
			"Invalid RHI texture-to-buffer copy batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCopyTextureToBufferCommand>(Source, Destination, Regions);
	}

	auto FRHICommandListBase::CopyTexture(FRHITexture* Source, FRHITexture* Destination,
		std::span<const FRHITextureCopyRegion> Regions) -> void
	{
		if (Regions.empty()) return;
		checkf(!ActiveRenderPass, "Texture copies cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateTextureCopies(Source, Destination, Regions);
		checkf(ValidationResult,
			"Invalid RHI texture copy batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCopyTextureCommand>(Source, Destination, Regions);
	}

	auto FRHICommandListBase::Draw(const FRHIDrawArguments& Arguments) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"Draw requires an active graphics pipeline while recording.");
		if (Arguments.VertexCount == 0 || Arguments.InstanceCount == 0) return;
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FDrawCommand>(Arguments);
		CountRecordedDrawCommand();
	}

	auto FRHICommandListBase::DrawIndexed(
		const FRHIDrawIndexedArguments& Arguments) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"DrawIndexed requires an active graphics pipeline while recording.");
		if (Arguments.IndexCount == 0 || Arguments.InstanceCount == 0) return;
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FDrawIndexedCommand>(Arguments);
		CountRecordedDrawCommand();
	}

	auto FRHICommandListBase::ValidateIndirectDrawRecording(const char* OperationName,
		FRHIBuffer* ArgumentBuffer, uint64 Offset, size_t ArgumentSize) -> void
	{
		require(IsRecording());
		requiref(ActivePipeline == ERHIPipeline::Graphics, "{} requires the graphics pipeline domain.", OperationName);
		requiref(ActiveRenderPass, "{} has invalid render-pass placement.", OperationName);
		requiref(bHasActiveGraphicsPipelineState, "{} requires an active pipeline state.", OperationName);
		const FRHICapabilities* Capabilities = GDynamicRHI
			? GDynamicRHI->RHIGetCapabilities() : nullptr;
		const auto Validation = ValidateIndirectArgumentBuffer(ArgumentBuffer, Offset,
			ArgumentSize, Capabilities && Capabilities->bSupportsIndirectDraw);
		requiref(Validation.has_value(), "Invalid indirect arguments: {}", ToString(Validation.error()));
	}

	auto FRHICommandListBase::CountRecordedDrawCommand() -> void
	{
		if (NumRecordedDrawCommands != std::numeric_limits<uint64>::max())
			++NumRecordedDrawCommands;
	}

	auto FRHICommandListBase::DrawIndirect(FRHIBuffer* ArgumentBuffer,
		uint64 Offset) -> void
	{
		ValidateIndirectDrawRecording("DrawIndirect", ArgumentBuffer, Offset, sizeof(FRHIDrawIndirectArguments));
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FDrawIndirectCommand>(ArgumentBuffer, Offset);
		CountRecordedDrawCommand();
	}

	auto FRHICommandListBase::DrawIndexedIndirect(FRHIBuffer* ArgumentBuffer,
		uint64 Offset) -> void
	{
		ValidateIndirectDrawRecording("DrawIndexedIndirect", ArgumentBuffer, Offset, sizeof(FRHIDrawIndexedIndirectArguments));
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FDrawIndexedIndirectCommand>(ArgumentBuffer, Offset);
		CountRecordedDrawCommand();
	}

	auto FRHICommandListBase::DrawIndexed(uint32 IndexCount,
		uint32 StartIndexLocation, int32 VertexOffset) -> void
	{
		DrawIndexed({.IndexCount = IndexCount, .FirstIndex = StartIndexLocation,
			.VertexOffset = VertexOffset});
	}

	auto FRHICommandListBase::Dispatch(uint32 GroupCountX,
		uint32 GroupCountY, uint32 GroupCountZ) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Compute,
			"Dispatch requires an active compute pipeline while recording.");
		checkf(!ActiveRenderPass,
			"Dispatch cannot be recorded inside a render pass.");
		checkf(ActiveComputePipelineState || bool(ActiveComputePipeline),
			"Dispatch requires an active compute pipeline state while recording.");
		const FRHICapabilities* Capabilities = GDynamicRHI
			? GDynamicRHI->RHIGetCapabilities() : nullptr;
		const std::array Counts{GroupCountX, GroupCountY, GroupCountZ};
		for (size_t Axis = 0; Axis < Counts.size(); ++Axis)
		{
			checkf(Counts[Axis] != 0,
				"Dispatch group counts must be nonzero.");
			checkf(!Capabilities
				|| Counts[Axis] <= Capabilities->MaxComputeWorkGroupCount[Axis],
				"Dispatch group count exceeds the published device limit.");
		}
		RecordCommand<FDispatchCommand>(GroupCountX, GroupCountY, GroupCountZ);
	}

	auto FRHICommandListBase::DispatchIndirect(FRHIBuffer* ArgumentBuffer,
		uint64 Offset) -> void
	{
		require(IsRecording());
		requiref(ActivePipeline == ERHIPipeline::Compute, "DispatchIndirect requires the compute pipeline domain.");
		requiref(!ActiveRenderPass, "DispatchIndirect has invalid render-pass placement.");
		requiref(ActiveComputePipelineState || bool(ActiveComputePipeline), "DispatchIndirect requires an active pipeline state.");
		const FRHICapabilities* Capabilities = GDynamicRHI
			? GDynamicRHI->RHIGetCapabilities() : nullptr;
		const auto Validation = ValidateIndirectArgumentBuffer(ArgumentBuffer, Offset,
			sizeof(FRHIDispatchIndirectArguments), Capabilities
				&& Capabilities->bSupportsIndirectDispatch);
		requiref(Validation.has_value(), "Invalid indirect arguments: {}", ToString(Validation.error()));
		RecordCommand<FDispatchIndirectCommand>(ArgumentBuffer, Offset);
	}

	auto FRHICommandListBase::SetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetViewport requires an active graphics pipeline while recording.");
		RecordIndependentGraphicsCommand<FSetViewportCommand>(MinX, MinY, MinZ, MaxX, MaxY, MaxZ);
	}

	auto FRHICommandListBase::SetScissor(float MinX, float MinY, float Width, float Height) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetScissor requires an active graphics pipeline while recording.");
		RecordIndependentGraphicsCommand<FSetScissorCommand>(MinX, MinY, Width, Height);
	}

	auto FRHICommandListBase::SetDepthBias(float ConstantFactor, float Clamp,
		float SlopeFactor) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetDepthBias requires an active graphics pipeline while recording.");
		checkf(std::isfinite(ConstantFactor) && std::isfinite(Clamp)
			&& std::isfinite(SlopeFactor),
			"SetDepthBias requires finite values.");
		RecordIndependentGraphicsCommand<FSetDepthBiasCommand>(ConstantFactor, Clamp, SlopeFactor);
	}

	auto FRHICommandListBase::WriteBuffer(FRHIBuffer* Buffer, const void* Data,
		uint32 Size, uint32 OffsetBytes) -> void
	{
		require(Data);
		WriteBuffer(Buffer, OffsetBytes, {static_cast<const std::byte*>(Data), Size});
	}

	auto FRHICommandListBase::WriteBuffer(FRHIBuffer* Buffer, uint32 Offset, FByteView Data) -> void
	{
		WriteBuffer(Buffer, Offset, FRHIBufferUploadData::Copy(Data));
	}

	auto FRHICommandListBase::WriteBuffer(FRHIBuffer* Buffer, uint32 Offset,
		std::shared_ptr<const FRHIBufferUploadData> Data) -> void
	{
		require(IsRecording());
		require(Buffer && Data);
		const auto Bytes = Data->GetData();
		require(!Bytes.empty() && Offset <= Buffer->GetSize() && Bytes.size() <= Buffer->GetSize() - Offset);
		RecordCommand<FBufferWriteCommand>(TRefCountPtr<FRHIBuffer>(Buffer), Offset, std::move(Data));
	}

	auto FRHICommandListBase::InitializeTexture(FRHITexture* Texture) -> void
	{
		RecordCommand<FInitializeTextureCommand>(Texture);
	}

	auto FRHICommandListBase::UpdateTexture2D(FRHITexture* Texture, uint32 MipIndex,
		uint32 ArraySlice, const FUpdateTextureRegion2D& Region, uint32 SourcePitch, FByteView Source) -> void
	{
		require(Texture);
		auto Data = FRHITextureUploadData::Pack2D(GetTextureUploadDesc(*Texture),
			MipIndex, ArraySlice, Region, SourcePitch, Source);
		requiref(Data, "Invalid RHI texture upload: {}", ToString(Data.error()));
		UpdateTexture2D(Texture, std::move(*Data));
	}

	auto FRHICommandListBase::UpdateTexture3D(FRHITexture* Texture, uint32 MipIndex,
		const FUpdateTextureRegion3D& Region, uint32 RowPitch, uint32 DepthPitch, FByteView Source) -> void
	{
		require(Texture);
		auto Data = FRHITextureUploadData::Pack3D(GetTextureUploadDesc(*Texture),
			MipIndex, Region, RowPitch, DepthPitch, Source);
		requiref(Data, "Invalid RHI volume texture upload: {}", ToString(Data.error()));
		UpdateTexture3D(Texture, std::move(*Data));
	}

	auto FRHICommandListBase::UpdateTexture2D(FRHITexture* Texture,
		std::shared_ptr<const FRHITextureUploadData> Data) -> void
	{
		require(Texture && Data && !Data->IsVolume() && Texture->GetFormat() == Data->GetFormat());
		require(ValidateTexture2DUpdate(GetTextureUploadDesc(*Texture), Data->GetMip(),
			Data->GetLayer(), Data->GetRegion2D(), Data->GetLayout().RowPitch).has_value());
		RecordCommand<FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(Texture), std::move(Data));
	}

	auto FRHICommandListBase::UpdateTexture3D(FRHITexture* Texture,
		std::shared_ptr<const FRHITextureUploadData> Data) -> void
	{
		require(Texture && Data && Data->IsVolume() && Texture->GetFormat() == Data->GetFormat());
		require(ValidateTexture3DUpdate(GetTextureUploadDesc(*Texture), Data->GetMip(),
			Data->GetRegion3D(), Data->GetLayout().RowPitch, Data->GetLayout().DepthPitch).has_value());
		RecordCommand<FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(Texture), std::move(Data));
	}

	auto FRHICommandListBase::PushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics
			|| ActivePipeline == ERHIPipeline::Compute,
			"PushConstants requires an active graphics or compute pipeline while recording.");
		checkf(ActivePipeline != ERHIPipeline::Compute
			|| StageFlags == EShaderStageFlags::Compute,
			"Compute push constants require compute-only stage visibility.");
		RecordIndependentGraphicsCommand<FPushConstantsCommand>(StageFlags, Offset, Size, Data);
	}

	auto FRHICommandListBase::SetShaderParameters(FRHIShader* InShader, std::span<const FRHIShaderParameterResource> InResourceParameters) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics
			|| ActivePipeline == ERHIPipeline::Compute,
			"SetShaderParameters requires an active graphics or compute pipeline while recording.");
		checkf(ActivePipeline != ERHIPipeline::Compute || (InShader
			&& InShader->GetFrequency() == EShaderFrequency::Compute),
			"Compute shader parameters require a compute shader.");
		std::vector<FRHIShaderParameterResource> CanonicalParameters;
		if (!CanonicalizeShaderParameters(InResourceParameters, CanonicalParameters)) return;
		if (bRenderPassChild) Storage->TrackChildBindings(CanonicalParameters);
		RecordIndependentGraphicsCommand<FSetShaderParametersCommand>(InShader, CanonicalParameters);
	}

	auto FRHIStaticUniformBufferBinding::ResolveStorageView(uint32 MemberIndex, uint32 ElementSize,
		FRHIStorageBufferRange& Range, uint32& ShaderByteOffset) const -> bool
	{
		if (!Uniform || !ElementSize || ByteOffset % ElementSize) return false;
		const auto Table = Uniform->GetResourceTable();
		if (MemberIndex >= Table.size() || MemberIndex >= Uniform->GetLayout().Resources.size()
			|| Uniform->GetLayout().Resources[MemberIndex].Type != ERHIBindingType::StorageBuffer
			|| !Table[MemberIndex] || Table[MemberIndex]->GetResourceType() != ERHIResourceType::BufferView) return false;
		const auto* View = static_cast<const FRHIBufferView*>(Table[MemberIndex].GetReference());
		const auto& Desc = View->GetDesc();
		if (!ValidateBufferViewDesc(View->GetBuffer(), Desc) || Desc.Type != ERHIBufferViewType::StructuredStorage
			|| View->GetBuffer()->GetStride() != ElementSize
			|| ByteOffset >= Desc.Size || Desc.Size - ByteOffset < ElementSize) return false;
		const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		const uint32 Alignment = std::max(ElementSize, Caps ? Caps->MinStorageBufferOffsetAlignment : 0u);
		const uint64 Start = Desc.Offset + ByteOffset;
		// The descriptor stays fixed for all draws using this view; only the shader offset varies.
		uint64 Aligned = Desc.Offset - Desc.Offset % Alignment;
		if (Aligned % ElementSize) Aligned = 0;
		const uint64 Size = Desc.Size + Desc.Offset - Aligned;
		if (Aligned > UINT32_MAX || Size > UINT32_MAX) return false;
		Range = {View->GetBuffer(), static_cast<uint32>(Aligned), static_cast<uint32>(Size)};
		ShaderByteOffset = static_cast<uint32>(Start - Aligned);
		return true;
	}

	auto FRHICommandListBase::UsesGraphicsStaticSlot(ERHIUniformBufferStaticSlot Slot) const -> bool
	{
		return bHasActiveGraphicsPipelineState && std::ranges::any_of(GraphicsShaders,
			[Slot](const auto& Shader) { return Shader && Shader->GetStaticSlotLayout().Slot == Slot; });
	}

	auto FRHICommandListBase::ApplyGraphicsStaticSlots() -> void
	{
		if (!bHasActiveGraphicsPipelineState) return;
		for (const auto& Shader : GraphicsShaders)
		{
			if (!Shader) continue;
			const auto& Layout = Shader->GetStaticSlotLayout();
			if (Layout.Slot == ERHIUniformBufferStaticSlot::Count) continue;
			const auto& Binding = GetStaticUniformBuffer(Layout.Slot);
			if (Binding.Uniform)
			{
				const auto Actual = Binding.Uniform->GetStaticLayoutId();
				requiref(Layout.ExpectedLayoutId && Actual == Layout.ExpectedLayoutId,
					"InstanceCulling static slot layout mismatch: expected {:#018x}, actual {:#018x}.", Layout.ExpectedLayoutId, Actual);
			}
			uint32 ByteOffset = 0;
			auto View = Binding.NativeView;
			std::array<FRHIShaderParameterResource, 2> Parameters;
			size_t Count = 0;
			if (Layout.Storage)
			{
				if (Binding.Uniform) require(Binding.ResolveStorageView(0, sizeof(uint32), View, ByteOffset));
				if (View.Buffer) Parameters[Count++] = {View.Buffer, Layout.Storage->SetIndex, Layout.Storage->BindingIndex,
					0, ERHIBindingType::StorageBuffer, View.Offset, View.Size};
			}
			const std::array<uint32, 4> Payload{ByteOffset, Binding.Uniform ? 1u : 0u, 0, 0};
			const auto Offset = CreateUniformBufferRange(Payload.data(), sizeof(Payload));
			Parameters[Count++] = {Offset.Buffer, Layout.DrawOffset->SetIndex, Layout.DrawOffset->BindingIndex,
				0, ERHIBindingType::UniformBuffer, Offset.Offset, Offset.Size};
			SetShaderParameters(Shader, std::span(Parameters).first(Count));
		}
	}

	auto FRHICommandListBase::SetStaticUniformBufferNativeView(ERHIUniformBufferStaticSlot Slot, FRHIStorageBufferRange View) -> bool
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		if (View.Buffer && (!View.Size || View.Offset % sizeof(uint32) || View.Offset > View.Buffer->GetSize()
			|| View.Size > View.Buffer->GetSize() - View.Offset)) return false;
		StaticUniformBuffers[static_cast<size_t>(Slot)] = {.NativeView = View, .NativeOwner = View.Buffer};
		return true;
	}

	auto FRHICommandListBase::SetStaticUniformBuffer(ERHIUniformBufferStaticSlot Slot, FRHIUniformBuffer* Uniform) -> void
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		StaticUniformBuffers[static_cast<size_t>(Slot)] = {Uniform, 0};
	}
	auto FRHICommandListBase::SetUniformBufferDynamicOffset(ERHIUniformBufferStaticSlot Slot, uint64 ByteOffset) -> void
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		auto& Binding = StaticUniformBuffers[static_cast<size_t>(Slot)];
		require(Binding.Uniform);
		Binding.ByteOffset = ByteOffset;
	}
	auto FRHICommandListBase::GetStaticUniformBuffer(ERHIUniformBufferStaticSlot Slot) const -> const FRHIStaticUniformBufferBinding&
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		return StaticUniformBuffers[static_cast<size_t>(Slot)];
	}

	auto FRHICommandListBase::SetPreparedShaderParameters(std::shared_ptr<const FRHIShaderParameterBatch> Batch) -> void
	{
		checkf(Batch && (ActivePipeline == ERHIPipeline::Graphics || ActivePipeline == ERHIPipeline::Compute),
			"Prepared shader parameters require a batch and an active pipeline.");
		checkf(ActivePipeline != ERHIPipeline::Compute || Batch->GetShader()->GetFrequency() == EShaderFrequency::Compute,
			"Compute shader parameters require a compute shader.");
		if (bRenderPassChild) Storage->TrackChildBindings(Batch->GetParameters());
		RecordIndependentGraphicsCommand<FSetPreparedShaderParametersCommand>(std::move(Batch));
	}

	FRHICommandListImmediate::FRHICommandListImmediate(
		FRHICommandListExecutor& InExecutor)
		: Executor(&InExecutor)
		, LockState(std::make_unique<FLockState>())
	{
	}

	FRHICommandListImmediate::~FRHICommandListImmediate() = default;

	auto FRHICommandListImmediate::Get() -> FRHICommandListImmediate&
	{
		return GCommandListExecutor.GetImmediateCommandList();
	}

	auto FRHICommandListImmediate::QueueCommandList(FRHICommandList&& CommandList) -> void
	{ Executor->QueueCommandList(CommandList); }

	auto FRHICommandListImmediate::QueueAsyncCommandList(Tasks::TTask<FRHICommandList>&& Recording) -> void
	{
		require(Recording.IsValid() && !ActiveRenderPass && ActiveGPUTimingQueries.empty());
		Executor->SealImmediateSegment();
		Executor->State->PendingBatches.emplace_back(std::move(Recording), ActivePipeline);
	}

	auto FRHICommandListImmediate::DispatchToRHIThread() -> uint64
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.DispatchToRHIThread");
		return Executor->Submit({}, ERHISubmitFlags::None);
	}

	auto FRHICommandListImmediate::IsRHIThreadEnabled() const -> bool
	{
		return Executor->State->RHIThread != nullptr;
	}

	auto FRHICommandListImmediate::CanDispatchToRHIThread() const -> bool
	{
		return !ActiveRenderPass
			&& ActiveGPUTimingQueries.empty() && !HasOpenBufferLocks()
			&& !ActiveGPUSubmissionLease;
	}

	auto FRHICommandListImmediate::ImmediateFlush(
		EImmediateFlushType FlushType,
		ERHISubmitFlags SubmitFlags) -> void
	{
		if (FlushType == EImmediateFlushType::WaitForOutstandingTasksOnly)
		{
			return;
		}
		if (FlushType == EImmediateFlushType::FlushRHIThreadFlushResources)
		{
			EnumAddFlags(SubmitFlags, ERHISubmitFlags::DeleteResources);
		}
		if (FlushType >= EImmediateFlushType::FlushRHIThread)
		{
			EnumAddFlags(SubmitFlags, ERHISubmitFlags::FlushRHIThread);
		}
		Executor->Submit({}, SubmitFlags);
	}

	auto FRHICommandListImmediate::LockBuffer(FRHIBuffer* Buffer, uint32 Offset, uint32 Size, EResourceLockMode LockMode) -> void*
	{
		check(Buffer);
		checkf(LockMode == EResourceLockMode::WriteOnly || LockMode == EResourceLockMode::WriteOnlyDiscard,
			"Recorded buffer locks support WriteOnly and WriteOnlyDiscard modes.");
		check(Size != 0 && Offset <= Buffer->GetSize()
			&& Size <= Buffer->GetSize() - Offset);
		checkf(!LockState->PendingLocks.contains(Buffer),
			"A buffer may only have one open recorded lock.");
		auto Pending = std::make_unique<FLockState::FPendingLock>();
		Pending->Buffer = Buffer;
		Pending->Offset = Offset;
		Pending->Size = Size;
		Pending->bDiscard = LockMode == EResourceLockMode::WriteOnlyDiscard;
		if (LockMode == EResourceLockMode::WriteOnlyDiscard)
			Pending->MappedWrite = Buffer->TryAcquireMappedWrite(Offset, Size);
		void* Result;
		if (Pending->MappedWrite) Result = Pending->MappedWrite->GetData();
		else
		{
			Pending->Data.resize(Size);
			Result = Pending->Data.data();
		}
		LockState->PendingLocks.emplace(Buffer, std::move(Pending));
		return Result;
	}

	auto FRHICommandListImmediate::UnlockBuffer(FRHIBuffer* Buffer) -> void
	{
		check(Buffer);
		const auto It = LockState->PendingLocks.find(Buffer);
		checkf(It != LockState->PendingLocks.end(),
			"UnlockBuffer requires a matching LockBuffer.");
		std::unique_ptr<FLockState::FPendingLock> Pending = std::move(It->second);
		LockState->PendingLocks.erase(It);
		if (Pending->MappedWrite)
		{
			RecordCommand<FBufferMappedWriteCommand>(std::move(Pending->Buffer),
				Pending->Offset, Pending->Size, std::move(Pending->MappedWrite));
			return;
		}
		RecordCommand<FBufferWriteCommand>(std::move(Pending->Buffer), Pending->Offset,
			FRHIBufferUploadData::Take(std::move(Pending->Data)), Pending->bDiscard);
	}

	auto FRHICommandListImmediate::ReadTexture2D(
		FRHITexture* Texture,
		uint32 MipIndex,
		uint32 ArraySlice,
		FByteBuffer& OutData) -> bool
	{
		bool bSucceeded = false;
		Executor->ExecuteSynchronousContextOperation(true,
			[Texture, MipIndex, ArraySlice, &OutData, &bSucceeded](
				IRHICommandContext& Context) {
				bSucceeded = Context.RHIReadTexture2D(
					Texture, MipIndex, ArraySlice, OutData, FRHICommandReplayContext::SubmitPendingCommands);
			});
		return bSucceeded;
	}

	auto FRHICommandListBase::EnqueueTextureReadback(FRHITexture* Texture,
		uint32 MipIndex, uint32 ArraySlice, std::shared_ptr<FRHITextureReadback> Request) -> std::shared_ptr<FRHITextureReadback>
	{
		if (!Request) Request = std::make_shared<FRHITextureReadback>();
		RecordCommand<FTextureReadbackCommand>(TRefCountPtr<FRHITexture>(Texture), MipIndex, ArraySlice, Request->BeginCopy());
		return Request;
	}

	auto FRHICommandListBase::PollTextureReadbacks() -> void { PollReadbacks(); }
	auto FRHICommandListBase::PollReadbacks() -> void { RecordCommand<FPollReadbacksCommand>(); }
	auto FRHICommandListBase::EnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 NumBytes, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void
	{
		require(Request);
		if (!Source || Offset >= Source->GetSize() || !EnumHasAnyFlags(Source->GetUsage(), EBufferUsageFlags::SourceCopy)) { Request->Fail(); return; }
		if (!NumBytes) NumBytes = Source->GetSize() - Offset;
		if (!NumBytes || NumBytes > Source->GetSize() - Offset || Offset % 4 || NumBytes % 4) { Request->Fail(); return; }
		RecordCommand<FBufferReadbackCommand>(TRefCountPtr<FRHIBuffer>(Source), Offset, NumBytes, std::move(Request));
	}
	auto FRHIGPUBufferReadback::EnqueueCopy(FRHICommandListBase& Commands, FRHIBuffer* Source, uint32 NumBytes, uint32 Offset) -> void
	{ Commands.EnqueueBufferReadback(Source, Offset, NumBytes, BeginCopy()); }

	auto FRHIGPUBufferReadback::Wait(FRHICommandListImmediate& Commands) const -> bool
	{
		if (GetState() != ERHIGPUReadbackState::Pending || !IsInFlight()) return IsReady();
		auto* Executor = Commands.Executor;
		auto Resolve = [Request = State](IRHICommandContext& Context) {
			DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Readback.ResolveOnExecutor");
			if (Request->GetState() == ERHIGPUReadbackState::Pending && Request->IsInFlight())
				Context.RHIWaitForBufferReadback(*Request);
		};
		Executor->PrepareSynchronousOperation(true);
		if (GetState() != ERHIGPUReadbackState::Pending || !IsInFlight()) return IsReady();
		if (!Commands.IsRHIThreadEnabled())
		{
			Executor->SubmitContextOperation(std::move(Resolve)).Wait();
			return IsReady();
		}

		struct FFallback
		{
			std::mutex Mutex;
			bool bWaitReturned = false;
			bool bFinished = false; // Accessed under the readback state's mutex.
		};
		const auto Fallback = std::make_shared<FFallback>();
		Executor->SubmitContextOperation([Request = State, Fallback, Resolve = std::move(Resolve)](IRHICommandContext& Context) {
			std::lock_guard Lock(Fallback->Mutex);
			if (Fallback->bWaitReturned) return;
			Resolve(Context);
			Request->FinishFallback(Fallback->bFinished);
		}, sizeof(FFallback));
		State->WaitForResult(Fallback->bFinished);
		// A queued fallback must not inspect a later copy using this readback.
		std::lock_guard Lock(Fallback->Mutex);
		Fallback->bWaitReturned = true;
		return IsReady();
	}

	auto FRHICommandListImmediate::BlockUntilGPUIdle() -> void
	{
		Executor->ExecuteSynchronousContextOperation(true,
			[](IRHICommandContext& Context) {
				Context.RHIBlockUntilGPUIdle();
			});
	}

	auto FRHICommandListImmediate::HasOpenBufferLocks() const -> bool
	{
		return !LockState->PendingLocks.empty();
	}

	FRHICommandListFence::FRHICommandListFence(
		FRHICommandListExecutor& InExecutor,
		uint64 InTargetSerial)
		: Executor(&InExecutor)
		, TargetSerial(InTargetSerial)
	{
	}

	auto FRHICommandListFence::IsComplete() const -> bool
	{
		return !Executor || Executor->IsSerialComplete(TargetSerial);
	}

	auto FRHICommandListFence::Wait() const -> void
	{
		if (Executor) Executor->WaitForSerial(TargetSerial);
	}

	FRHICommandListExecutor::FRHICommandListExecutor()
		: State(std::make_unique<FState>())
		, CommandListImmediate(*this)
	{
	}

	FRHICommandListExecutor::FRHICommandListExecutor(
		IRHICommandContext& InGraphicsContext)
		: State(std::make_unique<FState>(&InGraphicsContext))
		, CommandListImmediate(*this)
	{
	}

	FRHICommandListExecutor::FRHICommandListExecutor(
		IRHICommandContext& InGraphicsContext,
		FRHIThread& InRHIThread)
		: State(std::make_unique<FState>(&InGraphicsContext, &InRHIThread))
		, CommandListImmediate(*this)
	{
	}

	FRHICommandListExecutor::~FRHICommandListExecutor()
	{
		if (State->RHIThread)
		{
			WaitForSerial(GetLastSubmittedSerial());
		}
	}

	auto FRHICommandListExecutor::GetImmediateCommandList()
		-> FRHICommandListImmediate&
	{
		return CommandListImmediate;
	}

	auto FRHICommandListExecutor::QueueCommandList(
		FRHICommandList& CommandList) -> void
	{
		checkf(!CommandListImmediate.ActiveRenderPass,
			"QueueCommandList cannot split an active immediate render pass.");
		checkf(CommandListImmediate.ActiveGPUTimingQueries.empty(),
			"QueueCommandList cannot split an active immediate GPU timing query.");
		if (!CommandList.IsFinished() || CommandList.bRenderPassChild)
		{
			RHITerminateOnFailure("QueueCommandList", "Command list is not finished or is a render-pass child");
		}
		if (CommandList.Storage->GetCommandCount() == 0)
		{
			CommandList.MarkAdmitted();
			return;
		}
		SealImmediateSegment();
		const ERHIPipeline InsertedFinalPipeline = CommandList.ActivePipeline;
		State->PendingBatches.emplace_back(CommandList.DetachStorage(), true);
		CommandList.MarkAdmitted();
		if (InsertedFinalPipeline != CommandListImmediate.ActivePipeline)
		{
			CommandListImmediate.RecordCommand<FSwitchPipelineCommand>(
				CommandListImmediate.ActivePipeline);
		}
		return;
	}

	auto FRHICommandListExecutor::SealImmediateSegment() -> void
	{
		if (CommandListImmediate.Storage->GetCommandCount() == 0)
		{
			return;
		}
		State->PendingBatches.emplace_back(
			CommandListImmediate.DetachStorage(), false);
	}

	auto FRHICommandListExecutor::Submit(
		const std::vector<FRHICommandList*>& AdditionalCmdLists,
		ERHISubmitFlags SubmitFlags)
		-> uint64
	{
		const uint64 Serial = Dispatch(AdditionalCmdLists, SubmitFlags);
		if (EnumHasAnyFlags(SubmitFlags, ERHISubmitFlags::FlushRHIThread)) WaitForSerial(Serial);
		return Serial;
	}

	auto FRHICommandListExecutor::SubmitBeginFrame() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.BeginFrame.Dispatch");
		Submit({}, ERHISubmitFlags::BeginFrame);
	}

	auto FRHICommandListExecutor::SubmitEndFrame() -> void
	{
		Submit({}, ERHISubmitFlags::EndFrame | ERHISubmitFlags::DeleteResources);
	}

	auto FRHICommandListExecutor::SubmitFence(ERHISubmitFlags SubmitFlags) -> FRHICommandListFence
	{
		return FRHICommandListFence(*this, Submit({}, SubmitFlags));
	}

	auto FRHICommandListExecutor::Dispatch(const std::vector<FRHICommandList*>& AdditionalCmdLists, ERHISubmitFlags SubmitFlags) -> uint64
	{
		if (CommandListImmediate.HasOpenBufferLocks()
			|| CommandListImmediate.ActiveRenderPass
			|| !CommandListImmediate.ActiveGPUTimingQueries.empty())
		{
			RHITerminateOnFailure("RHI submission", "InvalidCommandList");
		}
		std::unordered_set<FRHICommandList*> UniqueLists;
		for (FRHICommandList* CommandList : AdditionalCmdLists)
		{
			if (!CommandList || !CommandList->IsFinished() || CommandList->bRenderPassChild)
			{
				RHITerminateOnFailure("RHI submission", "InvalidCommandList");
			}
			if (!UniqueLists.emplace(CommandList).second)
			{
				RHITerminateOnFailure("RHI submission", "InvalidCommandList");
			}
		}

		SealImmediateSegment();
		ERHIPipeline AppendedFinalPipeline = CommandListImmediate.ActivePipeline;
		bool bAppendedCommands = false;
		for (FRHICommandList* CommandList : AdditionalCmdLists)
		{
			if (CommandList->Storage->GetCommandCount() != 0)
			{
				State->PendingBatches.emplace_back(
					CommandList->DetachStorage(), true);
				AppendedFinalPipeline = CommandList->ActivePipeline;
				bAppendedCommands = true;
			}
			CommandList->MarkAdmitted();
		}
		if (bAppendedCommands
			&& AppendedFinalPipeline != CommandListImmediate.ActivePipeline)
		{
			CommandListImmediate.RecordCommand<FSwitchPipelineCommand>(
				CommandListImmediate.ActivePipeline);
			SealImmediateSegment();
		}

		const bool bHasOrderedEvent = EnumHasAnyFlags(
			SubmitFlags,
			ERHISubmitFlags::SubmitToGPU
				| ERHISubmitFlags::DeleteResources
				| ERHISubmitFlags::EndFrame
				| ERHISubmitFlags::BeginFrame);
		if (State->PendingBatches.empty() && !bHasOrderedEvent) return GetLastSubmittedSerial();

		auto SubmissionGroup = std::make_shared<FState::FSubmissionGroup>(
			SubmitFlags, std::move(State->PendingBatches));
		State->PendingBatches.clear();
		const size_t GroupCommandCount = SubmissionGroup->GetCommandCount();
		const size_t GroupPayloadBytes = SubmissionGroup->GetPayloadBytes();
		const size_t GroupBatchCount = SubmissionGroup->GetBatchCount();
		auto RecordAcceptedSubmission = [this, GroupCommandCount,
			GroupPayloadBytes, GroupBatchCount]() {
			State->RecordedCommandCount.fetch_add(
				GroupCommandCount, std::memory_order_relaxed);
			State->RecordedPayloadBytes.fetch_add(
				GroupPayloadBytes, std::memory_order_relaxed);
			State->SubmittedBatchCount.fetch_add(
				GroupBatchCount, std::memory_order_relaxed);
			State->SubmissionGroupCount.fetch_add(1, std::memory_order_relaxed);
		};
		auto Translate = [this, SubmissionGroup](size_t Begin, size_t End) {
			auto& Group = *SubmissionGroup;
			TGuardValue Executing(GExecutingRHICommands, true);
			if (State->RHIThread)
			{
				CheckRHIThread();
			}
			const auto ReplayStart = std::chrono::steady_clock::now();
			if (Begin == 0 && EnumHasAnyFlags(Group.GetFlags(), ERHISubmitFlags::BeginFrame))
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.BeginFrame.Replay");
				const FRHIBeginFrameArgs BeginFrameArgs{
					.FrameNumber = State->FrameNumber.load(std::memory_order_acquire)
				};
				if (State->ReplayContext.HasGraphicsContextOverride())
				{
					IRHICommandContext& Context =
						State->ReplayContext.GetOperationContext("BeginFrame");
					Context.RHIBeginFrame(BeginFrameArgs);
				}
				else
				{
					check(GDynamicRHI);
					GDynamicRHI->RHIBeginFrame(BeginFrameArgs);
				}
			}
			// Uploads/readbacks may submit midway through replay. Unwinding detaches
			// this active owner while preserving every backend payload lease.
			FReplayStorageScope StorageOwnerScope;
			if (Group.GetBatchCount() != 0
				&& (GDynamicRHI || State->ReplayContext.HasGraphicsContextOverride()))
			{
				StorageOwnerScope.Context = &State->ReplayContext;
				StorageOwnerScope.Context->SetStorageOwner(Group.GetStorageOwner());
			}
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Commands.Replay");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("commands={}", Group.GetCommandCount()));
				const auto Late = Group.Translate(State->ReplayContext, Begin, End);
				State->RecordedCommandCount.fetch_add(Late.Commands, std::memory_order_relaxed);
				State->RecordedPayloadBytes.fetch_add(Late.Bytes, std::memory_order_relaxed);
				if (Late.Bytes && State->RHIThread) State->RHIThread->AccountPublishedPayload(Late.Bytes);
			}
			const auto ReplayEnd = std::chrono::steady_clock::now();
			State->ReplayDurationNanoseconds.fetch_add(
				static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
					ReplayEnd - ReplayStart).count()),
				std::memory_order_relaxed);

			if (End != Group.GetBatchCount()) return;

			if (EnumHasAnyFlags(Group.GetFlags(), ERHISubmitFlags::SubmitToGPU))
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.SubmitCommands");
				auto& Context = State->ReplayContext.GetOperationContext("SubmitToGPU");
				FRHICommandReplayContext::SubmitPendingCommands(Context);
			}
			if (EnumHasAnyFlags(Group.GetFlags(), ERHISubmitFlags::EndFrame))
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.EndFrame.Replay");
				const bool HasOverride = State->ReplayContext.HasGraphicsContextOverride();
				check(HasOverride || GDynamicRHI);
				auto* FrameContext = HasOverride ? &State->ReplayContext.GetOperationContext("EndFrame")
					: GDynamicRHI->RHIGetDefaultContext();
				if (FrameContext)
				{
					if (auto Batch = FrameContext->RHIFinalizeForEndFrame())
						FrameContext->RHISubmitCommandLists(std::move(Batch));
				}
				if (HasOverride) FrameContext->RHIEndFrame();
				else GDynamicRHI->RHIEndFrame();
				const uint64 FrameNumber =
					State->FrameNumber.load(std::memory_order_relaxed);
				checkf(FrameNumber != std::numeric_limits<uint64>::max(),
					"RHI executor frame number exhausted.");
				State->FrameNumber.store(
					FrameNumber + 1, std::memory_order_release);
			}
			if (StorageOwnerScope.Context)
			{
				StorageOwnerScope.Context->SetStorageOwner({});
				StorageOwnerScope.Context = nullptr;
			}
			Group.ReleaseBatches();
			if (EnumHasAnyFlags(Group.GetFlags(), ERHISubmitFlags::DeleteResources))
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.DeleteDeferredResources");
				DeleteDeferredResources();
			}
		};

		// Only unfinished recordings split a ready prefix. All translation ranges and
		// trailing frame/submit events share the same serial and resource owner.
		FRHIThreadWork Work;
		size_t Begin = 0;
		for (size_t Index = 0; Index < GroupBatchCount; ++Index)
		{
			auto Recording = SubmissionGroup->GetRecordingTask(Index);
			if (!Recording.IsValid() || Recording.IsCompleted()) continue;
			if (Index > Begin)
				Work.Prefixes.push_back({std::move(Work.Recording), [Translate, Begin, Index] { Translate(Begin, Index); }});
			Begin = Index;
			Work.Recording = std::move(Recording);
		}
		Work.Execute = [Translate, Begin, GroupBatchCount] { Translate(Begin, GroupBatchCount); };

		if (State->RHIThread)
		{
			static_assert(sizeof(size_t) <= sizeof(uint64));
			if (GroupBatchCount > std::numeric_limits<uint32>::max())
			{
				RHITerminateOnFailure("RHI submission", "Oversized");
			}
			Work.BatchCount = static_cast<uint32>(GroupBatchCount);
			Work.PayloadBytes = static_cast<uint64>(GroupPayloadBytes);
			const uint64 Serial = State->RHIThread->Enqueue(std::move(Work));

			RecordAcceptedSubmission();
			return Serial;
		}

		const uint64 PreviousSerial =
			State->LastSubmittedSerial.load(std::memory_order_relaxed);
		if (PreviousSerial == std::numeric_limits<uint64>::max())
		{
			RHITerminateOnFailure("RHI submission", "SerialExhausted");
		}
		const uint64 Serial = PreviousSerial + 1;
		RecordAcceptedSubmission();
		State->LastSubmittedSerial.store(Serial, std::memory_order_release);
		for (auto& Prefix : Work.Prefixes)
		{
			if (Prefix.Recording.IsValid()) require(Prefix.Recording.Wait());
			Prefix.Execute();
		}
		if (Work.Recording.IsValid()) require(Work.Recording.Wait());
		Work.Execute();
		SubmissionGroup.reset();
		{
			std::lock_guard Lock(State->CompletionMutex);
			State->CompletedSerial.store(Serial, std::memory_order_release);
		}
		State->CompletionCV.notify_all();
		return Serial;
	}

	auto FRHICommandListExecutor::ExecuteSynchronousOperation(
		bool bFlushRecordedCommands,
		std::function<void()> Operation,
		size_t OwnedPayloadBytes) -> void
	{
		check(Operation);
		ExecuteSynchronousContextOperation(
			bFlushRecordedCommands,
			[Operation = std::move(Operation)](IRHICommandContext&) mutable {
				Operation();
			},
			OwnedPayloadBytes);
	}

	auto FRHICommandListExecutor::ExecuteSynchronousContextOperation(
		bool bFlushRecordedCommands,
		std::function<void(IRHICommandContext&)> Operation,
		size_t OwnedPayloadBytes) -> void
	{
		PrepareSynchronousOperation(bFlushRecordedCommands);
		SubmitContextOperation(std::move(Operation), OwnedPayloadBytes).Wait();
	}

	auto FRHICommandListExecutor::PrepareSynchronousOperation(bool bFlushRecordedCommands) -> void
	{
		checkf(!CommandListImmediate.HasOpenBufferLocks(),
			"A synchronous RHI operation requires every buffer lock to be unlocked.");
		State->SynchronousOperationCount.fetch_add(1, std::memory_order_relaxed);
		if (bFlushRecordedCommands) Submit({}, ERHISubmitFlags::None);
	}

	auto FRHICommandListExecutor::SubmitContextOperation(std::function<void(IRHICommandContext&)> Operation,
		size_t OwnedPayloadBytes) -> FRHICommandListFence
	{
		check(Operation);
		if (!State->RHIThread)
		{
			Operation(State->ReplayContext.GetOperationContext(
				"Synchronous RHI operation"));
			return {}; // Inline execution has already completed on the caller.
		}

		FRHIThreadWork Work;
		Work.PayloadBytes = static_cast<uint64>(OwnedPayloadBytes);
		Work.Execute = [this, Operation = std::move(Operation)]() mutable {
			CheckRHIThread();
			Operation(State->ReplayContext.GetOperationContext(
				"Synchronous RHI operation"));
		};
		return FRHICommandListFence(*this, State->RHIThread->Enqueue(std::move(Work)));
	}

	auto FRHICommandListExecutor::CreateFence() -> FRHICommandListFence
	{
		return CreateFence(GetLastSubmittedSerial());
	}

	auto FRHICommandListExecutor::CreateFence(uint64 TargetSerial)
		-> FRHICommandListFence
	{
		requiref(TargetSerial <= GetLastSubmittedSerial(), "RHI fence requires an already submitted serial.");
		return FRHICommandListFence(*this, TargetSerial);
	}

	auto FRHICommandListExecutor::GetLastSubmittedSerial() const -> uint64
	{
		if (State->RHIThread)
		{
			return State->RHIThread->CaptureLastSubmittedSerial();
		}
		return State->LastSubmittedSerial.load(std::memory_order_acquire);
	}

	auto FRHICommandListExecutor::GetCompletedSerial() const -> uint64
	{
		if (State->RHIThread)
		{
			return State->RHIThread->GetStats().CompletedSerial;
		}
		return State->CompletedSerial.load(std::memory_order_acquire);
	}

	auto FRHICommandListExecutor::GetFrameNumber() const -> uint64
	{
		return State->FrameNumber.load(std::memory_order_acquire);
	}

	auto FRHICommandListExecutor::GetStats() const
		-> FRHICommandListExecutorStats
	{
		size_t PendingPayloadBytes = 0;
		for (const FState::FBatch& Batch : State->PendingBatches)
		{
			PendingPayloadBytes = CheckedAddPayloadBytes(
				PendingPayloadBytes, Batch.GetPayloadBytes());
		}
		const FRHIThreadStats ThreadStats = State->RHIThread
			? State->RHIThread->GetStats()
			: FRHIThreadStats{};
		return {
			.Mode = State->RHIThread
				? ERHICommandListExecutorMode::Threaded
				: ERHICommandListExecutorMode::Inline,
			.RecordedCommandCount = State->RecordedCommandCount.load(std::memory_order_relaxed),
			.RecordedPayloadBytes = State->RecordedPayloadBytes.load(std::memory_order_relaxed),
			.SubmittedBatchCount = State->SubmittedBatchCount.load(std::memory_order_relaxed),
			.SubmissionGroupCount = State->SubmissionGroupCount.load(std::memory_order_relaxed),
			.ReplayDurationNanoseconds = State->ReplayDurationNanoseconds.load(std::memory_order_relaxed),
			.WaitCount = State->WaitCount.load(std::memory_order_relaxed),
			.SynchronousOperationCount = State->SynchronousOperationCount.load(
				std::memory_order_relaxed),
			.PendingBatchCount = static_cast<uint64>(State->PendingBatches.size())
				+ ThreadStats.OutstandingBatchCount,
			.PendingPayloadBytes = CheckedAddPayloadBytes(
				PendingPayloadBytes,
				static_cast<size_t>(ThreadStats.OutstandingPayloadBytes)),
			.LastSubmittedSerial = GetLastSubmittedSerial(),
			.CompletedSerial = GetCompletedSerial(),
			.WaitDurationNanoseconds = State->WaitDurationNanoseconds.load(
				std::memory_order_relaxed),
			.PeakQueueEntryCount = ThreadStats.PeakOutstandingEntryCount,
			.PeakQueueBatchCount = ThreadStats.PeakOutstandingBatchCount,
			.PeakQueuePayloadBytes = ThreadStats.PeakOutstandingPayloadBytes,
		};
	}

	auto FRHICommandListExecutor::SetThreadedMode(FRHIThread& InRHIThread) -> void
	{
		checkf(State->RHIThread == nullptr,
			"RHI command-list executor is already threaded.");
		checkf(GetLastSubmittedSerial() == GetCompletedSerial(),
			"Threaded mode requires an idle inline executor.");
		const FRHIThreadStats ThreadStats = InRHIThread.GetStats();
		checkf(ThreadStats.AdmissionState == ERHIThreadAdmissionState::Running,
			"Threaded mode requires a running RHI thread.");
		State->LastSubmittedSerial.store(
			InRHIThread.CaptureLastSubmittedSerial(), std::memory_order_release);
		State->RHIThread = &InRHIThread;
	}

	auto FRHICommandListExecutor::SetInlineMode() -> void
	{
		if (State->RHIThread)
		{
			const FRHIThreadStats ThreadStats = State->RHIThread->GetStats();
			const uint64 LastSubmittedSerial = ThreadStats.LastSubmittedSerial;
			WaitForSerial(LastSubmittedSerial);
			State->LastSubmittedSerial.store(
				LastSubmittedSerial, std::memory_order_release);
			State->CompletedSerial.store(
				LastSubmittedSerial,
				std::memory_order_release);
			State->RHIThread = nullptr;
		}
	}

	auto FRHICommandListExecutor::IsSerialComplete(uint64 Serial) const -> bool
	{
		return GetCompletedSerial() >= Serial;
	}

	auto FRHICommandListExecutor::WaitForSerial(uint64 Serial) const -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.WaitForSerial");
		State->WaitCount.fetch_add(1, std::memory_order_relaxed);
		const auto WaitStart = std::chrono::steady_clock::now();
		if (IsSerialComplete(Serial))
		{
			return;
		}

		if (IsExecutingRHICommands()) RHITerminateOnFailure("RHI wait", "SelfWait");
		if (State->RHIThread)
		{
			State->RHIThread->WaitForSerial(Serial);
		}
		else
		{
			std::unique_lock Lock(State->CompletionMutex);
			State->CompletionCV.wait(Lock, [this, Serial]() {
				return IsSerialComplete(Serial);
			});
		}
		const auto WaitEnd = std::chrono::steady_clock::now();
		State->WaitDurationNanoseconds.fetch_add(
			static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
				WaitEnd - WaitStart).count()), std::memory_order_relaxed);
	}

} // namespace Durin
