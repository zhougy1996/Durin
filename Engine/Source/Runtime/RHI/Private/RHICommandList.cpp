#include "Backend/RHITrackedState.h"
#include "RenderTracingPrivate.h"
#include "CoreGlobals.h"
#include "Backend/RHIShaderBufferBinding.h"
#include "RHITransition.h"
#include "RHITextureReference.h"
#include "PixelFormat.h"
#include "Backend/RHITextureUpload.h"
#include "Backend/RHIDynamicBufferWrite.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "Backend/RHICreation.h"
#include "Backend/RHIValidation.h"
#include "Backend/RHICompletionBackend.h"
#include "Backend/RHIPipelineStateCacheBackend.h"
#include "PipelineStateCache.h"

#include "DynamicRHI.h"
#include "RHIContext.h"
#include "RHIThread.h"
#include "Threading/RunnableThread.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Templates/GuardValue.h"
#include "RHITaskPipe.h"
#include <exception>
#include <memory_resource>
#include "Profiling/Profiling.h"

namespace Durin
{
	static thread_local bool GExecutingRHICommands = false;
	thread_local FRHICommandListBase::EEffect FRHICommandListBase::ActiveEffect = EEffect::None;

	FRHICommandListBase::FEffectScope::FEffectScope(EEffect Effect)
		: Previous(std::exchange(ActiveEffect, Effect)) {}

	FRHICommandListBase::FEffectScope::~FEffectScope()
	{
		ActiveEffect = Previous;
	}

	void FRHICommandListBase::CheckTrackedAccess(bool Write)
	{
		if (!GExecutingRHICommands)
		{
			// Synchronous backend lifecycle work or a standalone, quiescent context.
			requiref(IsInRHIExecutionThread(),
				"Tracked state requires the execution owner outside replay.");
			return;
		}
		requiref(ActiveEffect == EEffect::Mutation || (!Write && ActiveEffect == EEffect::ReadTracked),
			"Tracked state access requires a declared replay effect.");
	}

	auto IsExecutingRHICommands() -> bool { return GExecutingRHICommands; }
	namespace
	{
		auto ValidatePipeline(ERHIPipeline Pipeline, ERHIPipeline Required) -> void
		{
			requiref(Pipeline == ERHIPipeline::None || Required == ERHIPipeline::None || Required == Pipeline,
				"Pipeline must match the active GPU submission queue.");
			requiref(Pipeline != ERHIPipeline::AsyncCompute ||
				(GDynamicRHI && GDynamicRHI->RHIGetQueueCapabilities().HasIndependentComputeQueue()),
				"AsyncCompute requires an independent compute queue.");
		}

		[[noreturn]] auto FatalCommandStorageOverflow() -> void
		{
			DURIN_FATAL("RHI command storage size overflowed.");
			std::terminate();
		}

		auto CheckedAddCommandCount(size_t Left, size_t Right) -> size_t
		{
			if (Right > std::numeric_limits<size_t>::max() - Left)
			{
				FatalCommandStorageOverflow();
			}
			return Left + Right;
		}

		auto CanonicalizeShaderParameters(std::span<FRHIShaderParameterResource> Parameters) -> void
		{
			for (FRHIShaderParameterResource& Parameter : Parameters)
			{
				if (Parameter.ResourceIndex != INDEX_NONE_U32)
				{
					requiref(Parameter.Resource && Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer,
						"Resource table binding requires a logical Uniform Buffer.");
					const auto* Uniform = static_cast<const FRHIUniformBuffer*>(Parameter.Resource);
					const auto& Table = Uniform->GetResourceTable();
					const auto Index = Parameter.ResourceIndex;
					requiref(Index < Table.size() && Index < Uniform->GetLayout().Resources.size(),
						"Uniform resource member is outside its layout.");
					const auto& Member = Uniform->GetLayout().Resources[Index];
					requiref(Member.Type == Parameter.Type, "Uniform resource member type does not match its shader binding.");
					Parameter.Resource = Table[Index].GetReference();
					Parameter.ResourceIndex = INDEX_NONE_U32;
					requiref(Parameter.Resource, "Uniform resource member has no resource.");
				}
				if (!Parameter.Resource) continue;
				if (IsShaderView(Parameter.Resource->GetResourceType()))
				{
					requiref(MatchesShaderView(Parameter.Resource, Parameter.Type) && !Parameter.Offset && !Parameter.Size,
						"Shader view role, resource kind or explicit range does not match the binding.");
					const auto* View = static_cast<const FRHIView*>(Parameter.Resource);
					const auto& Info = View->GetDesc();
					if (Info.IsBuffer() && !IsTexelBufferBinding(Parameter.Type) && GDynamicRHI)
					{
						const auto* Caps = GDynamicRHI->RHIGetCapabilities();
						requiref(!Caps || ((!Caps->MinStorageBufferOffsetAlignment || Info.Buffer.Offset % Caps->MinStorageBufferOffsetAlignment == 0)
							&& (!Caps->MaxStorageBufferRange || Info.Buffer.Size <= Caps->MaxStorageBufferRange)),
							"Shader buffer range exceeds native binding limits.");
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
					requiref(TextureResource && TextureResource->GetResourceType() == ERHIResourceType::Texture,
						"Shader texture binding requires a texture or texture view.");
					auto* Texture = static_cast<FRHITexture*>(TextureResource);
					const auto Info = FRHIViewDesc::CreateTextureSRV().GetViewInfo(Texture);
					requiref(Info, "Shader texture does not support the requested binding.");
					Parameter.Resource = Texture;
					continue;
				}

				if (Parameter.Type == ERHIBindingType::UniformBuffer)
				{
					if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer)
					{
						const auto* Buffer = static_cast<const FRHIUniformBuffer*>(Parameter.Resource);
						requiref(Parameter.Offset <= Buffer->GetSize(), "Uniform offset exceeds its size.");
						if (!Parameter.Size) Parameter.Size = Buffer->GetSize() - Parameter.Offset;
						const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
						const auto Alignment = std::max(16u, Caps ? Caps->MinUniformBufferOffsetAlignment : 0u);
						requiref(Parameter.Size && Parameter.Size % 16 == 0 && Parameter.Offset % Alignment == 0
							&& Parameter.Size <= Buffer->GetSize() - Parameter.Offset
							&& (!Caps || !Caps->MaxUniformBufferRange || Parameter.Size <= Caps->MaxUniformBufferRange),
							"Uniform parameter range exceeds native binding limits.");
						continue;
					}
					const bool bView = Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBufferView;
					requiref(bView || IsBufferResource(Parameter.Resource), "Shader buffer binding requires a buffer or buffer view.");
					const auto [Buffer, Range] = ResolveShaderBufferBinding(Parameter);
					requiref(Range.Type == ERHIBufferViewType::Uniform && ValidateBufferViewDesc(Buffer, Range), "Shader buffer range is incompatible with its binding.");
					continue;
				}
				requiref(false, "Unsupported shader parameter binding type.");
			}
		}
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
		if (Resource) ReplayResources->Resources.emplace_back(std::move(Reference));
		return Resource;
	}

	template<typename T>
	auto FRHICommandListBase::Retain(const std::shared_ptr<T>& Owner) -> void
	{
		if (Owner) ReplayResources->RetainOwner(Owner);
	}

