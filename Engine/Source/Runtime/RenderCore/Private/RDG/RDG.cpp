#include "RDGBuilderInternal.h"
#include "RDG/RDGBufferTransfer.h"
#include "RDG/RDGTextureTransfer.h"
#include "RDG/RDGParameterStruct.h"
#include "RHIGPUReadback.h"
#include "RHICommandList.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"
#include "Templates/GuardValue.h"
#include "Tasks/Pipe.h"
#include "Tasks/TaskScheduler.h"
#include "Backend/RHITextureUpload.h"
#include "Backend/RHIValidation.h"

namespace Durin::RDGPrivate
{
	static thread_local bool GInSetupTask = false;

	auto RequireOutsideSetupTask() -> void
	{
		requiref(!GInSetupTask, "RDG setup tasks cannot modify graph declarations");
	}

	namespace
	{
		auto ExternalContractsEqual(const FGraphResource& Left, const FGraphResource& Right) -> bool
		{
			if (Left.Kind != Right.Kind
				|| Left.InitialAccess != Right.InitialAccess
				|| Left.DeclaredFinalAccess != Right.DeclaredFinalAccess)
				return false;
			if (Left.Kind == ERDGResourceKind::Texture)
				return TextureDescriptionsEqual(Left.GraphTexture->Desc, Right.GraphTexture->Desc);
			return BufferDescriptionsEqual(Left.GraphBuffer->GetDesc(), Right.GraphBuffer->GetDesc());
		}

	}

	auto DescribeTexture(const FRHITexture& Texture) -> FRHITextureDesc
	{
		FRHITextureDesc Desc(Texture.GetDimension());
		Desc.Extent = {static_cast<int32>(Texture.GetSizeX()),
			static_cast<int32>(Texture.GetSizeY())};
		Desc.Depth = static_cast<uint16>(Texture.GetSizeZ());
		Desc.Format = Texture.GetFormat();
		Desc.ArraySize = Texture.GetArraySize();
		Desc.NumMips = Texture.GetNumMips();
		Desc.NumSamples = Texture.GetNumSamples();
		Desc.Flags = Texture.GetFlags();
		return Desc;
	}

	auto TextureDescriptionsEqual(const FRHITextureDesc& Left,
		const FRHITextureDesc& Right) -> bool
	{
		return Left.Dimension == Right.Dimension
			&& Left.Flags == Right.Flags && Left.Format == Right.Format
			&& Left.Extent == Right.Extent && Left.Depth == Right.Depth
			&& Left.ArraySize == Right.ArraySize
			&& Left.NumMips == Right.NumMips
			&& Left.NumSamples == Right.NumSamples;
	}

