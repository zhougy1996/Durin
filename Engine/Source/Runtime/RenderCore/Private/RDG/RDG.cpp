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
		Desc.ClearValue = Texture.GetClearValue();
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
		BEGIN_RDG_PARAMETERS(FTextureUploadParameters)
			RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FTextureUploadParameters)

		constexpr auto RDGCopyDestination(FRDGBufferRef Buffer) -> FRDGBufferAccess
		{
			return {Buffer, ERDGUse::Write, ERHIAccess::TransferWrite, true};
		}

		BEGIN_RDG_PARAMETERS(FBufferUploadParameters)
			RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FBufferUploadParameters)

		BEGIN_RDG_PARAMETERS(FBufferCopyParameters)
			RDG_PARAMETER_FIELD(Source, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
			RDG_PARAMETER_FIELD(Destination, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FBufferCopyParameters)

	}

	auto AddReadbackTexturePass(FRDGBuilder& Graph, FRHIEventNameView Name, FRDGTextureRef Texture,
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

	auto AddEnqueueCopyPass(FRDGBuilder& Graph, FRHIEventNameView Name, TRDGTextureAccess<ERHIAccess::TransferRead> Source,
		TMoveOnlyFunction<void(FRHICommandListImmediate&, FRHITexture*, FRHITextureSubresourceRange)> EnqueueCopy)
		-> FRDGPassHandle
	{
		require(Source.Texture && EnqueueCopy);
		return AddEnqueueCopyPass(Graph, Name, std::array{Source},
			[Copy = std::move(EnqueueCopy)](FRHICommandListImmediate& Commands, const auto& Sources) mutable {
				Copy(Commands, Sources[0].Texture, Sources[0].Range);
			});
	}

	auto AddCopyBufferPass(FRDGBuilder& Graph, FRHIEventNameView Name, FRDGBufferRef Destination,
		uint32 DestinationOffset, FRDGBufferRef Source, uint32 SourceOffset, uint32 NumBytes) -> FRDGPassHandle
	{
		require(Source && Destination);
		require(EnumHasAllFlags(Source->GetUsage(), EBufferUsageFlags::SourceCopy));
		require(EnumHasAllFlags(Destination->GetUsage(), EBufferUsageFlags::DestinationCopy));
		if (Source == Destination)
		{
			requiref(std::max(SourceOffset, DestinationOffset) - std::min(SourceOffset, DestinationOffset) >= NumBytes,
				"buffer copy ranges overlap");
			// The RHI tracks a single transfer access for the entire buffer.
			const auto Scratch = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(NumBytes, 1,
				EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy)}, "CopyScratch");
			AddCopyBufferPass(Graph, "CopyToScratch", Scratch, 0, Source, SourceOffset, NumBytes);
			return AddCopyBufferPass(Graph, Name, Destination, DestinationOffset, Scratch, 0, NumBytes);
		}
		auto Validate = [=] {
			requiref((FRDGBufferInterval{SourceOffset, NumBytes}.Fits(Source->GetDesc().Size)
				&& FRDGBufferInterval{DestinationOffset, NumBytes}.Fits(Destination->GetDesc().Size)), "buffer copy range invalid");
		};
		if (Source->HasSize() && Destination->HasSize()) Validate();
		else Graph.State->BufferFinalizers.emplace_back(Validate);
		auto* Transfer = Graph.AllocObject<FRDGBufferTransfer>();
		Transfer->DestinationOffset = DestinationOffset;
		Transfer->SourceOffset = SourceOffset;
		Transfer->NumBytes = NumBytes;
		auto* Parameters = Graph.AllocParameters<FBufferCopyParameters>();
		Parameters->Source = RDGCopySource(Source);
		Parameters->Destination = RDGCopyDestination(Destination);
		return Graph.AddPassInternal<true>(Name, Parameters, ERDGPassFlags::Copy,
			[](FRHICommandList& Commands, const FBufferCopyParameters& P, const FRDGBufferTransfer& Data) {
				const std::array Regions{FRHIBufferCopyRegion{Data.SourceOffset, Data.DestinationOffset, Data.NumBytes}};
				Commands.CopyBuffer(P.Source.Buffer->GetRHI(), P.Destination.Buffer->GetRHI(), Regions);
			}, Transfer);
	}

	auto AddEnqueueCopyPass(FRDGBuilder& Graph, FRHIEventNameView Name, FRHIGPUBufferReadback& Readback,
		FRDGBufferRef Source, uint32 NumBytes, uint32 Offset) -> FRDGPassHandle
	{
		auto* Parameters = Graph.AllocParameters<FRDGBufferReadbackParameters>();
		Parameters->Source = RDGCopySource(Source);
		return Graph.AddPass(Name, Parameters, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
			[&Readback, Offset, NumBytes](FRHICommandList& Commands, const FRDGBufferReadbackParameters& P) {
				EnqueueRDGBufferReadback(Commands, P.Source, Readback, Offset, NumBytes);
			});
	}

	auto EnqueueRDGBufferReadback(FRHICommandList& Commands,
		const FRDGBufferAccess& Source, FRHIGPUBufferReadback& Request, uint32 Offset, uint32 NumBytes) -> void
	{
		require(Source.Buffer && Source.Use == ERDGUse::Read && Source.Access == ERHIAccess::TransferRead);
		requiref((FRDGBufferInterval{Offset, NumBytes}.Fits(Source.Buffer->GetDesc().Size)), "buffer readback range invalid");
		auto* Buffer = FRDGRecordingScope::ForCommandList(Commands).GetReadbackBuffer(Source.Buffer);
		Request.EnqueueCopy(Commands, Buffer, NumBytes, Offset);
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
		std::span<const Tasks::FTask> Prerequisites, Tasks::ETaskPriority Priority, bool bCondition) -> Tasks::FTask
	{
		RequireBuilding();
		require(Task);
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
		auto& Handle = State->SetupTasks.emplace_back();
		Handle = Pipe ? Pipe->Launch("RDG.SetupTask", std::move(Run), Prerequisites, Priority)
			: Tasks::Launch("RDG.SetupTask", std::move(Run), Prerequisites, Priority);
		return Handle;
	}

	auto FRDGBuilder::WaitForSetupTasks() -> void
	{
		if (State->SetupTasks.empty()) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.WaitForSetupTasks");
		require(Tasks::Wait(State->SetupTasks));
		State->SetupTasks.clear();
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

	bool FRDGBuilder::IsPassCulled(FRDGPassHandle Pass) const
	{
		require(GetState() == ERDGBuilderState::Recorded && Pass.Owner == State->Owner && Pass.Index < State->Compiled->Retained.size());
		return !State->Compiled->Retained[Pass.Index];
	}

	auto FRDGBuilder::GetState() const -> ERDGBuilderState
	{ return State->Lifecycle; }

	auto FRDGBuilder::GetGPUCompletion() const -> FRHIGPUSyncPointRef
	{
		const auto& Execution = State->Execution;
		if (State->Lifecycle != ERDGBuilderState::Recorded || Execution.SubmissionSyncPoints.empty()) return {};
		return Execution.SubmissionSyncPoints.back();
	}

	auto FRDGBuilder::AllocUniformBuffer(const void* Data, const FRDGParameterLayout& Layout) -> FGraphUniformBuffer*
	{
		require(Layout.Metadata->UniformLayout && Layout.RenderTargetsOffset == INDEX_NONE_U32);
		return AllocObject<FGraphUniformBuffer>(State->Owner, FRDGParameterStruct(Data, Layout));
	}

	auto FRDGBuilder::ContainsUniformBuffer(FRDGUniformBufferRef Ref) const -> bool
	{
		return Ref && Ref.GetUniformBuffer()->Owner == State->Owner;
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

	FRDGBufferView::FRDGBufferView(FRDGBufferViewDesc InDesc, ERDGParameterMemberKind InKind, EPixelFormat InFormat)
		: Format(InFormat), ViewKind(InKind), Desc(InDesc) {}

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
		if (Buffer->HasSize()) Validate();
		else State->BufferFinalizers.emplace_back(Validate);
	}

	auto FRDGBuilder::CreateSRV(FRDGBufferViewDesc Desc, EPixelFormat Format) -> FRDGBufferSRVRef
	{
		RequireBuilding();
		auto* View = State->AllocView<FRDGBufferSRV>(Desc, Format);
		ValidateBufferView(View, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer
			| EBufferUsageFlags::ByteAddressBuffer | EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::UnorderedAccess);
		return View;
	}

	auto FRDGBuilder::CreateUAV(FRDGBufferViewDesc Desc, EPixelFormat Format) -> FRDGBufferUAVRef
	{
		RequireBuilding();
		auto* View = State->AllocView<FRDGBufferUAV>(Desc, Format);
		ValidateBufferView(View, EBufferUsageFlags::UnorderedAccess);
		return View;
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
		uint32 Layer, const FUpdateTextureRegion2D& Region, uint32 SourcePitch, FByteView Source, ERDGPassFlags Flags) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto& Desc = GetTextureUploadDesc(Texture);
		auto Data = FRHITextureUploadData::Pack2D(Desc, Mip, Layer, Region, SourcePitch, Source);
		requiref(Data,
			"texture range invalid");
		return QueueTextureUploadData(Texture, std::move(*Data), Flags);
	}

	auto FRDGBuilder::QueueTextureUpload(FRDGTextureRef Texture, uint32 Mip,
		const FUpdateTextureRegion3D& Region, uint32 RowPitch, uint32 DepthPitch, FByteView Source, ERDGPassFlags Flags) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto& Desc = GetTextureUploadDesc(Texture);
		auto Data = FRHITextureUploadData::Pack3D(Desc, Mip, Region, RowPitch, DepthPitch, Source);
		requiref(Data,
			"texture range invalid");
		return QueueTextureUploadData(Texture, std::move(*Data), Flags);
	}

	auto FRDGBuilder::QueueTextureUploadData(FRDGTextureRef Texture,
		std::shared_ptr<const FRHITextureUploadData> Data, ERDGPassFlags Flags) -> FRDGPassHandle
	{
		require(EnumHasAnyFlags(Flags, ERDGPassFlags::Copy));
		const bool bFull = Data->IsFullOverwrite();
		auto Parameters = AllocParameters<FTextureUploadParameters>();
		Parameters->Texture = {Texture, {ERHITextureAspect::Color, Data->GetMip(), 1, Data->GetLayer(), 1},
			bFull ? ERDGUse::Write : ERDGUse::ReadWrite, ERHIAccess::TransferWrite, bFull};
		return AddPass("TextureUpload_" + std::to_string(State->Passes.size()),
			Parameters, Flags,
			[Data = std::move(Data)](FRHICommandList& Commands, const FTextureUploadParameters& Params) {
				Commands.UpdateTexture(*Params.Texture.Texture->GetRHI(), Data);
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
		uint32 Offset, FByteView Data, ERDGPassFlags Flags) -> FRDGPassHandle
	{
		auto* Upload = AllocObject<FRDGBufferTransfer>();
		Upload->DestinationOffset = Offset;
		Upload->Payload = FRHIBufferUploadData::Copy(Data);
		return QueueBufferUploadData(Buffer, Upload, Flags);
	}

	auto FRDGBuilder::QueueBufferUploadOwned(FRDGBufferRef Buffer,
		uint32 Offset, FByteBuffer Data, ERDGPassFlags Flags) -> FRDGPassHandle
	{
		auto* Upload = AllocObject<FRDGBufferTransfer>();
		Upload->DestinationOffset = Offset;
		Upload->Payload = FRHIBufferUploadData::Take(std::move(Data));
		return QueueBufferUploadData(Buffer, Upload, Flags);
	}

	auto FRDGBuilder::QueueBufferUploadOwned(FRDGBufferRef Buffer,
		uint32 Offset, TMoveOnlyFunction<FByteBuffer()> Data, ERDGPassFlags Flags) -> FRDGPassHandle
	{
		require(Data);
		return QueueBufferUploadPayload(Buffer, Offset, [Resolve = std::move(Data)]() mutable {
			return FRHIBufferUploadData::Take(Resolve());
		}, Flags);
	}

	auto FRDGBuilder::QueueBufferUploadPayload(FRDGBufferRef Buffer, uint32 Offset,
		TMoveOnlyFunction<FUploadOwner()> Resolve, ERDGPassFlags Flags) -> FRDGPassHandle
	{
		require(Resolve);
		auto* Upload = AllocObject<FRDGBufferTransfer>();
		Upload->DestinationOffset = Offset;
		return QueueBufferUploadData(Buffer, Upload, Flags, std::move(Resolve));
	}

	auto FRDGBuilder::QueueBufferUploadData(FRDGBufferRef Buffer, FRDGBufferTransfer* Upload, ERDGPassFlags Flags,
		TMoveOnlyFunction<FUploadOwner()> Resolve) -> FRDGPassHandle
	{
		requiref(Buffer && Buffer->Owner == State->Owner, "resource handle invalid");
		requiref(EnumHasAllFlags(Buffer->GetUsage(), EBufferUsageFlags::DestinationCopy), "required access invalid");
		require(EnumHasAnyFlags(Flags, ERDGPassFlags::Copy));
		auto Finalize = [Buffer, Upload, Resolve = std::move(Resolve)]() mutable {
			if (Resolve) Upload->Payload = Resolve();
			require(Upload->Payload);
			const FRDGBufferInterval Bytes{Upload->DestinationOffset, Upload->Payload->GetSize()};
			requiref(Bytes.Fits(Buffer->GetDesc().Size), "buffer range invalid");
			Upload->NumBytes = static_cast<uint32>(Bytes.Size);
		};
		if (Buffer->HasSize() && Upload->Payload) Finalize();
		else State->BufferFinalizers.emplace_back(std::move(Finalize));
		auto* Parameters = AllocParameters<FBufferUploadParameters>();
		Parameters->Buffer = RDGCopyDestination(Buffer);
		const std::string Name = "BufferUpload_" + std::to_string(State->Passes.size());
		return AddPassInternal<true>(Name, Parameters, Flags,
			[](FRHICommandList& Commands, const FBufferUploadParameters& Params, const FRDGBufferTransfer& Data) {
				Commands.WriteBuffer(Params.Buffer.Buffer->GetRHI(), Data.DestinationOffset, Data.Payload);
			}, Upload);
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
		auto* Upload = AllocObject<FRDGBufferTransfer>();
		const auto Buffer = CreateBuffer(StructuredDesc(Stride, AdditionalUsage), Name, Stride,
			[Upload, Stride, Resolve = std::move(Data)]() mutable {
				auto Bytes = Resolve();
				requiref(!Bytes.empty() && Bytes.size() % Stride == 0, "buffer range invalid");
				Upload->Payload = FRHIBufferUploadData::Take(std::move(Bytes));
				return Upload->Payload->GetSize() / Stride;
			});
		QueueBufferUploadData(Buffer, Upload, ERDGPassFlags::Copy);
		return Buffer;
	}

	auto RDGPrivate::FGraphResource::GetExtractionUse(uint32 Index) const -> FLoweredParameter
	{
		FLoweredParameter Use;
		Use.Kind = Kind;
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

	static auto GetAccessDomain(ERDGPassFlags Flags) -> ERDGAccessDomain
	{
		using enum ERDGPassFlags;
		switch (Flags & ~NeverCull)
		{
		case Raster:
		case Raster | SkipRenderPass: return ERDGAccessDomain::Graphics;
		case Compute:
		case AsyncCompute: return ERDGAccessDomain::Compute;
		case Copy: return ERDGAccessDomain::Copy;
		default: requiref(false, "invalid RDG pass flags: {}", static_cast<uint32>(Flags));
			return ERDGAccessDomain::Graphics;
		}
	}

	FRDGPass::FRDGPass()
		: Event("RDG.Export"), Type(ERDGAccessDomain::Graphics), bRoot(true)
	{}

	FRDGPass::FRDGPass(FRHIEventNameView InEvent, ERDGPassFlags InFlags, FRDGArrayAllocator Allocator,
		FRDGParameterStruct InParameters, const FRDGBufferTransfer* Transfer)
		: Event(InEvent), Type(GetAccessDomain(InFlags)),
		  RequestedQueue(EnumHasAnyFlags(InFlags, ERDGPassFlags::AsyncCompute)
			  ? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics),
		  bManagedRaster(Type == ERDGAccessDomain::Graphics && !EnumHasAnyFlags(InFlags, ERDGPassFlags::SkipRenderPass)),
		  TextureStates(Allocator), BufferStates(Allocator), TextureViews(Allocator),
		  BufferViews(Allocator), UniformBuffers(Allocator), Producers(Allocator),
		  CrossPipelineConsumers(Allocator), BufferTransfer(Transfer),
		  bRoot(EnumHasAnyFlags(InFlags, ERDGPassFlags::NeverCull)), Parameters(InParameters)
	{
		checkf(!Event.GetName().empty(), "pass name empty");
	}

	void FRDGPass::Execute(FRHICommandList& Commands) const
	{
		require(!IsSentinel());
		Recorder.Invoke(Recorder.Callback, Commands, GetParameters().GetContents(), BufferTransfer);
	}

	auto FRDGBuilder::AddParameterizedPass(FRHIEventNameView View, const void* Parameters, ERDGPassFlags Flags,
		const FRDGParameterLayout& Layout, const FRDGBufferTransfer* Transfer, size_t Size, size_t Alignment,
		TMoveOnlyFunction<FPassRecorder(void*)> Construct) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto Name = View.GetName();
		requiref(Parameters, "null pass parameters: {}", Name);
		const auto& Scope = State->NameScope;
		const bool bCopyName = !Name.empty() && (!View.IsStatic() || !Scope.empty());
		const size_t NameSize = bCopyName ? Name.size() + (Scope.empty() ? 0 : Scope.size() + 1) : 0;
		const size_t CallbackOffset = (sizeof(FRDGPass) + Alignment - 1) & ~(Alignment - 1);
		const size_t NameOffset = CallbackOffset + Size;
		require(NameSize <= SIZE_MAX - NameOffset);
		auto* Storage = static_cast<std::byte*>(State->Root.Alloc(NameOffset + NameSize, std::max(alignof(FRDGPass), Alignment)));
		if (bCopyName)
		{
			auto* Text = reinterpret_cast<char*>(Storage + NameOffset);
			auto* Out = Text;
			if (!Scope.empty())
			{
				Out = std::copy(Scope.begin(), Scope.end(), Out);
				*Out++ = '/';
			}
			std::copy(Name.begin(), Name.end(), Out);
			View = std::string_view(Text, NameSize);
		}
		FPassPtr Owner(std::construct_at(reinterpret_cast<FRDGPass*>(Storage),
			View, Flags, State->Root.GetArrayAllocator(), FRDGParameterStruct(Parameters, Layout), Transfer));
		auto& Pass = *Owner;
		Pass.Recorder = Construct(Storage + CallbackOffset);
		requiref(!Pass.Recorder.Dispatch || Pass.bManagedRaster, "Dispatch requires managed raster: {}", Name);
		// Leave room for an export pass and the graph epilogue.
		requiref(State->Passes.size() < UINT32_MAX - 2, "RDG pass index overflow");
		const uint32 Index = static_cast<uint32>(State->Passes.size());
		State->SetupPassResources(Index, Pass);
		State->Passes.push_back(std::move(Owner));
		if (!State->TextureCaptures.empty() && !State->bInCapturePass) VisualizePassOutputs(Index);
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

	auto FRDGBuilder::VisualizePassOutputs(uint32 PassIndex) -> void
	{
		const auto& Pass = *State->Passes[PassIndex];
		TGuardValue<bool> Guard(State->bInCapturePass, true);
		const auto CaptureOutput = [&](const FLoweredParameter& Use) {
			if (!IsWriteUse(Use.Use) || !Use.bStore) return;

			// A capture can append resources and passes. Only graph object pointers survive vector growth.
			const FRDGTextureParameter Source{State->Resources[Use.ResourceIndex].GraphTexture.get(), Use.TextureRange};
			for (auto& Capture : State->TextureCaptures)
				if (const auto Id = Capture.ShouldCapture(State->Resources[Use.ResourceIndex].Name))
					Capture.Request.CreateContentCapturePass(*this, Source, *Id);
		};
		EnumerateResources(Pass, ERDGResourceKind::Texture, CaptureOutput);
		for (const auto& [Primary, Secondary] : GetRasterAttachments(Pass))
		{
			CaptureOutput(Primary);
			if (Secondary.Member) CaptureOutput(Secondary);
		}
	}

	void FRDGBuilder::BeginTiming()
	{
		RequireBuilding();
		State->bMeasureTime = true;
	}

	void FRDGBuilder::SetPassTimingQuery(FRDGPassHandle Pass, FGPUTimingQueryRHIRef Query)
	{
		RequireBuilding();
		require(Pass.Owner == State->Owner && Pass.Index < State->Passes.size() && Query);
		auto& Target = *State->Passes[Pass.Index];
		require(!Target.TimingQuery);
		Target.TimingQuery = std::move(Query);
	}

	auto FRDGBuilder::AddPassDependency(FRDGPassHandle Producer, FRDGPassHandle Consumer) -> void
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
