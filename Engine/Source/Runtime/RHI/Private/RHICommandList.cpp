#include "Backend/RHIShaderBufferBinding.h"
#include "RHITransition.h"
#include "RHITextureReference.h"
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
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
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

		auto ValidatePipeline(ERHIPipeline Pipeline, ERHIPipeline Required) -> void
		{
			requiref(Pipeline == ERHIPipeline::None || Required == ERHIPipeline::None || Required == Pipeline,
				"Pipeline must match the active GPU submission queue.");
			requiref(Pipeline != ERHIPipeline::AsyncCompute ||
				(GDynamicRHI && GDynamicRHI->RHIGetQueueCapabilities().HasIndependentComputeQueue()),
				"AsyncCompute requires an independent compute queue.");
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
			std::span<FRHIShaderParameterResource> Parameters,
			bool bFallible = false) -> bool
		{
			auto Fail = [bFallible](const char* Message) -> bool {
				if (!bFallible) checkf(false, "{}", Message);
				return false;
			};
			for (FRHIShaderParameterResource& Parameter : Parameters)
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
		Batch->Parameters.assign(InParameters.begin(), InParameters.end());
		if (!CanonicalizeShaderParameters(Batch->Parameters, true)) return {};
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

	// Only the translator writes these arrays. Backend payloads hold opaque leases
	// and may release them concurrently, including during an intermediate submit.
	struct FRHIReplayResources
	{
		std::vector<TRefCountPtr<FRHIResource>> Resources;
		std::vector<std::shared_ptr<const void>> Owners;
		std::vector<IRHIComputeContext*> Attached;

		auto Detach() -> void
		{
			for (auto* Context : Attached) Context->RHISetReplayStorageOwner({});
			Attached.clear();
		}
	};

	template<typename T>
	auto FRHICommandListBase::Retain(TRefCountPtr<T>& Reference) -> T*
	{
		auto* Resource = Reference.GetReference();
		if (Resource && StorageOwner) StorageOwner->Resources.emplace_back(std::move(Reference));
		return Resource;
	}

	template<typename T>
	auto FRHICommandListBase::Retain(const std::shared_ptr<T>& Owner) -> void
	{
		if (Owner && StorageOwner) StorageOwner->Owners.emplace_back(Owner);
	}

	auto FRHICommandListBase::RetainBindings(FRHIShader* Shader, std::span<const FRHIShaderParameterResource> Parameters) -> void
	{
		if (!StorageOwner) return;
		if (Shader) StorageOwner->Resources.emplace_back(Shader);
		for (const auto& Parameter : Parameters)
			if (Parameter.Resource) StorageOwner->Resources.emplace_back(Parameter.Resource);
	}

	auto FRHICommandListBase::SelectQueue(FRHIQueueId Queue) -> IRHICommandContext&
	{
		require(!bParallelTranslate);
		auto* Target = GetQueueContext().RHIGetQueueContext(Queue);
		require(Target);
		AttachStorage(*Target);
		return *Target;
	}

	auto FRHICommandListBase::ExecuteBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc, ERHIPipeline Pipeline, ERHIPipeline Required) -> void
	{
		require(!SubmissionContext && RequiredPipeline == ERHIPipeline::None);
		RequiredPipeline = Required;
		SubmissionContext = &SelectQueue(Desc.Queue);
		SubmissionContext->RHIBeginGPUSubmission(Desc);
		ActivatePipelines(Pipeline);
	}

	auto FRHICommandListBase::ExecuteEndGPUSubmission(const FRHIGPUSyncPointRef& Signal, ERHIPipeline Pipeline) -> void
	{
		require(SubmissionContext);
		SubmissionContext->RHIEndGPUSubmission(Signal);
		SubmissionContext = nullptr;
		RequiredPipeline = ERHIPipeline::None;
		ActivatePipelines(Pipeline);
	}

	auto FRHICommandListBase::ActivatePipelines(ERHIPipeline Pipeline) -> void
	{
		// A separately recorded list only learns its parent submission at replay.
		ValidatePipeline(Pipeline, RequiredPipeline);
		ActivePipeline = Pipeline;
		GraphicsContext = nullptr;
		ComputeContext = nullptr;
		if (AsyncContext && !SubmissionContext && RequiredPipeline == ERHIPipeline::None && Pipeline != ERHIPipeline::AsyncCompute)
			AsyncContext->RHIGetQueueContext(GDynamicRHI->RHIGetQueueCapabilities().Graphics);
		AsyncContext = nullptr;
		if (Pipeline == ERHIPipeline::None) return;

		auto* Context = SubmissionContext;
		if (!Context && bParallelTranslate) Context = &AcquireContext(Pipeline);
		if (Pipeline == ERHIPipeline::Graphics)
		{
			if (!Context) Context = &GetSubmissionContext();
			GraphicsContext = Context;
		}
		else
		{
			if (!Context) Context = &SelectQueue(GDynamicRHI->RHIGetQueueCapabilities().Compute);
			AsyncContext = Context;
		}
		AttachStorage(*Context);
		ComputeContext = Context;
	}

	auto FRHICommandListBase::GetContext() const -> IRHICommandContext&
	{
		checkf(GraphicsContext, "No active graphics context. Check SwitchPipeline().");
		return *GraphicsContext;
	}

	auto FRHICommandListBase::GetComputeContext() const -> IRHIComputeContext&
	{
		checkf(ComputeContext, "No active compute context. Check SwitchPipeline().");
		return *ComputeContext;
	}

	// Queue-scoped operations can run outside pipeline activation.
	auto FRHICommandListBase::GetQueueContext() -> IRHICommandContext&
	{
		if (AsyncContext) return *AsyncContext;
		if (GraphicsContext) return *GraphicsContext;
		return GetSubmissionContext();
	}

	auto FRHICommandListBase::GetSubmissionContext() -> IRHICommandContext&
	{
		if (SubmissionContext) return *SubmissionContext;
		if (bParallelTranslate)
			return AcquireContext(RequiredPipeline == ERHIPipeline::None ? ERHIPipeline::Graphics : RequiredPipeline);
		check(GraphicsContextOverride || GDynamicRHI);
		auto* Context = GraphicsContextOverride ? GraphicsContextOverride : GDynamicRHI->RHIGetDefaultContext();
		check(Context);
		AttachStorage(*Context);
		return *Context;
	}

	auto FRHICommandListBase::AcquireContext(ERHIPipeline Pipeline) -> IRHICommandContext&
	{
		auto& Slot = Contexts.Get(Pipeline);
		if (!Slot)
		{
			Slot = ChildPass ? GDynamicRHI->RHIGetParallelCommandContext(*ChildPass)
				: GDynamicRHI->RHIGetCommandContext(Pipeline);
			require(Slot);
		}
		AttachStorage(*Slot);
		return *Slot;
	}

	auto FRHICommandListBase::AttachStorage(IRHIComputeContext& Context) -> void
	{
		if (StorageOwner && !std::ranges::contains(StorageOwner->Attached, &Context))
		{
			StorageOwner->Attached.push_back(&Context);
			Context.RHISetReplayStorageOwner(StorageOwner);
		}
	}

	struct FReplayStorageScope
	{
		std::shared_ptr<FRHIReplayResources> Resources;
		~FReplayStorageScope() { if (Resources) Resources->Detach(); }
	};

	struct FRHIChildRecordingCounts
	{
		struct FCounts { size_t Commands = 0, Bytes = 0; uint64 Draws = 0; };
		std::once_flag PublishOnce;
		std::atomic<bool> Published = false;
		FCounts Counts;
		std::vector<FRHISubCommandList*> Children;
		std::vector<Tasks::FTask> Recordings;
		Tasks::FTask Gate;
		bool bIndependent = true;
		auto Get() -> const FCounts&;
	};

	// The prefix owns the pass until the continuation consumes its ordered results.
	struct FRHIAttachedPass
	{
		FRHIParallelRenderPassRef Info;
		std::unique_ptr<FRHIParallelRenderPassState> Native;
		std::vector<std::unique_ptr<IRHIPlatformRenderPassChild>> Results;
		std::shared_ptr<FRHIChildRecordingCounts> Late;
		size_t ChildCount = 0;
		uint64 Draws = 0;
		bool bIndependent = false;
		std::chrono::steady_clock::time_point Start;
	};

	class FRHICommandStorage
	{
	public:
		using FRHICommandBase = FRHICommandListBase::FRHICommandBase;

		bool bRequireIndependentGraphics = false;
		FRHICommandListExecutor* ImmediateOwner = nullptr;
		std::vector<Tasks::FTask> DispatchPrerequisites;
		auto GetDispatchPrerequisite() const -> Tasks::FTask
		{
			if (DispatchPrerequisites.empty()) return {};
			if (DispatchPrerequisites.size() == 1) return DispatchPrerequisites.front();
			Tasks::FTaskEvent Join("RHI.DispatchPrerequisites");
			Join.AddPrerequisites(DispatchPrerequisites);
			Join.Trigger();
			return Join;
		}
		bool bIndependentGraphicsOnly = true;
		using ECommandAccess = FRHICommandListBase::ECommandAccess;
		// The begin command owns this immutable description until replay.
		const FRHIRenderPassInfo* PrimaryPass = nullptr;
		bool bIndependentPrimary = true;
		bool bBufferCopies = false;

		auto CanTranslatePrimary() const -> bool
		{
			return bIndependentPrimary && (PrimaryPass || bBufferCopies);
		}
		auto TrackIndependentGraphics(bool bSupported) -> void
		{
			requiref(bSupported || !bRequireIndependentGraphics,
				"Independent child recording requires independently replayable graphics commands and bindings.");
			bIndependentGraphicsOnly &= bSupported;
		}
		// Binding commands own the references. Parent replay prepares each list before dispatching it.
		std::vector<FRHIShaderParameterResource> LogicalUniforms;
		auto TrackBindings(std::span<const FRHIShaderParameterResource> Parameters) -> void
		{
			const bool bSupported = GDynamicRHI && GDynamicRHI->RHICanTranslateShaderParameters(Parameters);
			TrackIndependentGraphics(bSupported);
			bIndependentPrimary &= bSupported;
			if (bIndependentGraphicsOnly || bIndependentPrimary)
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
		// Only the last segment owns the flat sequence. Chain budgets use local counts.
		std::vector<std::unique_ptr<FRHICommandList>> AttachedCmdLists;
		FRHICommandList* Previous = nullptr;
		std::unique_ptr<FRHIAttachedPass> ParallelPassBegin;
		size_t AttachedCommands = 0;
		size_t AttachedBytes = 0;
		auto GetTotalCommands() const -> size_t { return CheckedAddPayloadBytes(AttachedCommands, CommandCount); }
		FRHICommandStorage(const FRHICommandStorage&) = delete;
		auto operator=(const FRHICommandStorage&) -> FRHICommandStorage& = delete;

		~FRHICommandStorage()
		{
			// A discarded parent still owns recorders until they publish.
			for (const auto& Entry : LateCounts) Entry->Get();
			// Only discarded lists and interrupted replays still have live commands.
			while (Head)
			{
				auto* Command = Head;
				Head = Head->Next;
				std::destroy_at(Command);
			}
		}

		template<typename T>
		auto CopyArray(std::span<const T> Source) -> std::span<T>
		{
			static_assert(std::is_trivially_copyable_v<T> && alignof(T) <= alignof(std::max_align_t));
			if (Source.empty()) return {};
			if (Source.size() > std::numeric_limits<size_t>::max() / sizeof(T)) FatalPayloadSizeOverflow();
			// Keep byte payloads word-aligned for native push constants.
			void* Data = AllocateBytes(Source.size_bytes(), std::max(alignof(T), alignof(uint32)));
			return {static_cast<T*>(std::memcpy(Data, Source.data(), Source.size_bytes())), Source.size()};
		}

		auto Allocate(size_t Size, size_t Alignment, ECommandAccess Access) -> void*
		{
			TrackIndependentGraphics(Access == ECommandAccess::Graphics);
			if (Access == ECommandAccess::Copy) bBufferCopies = true;
			bIndependentPrimary &= Access != ECommandAccess::Serial
				&& (Access != ECommandAccess::Graphics || PrimaryPass)
				&& !(PrimaryPass && bBufferCopies);
			return AllocateBytes(Size, Alignment);
		}

		auto Commit(FRHICommandBase& Command, size_t PayloadSize, size_t OwnedPayloadBytes) -> void
		{
			if (Tail) Tail->Next = &Command;
			else Head = &Command;
			Tail = &Command;
			++CommandCount;
			PayloadBytes = CheckedAddPayloadBytes(PayloadBytes, CheckedAddPayloadBytes(PayloadSize, OwnedPayloadBytes));
		}

		friend class FRHICommandListBase;

		auto GetCommandCount() const -> size_t
		{
			return CommandCount;
		}

		auto GetPayloadBytes() const -> size_t
		{
			return CheckedAddPayloadBytes(CheckedAddPayloadBytes(CheckedAddPayloadBytes(AttachedBytes, PayloadBytes),
				LogicalUniforms.capacity() * sizeof(FRHIShaderParameterResource)),
				DispatchPrerequisites.capacity() * sizeof(Tasks::FTask));
		}

	private:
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

		std::vector<FBlock> Blocks;
		FRHICommandBase* Head = nullptr;
		FRHICommandBase* Tail = nullptr;
		size_t CommandCount = 0;
		size_t PayloadBytes = 0;
	};

	auto FRHICommandListBase::Execute() -> void
	{
		// Keep the failed node and the unexecuted suffix owned if execution throws.
		while (Storage->Head)
		{
			auto* Next = Storage->Head->Next;
			Storage->Head->ExecuteAndDestruct(*this);
			Storage->Head = Next;
		}
		Storage->Tail = nullptr;
	}

	struct FRHICommandListBase::FCommands
	{
		// Begin/end command nodes and the recorder share this lease. An early
		// payload retirement cannot cancel an end marker still waiting for replay.
		struct FGPUSubmissionRecordingLease final
		{
			FRHIQueueId Queue;
			ERHIPipeline RequiredPipeline = ERHIPipeline::None;
			std::optional<ERHIPipeline> PreviousPipeline;
			FRHIGPUSyncPointRef Signal = FRHIGPUSyncPoint::Create();
			~FGPUSubmissionRecordingLease() { FRHIGPUSyncPointBackend::CancelUnassociated(Signal); }
		};

		struct FBeginGPUSubmissionCommand final
		{
			FRHIGPUSubmissionDesc Desc;
			ERHIPipeline Pipeline;
			std::shared_ptr<FGPUSubmissionRecordingLease> Lease;
			auto Execute(FRHICommandListBase& Context) -> void
			{ Context.ExecuteBeginGPUSubmission(Desc, Pipeline, Lease->RequiredPipeline); }
			auto GetOwnedPayloadBytes() const -> size_t
			{ return Desc.Waits.capacity() * sizeof(FRHIGPUSyncPointRef); }
		};
		struct FEndGPUSubmissionCommand final
		{
			ERHIPipeline Pipeline;
			std::shared_ptr<FGPUSubmissionRecordingLease> Lease;
			auto Execute(FRHICommandListBase& Context) -> void
			{ Context.ExecuteEndGPUSubmission(Lease->Signal, Pipeline); }
		};

		struct FQueueOwnershipCommand
		{
			std::shared_ptr<FRHIQueueTransfer> Transfer;
			bool bRelease;
			auto Execute(FRHICommandListBase& Context) -> void
			{
				Context.Retain(Transfer);
				auto& RHIContext = GDynamicRHI && GDynamicRHI->RHIGetQueueCapabilities().HasIndependentComputeQueue()
					? Context.SelectQueue(bRelease ? Transfer->GetSourceQueue() : Transfer->GetDestinationQueue())
					: Context.GetQueueContext();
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.ActivatePipelines(Pipeline);
			}

			ERHIPipeline Pipeline;
		};

		struct FBeginRenderPassCommand
		{
			FRHIParallelRenderPassRef Pass;
			auto Execute(FRHICommandListBase& Context) -> void
			{
				Context.Retain(Pass);
				Context.GetContext().RHIBeginRenderPass(Pass->Info, Pass->Name);
			}
			auto GetOwnedPayloadBytes() const -> size_t { return sizeof(FRHIParallelRenderPassInfo); }
		};
		struct FBeginParallelRenderPassCommand
		{
			auto Execute(FRHICommandListBase& List) -> void;
			auto GetOwnedPayloadBytes() const -> size_t { return sizeof(FRHIAttachedPass) + sizeof(FRHIParallelRenderPassInfo); }
		};
		struct FEndParallelRenderPassCommand
		{
			auto Execute(FRHICommandListBase& List) -> void;
		};
		struct FBeginDiagnosticRegionCommand
		{
			explicit FBeginDiagnosticRegionCommand(std::string_view InName)
				: Name(InName)
			{
			}

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetQueueContext()
					.RHIBeginDiagnosticRegion(Name);
			}

			auto GetOwnedPayloadBytes() const -> size_t { return Name.size(); }

			std::string Name;
		};

		struct FEndDiagnosticRegionCommand
		{
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetQueueContext()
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
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.Retain(Reservation);
				ExecutingList
					.GetQueueContext()
					.RHIBeginGPUTimingQuery(Reservation->Query.GetReference());
			}
			std::shared_ptr<FGPUTimingRecordingReservation> Reservation;
		};

		struct FEndGPUTimingQueryCommand
		{
			explicit FEndGPUTimingQueryCommand(
				std::shared_ptr<FGPUTimingRecordingReservation> InReservation)
				: Reservation(std::move(InReservation)) {}
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.Retain(Reservation);
				ExecutingList
					.GetQueueContext()
					.RHIEndGPUTimingQuery(Reservation->Query.GetReference());
			}
			std::shared_ptr<FGPUTimingRecordingReservation> Reservation;
		};

		struct FEndRenderPassCommand
		{
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				auto& Context = ExecutingList.GetContext();
				if (auto Batch = Context.RHIFinalizeBeforeBeginDrawingViewport())
					Context.RHISubmitCommandLists(std::move(Batch));
				Context.RHIBeginDrawingViewport(ExecutingList.Retain(Viewport), ExecutingList.Retain(RenderTargetTexture));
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				auto& Context = ExecutingList.GetContext();
				auto* Target = ExecutingList.Retain(Viewport);
				if (bPresent)
				{
					if (auto Batch = Context.RHIFinalizeForPresent(Target))
						Context.RHISubmitCommandLists(std::move(Batch));
				}
				Context.RHIEndDrawingViewport(Target, bPresent, bLockToVsync);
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
					.RHISetGraphicsPipelineState(*ExecutingList.Retain(State));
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetComputeContext()
					.RHISetComputePipelineState(*ExecutingList.Retain(State));
			}

			TRefCountPtr<FRHIComputePipelineState> State;
		};
		struct FValidatePipelineCommand
		{
			FPipelineCompilation Request;
			auto Execute(FRHICommandListBase&) -> void
			{
				if (Request.GetState() != ERHIPipelineState::Ready)
					RHITerminateOnFailure("PSO", "Required pipeline compilation failed");
			}
		};

		struct FSetCachedPipelineStateCommand
		{
			explicit FSetCachedPipelineStateCommand(FPipelineCompilation InRequest, std::shared_ptr<FPipelineState> InPipeline)
				: Request(std::move(InRequest)), Pipeline(std::move(InPipeline)) {}
			auto Execute(FRHICommandListBase& Context) -> void
			{
				if (Request.IsCompute())
				{
					auto Native = FRHIPipelineStateCacheBackend::GetComputePipeline(Request);
					if (!Native) RHITerminateOnFailure("Compute PSO", "Required pipeline is not ready for replay");
					Context.GetComputeContext().RHISetComputePipelineState(*Context.Retain(Native));
				}
				else
				{
					auto Native = FRHIPipelineStateCacheBackend::GetGraphicsPipeline(Request);
					if (!Native) RHITerminateOnFailure("Graphics PSO", "Required pipeline is not ready for replay");
					Context.GetContext().RHISetGraphicsPipelineState(*Context.Retain(Native));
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
					.RHIBindVertexBuffer(StreamIndex, ExecutingList.Retain(Buffer), Offset);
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
					.RHIBindIndexBuffer(ExecutingList.Retain(Buffer), Offset);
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				for (auto& Resource : Resources) ExecutingList.Retain(Resource);
				ExecutingList
					.GetComputeContext()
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				for (auto& Resource : Resources) ExecutingList.Retain(Resource);
				ExecutingList
					.GetComputeContext()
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
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.Retain(Transition);
				ExecutingList.GetComputeContext()
					.RHIBeginTransition(Transition);
			}
			std::shared_ptr<FRHITransition> Transition;
		};

		struct FAliasingBarrierCommand
		{
			FAliasingBarrierCommand(FRHIResource* InBefore, FRHIResource* InAfter)
				: Before(InBefore), After(InAfter) {}
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetComputeContext()
					.RHIAliasingBarrier({ExecutingList.Retain(Before), ExecutingList.Retain(After)});
			}
			TRefCountPtr<FRHIResource> Before, After;
		};

		struct FEndTransitionCommand
		{
			explicit FEndTransitionCommand(std::shared_ptr<FRHITransition> InTransition)
				: Transition(std::move(InTransition)) {}
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.Retain(Transition);
				ExecutingList.GetComputeContext()
					.RHIEndTransition(Transition);
			}
			std::shared_ptr<FRHITransition> Transition;
		};

		template<typename RegionType>
		static auto GetRegionPayloadBytes(const std::vector<RegionType>& Regions) -> size_t
		{
			return Regions.capacity() * sizeof(Regions.front());
		}

		struct FCopyBufferCommand
		{
			FCopyBufferCommand(FRHIBuffer* InSource, FRHIBuffer* InDestination,
				std::span<const FRHIBufferCopyRegion> InRegions)
				: Source(InSource), Destination(InDestination), Regions(InRegions.begin(), InRegions.end()) {}
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetContext()
					.RHICopyBuffer(ExecutingList.Retain(Source), ExecutingList.Retain(Destination), Regions);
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
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetContext()
					.RHICopyBufferToTexture(ExecutingList.Retain(Source), ExecutingList.Retain(Destination), Regions);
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
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetContext()
					.RHICopyTextureToBuffer(ExecutingList.Retain(Source), ExecutingList.Retain(Destination), Regions);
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
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetContext()
					.RHICopyTexture(ExecutingList.Retain(Source), ExecutingList.Retain(Destination), Regions);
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
					.RHIDraw(Arguments);
			}

			FRHIDrawArguments Arguments;
		};

		struct FDrawIndexedCommand
		{
			explicit FDrawIndexedCommand(FRHIDrawIndexedArguments InArguments)
				: Arguments(InArguments) {}

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
					.RHIDrawIndexed(Arguments);
			}

			FRHIDrawIndexedArguments Arguments;
		};

		struct FDrawIndirectCommand
		{
			FDrawIndirectCommand(FRHIBuffer* InBuffer, uint64 InOffset)
				: Buffer(InBuffer), Offset(InOffset) {}
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetContext()
					.RHIDrawIndirect(ExecutingList.Retain(Buffer), Offset);
			}
			TRefCountPtr<FRHIBuffer> Buffer;
			uint64 Offset = 0;
		};

		struct FDrawIndexedIndirectCommand
		{
			FDrawIndexedIndirectCommand(FRHIBuffer* InBuffer, uint64 InOffset)
				: Buffer(InBuffer), Offset(InOffset) {}
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetContext()
					.RHIDrawIndexedIndirect(ExecutingList.Retain(Buffer), Offset);
			}
			TRefCountPtr<FRHIBuffer> Buffer;
			uint64 Offset = 0;
		};

		struct FDispatchCommand
		{
			FDispatchCommand(uint32 InX, uint32 InY, uint32 InZ)
				: X(InX), Y(InY), Z(InZ) {}

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetComputeContext()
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
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetComputeContext()
					.RHIDispatchIndirect(ExecutingList.Retain(Buffer), Offset);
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetContext()
					.RHISetDepthBias(ConstantFactor, Clamp, SlopeFactor);
			}

			float ConstantFactor, Clamp, SlopeFactor;
		};

		struct FPushConstantsCommand
		{
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetComputeContext()
					.RHIPushConstants(
						StageFlags, Offset, static_cast<uint32>(Data.size()), Data.data());
			}

			auto GetOwnedPayloadBytes() const -> size_t
			{
				return Data.size_bytes();
			}

			EShaderStageFlags StageFlags;
			uint32 Offset;
			std::span<const std::byte> Data;
		};

		struct FBufferWriteCommand
		{
			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset;
			std::shared_ptr<const FRHIBufferUploadData> Data;
			bool bDiscard = false;
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				auto& Context = ExecutingList.GetQueueContext();
				if (bDiscard) Buffer->PrepareDiscardWrite(Context);
				Context.RHIWriteBuffer(ExecutingList.Retain(Buffer), Offset, Data->GetData());
			}
			auto GetOwnedPayloadBytes() const -> size_t { return Data->GetOwnedPayloadBytes(); }
		};

		struct FBufferMappedWriteCommand
		{
			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset;
			uint32 Size;
			std::shared_ptr<FRHIBufferMappedWrite> Write;
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				Write->Commit(ExecutingList.GetQueueContext(),
					ExecutingList.Retain(Buffer), Offset, Size);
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
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetQueueContext()
					.RHIEnqueueTextureReadback(ExecutingList.Retain(Texture), MipIndex, ArraySlice, Request);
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
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetQueueContext().RHIEnqueueBufferReadback(
					ExecutingList.Retain(Source), Offset, NumBytes, Request);
				bReplayed = true;
			}
		};
		struct FPollReadbacksCommand
		{
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.GetQueueContext()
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

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList
					.GetQueueContext()
					.RHIInitializeTexture(ExecutingList.Retain(Texture));
			}

			TRefCountPtr<FRHITexture> Texture;
		};


		struct FUpdateTextureCommand
		{
			TRefCountPtr<FRHITexture> Texture;
			std::shared_ptr<const FRHITextureUploadData> Data;
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				auto& Context = ExecutingList.GetQueueContext();
				auto* Target = ExecutingList.Retain(Texture);
				if (Data->IsVolume())
					Context.RHIUpdateTexture3D(Target, Data->GetMip(), Data->GetRegion3D(),
						Data->GetLayout().RowPitch, Data->GetLayout().DepthPitch, Data->GetData());
				else
					Context.RHIUpdateTexture2D(Target, Data->GetMip(), Data->GetLayer(),
						Data->GetRegion2D(), Data->GetLayout().RowPitch, Data->GetData());
			}
			auto GetOwnedPayloadBytes() const -> size_t { return Data->GetData().size(); }
		};

		struct FSetPreparedShaderParametersCommand
		{
			explicit FSetPreparedShaderParametersCommand(std::shared_ptr<const FRHIShaderParameterBatch> InBatch)
				: Batch(std::move(InBatch)) {}
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.RetainBindings(Batch->GetShader(), Batch->GetParameters());
				ExecutingList.GetComputeContext()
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
				, Parameters(InParameters)
			{
				// Each resolved slot owns one reference, including repeated bindings.
				for (const auto& Parameter : Parameters)
					if (Parameter.Resource) Parameter.Resource->AddRef();
			}

			FSetShaderParametersCommand(const FSetShaderParametersCommand&) = delete;
			auto operator=(const FSetShaderParametersCommand&) -> FSetShaderParametersCommand& = delete;
			~FSetShaderParametersCommand()
			{
				for (const auto& Parameter : Parameters)
					if (Parameter.Resource) Parameter.Resource->Release();
			}

			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				ExecutingList.RetainBindings(Shader.GetReference(), Parameters);
				ExecutingList
					.GetComputeContext()
					.RHISetShaderParameters(Shader.GetReference(), Parameters);
			}

			auto GetOwnedPayloadBytes() const -> size_t
			{
				return Parameters.size_bytes();
			}

			TRefCountPtr<FRHIShader> Shader;
			std::span<const FRHIShaderParameterResource> Parameters;
		};
	};

	namespace
	{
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

	namespace
	{
		std::atomic<const FRHIRenderPassTranslationProbe*> GTranslationProbe = nullptr;
	}

	auto FRHICommandListBase::FCommands::FBeginParallelRenderPassCommand::Execute(FRHICommandListBase& List) -> void
	{
		auto& Pass = *List.Storage->ParallelPassBegin;
		List.Retain(Pass.Info);
		auto& Context = List.GetContext();
		const auto* Probe = GTranslationProbe.load();
		if (Probe && Probe->Report) Pass.Start = std::chrono::steady_clock::now();
		if (Pass.ChildCount >= 2 && GetTaskSchedulerWorkerCount() >= 2 && !(Probe && Probe->bForceSerial)
			&& (Pass.bIndependent || (Pass.Late && Pass.Late->bIndependent)))
			Pass.Native = Context.RHIBeginParallelRenderPass(Pass.Info->Info, Pass.Info->Name);
		if (!Pass.Native) Context.RHIBeginRenderPass(Pass.Info->Info, Pass.Info->Name);
	}

	auto FRHICommandListBase::FCommands::FEndParallelRenderPassCommand::Execute(FRHICommandListBase& List) -> void
	{
		auto& Pass = *List.Storage->Previous->Storage->ParallelPassBegin;
		auto& Context = List.GetContext();
		if (Pass.Native) Context.RHIEndParallelRenderPass(*Pass.Native, Pass.Results);
		else Context.RHIEndRenderPass();
		if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->Report)
		{
			const auto Elapsed = std::chrono::steady_clock::now() - Pass.Start;
			const auto Draws = Pass.Late ? Pass.Late->Get().Draws : Pass.Draws;
			Probe->Report(Pass.Info->Name, Pass.ChildCount, Pass.Results.size(), Draws,
				std::chrono::duration<double, std::micro>(Elapsed).count());
		}
		Pass.Results.clear();
		Pass.Native.reset();
	}

	namespace RHIPrivate
	{
		// Only the submission and active interfaces survive an immediate segment.
		// The command stream and its resources retire with the submitted list.
		struct FImmediateState
		{
			IRHICommandContext* Override = nullptr;
			IRHICommandContext* Submission = nullptr;
			IRHICommandContext* Active = nullptr;
			ERHIPipeline Pipeline = ERHIPipeline::None;
			ERHIPipeline Required = ERHIPipeline::None;

			auto GetSubmissionContext() const -> IRHICommandContext&
			{
				if (Submission) return *Submission;
				if (Override) return *Override;
				check(GDynamicRHI);
				auto* Context = GDynamicRHI->RHIGetDefaultContext();
				check(Context);
				return *Context;
			}

			auto GetQueueContext() const -> IRHICommandContext&
			{
				return Active ? *Active : GetSubmissionContext();
			}
		};

		// One ordered dispatch stream per submission, including attached lists.
		class FTranslationExecutor
		{
		public:
			explicit FTranslationExecutor(FImmediateState& State) : FTranslationExecutor() { Immediate = &State; }

			// A publishing child leaves the current pipe open. A closed pipe instead
			// gates ordered result consumption and the next serial or parent list.
			auto Dispatch(std::span<FRHICommandList*>& Lists,
				const std::shared_ptr<FRHIReplayResources>& Resources) -> Tasks::FTask
			{
				if (bAwaitingSubmit) Submit();
				while (!Lists.empty())
				{
					auto& List = *Lists.front();
					const bool Child = List.bRenderPassChild;
					if (!Chains.empty() && Child != Chains.back().bChild)
					{
						if (auto Closed = CloseChains(); Closed.IsValid()) return Closed;
						continue;
					}
					if (Child && !List.DispatchEvent.IsCompleted())
					{
						if (!Chains.empty() && Chains.back().bParallel) Chains.back().Dispatch();
						return List.DispatchEvent;
					}

					const auto& Storage = *List.Storage;
					const auto& State = !Chains.empty() && !Chains.back().bParallel ? Chains.back().State : *Immediate;
					const bool Parallel = Child ? Pass && Pass->Native
						: AllowParallel && !Storage.ImmediateOwner && Storage.CanTranslatePrimary()
							&& State.GetSubmissionContext().RHICanTranslatePrimary(Storage.PrimaryPass);
					if (!Chains.empty() && Parallel != Chains.back().bParallel)
					{
						if (auto Closed = CloseChains(); Closed.IsValid()) return Closed;
						continue;
					}
					if (Parallel && Chains.empty())
					{
						if (Lists.size() > Capacity)
						{
							Work = std::make_unique<FWork[]>(2 * Lists.size());
							Capacity = Lists.size();
						}
						// Child pipes can start while later recorders are still publishing.
						if (Child) Chains.reserve(Pass->ChildCount);
					}
					ProcessCommandList(List, Parallel, Resources);
					if (!Child && !Parallel)
					{
						Parent = &List;
						Pass = Storage.ParallelPassBegin.get();
					}
					Lists = Lists.subspan(1);
				}
				return CloseChains();
			}

		private:
			auto CloseChains() -> Tasks::FTask
			{
				CloseCurrentChain();
				if (Chains.empty()) return {};

				// Launch all prepared primaries before publishing the dependency.
				// The scheduler controls concurrency independently of chain count.
				for (auto& Chain : Chains) Chain.Dispatch();
				bAwaitingSubmit = true;
				if (Chains.size() == 1) return Chains.front().Pipe.Tail;
				Tasks::FTaskEvent Closed("RHI.TranslateClosed");
				for (const auto& Chain : Chains) Closed.AddPrerequisites(Chain.Pipe.Tail);
				Closed.Trigger();
				return Closed;
			}

			auto Submit() -> void
			{
				if (Chains.front().bChild)
				{
					Pass->Results.reserve(Chains.size());
					for (auto& Chain : Chains) Pass->Results.push_back(std::move(Chain.Finalized.RenderPassChild));
				}
				else
				{
					auto& Owner = Immediate->GetSubmissionContext();
					for (auto& Chain : Chains) Chain.Enqueue(Owner);
				}
				Chains.clear();
				Used = 0;
				PendingLists = 0;
				bAwaitingSubmit = false;
			}

			// With parallel translation disabled there is no benefit to budget splits.
			FTranslationExecutor()
			{
				const auto* Probe = GTranslationProbe.load();
				if (!GDynamicRHI || (Probe && Probe->bForceSerial)) return;
				const auto Count = GetTaskSchedulerWorkerCount();
				if (Count < 2) return;
				AllowParallel = true;
				Budget = Probe ? Probe->MaxCommandsPerTranslate : DefaultMaxCommandsPerTranslate;
			}

			struct FWork
			{
				FRHICommandListBase* List;
				std::atomic<FWork*> Next = nullptr;
			};

			// One dispatcher owns the pending range. A worker can consume a newly
			// published range without a scheduler round trip, even across recording gates.
			struct FTaskPipe
			{
				FWork* First = nullptr;
				FWork* Last = nullptr;
				FWork* Published = nullptr;
				Tasks::FTask Tail;

				auto Append(FWork& Item, FRHICommandListBase* List) -> void
				{
					Item.List = List;
					Item.Next.store(nullptr, std::memory_order_relaxed);
					if (First) Last->Next.store(&Item, std::memory_order_relaxed);
					else First = &Item;
					Last = &Item;
				}

				auto Publish() -> FWork*
				{
					if (!First) return nullptr;
					auto* Start = std::exchange(First, nullptr);
					auto* Previous = std::exchange(Published, Last);
					FWork* Empty = nullptr;
					if (Previous && Previous->Next.compare_exchange_strong(Empty, Start)) return nullptr;
					return Start;
				}
			};

			struct FTranslateState
			{
				FTaskPipe Pipe;
				size_t Commands = 0;
				bool bParallel = false;
				bool bChild = false;

				auto Dispatch() noexcept -> void
				{
					auto* Start = Pipe.Publish();
					if (!Start) return;
					Pipe.Tail = Tasks::Launch("RHI.TranslateJob", [this, Start]() noexcept {
						TGuardValue Executing(GExecutingRHICommands, true);
						for (auto* Item = Start; Item;)
						{
							if (Item->List) Translate(*Item->List);
							else CloseChain();
							// Self marks a drained tail. A later append then starts a new
							// task ordered after this one. Nodes live until the owner joins.
							Item = Item->Next.exchange(Item);
						}
					}, Tasks::Prerequisites(Pipe.Tail));
				}

				// The parent continuation releases the native pass after the child chains join.
				const FRHIParallelRenderPassState* ChildPass = nullptr;
				FDynamicRHI::FRHIFinalizeContextsArgs PipelineStates;
				FDynamicRHI::FRHIFinalizeContextsResult Finalized;
				FImmediateState State;
				size_t PrimaryIndex = 0;
				std::shared_ptr<FRHIReplayResources> Resources;

				auto Translate(FRHICommandListBase& List) -> void
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Batch.Replay");
					if (!Resources && bParallel) Resources = std::make_shared<FRHIReplayResources>();
					List.StorageOwner = Resources;
					List.bParallelTranslate = bParallel;
					List.ChildPass = ChildPass;
					List.GraphicsContextOverride = State.Override;
					List.RequiredPipeline = State.Required;
					List.SubmissionContext = State.Submission;
					List.ActivePipeline = ERHIPipeline::None;
					List.Contexts = std::move(PipelineStates);
					List.Contexts.bRenderPassChild = ChildPass != nullptr;

					if (auto* Previous = List.Storage->Previous)
					{
						// The prefix and its continuation share the exact encoder and GPU scope.
						List.SubmissionContext = Previous->SubmissionContext;
						List.RequiredPipeline = Previous->RequiredPipeline;
						List.ActivePipeline = Previous->ActivePipeline;
						List.GraphicsContext = Previous->GraphicsContext;
						if (List.GraphicsContext) List.AttachStorage(*List.GraphicsContext);
						List.ComputeContext = Previous->ComputeContext;
					}
					else if (List.Storage->ImmediateOwner)
					{
						List.ActivePipeline = State.Pipeline;
						List.ComputeContext = State.Active;
						if (State.Pipeline == ERHIPipeline::Graphics) List.GraphicsContext = State.Active;
						if (State.Pipeline == ERHIPipeline::AsyncCompute) List.AsyncContext = State.Active;
						if (State.Active) List.AttachStorage(*State.Active);
					}
					if (State.Submission) List.AttachStorage(*State.Submission);
					if (List.bRenderPassChild) List.ActivatePipelines(ERHIPipeline::Graphics);
					else if (bParallel)
					{
						if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->OnPrimary)
							Probe->OnPrimary(PrimaryIndex);
						++PrimaryIndex;
					}

					List.Execute();
					if (List.Storage->ImmediateOwner)
					{
						State.Submission = List.SubmissionContext;
						State.Required = List.RequiredPipeline;
						State.Pipeline = List.ActivePipeline;
						State.Active = List.AsyncContext ? List.AsyncContext : List.GraphicsContext;
					}
					else if (!bParallel && List.AsyncContext && State.Required == ERHIPipeline::None)
						List.ActivatePipelines(ERHIPipeline::None);
					PipelineStates = std::move(List.Contexts);
				}

				auto CloseChain() -> void
				{
					// Only independent chains own the lease and native contexts.
					if (bParallel) Resources->Detach();
					if (!PipelineStates.Graphics && !PipelineStates.AsyncCompute) return;
					const bool bChild = PipelineStates.bRenderPassChild;
					Finalized = GDynamicRHI->RHIFinalizeContexts(std::move(PipelineStates));
					require(!PipelineStates.Graphics && !PipelineStates.AsyncCompute);
					require(bool(Finalized.RenderPassChild) == bChild);
				}

				auto Enqueue(IRHICommandContext& Target) -> void
				{
					if (Finalized.Graphics) Target.RHIEnqueuePrimaryTranslation(std::move(Finalized.Graphics));
					if (Finalized.AsyncCompute) Target.RHIEnqueuePrimaryTranslation(std::move(Finalized.AsyncCompute));
				}
			};

			auto ProcessCommandList(FRHICommandListBase& List, bool Parallel,
				const std::shared_ptr<FRHIReplayResources>& Resources) -> void
			{
				auto& Storage = *List.Storage;
				const size_t Count = Storage.GetCommandCount();
				if (StartsChain(Count))
				{
					CloseCurrentChain();
					auto& Chain = Chains.emplace_back();
					Chain.bParallel = Parallel;
					Chain.bChild = List.bRenderPassChild;
					Chain.ChildPass = Chain.bChild && Pass ? Pass->Native.get() : nullptr;
					Chain.PrimaryIndex = PendingLists;
					if (Parallel)
					{
						if (!Chain.bChild) Chain.State.Required = Immediate->Required;
					}
					else
					{
						Chain.Resources = Resources;
						if (Chain.bChild) Chain.State.Override = &Parent->GetContext();
						else Chain.State = *Immediate;
					}
				}
				auto& Chain = Chains.back();
				Chain.Commands = CheckedAddPayloadBytes(Chain.Commands, Count);
				if (Parallel)
				{
					if (!Storage.LogicalUniforms.empty()) GDynamicRHI->RHIPrepareParallelUniforms(Storage.LogicalUniforms);
					Chain.Pipe.Append(Work[Used++], &List);
					++PendingLists;
				}
				else Chain.Translate(List);
			}

			auto CloseCurrentChain() -> void
			{
				if (Chains.empty()) return;
				auto& Chain = Chains.back();
				if (Chain.bParallel)
				{
					Chain.Pipe.Append(Work[Used++], nullptr);
					if (Chain.bChild) Chain.Dispatch();
				}
				else
				{
					Chain.CloseChain();
					if (!Chain.bChild) *Immediate = Chain.State;
					Chains.pop_back();
				}
			}

			auto StartsChain(size_t Next) const -> bool
			{
				if (Chains.empty()) return true;
				const size_t Current = Chains.back().Commands;
				return Budget < 0 || (Budget > 0 && (Current > size_t(Budget) || Next > size_t(Budget) - Current));
			}

			FImmediateState* Immediate = nullptr;
			FRHICommandListBase* Parent = nullptr;
			FRHIAttachedPass* Pass = nullptr;
			bool AllowParallel = false;
			bool bAwaitingSubmit = false;
			int32 Budget = 0;
			std::unique_ptr<FWork[]> Work;
			size_t Used = 0;
			size_t Capacity = 0;
			size_t PendingLists = 0;
			std::vector<FTranslateState> Chains;
		};
	}

	using RHIPrivate::FTranslationExecutor;

	class FRHICommandListExecutor::FState
	{
	public:
		class FBatch
		{
		public:
			explicit FBatch(std::unique_ptr<FRHICommandList> InList)
				: List(std::move(InList))
			{
				List->MarkAdmitted();
			}

			explicit FBatch(Tasks::TTask<FRHICommandList>&& InRecording)
				: Recording(std::move(InRecording)) {}

			FBatch(FBatch&&) noexcept = default;
			auto operator=(FBatch&&) noexcept -> FBatch& = default;
			FBatch(const FBatch&) = delete;
			auto operator=(const FBatch&) -> FBatch& = delete;

			auto GetDispatchPrerequisite() const -> Tasks::FTask
			{
				if (List) return List->Storage->GetDispatchPrerequisite();
				if (Recording.IsCompleted()) return Recording.GetResult().Storage->GetDispatchPrerequisite();
				// A late task owns the list until publication. Extend dispatch, never the recorder.
				return Tasks::Launch("RHI.ResolveRecordedPrerequisites", [Task = Recording] {
					const auto Gate = Task.GetResult().Storage->GetDispatchPrerequisite();
					if (!Gate.IsCompleted()) Tasks::AddNested(Gate);
				}, Tasks::Prerequisites(Recording), Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
			}

			auto GetLateCounts() const -> FRHIChildRecordingCounts::FCounts
			{
				auto& Storage = List->Storage;
				auto Counts = Storage->GetLateCounts();
				if (Recording.IsValid())
				{
					Counts.Commands = CheckedAddPayloadBytes(Counts.Commands, Storage->GetTotalCommands());
					Counts.Bytes = CheckedAddPayloadBytes(Counts.Bytes, Storage->GetPayloadBytes());
				}
				return Counts;
			}

			Tasks::FTask Publication;

			auto Resolve() -> FRHICommandList&
			{
				if (!List)
				{
					require(Recording.IsCompleted());
					auto& Published = Recording.GetResult();
					requiref(Published.IsFinished() && !Published.bRenderPassChild,
						"Async command-list task must publish one finished independent list.");
					List = std::make_unique<FRHICommandList>(std::move(Published));
					List->MarkAdmitted();
				}
				return *List;
			}

			auto GetCommandCount() const -> size_t
			{
				return List ? List->Storage->GetTotalCommands() : 0;
			}

			auto GetPayloadBytes() const -> size_t
			{
				return List ? List->Storage->GetPayloadBytes() : 0;
			}

		private:
			std::unique_ptr<FRHICommandList> List;
			Tasks::TTask<FRHICommandList> Recording;
		};

		class FSubmissionGroup
		{
		public:
			FSubmissionGroup(
				RHIPrivate::FImmediateState& Immediate, ERHISubmitFlags InFlags,
				std::vector<FBatch>&& InBatches)
				: Executor(Immediate)
				, Flags(InFlags)
				, Batches(std::move(InBatches))
				, Resources(Batches.empty() ? nullptr : std::make_shared<FRHIReplayResources>())
			{
				BatchCount = Batches.size();
				for (FBatch& Batch : Batches)
				{
					Batch.Publication = Batch.GetDispatchPrerequisite();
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

			auto BeginReplay() -> bool { return !std::exchange(bStarted, true); }

			auto Translate(FRHIChildRecordingCounts::FCounts& Total) -> Tasks::FTask
			{
				for (;;)
				{
					if (Lists.empty())
					{
						while (NextBatch < BatchCount && Batches[NextBatch].Publication.IsCompleted())
						{
							auto& List = Batches[NextBatch++].Resolve();
							for (auto& Attached : List.Storage->AttachedCmdLists) Lists.push_back(Attached.get());
							Lists.push_back(&List);
						}
						if (Lists.empty()) return NextBatch == BatchCount ? Tasks::FTask{} : Batches[NextBatch].Publication;
						Remaining = Lists;
					}
					auto Gate = Executor.Dispatch(Remaining, Resources);
					if (Gate.IsValid())
					{
						if (!Gate.IsCompleted()) return Gate;
						continue;
					}
					Lists.clear();
					while (FirstBatch < NextBatch)
					{
						auto Batch = std::move(Batches[FirstBatch++]);
						const auto Counts = Batch.GetLateCounts();
						Total.Commands += Counts.Commands;
						Total.Bytes += Counts.Bytes;
					}
				}
			}

			auto ReleaseBatches() -> void
			{
				Batches.clear();
				Resources.reset();
			}

			auto GetStorageOwner() const -> const std::shared_ptr<FRHIReplayResources>& { return Resources; }
			auto GetFlags() const -> ERHISubmitFlags { return Flags; }
			auto GetBatchCount() const -> size_t { return BatchCount; }
			auto GetCommandCount() const -> size_t { return CommandCount; }
			auto GetPayloadBytes() const -> size_t { return PayloadBytes; }

		private:
			FTranslationExecutor Executor;
			bool bStarted = false;
			size_t FirstBatch = 0;
			size_t NextBatch = 0;
			std::vector<FRHICommandList*> Lists;
			std::span<FRHICommandList*> Remaining;
			const ERHISubmitFlags Flags;
			std::vector<FBatch> Batches;
			std::shared_ptr<FRHIReplayResources> Resources;
			size_t BatchCount = 0;
			size_t CommandCount = 0;
			size_t PayloadBytes = 0;
		};

		explicit FState(
			IRHICommandContext* GraphicsContext = nullptr,
			FRHIThread* InRHIThread = nullptr)
			: Immediate{GraphicsContext}
			, RHIThread(InRHIThread)
		{
		}

		std::vector<FBatch> PendingBatches;
		RHIPrivate::FImmediateState Immediate;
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
		, RecordingState(std::exchange(Other.RecordingState, ERecordingState::MovedFrom))
	{
		MoveRecordingState(Other);
	}

	auto FRHICommandListBase::operator=(FRHICommandListBase&& Other) noexcept -> FRHICommandListBase&
	{
		if (this != &Other)
		{
			check(RecordingState == ERecordingState::MovedFrom
				|| (RecordingState == ERecordingState::Recording && Storage && Storage->GetTotalCommands() == 0));
			Storage = std::move(Other.Storage);
			RecordingState = std::exchange(Other.RecordingState, ERecordingState::MovedFrom);
			MoveRecordingState(Other);
		}
		return *this;
	}

	auto FRHICommandListBase::MoveRecordingState(FRHICommandListBase& Other) noexcept -> void
	{
		GraphicsShaders = std::move(Other.GraphicsShaders);
		StaticUniformBuffers = std::move(Other.StaticUniformBuffers);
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
		Other.ActivePipeline = ERHIPipeline::None;
		Other.bHasActiveGraphicsPipelineState = false;
		Other.ActiveComputePipelineState = nullptr;
		Other.DiagnosticRegionDepth = 0;
		Other.ActiveGPUTimingQueries.clear();
		Other.ActiveGPUTimingReservations.clear();
		Other.ActiveTransitions.clear();
		Other.NumRecordedDrawCommands = 0;
	}

	auto FRHICommandListBase::AllocateCommand(size_t Size, size_t Alignment, ECommandAccess Access) -> void*
	{
		checkf(RecordingState == ERecordingState::Recording,
			"RHI commands can only be recorded into a recording command list.");
		check(Storage);
		return Storage->Allocate(Size, Alignment, Access);
	}

	auto FRHICommandListBase::CommitCommand(FRHICommandBase& Command, size_t PayloadSize, size_t OwnedPayloadBytes) -> void
	{
		check(Storage);
		Storage->Commit(Command, PayloadSize, OwnedPayloadBytes);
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
		return Storage ? CheckedAddPayloadBytes(Storage->GetTotalCommands(), Storage->GetLateCounts().Commands) : 0;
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
			FRHIComputeCommandList::operator=(std::move(Other));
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

	auto SetRenderPassTranslationProbe(const FRHIRenderPassTranslationProbe* Probe) -> void
	{
		GTranslationProbe.store(Probe);
	}

	auto FRHIChildRecordingCounts::Get() -> const FCounts&
	{
		// Finishing a recorder can synchronously publish its prerequisites. Never
		// hold the publication lock while waiting for that completion callback.
		if (!Published.load(std::memory_order_acquire)) require(Tasks::Wait(Recordings));
		std::call_once(PublishOnce, [this] {
			Tasks::FTaskEvent Ready("RHI.ChildPrerequisites");
			for (const auto* Child : Children)
			{
				require(Child->IsFinished());
				Counts.Commands = CheckedAddPayloadBytes(Counts.Commands, Child->GetNumRecordedCommands());
				Counts.Draws = CheckedAddPayloadBytes(Counts.Draws, Child->GetNumRecordedDrawCommands());
				Counts.Bytes = CheckedAddPayloadBytes(Counts.Bytes, Child->Storage->GetPayloadBytes());
				bIndependent &= Child->AllowsIndependentTranslation();
				const auto Task = Child->Storage->GetDispatchPrerequisite();
				if (!Task.IsCompleted()) Ready.AddPrerequisites(Task);
			}
			Ready.Trigger();
			Gate = Ready;
			Children.clear();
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
		std::erase_if(PendingDrawCounts, [&](const auto& Entry) {
			if (!Entry->Published.load(std::memory_order_acquire)) return false;
			NumRecordedDrawCommands = CheckedAddPayloadBytes(NumRecordedDrawCommands, Entry->Counts.Draws);
			return true;
		});
		const bool Restricted = std::ranges::all_of(Children, [](const auto& Child) {
			return Child->Storage->bRequireIndependentGraphics;
		});
		size_t Commands = 0, Bytes = 0;
		uint64 Draws = 0;
		std::shared_ptr<FRHIChildRecordingCounts> Late;
		if (Recordings.empty())
		{
			for (const auto& Child : Children)
			{
				require(Child->IsFinished());
				AddDispatchPrerequisite(Child->Storage->GetDispatchPrerequisite());
				Commands = CheckedAddPayloadBytes(Commands, Child->GetNumRecordedCommands());
				Bytes = CheckedAddPayloadBytes(Bytes, Child->Storage->GetPayloadBytes());
				Draws = CheckedAddPayloadBytes(Draws, Child->GetNumRecordedDrawCommands());
			}
			NumRecordedDrawCommands = CheckedAddPayloadBytes(NumRecordedDrawCommands, Draws);
		}
		else
		{
			Late = std::make_shared<FRHIChildRecordingCounts>();
			Late->Recordings = std::move(Recordings);
			for (auto& Child : Children) Late->Children.push_back(Child.get());
			Bytes = sizeof(FRHIChildRecordingCounts) + Late->Recordings.capacity() * sizeof(Tasks::FTask)
				+ Late->Children.capacity() * sizeof(FRHISubCommandList*);
			// Only restricted children can publish individually without a late PSO gate.
			if (!Restricted)
				AddDispatchPrerequisite(Tasks::Launch("RHI.ResolveChildPrerequisites", [Late] {
					Late->Get();
					if (!Late->Gate.IsCompleted()) Tasks::AddNested(Late->Gate);
				}, Late->Recordings, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline));
			Storage->LateCounts.push_back(Late);
			PendingDrawCounts.push_back(Late);
		}

		if (bCompletePass)
		{
			Storage->ParallelPassBegin = std::make_unique<FRHIAttachedPass>();
			auto& Begin = *Storage->ParallelPassBegin;
			Begin.Info = Pass;
			Begin.ChildCount = Children.size();
			Begin.Draws = Draws;
			Begin.Late = Late;
			Begin.bIndependent = Restricted || (!Late && std::ranges::all_of(Children,
				[](const auto& Child) { return Child->AllowsIndependentTranslation(); }));
			RecordCommand<FCommands::FBeginParallelRenderPassCommand>();
		}

		// Split the complete recorder, carrying logical recording state across the pass.
		// Open GPU scopes and diagnostics belong to the continuing parent.
		auto Next = std::make_unique<FRHICommandStorage>();
		Next->ImmediateOwner = Storage->ImmediateOwner;
		Next->AttachedCmdLists = std::move(Storage->AttachedCmdLists);
		Next->DispatchPrerequisites = std::move(Storage->DispatchPrerequisites);
		Next->LateCounts = std::move(Storage->LateCounts);
		Next->AttachedCommands = CheckedAddPayloadBytes(Storage->GetTotalCommands(), Commands);
		Next->AttachedBytes = CheckedAddPayloadBytes(Storage->GetPayloadBytes(), Bytes);
		Next->AttachedBytes = CheckedAddPayloadBytes(Next->AttachedBytes, sizeof(FRHICommandList)
			+ sizeof(FRHICommandStorage) + Children.size() * (sizeof(FRHISubCommandList) + sizeof(FRHICommandStorage)));
		Storage->bIndependentPrimary = Next->bIndependentPrimary = false;
		auto Prefix = std::make_unique<FRHICommandList>(std::move(*this));
		Storage = std::move(Next);
		MoveRecordingState(*Prefix);
		RecordingState = ERecordingState::Recording;
		Prefix->RecordingState = ERecordingState::Finished;
		Prefix->MarkAdmitted();
		Storage->Previous = Prefix.get();
		Storage->AttachedCmdLists.push_back(std::move(Prefix));
		for (auto& Child : Children) Storage->AttachedCmdLists.push_back(std::move(Child));
		if (bCompletePass) RecordCommand<FCommands::FEndParallelRenderPassCommand>();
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
		auto Lease = std::make_shared<FCommands::FGPUSubmissionRecordingLease>();
		Lease->Queue = Desc.Queue;
		// An explicit submission pins its physical queue. Scope any necessary
		// pipeline change to the submission, including the replayed begin/end.
		if (GDynamicRHI)
		{
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			if (Queues.HasIndependentComputeQueue())
			{
				Lease->RequiredPipeline = Desc.Queue == Queues.Compute ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
				if (Lease->RequiredPipeline == ERHIPipeline::AsyncCompute || ActivePipeline == ERHIPipeline::AsyncCompute)
				{
					Lease->PreviousPipeline = ActivePipeline;
					SetActivePipeline(Lease->RequiredPipeline);
				}
			}
		}
		RecordCommand<FCommands::FBeginGPUSubmissionCommand>(std::move(Recorded), ActivePipeline, Lease);
		ActiveGPUSubmissionLease = Lease;
		return Lease->Signal;
	}

	auto FRHICommandListBase::EndGPUSubmission() -> void
	{
		requiref(!ActiveRenderPass && ActiveGPUSubmissionLease, "GPU submission end requires a matching begin outside a render pass.");
		auto Lease = std::static_pointer_cast<FCommands::FGPUSubmissionRecordingLease>(ActiveGPUSubmissionLease);
		if (Lease->PreviousPipeline) SetActivePipeline(*Lease->PreviousPipeline);
		RecordCommand<FCommands::FEndGPUSubmissionCommand>(ActivePipeline, Lease);
		ActiveGPUSubmissionLease.reset();
	}

	auto FRHICommandListBase::ReleaseQueueOwnership(std::shared_ptr<FRHIQueueTransfer> Transfer) -> void
	{
		requiref(Transfer && !ActiveRenderPass, "Queue release requires a transfer outside a render pass.");
		if (ActiveGPUSubmissionLease)
			requiref(std::static_pointer_cast<FCommands::FGPUSubmissionRecordingLease>(ActiveGPUSubmissionLease)->Queue == Transfer->GetSourceQueue(),
				"Queue release must belong to the active GPU submission queue.");
		RecordCommand<FCommands::FQueueOwnershipCommand>(std::move(Transfer), true);
	}

	auto FRHICommandListBase::AcquireQueueOwnership(std::shared_ptr<FRHIQueueTransfer> Transfer) -> void
	{
		requiref(Transfer && !ActiveRenderPass, "Queue acquire requires a transfer outside a render pass.");
		if (ActiveGPUSubmissionLease)
			requiref(std::static_pointer_cast<FCommands::FGPUSubmissionRecordingLease>(ActiveGPUSubmissionLease)->Queue == Transfer->GetDestinationQueue(),
				"Queue acquire must belong to the active GPU submission queue.");
		RecordCommand<FCommands::FQueueOwnershipCommand>(std::move(Transfer), false);
	}

	auto FRHICommandListBase::SwitchPipeline(ERHIPipeline Pipeline) -> ERHIPipeline
	{
		requiref(Pipeline == ERHIPipeline::None || IsSingleRHIPipeline(Pipeline),
			"Only one pipeline may be active at a time.");
		checkf(!ActiveRenderPass, "SwitchPipeline cannot be recorded inside a render pass.");
		if (Pipeline == ERHIPipeline::None)
		{
			GraphicsShaders = {};
			StaticUniformBuffers = {};
		}
		else
		{
			const auto Required = ActiveGPUSubmissionLease
				? std::static_pointer_cast<FCommands::FGPUSubmissionRecordingLease>(ActiveGPUSubmissionLease)->RequiredPipeline
				: ERHIPipeline::None;
			ValidatePipeline(Pipeline, Required);
		}
		const auto Previous = ActivePipeline;
		if (Previous != Pipeline)
		{
			Storage->bIndependentPrimary &= !Storage->PrimaryPass && Pipeline == ERHIPipeline::Graphics;
			RecordCommand<FCommands::FSwitchPipelineCommand, ECommandAccess::Primary>(Pipeline);
			SetActivePipeline(Pipeline);
		}
		return Previous;
	}

	auto FRHICommandListBase::SetActivePipeline(ERHIPipeline Pipeline) -> void
	{
		if (Pipeline == ActivePipeline) return;
		ActivePipeline = Pipeline;
		bHasActiveGraphicsPipelineState = false;
		ActiveComputePipelineState = nullptr;
		ActiveGraphicsPipeline = {};
		ActiveComputePipeline = {};
	}

	auto FRHICommandListBase::BeginDiagnosticRegion(std::string_view Name) -> void
	{
		RecordCommand<FCommands::FBeginDiagnosticRegionCommand>(Name.empty() ? std::string_view("Unnamed") : Name);
		++DiagnosticRegionDepth;
	}

	auto FRHICommandListBase::EndDiagnosticRegion() -> void
	{
		if (DiagnosticRegionDepth == 0)
		{
			RecordInvalidDiagnosticRegion();
			return;
		}
		RecordCommand<FCommands::FEndDiagnosticRegionCommand>();
		--DiagnosticRegionDepth;
	}

	auto FRHICommandListBase::BeginGPUTimingQuery(
		FRHIGPUTimingQuery* Query) -> void
	{
		requiref(Query, "BeginGPUTimingQuery requires a query.");
		requiref(Query->TryReserveRecording(),
			"GPU timing query is already recording or pending.");
		auto Reservation = std::make_shared<FCommands::FGPUTimingRecordingReservation>(Query);
		RecordCommand<FCommands::FBeginGPUTimingQueryCommand>(Reservation);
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
		auto Reservation = std::static_pointer_cast<FCommands::FGPUTimingRecordingReservation>(
			ActiveGPUTimingReservations.back());
		RecordCommand<FCommands::FEndGPUTimingQueryCommand>(std::move(Reservation));
		ActiveGPUTimingQueries.pop_back();
		ActiveGPUTimingReservations.pop_back();
	}

	auto FRHICommandList::BeginRenderPass(const FRHIRenderPassInfo& Info, FName Name) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BeginRenderPass requires an active graphics pipeline while recording.");
		checkf(!ActiveRenderPass,
			"BeginRenderPass cannot be nested while recording.");
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(Info, Name);
		Storage->bIndependentPrimary &= !Storage->PrimaryPass && !Storage->ImmediateOwner;
		Storage->PrimaryPass = &Pass->Info;
		RecordCommand<FCommands::FBeginRenderPassCommand, ECommandAccess::Primary>(Pass);
		ActiveRenderPass = std::move(Pass);
	}

	auto FRHICommandList::EndRenderPass() -> void
	{
		requiref(!bRenderPassChild, "A subcommand list cannot end its parent's render pass.");
		checkf(ActiveRenderPass,
			"EndRenderPass requires a matching BeginRenderPass while recording.");
		RecordCommand<FCommands::FEndRenderPassCommand, ECommandAccess::Primary>();
		ActiveRenderPass.reset();
	}

	auto FRHICommandList::BeginDrawingViewport(FRHIViewport* Viewport, FRHITexture* RenderTargetTexture) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BeginDrawingViewport requires an active graphics pipeline while recording.");
		RecordCommand<FCommands::FBeginDrawingViewportCommand>(Viewport, RenderTargetTexture);
	}

	auto FRHICommandListImmediate::EndDrawingViewport(FRHIViewport* Viewport, bool bPresent, bool bLockToVsync) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"EndDrawingViewport requires an active graphics pipeline while recording.");
		RecordCommand<FCommands::FEndDrawingViewportCommand>(Viewport, bPresent, bLockToVsync);
	}

	auto FRHICommandList::SetGraphicsPipelineState(FRHIGraphicsPipelineState& State) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetGraphicsPipelineState requires an active graphics pipeline while recording.");
		GraphicsShaders = State.GetShaders();
		RecordIndependentGraphicsCommand<FCommands::FSetGraphicsPipelineStateCommand>(State);
		bHasActiveGraphicsPipelineState = true;
		ActiveGraphicsPipeline = {};
	}

	auto FRHIComputeCommandList::SetComputePipelineState(
		FRHIComputePipelineState& State) -> void
	{
		checkf(IsSingleRHIPipeline(ActivePipeline),
			"SetComputePipelineState requires an active pipeline while recording.");
		checkf(!ActiveRenderPass,
			"SetComputePipelineState cannot be recorded inside a render pass.");
		RecordCommand<FCommands::FSetComputePipelineStateCommand>(State);
		ActiveComputePipelineState = &State;
		ActiveComputePipeline = {};
	}
	auto FRHICommandListBase::AddDispatchPrerequisite(Tasks::FTask Task) -> void
	{
		if (Task.IsCompleted()) return;
		// An immediate segment resumes on the same context, even inside an open pass.
		if (Storage->ImmediateOwner) Storage->ImmediateOwner->SealImmediateSegment();
		Storage->DispatchPrerequisites.push_back(std::move(Task));
	}

	auto FRHICommandListBase::RequirePipeline(const std::shared_ptr<FPipelineState>& Pipeline) -> void
	{
		require(IsRecording() && Pipeline);
		const auto& Request = *Pipeline->Compilation;
		if (Request.GetState() == ERHIPipelineState::Ready) return;
		auto Gate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(Request);
		if (Gate.IsValid())
		{
			// The common acquire-then-bind pair shares one prerequisite and validation.
			const auto& Gates = Storage->DispatchPrerequisites;
			if (!Gates.empty() && Gates.back().GetTaskId() == Gate.GetTaskId()) return;
			Pipeline->BoostPriority(EPSOPrecachePriority::Highest);
			AddDispatchPrerequisite(std::move(Gate));
		}
		if (!Request.IsCompute() && ActiveRenderPass && !bRenderPassChild)
			RecordIndependentGraphicsCommand<FCommands::FValidatePipelineCommand>(Request);
		else RecordCommand<FCommands::FValidatePipelineCommand>(Request);
	}
	auto FRHICommandList::SetGraphicsPipelineState(const FGraphicsPipelineStateRef& Pipeline) -> void
	{
		check(Pipeline);
		const auto& Request = *Pipeline->Compilation;
		check(ActivePipeline == ERHIPipeline::Graphics && Request.IsValid() && !Request.IsCompute());
		RequirePipeline(Pipeline);
		RecordIndependentGraphicsCommand<FCommands::FSetCachedPipelineStateCommand>(Request, Pipeline);
		bHasActiveGraphicsPipelineState = true;
		ActiveGraphicsPipeline = Pipeline;
		GraphicsShaders = Pipeline->GetShaders();
	}
	auto FRHIComputeCommandList::SetComputePipelineState(const FComputePipelineStateRef& Pipeline) -> void
	{
		check(Pipeline);
		const auto& Request = *Pipeline->Compilation;
		check(IsSingleRHIPipeline(ActivePipeline) && !ActiveRenderPass && Request.IsCompute());
		check(Request.GetPipelineLayout());
		RequirePipeline(Pipeline);
		RecordCommand<FCommands::FSetCachedPipelineStateCommand>(Request, Pipeline);
		ActiveComputePipelineState = nullptr;
		ActiveComputePipeline = Pipeline;
	}

	auto FRHICommandList::BindVertexBuffer(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BindVertexBuffer requires an active graphics pipeline while recording.");
		RecordIndependentGraphicsCommand<FCommands::FBindVertexBufferCommand>(StreamIndex, VertexBuffer, Offset);
	}

	auto FRHICommandList::BindIndexBuffer(FRHIBuffer* Buffer, uint32 Offset) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BindIndexBuffer requires an active graphics pipeline while recording.");
		RecordIndependentGraphicsCommand<FCommands::FBindIndexBufferCommand>(Buffer, Offset);
	}

	auto FRHIComputeCommandList::TransitionBuffers(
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
		checkf(IsSingleRHIPipeline(ActivePipeline), "Resource barriers require an active pipeline.");
		checkf(!ActiveRenderPass,
			"Buffer transitions cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateBufferTransitions(Transitions);
		checkf(ValidationResult,
			"Invalid RHI buffer transition batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCommands::FBufferTransitionCommand>(Transitions);
	}

	auto FRHIComputeCommandList::TransitionTextures(
		std::span<const FRHITextureTransition> Transitions) -> void
	{
		if (Transitions.empty()) return;
		checkf(IsSingleRHIPipeline(ActivePipeline), "Resource barriers require an active pipeline.");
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
		RecordCommand<FCommands::FTextureTransitionCommand>(Transitions);
	}

	auto FRHIComputeCommandList::AliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void
	{
		checkf(IsSingleRHIPipeline(ActivePipeline), "Resource barriers require an active pipeline.");
		const auto [Before, After] = Barrier;
		requiref(After && Before != After && !ActiveRenderPass,
			"Aliasing requires distinct resources outside render passes.");
		RecordCommand<FCommands::FAliasingBarrierCommand>(Before, After);
	}

	auto FRHIComputeCommandList::BeginTransition(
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
		checkf(IsSingleRHIPipeline(ActivePipeline), "Resource barriers require an active pipeline.");
		ActiveTransitions.push_back(Transition);
		RecordCommand<FCommands::FBeginTransitionCommand>(std::move(Transition));
	}

	auto FRHIComputeCommandList::EndTransition(
		std::shared_ptr<FRHITransition> Transition) -> void
	{
		requiref(Transition && !ActiveRenderPass,
			"Split transition end requires a valid object outside a render pass.");
		const auto It = std::ranges::find(ActiveTransitions, Transition);
		requiref(It != ActiveTransitions.end(),
			"Split transition end requires a matching begin on this command list.");
		checkf(IsSingleRHIPipeline(ActivePipeline), "Resource barriers require an active pipeline.");
		ActiveTransitions.erase(It);
		RecordCommand<FCommands::FEndTransitionCommand>(std::move(Transition));
	}

	auto FRHICommandList::CopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination,
		std::span<const FRHIBufferCopyRegion> Regions) -> void
	{

		if (Regions.empty()) return;
		checkf(ActivePipeline == ERHIPipeline::Graphics, "Copies require an active graphics pipeline.");
		checkf(!ActiveRenderPass, "Buffer copies cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateBufferCopies(Source, Destination, Regions);
		checkf(ValidationResult,
			"Invalid RHI buffer copy batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCommands::FCopyBufferCommand, ECommandAccess::Copy>(Source, Destination, Regions);
	}

	auto FRHICommandList::CopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination,
		std::span<const FRHIBufferTextureCopyRegion> Regions) -> void
	{
		if (Regions.empty()) return;
		checkf(ActivePipeline == ERHIPipeline::Graphics, "Copies require an active graphics pipeline.");
		checkf(!ActiveRenderPass, "Buffer-to-texture copies cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateBufferToTextureCopies(Source, Destination, Regions);
		checkf(ValidationResult,
			"Invalid RHI buffer-to-texture copy batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCommands::FCopyBufferToTextureCommand>(Source, Destination, Regions);
	}

	auto FRHICommandList::CopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination,
		std::span<const FRHIBufferTextureCopyRegion> Regions) -> void
	{
		if (Regions.empty()) return;
		checkf(ActivePipeline == ERHIPipeline::Graphics, "Copies require an active graphics pipeline.");
		checkf(!ActiveRenderPass, "Texture-to-buffer copies cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateTextureToBufferCopies(Source, Destination, Regions);
		checkf(ValidationResult,
			"Invalid RHI texture-to-buffer copy batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCommands::FCopyTextureToBufferCommand>(Source, Destination, Regions);
	}

	auto FRHICommandList::CopyTexture(FRHITexture* Source, FRHITexture* Destination,
		std::span<const FRHITextureCopyRegion> Regions) -> void
	{
		if (Regions.empty()) return;
		checkf(ActivePipeline == ERHIPipeline::Graphics, "Copies require an active graphics pipeline.");
		checkf(!ActiveRenderPass, "Texture copies cannot be recorded inside a render pass.");
#if DO_CHECK
		const auto ValidationResult = ValidateTextureCopies(Source, Destination, Regions);
		checkf(ValidationResult,
			"Invalid RHI texture copy batch: {}", ToString(ValidationResult.error()));
#endif
		RecordCommand<FCommands::FCopyTextureCommand>(Source, Destination, Regions);
	}

	auto FRHICommandList::Draw(const FRHIDrawArguments& Arguments) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"Draw requires an active graphics pipeline while recording.");
		if (Arguments.VertexCount == 0 || Arguments.InstanceCount == 0) return;
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FCommands::FDrawCommand>(Arguments);
		CountRecordedDrawCommand();
	}

	auto FRHICommandList::DrawIndexed(
		const FRHIDrawIndexedArguments& Arguments) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"DrawIndexed requires an active graphics pipeline while recording.");
		if (Arguments.IndexCount == 0 || Arguments.InstanceCount == 0) return;
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FCommands::FDrawIndexedCommand>(Arguments);
		CountRecordedDrawCommand();
	}

	auto FRHICommandList::ValidateIndirectDrawRecording(const char* OperationName,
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

	auto FRHICommandList::CountRecordedDrawCommand() -> void
	{
		if (NumRecordedDrawCommands != std::numeric_limits<uint64>::max())
			++NumRecordedDrawCommands;
	}

	auto FRHICommandList::DrawIndirect(FRHIBuffer* ArgumentBuffer,
		uint64 Offset) -> void
	{
		ValidateIndirectDrawRecording("DrawIndirect", ArgumentBuffer, Offset, sizeof(FRHIDrawIndirectArguments));
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FCommands::FDrawIndirectCommand>(ArgumentBuffer, Offset);
		CountRecordedDrawCommand();
	}

	auto FRHICommandList::DrawIndexedIndirect(FRHIBuffer* ArgumentBuffer,
		uint64 Offset) -> void
	{
		ValidateIndirectDrawRecording("DrawIndexedIndirect", ArgumentBuffer, Offset, sizeof(FRHIDrawIndexedIndirectArguments));
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FCommands::FDrawIndexedIndirectCommand>(ArgumentBuffer, Offset);
		CountRecordedDrawCommand();
	}

	auto FRHICommandList::DrawIndexed(uint32 IndexCount,
		uint32 StartIndexLocation, int32 VertexOffset) -> void
	{
		DrawIndexed({.IndexCount = IndexCount, .FirstIndex = StartIndexLocation,
			.VertexOffset = VertexOffset});
	}

	auto FRHIComputeCommandList::Dispatch(uint32 GroupCountX,
		uint32 GroupCountY, uint32 GroupCountZ) -> void
	{
		checkf(IsSingleRHIPipeline(ActivePipeline),
			"Dispatch requires an active pipeline while recording.");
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
		RecordCommand<FCommands::FDispatchCommand>(GroupCountX, GroupCountY, GroupCountZ);
	}

	auto FRHIComputeCommandList::DispatchIndirect(FRHIBuffer* ArgumentBuffer,
		uint64 Offset) -> void
	{
		require(IsRecording());
		requiref(IsSingleRHIPipeline(ActivePipeline), "DispatchIndirect requires an active pipeline.");
		requiref(!ActiveRenderPass, "DispatchIndirect has invalid render-pass placement.");
		requiref(ActiveComputePipelineState || bool(ActiveComputePipeline), "DispatchIndirect requires an active pipeline state.");
		const FRHICapabilities* Capabilities = GDynamicRHI
			? GDynamicRHI->RHIGetCapabilities() : nullptr;
		const auto Validation = ValidateIndirectArgumentBuffer(ArgumentBuffer, Offset,
			sizeof(FRHIDispatchIndirectArguments), Capabilities
				&& Capabilities->bSupportsIndirectDispatch);
		requiref(Validation.has_value(), "Invalid indirect arguments: {}", ToString(Validation.error()));
		RecordCommand<FCommands::FDispatchIndirectCommand>(ArgumentBuffer, Offset);
	}

	auto FRHICommandList::SetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetViewport requires an active graphics pipeline while recording.");
		RecordIndependentGraphicsCommand<FCommands::FSetViewportCommand>(MinX, MinY, MinZ, MaxX, MaxY, MaxZ);
	}

	auto FRHICommandList::SetScissor(float MinX, float MinY, float Width, float Height) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetScissor requires an active graphics pipeline while recording.");
		RecordIndependentGraphicsCommand<FCommands::FSetScissorCommand>(MinX, MinY, Width, Height);
	}

	auto FRHICommandList::SetDepthBias(float ConstantFactor, float Clamp,
		float SlopeFactor) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetDepthBias requires an active graphics pipeline while recording.");
		checkf(std::isfinite(ConstantFactor) && std::isfinite(Clamp)
			&& std::isfinite(SlopeFactor),
			"SetDepthBias requires finite values.");
		RecordIndependentGraphicsCommand<FCommands::FSetDepthBiasCommand>(ConstantFactor, Clamp, SlopeFactor);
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
		RecordCommand<FCommands::FBufferWriteCommand>(TRefCountPtr<FRHIBuffer>(Buffer), Offset, std::move(Data));
	}

	auto FRHICommandListBase::InitializeTexture(FRHITexture* Texture) -> void
	{
		RecordCommand<FCommands::FInitializeTextureCommand>(Texture);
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
		RecordCommand<FCommands::FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(Texture), std::move(Data));
	}

	auto FRHICommandListBase::UpdateTexture3D(FRHITexture* Texture,
		std::shared_ptr<const FRHITextureUploadData> Data) -> void
	{
		require(Texture && Data && Data->IsVolume() && Texture->GetFormat() == Data->GetFormat());
		require(ValidateTexture3DUpdate(GetTextureUploadDesc(*Texture), Data->GetMip(),
			Data->GetRegion3D(), Data->GetLayout().RowPitch, Data->GetLayout().DepthPitch).has_value());
		RecordCommand<FCommands::FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(Texture), std::move(Data));
	}

	auto FRHIComputeCommandList::PushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void
	{
		require(IsRecording());
		checkf(IsSingleRHIPipeline(ActivePipeline),
			"PushConstants requires an active pipeline while recording.");
		checkf(ActivePipeline != ERHIPipeline::AsyncCompute
			|| StageFlags == EShaderStageFlags::Compute,
			"Compute push constants require compute-only stage visibility.");
		check(Size == 0 || Data);
		const auto Bytes = std::span(static_cast<const std::byte*>(Data), Size);
		RecordIndependentGraphicsCommand<FCommands::FPushConstantsCommand>(StageFlags, Offset, Storage->CopyArray(Bytes));
	}

	auto FRHIComputeCommandList::SetShaderParameters(FRHIShader* InShader, std::span<const FRHIShaderParameterResource> InResourceParameters) -> void
	{
		require(IsRecording());
		checkf(IsSingleRHIPipeline(ActivePipeline),
			"SetShaderParameters requires an active pipeline while recording.");
		checkf(ActivePipeline != ERHIPipeline::AsyncCompute || (InShader
			&& InShader->GetFrequency() == EShaderFrequency::Compute),
			"Compute shader parameters require a compute shader.");
		auto CanonicalParameters = Storage->CopyArray(InResourceParameters);
		if (!CanonicalizeShaderParameters(CanonicalParameters)) return;
		if (bRenderPassChild || (ActiveRenderPass && Storage->bIndependentPrimary)) Storage->TrackBindings(CanonicalParameters);
		else Storage->bIndependentPrimary = false;
		RecordIndependentGraphicsCommand<FCommands::FSetShaderParametersCommand>(InShader, CanonicalParameters);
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

	auto FRHICommandList::UsesGraphicsStaticSlot(ERHIUniformBufferStaticSlot Slot) const -> bool
	{
		return bHasActiveGraphicsPipelineState && std::ranges::any_of(GraphicsShaders,
			[Slot](const auto& Shader) { return Shader && Shader->GetStaticSlotLayout().Slot == Slot; });
	}

	auto FRHICommandList::ApplyGraphicsStaticSlots() -> void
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

	auto FRHIComputeCommandList::SetStaticUniformBufferNativeView(ERHIUniformBufferStaticSlot Slot, FRHIStorageBufferRange View) -> bool
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		if (View.Buffer && (!View.Size || View.Offset % sizeof(uint32) || View.Offset > View.Buffer->GetSize()
			|| View.Size > View.Buffer->GetSize() - View.Offset)) return false;
		StaticUniformBuffers[static_cast<size_t>(Slot)] = {.NativeView = View, .NativeOwner = View.Buffer};
		return true;
	}

	auto FRHIComputeCommandList::SetStaticUniformBuffer(ERHIUniformBufferStaticSlot Slot, FRHIUniformBuffer* Uniform) -> void
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		StaticUniformBuffers[static_cast<size_t>(Slot)] = {Uniform, 0};
	}
	auto FRHIComputeCommandList::SetUniformBufferDynamicOffset(ERHIUniformBufferStaticSlot Slot, uint64 ByteOffset) -> void
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		auto& Binding = StaticUniformBuffers[static_cast<size_t>(Slot)];
		require(Binding.Uniform);
		Binding.ByteOffset = ByteOffset;
	}
	auto FRHIComputeCommandList::GetStaticUniformBuffer(ERHIUniformBufferStaticSlot Slot) const -> const FRHIStaticUniformBufferBinding&
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		return StaticUniformBuffers[static_cast<size_t>(Slot)];
	}

	auto FRHIComputeCommandList::SetPreparedShaderParameters(std::shared_ptr<const FRHIShaderParameterBatch> Batch) -> void
	{
		checkf(Batch && IsSingleRHIPipeline(ActivePipeline),
			"Prepared shader parameters require a batch and an active pipeline.");
		checkf(ActivePipeline != ERHIPipeline::AsyncCompute || Batch->GetShader()->GetFrequency() == EShaderFrequency::Compute,
			"Compute shader parameters require a compute shader.");
		if (bRenderPassChild || (ActiveRenderPass && Storage->bIndependentPrimary)) Storage->TrackBindings(Batch->GetParameters());
		else Storage->bIndependentPrimary = false;
		RecordIndependentGraphicsCommand<FCommands::FSetPreparedShaderParametersCommand>(std::move(Batch));
	}

	FRHICommandListImmediate::FRHICommandListImmediate(
		FRHICommandListExecutor& InExecutor)
		: Executor(&InExecutor)
		, LockState(std::make_unique<FLockState>())
	{
		Storage->ImmediateOwner = &InExecutor;
	}

	FRHICommandListImmediate::~FRHICommandListImmediate() = default;

	auto FRHICommandListImmediate::Get() -> FRHICommandListImmediate&
	{
		return GCommandListExecutor.GetImmediateCommandList();
	}

	auto FRHICommandListImmediate::QueueCommandList(FRHICommandList&& CommandList) -> void
	{ Executor->QueueCommandList(std::move(CommandList)); }

	auto FRHICommandListImmediate::QueueAsyncCommandList(Tasks::TTask<FRHICommandList>&& Recording) -> void
	{
		require(Recording.IsValid() && !ActiveRenderPass && ActiveGPUTimingQueries.empty());
		Executor->SealImmediateSegment();
		Executor->State->PendingBatches.emplace_back(std::move(Recording));
	}

	auto FRHICommandListImmediate::DispatchToRHIThread() -> uint64
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.DispatchToRHIThread");
		return Executor->Submit(ERHISubmitFlags::None);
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
		Executor->Submit(SubmitFlags);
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
			RecordCommand<FCommands::FBufferMappedWriteCommand>(std::move(Pending->Buffer),
				Pending->Offset, Pending->Size, std::move(Pending->MappedWrite));
			return;
		}
		RecordCommand<FCommands::FBufferWriteCommand>(std::move(Pending->Buffer), Pending->Offset,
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
					Texture, MipIndex, ArraySlice, OutData);
			});
		return bSucceeded;
	}

	auto FRHICommandListBase::EnqueueTextureReadback(FRHITexture* Texture,
		uint32 MipIndex, uint32 ArraySlice, std::shared_ptr<FRHITextureReadback> Request) -> std::shared_ptr<FRHITextureReadback>
	{
		if (!Request) Request = std::make_shared<FRHITextureReadback>();
		RecordCommand<FCommands::FTextureReadbackCommand>(TRefCountPtr<FRHITexture>(Texture), MipIndex, ArraySlice, Request->BeginCopy());
		return Request;
	}

	auto FRHICommandListBase::PollTextureReadbacks() -> void { PollReadbacks(); }
	auto FRHICommandListBase::PollReadbacks() -> void { RecordCommand<FCommands::FPollReadbacksCommand>(); }
	auto FRHICommandListBase::EnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 NumBytes, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void
	{
		require(Request);
		if (!Source || Offset >= Source->GetSize() || !EnumHasAnyFlags(Source->GetUsage(), EBufferUsageFlags::SourceCopy)) { Request->Fail(); return; }
		if (!NumBytes) NumBytes = Source->GetSize() - Offset;
		if (!NumBytes || NumBytes > Source->GetSize() - Offset || Offset % 4 || NumBytes % 4) { Request->Fail(); return; }
		RecordCommand<FCommands::FBufferReadbackCommand>(TRefCountPtr<FRHIBuffer>(Source), Offset, NumBytes, std::move(Request));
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

	auto FRHICommandListExecutor::QueueCommandList(FRHICommandList&& CommandList) -> void
	{
		checkf(!CommandListImmediate.ActiveRenderPass,
			"QueueCommandList cannot split an active immediate render pass.");
		checkf(CommandListImmediate.ActiveGPUTimingQueries.empty(),
			"QueueCommandList cannot split an active immediate GPU timing query.");
		if (!CommandList.IsFinished() || CommandList.bRenderPassChild)
		{
			RHITerminateOnFailure("QueueCommandList", "Command list is not finished or is a render-pass child");
		}
		if (CommandList.Storage->GetTotalCommands() == 0)
		{
			CommandList.MarkAdmitted();
			return;
		}
		SealImmediateSegment();
		State->PendingBatches.emplace_back(std::make_unique<FRHICommandList>(std::move(CommandList)));
	}

	auto FRHICommandListExecutor::SealImmediateSegment() -> void
	{
		if (CommandListImmediate.Storage->GetTotalCommands() == 0)
		{
			return;
		}
		// Move the entire recorded stream. Only the producer's logical state
		// continues across a segment boundary, including open passes and late draw counts.
		auto Next = std::make_unique<FRHICommandStorage>();
		Next->ImmediateOwner = this;
		auto Segment = std::make_unique<FRHICommandList>(std::move(static_cast<FRHICommandList&>(CommandListImmediate)));
		CommandListImmediate.Storage = std::move(Next);
		CommandListImmediate.MoveRecordingState(*Segment);
		CommandListImmediate.RecordingState = FRHICommandListBase::ERecordingState::Recording;
		Segment->RecordingState = FRHICommandListBase::ERecordingState::Finished;
		State->PendingBatches.emplace_back(std::move(Segment));
	}

	auto FRHICommandListExecutor::Submit(ERHISubmitFlags SubmitFlags)
		-> uint64
	{
		const uint64 Serial = Dispatch(SubmitFlags);
		if (EnumHasAnyFlags(SubmitFlags, ERHISubmitFlags::FlushRHIThread)) WaitForSerial(Serial);
		return Serial;
	}

	auto FRHICommandListExecutor::SubmitBeginFrame() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.BeginFrame.Dispatch");
		Submit(ERHISubmitFlags::BeginFrame);
	}

	auto FRHICommandListExecutor::SubmitEndFrame() -> void
	{
		Submit(ERHISubmitFlags::EndFrame | ERHISubmitFlags::DeleteResources);
	}

	auto FRHICommandListExecutor::SubmitFence(ERHISubmitFlags SubmitFlags) -> FRHICommandListFence
	{
		return FRHICommandListFence(*this, Submit(SubmitFlags));
	}

	auto FRHICommandListExecutor::Dispatch(ERHISubmitFlags SubmitFlags) -> uint64
	{
		if (CommandListImmediate.HasOpenBufferLocks()
			|| CommandListImmediate.ActiveRenderPass
			|| !CommandListImmediate.ActiveGPUTimingQueries.empty())
		{
			RHITerminateOnFailure("RHI submission", "InvalidCommandList");
		}
		SealImmediateSegment();

		const bool bHasOrderedEvent = EnumHasAnyFlags(
			SubmitFlags,
			ERHISubmitFlags::SubmitToGPU
				| ERHISubmitFlags::DeleteResources
				| ERHISubmitFlags::EndFrame
				| ERHISubmitFlags::BeginFrame);
		if (State->PendingBatches.empty() && !bHasOrderedEvent) return GetLastSubmittedSerial();

		auto SubmissionGroup = std::make_shared<FState::FSubmissionGroup>(
			State->Immediate, SubmitFlags, std::move(State->PendingBatches));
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
		auto Translate = [this, SubmissionGroup]() -> Tasks::FTask {
			auto& Group = *SubmissionGroup;
			TGuardValue Executing(GExecutingRHICommands, true);
			if (State->RHIThread)
			{
				CheckRHIThread();
			}
			const auto ReplayStart = std::chrono::steady_clock::now();
			if (Group.BeginReplay() && EnumHasAnyFlags(Group.GetFlags(), ERHISubmitFlags::BeginFrame))
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.BeginFrame.Replay");
				const FRHIBeginFrameArgs BeginFrameArgs{
					.FrameNumber = State->FrameNumber.load(std::memory_order_acquire)
				};
				if (State->Immediate.Override != nullptr)
				{
					auto& Context = State->Immediate.GetSubmissionContext();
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
			FReplayStorageScope StorageOwnerScope{Group.GetStorageOwner()};
			Tasks::FTask Gate;
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Commands.Replay");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("commands={}", Group.GetCommandCount()));
				FRHIChildRecordingCounts::FCounts Late;
				Gate = Group.Translate(Late);
				State->RecordedCommandCount.fetch_add(Late.Commands, std::memory_order_relaxed);
				State->RecordedPayloadBytes.fetch_add(Late.Bytes, std::memory_order_relaxed);
				if (Late.Bytes && State->RHIThread) State->RHIThread->AccountPublishedPayload(Late.Bytes);
			}
			const auto ReplayEnd = std::chrono::steady_clock::now();
			State->ReplayDurationNanoseconds.fetch_add(
				static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
					ReplayEnd - ReplayStart).count()),
				std::memory_order_relaxed);

			// Only a yielded RHI thread can run unrelated work on these encoders.
			// Inline waits keep the lease attached through ordered submission.
			if (!State->RHIThread || !Gate.IsValid()) StorageOwnerScope.Resources.reset();
			return Gate;
		};

		auto Submit = [this, SubmissionGroup] {
			TGuardValue Executing(GExecutingRHICommands, true);
			auto& Group = *SubmissionGroup;
			FReplayStorageScope StorageOwnerScope{Group.GetStorageOwner()};

			if (EnumHasAnyFlags(Group.GetFlags(), ERHISubmitFlags::SubmitToGPU))
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.SubmitCommands");
				auto& Context = State->Immediate.GetSubmissionContext();
				Context.RHISubmitCommands();
			}
			if (EnumHasAnyFlags(Group.GetFlags(), ERHISubmitFlags::EndFrame))
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.EndFrame.Replay");
				const bool HasOverride = State->Immediate.Override != nullptr;
				check(HasOverride || GDynamicRHI);
				auto* FrameContext = HasOverride ? &State->Immediate.GetSubmissionContext()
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
			if (StorageOwnerScope.Resources)
			{
				StorageOwnerScope.Resources->Detach();
				StorageOwnerScope.Resources.reset();
			}
			Group.ReleaseBatches();
			if (EnumHasAnyFlags(Group.GetFlags(), ERHISubmitFlags::DeleteResources))
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.DeleteDeferredResources");
				DeleteDeferredResources();
			}
		};

		if (State->RHIThread)
		{
			FRHIThreadWork Work;
			Work.Translate = std::move(Translate);
			Work.Execute = std::move(Submit);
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
		// Inline mode has no named owner to resume. Pump the same dependencies
		// synchronously at the caller boundary, outside command execution.
		for (;;)
		{
			auto Gate = Translate();
			if (!Gate.IsValid()) break;
			if (Gate.IsCompleted()) continue;
			if (IsInWorkerThread()) RHITerminateOnFailure("RHI dispatch", "DependencyWaitUnsupported");
			require(Gate.Wait());
		}
		Submit();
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
		if (bFlushRecordedCommands) Submit(ERHISubmitFlags::None);
	}

	auto FRHICommandListExecutor::SubmitContextOperation(std::function<void(IRHICommandContext&)> Operation,
		size_t OwnedPayloadBytes) -> FRHICommandListFence
	{
		check(Operation);
		if (!State->RHIThread)
		{
			Operation(State->Immediate.GetQueueContext());
			return {}; // Inline execution has already completed on the caller.
		}

		FRHIThreadWork Work;
		Work.PayloadBytes = static_cast<uint64>(OwnedPayloadBytes);
		Work.Execute = [this, Operation = std::move(Operation)]() mutable {
			CheckRHIThread();
			Operation(State->Immediate.GetQueueContext());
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
