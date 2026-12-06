#include "RDGBuilderInternal.h"
#include "RDG/RDGBufferTransfer.h"
#include "RDG/RDGParameterStruct.h"
#include "RHIGPUReadback.h"
#include "Misc/Time.h"
#include "Backend/RHITextureUpload.h"

namespace Durin::RDGPrivate
{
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
			if (Left.Kind == ERDGResourceKind::Buffer)
				return BufferDescriptionsEqual(Left.GraphBuffer->Desc, Right.GraphBuffer->Desc);
			return false;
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
		auto ValidatePassParameterAllocation(const FGraphParameterStorage& Storage, std::string_view Name,
			const FRDGParameterLayout* Layout, const void* Parameters, size_t AllocationIndex,
			const void* LifetimeIdentity) -> void
		{
			auto* Allocation = AllocationIndex < Storage.Allocations.size()
				? Storage.Allocations[AllocationIndex].get() : nullptr;
			requiref(Parameters && Layout && Allocation && Allocation == LifetimeIdentity
				&& Allocation->Data == Parameters && Allocation->Layout == Layout && Allocation->bConstructed,
				"parameter allocation invalid: {}", Name);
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
			return {Range.Buffer, Range.Offset, Range.Size, ERDGUse::Write, ERHIAccess::TransferWrite, true};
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

	auto AddCopyBufferPass(FRDGBuilder& Graph, std::string_view Name, FRDGBufferParameter Source,
		FRDGBufferParameter Destination) -> FRDGPassHandle
	{
		require(Source.Buffer && Destination.Buffer && Source.Size && Source.Size == Destination.Size);
		require(EnumHasAllFlags(Source.Buffer->Desc.Usage, EBufferUsageFlags::SourceCopy));
		require(EnumHasAllFlags(Destination.Buffer->Desc.Usage, EBufferUsageFlags::DestinationCopy));
		if (Source.Buffer == Destination.Buffer)
			require(std::max(Source.Offset, Destination.Offset) - std::min(Source.Offset, Destination.Offset) >= Source.Size);
		auto Parameters = Graph.AllocParameters<FBufferCopyParameters>();
		Parameters->Source = RDGCopySource(Source);
		Parameters->Destination = RDGCopyDestination(Destination);
		return Graph.AddPass(Name, ERDGPassType::Copy, Parameters,
			[](FRHICommandList& Commands, const FBufferCopyParameters& P, const FRDGParameterResolver& Resolver) {
				const std::array Regions{FRHIBufferCopyRegion{P.Source.Offset, P.Destination.Offset, P.Source.Size}};
				Commands.CopyBuffer(Resolver.GetBuffer(P.Source), Resolver.GetBuffer(P.Destination), Regions);
			});
	}

	auto EnqueueRDGBufferReadback(FRHICommandListImmediate& Commands, const FRDGParameterResolver& Resolver,
		const FRDGBufferAccess& Source, FRHIGPUBufferReadback& Request) -> void
	{
		require(Source.Buffer && Source.Use == ERDGUse::Read && Source.Access == ERHIAccess::TransferRead);
		require(Source.Size && Source.Size <= UINT32_MAX && Source.Offset <= UINT32_MAX);
		Request.EnqueueCopy(Commands, Resolver.GetBuffer(Source), static_cast<uint32>(Source.Size), static_cast<uint32>(Source.Offset));
	}

	FRDGBuilder::FRDGBuilder()
		: Compiled(std::make_unique<FCompiledState>()), State(std::make_unique<FState>())
	{
		static std::atomic<uint64> NextOwner{1};
		State->Owner = NextOwner.fetch_add(1, std::memory_order_relaxed);
	}

	FRDGBuilder::~FRDGBuilder() = default;

	auto FRDGBuilder::RequireBuilding() const -> void
	{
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

	auto FRDGBuilder::CompileForTesting() -> FRDGCompileResult
	{
		if (State->Lifecycle != ERDGBuilderState::Building)
			return std::unexpected("builder consumed");
		State->Lifecycle = ERDGBuilderState::Compiling;
		auto Error = Compile();
		if (Error) State->Lifecycle = ERDGBuilderState::Preparing;
		return Error;
	}

	auto FRDGBuilder::AllocateParameterStorage(size_t Size,
		size_t Alignment, const FRDGParameterLayout* Layout,
		void (*Destroy)(void*), std::weak_ptr<void>& OutLifetime,
		size_t& OutAllocationIndex) -> void*
	{
		RequireBuilding();
		auto Allocation = std::make_shared<FGraphParameterAllocation>(
			Size, Alignment, Destroy);
		Allocation->Layout = Layout;
		void* Data = Allocation->Data;
		OutLifetime = Allocation;
		OutAllocationIndex = State->ParameterStorage.Allocations.size();
		State->ParameterStorage.Allocations.push_back(std::move(Allocation));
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

	auto FRDGBuilder::GetGraphId() const -> uint64
	{
		return State->Owner;
	}

	auto FRDGBuilder::AllocateValueStorage(std::string_view Name,
		std::string_view StableTypeName, const std::type_info* TypeIdentity, size_t Size,
		size_t Alignment, void (*Destroy)(void*), uint32& OutIndex) -> void*
	{
		RequireBuilding();
		auto Allocation = std::make_shared<FGraphParameterAllocation>(
			Size, Alignment, Destroy);
		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Token;
		Resource.ValueTypeIdentity = TypeIdentity;
		Resource.ValueTypeName = StableTypeName;
		Resource.ValueStorageIndex = static_cast<uint32>(
			State->ValueStorage.Allocations.size());
		OutIndex = static_cast<uint32>(State->Resources.size());
		State->AddResource(std::move(Resource));
		void* Data = Allocation->Data;
		State->ValueStorage.Allocations.push_back(std::move(Allocation));
		return Data;
	}

	auto FRDGBuilder::MarkValueStorageConstructed(uint32 ResourceIndex)
		-> void
	{
		if (ResourceIndex >= State->Resources.size()) return;
		const uint32 StorageIndex = State->Resources[ResourceIndex].ValueStorageIndex;
		if (StorageIndex < State->ValueStorage.Allocations.size())
			State->ValueStorage.Allocations[StorageIndex]->bConstructed = true;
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
		ERHIAccess InitialAccess, ERHIAccess FinalAccess)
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
		Resource.GraphTexture.reset(new FRDGTexture(State->Owner, Index, Desc.Texture));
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
		auto View = std::unique_ptr<FRDGTextureSRV>(new FRDGTextureSRV(Texture, Range));
		return State->TextureSRVs.emplace_back(std::move(View)).get();
	}

	auto FRDGBuilder::CreateUAV(FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range) -> FRDGTextureUAVRef
	{
		ValidateTextureView(Texture, Range, ETextureCreateFlags::Storage);
		auto View = std::unique_ptr<FRDGTextureUAV>(new FRDGTextureUAV(Texture, Range));
		return State->TextureUAVs.emplace_back(std::move(View)).get();
	}

	auto FRDGBuilder::ValidateBufferView(FRDGBufferRef Buffer, uint32 Offset, uint32 Size, EBufferUsageFlags AllowedUsage) const -> void
	{
		RequireBuilding();
		requiref(Buffer && Buffer->Owner == State->Owner, "buffer view requires a resource from this graph");
		requiref(Size && Offset <= Buffer->Desc.Size && Size <= Buffer->Desc.Size - Offset, "buffer view range invalid");
		requiref(EnumHasAnyFlags(Buffer->Desc.Usage, AllowedUsage), "buffer view usage invalid");
	}

	auto FRDGBuilder::CreateSRV(FRDGBufferRef Buffer, uint32 Offset, uint32 Size) -> FRDGBufferSRVRef
	{
		ValidateBufferView(Buffer, Offset, Size, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer
			| EBufferUsageFlags::ByteAddressBuffer | EBufferUsageFlags::UnorderedAccess);
		auto View = std::unique_ptr<FRDGBufferSRV>(new FRDGBufferSRV(Buffer, Offset, Size));
		return State->BufferSRVs.emplace_back(std::move(View)).get();
	}

	auto FRDGBuilder::CreateUAV(FRDGBufferRef Buffer, uint32 Offset, uint32 Size) -> FRDGBufferUAVRef
	{
		ValidateBufferView(Buffer, Offset, Size, EBufferUsageFlags::UnorderedAccess);
		auto View = std::unique_ptr<FRDGBufferUAV>(new FRDGBufferUAV(Buffer, Offset, Size));
		return State->BufferUAVs.emplace_back(std::move(View)).get();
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
		std::string_view Name, ERHIAccess FinalAccess)
		-> FRDGBufferRef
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
			[Data = std::move(Data)](FRHICommandList& Commands, const FTextureUploadParameters& Params,
				const FRDGParameterResolver& Resolver) {
				if (Data->IsVolume()) Commands.UpdateTexture3D(Resolver.GetTexture(Params.Texture), Data);
				else Commands.UpdateTexture2D(Resolver.GetTexture(Params.Texture), Data);
			});
	}

