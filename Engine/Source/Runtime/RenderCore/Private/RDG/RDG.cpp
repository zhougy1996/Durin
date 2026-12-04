#include "RDGBuilderInternal.h"
#include "Misc/Time.h"
#include "Backend/RHITextureUpload.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		auto ExternalContractsEqual(const FGraphResource& Left, const FGraphResource& Right) -> bool;

		auto ExternalContractsEqual(const FGraphResource& Left, const FGraphResource& Right) -> bool
		{
			if (Left.Kind != Right.Kind
				|| Left.InitialAccess != Right.InitialAccess
				|| Left.FinalAccess != Right.FinalAccess)
				return false;
			if (Left.Kind == ERDGResourceKind::Texture)
				return TextureDescriptionsEqual(Left.TextureDesc, Right.TextureDesc);
			if (Left.Kind == ERDGResourceKind::Buffer)
				return BufferDescriptionsEqual(Left.BufferDesc, Right.BufferDesc);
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

		struct FBufferUploadParameters final
		{
			FRDGBufferParameter Buffer;

			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGResourceParameterMemberMetadata<FBufferUploadParameters,
						decltype(Buffer), FRDGBufferParameter>("Buffer",
							offsetof(FBufferUploadParameters, Buffer),
							ERDGParameterMemberKind::Buffer, ERDGResourceKind::Buffer,
							ERDGParameterRangeKind::BufferBytes, ERDGUse::Write,
							ERHIAccess::TransferWrite, true)};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FBufferUploadParameters>(
						"FBufferUploadParameters", Members);
				return &Metadata;
			}
		};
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

	auto FRDGBuilder::GetGraphId() const -> uint64
	{
		return State->Owner;
	}

	auto FRDGBuilder::AllocateValueStorage(std::string_view Name,
		std::string_view StableTypeName, const void* TypeIdentity, size_t Size,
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

	auto FRDGBuilder::RegisterExternalTexture(
		const FTextureRHIRef& Texture, std::string_view Name,
		ERHIAccess InitialAccess, ERHIAccess FinalAccess)
		-> FRDGTextureHandle
	{
		RequireBuilding();
		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Texture;
		Resource.Texture = Texture;
		if (Texture) Resource.TextureDesc = DescribeTexture(*Texture);
		Resource.InitialAccess = InitialAccess;
		Resource.FinalAccess = FinalAccess;
		Resource.bExternal = true;
		if (Texture)
		{
			const auto Existing = State->ExternalResources.find(Texture.GetReference());
			if (Existing != State->ExternalResources.end())
			{
				const uint32 ExistingIndex = Existing->second;
				const auto& Canonical = State->Resources[ExistingIndex];
				requiref(ExternalContractsEqual(Canonical, Resource),
					"external contract conflict: {} and {}", Canonical.Name, Resource.Name);
				return {State->Owner, ExistingIndex};
			}
		}
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		State->AddResource(std::move(Resource));
		if (Texture) State->ExternalResources.emplace(Texture.GetReference(), Index);
		return {State->Owner, Index};
	}

	auto FRDGBuilder::CreateTexture(
		const FRDGTextureDesc& Desc, std::string_view Name,
		ERHIAccess FinalAccess) -> FRDGTextureHandle
	{
		RequireBuilding();
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Texture;
		Resource.TextureDesc = Desc.Texture;
		Resource.ObservationTag = Desc.ObservationTag;
		Resource.FinalAccess = FinalAccess;
		State->AddResource(std::move(Resource));
		return {State->Owner, Index};
	}

	auto FRDGBuilder::GetTextureDesc(FRDGTextureHandle Texture) const -> std::optional<FRHITextureDesc>
	{
		if (Texture.Owner != State->Owner || Texture.Index >= State->Resources.size()) return std::nullopt;
		const auto& Resource = State->Resources[Texture.Index];
		if (Resource.Kind != ERDGResourceKind::Texture) return std::nullopt;
		return Resource.TextureDesc;
	}

	auto FRDGBuilder::RegisterTextureView(FRDGTextureHandle Texture,
		const FRHITextureSubresourceRange& Range, ETextureCreateFlags RequiredUsage) -> uint32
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
		const auto Index = static_cast<uint32>(State->TextureViews.size());
		State->TextureViews.push_back({Texture, Range});
		return Index;
	}

	auto FRDGBuilder::CreateSRV(FRDGTextureHandle Texture,
		const FRHITextureSubresourceRange& Range) -> FRDGTextureSRVHandle
	{
		const auto Index = RegisterTextureView(Texture, Range, ETextureCreateFlags::ShaderResource);
		return FRDGTextureSRVHandle(State->Owner, Index);
	}

	auto FRDGBuilder::CreateUAV(FRDGTextureHandle Texture,
		const FRHITextureSubresourceRange& Range) -> FRDGTextureUAVHandle
	{
		const auto Index = RegisterTextureView(Texture, Range, ETextureCreateFlags::Storage);
		return FRDGTextureUAVHandle(State->Owner, Index);
	}

	auto FRDGBuilder::FindExternalBuffer(FRHIBuffer* Buffer) const -> FRDGBufferHandle
	{
		if (!Buffer) return {};
		const auto Found = State->ExternalResources.find(Buffer);
		if (Found == State->ExternalResources.end() || State->Resources[Found->second].Kind != ERDGResourceKind::Buffer) return {};
		return {State->Owner, Found->second};
	}

	auto FRDGBuilder::RegisterExternalBuffer(const FBufferRHIRef& Buffer,
		std::string_view Name, ERHIAccess InitialAccess,
		ERHIAccess FinalAccess) -> FRDGBufferHandle
	{
		RequireBuilding();

		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Buffer;
		Resource.Buffer = Buffer;
		if (Buffer) Resource.BufferDesc = Buffer->GetDesc();
		Resource.InitialAccess = InitialAccess;
		Resource.FinalAccess = FinalAccess;
		Resource.bExternal = true;
		if (Buffer)
		{
			const auto Existing = State->ExternalResources.find(Buffer.GetReference());
			if (Existing != State->ExternalResources.end())
			{
				const uint32 ExistingIndex = Existing->second;
				const auto& Canonical = State->Resources[ExistingIndex];
				requiref(ExternalContractsEqual(Canonical, Resource),
					"external contract conflict: {} and {}", Canonical.Name, Resource.Name);
				return {State->Owner, ExistingIndex};
			}
		}
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		State->AddResource(std::move(Resource));
		if (Buffer) State->ExternalResources.emplace(Buffer.GetReference(), Index);
		return {State->Owner, Index};
	}

	auto FRDGBuilder::CreateBuffer(const FRDGBufferDesc& Desc,
		std::string_view Name, ERHIAccess FinalAccess)
		-> FRDGBufferHandle
	{
		RequireBuilding();
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		FGraphResource Resource;
		Resource.Name = State->Qualify(Name);
		Resource.Kind = ERDGResourceKind::Buffer;
		Resource.BufferDesc = Desc.Buffer;
		Resource.ObservationTag = Desc.ObservationTag;
		Resource.FinalAccess = FinalAccess;
		State->AddResource(std::move(Resource));
		return {State->Owner, Index};
	}

	auto FRDGBuilder::GetTextureUploadDesc(FRDGTextureHandle Texture) -> const FRHITextureDesc&
	{
		requiref(Texture.Owner == State->Owner && Texture.Index < State->Resources.size()
			&& State->Resources[Texture.Index].Kind == ERDGResourceKind::Texture,
			"resource handle invalid");
		const auto& Desc = State->Resources[Texture.Index].TextureDesc;
		requiref(EnumHasAllFlags(Desc.Flags, ETextureCreateFlags::DestinationCopy),
			"required access invalid");
		return Desc;
	}

	auto FRDGBuilder::QueueTextureUpload(FRDGTextureHandle Texture, uint32 Mip,
		uint32 Layer, const FUpdateTextureRegion2D& Region, uint32 SourcePitch, FByteView Source) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto& Desc = GetTextureUploadDesc(Texture);
		auto Data = FRHITextureUploadData::Pack2D(Desc, Mip, Layer, Region, SourcePitch, Source);
		requiref(Data,
			"texture range invalid");
		return QueueTextureUploadData(Texture, std::move(*Data));
	}

	auto FRDGBuilder::QueueTextureUpload(FRDGTextureHandle Texture, uint32 Mip,
		const FUpdateTextureRegion3D& Region, uint32 RowPitch, uint32 DepthPitch, FByteView Source) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto& Desc = GetTextureUploadDesc(Texture);
		auto Data = FRHITextureUploadData::Pack3D(Desc, Mip, Region, RowPitch, DepthPitch, Source);
		requiref(Data,
			"texture range invalid");
		return QueueTextureUploadData(Texture, std::move(*Data));
	}

	auto FRDGBuilder::QueueTextureUploadData(FRDGTextureHandle Texture,
		std::shared_ptr<const FRHITextureUploadData> Data) -> FRDGPassHandle
	{
		const bool bFull = Data->IsFullOverwrite();
		auto Parameters = AllocParameters<FTextureUploadParameters>();
		Parameters->Texture = {Texture, {ERHITextureAspect::Color, Data->GetMip(), 1, Data->GetLayer(), 1},
			bFull ? ERDGUse::Write : ERDGUse::ReadWrite, ERHIAccess::TransferWrite, bFull};
		return AddRecordingPass("TextureUpload_" + std::to_string(State->Passes.size()),
			ERDGPassType::Copy, std::move(Parameters),
			[Data = std::move(Data)](FRHICommandList& Commands, const FTextureUploadParameters& Params,
				const FRDGParameterResolver& Resolver) {
				if (Data->IsVolume()) Commands.UpdateTexture3D(Resolver.GetTexture(Params.Texture), Data);
				else Commands.UpdateTexture2D(Resolver.GetTexture(Params.Texture), Data);
			});
	}

	auto FRDGBuilder::QueueBufferUpload(FRDGBufferHandle Buffer,
		uint32 Offset, FByteView Data) -> FRDGPassHandle
	{
		RequireBuilding();
		return QueueBufferUploadData(Buffer, Offset, FRHIBufferUploadData::Copy(Data));
	}

	auto FRDGBuilder::QueueBufferUploadOwned(FRDGBufferHandle Buffer,
		uint32 Offset, FByteBuffer Data) -> FRDGPassHandle
	{
		RequireBuilding();
		return QueueBufferUploadData(Buffer, Offset, FRHIBufferUploadData::Take(std::move(Data)));
	}

	auto FRDGBuilder::QueueBufferUploadData(FRDGBufferHandle Buffer, uint32 Offset,
		std::shared_ptr<const FRHIBufferUploadData> Owned) -> FRDGPassHandle
	{
		const auto Data = Owned->GetData();
		requiref(Buffer.Owner == State->Owner && Buffer.Index < State->Resources.size()
			&& State->Resources[Buffer.Index].Kind == ERDGResourceKind::Buffer,
			"resource handle invalid");
		const auto& Desc = State->Resources[Buffer.Index].BufferDesc;
		requiref(Offset <= Desc.Size && Data.size() <= Desc.Size - Offset,
			"buffer range invalid: resource-index={} buffer-offset={} buffer-size={} buffer-capacity={}",
			Buffer.Index, Offset, Data.size(), Desc.Size);
		requiref(EnumHasAllFlags(Desc.Usage, EBufferUsageFlags::DestinationCopy),
			"required access invalid");
		auto Parameters = AllocParameters<FBufferUploadParameters>();
		Parameters->Buffer = {Buffer, Offset, Owned->GetData().size()};
		const std::string Name = "BufferUpload_" + std::to_string(State->Passes.size());
		const uint64 UploadBytes = Owned->GetData().size();
		const auto Pass = AddRecordingPass(Name, ERDGPassType::Copy,
			std::move(Parameters),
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
		EBufferUsageFlags AdditionalUsage) -> FRDGBufferHandle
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
		EBufferUsageFlags AdditionalUsage) -> FRDGBufferHandle
	{
		RequireBuilding();
		requiref(Stride != 0 && !Data.empty() && Data.size() <= UINT32_MAX
			&& Data.size() % Stride == 0,
			"buffer range invalid");
		const FRDGBufferHandle Buffer = CreateBuffer({.Buffer = FRHIBufferDesc(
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
		FRDGTextureHandle Texture, FTextureRHIRef* Destination,
		ERHIAccess FinalAccess) -> void
	{
		RequireBuilding();
		requiref(Texture.Owner == State->Owner && Texture.Index < State->Resources.size()
			&& State->Resources[Texture.Index].Kind
				== ERDGResourceKind::Texture,
			"texture extraction handle invalid: index={} actual={}",
			Texture.Index, static_cast<uint64>(FinalAccess));
		requiref(Destination && IsExportAccessAllowed(ERDGResourceKind::Texture, FinalAccess),
			"texture extraction invalid: index={} final-access={}", Texture.Index, static_cast<uint64>(FinalAccess));
		requiref(!State->Resources[Texture.Index].IsExported(), "texture extraction duplicate: index={}", Texture.Index);
		checkf(std::ranges::none_of(State->Resources, [&](const FGraphResource& Existing) {
			return Existing.TextureDestination == Destination;
		}), "texture extraction destination reused: index={}", Texture.Index);
		const auto& Desc = State->Resources[Texture.Index].TextureDesc;
		requiref(Desc.NumMips && Desc.ArraySize && GetTextureAspects(Desc.Format) != ERHITextureAspect::None,
			"texture range invalid for extraction");
		State->Resources[Texture.Index].FinalAccess = FinalAccess;
		State->Resources[Texture.Index].TextureDestination = Destination;
	}

	auto FRDGBuilder::QueueBufferExtraction(
		FRDGBufferHandle Buffer, FBufferRHIRef* Destination,
		ERHIAccess FinalAccess) -> void
	{
		RequireBuilding();
		requiref(Buffer.Owner == State->Owner && Buffer.Index < State->Resources.size()
			&& State->Resources[Buffer.Index].Kind
				== ERDGResourceKind::Buffer,
			"buffer extraction handle invalid: index={} actual={}",
			Buffer.Index, static_cast<uint64>(FinalAccess));
		requiref(Destination && IsExportAccessAllowed(ERDGResourceKind::Buffer, FinalAccess),
			"buffer extraction invalid: index={} final-access={}", Buffer.Index, static_cast<uint64>(FinalAccess));
		requiref(!State->Resources[Buffer.Index].IsExported(), "buffer extraction duplicate: index={}", Buffer.Index);
		checkf(std::ranges::none_of(State->Resources, [&](const FGraphResource& Existing) {
			return Existing.BufferDestination == Destination;
		}), "buffer extraction destination reused: index={}", Buffer.Index);
		requiref(State->Resources[Buffer.Index].BufferDesc.Size > 0, "buffer range invalid for extraction");
		State->Resources[Buffer.Index].FinalAccess = FinalAccess;
		State->Resources[Buffer.Index].BufferDestination = Destination;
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
		FRDGParameterizedPassExecute ParameterizedExecute, FRDGRecordingPassExecute RecordingExecute,
		ERDGRecordingPolicy RecordingPolicy)
		-> FRDGPassHandle
	{
		RequireBuilding();
		ValidatePassParameterAllocation(State->ParameterStorage, Name, Layout, Parameters, AllocationIndex, Lifetime.get());

		FGraphPass Pass{
			.Name = State->Qualify(Name),
			.Type = Type,
			.ParameterizedExecute = std::move(ParameterizedExecute),
			.RecordingExecute = std::move(RecordingExecute),
			.RecordingPolicy = RecordingPolicy,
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

	auto FRDGBuilder::SetAsyncComputeEnabled(bool bEnabled) -> void
	{
		RequireBuilding();
		State->bAsyncComputeEnabled = bEnabled;
	}

	auto FRDGBuilder::SetTransientAliasingEnabled(bool bEnabled) -> void
	{
		RequireBuilding();
		State->bTransientAliasingEnabled = bEnabled;
	}

	auto FRDGBuilder::EnablePassCulling() -> void
	{
		RequireBuilding();
		State->bEnableCulling = true;
	}

	auto FRDGBuilder::SetBudget(const FRDGBudget& Budget) -> void
	{
		RequireBuilding();
		State->Budget = Budget;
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
		FRDGTextureHandle Texture, const FRHITextureSubresourceRange& Range,
		ERDGUse Use, ERHIAccess Access, bool bDiscard, bool bStore,
		bool bPassManagedTransition, ERHIAccess ResultAccess) -> void
	{
		RequireManualPass(Pass);
		FGraphUse DeclaredUse;
		DeclaredUse.ResourceIndex = Texture.Owner == State->Owner ? Texture.Index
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
		FRDGTextureHandle Texture,
		const FRHITextureSubresourceRange& Range, ERDGUse Use,
		ERHIAccess Access, bool bDiscard) -> void
	{
		DeclareTextureUse(Pass, Texture, Range, Use, Access, bDiscard);
	}

	auto FRDGBuilder::UseBuffer(FRDGPassHandle Pass,
		FRDGBufferHandle Buffer, uint64 Offset, uint64 Size,
		ERDGUse Use, ERHIAccess Access, bool bDiscard) -> void
	{
		RequireManualPass(Pass);
		FGraphUse DeclaredUse;
		DeclaredUse.ResourceIndex = Buffer.Owner == State->Owner ? Buffer.Index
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
		FRDGTextureHandle Texture,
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
		FRDGPassHandle Pass, FRDGTextureHandle Texture,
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
		FRDGPassHandle Pass, FRDGTextureHandle Texture,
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
		FRDGPassHandle Pass, FRDGTextureHandle Texture,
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
		FRDGTextureHandle Texture,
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
		uint64 Owner, uint32 Index, const void* TypeIdentity,
		ERDGUse Use) -> void
	{
		RequireManualPass(Pass);
		requiref(Use == ERDGUse::Read || Use == ERDGUse::Write,
			"value direction invalid: name={} index={} other-index={} actual={}",
			State->Passes[Pass.Index].Name, Pass.Index, Index, static_cast<uint64>(Use));
		requiref(Owner == State->Owner && Index < State->Resources.size()
			&& State->Resources[Index].ValueTypeIdentity != nullptr
			&& State->Resources[Index].ValueTypeIdentity == TypeIdentity,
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
