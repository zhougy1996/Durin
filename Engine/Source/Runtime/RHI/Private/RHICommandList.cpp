#include "RenderTracingPrivate.h"
#include "Backend/RHIShaderBufferBinding.h"
#include "RHITransition.h"
#include "RHITextureReference.h"
#include "PixelFormat.h"
#include "Backend/RHITextureUpload.h"
#include "Backend/RHIDynamicBufferWrite.h"
#include "RHICommandList.h"
#include "Backend/RHICreation.h"
#include "Backend/RHISubmission.h"
#include "Backend/RHIValidation.h"
#include "Backend/RHITransitionResolution.h"
#include "Backend/RHICompletionBackend.h"
#include "Backend/RHIPipelineStateCacheBackend.h"

#include "DynamicRHI.h"
#include "RHIContext.h"
#include "RHIThread.h"
#include "Threading/RunnableThread.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Templates/GuardValue.h"
#include "RHITaskPipe.h"
#include <exception>
#include "Profiling/Profiling.h"

namespace Durin
{
	// Valid only while replaying an executor-owned task. Raw synchronous
	// operations and inline replay keep their immediate acceptance contract.
	struct FSubmissionBoundary
	{
		IRHISubmissionDrain* Owner = nullptr;

		void Drain()
		{
			if (auto* Pending = std::exchange(Owner, nullptr)) Pending->DrainSubmissions();
		}
	};

	static thread_local FSubmissionBoundary* GSubmissionBoundary = nullptr;

	auto RHIRegisterSubmissionDrain(IRHISubmissionDrain& Owner) -> bool
	{
		if (!GSubmissionBoundary) return false;
		if (GSubmissionBoundary->Owner != &Owner) GSubmissionBoundary->Drain();
		GSubmissionBoundary->Owner = &Owner;
		return true;
	}

	static thread_local bool GExecutingRHICommands = false;
	auto IsExecutingRHICommands() -> bool { return GExecutingRHICommands; }
	namespace
	{
		std::atomic<uint64> GInvalidDiagnosticRegionCount = 0;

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

		auto BufferBindingShape(const FRHIBufferViewDesc& Desc) -> EShaderResourceShape
		{
			if (Desc.Type != ERHIBufferViewType::Formatted) return EShaderResourceShape::Buffer;
			const auto& Format = GetPixelFormatInfo(Desc.Format);
			if (Format.Kind != EPixelFormatKind::Integer) return EShaderResourceShape::TexelFloat;
			return Format.bIsSigned ? EShaderResourceShape::TexelInt : EShaderResourceShape::TexelUInt;
		}

		auto TextureBindingShape(const FRHITexture& Texture, const FRHITextureViewDesc& Desc) -> EShaderResourceShape
		{
			using S = EShaderResourceShape;
			const bool MS = Texture.GetNumSamples() > 1;
			switch (Desc.Dimension)
			{
			case ERHITextureViewDimension::Texture2D: return MS ? S::Texture2DMS : S::Texture2D;
			case ERHITextureViewDimension::Texture2DArray: return MS ? S::Texture2DMSArray : S::Texture2DArray;
			case ERHITextureViewDimension::Texture3D: return S::Texture3D;
			case ERHITextureViewDimension::TextureCube: return S::TextureCube;
			case ERHITextureViewDimension::TextureCubeArray: return S::TextureCubeArray;
			}
			return S::Unknown;
		}

		auto CanonicalizeShaderParameters(const FRHIShader& Shader,
			std::span<FRHIShaderParameterResource> Parameters,
			bool bFallible = false) -> bool
		{
			auto Fail = [bFallible](const char* Message) -> bool {
				if (!bFallible) requiref(false, "{}", Message);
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
					if (!Parameter.Resource) return Fail("Uniform resource member has no resource.");
				}
				if (!Parameter.Resource) continue;
				auto MatchesSlot = [&](EShaderResourceShape Shape) {
					return Shader.MatchesViewBinding(Parameter.SetIndex, Parameter.BindingIndex, Parameter.ArrayElement, Parameter.Type, Shape);
				};
				if (IsShaderView(Parameter.Resource->GetResourceType()))
				{
					if (!MatchesShaderView(Parameter.Resource, Parameter.Type) || Parameter.Offset || Parameter.Size)
						return Fail("Shader view role, resource kind or explicit range does not match the binding.");
					const auto* View = static_cast<const FRHIView*>(Parameter.Resource);
					const auto& Info = View->GetDesc();
					if (!MatchesSlot(Info.IsBuffer() ? BufferBindingShape(Info.Buffer) : TextureBindingShape(*View->GetTexture(), Info.Texture)))
						return Fail("Shader view does not match the reflected slot, shape or array extent.");
					if (Info.IsBuffer() && !IsTexelBufferBinding(Parameter.Type) && GDynamicRHI)
					{
						const auto* Caps = GDynamicRHI->RHIGetCapabilities();
						if (Caps && ((Caps->MinStorageBufferOffsetAlignment && Info.Buffer.Offset % Caps->MinStorageBufferOffsetAlignment)
							|| (Caps->MaxStorageBufferRange && Info.Buffer.Size > Caps->MaxStorageBufferRange)))
							return Fail("Shader buffer range exceeds native binding limits.");
					}
					continue;
				}
				if (Parameter.Type == ERHIBindingType::Sampler) continue;
				if (Parameter.Type == ERHIBindingType::Texture)
				{
					auto* TextureResource = Parameter.Resource;
					if (TextureResource->GetResourceType() == ERHIResourceType::TextureReference)
					{
						TextureResource = static_cast<FRHITextureReference*>(TextureResource)->GetReferencedTexture_RenderThread();
					}
					if (!TextureResource || TextureResource->GetResourceType() != ERHIResourceType::Texture)
						return Fail("Shader texture binding requires a texture or texture view.");
					auto* Texture = static_cast<FRHITexture*>(TextureResource);
					const auto Info = FRHIViewDesc::CreateTextureSRV().GetViewInfo(Texture);
					if (!Info || !MatchesSlot(TextureBindingShape(*Texture, Info->Texture)))
						return Fail("Shader texture does not support the requested binding.");
					Parameter.Resource = Texture;
					continue;
				}

				if (Parameter.Type == ERHIBindingType::UniformBuffer
					|| Parameter.Type == ERHIBindingType::UniformBufferDynamic)
				{
					if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer)
					{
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
					const bool bView = Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBufferView;
					if (!bView && !IsBufferResource(Parameter.Resource))
						return Fail("Shader buffer binding requires a buffer or buffer view.");
					const auto [Buffer, Range] = ResolveShaderBufferBinding(Parameter);
					const bool bDynamic = Parameter.Type == ERHIBindingType::UniformBufferDynamic;
					const uint64 DynamicOffset = bDynamic ? Parameter.Offset : 0;
					if (Range.Type != ERHIBufferViewType::Uniform || !ValidateBufferViewDesc(Buffer, Range))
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
		if (!CanonicalizeShaderParameters(*InShader, Batch->Parameters, true)) return {};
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
		FRHIReplayResourceView View;

		void RetainOwner(std::shared_ptr<const void> Owner)
		{
			Owners.emplace_back(std::move(Owner));
			View.Owners = std::span(Owners).last(View.Owners.size() + 1);
		}

		auto Detach() -> void
		{
			for (auto* Context : Attached) Context->RHISetReplayResourceView({}, nullptr);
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
		if (Owner && StorageOwner) StorageOwner->RetainOwner(Owner);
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
		// Leaving a serial compute queue hands pending work back to the device.
		if (ActivePipeline == ERHIPipeline::AsyncCompute && Pipeline != ActivePipeline
			&& !bParallelTranslate && !SubmissionContext && RequiredPipeline == ERHIPipeline::None)
			ActiveContext->RHIGetQueueContext(GDynamicRHI->RHIGetQueueCapabilities().Graphics);

		BindContext(Pipeline, Pipeline == ERHIPipeline::None ? nullptr : &ResolveContext(Pipeline));
	}

	auto FRHICommandListBase::BindContext(ERHIPipeline Pipeline, IRHICommandContext* Context) -> void
	{
		ActivePipeline = Pipeline;
		ActiveContext = Context;
		if (Context)
		{
			Context->ExecutingPipeline = Pipeline;
#if ENABLE_RHI_VALIDATION
			Context->GetLowestLevelContext().ExecutingPipeline = Pipeline;
#endif
		}
	}

	auto FRHICommandListBase::GetContext() const -> IRHICommandContext&
	{
		checkf(ActiveContext && ActivePipeline == ERHIPipeline::Graphics, "No active graphics context. Check SwitchPipeline().");
		return *ActiveContext;
	}

	auto FRHICommandListBase::GetComputeContext() const -> IRHIComputeContext&
	{
		checkf(ActiveContext, "No active compute context. Check SwitchPipeline().");
		return *ActiveContext;
	}

	// Queue-scoped operations can run outside pipeline activation.
	auto FRHICommandListBase::GetQueueContext() -> IRHICommandContext&
	{
		if (ActiveContext) return *ActiveContext;
		return ResolveContext(bParallelTranslate && RequiredPipeline != ERHIPipeline::None ? RequiredPipeline : ERHIPipeline::Graphics);
	}

	auto FRHICommandListBase::ResolveContext(ERHIPipeline Pipeline) -> IRHICommandContext&
	{
		if (SubmissionContext) return *SubmissionContext;
		if (TranslationContexts)
		{
			auto& Slot = TranslationContexts->Get(Pipeline);
			if (!Slot.Get())
			{
				Slot = ChildPass ? GDynamicRHI->RHIGetParallelCommandContext(*ChildPass)
					: GDynamicRHI->RHIGetCommandContext(Pipeline);
				require(Slot.Get());
				AttachStorage(*Slot.Get());
			}
			return *Slot.Get();
		}
		check(GraphicsContextOverride || GDynamicRHI);
		auto* Context = GraphicsContextOverride ? GraphicsContextOverride : GDynamicRHI->RHIGetDefaultContext();
		check(Context);
		AttachStorage(*Context);
		if (Pipeline == ERHIPipeline::AsyncCompute)
		{
			Context = Context->RHIGetQueueContext(GDynamicRHI->RHIGetQueueCapabilities().Compute);
			require(Context);
			AttachStorage(*Context);
		}
		return *Context;
	}

	auto FRHICommandListBase::AttachStorage(IRHIComputeContext& Context) -> void
	{
		if (StorageOwner && !std::ranges::contains(StorageOwner->Attached, &Context))
		{
			StorageOwner->Attached.push_back(&Context);
			Context.RHISetReplayResourceView(StorageOwner, &StorageOwner->View);
		}
	}

	struct FReplayStorageScope
	{
		std::shared_ptr<FRHIReplayResources> Resources;
		~FReplayStorageScope() { if (Resources) Resources->Detach(); }
	};

	struct FRHIChildRecordingCounts
	{
		struct FCounts
		{
			size_t Commands = 0, Bytes = 0;
			uint64 Draws = 0;

			auto Add(const FCounts& Part) -> void
			{
				Commands = CheckedAddPayloadBytes(Commands, Part.Commands);
				Bytes = CheckedAddPayloadBytes(Bytes, Part.Bytes);
				Draws = CheckedAddPayloadBytes(Draws, Part.Draws);
			}
		};
		Tasks::FTaskEvent Ready{"RHI.ChildCounts"};
		FCounts Counts;
		bool bIndependent = true;
		auto Get() const -> const FCounts&
		{
			if (!Ready.IsCompleted()) require(Ready.Wait());
			return Counts;
		}
	};

	// The last sibling may publish after earlier lists have already translated.
	struct FRHIChildPublication
	{
		FRHIChildRecordingCounts::FCounts Counts;
		Tasks::FTask Gate;
		bool bIndependent = false;
	};

	// Only serial bindings survive an immediate segment or a parent pass split.
	struct FEncoderState
	{
		IRHICommandContext* Submission = nullptr;
		IRHICommandContext* Active = nullptr;
		ERHIPipeline Pipeline = ERHIPipeline::None;
		ERHIPipeline Required = ERHIPipeline::None;
		IRHICommandContext* Override = nullptr;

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

#if !DURIN_BUILD_SHIPPING
	using namespace RenderTracing;
#endif

	// The first recording restriction is final. Values are also Dispatch wire tags.
	enum class ERestriction : uint8 { None, Immediate, Binding, Mixed, SerialCommand, PassBoundary, Unsupported, Disabled, Empty, Scope };

	// Each split has one continuation. Only complete passes own begin/end and native results.
	struct FRHIAttachedPass
	{
		FEncoderState Encoder;
		FRHIParallelRenderPassRef Info;
		std::unique_ptr<FRHIParallelRenderPassState> Native;
		std::vector<std::unique_ptr<IRHIPlatformRenderPassChild>> Results;
		std::shared_ptr<FRHIChildRecordingCounts> Late;
		size_t ChildCount = 0;
		uint64 Draws = 0;
		bool bChildrenEligible = false;
		bool bParallel = false;
		std::chrono::steady_clock::time_point Start;

		auto CanTranslateChildren() const -> bool
		{
			// Restricted groups can dispatch while Late is still being written.
			return ChildCount >= 2 && (bChildrenEligible || (Late && Late->bIndependent));
		}
	};

	namespace
	{
		std::atomic<const FRHIRenderPassTranslationProbe*> GTranslationProbe = nullptr;
	}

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
		ERestriction Restriction = ERestriction::None;
		bool bHasRasterPass = false;
		bool bHasBufferCopy = false;
		bool bHasBarrier = false;

		auto SetImmediateOwner(FRHICommandListExecutor& Owner) -> void
		{
			ImmediateOwner = &Owner;
			RejectParallelTranslation(ERestriction::Immediate);
		}

		// Recording moves the fence to the last mutation without adding command
		// nodes. Dispatch binds the event owned by the containing serial run.
		FRHICommandBase* LastMutation = nullptr;
#if !DURIN_BUILD_SHIPPING
		// Storage follows the list through moves and survives prefix detach.
		mutable uint64 Identity = 0;
		EMutation LastEffect = EMutation::Explicit;

		auto Id() const -> uint64
		{
			if (!Identity) Identity = NewId();
			return Identity;
		}

		static auto IdOf(const FRHICommandListBase& List) -> uint64 { return List.Storage->Id(); }
#endif
		Tasks::FTaskEvent* MutationFence = nullptr;

		auto RejectParallelTranslation(ERestriction Reason) -> void
		{
			if (Restriction != ERestriction::None) return;
			requiref(!bRequireIndependentGraphics,
				"Independent child recording requires independently replayable graphics commands and bindings.");
			Restriction = Reason;
		}

		auto TrackBindings(bool bInsidePass, std::span<const FRHIShaderParameterResource> Parameters) -> void
		{
			if (Restriction == ERestriction::None &&
				(!bInsidePass || !GDynamicRHI || !GDynamicRHI->RHICanTranslateShaderParameters(Parameters)))
				RejectParallelTranslation(ERestriction::Binding);
		}

		std::vector<std::shared_ptr<FRHIChildRecordingCounts>> LateCounts;
		FRHICommandStorage()
		{
			if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->OnStorage) Probe->OnStorage(1);
		}
		// Only the last segment owns the flat sequence. Chain budgets use local counts.
		std::vector<std::unique_ptr<FRHICommandList>> AttachedCmdLists;
		std::unique_ptr<FRHIAttachedPass> Resume;
		FRHIAttachedPass* Suspend = nullptr; // Borrowed from the next segment.
		size_t AttachedCommands = 0;
		size_t AttachedBytes = 0;
		auto GetTotalCommands() const -> size_t { return CheckedAddPayloadBytes(AttachedCommands, CommandCount); }
		FRHICommandStorage(const FRHICommandStorage&) = delete;
		auto operator=(const FRHICommandStorage&) -> FRHICommandStorage& = delete;

		~FRHICommandStorage()
		{
			DURIN_RENDER_TRACE(RHICmdLists, if (Identity) Emit(EEvent::Retire, {Identity}));
			// A discarded parent still owns recorders until they publish.
			for (const auto& Entry : LateCounts) Entry->Get();
			// Only discarded lists and interrupted replays still have live commands.
			while (Head)
			{
				auto* Command = Head;
				Head = Head->Next;
				std::destroy_at(Command);
			}
			if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->OnStorage) Probe->OnStorage(-1);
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
			return CheckedAddPayloadBytes(CheckedAddPayloadBytes(AttachedBytes, PayloadBytes),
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
				if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->OnBlockBytes)
					Probe->OnBlockBytes(static_cast<int64>(Size));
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
					if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->OnBlockBytes)
						Probe->OnBlockBytes(-static_cast<int64>(Size));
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

#if !DURIN_BUILD_SHIPPING
	void RenderTracing::BeginPass(uint64 Graph, uint32 Index, const FRHICommandListBase& List, std::string_view Name)
	{
		Emit(EEvent::Pass, {Graph, Index, FRHICommandStorage::IdOf(List)}, Name);
	}

	void RenderTracing::TextureBatch(uint64 Graph, uint32 Index, const FRHICommandListBase& List, uint64 Count)
	{
		Emit(EEvent::TextureBatch, {Graph, Index, FRHICommandStorage::IdOf(List), Count});
	}

	void RenderTracing::LinkChild(const FRHICommandListBase& Parent, const FRHICommandListBase& Child)
	{
		Emit(EEvent::Child, {FRHICommandStorage::IdOf(Parent), FRHICommandStorage::IdOf(Child)});
	}
#endif

	auto FRHICommandListBase::Execute() -> void
	{
		// Keep the failed node and the unexecuted suffix owned if execution throws.
		auto ExecuteUntil = [this](FRHICommandBase* End) {
			while (Storage->Head != End)
			{
				auto* Next = Storage->Head->Next;
				Storage->Head->ExecuteAndDestruct(*this);
				if (StorageOwner) StorageOwner->View = {};
				Storage->Head = Next;
			}
		};
		// Split once at the recorded boundary, keeping the draw loop branch-free.
		if (auto* Fence = std::exchange(Storage->MutationFence, nullptr))
		{
			ExecuteUntil(Storage->LastMutation->Next);
			DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Signal, {Storage->Id(), Fence->GetTaskId()}));
			Fence->Trigger();
		}
		ExecuteUntil(nullptr);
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
		};
		struct FEndGPUSubmissionCommand final
		{
			ERHIPipeline Pipeline;
			std::shared_ptr<FGPUSubmissionRecordingLease> Lease;
			auto Execute(FRHICommandListBase& Context) -> void
			{ Context.ExecuteEndGPUSubmission(Lease->Signal, Pipeline); }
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
			auto GetOwnedPayloadBytes() const -> size_t { return sizeof(FRHIParallelRenderPassInfo); }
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
				Context.RHISubmitCommands(Context.RHIFinalizeBeforeBeginDrawingViewport());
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
					Context.RHISubmitCommands(Context.RHIFinalizeForPresent(Target));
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