	auto BufferDescriptionsEqual(const FRHIBufferDesc& Left,
		const FRHIBufferDesc& Right) -> bool
	{
		return Left.Size == Right.Size && Left.Stride == Right.Stride
			&& Left.Usage == Right.Usage;
	}

}

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FRDGBufferReadbackParameters)

	using namespace RDGPrivate;
	namespace
	{
		auto GetPassParameterAllocation(const FGraphParameterStorage& Storage, std::string_view Name,
			const void* Parameters, size_t AllocationIndex,
			const void* LifetimeIdentity) -> const FGraphParameterAllocation&
		{
			auto* Allocation = AllocationIndex < Storage.Allocations.size()
				? Storage.Allocations[AllocationIndex] : nullptr;
			requiref(Parameters && Allocation && LifetimeIdentity && Storage.Lifetime.get() == LifetimeIdentity
				&& Allocation->Parameters.GetContents() == Parameters && Allocation->bConstructed,
				"parameter allocation invalid: {}", Name);
			return *Allocation;
		}

		struct FTextureUploadParameters final
		{
			FRDGTextureAccess Texture;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGTextureAccessMetadata<FTextureUploadParameters, decltype(Texture)>(
						"Texture", offsetof(FTextureUploadParameters, Texture))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FTextureUploadParameters>(
					"FTextureUploadParameters", Members);
				return &Metadata;
			}
		};

		constexpr auto RDGCopyDestination(FRDGBufferParameter Range) -> FRDGBufferAccess
		{
			return {Range, ERDGUse::Write, ERHIAccess::TransferWrite, true};
		}

		BEGIN_RDG_PARAMETERS(FBufferUploadParameters)
			RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FBufferUploadParameters)

		BEGIN_RDG_PARAMETERS(FExtractionParameters)
			RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
			RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FExtractionParameters)

		BEGIN_RDG_PARAMETERS(FBufferCopyParameters)
			RDG_PARAMETER_FIELD(Source, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
			RDG_PARAMETER_FIELD(Destination, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FBufferCopyParameters)

	}

	auto AddReadbackTexturePass(FRDGBuilder& Graph, FRDGEventName Name, FRDGTextureRef Texture,
		FRHITextureOffset3D Offset, FRHITextureExtent3D Extent, std::function<void(FByteBuffer)> Completion)
		-> FRDGPassHandle
	{
		const TRDGTextureAccess<ERHIAccess::TransferRead> Source{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		return AddEnqueueCopyPass(Graph, Name, Source,
			[Offset, Extent, Deliver = std::move(Completion)](FRHICommandListImmediate& Commands,
				FRHITexture* Input, FRHITextureSubresourceRange) mutable {
				Commands.EnqueueTextureSnapshot(Input, Offset, Extent, std::move(Deliver));
			});
	}

	auto AddEnqueueCopyPass(FRDGBuilder& Graph, FRDGEventName Name, TRDGTextureAccess<ERHIAccess::TransferRead> Source,
		TMoveOnlyFunction<void(FRHICommandListImmediate&, FRHITexture*, FRHITextureSubresourceRange)> EnqueueCopy)
		-> FRDGPassHandle
	{
		require(Source.Texture && EnqueueCopy);
		return AddEnqueueCopyPass(Graph, Name, std::array{Source},
			[Copy = std::move(EnqueueCopy)](FRHICommandListImmediate& Commands, const auto& Sources) mutable {
				Copy(Commands, Sources[0].Texture, Sources[0].Range);
			});
	}

	auto AddCopyBufferPass(FRDGBuilder& Graph, std::string_view Name, FRDGBufferParameter Source,
		FRDGBufferParameter Destination) -> FRDGPassHandle
	{
		require(Source.GetBuffer() && Destination.GetBuffer());
		require(EnumHasAllFlags(Source.GetBuffer()->GetUsage(), EBufferUsageFlags::SourceCopy));
		require(EnumHasAllFlags(Destination.GetBuffer()->GetUsage(), EBufferUsageFlags::DestinationCopy));
		auto Validate = [Source, Destination] {
			const auto Src = Source.GetRange();
			const auto Dst = Destination.GetRange();
			requiref(Src.Size && Src.Size == Dst.Size, "buffer copy size mismatch");
			if (Source.GetBuffer() == Destination.GetBuffer())
				requiref(std::max(Src.Offset, Dst.Offset) - std::min(Src.Offset, Dst.Offset) >= Src.Size,
					"buffer copy ranges overlap");
		};
		if (Source.IsResolved() && Destination.IsResolved()) Validate();
		else Graph.State->BufferFinalizers.emplace_back(Validate);
		auto Parameters = Graph.AllocParameters<FBufferCopyParameters>();
		Parameters->Source = RDGCopySource(Source);
		Parameters->Destination = RDGCopyDestination(Destination);
		return Graph.AddPass(Name, ERDGPassType::Copy, Parameters,
			[](FRHICommandList& Commands, const FBufferCopyParameters& P) {
				const auto Src = P.Source.Binding.GetRange();
				const auto Dst = P.Destination.Binding.GetRange();
				const std::array Regions{FRHIBufferCopyRegion{Src.Offset, Dst.Offset, Src.Size}};
				Commands.CopyBuffer(P.Source.Binding.GetBuffer()->GetRHI(), P.Destination.Binding.GetBuffer()->GetRHI(), Regions);
			});
	}

	auto EnqueueRDGBufferReadback(FRHICommandListImmediate& Commands,
		const FRDGBufferAccess& Source, FRHIGPUBufferReadback& Request) -> void
	{
		require(Source.Use == ERDGUse::Read && Source.Access == ERHIAccess::TransferRead);
		const auto Range = Source.Binding.GetRange();
		require(Range.Size && Range.Size <= UINT32_MAX && Range.Offset <= UINT32_MAX);
		FRDGRecordingScope::ForCommandList(Commands).ValidateReadback(Source);
		Request.EnqueueCopy(Commands, Source.Binding.GetBuffer()->GetRHI(),
			static_cast<uint32>(Range.Size), static_cast<uint32>(Range.Offset));
	}

	FRDGBuilder::FRDGBuilder()
		: State(std::make_unique<FState>())
	{
		State->Compiled = std::make_unique<FCompiledState>();
		static std::atomic<uint64> NextOwner{1};
		State->Owner = NextOwner.fetch_add(1, std::memory_order_relaxed);
	}

	auto FRDGBuilder::GetBlackboard() -> FRDGBlackboard& { return State->Blackboard; }

	auto FRDGBuilder::AddSetupTask(TMoveOnlyFunction<void()> Task, Tasks::FPipe* Pipe,
		std::span<const Tasks::FTask> Prerequisites, Tasks::ETaskPriority Priority, bool bCondition,
		ERDGSetupTaskWaitPoint WaitPoint) -> Tasks::FTask
	{
		RequireBuilding();
		require(Task);
		require(WaitPoint == ERDGSetupTaskWaitPoint::Compile || WaitPoint == ERDGSetupTaskWaitPoint::Resources
			|| WaitPoint == ERDGSetupTaskWaitPoint::Execute);
		auto Run = [Body = std::move(Task)]() mutable {
			TGuardValue<bool> Guard(RDGPrivate::GInSetupTask, true);
			Body();
		};
		if (!bCondition || !IsTaskSchedulerRunning())
		{
			require(Tasks::Wait(Prerequisites));
			Run();
			return {};
		}

		// Allocate the graph's reference before launch. The task can finish before Launch returns.
		auto& Pending = WaitPoint == ERDGSetupTaskWaitPoint::Compile ? State->CompileSetupTasks
			: WaitPoint == ERDGSetupTaskWaitPoint::Resources ? State->ResourceSetupTasks : State->ExecuteSetupTasks;
		auto& Handle = Pending.emplace_back();
		Handle = Pipe ? Pipe->Launch("RDG.SetupTask", std::move(Run), Prerequisites, Priority)
			: Tasks::Launch("RDG.SetupTask", std::move(Run), Prerequisites, Priority);
		return Handle;
	}

	auto FRDGBuilder::WaitForParallelSetupTasks(ERDGSetupTaskWaitPoint WaitPoint) -> void
	{
		auto Drain = [](std::vector<Tasks::FTask>& Pending) {
			if (Pending.empty()) return;
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.WaitForSetupTasks");
			require(Tasks::Wait(Pending));
			Pending.clear();
		};
		Drain(State->CompileSetupTasks);
		if (WaitPoint != ERDGSetupTaskWaitPoint::Compile) Drain(State->ResourceSetupTasks);
		if (WaitPoint == ERDGSetupTaskWaitPoint::Execute) Drain(State->ExecuteSetupTasks);
	}

	auto FRDGBuilder::AllocObjectStorage(size_t Size, size_t Alignment) -> void*
	{
		return State->Root.Alloc(Size, Alignment);
	}

	auto FRDGBuilder::RegisterObjectDestructor(void* Object, void (*Destroy)(void*)) -> void
	{
		State->Root.TrackObject(Object, Destroy);
	}

	auto FRDGBuilder::RequireBuilding() const -> void
	{
		RDGPrivate::RequireOutsideSetupTask();
		requiref(State->Lifecycle == ERDGBuilderState::Building,
			"render graph declarations require Building state");
	}

	auto FRDGBuilder::BeginStorageConstruction() -> void
	{
		RequireBuilding();
		++State->PendingConstructions;
	}

	auto FRDGBuilder::EndStorageConstruction() -> void
	{
		--State->PendingConstructions;
	}

	auto FRDGBuilder::GetState() const -> ERDGBuilderState
	{ return State->Lifecycle; }

	auto FRDGBuilder::GetGPUCompletion() const -> FRHIGPUSyncPointRef
	{
		const auto& Execution = State->Execution;
		if (State->Lifecycle != ERDGBuilderState::Recorded || Execution.SubmissionSyncPoints.empty()) return {};
		return Execution.SubmissionSyncPoints.back();
	}

	auto FRDGBuilder::HasCompiledPlan() const -> bool
	{ return State->bCompiled; }

	auto FRDGBuilder::CompileForTesting(const FRHIQueueCapabilities* Queues, const FRDGResourceAllocator* Allocator)
		-> std::expected<RDGPrivate::EQueueMode, std::string>
	{
		if (State->Lifecycle != ERDGBuilderState::Building)
			return std::unexpected("builder consumed");
		State->Lifecycle = ERDGBuilderState::Compiling;
		if (auto Result = Compile(Queues, Allocator); !Result)
		{
			WaitForParallelSetupTasks(ERDGSetupTaskWaitPoint::Execute);
			return std::unexpected(Result.error());
		}
		State->Lifecycle = ERDGBuilderState::Preparing;
		return State->Compiled->Queues.Mode;
	}

	auto FRDGBuilder::AllocateParameterStorage(size_t Size,
		size_t Alignment, const FRDGParameterLayout& Layout,
		void (*Destroy)(const void*), std::weak_ptr<void>& OutLifetime,
		size_t& OutAllocationIndex) -> void*
	{
		RequireBuilding();
		auto& Storage = State->ParameterStorage;
		if (!Storage.Lifetime) Storage.Lifetime = std::make_shared<uint8>();
		auto* Data = State->Root.Alloc(Size, Alignment);
		auto* Allocation = State->Root.AllocNoDestruct<FGraphParameterAllocation>(
			FRDGParameterStruct(Data, Layout, *this), Destroy);
		OutLifetime = Storage.Lifetime;
		OutAllocationIndex = Storage.Allocations.size();
		Storage.Allocations.push_back(Allocation);
		return Data;
	}

	auto FRDGBuilder::MarkParameterStorageConstructed(size_t AllocationIndex)
		-> void
	{
		require(AllocationIndex < State->ParameterStorage.Allocations.size());
		State->ParameterStorage.Allocations[AllocationIndex]->bConstructed = true;
	}

	auto FRDGBuilder::RegisterUniformBuffer(const void* Data, const FRDGParametersMetadata& Type) -> void
	{
		State->UniformBuffers.emplace(Data, FGraphUniformBuffer{static_cast<const std::byte*>(Data), Type});
	}

	auto FRDGBuilder::ContainsUniformBuffer(const void* Data) const -> bool
	{
		return State->UniformBuffers.contains(Data);
	}

	FRDGParameterStruct::FRDGParameterStruct(const void* InContents, const FRDGParameterLayout& InLayout, const FRDGBuilder& InGraph)
		: Contents(InContents), Layout(InLayout), Graph(InGraph), Owner(InGraph.State->Owner)
	{
		check(Contents && Layout.Metadata);
	}

	auto FRDGBuilder::SetDrawCounter(FRHIDrawCounter* Counter) -> void
	{
		RequireBuilding();
		State->DrawCounter = Counter;
	}

	auto FRDGBuilder::SetNameScope(std::string_view Scope) -> void
	{
		RequireBuilding();
		State->NameScope = Scope;
	}

	auto FRDGBuilder::FState::RegisterExternalResource(FGraphResource Resource, const void* Identity) -> uint32
	{
		const auto Existing = ExternalResources.find(Identity);
		if (Existing != ExternalResources.end())
		{
			const auto& Canonical = Resources[Existing->second];
			requiref(ExternalContractsEqual(Canonical, Resource),
				"external contract conflict: {} and {}", Canonical.Name, Resource.Name);
			return Existing->second;
		}
		const uint32 Index = static_cast<uint32>(Resources.size());
		AddResource(std::move(Resource));
		ExternalResources.emplace(Identity, Index);
		return Index;
	}

	auto FRDGBuilder::RegisterExternalTexture(
		const FTextureRHIRef& Texture, std::string_view Name,
		ERHIAccess InitialAccess, ERHIAccess FinalAccess) -> FRDGTextureRef
	{
		return RegisterExternalTexture(Texture, Name, InitialAccess, FinalAccess, {});
	}

	auto FRDGBuilder::RegisterExternalTexture(
		const FTextureRHIRef& Texture, std::string_view Name,
		ERHIAccess InitialAccess, ERHIAccess FinalAccess, std::shared_ptr<FRHITextureViewCache> ViewCache)
		-> FRDGTextureRef
	{
		RequireBuilding();
		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Texture;
		Resource.Texture = Texture;
		if (Texture) Resource.GraphTexture.reset(new FRDGTexture(State->Owner, static_cast<uint32>(State->Resources.size()), DescribeTexture(*Texture)));
		Resource.InitialAccess = InitialAccess;
		Resource.DeclaredFinalAccess = FinalAccess;
		Resource.bExternal = true;
		const uint32 Index = State->RegisterExternalResource(std::move(Resource), Texture.GetReference());
		if (ViewCache) State->Resources[Index].ExternalViewCache = std::move(ViewCache);
		return State->Resources[Index].GraphTexture.get();
	}

	auto FRDGBuilder::CreateTexture(
		const FRDGTextureDesc& Desc, std::string_view Name,
		ERHIAccess FinalAccess) -> FRDGTextureRef
	{
		RequireBuilding();
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Texture;
		auto TextureDesc = Desc.Texture;
		for (const auto& Capture : State->TextureCaptures)
			if (Capture.Request.bReadback && Capture.Request.Name == Resource.Name)
				TextureDesc.Flags |= ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback;
		Resource.GraphTexture.reset(new FRDGTexture(State->Owner, Index, TextureDesc));
		Resource.ObservationTag = Desc.ObservationTag;
		Resource.DeclaredFinalAccess = FinalAccess;
		State->AddResource(std::move(Resource));
		return State->Resources[Index].GraphTexture.get();
	}

	auto FRDGBuilder::GetTextureDesc(FRDGTextureRef Texture) const -> std::optional<FRHITextureDesc>
	{
		if (!Texture || Texture->Owner != State->Owner || Texture->Index >= State->Resources.size()) return std::nullopt;
		const auto& Resource = State->Resources[Texture->Index];
		if (Resource.Kind != ERDGResourceKind::Texture) return std::nullopt;
		return Resource.GraphTexture->Desc;
	}

	auto FRDGBuilder::ValidateTextureView(FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range, ETextureCreateFlags RequiredUsage) -> void
	{
		RequireBuilding();
		const auto Desc = GetTextureDesc(Texture);
		requiref(Desc,
			"resource handle invalid");
		requiref(EnumHasAllFlags(Desc->Flags, RequiredUsage),
			"required access invalid");
		requiref(Range.Aspects != ERHITextureAspect::None
			&& EnumHasAllFlags(GetTextureAspects(Desc->Format), Range.Aspects)
			&& Range.NumMips != 0 && Range.FirstMip < Desc->NumMips
			&& Range.NumMips <= Desc->NumMips - Range.FirstMip
			&& Range.NumArrayLayers != 0 && Range.FirstArrayLayer < Desc->ArraySize
			&& Range.NumArrayLayers <= Desc->ArraySize - Range.FirstArrayLayer
			&& (RequiredUsage != ETextureCreateFlags::Storage
				|| (Range.Aspects == ERHITextureAspect::Color && Range.NumMips == 1)),
			"texture range invalid");
	}

	auto FRDGBuilder::CreateSRV(FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range) -> FRDGTextureSRVRef
	{
		ValidateTextureView(Texture, Range, ETextureCreateFlags::ShaderResource);
		return State->AllocView<FRDGTextureSRV>(Texture, Range);
	}

	auto FRDGBuilder::CreateUAV(FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range) -> FRDGTextureUAVRef
	{
		ValidateTextureView(Texture, Range, ETextureCreateFlags::Storage);
		return State->AllocView<FRDGTextureUAV>(Texture, Range);
	}

	auto FRDGBufferView::GetNativeDesc() const -> FRHIBufferViewDesc
	{
		const auto Range = GetRange();
		const auto Offset = static_cast<uint32>(Range.Offset);
		const auto Size = static_cast<uint32>(Range.Size);
		if (Format != EPixelFormat::Unknown) return {Offset, Size, ERHIBufferViewType::Formatted, Format};
		const auto Type = EnumHasAnyFlags(GetBuffer()->GetUsage(), EBufferUsageFlags::ByteAddressBuffer)
			? ERHIBufferViewType::ByteAddressStorage : ERHIBufferViewType::StructuredStorage;
		return {Offset, Size, Type};
	}

	FRDGBufferView::FRDGBufferView(FRDGBufferParameter Binding, ERDGParameterMemberKind InKind, EPixelFormat InFormat)
		: FRDGBufferParameter(Binding), Format(InFormat), ViewKind(InKind) {}

	auto FRDGBuilder::ValidateBufferView(const FRDGBufferView* View, EBufferUsageFlags AllowedUsage) -> void
	{
		auto* Buffer = View->GetBuffer();
		requiref(Buffer && Buffer->Owner == State->Owner, "buffer view requires a resource from this graph");
		requiref(EnumHasAnyFlags(Buffer->GetUsage(), AllowedUsage), "buffer view usage invalid");
		auto Validate = [View, Buffer] {
			const auto Range = View->GetRange();
			requiref(Range.Fits(Buffer->GetDesc().Size), "buffer view range invalid");
			requiref(ValidateBufferViewDesc(Buffer->GetDesc(), View->GetNativeDesc()).has_value(),
				"Invalid RDG storage buffer view at byte offset {} with size {} and buffer stride {}.",
				Range.Offset, Range.Size, Buffer->GetStride());
		};
		if (View->IsResolved()) Validate();
		else State->BufferFinalizers.emplace_back(Validate);
	}

	auto FRDGBuilder::CreateSRV(FRDGBufferParameter Binding, EPixelFormat Format) -> FRDGBufferSRVRef
	{
		RequireBuilding();
		auto* View = State->AllocView<FRDGBufferSRV>(Binding, Format);
		ValidateBufferView(View, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer
			| EBufferUsageFlags::ByteAddressBuffer | EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::UnorderedAccess);
		return View;
	}

	auto FRDGBuilder::CreateUAV(FRDGBufferParameter Binding, EPixelFormat Format) -> FRDGBufferUAVRef
	{
		RequireBuilding();
		auto* View = State->AllocView<FRDGBufferUAV>(Binding, Format);
		ValidateBufferView(View, EBufferUsageFlags::UnorderedAccess);
		return View;
	}

	auto FRDGBuilder::CreateBufferRange(FRDGBufferRef Buffer,
		TMoveOnlyFunction<FRDGBufferInterval()> Resolve) -> FRDGBufferParameter
	{
		RequireBuilding();
		require(Buffer && Buffer->Owner == State->Owner && Resolve);
		auto* Interval = AllocObject<FRDGBufferInterval>();
		State->BufferFinalizers.emplace_back([Buffer, Interval, Resolve = std::move(Resolve)]() mutable {
			*Interval = Resolve();
			requiref(Interval->Fits(Buffer->GetDesc().Size), "buffer range invalid");
		});
		FRDGBufferParameter Binding;
		Binding.Buffer = Buffer;
		Binding.Deferred = Interval;
		return Binding;
	}

	auto FRDGBuilder::FindExternalBuffer(FRHIBuffer* Buffer) const -> FRDGBufferRef
	{
		if (!Buffer) return {};
		const auto Found = State->ExternalResources.find(Buffer);
		if (Found == State->ExternalResources.end() || State->Resources[Found->second].Kind != ERDGResourceKind::Buffer) return {};
		return State->Resources[Found->second].GraphBuffer.get();
	}

	auto FRDGBuilder::RegisterExternalBuffer(const FBufferRHIRef& Buffer,
		std::string_view Name, ERHIAccess InitialAccess,
		ERHIAccess FinalAccess) -> FRDGBufferRef
	{
		RequireBuilding();

		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Buffer;
		Resource.Buffer = Buffer;
		if (Buffer) Resource.GraphBuffer.reset(new FRDGBuffer(State->Owner, static_cast<uint32>(State->Resources.size()), Buffer->GetDesc()));
		Resource.InitialAccess = InitialAccess;
		Resource.DeclaredFinalAccess = FinalAccess;
		Resource.bExternal = true;
		const uint32 Index = State->RegisterExternalResource(std::move(Resource), Buffer.GetReference());
		return State->Resources[Index].GraphBuffer.get();
	}

	auto FRDGBuilder::CreateBuffer(const FRDGBufferDesc& Desc,
		std::string_view Name, ERHIAccess FinalAccess) -> FRDGBufferRef
	{
		requiref(Desc.Buffer.Size, "buffer range invalid");
		return DeclareBuffer(Desc, Name, FinalAccess);
	}

	auto FRDGBuilder::CreateBuffer(const FRDGBufferDesc& Desc, std::string_view Name,
		uint32 BytesPerElement, TMoveOnlyFunction<uint64()> NumElements, ERHIAccess FinalAccess) -> FRDGBufferRef
	{
		require(!Desc.Buffer.Size && BytesPerElement && NumElements);
		auto* Buffer = DeclareBuffer(Desc, Name, FinalAccess);
		State->BufferFinalizers.emplace_back([Buffer, BytesPerElement, Count = std::move(NumElements)]() mutable {
			const uint64 N = Count();
			requiref(N && N <= UINT32_MAX / BytesPerElement, "buffer element count invalid");
			Buffer->Description.Size = static_cast<uint32>(N * BytesPerElement);
		});
		return Buffer;
	}

	auto FRDGBuilder::DeclareBuffer(const FRDGBufferDesc& Desc,
		std::string_view Name, ERHIAccess FinalAccess) -> FRDGBuffer*
	{
		RequireBuilding();
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Buffer;
		Resource.GraphBuffer.reset(new FRDGBuffer(State->Owner, Index, Desc.Buffer));
		Resource.ObservationTag = Desc.ObservationTag;
		Resource.DeclaredFinalAccess = FinalAccess;
		State->AddResource(std::move(Resource));
		return State->Resources[Index].GraphBuffer.get();
	}

	auto FRDGBuilder::GetTextureUploadDesc(FRDGTextureRef Texture) -> const FRHITextureDesc&
	{
		requiref(Texture && Texture->Owner == State->Owner && Texture->Index < State->Resources.size()
			&& State->Resources[Texture->Index].Kind == ERDGResourceKind::Texture,
			"resource handle invalid");
		const auto& Desc = Texture->Desc;
		requiref(EnumHasAllFlags(Desc.Flags, ETextureCreateFlags::DestinationCopy),
			"required access invalid");
		return Desc;
	}

	auto FRDGBuilder::QueueTextureUpload(FRDGTextureRef Texture, uint32 Mip,
		uint32 Layer, const FUpdateTextureRegion2D& Region, uint32 SourcePitch, FByteView Source) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto& Desc = GetTextureUploadDesc(Texture);
		auto Data = FRHITextureUploadData::Pack2D(Desc, Mip, Layer, Region, SourcePitch, Source);
		requiref(Data,
			"texture range invalid");
		return QueueTextureUploadData(Texture, std::move(*Data));
	}

	auto FRDGBuilder::QueueTextureUpload(FRDGTextureRef Texture, uint32 Mip,
		const FUpdateTextureRegion3D& Region, uint32 RowPitch, uint32 DepthPitch, FByteView Source) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto& Desc = GetTextureUploadDesc(Texture);
		auto Data = FRHITextureUploadData::Pack3D(Desc, Mip, Region, RowPitch, DepthPitch, Source);
		requiref(Data,
			"texture range invalid");
		return QueueTextureUploadData(Texture, std::move(*Data));
	}

	auto FRDGBuilder::QueueTextureUploadData(FRDGTextureRef Texture,
		std::shared_ptr<const FRHITextureUploadData> Data) -> FRDGPassHandle
	{
		const bool bFull = Data->IsFullOverwrite();
		auto Parameters = AllocParameters<FTextureUploadParameters>();
		Parameters->Texture = {Texture, {ERHITextureAspect::Color, Data->GetMip(), 1, Data->GetLayer(), 1},
			bFull ? ERDGUse::Write : ERDGUse::ReadWrite, ERHIAccess::TransferWrite, bFull};
		return AddPass("TextureUpload_" + std::to_string(State->Passes.size()),
			ERDGPassType::Copy, Parameters,
			[Data = std::move(Data)](FRHICommandList& Commands, const FTextureUploadParameters& Params) {
				if (Data->IsVolume()) Commands.UpdateTexture3D(Params.Texture.Texture->GetRHI(), Data);
				else Commands.UpdateTexture2D(Params.Texture.Texture->GetRHI(), Data);
			});
	}

	namespace
	{
		using FUploadOwner = std::shared_ptr<const FRHIBufferUploadData>;

		auto StructuredDesc(uint32 Stride, EBufferUsageFlags Usage, uint64 Bytes = 0) -> FRDGBufferDesc
		{
			requiref(Stride && Bytes <= UINT32_MAX && Bytes % Stride == 0, "buffer range invalid");
			return {.Buffer = FRHIBufferDesc(static_cast<uint32>(Bytes), Stride, EBufferUsageFlags::StructuredBuffer
				| EBufferUsageFlags::ShaderResource | EBufferUsageFlags::DestinationCopy | Usage)};
		}
	}

	auto FRDGBuilder::QueueBufferUpload(FRDGBufferRef Buffer,
		uint32 Offset, FByteView Data) -> FRDGPassHandle
	{
		return QueueBufferUploadData({Buffer, Offset, Data.size()}, AllocObject<FUploadOwner>(FRHIBufferUploadData::Copy(Data)));
	}

	auto FRDGBuilder::QueueBufferUploadOwned(FRDGBufferRef Buffer,
		uint32 Offset, FByteBuffer Data) -> FRDGPassHandle
	{
		const auto Size = Data.size();
		return QueueBufferUploadData({Buffer, Offset, Size}, AllocObject<FUploadOwner>(FRHIBufferUploadData::Take(std::move(Data))));
	}

	auto FRDGBuilder::QueueBufferUploadOwned(FRDGBufferRef Buffer,
		uint32 Offset, TMoveOnlyFunction<FByteBuffer()> Data) -> FRDGPassHandle
	{
		require(Data);
		return QueueBufferUploadPayload(Buffer, Offset, [Resolve = std::move(Data)]() mutable {
			return FRHIBufferUploadData::Take(Resolve());
		});
	}

	auto FRDGBuilder::QueueBufferUploadPayload(FRDGBufferRef Buffer, uint32 Offset,
		TMoveOnlyFunction<FUploadOwner()> Resolve) -> FRDGPassHandle
	{
		require(Resolve);
		auto* Owner = AllocObject<FUploadOwner>();
		const auto Binding = CreateBufferRange(Buffer, [Owner, Offset, Resolve = std::move(Resolve)]() mutable {
			*Owner = Resolve();
			require(*Owner);
			return FRDGBufferInterval{Offset, (*Owner)->GetSize()};
		});
		return QueueBufferUploadData(Binding, Owner);
	}

	auto FRDGBuilder::QueueBufferUploadData(FRDGBufferParameter Binding, const FUploadOwner* Data) -> FRDGPassHandle
	{
		const auto* Buffer = Binding.GetBuffer();
		requiref(Buffer && Buffer->Owner == State->Owner, "resource handle invalid");
		requiref(EnumHasAllFlags(Buffer->GetUsage(), EBufferUsageFlags::DestinationCopy), "required access invalid");
		auto Parameters = AllocParameters<FBufferUploadParameters>();
		Parameters->Buffer = RDGCopyDestination(Binding);
		const auto* Upload = &Parameters->Buffer.Binding;
		const std::string Name = "BufferUpload_" + std::to_string(State->Passes.size());
		const auto Pass = AddPass(Name, ERDGPassType::Copy, Parameters,
			[Data](FRHICommandList& Commands, const FBufferUploadParameters& Params) {
				const auto& Target = Params.Buffer.Binding;
				Commands.WriteBuffer(Target.GetBuffer()->GetRHI(), static_cast<uint32>(Target.GetRange().Offset), *Data);
			});
		State->Passes[Pass.Index]->BufferUpload = Upload;
		return Pass;
	}

	auto FRDGBuilder::CreateStructuredBuffer(std::string_view Name, uint32 Stride,
		FByteView Data, EBufferUsageFlags AdditionalUsage) -> FRDGBufferRef
	{
		const auto Buffer = CreateBuffer(StructuredDesc(Stride, AdditionalUsage, Data.size()), Name);
		QueueBufferUpload(Buffer, 0, Data);
		return Buffer;
	}

	auto FRDGBuilder::CreateStructuredBufferOwned(std::string_view Name, uint32 Stride,
		FByteBuffer Data, EBufferUsageFlags AdditionalUsage) -> FRDGBufferRef
	{
		const auto Buffer = CreateBuffer(StructuredDesc(Stride, AdditionalUsage, Data.size()), Name);
		QueueBufferUploadOwned(Buffer, 0, std::move(Data));
		return Buffer;
	}

	auto FRDGBuilder::CreateStructuredBufferOwned(std::string_view Name, uint32 Stride,
		TMoveOnlyFunction<FByteBuffer()> Data, EBufferUsageFlags AdditionalUsage) -> FRDGBufferRef
	{
		require(Data);
		auto* Owner = AllocObject<FUploadOwner>();
		const auto Buffer = CreateBuffer(StructuredDesc(Stride, AdditionalUsage), Name, Stride,
			[Owner, Stride, Resolve = std::move(Data)]() mutable {
				auto Bytes = Resolve();
				requiref(!Bytes.empty() && Bytes.size() % Stride == 0, "buffer range invalid");
				*Owner = FRHIBufferUploadData::Take(std::move(Bytes));
				return (*Owner)->GetData().size() / Stride;
			});
		QueueBufferUploadData(Buffer, Owner);
		return Buffer;
	}

	auto RDGPrivate::FGraphResource::GetExtractionUse(uint32 Index) const -> FLoweredParameter
	{
		const auto& Layout = *GetRDGParameterLayout<FExtractionParameters>();
		const auto& Element = Layout.Elements[GraphTexture ? Layout.TextureElements.front() : Layout.BufferElements.front()];
		auto Use = MakeParameterUse(*Layout.Leaves[Element.LeafIndex].Metadata, Element);
		Use.ResourceIndex = Index;
		Use.Use = ERDGUse::Read;
		Use.Access = GetFinalAccess();
		if (GraphTexture)
		{
			const auto& Desc = GraphTexture->Desc;
			Use.TextureRange = {GetTextureAspects(Desc.Format), 0, Desc.NumMips, 0, Desc.ArraySize};
		}
		return Use;
	}

	auto FRDGBuilder::QueueTextureExtraction(
		FRDGTextureRef Texture, FTextureRHIRef* Destination,
		ERHIAccess FinalAccess) -> void
	{
		RequireBuilding();
		requiref(Texture && Texture->Owner == State->Owner && Texture->Index < State->Resources.size()
			&& State->Resources[Texture->Index].Kind
				== ERDGResourceKind::Texture,
			"texture extraction handle invalid: index={} actual={}",
			Texture ? Texture->Index : UINT32_MAX, static_cast<uint64>(FinalAccess));
		requiref(Destination && IsExportAccessAllowed(ERDGResourceKind::Texture, FinalAccess),
			"texture extraction invalid: index={} final-access={}", Texture->Index, static_cast<uint64>(FinalAccess));
		requiref(!State->Resources[Texture->Index].IsExported(), "texture extraction duplicate: index={}", Texture->Index);
		requiref(std::ranges::none_of(State->Resources, [&](const FGraphResource& Existing) {
			return Existing.Extraction && Existing.Extraction->TextureDestination == Destination;
		}), "texture extraction destination reused: index={}", Texture->Index);
		const auto& Desc = Texture->Desc;
		requiref(Desc.NumMips && Desc.ArraySize && GetTextureAspects(Desc.Format) != ERHITextureAspect::None,
			"texture range invalid for extraction");
		State->Resources[Texture->Index].Extraction = std::make_unique<FGraphExtraction>(
			FGraphExtraction{.FinalAccess = FinalAccess, .TextureDestination = Destination});
	}

	auto FRDGBuilder::QueueBufferExtraction(
		FRDGBufferRef Buffer, FBufferRHIRef* Destination,
		ERHIAccess FinalAccess) -> void
	{
		RequireBuilding();
		requiref(Buffer && Buffer->Owner == State->Owner && Buffer->Index < State->Resources.size()
			&& State->Resources[Buffer->Index].Kind
				== ERDGResourceKind::Buffer,
			"buffer extraction handle invalid: index={} actual={}",
			Buffer ? Buffer->Index : UINT32_MAX, static_cast<uint64>(FinalAccess));
		requiref(Destination && IsExportAccessAllowed(ERDGResourceKind::Buffer, FinalAccess),
			"buffer extraction invalid: index={} final-access={}", Buffer->Index, static_cast<uint64>(FinalAccess));
		requiref(!State->Resources[Buffer->Index].IsExported(), "buffer extraction duplicate: index={}", Buffer->Index);
		requiref(std::ranges::none_of(State->Resources, [&](const FGraphResource& Existing) {
			return Existing.Extraction && Existing.Extraction->BufferDestination == Destination;
		}), "buffer extraction destination reused: index={}", Buffer->Index);
		State->Resources[Buffer->Index].Extraction = std::make_unique<FGraphExtraction>(
			FGraphExtraction{.FinalAccess = FinalAccess, .BufferDestination = Destination});
	}

	FRDGPass::FRDGPass(const FInitializer& Init, EMode InMode)
		: Name(Init.Name), Type(Init.Type), Mode(InMode),
		  TextureStates(Init.Allocator), BufferStates(Init.Allocator), TextureViews(Init.Allocator),
		  BufferViews(Init.Allocator), UniformBuffers(Init.Allocator), Producers(Init.Allocator),
		  CrossPipelineConsumers(Init.Allocator), Parameters(Init.Parameters)
	{
		checkf(!Name.empty(), "pass name empty");
		check(IsSentinel() == (Parameters == nullptr));
	}

	FRDGPass::~FRDGPass() = default;

	auto FRDGBuilder::PreparePass(FRDGEventName Event, ERDGPassType Type, const void* Parameters,
		size_t AllocationIndex, const std::shared_ptr<void>& Lifetime,
		size_t PassSize, size_t PassAlignment) -> FRDGPass::FInitializer
	{
		RequireBuilding();
		auto Name = Event.GetName();
		const auto& Allocation = GetPassParameterAllocation(State->ParameterStorage, Name, Parameters, AllocationIndex, Lifetime.get());
		const auto& Scope = State->NameScope;
		const bool bCopyName = !Name.empty() && (!Event.IsStatic() || !Scope.empty());
		const size_t NameSize = bCopyName ? Name.size() + (Scope.empty() ? 0 : Scope.size() + 1) : 0;
		require(NameSize <= SIZE_MAX - PassSize);
		// Copy dynamic names immediately after the concrete pass and its inline lambda.
		auto* Storage = static_cast<std::byte*>(State->Root.Alloc(PassSize + NameSize, PassAlignment));
		if (bCopyName)
		{
			auto* Text = reinterpret_cast<char*>(Storage + PassSize);
			auto* Out = Text;
			if (!Scope.empty())
			{
				Out = std::copy(Scope.begin(), Scope.end(), Out);
				*Out++ = '/';
			}
			std::copy(Name.begin(), Name.end(), Out);
			Name = {Text, NameSize};
		}
		return {Name, Type, State->Root.GetArrayAllocator(), &Allocation.Parameters, Storage};
	}

	auto FRDGBuilder::AddParameterizedPass(FRDGPass* NewPass) -> FRDGPassHandle
	{
		FPassPtr Owner(NewPass);
		auto& Pass = *NewPass;
		const uint32 Index = static_cast<uint32>(State->Passes.size());
		Pass.DrawCounter = State->DrawCounter;
		State->SetupPassResources(Index, Pass);
		State->Passes.push_back(std::move(Owner));
		if (!State->TextureCaptures.empty() && !State->bInCapturePass) VisualizePassOutputs(Pass);
		return {State->Owner, Index};
	}

	auto FRDGBuilder::RequestTextureCapture(FRDGTextureCaptureRequest Request) -> void
	{
		RequireBuilding();
		requiref(!State->bInCapturePass && !Request.Name.empty() && Request.CreateContentCapturePass,
			"Invalid or recursive texture capture request");
		Request.Name = State->Qualify(Request.Name);
		State->TextureCaptures.push_back({std::move(Request)});
	}

	auto FRDGBuilder::VisualizePassOutputs(const FRDGPass& Pass) -> void
	{
		TGuardValue<bool> Guard(State->bInCapturePass, true);
		const auto& Parameters = Pass.GetParameters();
		EnumerateAccesses(Parameters, [&](const FRDGParameter&, const FLoweredParameter& Use, bool) {
			if (Use.Kind != ERDGResourceKind::Texture
				|| !IsWriteUse(Use.Use) || !Use.bStore) return;

			// A capture can append resources and passes. Only graph object pointers survive vector growth.
			const FRDGTextureParameter Source{State->Resources[Use.ResourceIndex].GraphTexture.get(), Use.TextureRange};
			for (auto& Capture : State->TextureCaptures)
				if (const auto Id = Capture.ShouldCapture(State->Resources[Use.ResourceIndex].Name))
					Capture.Request.CreateContentCapturePass(*this, Source, *Id);
		});
	}

	auto FRDGBuilder::MarkPassRoot(FRDGPassHandle Pass,
		std::string_view Reason) -> void
	{
		RequireBuilding();
		requiref(Pass.Owner == State->Owner && Pass.Index < State->Passes.size(),
			"root handle invalid: index={}",
			Pass.Index);
		State->Passes[Pass.Index]->bRoot = true;
		if (Diagnostics) Diagnostics->RootReasons[Pass.Index] = Reason;
	}

	auto FRDGBuilder::AddDispatchHint(FRDGPassHandle Pass) -> void
	{
		RequireBuilding();
		requiref(Pass.Owner == State->Owner && Pass.Index < State->Passes.size(),
			"pass handle invalid: index={}",
			Pass.Index);
		State->Passes[Pass.Index]->bDispatchAfter = true;
	}

	auto FRDGBuilder::SetRasterPass(FRDGPassHandle Pass, const FRDGRasterPassOptions& Options) -> void
	{
		RequireBuilding();
		auto& Declaration = *State->Passes[Pass.Index];
		auto& Slots = Declaration.RasterAttachmentIndices;
		auto& Count = Declaration.RasterAttachmentCount;
		Count = 0;
		std::optional<uint32> DepthIndex;
		const auto& Parameters = Declaration.GetParameters();
		Parameters.Enumerate([&](const FRDGParameter& Parameter) {
			FParameterAccesses Uses;
			if (!Parameters.LowerParameter(Parameter, Uses)) return;
			const auto& Use = Uses.Primary;
			const uint32 UseIndex = static_cast<uint32>(Use.Element - Parameters.GetLayout().Elements.data());
			requiref(!Use.bPassManagedTransition, "raster binding unsupported: {} use {}", Declaration.Name, UseIndex);
			if (!Use.bGraphAttachment) return;
			if (Use.Access == ERHIAccess::ColorAttachmentReadWrite)
			{
				requiref(Count < MaxSimultaneousRenderTargets, "Too many color attachments: {}", Declaration.Name);
				requiref(Use.ColorSlot == Count, "Raster pass '{}' requires contiguous color slots starting at zero.", Declaration.Name);
				Slots[Count++] = UseIndex;
			}
			else
			{
				requiref(!DepthIndex, "raster binding unsupported: {} has multiple depth attachments", Declaration.Name);
				DepthIndex = UseIndex;
			}
		});
		requiref(Count || DepthIndex,
			"raster binding unsupported: {} has {} color and {} depth attachments", Declaration.Name, Count, DepthIndex.has_value());
		if (DepthIndex) Slots[Count++] = *DepthIndex;
		Declaration.Raster = Options;
		if (Options.bManualRenderPass)
		{
			require(Declaration.Mode == FRDGPass::EMode::Immediate);
			Declaration.Raster->bAllowMerge = false;
		}
	}

	auto FRDGBuilder::SetPassAsyncComputeEligible(FRDGPassHandle Pass, bool bEligible) -> void
	{
		RequireBuilding();
		requiref(Pass.Owner == State->Owner && Pass.Index < State->Passes.size()
			&& (!bEligible || State->Passes[Pass.Index]->Type == ERDGPassType::Compute),
			"async pass invalid: index={}",
			Pass.Index);
		State->Passes[Pass.Index]->bAsyncComputeEligible = bEligible;
	}

	auto FRDGBuilder::Configure(const FRDGBuilderOptions& Options) -> void
	{
		RequireBuilding();
		State->Options = Options;
	}

	auto FRDGBuilder::AddPassDependency(FRDGPassHandle Producer,
		FRDGPassHandle Consumer) -> void
	{
		RequireBuilding();
		requiref(Consumer.Owner == State->Owner && Consumer.Index < State->Passes.size(),
			"consumer handle invalid: {} -> {}", Producer.Index, Consumer.Index);
		requiref(Producer.Owner == State->Owner && Producer.Index < State->Passes.size(),
			"producer handle invalid: {} -> {}", Producer.Index, Consumer.Index);
		requiref(Producer.Index < Consumer.Index, "dependency not forward: {} -> {}", Producer.Index, Consumer.Index);
		auto& Producers = State->Passes[Consumer.Index]->Producers;
		const FRDGPass::FProducer Explicit{Producer.Index};
		auto Existing = std::ranges::find(Producers, Producer.Index, &FRDGPass::FProducer::PassIndex);
		if (Existing == Producers.end()) Producers.push_back(Explicit);
		else *Existing = Explicit;
	}
}