	auto FRDGBuilder::QueueBufferUpload(FRDGBufferRef Buffer,
		uint32 Offset, FByteView Data) -> FRDGPassHandle
	{
		RequireBuilding();
		return QueueBufferUploadData(Buffer, Offset, FRHIBufferUploadData::Copy(Data));
	}

	auto FRDGBuilder::QueueBufferUploadOwned(FRDGBufferRef Buffer,
		uint32 Offset, FByteBuffer Data) -> FRDGPassHandle
	{
		RequireBuilding();
		return QueueBufferUploadData(Buffer, Offset, FRHIBufferUploadData::Take(std::move(Data)));
	}

	auto FRDGBuilder::QueueBufferUploadData(FRDGBufferRef Buffer, uint32 Offset,
		std::shared_ptr<const FRHIBufferUploadData> Owned) -> FRDGPassHandle
	{
		const auto Data = Owned->GetData();
		requiref(Buffer && Buffer->Owner == State->Owner && Buffer->Index < State->Resources.size()
			&& State->Resources[Buffer->Index].Kind == ERDGResourceKind::Buffer,
			"resource handle invalid");
		const auto& Desc = Buffer->Desc;
		requiref(Offset <= Desc.Size && Data.size() <= Desc.Size - Offset,
			"buffer range invalid: resource-index={} buffer-offset={} buffer-size={} buffer-capacity={}",
			Buffer->Index, Offset, Data.size(), Desc.Size);
		requiref(EnumHasAllFlags(Desc.Usage, EBufferUsageFlags::DestinationCopy),
			"required access invalid");
		auto Parameters = AllocParameters<FBufferUploadParameters>();
		Parameters->Buffer = RDGCopyDestination({Buffer, Offset, Data.size()});
		const std::string Name = "BufferUpload_" + std::to_string(State->Passes.size());
		const uint64 UploadBytes = Owned->GetData().size();
		const auto Pass = AddPass(Name, ERDGPassType::Copy,
			Parameters,
			[Data = std::move(Owned)](FRHICommandList& Commands,
				const FBufferUploadParameters& Params,
				const FRDGParameterResolver& Resolver) {
				Commands.WriteBuffer(Resolver.GetBuffer(Params.Buffer),
					static_cast<uint32>(Params.Buffer.Offset), Data);
			});
		if (Pass.Owner == State->Owner && Pass.Index < State->Passes.size())
			State->Passes[Pass.Index].BufferUploadBytes = UploadBytes;
		return Pass;
	}