		static void CheckBarrierScope(const FRHICommandListBase& List)
		{
			requiref(IsSingleRHIPipeline(List.ActivePipeline) && !List.ActiveRenderPass,
				"Resource barriers and publication require an active pipeline outside a render pass.");
		}

		static void CheckTransitions(const FRHICommandListBase& List, std::span<const FRHITransitionInfo> Infos)
		{
			CheckBarrierScope(List);
			const auto Valid = ValidateTransitions(Infos);
			requiref(Valid, "Invalid RHI transition: {}", Valid.error());
		}

		template<typename T>
		struct TAccessCommand
		{
			explicit TAccessCommand(std::span<const T> Entries) : Infos(Entries.begin(), Entries.end())
			{
				Resources.reserve(Entries.size());
				for (const auto& Info : Entries) Resources.emplace_back(Info.GetResource());
			}

			auto GetOwnedPayloadBytes() const -> size_t
			{
				return CheckedAddPayloadBytes(Infos.capacity() * sizeof(T), Resources.capacity() * sizeof(Resources.front()));
			}

			std::vector<T> Infos;
			std::vector<TRefCountPtr<FRHIResource>> Resources;
		};

		struct FTransitionInternalCommand : TAccessCommand<FRHITransitionInfo>
		{
			using TAccessCommand::TAccessCommand;
			void Execute(FRHICommandListBase& List) { Replay(List, false); }

			void Replay(FRHICommandListBase& List, bool Publish)
			{
				for (auto& Resource : Resources) List.Retain(Resource);
				const auto Resolved = RHIPrivate::ResolveTransitions(Infos);
				const auto& Batch = Resolved.empty() ? Infos : Resolved;
				List.GetComputeContext().RHITransition(Batch);
				if (!Publish) return;
				std::vector<FRHITrackedAccessInfo> Access;
				Access.reserve(Batch.size());
				for (const auto& Info : Batch) Access.emplace_back(Info.GetResource(), Info.RequiredAfter, List.GetPipeline());
				List.GetComputeContext().RHISetTrackedAccess(Access);
			}
		};

		struct FTransitionCommand : FTransitionInternalCommand
		{
			using FTransitionInternalCommand::FTransitionInternalCommand;
			void Execute(FRHICommandListBase& List) { Replay(List, true); }
		};

		struct FSetTrackedAccessCommand : TAccessCommand<FRHITrackedAccessInfo>
		{
			using TAccessCommand::TAccessCommand;
			void Execute(FRHICommandListBase& List)
			{
				List.GetComputeContext().RHISetTrackedAccess(Infos);
			}
		};

		template<bool Begin>
		struct TSplitTransitionCommand
		{
			void Execute(FRHICommandListBase& List)
			{
				require(List.OpenTransitions);
				List.Retain(Transition);
				Transition->ExecuteParticipant(List.GetComputeContext(), *List.OpenTransitions, Transition, Begin);
			}
			std::shared_ptr<FRHITransition> Transition;
		};

#if ENABLE_RHI_VALIDATION
		struct FPoolEventCommand
		{
			TRefCountPtr<FRHIResource> Resource;
			RHIValidation::EPoolEvent Event;
			void Execute(FRHICommandListBase& List)
			{
				List.GetQueueContext().RecordValidationPoolEvent(Resource.GetReference(), Event);
			}
		};
#endif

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

		// Both discard paths must capture the outgoing backing before it changes.
		static void ValidateBufferDiscard(IRHICommandContext& Context, FRHIBuffer* Buffer)
		{
#if ENABLE_RHI_VALIDATION
			Context.ValidateAccess({Buffer}, ERHIAccess::Discard, RHIValidation::EAccessCheck::Rename);
#endif
		}