	auto FRHICommandListBase::SelectQueue(FRHIQueueId Queue) -> IRHICommandContext&
	{
		require(!bParallelTranslate);
		auto* Target = GetQueueContext().RHIGetQueueContext(Queue);
		require(Target);
		AttachReplayResources(*Target);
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
				AttachReplayResources(*Slot.Get());
			}
			return *Slot.Get();
		}
		check(GraphicsContextOverride || GDynamicRHI);
		auto* Context = GraphicsContextOverride ? GraphicsContextOverride : GDynamicRHI->RHIGetDefaultContext();
		check(Context);
		AttachReplayResources(*Context);
		if (Pipeline == ERHIPipeline::AsyncCompute)
		{
			Context = Context->RHIGetQueueContext(GDynamicRHI->RHIGetQueueCapabilities().Compute);
			require(Context);
			AttachReplayResources(*Context);
		}
		return *Context;
	}

	auto FRHICommandListBase::AttachReplayResources(IRHIComputeContext& Context) -> void
	{
		if (ReplayResources && !std::ranges::contains(ReplayResources->Attached, &Context))
		{
			ReplayResources->Attached.push_back(&Context);
			Context.RHISetReplayResourceView(ReplayResources, &ReplayResources->View);
		}
	}

	struct FReplayResourceScope
	{
		std::shared_ptr<FRHIReplayResources> Resources;
		~FReplayResourceScope() { if (Resources) Resources->Detach(); }
	};

	struct FRHIChildGroup
	{
		Tasks::FTaskEvent Ready{"RHI.ChildGroup"};
		bool bIndependent = true;
	};

	// The last sibling may publish after earlier lists have already translated.
	struct FRHIChildPublication
	{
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

	// Dispatch wire tags. Only content restrictions are stored during recording.
	enum class ERestriction : uint8 { None, Immediate, Binding, Mixed, SerialCommand, PassBoundary, Unsupported, Disabled, Empty, Scope };

	// Each split has one continuation. Only complete passes own begin/end and native results.
	struct FRHIAttachedPass
	{
		FEncoderState Encoder;
		FRHIParallelRenderPassRef Info;
		std::unique_ptr<FRHIParallelRenderPassState> Native;
		std::vector<std::unique_ptr<IRHIPlatformRenderPassChild>> Results;
		std::shared_ptr<FRHIChildGroup> Late;
		size_t ChildCount = 0;
		bool bChildrenEligible = false;
		bool bParallel = false;

		auto CanTranslateChildren() const -> bool
		{
			// Restricted groups can dispatch while Late is still being written.
			return ChildCount >= 2 && (bChildrenEligible || (Late && Late->bIndependent));
		}
	};

	// Only the recording segment allocates. Continuations pin the open nodes
	// without retaining the command stream, its resources or unrelated segments.
	class FRHIBreadcrumbAllocator final : public std::enable_shared_from_this<FRHIBreadcrumbAllocator>
	{
	public:
		auto Allocate(const FRHIBreadcrumbNode* Parent, FRHIEventNameView Name, bool bScoped)
			-> const FRHIBreadcrumbNode*
		{
			// All open nodes from this segment form one run. Starting a new run
			// after closing the previous one can change its outer segment.
			if (!Parent || &Parent->Allocator != this)
				Outer = Parent ? &Parent->Allocator : nullptr;
			static_assert(std::is_trivially_destructible_v<FRHIBreadcrumbNode>);
			void* Storage = Memory.allocate(sizeof(FRHIBreadcrumbNode), alignof(FRHIBreadcrumbNode));
			return ::new (Storage) FRHIBreadcrumbNode(StoreName(Name), Parent, *this, bScoped);
		}

		auto GetOuter() const -> FRHIBreadcrumbAllocator* { return Outer; }

	private:
		auto StoreName(FRHIEventNameView Name) -> std::string_view
		{
			const auto Text = Name.GetName();
			if (Text.empty()) return "Unnamed";
			if (Name.IsStatic()) return Text;
			auto* Bytes = static_cast<char*>(Memory.allocate(Text.size(), alignof(char)));
			std::memcpy(Bytes, Text.data(), Text.size());
			return {Bytes, Text.size()};
		}

		// Borrowed from the recording segment's flat list of inherited owners.
		FRHIBreadcrumbAllocator* Outer = nullptr;
		alignas(std::max_align_t) std::byte Inline[1024];
		std::pmr::monotonic_buffer_resource Memory{Inline, sizeof(Inline)};
	};

	class FRHICommandStorage
	{
	public:
		using FRHICommandBase = FRHICommandListBase::FRHICommandBase;

		std::vector<FRHIShaderParameterResource> ScratchShaderParameters;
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
		// Barriers can accompany either copies or raster passes. Copies and passes cannot mix.
		enum class EWork : uint8 { Empty, Barriers, BufferCopies, Raster };
		EWork Work = EWork::Empty;
		ERestriction ContentRestriction = ERestriction::None;

		auto GetReplayRestriction() const -> ERestriction
		{
			// Split segments share their parent's encoder, even on a finite list.
			if (Resume || Suspend) return ERestriction::PassBoundary;
			if (ImmediateOwner) return ERestriction::Immediate;
			return ContentRestriction;
		}

		// Recording moves the fence to the last mutation without adding command
		// nodes. Only the last writer in a threaded serial run owns a signal.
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
		std::optional<Tasks::FTaskEvent> MutationFence;

		auto RejectParallelTranslation(ERestriction Reason) -> void
		{
			if (GetReplayRestriction() != ERestriction::None) return;
			requiref(!bRequireIndependentGraphics,
				"Independent child recording requires independently replayable graphics commands and bindings.");
			ContentRestriction = Reason;
		}

		auto TrackWork(EWork NewWork) -> void
		{
			if (Work == EWork::Empty || Work == EWork::Barriers) Work = NewWork;
			else if (NewWork != EWork::Barriers && NewWork != Work) RejectParallelTranslation(ERestriction::Mixed);
		}

		auto TrackBindings(bool bInsidePass, std::span<const FRHIShaderParameterResource> Parameters) -> void
		{
			if (GetReplayRestriction() == ERestriction::None &&
				(!bInsidePass || !GDynamicRHI || !GDynamicRHI->RHICanTranslateShaderParameters(Parameters)))
				RejectParallelTranslation(ERestriction::Binding);
		}

		std::vector<std::shared_ptr<FRHIChildGroup>> PendingGroups;
		// Only the last segment owns the flat sequence. Chain budgets use local counts.
		std::vector<std::unique_ptr<FRHICommandList>> AttachedCmdLists;
		std::unique_ptr<FRHIAttachedPass> Resume;
		FRHIAttachedPass* Suspend = nullptr; // Borrowed from the next segment.
		auto IsEmpty() const -> bool { return CommandCount == 0 && AttachedCmdLists.empty(); }
		explicit FRHICommandStorage(const FRHIBreadcrumbNode* Open = nullptr)
		{
			// Pin one owner per open segment without recursive destruction.
			for (auto* Owner = Open ? &Open->Allocator : nullptr; Owner; Owner = Owner->GetOuter())
				InheritedBreadcrumbs.push_back(Owner->shared_from_this());
		}

		auto AllocateBreadcrumb(const FRHIBreadcrumbNode* Parent, FRHIEventNameView Name, bool bScoped)
			-> const FRHIBreadcrumbNode*
		{
			if (!BreadcrumbAllocator) BreadcrumbAllocator = std::make_shared<FRHIBreadcrumbAllocator>();
			return BreadcrumbAllocator->Allocate(Parent, Name, bScoped);
		}

		FRHICommandStorage(const FRHICommandStorage&) = delete;
		auto operator=(const FRHICommandStorage&) -> FRHICommandStorage& = delete;

		~FRHICommandStorage()
		{
			DURIN_RENDER_TRACE(RHICmdLists, if (Identity) Emit(EEvent::Retire, {Identity}));
			// A discarded parent still owns recorders until they publish.
			for (const auto& Group : PendingGroups)
				if (!Group->Ready.IsCompleted()) require(Group->Ready.Wait());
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
			if (Source.size() > std::numeric_limits<size_t>::max() / sizeof(T)) FatalCommandStorageOverflow();
			void* Data = AllocateBytes(Source.size_bytes(), alignof(T));
			return {static_cast<T*>(std::memcpy(Data, Source.data(), Source.size_bytes())), Source.size()};
		}

		auto Commit(FRHICommandBase& Command) -> void
		{
			if (Tail) Tail->Next = &Command;
			else Head = &Command;
			Tail = &Command;
			++CommandCount;
		}

		friend class FRHICommandListBase;

		auto GetCommandCount() const -> size_t
		{
			return CommandCount;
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

		std::shared_ptr<FRHIBreadcrumbAllocator> BreadcrumbAllocator;
		std::vector<std::shared_ptr<FRHIBreadcrumbAllocator>> InheritedBreadcrumbs;
		std::vector<FBlock> Blocks;
		FRHICommandBase* Head = nullptr;
		FRHICommandBase* Tail = nullptr;
		size_t CommandCount = 0;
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
		check(ReplayResources);
		// Keep the failed node and the unexecuted suffix owned if execution throws.
		auto ExecuteUntil = [this](FRHICommandBase* End) {
			while (Storage->Head != End)
			{
				auto* Next = Storage->Head->Next;
				Storage->Head->ExecuteAndDestruct(*this);
				ReplayResources->View = {};
				Storage->Head = Next;
			}
		};
		// Split once at the recorded boundary, keeping the draw loop branch-free.
		if (auto& Fence = Storage->MutationFence)
		{
			ExecuteUntil(Storage->LastMutation->Next);
			DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Signal, {Storage->Id(), Fence->GetTaskId()}));
			Fence->Trigger();
		}
		ExecuteUntil(nullptr);
		Storage->Tail = nullptr;
	}

	// Only the open recorder or its end command can discard the logical signal.
	struct FRHICommandListBase::FGPUSubmissionRecording final
	{
		FRHIQueueId Queue;
		ERHIPipeline RequiredPipeline = ERHIPipeline::None;
		std::optional<ERHIPipeline> PreviousPipeline;
		FRHIGPUSyncPointRef Signal = FRHIGPUSyncPoint::Create();
		~FGPUSubmissionRecording() { FRHIGPUSyncPointBackend::CancelUnassociated(Signal); }
	};

	// Open intervals cannot dispatch. Their begin commands therefore form a
	// stable recording stack even when the command stream splits.
	struct FRHICommandListBase::FBeginGPUTimingCommand
	{
		FGPUTimingQueryRHIRef Query;
		const FRHIBreadcrumbNode* Event;
		FBeginGPUTimingCommand* Parent;
		bool bClosed = false;

		FBeginGPUTimingCommand(FRHIGPUTimingQuery* InQuery, const FRHIBreadcrumbNode* InEvent,
			FBeginGPUTimingCommand* InParent)
			: Query(InQuery), Event(InEvent), Parent(InParent)
		{
			requiref(Query->TryReserveRecording(), "GPU timing query is already recording or pending.");
		}

		~FBeginGPUTimingCommand()
		{
			if (!bClosed) Query->CancelRecording();
		}

		auto Execute(FRHICommandListBase& List) -> void
		{
			require(bClosed);
			List.GetQueueContext().RHIBeginGPUTiming(*List.Retain(Query));
		}
	};

	struct FRHICommandListBase::FCommands
	{
		struct FBeginGPUSubmissionCommand final
		{
			FRHIGPUSubmissionDesc Desc;
			ERHIPipeline Pipeline;
			ERHIPipeline RequiredPipeline;
			auto Execute(FRHICommandListBase& Context) -> void
			{ Context.ExecuteBeginGPUSubmission(Desc, Pipeline, RequiredPipeline); }
		};
		struct FEndGPUSubmissionCommand final
		{
			ERHIPipeline Pipeline;
			std::unique_ptr<FGPUSubmissionRecording> Recording;
			auto Execute(FRHICommandListBase& Context) -> void
			{ Context.ExecuteEndGPUSubmission(Recording->Signal, Pipeline); }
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
		};
		struct FBeginParallelRenderPassCommand
		{
			auto Execute(FRHICommandListBase& List) -> void;
		};
		struct FEndParallelRenderPassCommand
		{
			auto Execute(FRHICommandListBase& List) -> void;
		};
		template<bool Begin>
		struct TBreadcrumbCommand
		{
			const FRHIBreadcrumbNode& Node;

			static void Record(FRHICommandListBase& List, const FRHIBreadcrumbNode& Node)
			{
				// Labels follow the recording context. Timing and segment boundaries
				// impose their own ordering, even when a label surrounds a whole pass.
				if (List.bRenderPassChild)
					List.RecordIndependentGraphicsCommand<TBreadcrumbCommand>(Node);
				else
					List.RecordCommand<TBreadcrumbCommand, ETranslation::Primary>(Node);
			}

			auto Execute(FRHICommandListBase& List) -> void
			{
				auto& Context = List.GetQueueContext();
				if constexpr (Begin) Context.RHIBeginBreadcrumbGPU(Node);
				else Context.RHIEndBreadcrumbGPU(Node);
			}
		};

		struct FEndGPUTimingCommand
		{
			FGPUTimingQueryRHIRef Query;

			explicit FEndGPUTimingCommand(FBeginGPUTimingCommand& Begin) : Query(Begin.Query)
			{
				Begin.bClosed = true;
			}

			~FEndGPUTimingCommand() { Query->CancelRecording(); }

			auto Execute(FRHICommandListBase& List) -> void
			{
				auto KeepAlive = Query;
				List.Retain(KeepAlive);
				List.GetQueueContext().RHIEndGPUTiming(*Query);
			}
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
				ExecutingList.GetContext().RHIBeginDrawingViewport(ExecutingList.Retain(Viewport), ExecutingList.Retain(RenderTargetTexture));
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


			std::vector<T> Infos;
			std::vector<TRefCountPtr<FRHIResource>> Resources;
		};

		template<bool Publish>
		struct TTransitionCommand : TAccessCommand<FRHITransitionInfo>
		{
			using TAccessCommand::TAccessCommand;
			void Execute(FRHICommandListBase& List)
			{
				for (auto& Resource : Resources) List.Retain(Resource);
				const FRHIResolvedTransitionBatch Batch(Infos, List.GetPipeline());
				List.GetComputeContext().RHITransition(Batch);
				if constexpr (Publish)
				{
					std::vector<FRHITrackedAccessInfo> Access;
					Access.reserve(Batch.Entries().size());
					for (const auto& [Info, Sources] : Batch.Entries())
						Access.emplace_back(Info.GetResource(), Info.RequiredAfter, Batch.DstPipeline);
					List.GetComputeContext().RHISetTrackedAccess(Access);
				}
			}
		};
		using FTransitionInternalCommand = TTransitionCommand<false>;
		using FTransitionCommand = TTransitionCommand<true>;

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
				Transition->ReplayTransition(List.GetComputeContext(), *List.OpenTransitions, Transition, Begin);
			}
			std::shared_ptr<FRHITransition> Transition;
		};

		struct FAliasingBarrierCommand
		{
			FAliasingBarrierCommand(FRHIViewableResource* InBefore, FRHIViewableResource* InAfter)
				: Before(InBefore), After(InAfter) {}
			auto Execute(FRHICommandListBase& ExecutingList) -> void
			{
				const FRHITransientAliasingBarrier Barrier{ExecutingList.Retain(Before), ExecutingList.Retain(After)};
				for (auto* Resource : {Barrier.Before, Barrier.After})
					if (Resource) FRHITrackedState::Reset(*Resource);
				ExecutingList.GetComputeContext().RHIAliasingBarrier(Barrier);
			}
			TRefCountPtr<FRHIViewableResource> Before, After;
		};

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
				Context.RHIWriteBuffer(ExecutingList.Retain(Buffer), Offset, *Data);
			}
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
					const auto Before = FRHITrackedState::Read(*Target).Access;
					constexpr auto Write = ERHIAccess::TransferWrite;
					const std::array Infos{Before == Write
						? FRHITransitionInfo{Target, {ERHITextureAspect::Color, Data->GetMip(), 1, Data->GetLayer(), 1}, Write, Write}
						: FRHITransitionInfo::Whole(Target, Before, Write)};
					require(ValidateTextureTransition(Infos.front()));
					Context.TransitionLocal(Infos);
					if (Before != Write)
						Context.RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{Target, Write, Context.GetPipeline()}});
				}
				Context.RHIUpdateTexture(*Target, *Data);
			}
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
				auto* Target = ExecutingList.Retain(Shader);
				const auto Bindings = Parameters;
				// Adopt each recorded reference before binding. Discard releases only the unprocessed suffix.
				while (!Parameters.empty())
				{
					TRefCountPtr<FRHIResource> Resource(Parameters.front().Resource, false);
					Parameters = Parameters.subspan(1);
					ExecutingList.Retain(Resource);
				}
				ExecutingList.GetComputeContext().RHISetShaderParameters(Target, Bindings);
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
		Pass.Results.clear();
		Pass.Native.reset();
	}

	namespace RHIPrivate
	{
		// Context eligibility and task placement are fixed for the whole submission.
		struct FTranslationPolicy
		{
			explicit FTranslationPolicy(bool Threaded)
				: bThreaded(Threaded)
				, bEnabled(GDynamicRHI && GetTaskSchedulerWorkerCount() >= 2)
				, bPrimary(bEnabled && GDynamicRHI->RHISupportsParallelTranslate())
				, bChildren(bEnabled && GDynamicRHI->RHISupportsParallelRenderPasses())
			{}

			auto DispatchTarget() const -> FTaskPipe::ETarget
			{
				return bThreaded ? FTaskPipe::ETarget::Worker : FTaskPipe::ETarget::Caller;
			}

			bool bThreaded;
			bool bEnabled;
			bool bPrimary;
			bool bChildren;
			static constexpr size_t MaxCommandsPerTranslate = 256;
		};

		class FTranslationExecutor
		{
		public:
			FTranslationExecutor(FEncoderState& State, size_t& InOpenTransitions, bool Threaded, const Tasks::FTask& Previous)
				: Policy(Threaded)
				, PrimaryPrerequisite(Previous)
				, SubmitPipe(Threaded ? FTaskPipe::ETarget::RHIThread : FTaskPipe::ETarget::Caller, Previous)
				, Immediate(State), OpenTransitions(InOpenTransitions)
			{}

			enum class EScope { Unrestricted, GraphicsSubmission, Serial };

			static auto GetScope(const FRHICommandListBase& Parent) -> EScope
			{
				if (Parent.CurrentBreadcrumb) return EScope::Serial;
				if (!Parent.ActiveGPUSubmission) return EScope::Unrestricted;
				return GDynamicRHI && Parent.ActiveGPUSubmission->Queue == GDynamicRHI->RHIGetQueueCapabilities().Graphics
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
						Group.bParallel = Policy.bChildren && Group.CanTranslateChildren();
					}
					Lists.emplace_back(Attached.release());
				}
				const auto& Storage = *List.Storage;
				const auto Reason = GetTranslationRestriction(Storage, Scope);
				List.bParallelTranslate = Reason == ERestriction::None;
				DURIN_RENDER_TRACE(RHICmdLists, {
					const auto Work = Storage.GetReplayRestriction() != ERestriction::None ? EDispatchWork::Serial
						: Storage.Work == FRHICommandStorage::EWork::Raster ? EDispatchWork::Raster
						: Storage.Work == FRHICommandStorage::EWork::Empty ? EDispatchWork::Empty : EDispatchWork::Transfers;
					Emit(EEvent::Dispatch, {Storage.Id(), SubmissionId, static_cast<uint64>(Work),
						static_cast<uint64>(Scope), List.bParallelTranslate, static_cast<uint64>(Reason)});
				});
				if (List.bParallelTranslate && Scope == EScope::GraphicsSubmission)
					List.RequiredPipeline = ERHIPipeline::Graphics;
				Lists.push_back(std::move(Owner));
			}

		private:
			auto GetTranslationRestriction(const FRHICommandStorage& List, EScope Scope) const -> ERestriction
			{
				if (const auto Reason = List.GetReplayRestriction(); Reason != ERestriction::None) return Reason;
				if (!Policy.bEnabled) return ERestriction::Disabled;
				if (List.Work == FRHICommandStorage::EWork::Empty) return ERestriction::Empty;
				if (Scope == EScope::Serial
					|| (Scope == EScope::GraphicsSubmission && List.Work != FRHICommandStorage::EWork::Raster))
					return ERestriction::Scope;
				return Policy.bPrimary ? ERestriction::None : ERestriction::Unsupported;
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
				std::shared_ptr<FRHIReplayResources> Resources;

				auto CloseChain() -> void
				{
					Resources->Detach();
					if (!PipelineStates.Graphics.Get() && !PipelineStates.AsyncCompute.Get()) return;
					PipelineStates.bRenderPassChild = ChildPass != nullptr;
					Finalized = GDynamicRHI->RHIFinalizeContexts(std::move(PipelineStates));
					require(!PipelineStates.Graphics.Get() && !PipelineStates.AsyncCompute.Get());
					require(bool(Finalized.RenderPassChild) == (ChildPass != nullptr));
				}
			};

			struct FSerialState
			{
#if !DURIN_BUILD_SHIPPING
				uint64 ChainId = 0;
#endif
				std::shared_ptr<FRHIReplayResources> Resources;
			};

			static auto TranslateSlice(std::span<FOwner> Lists, auto Translate) -> void
			{
				for (auto& Owner : Lists)
				{
					// Only unconsumed lists need deferred discard. Retire each list before the next one.
					std::unique_ptr<FRHICommandList> List(Owner.release());
					requiref(List->RecordingState != FRHICommandListBase::ERecordingState::Canceled, "Cannot replay a canceled recording.");
					List->ActivePipeline = ERHIPipeline::None;
					Translate(*List);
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
				List.ReplayResources = Chain.Resources;
				List.bParallelTranslate = true;
				List.ChildPass = Chain.ChildPass;
				List.TranslationContexts = &Chain.PipelineStates;
				Execute(List, Chain);
				List.TranslationContexts = nullptr;
			}

			static auto Translate(FRHICommandList& List, FSerialState& Chain, FEncoderState& Encoder) -> void
			{
				const auto& Storage = *List.Storage;
				const auto& Input = Storage.Resume ? Storage.Resume->Encoder : Encoder;
				List.ReplayResources = Chain.Resources;
				List.bParallelTranslate = false;
				List.GraphicsContextOverride = Input.Override;
				List.RequiredPipeline = Input.Required;
				List.SubmissionContext = Input.Submission;
				if (Input.Submission) List.AttachReplayResources(*Input.Submission);
				if (Storage.Resume || Storage.ImmediateOwner)
				{
					List.BindContext(Input.Pipeline, Input.Active);
					if (Input.Active) List.AttachReplayResources(*Input.Active);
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
			const FTranslationPolicy Policy;
			FRun* OpenPrimary = nullptr;
			// Primary workers can pass an owner-only suffix. The next writer
			// stays on the FIFO behind collection of every earlier reader.
			Tasks::FTask PrimaryPrerequisite;
			FTaskPipe SubmitPipe;

			template<typename F>
			auto EnqueueOwner(const char* Name, const Tasks::FTask& Gate, F Body) -> void
			{
				SubmitPipe.Enqueue(Name, Gate, [this, Body = std::move(Body)](FTaskPipe::FTask& Task) mutable {
					if (Policy.bThreaded) CheckRHIThread();
					TGuardValue Executing(GExecutingRHICommands, true);
					Body(Task);
				});
			}

			auto DispatchChains(std::span<FOwner> Entries,
				const std::shared_ptr<FRHIReplayResources>& Resources) -> void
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
					if (OpenPrimary && (Child || !Parallel)) ClosePrimary();
					if (!Parallel)
					{
						if (!Child) PendingPass = Lists.back()->Storage->Suspend;
						ParentBegin = DispatchSerial(Lists, Pass, PendingPass && PendingPass->bParallel, Resources);
						continue;
					}

					if (OpenPrimary)
					{
						Publish(*OpenPrimary, Lists, false);
						continue;
					}
					auto& Run = Runs.emplace_back();
					Run.Pass = Pass;
					Run.Prerequisite = Child ? ParentBegin : PrimaryPrerequisite;
					DURIN_RENDER_TRACE(All, Run.RunId = NewId());
					DURIN_RENDER_TRACE(RHITranslation, BeginRun(Run.RunId, SubmissionId,
						Child ? EMode::Child : EMode::Primary, Run.Prerequisite.GetTaskId()));
					if (!Child)
					{
						OpenPrimary = &Run;
						Publish(Run, Lists, false);
						continue;
					}

					FTaskPipe ChildDispatch(Policy.DispatchTarget());
					bool PendingChild = false;
					ForEachSlice(Lists, [&](auto Slice, const Tasks::FTask& Gate, size_t, bool Last) {
						if (!PendingChild && Gate.IsCompleted()) Publish(Run, Slice, Last);
						else
						{
							// A pending writer can depend on earlier caller-side replay.
							if (!Policy.bThreaded) SubmitPipe.Close();
							PendingChild = Policy.bThreaded;
							ChildDispatch.Enqueue("RHI.DispatchChild", Gate, [this, &Run, Slice, Last](FTaskPipe::FTask&) {
								Publish(Run, Slice, Last);
							});
							if (!Policy.bThreaded) ChildDispatch.Close();
						}
					});
					Run.Dispatched = ChildDispatch.Close();
					Collect(Run);
				}
			}

			auto ClosePrimary() -> void
			{
				if (auto* Run = std::exchange(OpenPrimary, nullptr))
				{
					Publish(*Run, {}, true);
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
				EnqueueOwner(Run.Pass ? "RHI.CollectChildren" : "RHI.SubmitPrimary", Ready,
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
						// A continuation may resume once all child recordings are published.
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
				if (Policy.bThreaded && Policy.bPrimary)
				{
					// Seal the preceding collection, including any nested work.
					// Close keeps its dependency on this same owner pipe.
					[[maybe_unused]] const auto Prior = SubmitPipe.Close();
					DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::Owner, {Chain.ChainId, SubmissionId,
						Prior.GetTaskId(), Prior.IsCompleted(), std::exchange(LastCollection, 0)}));
					BindMutation(Chain, Lists);
				}
				ForEachSlice(Lists, [&](auto Slice, const Tasks::FTask& Gate, size_t Begin, bool Last) {
					DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::SerialSlice, {Chain.ChainId, Begin,
						Slice.size(), Gate.GetTaskId(), Gate.IsCompleted()}));
					EnqueueOwner("RHI.TranslateSerial", Gate,
						[this, &Chain, Pass, Slice, Last](FTaskPipe::FTask&) {
							TranslateSerial(Chain, Pass, Slice, Last);
						});
				});
				// Nested serial work must finish before handoff and child translation.
				if (Policy.bThreaded)
				{
					auto Closed = SubmitPipe.Close();
					DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Parent, {Chain.ChainId, Closed.GetTaskId()}));
					if (BeginsPass) return Closed;
				}
				return {};
			}

			auto BindMutation(FSerialState& Chain, std::span<FOwner> Lists) -> void
			{
				// Only the last mutation in a contiguous serial run is visible.
				for (const auto& List : Lists | std::views::reverse)
				{
					// Only restricted, mutation-free children can still be recording.
					if (!List->DispatchEvent.IsCompleted())
					{
						require(List->bRenderPassChild && List->Storage->bRequireIndependentGraphics);
						continue;
					}
					auto& Storage = *List->Storage;
					if (!Storage.LastMutation) continue;
					PrimaryPrerequisite = Storage.MutationFence.emplace("RHI.MutationFence");
					DURIN_RENDER_TRACE(RHITranslation, BindMutationFence(Chain.ChainId, Storage.Id(),
						PrimaryPrerequisite.GetTaskId(), Storage.LastEffect));
					break;
				}
			}

			auto TranslateSerial(FSerialState& Chain, FRHIAttachedPass* Pass, std::span<FOwner> Slice, bool Close) -> void
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Commands.Replay");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("commands={}", std::accumulate(Slice.begin(), Slice.end(), size_t{},
					[](size_t Total, const FOwner& List) { return Total + List->Storage->GetCommandCount(); })));
				FReplayResourceScope Scope{Chain.Resources};
				// Only children can arrive in slices. They use the parent graphics context
				// without changing the immediate bindings. Commit only after successful replay.
				auto Encoder = Pass ? FEncoderState{.Override = Pass->Encoder.Active} : Immediate;
				TranslateSlice(Slice, [&](FRHICommandList& List) {
					List.OpenTransitions = &OpenTransitions;
					Translate(List, Chain, Encoder);
				});
				if (Close) DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Finalize, {Chain.ChainId}));
				if (!Pass) Immediate = Encoder;
				if (!Policy.bThreaded) Scope.Resources.reset();
			}

			auto Publish(FRun& Run, std::span<FOwner> Lists, bool Last) -> void
			{
				size_t Begin = 0;
				// A delayed recording can extend a live chain. Order only its new
				// slice behind the previous tail, including an empty close on split.
				auto Launch = [&](size_t Stop, bool Close) {
					auto& Chain = Run.Chains.back();
					auto Slice = Lists.subspan(Begin, Stop - Begin);
					DURIN_RENDER_TRACE(RHITranslation, Emit(EEvent::Slice, {Chain.ChainId, Slice.size(),
						Run.Prerequisite.IsCompleted(), Close}));
					// Inline contexts stay independent, but all translation and handoff
					// share the caller's FIFO with serial replay.
					auto& Pipe = Policy.bThreaded ? Chain.TranslatePipe : SubmitPipe;
					Pipe.Enqueue("RHI.TranslateJob", Run.Prerequisite,
						[this, &Chain, Slice, Pass = Run.Pass, Close](FTaskPipe::FTask&) noexcept {
							DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Translate");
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
					if (Close && Policy.bThreaded)
					{
						Chain.TranslateEvent = Pipe.Close();
					}
					Begin = Stop;
				};
				for (size_t Index = Begin; Index < Lists.size(); ++Index)
				{
					const auto Count = Lists[Index]->Storage->GetCommandCount();
					const auto Current = Run.Chains.empty() ? 0 : Run.Chains.back().Commands;
					if (Run.Chains.empty() || Current > Policy.MaxCommandsPerTranslate
						|| Count > Policy.MaxCommandsPerTranslate - Current)
					{
						if (!Run.Chains.empty()) Launch(Index, true);
						auto& Chain = Run.Chains.emplace_back();
						DURIN_RENDER_TRACE(All, Chain.ChainId = NewId());
						DURIN_RENDER_TRACE(RHITranslation, BeginChain(Chain.ChainId, Run.RunId,
							Run.Chains.size() == 1 ? ESplit::First : ESplit::Budget));
					}
					auto& Commands = Run.Chains.back().Commands;
					Commands = CheckedAddCommandCount(Commands, Count);
				}
				Launch(Lists.size(), Last);
			}

			FEncoderState& Immediate;
			size_t& OpenTransitions;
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

			explicit FBatch(FRHICommandList::FOwner InList, EScope InScope = EScope::Serial)
				: List(std::move(InList)), Scope(InScope) {}

			auto PrepareDispatch(std::vector<Tasks::FTask>& Outstanding) -> void
			{
				if (!List->DispatchEvent.IsCompleted())
				{
					// The writer may still discover children and PSOs. Discard waits only for writers.
					Tasks::FTaskEvent Recordings("RHI.RootRecordings");
					List->PendingRecordings = Recordings;
					Publication = Tasks::Launch("RHI.PublishRoot", [Root = List.get(), Recordings]() mutable {
						for (const auto& Group : Root->Storage->PendingGroups) Recordings.AddPrerequisites(Group->Ready);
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

		class FSubmitState
		{
		public:
			FSubmitState(FState& InOwner, const Tasks::FTask& PreviousReplay)
				: Owner(InOwner)
				, Executor(Owner.Immediate, Owner.OpenTransitions, Owner.RHIThread != nullptr, PreviousReplay)
				, DispatchPipe(Executor.Policy.DispatchTarget()) {}

			auto Begin(bool BeginFrame) -> void
			{
				DURIN_RENDER_TRACE(All, Executor.SubmissionId = Completion.GetTaskId());
				DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::Submission, {Executor.SubmissionId,
					Executor.PrimaryPrerequisite.GetTaskId(), BeginFrame}));
				if (!BeginFrame) return;
				Executor.EnqueueOwner("RHI.BeginFrame", {}, [this](FTaskPipe::FTask&) {
					DURIN_PROFILE_CPU_ZONE_NAMED("RHI.BeginFrame.Replay");
					const FRHIBeginFrameArgs Args{.FrameNumber = Owner.FrameNumber.load(std::memory_order_acquire)};
					if (Owner.Immediate.Override) Owner.Immediate.GetSubmissionContext().RHIBeginFrame(Args);
					else
					{
						check(GDynamicRHI);
						if (auto* Cache = GDynamicRHI->RHIGetPipelineStateCache()) Cache->BeginFrame();
						GDynamicRHI->RHIBeginFrame(Args);
					}
				});
				if (Executor.Policy.bThreaded) Executor.PrimaryPrerequisite = Executor.SubmitPipe.Close();
			}

			auto Dispatch(const std::shared_ptr<FSubmitState>& Self, std::vector<FBatch> Batches) -> void
			{
				if (Batches.empty()) return;
				const auto Gate = Batches.front().Publication;
				if (!Executor.Policy.bThreaded && !Gate.IsCompleted()) Executor.SubmitPipe.Close();
				DispatchPipe.Enqueue("RHI.Dispatch", Gate,
					[Self, Batches = std::move(Batches), First = size_t{}](FTaskPipe::FTask& Task) mutable {
						DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Dispatch");
						// The pipe has satisfied the first gate. Only inspect published recorders.
						size_t End = First;
						size_t Count = 0;
						do
						{
							Count = CheckedAddCommandCount(Count, 1 + Batches[End].List->Storage->AttachedCmdLists.size());
							++End;
						} while (End < Batches.size() && Batches[End].Publication.IsCompleted());
						DURIN_PROFILE_CPU_ZONE_TEXT(std::format("lists={}", End - First));
						auto& Lists = Self->PublishedLists.emplace_back();
						Lists.reserve(Count);
						for (; First < End; ++First)
						{
							auto& Batch = Batches[First];
							Self->Executor.Dispatch(Lists, std::move(Batch.List), Batch.Scope);
						}
						Self->Executor.DispatchChains(Lists, Self->Resources);
						if (First < Batches.size())
						{
							// Inline replay can publish the next recording or throw before it finishes.
							if (!Self->Executor.Policy.bThreaded) Self->Executor.SubmitPipe.Close();
							Task.ExtendTask(Batches[First].Publication);
						}
					});
				if (!Executor.Policy.bThreaded) DispatchPipe.Close();
			}

			auto CloseDispatch(const std::shared_ptr<FSubmitState>& Self) -> Tasks::FTask
			{
				if (!Executor.Policy.bThreaded)
				{
					Executor.ClosePrimary();
					return Executor.SubmitPipe.Close();
				}
				if (!bHasBatches) return Executor.SubmitPipe.Close();
				DispatchPipe.Enqueue("RHI.CloseSubmission", {}, [Self](FTaskPipe::FTask&) {
					Self->Executor.ClosePrimary();
					const auto Last = Self->Executor.SubmitPipe.Close();
					if (!Last.IsCompleted()) Tasks::AddNested(Last);
				});
				return DispatchPipe.Close();
			}

			auto Retire() -> void
			{
				Executor.Retire();
				PublishedLists.clear();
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

			auto Submit() -> void
			{
				TGuardValue Executing(GExecutingRHICommands, true);
				Retire();
				{
					FReplayResourceScope Scope{Resources};
					SubmitCommands();
				}
				Resources.reset();
				if (EnumHasAnyFlags(Flags, ERHISubmitFlags::DeleteResources))
				{
					// Submission retirement follows all translation and precedes the next submission.
					FRHICommandListBase::FEffectScope Release(FRHICommandListBase::EEffect::Mutation);
					for (const auto& Viewport : ViewportsToRelease)
						Viewport->ReleasePresentationTarget();
					ViewportsToRelease.clear();
					DURIN_PROFILE_CPU_ZONE_NAMED("RHI.DeleteDeferredResources");
					DeleteDeferredResources();
				}
				if (GDynamicRHI && !Owner.Immediate.Override
					&& EnumHasAnyFlags(Flags, ERHISubmitFlags::DeleteResources | ERHISubmitFlags::EndFrame))
					GDynamicRHI->RHIProcessDeleteQueue();
				DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::SubmitEnd, {Executor.SubmissionId, 1}));
			}

			// Only caller-side replay can unwind. No worker borrows these lists.
			auto Cancel() -> void
			{
				DURIN_RENDER_TRACE(RHISubmission, Emit(EEvent::SubmitEnd, {Executor.SubmissionId, 0}));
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

			Tasks::FTaskEvent Completion{"RHI.SubmissionClosed"};
			bool bHasBatches = false;
			std::vector<FViewportRHIRef> ViewportsToRelease;
			ERHISubmitFlags Flags = ERHISubmitFlags::None;
			std::shared_ptr<FRHIReplayResources> Resources = std::make_shared<FRHIReplayResources>();

		private:
			FState& Owner;
			FTranslationExecutor Executor;
			FTaskPipe DispatchPipe;
			// Only DispatchPipe appends. Slices borrow the inner buffers, which stay
			// stable when a later publication grows the outer vector.
			std::vector<std::vector<FRHICommandList::FOwner>> PublishedLists;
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
		std::vector<FViewportRHIRef> PendingViewportReleases;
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
			// Bind releases to this exact prefix. An older in-flight delete pass
			// must never consume a target whose final draw is still being recorded.
			if (EnumHasAnyFlags(Flags, ERHISubmitFlags::DeleteResources))
				Closing->ViewportsToRelease.swap(PendingViewportReleases);
			auto Completion = Closing->Completion;
			if (RHIThread)
			{
				auto Ready = Closing->CloseDispatch(Closing);
				FRHIThreadWork Work;
				Work.Execute = [Closing = std::move(Closing)] { Closing->Submit(); };
				RHIThread->EnqueueAfter(std::move(Work), Ready, std::move(Completion));
				return;
			}
			const uint64 Serial = ++LastSubmittedSerial;
			LastCompletion = Completion;
			// A failed inline close still retires its serial. Drop unexecuted
			// captures before waking consumers of the CPU completion event.
			const auto Retire = [&] {
				Closing.reset();
				CompletedSerial.store(Serial, std::memory_order_release);
				Completion.Trigger();
			};
			try
			{
				Closing->CloseDispatch(Closing);
				Closing->Submit();
			}
			catch (...)
			{
				Closing->Cancel();
				Retire();
				throw;
			}
			Retire();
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
				|| (RecordingState == ERecordingState::Recording && Storage && Storage->IsEmpty()));
			Storage = std::move(Other.Storage);
			RecordingState = std::exchange(Other.RecordingState, ERecordingState::MovedFrom);
			MoveRecordingState(Other);
		}
		return *this;
	}

	auto FRHICommandListBase::MoveRecordingState(FRHICommandListBase& Other) noexcept -> void
	{
		GraphicsShaders = std::move(Other.GraphicsShaders);
		DirtyGraphicsSlots = Other.DirtyGraphicsSlots;
		DirtyComputeSlots = Other.DirtyComputeSlots;
		StaticUniformBuffers = std::move(Other.StaticUniformBuffers);
		ActivePipeline = Other.ActivePipeline;
		bHasActiveGraphicsPipelineState = Other.bHasActiveGraphicsPipelineState;
		ActiveComputePipelineState = Other.ActiveComputePipelineState;
		ActiveGraphicsPipeline = std::move(Other.ActiveGraphicsPipeline);
		ActiveComputePipeline = std::move(Other.ActiveComputePipeline);
		ActiveRenderPass = std::move(Other.ActiveRenderPass);
		bRenderPassChild = Other.bRenderPassChild;
		ActiveGPUSubmission = std::move(Other.ActiveGPUSubmission);
		CurrentBreadcrumb = std::exchange(Other.CurrentBreadcrumb, nullptr);
		ActiveTiming = std::exchange(Other.ActiveTiming, nullptr);
		Other.ActivePipeline = ERHIPipeline::None;
		Other.bHasActiveGraphicsPipelineState = false;
		Other.ActiveComputePipelineState = nullptr;
	}

	auto FRHICommandListBase::AllocateCommand(size_t Size, size_t Alignment, ETranslation Translation) -> void*
	{
		requiref(RecordingState == ERecordingState::Recording,
			"RHI commands can only be recorded into a recording command list.");
		check(Storage);
		using EWork = FRHICommandStorage::EWork;
		if (Storage->GetReplayRestriction() == ERestriction::None)
		{
			if (Translation == ETranslation::Ordered)
				Storage->RejectParallelTranslation(ERestriction::SerialCommand);
			else if (Translation == ETranslation::Graphics)
			{
				if (!bRenderPassChild && Storage->Work != EWork::Raster) Storage->RejectParallelTranslation(ERestriction::Mixed);
			}
			else if (bRenderPassChild)
				Storage->RejectParallelTranslation(ERestriction::Mixed);
			else if (Translation == ETranslation::Transfer)
				Storage->TrackWork(EWork::BufferCopies);
		}
		return Storage->AllocateBytes(Size, Alignment);
	}

	auto FRHICommandListBase::CommitCommand(FRHICommandBase& Command, EEffect Effect) -> void
	{
		Storage->Commit(Command);
		if (Effect == EEffect::Mutation)
		{
			Storage->LastMutation = &Command;
			DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Explicit);
		}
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
			for (const auto& Group : Storage->PendingGroups)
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
			requiref(Storage->IsEmpty(), "Finished command list was not submitted.");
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
		requiref(!ActiveGPUSubmission, "FinishRecording requires a closed GPU submission.");
		requiref(!ActiveTiming, "Cannot seal a command list with an open timed breadcrumb.");
		while (CurrentBreadcrumb) EndBreadcrumb();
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

	auto FRHIIndependentSubCommandList::SetShaderParameters(FRHIShader* Shader,
		std::span<const FRHIShaderParameterResource> Parameters) -> void
	{
		require(Shader && (Shader->GetFrequency() == EShaderFrequency::Vertex || Shader->GetFrequency() == EShaderFrequency::Fragment));
		FRHISubCommandList::SetShaderParameters(Shader, Parameters);
	}

	auto FRHISubCommandList::AllowsIndependentTranslation() const -> bool
	{
		return bRenderPassChild && Storage->GetReplayRestriction() == ERestriction::None;
	}

	auto FRHISubCommandList::PreparePublication() -> void
	{
		require(!Publication);
		Publication = std::make_shared<FRHIChildPublication>();
	}

	auto FRHISubCommandList::GetPublication() const -> FRHIChildPublication
	{
			return {Storage->GetDispatchPrerequisite(), AllowsIndependentTranslation()};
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
		bool Restricted = true, Independent = true;
		std::vector<Tasks::FTask> Recordings;
		std::vector<std::shared_ptr<const FRHIChildPublication>> Pending;
		for (const auto& Child : Children)
		{
			require(Child && Child->ActiveRenderPass == Pass);
			Restricted &= Child->Storage->bRequireIndependentGraphics;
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
			Independent &= Result.bIndependent;
		}

		std::shared_ptr<FRHIChildGroup> Late;
		if (!Pending.empty())
		{
			Late = std::make_shared<FRHIChildGroup>();
			Late->bIndependent = Independent;
			auto Publication = Tasks::Launch("RHI.PublishChildGroup", [Late, Pending = std::move(Pending)] {
				for (const auto& Result : Pending)
				{
					Late->bIndependent &= Result->bIndependent;
					if (!Result->Gate.IsCompleted()) Tasks::AddNested(Result->Gate);
				}
				// Nested PSOs extend dispatch only. The child recordings are ready.
				Late->Ready.Trigger();
			}, Recordings, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
			if (!Restricted) AddDispatchPrerequisite(std::move(Publication));
			Storage->PendingGroups.push_back(Late);
		}

		auto Next = std::make_unique<FRHICommandStorage>(CurrentBreadcrumb);
		Next->Resume = std::make_unique<FRHIAttachedPass>();
		Storage->Suspend = Next->Resume.get();
		if (bCompletePass)
		{
			auto& Begin = *Storage->Suspend;
			Begin.Info = Pass;
			Begin.ChildCount = Children.size();
			Begin.Late = Late;
			Begin.bChildrenEligible = Restricted || (!Late && Independent);
			RecordCommand<FCommands::FBeginParallelRenderPassCommand, ETranslation::Ordered>();
		}

		// Split the complete recorder, carrying logical recording state across the pass.
		// The continuing parent keeps its open breadcrumbs.
		Next->ImmediateOwner = Storage->ImmediateOwner;
		Next->AttachedCmdLists = std::move(Storage->AttachedCmdLists);
		Next->DispatchPrerequisites = std::move(Storage->DispatchPrerequisites);
		Next->PendingGroups = std::move(Storage->PendingGroups);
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
		if (bCompletePass) RecordCommand<FCommands::FEndParallelRenderPassCommand, ETranslation::Ordered>();
		bHasActiveGraphicsPipelineState = false;
		ActiveGraphicsPipeline = {};
	}

	auto FRHICommandListBase::BeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc)
		-> FRHIGPUSyncPointRef
	{
		requiref(!ActiveRenderPass && !ActiveGPUSubmission, "GPU submissions cannot nest or begin inside a render pass.");
		auto Recording = std::make_unique<FGPUSubmissionRecording>();
		Recording->Queue = Desc.Queue;
		// An explicit submission pins its physical queue. Scope any necessary
		// pipeline change to the submission, including the replayed begin/end.
		if (GDynamicRHI)
		{
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			if (Queues.HasIndependentComputeQueue())
			{
				Recording->RequiredPipeline = Desc.Queue == Queues.Compute ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
				if (Recording->RequiredPipeline == ERHIPipeline::AsyncCompute || ActivePipeline == ERHIPipeline::AsyncCompute)
				{
					Recording->PreviousPipeline = ActivePipeline;
					SetActivePipeline(Recording->RequiredPipeline);
				}
			}
		}
		RecordCommand<FCommands::FBeginGPUSubmissionCommand, ETranslation::Ordered>(Desc, ActivePipeline, Recording->RequiredPipeline);
		ActiveGPUSubmission = std::move(Recording);
		return ActiveGPUSubmission->Signal;
	}

	auto FRHICommandListBase::EndGPUSubmission() -> void
	{
		requiref(!ActiveRenderPass && ActiveGPUSubmission, "GPU submission end requires a matching begin outside a render pass.");
		if (ActiveGPUSubmission->PreviousPipeline) SetActivePipeline(*ActiveGPUSubmission->PreviousPipeline);
		RecordCommand<FCommands::FEndGPUSubmissionCommand, ETranslation::Ordered>(ActivePipeline, std::move(ActiveGPUSubmission));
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
			const auto Required = ActiveGPUSubmission
				? ActiveGPUSubmission->RequiredPipeline
				: ERHIPipeline::None;
			ValidatePipeline(Pipeline, Required);
		}
		const auto Previous = ActivePipeline;
		if (Previous != Pipeline)
		{
			if (Pipeline != ERHIPipeline::Graphics || Storage->Work == FRHICommandStorage::EWork::Raster)
				Storage->RejectParallelTranslation(ERestriction::Mixed);
			RecordCommand<FCommands::FSwitchPipelineCommand, ETranslation::Primary>(Pipeline);
			SetActivePipeline(Pipeline);
		}
		return Previous;
	}

	auto FRHICommandListBase::SetActivePipeline(ERHIPipeline Pipeline) -> void
	{
		if (Pipeline == ActivePipeline) return;
		ActivePipeline = Pipeline;
		bHasActiveGraphicsPipelineState = false;
		DirtyComputeSlots = 0;
		ActiveComputePipelineState = nullptr;
		ActiveGraphicsPipeline = {};
		ActiveComputePipeline = {};
	}

	auto FRHICommandListBase::BeginBreadcrumb(FRHIEventNameView Name, FRHIGPUTimingQuery* Query) -> void
	{
		PushBreadcrumb(Name, Query, false);
	}

	auto FRHICommandListBase::PushBreadcrumb(FRHIEventNameView Name, FRHIGPUTimingQuery* Query, bool bScoped)
		-> const FRHIBreadcrumbNode*
	{
		require(Storage);
		const auto* Node = Storage->AllocateBreadcrumb(CurrentBreadcrumb, Name, bScoped);
		FCommands::TBreadcrumbCommand<true>::Record(*this, *Node);
		if (Query) ActiveTiming = RecordCommand<FBeginGPUTimingCommand, ETranslation::Ordered>(Query, Node, ActiveTiming);
		CurrentBreadcrumb = Node;
		return Node;
	}

	auto FRHICommandListBase::EndBreadcrumb() -> void
	{
		if (!CurrentBreadcrumb) return;
		requiref(!CurrentBreadcrumb->bScoped, "A scoped GPU breadcrumb must close through its owner.");
		PopBreadcrumb();
	}

	auto FRHICommandListBase::PopBreadcrumb() -> void
	{
		if (ActiveTiming && ActiveTiming->Event == CurrentBreadcrumb)
		{
			RecordCommand<FCommands::FEndGPUTimingCommand, ETranslation::Ordered>(*ActiveTiming);
			ActiveTiming = ActiveTiming->Parent;
		}
		FCommands::TBreadcrumbCommand<false>::Record(*this, *CurrentBreadcrumb);
		CurrentBreadcrumb = CurrentBreadcrumb->Parent;
	}

	FRHIBreadcrumbScope::FRHIBreadcrumbScope(FRHICommandListBase& List, FRHIEventNameView Name,
		FRHIGPUTimingQuery* Query)
		: Commands(List)
	{
		if (!Query && !IsRHICommandDiagnosticsEnabled()) return;
		Node = Commands.PushBreadcrumb(Name, Query, true);
	}

	FRHIBreadcrumbScope::~FRHIBreadcrumbScope()
	{
		if (!Node) return;
		requiref(Commands.CurrentBreadcrumb == Node,
			"GPU breadcrumb scopes must close in nesting order.");
		Commands.PopBreadcrumb();
	}

	auto FRHICommandList::BeginRenderPass(const FRHIRenderPassInfo& Info, FName Name) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BeginRenderPass requires an active graphics pipeline while recording.");
		checkf(!ActiveRenderPass,
			"BeginRenderPass cannot be nested while recording.");
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(Info, Name);
		if (Pass->HasExternalTargets()) Storage->RejectParallelTranslation(ERestriction::PassBoundary);
		Storage->TrackWork(FRHICommandStorage::EWork::Raster);
		RecordCommand<FCommands::FBeginRenderPassCommand, ETranslation::Primary>(Pass);
		ActiveRenderPass = std::move(Pass);
	}

	auto FRHICommandList::EndRenderPass() -> void
	{
		requiref(!bRenderPassChild, "A subcommand list cannot end its parent's render pass.");
		checkf(ActiveRenderPass,
			"EndRenderPass requires a matching BeginRenderPass while recording.");
		RecordCommand<FCommands::FEndRenderPassCommand, ETranslation::Primary>();
		ActiveRenderPass.reset();
	}

	auto FRHICommandList::BeginDrawingViewport(FRHIViewport* Viewport, FRHITexture* RenderTargetTexture) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"BeginDrawingViewport requires an active graphics pipeline while recording.");
		// Beginning a draw may recreate the swapchain and replace the tracked backing.
		RecordMutation<FCommands::FBeginDrawingViewportCommand>(Viewport, RenderTargetTexture);
	}

	auto FRHICommandListImmediate::EndDrawingViewport(FRHIViewport* Viewport, bool bPresent, bool bLockToVsync) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"EndDrawingViewport requires an active graphics pipeline while recording.");
		if (bPresent)
		{
			RecordMutation<FCommands::FEndDrawingViewportCommand>(Viewport, true, bLockToVsync);
			DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Present);
		}
		else
			RecordCommand<FCommands::FEndDrawingViewportCommand, ETranslation::Ordered>(Viewport, false, bLockToVsync);
	}

	auto FRHICommandList::SetGraphicsPipelineState(FRHIGraphicsPipelineState& State) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"SetGraphicsPipelineState requires an active graphics pipeline while recording.");
		GraphicsShaders = State.GetShaders();
		DirtyGraphicsSlots = ~0u;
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
		RecordCommand<FCommands::FSetComputePipelineStateCommand, ETranslation::Ordered>(State);
		ActiveComputePipelineState = &State;
		DirtyComputeSlots = ~0u;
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
		auto Gate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(*Pipeline);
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
		else RecordCommand<FCommands::FValidatePipelineCommand, ETranslation::Ordered>(Request);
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
		DirtyGraphicsSlots = ~0u;
	}
	auto FRHIComputeCommandList::SetComputePipelineState(const FComputePipelineStateRef& Pipeline) -> void
	{
		check(Pipeline);
		const auto& Request = *Pipeline->Compilation;
		check(IsSingleRHIPipeline(ActivePipeline) && !ActiveRenderPass && Request.IsCompute());
		RequirePipeline(Pipeline);
		RecordCommand<FCommands::FSetCachedPipelineStateCommand, ETranslation::Ordered>(Request, Pipeline);
		ActiveComputePipelineState = nullptr;
		ActiveComputePipeline = Pipeline;
		DirtyComputeSlots = ~0u;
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
		// Eligibility depends on stable backing, never the publication visible while recording.
		const bool Independent = ActivePipeline == ERHIPipeline::Graphics && std::ranges::all_of(Infos, [](const auto& Info) {
			if (Info.ExpectedBefore == ERHIAccess::None
				|| EnumHasAnyFlags(Info.ExpectedBefore | Info.RequiredAfter, ERHIAccess::Present))
				return false;
			if (Info.Texture) return !Info.Texture->HasExternalBacking();
			return Info.ExpectedBefore != ERHIAccess::Discard
				&& !EnumHasAnyFlags(Info.Buffer->GetUsage(), EBufferUsageFlags::CPUWriteDiscard);
		});
		if (!Independent) Storage->RejectParallelTranslation(ERestriction::SerialCommand);
		Storage->TrackWork(FRHICommandStorage::EWork::Barriers);

		if (NeedsTrackedAccess(Infos))
			RecordCommand<FCommands::FTransitionInternalCommand, ETranslation::Primary, EEffect::ReadTracked>(Infos);
		else
			RecordCommand<FCommands::FTransitionInternalCommand, ETranslation::Primary>(Infos);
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

	auto FRHIComputeCommandList::AliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void
	{
		checkf(IsSingleRHIPipeline(ActivePipeline), "Resource barriers require an active pipeline.");
		const auto [Before, After] = Barrier;
		requiref(Before != After && !ActiveRenderPass,
			"Transient acquire, handoff or discard requires distinct endpoints outside render passes.");
		for (auto* Resource : {Before, After})
			require(!Resource || Resource->GetResourceType() == ERHIResourceType::Texture
				|| Resource->GetResourceType() == ERHIResourceType::Buffer);
		RecordMutation<FCommands::FAliasingBarrierCommand>(Before, After);
	}

	auto FRHIComputeCommandList::BeginTransition(
		std::shared_ptr<FRHITransition> Transition) -> void
	{
		requiref(Transition, "Split transition begin requires a valid object.");
		FCommands::CheckBarrierScope(*this);
		requiref(Transition->GetSrcPipeline() == ActivePipeline, "Transition begin requires its source pipeline.");
		using FBegin = FCommands::TSplitTransitionCommand<true>;
		if (NeedsTrackedAccess(Transition->GetInfos()))
			RecordCommand<FBegin, ETranslation::Ordered, EEffect::ReadTracked>(std::move(Transition));
		else
			RecordCommand<FBegin, ETranslation::Ordered>(std::move(Transition));
	}

	auto FRHIComputeCommandList::EndTransition(
		std::shared_ptr<FRHITransition> Transition) -> void
	{
		requiref(Transition, "Split transition end requires a valid object.");
		FCommands::CheckBarrierScope(*this);
		requiref(Transition->GetDstPipeline() == ActivePipeline, "Transition end requires its destination pipeline.");
		RecordCommand<FCommands::TSplitTransitionCommand<false>, ETranslation::Ordered>(std::move(Transition));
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
			RecordCommand<FCommands::FCopyBufferCommand, ETranslation::Ordered>(Source, Destination, Regions);
		else
			RecordCommand<FCommands::FCopyBufferCommand, ETranslation::Transfer>(Source, Destination, Regions);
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
		RecordCommand<FCommands::FCopyBufferToTextureCommand, ETranslation::Ordered>(Source, Destination, Regions);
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
		RecordCommand<FCommands::FCopyTextureToBufferCommand, ETranslation::Ordered>(Source, Destination, Regions);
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
		RecordCommand<FCommands::FCopyTextureCommand, ETranslation::Ordered>(Source, Destination, Regions);
	}

	auto FRHICommandList::Draw(const FRHIDrawArguments& Arguments) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"Draw requires an active graphics pipeline while recording.");
		if (Arguments.VertexCount == 0 || Arguments.InstanceCount == 0) return;
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FCommands::FDrawCommand>(Arguments);
	}

	auto FRHICommandList::DrawIndexed(
		const FRHIDrawIndexedArguments& Arguments) -> void
	{
		checkf(ActivePipeline == ERHIPipeline::Graphics,
			"DrawIndexed requires an active graphics pipeline while recording.");
		if (Arguments.IndexCount == 0 || Arguments.InstanceCount == 0) return;
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FCommands::FDrawIndexedCommand>(Arguments);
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

	auto FRHICommandList::DrawIndirect(FRHIBuffer* ArgumentBuffer,
		uint64 Offset) -> void
	{
		ValidateIndirectDrawRecording("DrawIndirect", ArgumentBuffer, Offset, sizeof(FRHIDrawIndirectArguments));
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FCommands::FDrawIndirectCommand>(ArgumentBuffer, Offset);
	}

	auto FRHICommandList::DrawIndexedIndirect(FRHIBuffer* ArgumentBuffer,
		uint64 Offset) -> void
	{
		ValidateIndirectDrawRecording("DrawIndexedIndirect", ArgumentBuffer, Offset, sizeof(FRHIDrawIndexedIndirectArguments));
		ApplyGraphicsStaticSlots();
		RecordIndependentGraphicsCommand<FCommands::FDrawIndexedIndirectCommand>(ArgumentBuffer, Offset);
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
		ApplyComputeStaticSlots();
		RecordCommand<FCommands::FDispatchCommand, ETranslation::Ordered>(GroupCountX, GroupCountY, GroupCountZ);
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
		ApplyComputeStaticSlots();
		RecordCommand<FCommands::FDispatchIndirectCommand, ETranslation::Ordered>(ArgumentBuffer, Offset);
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
		require(Data->GetSize() && Offset <= Buffer->GetSize() && Data->GetSize() <= Buffer->GetSize() - Offset);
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

	auto FRHICommandListBase::UpdateTexture(FRHITexture& Texture,
		std::shared_ptr<const FRHITextureUploadData> Data) -> void
	{
		requiref(Data && Data->MatchesDestination(Texture), "Packed upload does not match the destination texture.");
		RecordMutation<FCommands::FUpdateTextureCommand>(TRefCountPtr<FRHITexture>(&Texture), std::move(Data), false);
		DURIN_RENDER_TRACE(RHITranslation, Storage->LastEffect = EMutation::Upload);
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
		CanonicalizeShaderParameters(CanonicalParameters);
		Storage->TrackBindings(IsInsideRenderPass(), CanonicalParameters);
		RecordIndependentGraphicsCommand<FCommands::FSetShaderParametersCommand>(InShader, CanonicalParameters);
	}

	auto FRHIComputeCommandList::GetScratchShaderParameters() -> std::vector<FRHIShaderParameterResource>&
	{
		Storage->ScratchShaderParameters.clear();
		return Storage->ScratchShaderParameters;
	}

	void FRHIComputeCommandList::ApplyStaticSlots(FRHIShader* Shader, uint32 DirtySlots)
	{
		if (!Shader || Shader->GetStaticBindings().empty()) return;
		auto& Parameters = GetScratchShaderParameters();
		for (const auto& Entry : Shader->GetStaticBindings())
		{
			if (!(DirtySlots & (1u << static_cast<uint32>(Entry.StaticSlot)))) continue;
			auto* Uniform = GetStaticUniformBuffer(Entry.StaticSlot);
			require(Uniform);
			Parameters.push_back({Uniform, Entry.SetIndex, Entry.BindingIndex, 0, Entry.Type, 0,
				Entry.ResourceIndex == INDEX_NONE_U32 ? Uniform->GetSize() : 0, Entry.ResourceIndex});
		}
		if (!Parameters.empty()) SetShaderParameters(Shader, Parameters);
	}

	void FRHIComputeCommandList::ApplyComputeStaticSlots()
	{
		if (!DirtyComputeSlots) return;
		auto* Shader = ActiveComputePipeline ? ActiveComputePipeline->GetShader() : ActiveComputePipelineState->GetShader();
		ApplyStaticSlots(Shader, DirtyComputeSlots);
		DirtyComputeSlots = 0;
	}

	auto FRHICommandList::ApplyGraphicsStaticSlots() -> void
	{
		if (!bHasActiveGraphicsPipelineState || !DirtyGraphicsSlots) return;
		for (const auto& Shader : GraphicsShaders)
			ApplyStaticSlots(Shader.GetReference(), DirtyGraphicsSlots);
		DirtyGraphicsSlots = 0;
	}

	void FRHIStaticUniformBuffers::Add(FRHIUniformBuffer& Uniform)
	{
		const auto Slot = Uniform.GetLayout().StaticSlot;
		if (Slot == ERHIUniformBufferStaticSlot::Count) return;
		require(Slot < ERHIUniformBufferStaticSlot::Count);
		auto& Binding = Slots[static_cast<size_t>(Slot)];
		checkf(!Binding || Binding.GetReference() == &Uniform,
			"Different uniform buffers assigned to static slot {} in one batch", static_cast<uint32>(Slot));
		Binding = &Uniform;
	}

	void FRHIComputeCommandList::SetStaticUniformBuffers(const FRHIStaticUniformBuffers& Bindings)
	{
		require(IsRecording());
		for (size_t Index = 0; Index < Bindings.Slots.size(); ++Index)
		{
			auto& Current = StaticUniformBuffers.Slots[Index];
			if (Current.GetReference() == Bindings.Slots[Index].GetReference()) continue;
			DirtyGraphicsSlots |= 1u << Index;
			DirtyComputeSlots |= 1u << Index;
			Current = Bindings.Slots[Index];
		}
	}

	auto FRHIComputeCommandList::SetStaticUniformBuffer(ERHIUniformBufferStaticSlot Slot, FRHIUniformBuffer* Uniform) -> void
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		require(!Uniform || Uniform->GetLayout().StaticSlot == Slot);
		auto& Binding = StaticUniformBuffers.Slots[static_cast<size_t>(Slot)];
		if (Binding.GetReference() == Uniform) return;
		DirtyGraphicsSlots |= 1u << static_cast<uint32>(Slot);
		DirtyComputeSlots |= 1u << static_cast<uint32>(Slot);
		Binding = Uniform;
	}
	auto FRHIComputeCommandList::GetStaticUniformBuffer(ERHIUniformBufferStaticSlot Slot) const -> FRHIUniformBuffer*
	{
		require(IsRecording() && Slot < ERHIUniformBufferStaticSlot::Count);
		return StaticUniformBuffers.Slots[static_cast<size_t>(Slot)].GetReference();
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
	{
		require(!ActiveRenderPass && !ActiveTiming);
		if (!CommandList.IsFinished() || CommandList.bRenderPassChild || CommandList.DispatchEvent.IsValid())
			RHITerminateOnFailure("QueueCommandList", "Command list is not finished or is a render-pass child");
		if (CommandList.Storage->IsEmpty() && CommandList.Storage->DispatchPrerequisites.empty())
		{
			CommandList.MarkAdmitted();
			return;
		}
		Executor->QueueCommandList(FOwner(new FRHICommandList(std::move(CommandList))));
	}

	auto FRHICommandListImmediate::QueueCommandList(FOwner CommandList) -> void
	{
		require(CommandList && CommandList->bRootRecording && !ActiveRenderPass && !ActiveTiming);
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
			&& !ActiveTiming && !HasOpenBufferLocks()
			&& !ActiveGPUSubmission;
	}

	auto FRHICommandListImmediate::QueueViewportRelease(FViewportRHIRef Viewport) -> void
	{
		check(IsInRenderingThread() && Viewport);
		Executor->State->PendingViewportReleases.push_back(std::move(Viewport));
	}

	auto FRHICommandListImmediate::ImmediateFlush(
		EImmediateFlushType FlushType,
		ERHISubmitFlags SubmitFlags) -> void
	{
		if (FlushType == EImmediateFlushType::WaitForOutstandingTasksOnly)
		{
			const auto& Outstanding = Executor->State->Outstanding;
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
	auto FRHICommandListBase::PollReadbacks() -> void { RecordCommand<FCommands::FPollReadbacksCommand, ETranslation::Ordered>(); }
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
		});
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
		if (CommandListImmediate.Storage->IsEmpty())
		{
			return;
		}
		// Move the entire recorded stream. Only the producer's logical state
		// continues across a segment boundary, including open passes and late draw counts.
		auto Next = std::make_unique<FRHICommandStorage>(CommandListImmediate.CurrentBreadcrumb);
		Next->ImmediateOwner = this;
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
			|| CommandListImmediate.ActiveTiming)
		{
			RHITerminateOnFailure("RHI submission", "InvalidCommandList");
		}
		SealImmediateSegment();

		const bool BeginFrame = EnumHasAnyFlags(SubmitFlags, ERHISubmitFlags::BeginFrame);
		if (BeginFrame) State->CloseSubmission();
		auto Batches = std::exchange(State->PendingBatches, {});
		std::erase_if(State->Outstanding, [](const Tasks::FTask& Task) { return Task.IsCompleted(); });
		for (auto& Batch : Batches) Batch.PrepareDispatch(State->Outstanding);

		if (!State->SubmitState)
		{
			State->SubmitState = std::make_shared<FState::FSubmitState>(*State, State->GetLastCompletion());
			State->SubmitState->Begin(BeginFrame);
		}
		auto& Submission = *State->SubmitState;
		Submission.bHasBatches |= !Batches.empty();
		auto Completion = Submission.Completion;
		try
		{
			Submission.Dispatch(State->SubmitState, std::move(Batches));
			if (!State->RHIThread && SubmitFlags == ERHISubmitFlags::None && Submission.bHasBatches) Submission.DrainCaller();
		}
		catch (...)
		{
			if (State->RHIThread) RHITerminateOnFailure("RHI submission", "DispatchFailed");
			State->Outstanding.clear();
			auto Failed = std::move(State->SubmitState);
			Failed->Cancel();
			Failed.reset();
			Completion.Trigger();
			throw;
		}
		if (SubmitFlags != ERHISubmitFlags::None) State->CloseSubmission(SubmitFlags);
		return Completion;
	}

	auto FRHICommandListExecutor::ExecuteSynchronousOperation(
		bool bFlushRecordedCommands,
		std::function<void()> Operation) -> void
	{
		check(Operation);
		ExecuteSynchronousContextOperation(
			bFlushRecordedCommands,
			[Operation = std::move(Operation)](IRHICommandContext&) mutable {
				Operation();
			});
	}

	auto FRHICommandListExecutor::ExecuteSynchronousContextOperation(
		bool bFlushRecordedCommands,
		std::function<void(IRHICommandContext&)> Operation) -> void
	{
		PrepareSynchronousOperation(bFlushRecordedCommands);
		SubmitContextOperation(std::move(Operation)).Wait();
	}

	auto FRHICommandListExecutor::PrepareSynchronousOperation(bool bFlushRecordedCommands) -> void
	{
		checkf(!CommandListImmediate.HasOpenBufferLocks(),
			"A synchronous RHI operation requires every buffer lock to be unlocked.");
		if (bFlushRecordedCommands) Submit(ERHISubmitFlags::None);
		State->CloseSubmission();
	}

	auto FRHICommandListExecutor::SubmitContextOperation(std::function<void(IRHICommandContext&)> Operation) -> FRHICommandListFence
	{
		check(Operation);
		if (!State->RHIThread)
		{
			Operation(State->Immediate.GetQueueContext());
			return {}; // Inline execution has already completed on the caller.
		}

		FRHIThreadWork Work;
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
		FRHICommandListFence(Completion).Wait();
	}

} // namespace Durin