	auto FRDGBuilder::CreateStructuredBuffer(std::string_view Name,
		uint32 Stride, FByteView Data,
		EBufferUsageFlags AdditionalUsage) -> FRDGBufferRef
	{
		RequireBuilding();
		requiref(Stride != 0 && !Data.empty() && Data.size() <= UINT32_MAX && Data.size() % Stride == 0,
			"buffer range invalid");
		const auto Buffer = CreateBuffer({.Buffer = FRHIBufferDesc(
			static_cast<uint32>(Data.size()), Stride, EBufferUsageFlags::StructuredBuffer
				| EBufferUsageFlags::ShaderResource | EBufferUsageFlags::DestinationCopy | AdditionalUsage)}, Name);
		QueueBufferUpload(Buffer, 0, Data);
		return Buffer;
	}

	auto FRDGBuilder::CreateStructuredBufferOwned(std::string_view Name,
		uint32 Stride, FByteBuffer Data,
		EBufferUsageFlags AdditionalUsage) -> FRDGBufferRef
	{
		RequireBuilding();
		requiref(Stride != 0 && !Data.empty() && Data.size() <= UINT32_MAX
			&& Data.size() % Stride == 0,
			"buffer range invalid");
		const FRDGBufferRef Buffer = CreateBuffer({.Buffer = FRHIBufferDesc(
			static_cast<uint32>(Data.size()), Stride,
			EBufferUsageFlags::StructuredBuffer
				| EBufferUsageFlags::ShaderResource
				| EBufferUsageFlags::DestinationCopy | AdditionalUsage)}, Name);
		QueueBufferUploadOwned(Buffer, 0, std::move(Data));
		return Buffer;
	}