		struct FBufferWriteCommand
		{
			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset;
			std::shared_ptr<const FRHIBufferUploadData> Data;
			bool bDiscard = false;
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				auto& Context = ExecutingList.GetQueueContext();
				if (bDiscard)
				{
					ValidateBufferDiscard(Context, Buffer);
					Buffer->PrepareDiscardWrite(Context);
				}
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
				auto& Context = ExecutingList.GetQueueContext();
				ValidateBufferDiscard(Context, Buffer);
				Write->Commit(Context, ExecutingList.Retain(Buffer), Offset, Size);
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
			bool bNeedsTransition;
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				auto& Context = ExecutingList.GetQueueContext();
				auto* Target = ExecutingList.Retain(Texture);
				if (bNeedsTransition)
				{
					// Standalone uploads leave one uniform layout, even on first use of a mip chain.
					const auto Before = Target->GetTrackedAccess().Access;
					constexpr auto Write = ERHIAccess::TransferWrite;
					const std::array Infos{Before == Write
						? FRHITransitionInfo{Target, {ERHITextureAspect::Color, Data->GetMip(), 1, Data->GetLayer(), 1}, Write, Write}
						: FRHITransitionInfo::Whole(Target, Before, Write)};
					Context.RHITransition(Infos);
					if (Before != Write)
						Context.RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{Target, Write, Context.GetPipeline()}});
				}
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
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.DeleteResourceBatch");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("resources={}", ResourcesToDelete.size()));
				FRHIResource::DeleteResources(ResourcesToDelete);
				ResourcesToDelete.clear();
			}
		}
	}

	auto RHIFlushDeferredResources() -> void
	{
		DeleteDeferredResources();
	}

	auto FRHICommandListBase::FCommands::FBeginParallelRenderPassCommand::Execute(FRHICommandListBase& List) -> void
	{
		auto& Pass = *List.Storage->Suspend;
		List.Retain(Pass.Info);
		auto& Context = List.GetContext();
		const auto* Probe = GTranslationProbe.load();
		if (Probe && Probe->Report) Pass.Start = std::chrono::steady_clock::now();
		if (Pass.bParallel)
		{
			Pass.Native = Context.RHIBeginParallelRenderPass(Pass.Info->Info, Pass.Info->Name);
			require(Pass.Native);
		}
		else Context.RHIBeginRenderPass(Pass.Info->Info, Pass.Info->Name);
	}

	auto FRHICommandListBase::FCommands::FEndParallelRenderPassCommand::Execute(FRHICommandListBase& List) -> void
	{
		auto& Pass = *List.Storage->Resume;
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
		// One ordered dispatch stream per submission, including attached lists.
		class FTranslationExecutor
		{
		public:
			FTranslationExecutor(FEncoderState& State, size_t& InOpenTransitions, bool Threaded, std::atomic<uint64>& Duration)
				: SubmitPipe(Threaded ? FTaskPipe::ETarget::RHIThread : FTaskPipe::ETarget::Caller)
				, Immediate(State), OpenTransitions(InOpenTransitions), bThreaded(Threaded), ReplayDuration(Duration)
			{
				const auto* Probe = GTranslationProbe.load();
				if (!GDynamicRHI || (Probe && Probe->bForceSerial) || GetTaskSchedulerWorkerCount() < 2) return;
				AllowParallel = true;
				Budget = Probe ? Probe->MaxCommandsPerTranslate : DefaultMaxCommandsPerTranslate;
			}

			enum class EScope { Unrestricted, GraphicsSubmission, Serial };

			static auto GetScope(const FRHICommandListBase& Parent) -> EScope
			{
				if (Parent.DiagnosticRegionDepth || !Parent.ActiveGPUTimingQueries.empty()) return EScope::Serial;
				if (!Parent.ActiveGPUSubmissionLease) return EScope::Unrestricted;
				const auto& Lease = *static_cast<const FRHICommandListBase::FCommands::FGPUSubmissionRecordingLease*>(
					Parent.ActiveGPUSubmissionLease.get());
				return GDynamicRHI && Lease.Queue == GDynamicRHI->RHIGetQueueCapabilities().Graphics
					? EScope::GraphicsSubmission : EScope::Serial;
			}

			using FOwner = FRHICommandList::FOwner;

			// Publication owns dispatch. Neither the immediate encoder nor any replayed
			// state is available here, even when dispatch happens to run inline.
			auto Dispatch(std::vector<FOwner>& Lists, FOwner Owner, EScope Scope) const -> void
			{
				auto& List = *Owner;
				requiref(List.IsFinished(), "Cannot dispatch a canceled recording.");
				List.MarkAdmitted();
				for (auto& Attached : std::exchange(List.Storage->AttachedCmdLists, {}))
				{
					// Only the prefix is published. A child writer may still be active.
					if (!Attached->bRenderPassChild)
					{
						auto& Group = *Attached->Storage->Suspend;
						Group.bParallel = AllowParallel && Group.CanTranslateChildren()
							&& GDynamicRHI->RHISupportsParallelRenderPasses();
					}
					Lists.emplace_back(Attached.release());
				}
				List.bParallelTranslate = AllowParallelTranslate(*List.Storage, Scope);
				if (List.bParallelTranslate && Scope == EScope::GraphicsSubmission)
					List.RequiredPipeline = ERHIPipeline::Graphics;
				Lists.push_back(std::move(Owner));
			}

		private:
			auto AllowParallelTranslate(const FRHICommandStorage& List, EScope Scope) const -> bool
			{
				auto Reason = List.Restriction;
				if (Reason == ERestriction::None)
				{
					if (!AllowParallel) Reason = ERestriction::Disabled;
					else if (!List.bHasRasterPass && !List.bHasBufferCopy && !List.bHasBarrier) Reason = ERestriction::Empty;
					else if (Scope == EScope::Serial || (Scope == EScope::GraphicsSubmission && !List.bHasRasterPass))
						Reason = ERestriction::Scope;
					else if (!GDynamicRHI->RHISupportsParallelTranslate()) Reason = ERestriction::Unsupported;
				}
				const bool Parallel = Reason == ERestriction::None;
				DURIN_RENDER_TRACE(RHICmdLists, {
					const auto Work = List.Restriction != ERestriction::None ? EDispatchWork::Serial
						: List.bHasRasterPass ? EDispatchWork::Raster
						: List.bHasBufferCopy || List.bHasBarrier ? EDispatchWork::Transfers : EDispatchWork::Empty;
					Emit(EEvent::Dispatch, {List.Id(), SubmissionId, static_cast<uint64>(Work),
						static_cast<uint64>(Scope), Parallel, static_cast<uint64>(Reason)});
				});
				return Parallel;
			}

			struct FTranslateState
			{
				FTaskPipe TranslatePipe;
#if !DURIN_BUILD_SHIPPING
				uint64 ChainId = 0;
#endif
				Tasks::FTask TranslateEvent;
				size_t Commands = 0;

				// The parent continuation releases the native pass after the child chains join.
				const FRHIParallelRenderPassState* ChildPass = nullptr;
				FDynamicRHI::FRHIFinalizeContextsArgs PipelineStates;
				FDynamicRHI::FRHIFinalizeContextsResult Finalized;
				size_t PrimaryIndex = 0;
				std::shared_ptr<FRHIReplayResources> Resources;

				auto CloseChain() -> void
				{
					Resources->Detach();
					if (!PipelineStates.Graphics.Get() && !PipelineStates.AsyncCompute.Get()) return;
					PipelineStates.bRenderPassChild = ChildPass != nullptr;
					Finalized = GDynamicRHI->RHIFinalizeContexts(std::move(PipelineStates));
					require(!PipelineStates.Graphics.Get() && !PipelineStates.AsyncCompute.Get());
					require(bool(Finalized.RenderPassChild) == (ChildPass != nullptr));
					if (const auto* Probe = GTranslationProbe.load(); !ChildPass && Probe && Probe->OnPrimaryFinalized)
						Probe->OnPrimaryFinalized(PrimaryIndex - 1);
				}
			};

			struct FSerialState
			{
#if !DURIN_BUILD_SHIPPING
				uint64 ChainId = 0;
#endif
				std::shared_ptr<FRHIReplayResources> Resources;
				std::optional<Tasks::FTaskEvent> Mutation;
				std::optional<Tasks::FTaskEvent> ParentReady;
			};

			static auto TranslateSlice(std::span<FOwner> Lists, auto Translate) -> void
			{
				for (auto& Owner : Lists)
				{
					using EList = FRHIRenderPassTranslationProbe::ERetiredList;
					const auto Role = Owner->bRenderPassChild ? EList::Child
						: Owner->Storage->Suspend ? EList::Prefix : EList::Root;
					// Only unconsumed lists need deferred discard. Retire each list before the next one.
					{
						std::unique_ptr<FRHICommandList> List(Owner.release());
						requiref(List->RecordingState != FRHICommandListBase::ERecordingState::Canceled, "Cannot replay a canceled recording.");
						DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Batch.Replay");
						List->ActivePipeline = ERHIPipeline::None;
						Translate(*List);
					}
					if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->OnListRetired)
						Probe->OnListRetired(Role);
				}
			}

			static auto Execute(FRHICommandList& List, const auto& Chain) -> void
			{
				if (List.bRenderPassChild) List.ActivatePipelines(ERHIPipeline::Graphics);
				DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Replay, {Chain.ChainId, List.Storage->Id(), List.Storage->GetCommandCount()}));
				List.Execute();
				DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::ReplayEnd, {Chain.ChainId, List.Storage->Id()}));
			}

			static auto Translate(FRHICommandList& List, FTranslateState& Chain) -> void
			{
				List.StorageOwner = Chain.Resources;
				List.bParallelTranslate = true;
				List.ChildPass = Chain.ChildPass;
				List.TranslationContexts = &Chain.PipelineStates;
				if (!List.bRenderPassChild)
				{
					if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->OnPrimary)
						Probe->OnPrimary(Chain.PrimaryIndex);
					++Chain.PrimaryIndex;
				}

				Execute(List, Chain);
				List.TranslationContexts = nullptr;
			}

			static auto Translate(FRHICommandList& List, FSerialState& Chain, FEncoderState& Encoder) -> void
			{
				const auto& Storage = *List.Storage;
				const auto& Input = Storage.Resume ? Storage.Resume->Encoder : Encoder;
				List.StorageOwner = Chain.Resources;
				List.bParallelTranslate = false;
				List.GraphicsContextOverride = Input.Override;
				List.RequiredPipeline = Input.Required;
				List.SubmissionContext = Input.Submission;
				if (Input.Submission) List.AttachStorage(*Input.Submission);
				if (Storage.Resume || Storage.ImmediateOwner)
				{
					List.BindContext(Input.Pipeline, Input.Active);
					if (Input.Active) List.AttachStorage(*Input.Active);
				}

				Execute(List, Chain);
				if (Storage.Suspend || Storage.ImmediateOwner)
				{
					check(!Storage.Suspend || (List.ActivePipeline == ERHIPipeline::Graphics && List.ActiveContext));
					auto& Output = Storage.Suspend ? Storage.Suspend->Encoder : Encoder;
					Output = {List.SubmissionContext, List.ActiveContext, List.ActivePipeline, List.RequiredPipeline, List.GraphicsContextOverride};
				}
				else if (List.ActivePipeline == ERHIPipeline::AsyncCompute && Encoder.Required == ERHIPipeline::None)
					List.ActivatePipelines(ERHIPipeline::None);
			}

			// A parallel run only coordinates the ordered handoff of its translation chains.
			struct FRun
			{
#if !DURIN_BUILD_SHIPPING
				uint64 RunId = 0;
#endif
				FRHIAttachedPass* Pass = nullptr;
				Tasks::FTask Prerequisite;
				Tasks::FTask Dispatched;
				std::deque<FTranslateState> Chains;
				size_t Published = 0;
			};

			std::deque<FSerialState> SerialStates;
			std::deque<FRun> Runs;

		public:
			auto Retire() -> void
			{
				SerialStates.clear();
				Runs.clear();
			}

#if !DURIN_BUILD_SHIPPING
			uint64 SubmissionId = 0;
			uint64 LastCollection = 0;