	auto FRDGBuilder::CreateToken(std::string_view Name)
		-> FRDGTokenHandle
	{
		RequireBuilding();
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Token;
		State->AddResource(std::move(Resource));
		return {State->Owner, Index};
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
		const FExtractionParameters Parameters{.Texture = {Texture, {GetTextureAspects(Desc.Format), 0, Desc.NumMips, 0, Desc.ArraySize}, ERDGUse::Read, FinalAccess}};
		auto Declared = CollectPassParameterDeclarations(*GetRDGParameterLayout<FExtractionParameters>(), &Parameters);
		require(Declared.Uses.size() == 1);
		State->Resources[Texture->Index].Extraction = std::make_unique<FGraphExtraction>(
			FGraphExtraction{.Use = Declared.Uses.front(), .TextureDestination = Destination});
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
		requiref(Buffer->Desc.Size > 0, "buffer range invalid for extraction");
		const FExtractionParameters Parameters{.Buffer = {Buffer, 0, Buffer->Desc.Size, ERDGUse::Read, FinalAccess}};
		auto Declared = CollectPassParameterDeclarations(*GetRDGParameterLayout<FExtractionParameters>(), &Parameters);
		require(Declared.Uses.size() == 1);
		State->Resources[Buffer->Index].Extraction = std::make_unique<FGraphExtraction>(
			FGraphExtraction{.Use = Declared.Uses.front(), .BufferDestination = Destination});
	}

	auto FRDGBuilder::AddTestPass(std::string_view Name,
		ERDGPassType Type, FRDGPassExecute Execute)
		-> FRDGPassHandle
	{
		RequireBuilding();
		const uint32 Index = static_cast<uint32>(State->Passes.size());
		FGraphPass Pass;
		Pass.Name = State->Qualify(Name);
		Pass.Type = Type;
		if (Execute)
			Pass.ParameterizedExecute = [Callback = std::move(Execute)](
				FRHICommandListImmediate& CommandList, const FRDGParameterResolver& Resolver) {
				Callback(CommandList, Resolver.Resources);
			};
		State->AddPass(std::move(Pass));
		return {State->Owner, Index};
	}

	auto FRDGBuilder::AddParameterizedPass(std::string_view Name,
		ERDGPassType Type,
		const FRDGParameterLayout* Layout, void* Parameters, size_t AllocationIndex,
		std::shared_ptr<void> Lifetime,
		FRDGParameterizedPassExecute ParameterizedExecute, FRDGRecordingPassExecute RecordingExecute)
		-> FRDGPassHandle
	{
		RequireBuilding();
		ValidatePassParameterAllocation(State->ParameterStorage, Name, Layout, Parameters, AllocationIndex, Lifetime.get());

		FGraphPass Pass{
			.Name = State->Qualify(Name),
			.Type = Type,
			.ParameterizedExecute = std::move(ParameterizedExecute),
			.RecordingExecute = std::move(RecordingExecute),
			.ParameterLayout = Layout,
			.Parameters = Parameters};
		auto Declarations = CollectPassParameterDeclarations(*Layout, Parameters);
		Pass.Uses = std::move(Declarations.Uses);
		Pass.OptionalAliases = std::move(Declarations.OptionalAliases);

		ValidatePassDeclarations(Pass, State->Resources);
		const uint32 Index = static_cast<uint32>(State->Passes.size());
		State->AddPass(std::move(Pass));
		return {State->Owner, Index};
	}

	auto FRDGBuilder::RequireManualPass(FRDGPassHandle Pass) -> void
	{
		RequireBuilding();
		requiref(Pass.Owner == State->Owner && Pass.Index < State->Passes.size(),
			"pass handle invalid: index={}",
			Pass.Index);
		checkf(State->Passes[Pass.Index].ParameterLayout == nullptr,
			"manual use on parameterized pass: name={} index={}",
			State->Passes[Pass.Index].Name, Pass.Index);
	}

	auto FRDGBuilder::MarkPassRoot(FRDGPassHandle Pass,
		std::string_view Reason) -> void
	{
		RequireBuilding();
		requiref(Pass.Owner == State->Owner && Pass.Index < State->Passes.size(),
			"root handle invalid: index={}",
			Pass.Index);
		State->Passes[Pass.Index].bRoot = true;
		State->Passes[Pass.Index].RootReason = std::string(Reason);
	}

	auto FRDGBuilder::AddDispatchHint(FRDGPassHandle Pass) -> void
	{
		RequireBuilding();
		requiref(Pass.Owner == State->Owner && Pass.Index < State->Passes.size(),
			"pass handle invalid: index={}",
			Pass.Index);
		State->Passes[Pass.Index].bDispatchAfter = true;
	}