#endif
			FRun* OpenPrimary = nullptr;
			Tasks::FTask LastMutation;
			FSubmissionBoundary SubmissionBoundary;
			FTaskPipe SubmitPipe;
			FTaskPipe SingleTranslatePipe{FTaskPipe::ETarget::RHIThread};

			template<typename F>
			auto EnqueueOwner(FTaskPipe& Pipe, const char* Name, const Tasks::FTask& Gate, F Body) -> void
			{
				Pipe.Enqueue(Name, Gate, [this, Body = std::move(Body)](FTaskPipe::FTask& Task) mutable {
					if (bThreaded) CheckRHIThread();
					TGuardValue Scope(GSubmissionBoundary, bThreaded ? &SubmissionBoundary : nullptr);
					TGuardValue Executing(GExecutingRHICommands, true);
					const auto Start = std::chrono::steady_clock::now();
					Body(Task);
					ReplayDuration.fetch_add(static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
						std::chrono::steady_clock::now() - Start).count()), std::memory_order_relaxed);
				});
			}

			auto DispatchChains(std::span<FOwner> Entries,
				const std::shared_ptr<void>& Lifetime, const std::shared_ptr<FRHIReplayResources>& Resources) -> void
			{
				FRHIAttachedPass* PendingPass = nullptr;
				Tasks::FTask ParentBegin;
				while (!Entries.empty())
				{
					const bool Child = Entries.front()->bRenderPassChild;
					auto* Pass = Child ? std::exchange(PendingPass, nullptr) : nullptr;
					require(!Child || Pass);
					const bool Parallel = Child ? Pass->bParallel : Entries.front()->bParallelTranslate;
					size_t Count = 1;
					while (Count < Entries.size() && Entries[Count]->bRenderPassChild == Child
						&& (Child || Entries[Count]->bParallelTranslate == Parallel)) ++Count;
					const auto Lists = Entries.first(Count);
					Entries = Entries.subspan(Count);
					if (OpenPrimary && (Child || !Parallel)) ClosePrimary(Lifetime);
					if (!Parallel)
					{
						if (!Child) PendingPass = Lists.back()->Storage->Suspend;
						ParentBegin = DispatchSerial(Lists, Pass, PendingPass && PendingPass->bParallel, Resources);
						continue;
					}

					if (OpenPrimary)
					{
						Publish(*OpenPrimary, Lists, false, Lifetime);
						continue;
					}
					auto& Run = Runs.emplace_back();
					Run.Pass = Pass;
					Run.Prerequisite = Child ? ParentBegin : LastMutation;
					DURIN_RENDER_TRACE(All, Run.RunId = NewId());
					DURIN_RENDER_TRACE(RHITranslation, BeginRun(Run.RunId, SubmissionId,
						Child ? EMode::Child : EMode::Primary, Run.Prerequisite.GetTaskId()));
					if (!Child)
					{
						OpenPrimary = &Run;
						Publish(Run, Lists, false, Lifetime);
						continue;
					}

					FTaskPipe ChildDispatch;
					bool PendingChild = false;
					ForEachSlice(Lists, [&](auto Slice, const Tasks::FTask& Gate, size_t, bool Last) {
						if (!PendingChild && Gate.IsCompleted()) Publish(Run, Slice, Last, Lifetime);
						else
						{
							PendingChild = true;
							ChildDispatch.Enqueue("RHI.DispatchChild", Gate, [this, Lifetime, &Run, Slice, Last](FTaskPipe::FTask&) {
								if (!Cancelled.load()) Publish(Run, Slice, Last, Lifetime);
							});
						}
					});
					Run.Dispatched = ChildDispatch.Close();
					Collect(Run);
				}
			}

			auto ClosePrimary(const std::shared_ptr<void>& Lifetime) -> void
			{
				if (auto* Run = std::exchange(OpenPrimary, nullptr))
				{
					Publish(*Run, {}, true, Lifetime);
					Collect(*Run);
				}
			}

			auto Collect(FRun& Run) -> void
			{
				// Consume every ready chain in order. Extend at the first gap
				// without resubmitting the prefix or blocking the named thread.
				const auto& Ready = Run.Dispatched.IsValid() ? Run.Dispatched : Run.Chains.front().TranslateEvent;
				IRHICommandSubmission* Submission = nullptr;
				DURIN_RENDER_TRACE(RHISubmission, LastCollection = Run.RunId);
				EnqueueOwner(SubmitPipe, Run.Pass ? "RHI.CollectChildren" : "RHI.SubmitPrimary", Ready,
					[this, &Run, Submission, Next = size_t{}](FTaskPipe::FTask& Task) mutable {
						std::vector<std::unique_ptr<IRHIPlatformCommandBatch>> Batches;
						for (; Next < Run.Chains.size(); ++Next)
						{
							auto& Chain = Run.Chains[Next];
							if (!Chain.TranslateEvent.IsCompleted())
							{
								Task.ExtendTask(Chain.TranslateEvent);
								break;
							}
							DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::Handoff, {SubmissionId, Run.RunId, Chain.ChainId, Next}));
							auto& Result = Chain.Finalized;
							if (Run.Pass)
							{
								Run.Pass->Results.push_back(std::move(Result.RenderPassChild));
								continue;
							}
							if (!Result.Graphics && !Result.AsyncCompute) continue;
							// Seal the serial prefix once, even when this task resumes after a gap.
							if (!Submission)
							{
								auto& Context = Immediate.GetSubmissionContext();
								Submission = &Context.RHIGetCommandSubmission();
								if (auto Prefix = Context.RHIFinalizeLocalCommands())
									Batches.push_back(std::move(Prefix));
							}
							if (Result.Graphics) Batches.push_back(std::move(Result.Graphics));
							if (Result.AsyncCompute) Batches.push_back(std::move(Result.AsyncCompute));
						}
						if (!Batches.empty()) Submission->Submit(Batches);
					});
			}

			auto Cancel() -> void
			{
				for (auto& State : SerialStates)
				{
					if (State.Mutation && !State.Mutation->IsCompleted()) State.Mutation->Trigger();
					if (State.ParentReady && !State.ParentReady->IsCompleted()) State.ParentReady->Trigger();
				}
				for (auto& Run : Runs)
				{
					// An unpublished child run is still behind the failed parent.
					// Its tasks retain the group and observe cancellation before replay.
					if (!Run.Dispatched.IsCompleted()) continue;
					for (auto& Chain : Run.Chains)
						if (!Chain.TranslateEvent.IsCompleted()) require(Chain.TranslateEvent.Wait());
				}
			}

			std::atomic<bool> Cancelled = false;

		private:
			static auto ForEachSlice(std::span<FOwner> Lists, auto Visit) -> void
			{
				for (size_t Begin = 0; Begin < Lists.size();)
				{
					const auto& List = *Lists[Begin];
					auto Gate = List.DispatchEvent;
					size_t End = Lists.size();
					if (List.bRenderPassChild)
					{
						End = Begin + 1;
						while (End < Lists.size() && Lists[End]->DispatchEvent.IsCompleted()) ++End;
					}
					else if (const auto& Resume = List.Storage->Resume; Resume && Resume->Late)
					{
						// Roots are already published. Only the continuation needs child totals.
						Gate = Resume->Late->Ready;
					}
					Visit(Lists.subspan(Begin, End - Begin), Gate, Begin, End == Lists.size());
					Begin = End;
				}
			}

			auto DispatchSerial(std::span<FOwner> Lists, FRHIAttachedPass* Pass, bool BeginsPass,
				const std::shared_ptr<FRHIReplayResources>& Resources) -> Tasks::FTask
			{
				auto& Chain = SerialStates.emplace_back();
				Chain.Resources = Resources;
				DURIN_RENDER_TRACE(All, Chain.ChainId = NewId());
				DURIN_RENDER_TRACE(RHITranslation, BeginRun(Chain.ChainId, SubmissionId, EMode::Serial, 0));
				auto& Pipe = bThreaded && AllowParallel ? SingleTranslatePipe : SubmitPipe;
				// The default encoder must observe all earlier primary handoffs.
				if (&Pipe != &SubmitPipe)
				{
					auto Prior = SubmitPipe.Close();
					DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::Owner, {Chain.ChainId, SubmissionId,
						Prior.GetTaskId(), Prior.IsCompleted(), std::exchange(LastCollection, 0)}));
					Pipe.StartAfter(std::move(Prior));
				}
				if (AllowParallel) BindMutation(Chain, Lists);
				if (BeginsPass && !bThreaded) Chain.ParentReady.emplace("RHI.ParentBegin");
				ForEachSlice(Lists, [&](auto Slice, const Tasks::FTask& Gate, size_t Begin, bool Last) {
					DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::SerialSlice, {Chain.ChainId, Begin,
						Slice.size(), Gate.GetTaskId(), Gate.IsCompleted()}));
					EnqueueOwner(Pipe, "RHI.TranslateSerial", Gate,
						[this, &Chain, Pass, Slice, Last](FTaskPipe::FTask&) {
							TranslateSerial(Chain, Pass, Slice, Last);
						});
				});
				// Nested serial work must finish before handoff and child translation.
				if (bThreaded)
				{
					auto Closed = Pipe.Close();
					DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Parent, {Chain.ChainId, Closed.GetTaskId()}));
					if (&Pipe != &SubmitPipe) SubmitPipe.StartAfter(Closed);
					if (BeginsPass) return Closed;
				}
				else if (BeginsPass)
				{
					DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Parent, {Chain.ChainId, Chain.ParentReady->GetTaskId()}));
					return *Chain.ParentReady;
				}
				return {};
			}

			auto BindMutation(FSerialState& Chain, std::span<FOwner> Lists) -> void
			{
				// Only the last mutation in a contiguous serial run is visible.
				for (const auto& List : Lists | std::views::reverse)
				{
					// Only restricted, mutation-free children can still be recording.
					if (!List->DispatchEvent.IsCompleted()) continue;
					auto& Storage = *List->Storage;
					if (!Storage.LastMutation) continue;
					Storage.MutationFence = &Chain.Mutation.emplace("RHI.MutationFence");
					LastMutation = *Storage.MutationFence;
					DURIN_RENDER_TRACE(RHITranslation, BindMutationFence(Chain.ChainId, Storage.Id(),
						LastMutation.GetTaskId(), Storage.LastEffect));
					break;
				}
			}

			auto TranslateSerial(FSerialState& Chain, FRHIAttachedPass* Pass, std::span<FOwner> Slice, bool Close) -> void
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Commands.Replay");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("commands={}", std::accumulate(Slice.begin(), Slice.end(), size_t{},
					[](size_t Total, const FOwner& List) { return Total + List->Storage->GetCommandCount(); })));
				FReplayStorageScope Scope{Chain.Resources};
				// Only children can arrive in slices. They use the parent graphics context
				// without changing the immediate bindings. Commit only after successful replay.
				auto Encoder = Pass ? FEncoderState{.Override = Pass->Encoder.Active} : Immediate;
				TranslateSlice(Slice, [&](FRHICommandList& List) {
					List.OpenTransitions = &OpenTransitions;
					Translate(List, Chain, Encoder);
				});
				if (Close) DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Finalize, {Chain.ChainId}));
				if (!Pass) Immediate = Encoder;
				if (Close && Chain.ParentReady) Chain.ParentReady->Trigger();
				if (!bThreaded) Scope.Resources.reset();
			}

			auto Publish(FRun& Run, std::span<FOwner> Lists, bool Last, const std::shared_ptr<void>& Lifetime) -> void
			{
				size_t Begin = 0;
				// A delayed recording can extend a live chain. Order only its new
				// slice behind the previous tail, including an empty close on split.
				auto Launch = [&](size_t Stop, bool Close) {
					auto& Chain = Run.Chains.back();
					auto Slice = Lists.subspan(Begin, Stop - Begin);
					DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Slice, {Chain.ChainId, Slice.size(),
						Run.Prerequisite.IsCompleted(), Close}));
					Chain.TranslatePipe.Enqueue("RHI.TranslateJob", Run.Prerequisite,
						[this, Lifetime, &Chain, Slice, Pass = Run.Pass, Close](FTaskPipe::FTask&) noexcept {
							if (Cancelled.load()) return;
							TGuardValue Executing(GExecutingRHICommands, true);
							DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Job, {Chain.ChainId}));
							if (Pass) Chain.ChildPass = Pass->Native.get();
							if (!Chain.Resources) Chain.Resources = std::make_shared<FRHIReplayResources>();
							TranslateSlice(Slice, [&](FRHICommandList& List) { Translate(List, Chain); });
							if (Close)
							{
								Chain.CloseChain();
								DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Finalize, {Chain.ChainId}));
							}
							DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::JobEnd, {Chain.ChainId}));
						});
					if (Close)
					{
						Chain.TranslateEvent = Chain.TranslatePipe.Close();
					}
					Begin = Stop;
				};
				for (size_t Index = Begin; Index < Lists.size(); ++Index)
				{
					const auto Count = Lists[Index]->Storage->GetCommandCount();
					const auto Current = Run.Chains.empty() ? 0 : Run.Chains.back().Commands;
					if (Run.Chains.empty() || Budget < 0
						|| (Budget > 0 && (Current > size_t(Budget) || Count > size_t(Budget) - Current)))
					{
						if (!Run.Chains.empty()) Launch(Index, true);
						auto& Chain = Run.Chains.emplace_back();
						DURIN_RENDER_TRACE(All, Chain.ChainId = NewId());
						DURIN_RENDER_TRACE(RHITranslation, BeginChain(Chain.ChainId, Run.RunId,
							Run.Chains.size() == 1 ? ESplit::First : (Budget < 0 ? ESplit::Forced : ESplit::Budget)));
						Chain.PrimaryIndex = Run.Published + Index;
					}
					auto& Commands = Run.Chains.back().Commands;
					Commands = CheckedAddPayloadBytes(Commands, Count);
				}
				Run.Published += Lists.size();
				Launch(Lists.size(), Last);
			}

			FEncoderState& Immediate;
			size_t& OpenTransitions;
			bool bThreaded;
			std::atomic<uint64>& ReplayDuration;
			bool AllowParallel = false;
			int32 Budget = 0;
		};
	}

	using RHIPrivate::FTranslationExecutor;
	using RHIPrivate::FTaskPipe;

	class FRHICommandListExecutor::FState
	{
	public:
		struct FBatch
		{
			using EScope = FTranslationExecutor::EScope;
			FRHICommandList::FOwner List;
			EScope Scope;
			Tasks::FTask Publication;
			bool bLate = false;

			explicit FBatch(FRHICommandList::FOwner InList, EScope InScope = EScope::Serial)
				: List(std::move(InList)), Scope(InScope) {}

			auto PrepareDispatch(std::vector<Tasks::FTask>& Outstanding) -> void
			{
				// Freeze the charge once. A producer may finish between the two counter reads.
				bLate = !List->DispatchEvent.IsCompleted();
				if (bLate)
				{
					// The writer may still discover children and PSOs. Discard waits only for writers.
					Tasks::FTaskEvent Recordings("RHI.RootRecordings");
					List->PendingRecordings = Recordings;
					Publication = Tasks::Launch("RHI.PublishRoot", [Root = List.get(), Recordings]() mutable {
						for (const auto& Group : Root->Storage->LateCounts) Recordings.AddPrerequisites(Group->Ready);
						if (Root->IsFinished())
							for (const auto& Gate : Root->Storage->DispatchPrerequisites) Tasks::AddNested(Gate);
						// May release the list inline. Do not access it after signaling.
						Recordings.Trigger();
					}, List->DispatchEvent, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
				}
				else if (List->IsFinished()) Publication = List->Storage->GetDispatchPrerequisite();
				List->GatherPendingRecordings(Outstanding);
				if (!Publication.IsCompleted()) Outstanding.push_back(Publication);
			}
		};

		// The queue needs a driver result and late accounting, never the
		// translation graph. Written by the replay tail, read after its join.
		struct FRetirement
		{
			using FClock = std::chrono::steady_clock;
			FSubmissionBoundary Boundary;
			std::shared_ptr<FRHISubmissionAcceptance> Acceptance;
			FClock::time_point Sealed;
			uint64 LateBytes = 0;

			void Complete(FRHIThread& Thread, uint64 SubmissionId)
			{
				TGuardValue Executing(GExecutingRHICommands, true);
				if (LateBytes) Thread.AccountPublishedPayload(LateBytes);
				if (Acceptance)
				{
					const auto Duration = FClock::now() - Sealed;
					Thread.RetireAcceptance(static_cast<uint64>(
						std::chrono::duration_cast<std::chrono::nanoseconds>(Duration).count()));
					if (Acceptance->Failure)
					{
						Boundary.Drain();
						std::rethrow_exception(Acceptance->Failure);
					}
				}
				DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::SubmitEnd, {SubmissionId, 1}));
			}
		};

		class FSubmitState
		{
		public:
			explicit FSubmitState(FState& InOwner)
				: Owner(InOwner)
				, Executor(Owner.Immediate, Owner.OpenTransitions, Owner.RHIThread != nullptr, Owner.ReplayDurationNanoseconds)
				, DispatchPipe(Owner.RHIThread ? FTaskPipe::ETarget::Worker : FTaskPipe::ETarget::Caller)
			{
			}

			auto Begin(const Tasks::FTask& PreviousReplay, bool BeginFrame, bool HasBatches) -> void
			{
				DURIN_RENDER_TRACE(All, Executor.SubmissionId = Completion.GetTaskId());
				DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::Submission, {Executor.SubmissionId, PreviousReplay.GetTaskId(), BeginFrame}));
				Executor.SubmitPipe.StartAfter(PreviousReplay);
				Executor.LastMutation = PreviousReplay;
				if (BeginFrame)
				{
					if (HasBatches && !Owner.RHIThread) Executor.LastMutation = FrameStarted.emplace("RHI.FrameStarted");
					Executor.EnqueueOwner(Executor.SubmitPipe, "RHI.BeginFrame", {}, [this](FTaskPipe::FTask&) {
						DURIN_PROFILE_CPU_ZONE_NAMED("RHI.BeginFrame.Replay");
						const FRHIBeginFrameArgs Args{.FrameNumber = Owner.FrameNumber.load(std::memory_order_acquire)};
						if (Owner.Immediate.Override) Owner.Immediate.GetSubmissionContext().RHIBeginFrame(Args);
						else
						{
							check(GDynamicRHI);
							GDynamicRHI->RHIBeginFrame(Args);
						}
						SignalFrameStart();
					});
					if (Owner.RHIThread) Executor.LastMutation = Executor.SubmitPipe.Close();
				}
			}

			auto Dispatch(const std::shared_ptr<FSubmitState>& Self, std::vector<FBatch> Batches) -> void
			{
				if (Batches.empty()) return;
				const auto Gate = Batches.front().Publication;
				if (!Owner.RHIThread && !Gate.IsCompleted()) Executor.SubmitPipe.Close();
				DispatchPipe.Enqueue("RHI.Dispatch", Gate,
					[Self, Batches = std::move(Batches), First = size_t{}](FTaskPipe::FTask& Task) mutable {
						DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Dispatch");
						// The pipe has satisfied the first gate. Only inspect published recorders.
						size_t End = First;
						size_t Count = 0;
						do
						{
							Count = CheckedAddPayloadBytes(Count, 1 + Batches[End].List->Storage->AttachedCmdLists.size());
							++End;
						} while (End < Batches.size() && Batches[End].Publication.IsCompleted());
						DURIN_PROFILE_CPU_ZONE_TEXT(std::format("lists={}", End - First));
						auto& Lists = Self->PublishedLists.emplace_back();
						Lists.reserve(Count);
						for (; First < End; ++First)
						{
							auto& Batch = Batches[First];
							auto& Storage = *Batch.List->Storage;
							if (Batch.bLate)
								Self->Late.Add({Storage.GetTotalCommands(), Storage.GetPayloadBytes()});
							if (!Storage.LateCounts.empty())
							{
								if (Self->Groups.empty()) Self->Groups = std::move(Storage.LateCounts);
								else Self->Groups.append_range(std::exchange(Storage.LateCounts, {}));
							}
							Self->Executor.Dispatch(Lists, std::move(Batch.List), Batch.Scope);
						}
						Self->Executor.DispatchChains(Lists, Self, Self->Resources);
						if (First < Batches.size())
						{
							// Inline replay can publish the next recording or throw before it finishes.
							if (!Self->Owner.RHIThread) Self->Executor.SubmitPipe.Close();
							Task.ExtendTask(Batches[First].Publication);
						}
					});
				if (!Owner.RHIThread) DispatchPipe.Close();
			}

			auto CloseDispatch(const std::shared_ptr<FSubmitState>& Self) -> Tasks::FTask
			{
				if (!Owner.RHIThread)
				{
					Executor.ClosePrimary(Self);
					return Executor.SubmitPipe.Close();
				}
				if (!BatchCount) return Executor.SubmitPipe.Close();
				DispatchPipe.Enqueue("RHI.CloseSubmission", {}, [Self](FTaskPipe::FTask&) {
					Self->Executor.ClosePrimary(Self);
					if (Self->ReplayReleased)
					{
						// Join nested replay work before sealing. Only acceptance
						// may outlive this submission's replay dependency.
						Self->Executor.SubmitPipe.Close();
						Self->Executor.EnqueueOwner(Self->Executor.SubmitPipe, "RHI.SealReplay", {},
							[Self](FTaskPipe::FTask&) { Self->SealReplay(); });
					}
					const auto Last = Self->Executor.SubmitPipe.Close();
					if (!Last.IsCompleted()) Tasks::AddNested(Last);
				});
				return DispatchPipe.Close();
			}

			auto Retire() -> void
			{
				for (const auto& Group : Groups) Late.Add(Group->Get());
				Groups.clear();
				Executor.Retire();
				PublishedLists.clear();
				Owner.RecordedCommandCount.fetch_add(Late.Commands, std::memory_order_relaxed);
				Owner.RecordedPayloadBytes.fetch_add(Late.Bytes, std::memory_order_relaxed);
				if (Retirement) Retirement->LateBytes = Late.Bytes;
				else if (Late.Bytes && Owner.RHIThread) Owner.RHIThread->AccountPublishedPayload(Late.Bytes);
				Late = {};
			}

			auto SubmitCommands() -> void
			{
				// Render-thread startup and teardown can flush CPU work without a backend.
				if ((Owner.Immediate.Override || GDynamicRHI) && EnumHasAnyFlags(Flags, ERHISubmitFlags::SubmitToGPU)
					&& !EnumHasAnyFlags(Flags, ERHISubmitFlags::EndFrame))
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("RHI.SubmitCommands");
					auto& Context = Owner.Immediate.GetSubmissionContext();
					Context.RHISubmitCommands();
				}
				if (EnumHasAnyFlags(Flags, ERHISubmitFlags::EndFrame))
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("RHI.EndFrame.Replay");
					requiref(!Owner.OpenTransitions, "Frame ended with an open split transition.");
					const bool HasOverride = Owner.Immediate.Override != nullptr;
					check(HasOverride || GDynamicRHI);
					auto* FrameContext = HasOverride ? &Owner.Immediate.GetSubmissionContext()
						: GDynamicRHI->RHIGetDefaultContext();
					if (FrameContext) FrameContext->RHISubmitCommands(FrameContext->RHIFinalizeForEndFrame());
					if (HasOverride) FrameContext->RHIEndFrame();
					else GDynamicRHI->RHIEndFrame();
					const uint64 FrameNumber =
						Owner.FrameNumber.load(std::memory_order_relaxed);
					checkf(FrameNumber != std::numeric_limits<uint64>::max(),
						"RHI executor frame number exhausted.");
					Owner.FrameNumber.store(
						FrameNumber + 1, std::memory_order_release);
				}
			}

			void SealReplay()
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.SealReplay");
				SubmitCommands();
				auto& Result = *Retirement;
				Result.Boundary = std::exchange(Executor.SubmissionBoundary, {});
				if (auto* Backend = Result.Boundary.Owner) Result.Acceptance = Backend->SealSubmissions();

				// All native work now owns its leases, including pending payloads.
				// Drop serial and parallel translation state on the replay owner.
				Resources->Detach();
				Retire();
				Resources.reset();
				if (Result.Acceptance)
				{
					Result.Sealed = FRetirement::FClock::now();
					Owner.RHIThread->TrackAcceptance();
					Tasks::AddNested(Result.Acceptance->Ready);
				}
				else ReplayReleased->AddPrerequisites(Completion);
				ReplayReleased->Trigger();
			}

			auto Submit() -> void
			{
				TGuardValue Executing(GExecutingRHICommands, true);
				Retire();
				{
					TGuardValue Scope(GSubmissionBoundary, Owner.RHIThread ? &Executor.SubmissionBoundary : nullptr);
					FReplayStorageScope StorageOwnerScope{Resources};
					SubmitCommands();
					GSubmissionBoundary = nullptr;
					Executor.SubmissionBoundary.Drain();
				}
				Resources.reset();
				if (EnumHasAnyFlags(Flags, ERHISubmitFlags::DeleteResources))
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("RHI.DeleteDeferredResources");
					DeleteDeferredResources();
				}
				if (GDynamicRHI && !Owner.Immediate.Override
					&& EnumHasAnyFlags(Flags, ERHISubmitFlags::DeleteResources | ERHISubmitFlags::EndFrame))
					GDynamicRHI->RHIProcessDeleteQueue();
				DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::SubmitEnd, {Executor.SubmissionId, 1}));
			}

			auto SignalFrameStart() -> void
			{
				if (FrameStarted) FrameStarted->Trigger();
				FrameStarted.reset();
			}

			// Inline callbacks may throw while later jobs still borrow command lists.
			auto Cancel() -> void
			{
				DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::SubmitEnd, {Executor.SubmissionId, 0}));
				Executor.Cancelled.store(true);
				if (auto* Run = Executor.OpenPrimary)
				{
					auto& Chain = Run->Chains.back();
					Chain.TranslateEvent = Chain.TranslatePipe.Close();
				}
				SignalFrameStart();
				Executor.Cancel();
				requiref(!Owner.OpenTransitions, "Cannot cancel replay with an open split transition.");
				if (Resources) Resources->Detach();
			}

			auto DrainCaller() -> void
			{
				Executor.SubmitPipe.Close();
				if (!Executor.OpenPrimary)
				{
					Retire();
					Resources->Detach();
					Resources = std::make_shared<FRHIReplayResources>();
				}
			}

			std::optional<Tasks::FTaskEvent> ReplayReleased;
			std::shared_ptr<FRetirement> Retirement;
			Tasks::FTaskEvent Completion{"RHI.SubmissionClosed"};
			uint32 BatchCount = 0;
			size_t PayloadBytes = 0;
			ERHISubmitFlags Flags = ERHISubmitFlags::None;
			std::shared_ptr<FRHIReplayResources> Resources = std::make_shared<FRHIReplayResources>();

		private:
			FState& Owner;
			FTranslationExecutor Executor;
			FTaskPipe DispatchPipe;
			std::optional<Tasks::FTaskEvent> FrameStarted;
			// Only DispatchPipe appends. Slices borrow the inner buffers, which stay
			// stable when a later publication grows the outer vector.
			std::vector<std::vector<FRHICommandList::FOwner>> PublishedLists;
			FRHIChildRecordingCounts::FCounts Late;
			std::vector<std::shared_ptr<FRHIChildRecordingCounts>> Groups;
		};

		explicit FState(
			IRHICommandContext* GraphicsContext = nullptr,
			FRHIThread* InRHIThread = nullptr)
			: Immediate{.Override = GraphicsContext}
			, RHIThread(InRHIThread)
		{
#if ENABLE_RHI_VALIDATION
			// Device contexts already own their replay queues. Only wrap a bare external context.
			if (GraphicsContext && RHIValidation::IsEnabled())
			{
				Immediate.Override = &GraphicsContext->GetHighestLevelContext();
				if (Immediate.Override == &GraphicsContext->GetLowestLevelContext())
				{
					OverrideContexts = std::make_unique<RHIValidation::FContextScope>();
					Immediate.Override = OverrideContexts->Get(GraphicsContext);
				}
			}
#endif
		}

		std::vector<FBatch> PendingBatches;
		std::shared_ptr<FSubmitState> SubmitState;
		Tasks::FTask LastCompletion;
		std::vector<Tasks::FTask> Outstanding;

		auto GetLastCompletion() const -> Tasks::FTask
		{
			return RHIThread ? RHIThread->CaptureLastClose() : LastCompletion;
		}

		auto CloseSubmission(ERHISubmitFlags Flags = ERHISubmitFlags::None) -> void
		{
			if (!SubmitState) return;
			auto Closing = std::move(SubmitState);
			Closing->Flags = Flags;
			SubmissionGroupCount.fetch_add(1, std::memory_order_relaxed);
			auto Completion = Closing->Completion;
			if (RHIThread)
			{
				// Frame, flush and deletion operations retain their ordered close.
				Tasks::FTask Replay;
				FRHIThreadWork Work;
				Work.BatchCount = Closing->BatchCount;
				Work.PayloadBytes = Closing->PayloadBytes;
				if (Closing->BatchCount && (Flags == ERHISubmitFlags::None || Flags == ERHISubmitFlags::SubmitToGPU))
				{
					Replay = Closing->ReplayReleased.emplace("RHI.ReplayReleased");
					Closing->Retirement = std::make_shared<FRetirement>();
					Work.Execute = [Result = Closing->Retirement, Thread = RHIThread, Id = Completion.GetTaskId()] {
						Result->Complete(*Thread, Id);
					};
				}
				auto Ready = Closing->CloseDispatch(Closing);
				if (!Replay.IsValid()) Work.Execute = [Closing = std::move(Closing)] { Closing->Submit(); };
				RHIThread->EnqueueAfter(std::move(Work), Ready, std::move(Completion), std::move(Replay));
				return;
			}
			const uint64 Serial = ++LastSubmittedSerial;
			LastCompletion = Completion;
			try
			{
				Closing->CloseDispatch(Closing);
				Closing->Submit();
			}
			catch (...)
			{
				Closing->Cancel();
				Completion.Trigger();
				throw;
			}
			Closing.reset();
			CompletedSerial.store(Serial, std::memory_order_release);
			Completion.Trigger();
		}