	auto FRDGBuilder::SetRasterPass(FRDGPassHandle Pass, const FRDGRasterPassOptions& Options) -> void
	{
		RequireBuilding();
		auto& Declaration = State->Passes[Pass.Index];
		uint32 Colors = 0, Depths = 0;
		for (uint32 UseIndex = 0; UseIndex < Declaration.Uses.size(); ++UseIndex)
		{
			const auto& Use = Declaration.Uses[UseIndex];
			requiref(!Use.bPassManagedTransition, "raster binding unsupported: {} use {}", Declaration.Name, UseIndex);
			if (!Use.bGraphAttachment) continue;
			if (Use.Access == ERHIAccess::ColorAttachmentReadWrite) ++Colors;
			else ++Depths;
		}
		requiref(Colors <= MaxSimultaneousRenderTargets && Depths <= 1 && Colors + Depths > 0,
			"raster binding unsupported: {} has {} color and {} depth attachments", Declaration.Name, Colors, Depths);
		Declaration.Raster = Options;
		if (Options.ShouldExecute) Declaration.Raster->bAllowMerge = false;
	}

	auto FRDGBuilder::SetPassAsyncComputeEligible(FRDGPassHandle Pass, bool bEligible) -> void
	{
		RequireBuilding();
		requiref(Pass.Owner == State->Owner && Pass.Index < State->Passes.size()
			&& (!bEligible || State->Passes[Pass.Index].Type == ERDGPassType::Compute),
			"async pass invalid: index={}",
			Pass.Index);
		State->Passes[Pass.Index].bAsyncComputeEligible = bEligible;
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
		State->Passes[Consumer.Index].Prerequisites.push_back(Producer.Index);
	}

	auto FRDGBuilder::DeclareTextureUse(FRDGPassHandle Pass,
		FRDGTextureRef Texture, const FRHITextureSubresourceRange& Range,
		ERDGUse Use, ERHIAccess Access, bool bDiscard, bool bStore,
		bool bPassManagedTransition, ERHIAccess ResultAccess) -> void
	{
		RequireManualPass(Pass);
		FGraphUse DeclaredUse;
		DeclaredUse.ResourceIndex = Texture && Texture->Owner == State->Owner ? Texture->Index
			: std::numeric_limits<uint32>::max();
		DeclaredUse.Kind = ERDGResourceKind::Texture;
		DeclaredUse.Use = Use;
		DeclaredUse.Access = Access;
		DeclaredUse.bDiscard = bDiscard;
		DeclaredUse.TextureRange = Range;
		DeclaredUse.bStore = bStore;
		DeclaredUse.bPassManagedTransition = bPassManagedTransition;
		DeclaredUse.ResultAccess = ResultAccess;
		State->Passes[Pass.Index].Uses.push_back(DeclaredUse);
		ValidatePassDeclarations(State->Passes[Pass.Index], State->Resources);
	}

	auto FRDGBuilder::UseTexture(FRDGPassHandle Pass,
		FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range, ERDGUse Use,
		ERHIAccess Access, bool bDiscard) -> void
	{
		DeclareTextureUse(Pass, Texture, Range, Use, Access, bDiscard);
	}

	auto FRDGBuilder::UseBuffer(FRDGPassHandle Pass,
		FRDGBufferRef Buffer, uint64 Offset, uint64 Size,
		ERDGUse Use, ERHIAccess Access, bool bDiscard) -> void
	{
		RequireManualPass(Pass);
		FGraphUse DeclaredUse;
		DeclaredUse.ResourceIndex = Buffer && Buffer->Owner == State->Owner ? Buffer->Index
			: std::numeric_limits<uint32>::max();
		DeclaredUse.Kind = ERDGResourceKind::Buffer;
		DeclaredUse.Use = Use;
		DeclaredUse.Access = Access;
		DeclaredUse.bDiscard = bDiscard;
		DeclaredUse.BufferOffset = Offset;
		DeclaredUse.BufferSize = Size;
		State->Passes[Pass.Index].Uses.push_back(DeclaredUse);
		ValidatePassDeclarations(State->Passes[Pass.Index], State->Resources);
	}

	auto FRDGBuilder::UseColorAttachment(FRDGPassHandle Pass,
		FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range,
		ERHIRenderTargetLoadAction LoadAction,
		ERHIRenderTargetStoreAction StoreAction) -> void
	{
		DeclareTextureUse(Pass, Texture, Range, ERDGUse::ReadWrite,
			ERHIAccess::ColorAttachmentReadWrite,
			LoadAction != ERHIRenderTargetLoadAction::Load,
			StoreAction == ERHIRenderTargetStoreAction::Store);
	}