#if ENABLE_RHI_VALIDATION
		std::unique_ptr<RHIValidation::FContextScope> OverrideContexts;
#endif
		FEncoderState Immediate;
		// Only the ordered replay owner mutates this count. Dispatches may split a pair.
		size_t OpenTransitions = 0;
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
			require(RecordingState == ERecordingState::MovedFrom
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
		NumRecordedDrawCommands = Other.NumRecordedDrawCommands;
		PendingDrawCounts = std::move(Other.PendingDrawCounts);
		Other.ActivePipeline = ERHIPipeline::None;
		Other.bHasActiveGraphicsPipelineState = false;
		Other.ActiveComputePipelineState = nullptr;
		Other.DiagnosticRegionDepth = 0;
		Other.ActiveGPUTimingQueries.clear();
		Other.ActiveGPUTimingReservations.clear();
		Other.NumRecordedDrawCommands = 0;
	}

	auto FRHICommandListBase::AllocateCommand(size_t Size, size_t Alignment, ECommandAccess Access) -> void*
	{
		requiref(RecordingState == ERecordingState::Recording,
			"RHI commands can only be recorded into a recording command list.");
		check(Storage);
		if (Storage->Restriction == ERestriction::None)
		{
			if (Access == ECommandAccess::Serial)
				Storage->RejectParallelTranslation(ERestriction::SerialCommand);
			else if (Access == ECommandAccess::Graphics)
			{
				if (!bRenderPassChild && !Storage->bHasRasterPass) Storage->RejectParallelTranslation(ERestriction::Mixed);
			}
			else
			{
				if (Access == ECommandAccess::Transfer) Storage->bHasBufferCopy = true;
				if (bRenderPassChild || (Storage->bHasRasterPass && Storage->bHasBufferCopy))
					Storage->RejectParallelTranslation(ERestriction::Mixed);
			}
		}
		return Storage->AllocateBytes(Size, Alignment);
	}

	auto FRHICommandListBase::MarkMutationFence() -> void
	{
		check(Storage->Tail && Storage->Restriction != ERestriction::None);
		Storage->LastMutation = Storage->Tail;
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Explicit);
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

	auto FRHICommandListBase::TryGetNumRecordedCommands() const -> std::optional<size_t>
	{
		if (Storage && std::ranges::any_of(Storage->LateCounts, [](const auto& Group) { return !Group->Ready.IsCompleted(); }))
			return std::nullopt;
		return WaitAndGetNumRecordedCommands();
	}

	auto FRHICommandListBase::TryGetNumRecordedDrawCommands() const -> std::optional<uint64>
	{
		if (std::ranges::any_of(PendingDrawCounts, [](const auto& Group) { return !Group->Ready.IsCompleted(); }))
			return std::nullopt;
		return WaitAndGetNumRecordedDrawCommands();
	}

	auto FRHICommandListBase::WaitAndGetNumRecordedCommands() const -> size_t
	{
		if (!Storage) return 0;
		size_t Commands = Storage->GetTotalCommands();
		for (const auto& Group : Storage->LateCounts)
			Commands = CheckedAddPayloadBytes(Commands, Group->Get().Commands);
		return Commands;
	}

	auto FRHICommandListBase::WaitAndGetNumRecordedDrawCommands() const -> uint64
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

	auto FRHICommandList::CreateRecording() -> std::pair<FOwner, TWriter<FRHICommandList>>
	{
		FOwner Owner(new FRHICommandList);
		Owner->bRootRecording = true;
		Owner->DispatchEvent = Private::FTaskRuntimeAccess::CreateTaskEvent("RHI.CommandList.Recording");
		TWriter<FRHICommandList> Writer(*Owner);
		return {std::move(Owner), std::move(Writer)};
	}

	auto FRHICommandList::GatherPendingRecordings(std::vector<Tasks::FTask>& Out) const -> void
	{
		if (PendingRecordings.IsValid())
		{
			if (!PendingRecordings.IsCompleted()) Out.push_back(PendingRecordings);
		}
		else if (!DispatchEvent.IsCompleted())
		{
			Out.push_back(DispatchEvent);
		}
		else if (Storage)
		{
			for (const auto& Group : Storage->LateCounts)
				if (!Group->Ready.IsCompleted()) Out.push_back(Group->Ready);
		}
	}

	auto FRHICommandList::FRelease::operator()(FRHICommandList* List) const noexcept -> void
	{
		// Classify the release now. A deferred deletion may run after publication
		// on a different thread with no exception in flight.
		Release(List, !List->DispatchEvent.IsCompleted() || std::uncaught_exceptions() != 0);
	}

	void FRHICommandList::FRelease::Release(FRHICommandList* List, bool bAbandoned)
	{
		std::vector<Tasks::FTask> Pending;
		List->GatherPendingRecordings(Pending);
		if (!Pending.empty())
		{
			// A root discarded before admission can still attach writers before it finishes.
			Tasks::Launch("RHI.DiscardRecording", [List, bAbandoned] { Release(List, bAbandoned); }, Pending,
				Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
			return;
		}
		if (bAbandoned && List->IsFinished()) List->RecordingState = ERecordingState::Canceled;
		delete List;
	}

	auto FRHICommandList::PublishRecording() -> void
	{
		if (!DispatchEvent.IsValid()) return;
		DURIN_RENDER_TRACE(RHICmdLists, Emit(IsFinished() ? EEvent::Finish : EEvent::Cancel,
			{Storage->Id(), Storage->DispatchPrerequisites.size(), Storage->GetCommandCount()}));
		if (IsFinished() && bRenderPassChild)
		{
			auto& Child = static_cast<FRHISubCommandList&>(*this);
			if (Child.Publication) *Child.Publication = Child.GetPublication();
		}
		// Inline continuations can destroy this list.
		Private::FTaskRuntimeAccess::TriggerTaskEvent(DispatchEvent);
	}

	auto FRHICommandList::CancelRecording() -> void
	{
		require(IsRecording());
		RecordingState = ERecordingState::Canceled;
		PublishRecording();
	}

	FRHICommandList::FRHICommandList() = default;
	FRHICommandList::~FRHICommandList()
	{
		if (DispatchEvent.IsValid() && !DispatchEvent.IsCompleted()) CancelRecording();
		else if (IsFinished() && !bRenderPassChild && std::uncaught_exceptions() == 0)
			requiref(Storage->GetTotalCommands() == 0, "Finished command list was not submitted.");
	}

	FRHICommandList::FRHICommandList(FRHIComputeCommandList&& Prefix) noexcept
		: FRHIComputeCommandList(std::move(Prefix)) {}

	FRHICommandList::FRHICommandList(FRHICommandList&& Other) noexcept
		: FRHIComputeCommandList(std::move(Other))
	{
		require(!Other.DispatchEvent.IsValid());
	}

	auto FRHICommandList::operator=(FRHICommandList&& Other) noexcept -> FRHICommandList&
	{
		if (this != &Other)
		{
			require(!DispatchEvent.IsValid() && !Other.DispatchEvent.IsValid());
			FRHIComputeCommandList::operator=(std::move(Other));
		}
		return *this;
	}

	auto FRHICommandList::FinishRecording() -> void
	{
		requiref(RecordingState == ERecordingState::Recording,
			"FinishRecording requires a recording regular command list.");
		checkf(!ActiveRenderPass || bRenderPassChild,
			"FinishRecording cannot seal a command list inside a render pass.");
		requiref(!ActiveGPUSubmissionLease, "FinishRecording requires a closed GPU submission.");
		if (DiagnosticRegionDepth != 0) RecordInvalidDiagnosticRegion();
		while (DiagnosticRegionDepth != 0) EndDiagnosticRegion();
		checkf(ActiveGPUTimingQueries.empty(),
			"FinishRecording cannot seal a command list with an open GPU timing query.");
		RecordingState = ERecordingState::Finished;
		PublishRecording();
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
			bExternalTargets |= (ColorRenderTargets[Index] && ColorRenderTargets[Index]->HasExternalBacking())
				|| (ColorResolveTargets[Index] && ColorResolveTargets[Index]->HasExternalBacking());
		}
		DepthStencilRenderTarget = Info.DepthStencilRenderTarget;
		bExternalTargets |= DepthStencilRenderTarget && DepthStencilRenderTarget->HasExternalBacking();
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
		return bRenderPassChild && Storage->Restriction == ERestriction::None;
	}

	auto SetRenderPassTranslationProbe(const FRHIRenderPassTranslationProbe* Probe) -> void
	{
		GTranslationProbe.store(Probe);
	}

	auto FRHISubCommandList::PreparePublication() -> void
	{
		require(!Publication);
		Publication = std::make_shared<FRHIChildPublication>();
	}

	auto FRHISubCommandList::GetPublication() const -> FRHIChildPublication
	{
		return {{Storage->GetTotalCommands(), Storage->GetPayloadBytes(), NumRecordedDrawCommands},
			Storage->GetDispatchPrerequisite(), AllowsIndependentTranslation()};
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
		std::erase_if(PendingDrawCounts, [&](const auto& Entry) {
			if (!Entry->Ready.IsCompleted()) return false;
			NumRecordedDrawCommands = CheckedAddPayloadBytes(NumRecordedDrawCommands, Entry->Counts.Draws);
			return true;
		});
		FRHIChildRecordingCounts::FCounts Counts;
		bool Restricted = true, Independent = true;
		std::vector<Tasks::FTask> Recordings;
		std::vector<std::shared_ptr<const FRHIChildPublication>> Pending;
		size_t Metadata = 0;
		for (const auto& Child : Children)
		{
			require(Child && Child->ActiveRenderPass == Pass);
			Restricted &= Child->Storage->bRequireIndependentGraphics;
			if (Child->Publication) Metadata = CheckedAddPayloadBytes(Metadata, sizeof(FRHIChildPublication));
			if (!Child->DispatchEvent.IsCompleted())
			{
				requiref(bCompletePass && Child->Publication, "A pending child requires an active recording writer.");
				Recordings.push_back(Child->DispatchEvent);
				Pending.push_back(Child->Publication);
				continue;
			}
			require(Child->IsFinished());
			auto Result = Child->Publication ? std::move(*Child->Publication) : Child->GetPublication();
			AddDispatchPrerequisite(std::move(Result.Gate));
			Counts.Add(Result.Counts);
			Independent &= Result.bIndependent;
		}

		std::shared_ptr<FRHIChildRecordingCounts> Late;
		if (Pending.empty())
			NumRecordedDrawCommands = CheckedAddPayloadBytes(NumRecordedDrawCommands, Counts.Draws);
		else
		{
			Late = std::make_shared<FRHIChildRecordingCounts>();
			Late->Counts = std::exchange(Counts, {});
			Late->bIndependent = Independent;
			Metadata = CheckedAddPayloadBytes(Metadata, sizeof(FRHIChildRecordingCounts) + Pending.capacity() * sizeof(Pending.front()));
			auto Publication = Tasks::Launch("RHI.PublishChildCounts", [Late, Pending = std::move(Pending)] {
				for (const auto& Result : Pending)
				{
					Late->Counts.Add(Result->Counts);
					Late->bIndependent &= Result->bIndependent;
					if (!Result->Gate.IsCompleted()) Tasks::AddNested(Result->Gate);
				}
				// Nested PSOs extend dispatch only. Counts are final now.
				Late->Ready.Trigger();
			}, Recordings, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
			if (!Restricted) AddDispatchPrerequisite(std::move(Publication));
			Storage->LateCounts.push_back(Late);
			PendingDrawCounts.push_back(Late);
		}

		auto Next = std::make_unique<FRHICommandStorage>();
		Next->Resume = std::make_unique<FRHIAttachedPass>();
		Storage->Suspend = Next->Resume.get();
		if (bCompletePass)
		{
			auto& Begin = *Storage->Suspend;
			Begin.Info = Pass;
			Begin.ChildCount = Children.size();
			Begin.Draws = Counts.Draws;
			Begin.Late = Late;
			Begin.bChildrenEligible = Restricted || (!Late && Independent);
			RecordCommand<FCommands::FBeginParallelRenderPassCommand>();
		}

		// Split the complete recorder, carrying logical recording state across the pass.
		// Open GPU scopes and diagnostics belong to the continuing parent.
		Next->ImmediateOwner = Storage->ImmediateOwner;
		Next->AttachedCmdLists = std::move(Storage->AttachedCmdLists);
		Next->DispatchPrerequisites = std::move(Storage->DispatchPrerequisites);
		Next->LateCounts = std::move(Storage->LateCounts);
		Next->AttachedCommands = CheckedAddPayloadBytes(Storage->GetTotalCommands(), Counts.Commands);
		Next->AttachedBytes = CheckedAddPayloadBytes(Storage->GetPayloadBytes(), CheckedAddPayloadBytes(Counts.Bytes, Metadata));
		Next->AttachedBytes = CheckedAddPayloadBytes(Next->AttachedBytes, sizeof(FRHICommandList)
			+ sizeof(FRHICommandStorage) + sizeof(FRHIAttachedPass) + Children.size() * (sizeof(FRHISubCommandList) + sizeof(FRHICommandStorage)));
		Storage->RejectParallelTranslation(ERestriction::PassBoundary);
		Next->RejectParallelTranslation(ERestriction::PassBoundary);
		DURIN_RENDER_TRACE(RHICmdLists, Emit(EEvent::Detach, {Storage->Id(), Next->Id()}));
		// Keep the publication identity on the continuing recorder.
		auto Prefix = std::unique_ptr<FRHICommandList>(new FRHICommandList(std::move(static_cast<FRHIComputeCommandList&>(*this))));
		Storage = std::move(Next);
		MoveRecordingState(*Prefix);
		RecordingState = ERecordingState::Recording;
		Prefix->RecordingState = ERecordingState::Finished;
		Prefix->MarkAdmitted();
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
		RecordCommand<FCommands::FBeginGPUSubmissionCommand>(Desc, ActivePipeline, Lease);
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
			if (Pipeline != ERHIPipeline::Graphics || Storage->bHasRasterPass)
				Storage->RejectParallelTranslation(ERestriction::Mixed);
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
		if (Pass->HasExternalTargets()) Storage->RejectParallelTranslation(ERestriction::PassBoundary);
		Storage->bHasRasterPass = true;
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
		if (bPresent) { MarkMutationFence(); DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Present); }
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

	void FRHIComputeCommandList::Transition(std::span<const FRHITransitionInfo> Infos)
	{
		if (Infos.empty()) return;
		FCommands::CheckTransitions(*this, Infos);
		for (const auto& Info : Infos)
			requiref(Info.IsWholeResource(), "Transition requires whole resources.");
		RecordMutation<FCommands::FTransitionCommand>(Infos);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = Infos.front().GetResource()->GetResourceType() == ERHIResourceType::Buffer ? EMutation::Buffer : EMutation::Texture);
	}

	void FRHIComputeCommandList::TransitionInternal(std::span<const FRHITransitionInfo> Infos)
	{
		if (Infos.empty()) return;
		FCommands::CheckTransitions(*this, Infos);
		// Only explicit inputs can be encoded without consulting the ordered owner.
		const bool Independent = ActivePipeline == ERHIPipeline::Graphics && std::ranges::all_of(Infos, [](const auto& Info) {
			if (Info.ExpectedBefore == ERHIAccess::None
				|| EnumHasAnyFlags(Info.ExpectedBefore | Info.RequiredAfter, ERHIAccess::Tracked | ERHIAccess::Present))
				return false;
			// Local image discard changes the old layout, not the backing. Discard
			// without a known producer already encodes a conservative source scope.
			if (Info.Texture) return !Info.Texture->HasExternalBacking();
			return Info.ExpectedBefore != ERHIAccess::Discard
				&& !EnumHasAnyFlags(Info.Buffer->GetUsage(), EBufferUsageFlags::CPUWriteDiscard);
		});
		if (Independent)
		{
			Storage->bHasBarrier = true;
			RecordCommand<FCommands::FTransitionInternalCommand, ECommandAccess::Primary>(Infos);
		}
		else
			RecordCommand<FCommands::FTransitionInternalCommand>(Infos);
	}

	void FRHIComputeCommandList::SetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos)
	{
		if (Infos.empty()) return;
		FCommands::CheckBarrierScope(*this);
		const auto Valid = ValidateTrackedAccess(Infos);
		requiref(Valid, "Invalid tracked access: {}", Valid.error());
		RecordMutation<FCommands::FSetTrackedAccessCommand>(Infos);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = Infos.front().GetResource()->GetResourceType() == ERHIResourceType::Buffer ? EMutation::Buffer : EMutation::Texture);
	}