	auto FRDGBuilder::UseDepthStencilAttachment(
		FRDGPassHandle Pass, FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range,
		ERHIRenderTargetLoadAction LoadAction,
		ERHIRenderTargetStoreAction StoreAction) -> void
	{
		DeclareTextureUse(Pass, Texture, Range, ERDGUse::ReadWrite,
			ERHIAccess::DepthStencilReadWrite,
			LoadAction != ERHIRenderTargetLoadAction::Load,
			StoreAction == ERHIRenderTargetStoreAction::Store);
	}

	auto FRDGBuilder::UseManagedColorAttachment(
		FRDGPassHandle Pass, FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range,
		ERHIRenderTargetLoadAction LoadAction,
		ERHIRenderTargetStoreAction StoreAction, ERHIAccess ResultAccess) -> void
	{
		DeclareTextureUse(Pass, Texture, Range, ERDGUse::ReadWrite,
			ERHIAccess::ColorAttachmentReadWrite,
			LoadAction != ERHIRenderTargetLoadAction::Load,
			StoreAction == ERHIRenderTargetStoreAction::Store, true, ResultAccess);
	}

	auto FRDGBuilder::UseManagedDepthStencilAttachment(
		FRDGPassHandle Pass, FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range,
		ERHIRenderTargetLoadAction LoadAction,
		ERHIRenderTargetStoreAction StoreAction, ERHIAccess ResultAccess) -> void
	{
		DeclareTextureUse(Pass, Texture, Range, ERDGUse::ReadWrite,
			ERHIAccess::DepthStencilReadWrite,
			LoadAction != ERHIRenderTargetLoadAction::Load,
			StoreAction == ERHIRenderTargetStoreAction::Store, true, ResultAccess);
	}

	auto FRDGBuilder::UseManagedTexture(FRDGPassHandle Pass,
		FRDGTextureRef Texture,
		const FRHITextureSubresourceRange& Range, ERDGUse Use,
		ERHIAccess EntryAccess, ERHIAccess ResultAccess, bool bDiscard) -> void
	{
		DeclareTextureUse(Pass, Texture, Range, Use, EntryAccess, bDiscard,
			true, true, ResultAccess);
	}

	auto FRDGBuilder::UseToken(FRDGPassHandle Pass,
		FRDGTokenHandle Token, ERDGUse Use) -> void
	{
		RequireManualPass(Pass);
		FGraphUse DeclaredUse;
		DeclaredUse.ResourceIndex = Token.Owner == State->Owner ? Token.Index
			: std::numeric_limits<uint32>::max();
		DeclaredUse.Kind = ERDGResourceKind::Token;
		DeclaredUse.Use = Use;
		DeclaredUse.bDiscard = Use != ERDGUse::Read;
		State->Passes[Pass.Index].Uses.push_back(DeclaredUse);
		ValidatePassDeclarations(State->Passes[Pass.Index], State->Resources);
	}

	auto FRDGBuilder::UseValueErased(FRDGPassHandle Pass,
		uint64 Owner, uint32 Index, const std::type_info* TypeIdentity,
		ERDGUse Use) -> void
	{
		RequireManualPass(Pass);
		requiref(Use == ERDGUse::Read || Use == ERDGUse::Write,
			"value direction invalid: name={} index={} other-index={} actual={}",
			State->Passes[Pass.Index].Name, Pass.Index, Index, static_cast<uint64>(Use));
		requiref(Owner == State->Owner && Index < State->Resources.size()
			&& State->Resources[Index].ValueTypeIdentity != nullptr
			&& *State->Resources[Index].ValueTypeIdentity == *TypeIdentity,
			"value handle invalid: name={} index={} other-index={} actual={}",
			State->Passes[Pass.Index].Name, Pass.Index, Index, static_cast<uint64>(Use));
		FGraphUse DeclaredUse;
		DeclaredUse.ResourceIndex = Index;
		DeclaredUse.Kind = ERDGResourceKind::Token;
		DeclaredUse.Use = Use;
		DeclaredUse.bDiscard = Use == ERDGUse::Write;
		State->Passes[Pass.Index].Uses.push_back(std::move(DeclaredUse));
		ValidatePassDeclarations(State->Passes[Pass.Index], State->Resources);
	}

}