#if ENABLE_RHI_VALIDATION
	void FRHIComputeCommandList::ValidatePoolEvent(FRHIResource* Resource, RHIValidation::EPoolEvent Event)
	{
		if (RHIValidation::IsEnabled())
			RecordCommand<FCommands::FPoolEventCommand>(TRefCountPtr<FRHIResource>(Resource), Event);
	}
#endif

	auto FRHIComputeCommandList::AliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void
	{
		checkf(IsSingleRHIPipeline(ActivePipeline), "Resource barriers require an active pipeline.");
		const auto [Before, After] = Barrier;
		requiref(Before != After && !ActiveRenderPass,
			"Transient acquire, handoff or discard requires distinct endpoints outside render passes.");
		RecordCommand<FCommands::FAliasingBarrierCommand>(Before, After);
	}

	auto FRHIComputeCommandList::BeginTransition(
		std::shared_ptr<FRHITransition> Transition) -> void
	{
		requiref(Transition, "Split transition begin requires a valid object.");
		FCommands::CheckBarrierScope(*this);
		requiref(HasRHIPipeline(Transition->GetSrcPipelines(), ActivePipeline), "Transition begin requires its source pipeline.");
		RecordCommand<FCommands::TSplitTransitionCommand<true>>(std::move(Transition));
	}

	auto FRHIComputeCommandList::EndTransition(
		std::shared_ptr<FRHITransition> Transition) -> void
	{
		requiref(Transition, "Split transition end requires a valid object.");
		FCommands::CheckBarrierScope(*this);
		requiref(HasRHIPipeline(Transition->GetDstPipelines(), ActivePipeline), "Transition end requires its destination pipeline.");
		RecordCommand<FCommands::TSplitTransitionCommand<false>>(std::move(Transition));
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
		if (EnumHasAnyFlags(Source->GetUsage() | Destination->GetUsage(), EBufferUsageFlags::CPUWriteDiscard))
			RecordCommand<FCommands::FCopyBufferCommand>(Source, Destination, Regions);
		else
			RecordCommand<FCommands::FCopyBufferCommand, ECommandAccess::Transfer>(Source, Destination, Regions);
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
		RecordMutation<FCommands::FBufferWriteCommand>(TRefCountPtr<FRHIBuffer>(Buffer), Offset, std::move(Data));
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Write);
	}

	auto FRHICommandListBase::InitializeTexture(FRHITexture* Texture) -> void
	{
		RecordMutation<FCommands::FInitializeTextureCommand>(Texture);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Init);
	}

	auto FRHICommandListBase::UpdateTexture2D(FRHITexture* Texture, uint32 MipIndex,
		uint32 ArraySlice, const FUpdateTextureRegion2D& Region, uint32 SourcePitch, FByteView Source) -> void
	{
		require(Texture);
		auto Data = FRHITextureUploadData::Pack2D(GetTextureUploadDesc(*Texture),
			MipIndex, ArraySlice, Region, SourcePitch, Source);
		requiref(Data, "Invalid RHI texture upload: {}", ToString(Data.error()));
		RecordMutation<FCommands::FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(Texture), std::move(*Data), true);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Upload);
	}

	auto FRHICommandListBase::UpdateTexture3D(FRHITexture* Texture, uint32 MipIndex,
		const FUpdateTextureRegion3D& Region, uint32 RowPitch, uint32 DepthPitch, FByteView Source) -> void
	{
		require(Texture);
		auto Data = FRHITextureUploadData::Pack3D(GetTextureUploadDesc(*Texture),
			MipIndex, Region, RowPitch, DepthPitch, Source);
		requiref(Data, "Invalid RHI volume texture upload: {}", ToString(Data.error()));
		RecordMutation<FCommands::FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(Texture), std::move(*Data), true);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Upload);
	}

	auto FRHICommandListBase::UpdateTexture2D(FRHITexture* Texture,
		std::shared_ptr<const FRHITextureUploadData> Data) -> void
	{
		require(Texture && Data && !Data->IsVolume() && Texture->GetFormat() == Data->GetFormat());
		require(ValidateTexture2DUpdate(GetTextureUploadDesc(*Texture), Data->GetMip(),
			Data->GetLayer(), Data->GetRegion2D(), Data->GetLayout().RowPitch).has_value());
		RecordMutation<FCommands::FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(Texture), std::move(Data), false);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Upload);
	}

	auto FRHICommandListBase::UpdateTexture3D(FRHITexture* Texture,
		std::shared_ptr<const FRHITextureUploadData> Data) -> void
	{
		require(Texture && Data && Data->IsVolume() && Texture->GetFormat() == Data->GetFormat());
		require(ValidateTexture3DUpdate(GetTextureUploadDesc(*Texture), Data->GetMip(),
			Data->GetRegion3D(), Data->GetLayout().RowPitch, Data->GetLayout().DepthPitch).has_value());
		RecordMutation<FCommands::FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(Texture), std::move(Data), false);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Upload);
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
		if (!CanonicalizeShaderParameters(*InShader, CanonicalParameters)) return;
		Storage->TrackBindings(IsInsideRenderPass(), CanonicalParameters);
		RecordIndependentGraphicsCommand<FCommands::FSetShaderParametersCommand>(InShader, CanonicalParameters);
	}

	auto FRHIStaticUniformBufferBinding::ResolveStorageView(uint32 MemberIndex, uint32 ElementSize,
		FRHIAlignedBufferRange& Range, uint32& ShaderByteOffset) const -> bool
	{
		if (!Uniform || !ElementSize || ByteOffset % ElementSize) return false;
		const auto Table = Uniform->GetResourceTable();
		if (MemberIndex >= Table.size() || MemberIndex >= Uniform->GetLayout().Resources.size()
			|| Uniform->GetLayout().Resources[MemberIndex].Type != ERHIBindingType::BufferSRV
			|| !Table[MemberIndex] || !MatchesShaderView(Table[MemberIndex].GetReference(), ERHIBindingType::BufferSRV)) return false;
		const auto* View = static_cast<const FRHIView*>(Table[MemberIndex].GetReference());
		const auto& Desc = View->GetDesc().Buffer;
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
			TRefCountPtr<FRHIView> View = Binding.NativeView;
			std::array<FRHIShaderParameterResource, 2> Parameters;
			size_t Count = 0;
			if (Layout.Storage)
			{
				if (Binding.Uniform)
				{
					FRHIAlignedBufferRange Range;
					require(Binding.ResolveStorageView(0, sizeof(uint32), Range, ByteOffset));
					View = CreateShaderBufferView(*this, Range.Buffer, ERHIBindingType::BufferSRV, Range.Offset, Range.Size);
					require(View);
				}
				if (View) Parameters[Count++] = {View.GetReference(), Layout.Storage->SetIndex, Layout.Storage->BindingIndex,
					0, ERHIBindingType::BufferSRV};
			}
			const std::array<uint32, 4> Payload{ByteOffset, Binding.Uniform ? 1u : 0u, 0, 0};
			const auto Offset = CreateUniformBufferRange(Payload.data(), sizeof(Payload));
			Parameters[Count++] = {Offset.Buffer, Layout.DrawOffset->SetIndex, Layout.DrawOffset->BindingIndex,
				0, ERHIBindingType::UniformBuffer, Offset.Offset, Offset.Size};
			SetShaderParameters(Shader, std::span(Parameters).first(Count));
		}
	}

	auto FRHIComputeCommandList::SetStaticUniformBufferNativeView(ERHIUniformBufferStaticSlot Slot, FRHIShaderResourceView* View) -> bool
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		if (View && (!MatchesShaderView(View, ERHIBindingType::BufferSRV)
			|| View->GetDesc().Buffer.Type != ERHIBufferViewType::StructuredStorage
			|| View->GetDesc().Stride != sizeof(uint32))) return false;
		StaticUniformBuffers[static_cast<size_t>(Slot)] = {.NativeView = View};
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
		Storage->TrackBindings(IsInsideRenderPass(), Batch->GetParameters());
		RecordIndependentGraphicsCommand<FCommands::FSetPreparedShaderParametersCommand>(std::move(Batch));
	}

	FRHICommandListImmediate::FRHICommandListImmediate(
		FRHICommandListExecutor& InExecutor)
		: Executor(&InExecutor)
		, LockState(std::make_unique<FLockState>())
	{
		Storage->SetImmediateOwner(InExecutor);
	}

	FRHICommandListImmediate::~FRHICommandListImmediate() = default;

	auto FRHICommandListImmediate::Get() -> FRHICommandListImmediate&
	{
		return GCommandListExecutor.GetImmediateCommandList();
	}

	auto FRHICommandListImmediate::QueueCommandList(FRHICommandList&& CommandList) -> void
	{
		require(!ActiveRenderPass && ActiveGPUTimingQueries.empty());
		if (!CommandList.IsFinished() || CommandList.bRenderPassChild || CommandList.DispatchEvent.IsValid())
			RHITerminateOnFailure("QueueCommandList", "Command list is not finished or is a render-pass child");
		if (!CommandList.Storage->GetTotalCommands() && CommandList.Storage->DispatchPrerequisites.empty())
		{
			CommandList.MarkAdmitted();
			return;
		}
		Executor->QueueCommandList(FOwner(new FRHICommandList(std::move(CommandList))));
	}

	auto FRHICommandListImmediate::QueueCommandList(FOwner CommandList) -> void
	{
		require(CommandList && CommandList->bRootRecording && !ActiveRenderPass && ActiveGPUTimingQueries.empty());
		Executor->QueueCommandList(std::move(CommandList));
	}

	auto FRHICommandListImmediate::DispatchToRHIThread() -> Tasks::FTask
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
			const auto& Outstanding = Executor->State->Outstanding;
			if (const auto* Probe = GTranslationProbe.load(); Probe && Probe->OnRecordingWait
				&& std::ranges::any_of(Outstanding, [](const auto& Task) { return !Task.IsCompleted(); }))
				Probe->OnRecordingWait();
			require(Tasks::Wait(Outstanding));
			Executor->State->Outstanding.clear();
			return;
		}
		EnumAddFlags(SubmitFlags, ERHISubmitFlags::SubmitToGPU);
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
			RecordMutation<FCommands::FBufferMappedWriteCommand>(std::move(Pending->Buffer),
				Pending->Offset, Pending->Size, std::move(Pending->MappedWrite));
			DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Write);
			return;
		}
		RecordMutation<FCommands::FBufferWriteCommand>(std::move(Pending->Buffer), Pending->Offset,
			FRHIBufferUploadData::Take(std::move(Pending->Data)), Pending->bDiscard);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Write);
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
		RecordMutation<FCommands::FTextureReadbackCommand>(TRefCountPtr<FRHITexture>(Texture), MipIndex, ArraySlice, Request->BeginCopy());
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Readback);
		return Request;
	}

	void FRHICommandListImmediate::EnqueueTextureSnapshot(FRHITexture* Source, FRHITextureOffset3D Offset,
		FRHITextureExtent3D Extent, std::function<void(FByteBuffer)> Completion)
	{
		require(Completion);
		if (!Source || Offset.X < 0 || Offset.Y < 0 || Offset.Z || !Extent.Width || !Extent.Height || Extent.Depth != 1 ||
			uint64(Offset.X) + Extent.Width > Source->GetSizeX() || uint64(Offset.Y) + Extent.Height > Source->GetSizeY() ||
			Source->GetNumSamples() != 1 || !EnumHasAnyFlags(Source->GetFlags(), ETextureCreateFlags::SourceCopy))
			return Completion({});
		const auto& Format = GetPixelFormatInfo(Source->GetFormat());
		if (Format.BlockSize != 1 || !Format.BytesPerBlock || Format.bHasDepth || Format.bHasStencil)
			return Completion({});
		auto Copy = GDynamicRHI->RHICreateTexture(*this,
			FRHITextureCreateDesc::Create2D("TextureSnapshot", Extent.Width, Extent.Height, Source->GetFormat())
			.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
		if (!Copy) return Completion({});
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, 0, 1};
		Transition(std::array{FRHITransitionInfo{Copy, Range, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
		const FRHITextureCopyRegion Region{.SourceOffset = Offset, .Extent = Extent};
		CopyTexture(Source, Copy, std::array{Region});
		RecordMutation<FCommands::FTextureReadbackCommand>(std::move(Copy), 0u, 0u,
			std::make_shared<RHIPrivate::FReadbackState>(std::move(Completion)));
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Readback);
	}

	auto FRHICommandListBase::PollTextureReadbacks() -> void { PollReadbacks(); }
	auto FRHICommandListBase::PollReadbacks() -> void { RecordCommand<FCommands::FPollReadbacksCommand>(); }
	auto FRHICommandListBase::EnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 NumBytes, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void
	{
		require(Request);
		if (!Source || Offset >= Source->GetSize() || !EnumHasAnyFlags(Source->GetUsage(), EBufferUsageFlags::SourceCopy)) { Request->Fail(); return; }
		if (!NumBytes) NumBytes = Source->GetSize() - Offset;
		if (!NumBytes || NumBytes > Source->GetSize() - Offset || Offset % 4 || NumBytes % 4) { Request->Fail(); return; }
		RecordMutation<FCommands::FBufferReadbackCommand>(TRefCountPtr<FRHIBuffer>(Source), Offset, NumBytes, std::move(Request));
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Readback);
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

	auto FRHICommandListFence::Wait() const -> void
	{
		if (IsComplete()) return;
		if (IsExecutingRHICommands() || IsInRHIThread()) RHITerminateOnFailure("RHI wait", "SelfWait");
		require(Completion.Wait());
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
		State->CloseSubmission();
		if (State->RHIThread) WaitForCompletion(State->GetLastCompletion());
		requiref(!State->OpenTransitions, "Executor closed with an open split transition.");
	}

	auto FRHICommandListExecutor::GetImmediateCommandList()
		-> FRHICommandListImmediate&
	{
		return CommandListImmediate;
	}

	auto FRHICommandListExecutor::QueueCommandList(FRHICommandList::FOwner CommandList) -> void
	{
		SealImmediateSegment();
		State->PendingBatches.emplace_back(std::move(CommandList), FTranslationExecutor::GetScope(CommandListImmediate));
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
		Next->SetImmediateOwner(*this);
		FRHICommandList::FOwner Segment(new FRHICommandList(std::move(static_cast<FRHICommandList&>(CommandListImmediate))));
		CommandListImmediate.Storage = std::move(Next);
		CommandListImmediate.MoveRecordingState(*Segment);
		CommandListImmediate.RecordingState = FRHICommandListBase::ERecordingState::Recording;
		Segment->RecordingState = FRHICommandListBase::ERecordingState::Finished;
		State->PendingBatches.emplace_back(std::move(Segment));
	}

	auto FRHICommandListExecutor::Submit(ERHISubmitFlags SubmitFlags) -> Tasks::FTask
	{
		auto Completion = Dispatch(SubmitFlags);
		if (EnumHasAnyFlags(SubmitFlags, ERHISubmitFlags::FlushRHIThread))
		{
			WaitForCompletion(Completion);
			State->Outstanding.clear();
		}
		return Completion;
	}

	auto FRHICommandListExecutor::SubmitBeginFrame() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.BeginFrame.Dispatch");
		Submit(ERHISubmitFlags::BeginFrame);
	}

	auto FRHICommandListExecutor::SubmitEndFrame() -> void
	{
		CommandListImmediate.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread,
			ERHISubmitFlags::EndFrame | ERHISubmitFlags::DeleteResources);
	}

	auto FRHICommandListExecutor::SubmitFence(ERHISubmitFlags SubmitFlags) -> FRHICommandListFence
	{
		auto Completion = Submit(SubmitFlags);
		State->CloseSubmission();
		return FRHICommandListFence(std::move(Completion));
	}

	auto FRHICommandListExecutor::Dispatch(ERHISubmitFlags SubmitFlags) -> Tasks::FTask
	{
		requiref(!EnumHasAnyFlags(SubmitFlags, ERHISubmitFlags::DeleteResources)
			|| EnumHasAnyFlags(SubmitFlags, ERHISubmitFlags::SubmitToGPU),
			"Resource deletion requires a GPU submission boundary.");
		if (CommandListImmediate.HasOpenBufferLocks()
			|| CommandListImmediate.ActiveRenderPass
			|| !CommandListImmediate.ActiveGPUTimingQueries.empty())
		{
			RHITerminateOnFailure("RHI submission", "InvalidCommandList");
		}
		SealImmediateSegment();

		const bool BeginFrame = EnumHasAnyFlags(SubmitFlags, ERHISubmitFlags::BeginFrame);
		if (BeginFrame) State->CloseSubmission();
		auto Batches = std::exchange(State->PendingBatches, {});
		std::erase_if(State->Outstanding, [](const Tasks::FTask& Task) { return Task.IsCompleted(); });
		size_t Commands = 0;
		size_t Bytes = 0;
		for (auto& Batch : Batches)
		{
			Batch.PrepareDispatch(State->Outstanding);
			if (Batch.bLate) continue;
			Commands = CheckedAddPayloadBytes(Commands, Batch.List->Storage->GetTotalCommands());
			Bytes = CheckedAddPayloadBytes(Bytes, Batch.List->Storage->GetPayloadBytes());
		}
		State->RecordedCommandCount.fetch_add(Commands, std::memory_order_relaxed);
		State->RecordedPayloadBytes.fetch_add(Bytes, std::memory_order_relaxed);
		State->SubmittedBatchCount.fetch_add(Batches.size(), std::memory_order_relaxed);

		if (!State->SubmitState)
		{
			State->SubmitState = std::make_shared<FState::FSubmitState>(*State);
			const auto Previous = State->RHIThread && !BeginFrame
				? State->RHIThread->CaptureLastReplay() : State->GetLastCompletion();
			State->SubmitState->Begin(Previous, BeginFrame, !Batches.empty());
		}
		auto& Submission = *State->SubmitState;
		if (Batches.size() > std::numeric_limits<uint32>::max() - Submission.BatchCount)
			RHITerminateOnFailure("RHI submission", "Oversized");
		Submission.BatchCount += static_cast<uint32>(Batches.size());
		Submission.PayloadBytes = CheckedAddPayloadBytes(Submission.PayloadBytes, Bytes);
		Tasks::FTask Completion = Submission.Completion;
		try
		{
			Submission.Dispatch(State->SubmitState, std::move(Batches));
			if (!State->RHIThread && SubmitFlags == ERHISubmitFlags::None && Submission.BatchCount) Submission.DrainCaller();
		}
		catch (...)
		{
			if (State->RHIThread) RHITerminateOnFailure("RHI submission", "DispatchFailed");
			State->Outstanding.clear();
			auto Failed = std::move(State->SubmitState);
			Failed->Cancel();
			Failed->Completion.Trigger();
			throw;
		}
		if (SubmitFlags != ERHISubmitFlags::None) State->CloseSubmission(SubmitFlags);
		return Completion;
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
		State->CloseSubmission();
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
		Tasks::FTaskEvent Completion("RHI.ContextOperation");
		State->RHIThread->EnqueueAfter(std::move(Work), {}, Completion);
		return FRHICommandListFence(Completion);
	}

	auto FRHICommandListExecutor::CreateFence() -> FRHICommandListFence
	{
		if (!State->SubmitState) return FRHICommandListFence(State->GetLastCompletion());
		FRHICommandListFence Fence(State->SubmitState->Completion);
		State->CloseSubmission();
		return Fence;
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
		size_t PendingPayloadBytes = State->SubmitState ? State->SubmitState->PayloadBytes : 0;
		for (const FState::FBatch& Batch : State->PendingBatches)
		{
			if (Batch.List->DispatchEvent.IsCompleted())
				PendingPayloadBytes = CheckedAddPayloadBytes(PendingPayloadBytes, Batch.List->Storage->GetPayloadBytes());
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
				+ (State->SubmitState ? State->SubmitState->BatchCount : 0) + ThreadStats.OutstandingBatchCount,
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
		State->CloseSubmission();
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
			State->CloseSubmission();
			const FRHIThreadStats ThreadStats = State->RHIThread->GetStats();
			const uint64 LastSubmittedSerial = ThreadStats.LastSubmittedSerial;
			WaitForCompletion(State->GetLastCompletion());
			State->LastSubmittedSerial.store(
				LastSubmittedSerial, std::memory_order_release);
			State->CompletedSerial.store(
				LastSubmittedSerial,
				std::memory_order_release);
			State->RHIThread = nullptr;
		}
	}

	auto FRHICommandListExecutor::WaitForCompletion(const Tasks::FTask& Completion) const -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.WaitForCompletion");
		State->WaitCount.fetch_add(1, std::memory_order_relaxed);
		const auto WaitStart = std::chrono::steady_clock::now();
		FRHICommandListFence(Completion).Wait();
		const auto WaitEnd = std::chrono::steady_clock::now();
		State->WaitDurationNanoseconds.fetch_add(
			static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
				WaitEnd - WaitStart).count()), std::memory_order_relaxed);
	}

} // namespace Durin
