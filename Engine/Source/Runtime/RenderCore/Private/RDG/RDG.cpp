#include "RDGBuilderInternal.h"
#include "Misc/Time.h"
#include "Backend/RHITextureUpload.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		struct FLoweredParameterUse final
		{
			FGraphUse Use;
			bool bPresent = false;
		};
		auto ResourceContract(const FGraphResource& Resource) -> FRDGResourceContractContext;
		auto ExternalContractsEqual(const FGraphResource& Left, const FGraphResource& Right) -> bool;

		auto ResourceContract(const FGraphResource& Resource) -> FRDGResourceContractContext
		{
			return {Resource.Name, Resource.Kind, Resource.TextureDesc, Resource.BufferDesc, Resource.InitialAccess, Resource.FinalAccess};
		}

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

	template<typename TextureIndex, typename BufferIndex, typename TokenIndex, typename TextureView>
	auto LowerParameterUse(const FRDGParameterMemberMetadata& Member,
		const void* ElementData, std::string_view FieldPath, uint64 Owner,
		std::span<const FGraphResource> Resources,
		TextureIndex&& GetTextureIndex, BufferIndex&& GetBufferIndex,
		TokenIndex&& GetTokenIndex, TextureView&& GetTextureView)
		-> FLoweredParameterUse
	{
		FLoweredParameterUse Result;
		auto& Use = Result.Use;
		Use = MakeParameterUse(Member, FieldPath);

		auto Visit = [&]<typename Wrapper>(auto&& ReadWrapper) {
			if (Member.bOptional)
			{
				const auto& Optional = *static_cast<
					const std::optional<Wrapper>*>(ElementData);
				if (!Optional.has_value()) return false;
				ReadWrapper(*Optional);
			}
			else ReadWrapper(*static_cast<const Wrapper*>(ElementData));
			return true;
		};

		auto ReadAttachment = [&](const auto& Value) {
			Use.ResourceIndex = GetTextureIndex(Value.Texture);
			Use.TextureRange = Value.Range;
			Use.bGraphAttachment = true;
			Use.LoadAction = Value.LoadAction;
			const auto ExpectedAccess = Member.Kind == ERDGParameterMemberKind::ColorAttachmentBinding
				? ERHIAccess::ColorAttachmentReadWrite : ERHIAccess::DepthStencilReadWrite;
			const auto Policy = NormalizeRDGAttachment(Value.Access, Value.LoadAction, Value.StoreAction);
			if (Policy && Value.Access == ExpectedAccess)
			{
				Use.Use = Policy->Use;
				Use.Access = Policy->Access;
				Use.bDiscard = Policy->bDiscard;
				Use.bStore = Policy->bStore;
			}
		};
		auto ReadTextureView = [&](const auto& Handle) {
			const auto* View = GetTextureView(Handle);
			Use.ResourceIndex = View ? GetTextureIndex(View->Texture) : UINT32_MAX;
			if (View) Use.TextureRange = View->Range;
		};

		switch (Member.Kind)
		{
		case ERDGParameterMemberKind::ColorAttachmentBinding:
			Result.bPresent = Visit.template operator()<FRDGColorAttachmentBinding>(ReadAttachment);
			break;
		case ERDGParameterMemberKind::DepthStencilAttachmentBinding:
			Result.bPresent = Visit.template operator()<FRDGDepthStencilAttachmentBinding>(ReadAttachment);
			break;
		case ERDGParameterMemberKind::TextureAccess:
			Result.bPresent = Visit.template operator()<FRDGTextureAccess>(
				[&](const auto& Value) {
					Use.ResourceIndex = GetTextureIndex(Value.Texture);
					Use.TextureRange = Value.Range;
					Use.Use = Value.Use;
					Use.Access = Value.Access;
					Use.bDiscard = Value.bDiscard;
				});
			break;
		case ERDGParameterMemberKind::BufferAccess:
			Result.bPresent = Visit.template operator()<FRDGBufferAccess>(
				[&](const auto& Value) {
					Use.ResourceIndex = GetBufferIndex(Value.Buffer);
					Use.BufferOffset = Value.Offset;
					Use.BufferSize = Value.Size;
					Use.Use = Value.Use;
					Use.Access = Value.Access;
					Use.bDiscard = Value.bDiscard;
				});
			break;
		case ERDGParameterMemberKind::Texture:
			Result.bPresent = Visit.template operator()<
				FRDGTextureParameter>([&](const auto& Value) {
					Use.ResourceIndex = GetTextureIndex(Value.Texture);
					Use.TextureRange = Value.Range;
				});
			break;
		case ERDGParameterMemberKind::TextureSRV:
			Result.bPresent = Visit.template operator()<FRDGTextureSRVHandle>(ReadTextureView);
			break;
		case ERDGParameterMemberKind::TextureUAV:
			Result.bPresent = Visit.template operator()<FRDGTextureUAVHandle>(ReadTextureView);
			break;
		case ERDGParameterMemberKind::Buffer:
			Result.bPresent = Visit.template operator()<
				FRDGBufferParameter>([&](const auto& Value) {
					Use.ResourceIndex = GetBufferIndex(Value.Buffer);
					Use.BufferOffset = Value.Offset;
					Use.BufferSize = Value.Size;
				});
			break;
		case ERDGParameterMemberKind::Token:
			Result.bPresent = Visit.template operator()<
				FRDGTokenParameter>([&](const auto& Value) {
					Use.ResourceIndex = GetTokenIndex(Value.Token);
					Use.bDiscard = Member.Use != ERDGUse::Read;
				});
			break;
		case ERDGParameterMemberKind::ColorAttachment:
		case ERDGParameterMemberKind::ManagedColorAttachment:
			Result.bPresent = Visit.template operator()<
				FRDGColorAttachmentParameter>([&](const auto& Value) {
					Use.ResourceIndex = GetTextureIndex(Value.Texture);
					Use.TextureRange = Value.Range;
				});
			break;
		case ERDGParameterMemberKind::DepthStencilAttachment:
		case ERDGParameterMemberKind::ManagedDepthStencilAttachment:
			Result.bPresent = Visit.template operator()<
				FRDGDepthStencilAttachmentParameter>([&](const auto& Value) {
					Use.ResourceIndex = GetTextureIndex(Value.Texture);
					Use.TextureRange = Value.Range;
				});
			break;
		case ERDGParameterMemberKind::ManagedTexture:
			Result.bPresent = Visit.template operator()<
				FRDGManagedTextureParameter>([&](const auto& Value) {
					Use.ResourceIndex = GetTextureIndex(Value.Texture);
					Use.TextureRange = Value.Range;
				});
			break;
		case ERDGParameterMemberKind::ValueRead:
		case ERDGParameterMemberKind::ValueWrite:
		{
			uint64 ValueOwner = 0;
			uint32 Index = 0;
			Result.bPresent = Member.ReadValueHandle != nullptr
				&& Member.ReadValueHandle(ElementData, ValueOwner, Index);
			Use.ResourceIndex = ValueOwner == Owner
				? Index : std::numeric_limits<uint32>::max();
			Use.bDiscard = Member.Use == ERDGUse::Write;
			if (Result.bPresent && (Index >= Resources.size()
				|| Resources[Index].ValueTypeIdentity
					!= Member.ValueTypeIdentity))
				Use.ResourceIndex = std::numeric_limits<uint32>::max();
			break;
		}
		case ERDGParameterMemberKind::Nested: break;
		case ERDGParameterMemberKind::Opaque: break;
		}
		return Result;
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

	auto FRDGBuilder::GetExecutionResult() const -> const std::optional<FRDGExecutionResult>&
	{ return State->ExecutionResult; }

	auto FRDGBuilder::GetGPUCompletion() const -> FRHIGPUSyncPointRef
	{
		if (!State->ExecutionResult || !State->ExecutionResult->has_value() || State->SubmissionSyncPoints.empty()) return {};
		return State->SubmissionSyncPoints.back();
	}

	auto FRDGBuilder::HasCompiledPlan() const -> bool
	{ return State->bCompiled; }

	auto FRDGBuilder::CompileForTesting() -> FRDGCompileResult
	{
		if (State->Lifecycle != ERDGBuilderState::Building)
			return std::unexpected(ERDGStateError::BuilderConsumed);
		State->Lifecycle = ERDGBuilderState::Compiling;
		struct FFailureGuard
		{
			ERDGBuilderState& State;
			~FFailureGuard()
			{
				if (State == ERDGBuilderState::Compiling) State = ERDGBuilderState::Failed;
			}
		} Guard{State->Lifecycle};
		auto Error = Compile();
		State->Lifecycle = Error.has_value() ? ERDGBuilderState::Preparing : ERDGBuilderState::Failed;
		return Error;
	}

	auto FRDGBuilder::AllocateParameterStorage(size_t Size,
		size_t Alignment, const FRDGParametersMetadata* Metadata,
		const FRDGParameterLayoutBuildResult& LayoutResult,
		void (*Destroy)(void*), std::weak_ptr<void>& OutLifetime,
		size_t& OutAllocationIndex) -> void*
	{
		RequireBuilding();
		if (!LayoutResult)
		{
			State->DeclarationErrors.push_back(LayoutResult.error());
			return nullptr;
		}
		if ((*LayoutResult)->Metadata != Metadata
			|| Metadata->StructSize != Size
			|| Metadata->StructAlignment != Alignment)
		{
			State->DeclarationErrors.push_back(FRDGMetadataError{ERDGMetadataError::ParameterLayoutMismatch,
				FRDGMetadataErrorContext{.ExpectedSize = Size,
					.ActualSize = Metadata ? Metadata->StructSize : 0,
					.ExpectedAlignment = Alignment,
					.ActualAlignment = Metadata ? Metadata->StructAlignment : 0}});
			return nullptr;
		}
		auto Allocation = std::make_shared<FGraphParameterAllocation>(
			Size, Alignment, Destroy);
		Allocation->Layout = LayoutResult->get();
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
		if (Name.empty() || StableTypeName.empty() || TypeIdentity == nullptr
			|| Size == 0 || Alignment == 0 || Destroy == nullptr)
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::ValueStorageInvalid,
				FRDGIdentityErrorContext{.Name = std::string(Name),
					.TypeName = std::string(StableTypeName),
					.Expected = Size,
					.Actual = Alignment}});
			return nullptr;
		}
		for (const auto& Existing : State->Resources)
		{
			if (Existing.ValueTypeIdentity == nullptr) continue;
			if (Existing.ValueTypeIdentity == TypeIdentity
				&& Existing.ValueTypeName != StableTypeName)
			{
				State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::ValueTypeNameChanged,
					FRDGIdentityErrorContext{.Name = std::string(Name),
						.OtherName = Existing.ValueTypeName,
						.TypeName = std::string(StableTypeName)}});
				return nullptr;
			}
			if (Existing.ValueTypeIdentity != TypeIdentity
				&& Existing.ValueTypeName == StableTypeName)
			{
				State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::ValueTypeNameReused,
					FRDGIdentityErrorContext{.Name = std::string(Name),
						.TypeName = std::string(StableTypeName)}});
				return nullptr;
			}
		}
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
		State->Resources.push_back(std::move(Resource));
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
				if (!ExternalContractsEqual(Canonical, Resource))
					State->DeclarationErrors.push_back(FRDGExternalConflictError{ResourceContract(Canonical), ResourceContract(Resource)});
				return {State->Owner, ExistingIndex};
			}
		}
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		State->Resources.push_back(std::move(Resource));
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
		State->Resources.push_back(std::move(Resource));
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
		const FRHITextureSubresourceRange& Range, ETextureCreateFlags RequiredUsage) -> std::optional<uint32>
	{
		RequireBuilding();
		const auto Desc = GetTextureDesc(Texture);
		if (!Desc)
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::ResourceHandleInvalid});
			return std::nullopt;
		}
		if (!EnumHasAllFlags(Desc->Flags, RequiredUsage))
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::RequiredAccessInvalid});
			return std::nullopt;
		}
		if (Range.Aspects == ERHITextureAspect::None
			|| !EnumHasAllFlags(GetTextureAspects(Desc->Format), Range.Aspects)
			|| Range.NumMips == 0 || Range.FirstMip >= Desc->NumMips
			|| Range.NumMips > Desc->NumMips - Range.FirstMip
			|| Range.NumArrayLayers == 0 || Range.FirstArrayLayer >= Desc->ArraySize
			|| Range.NumArrayLayers > Desc->ArraySize - Range.FirstArrayLayer
			|| (RequiredUsage == ETextureCreateFlags::Storage
				&& (Range.Aspects != ERHITextureAspect::Color || Range.NumMips != 1)))
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::TextureRangeInvalid});
			return std::nullopt;
		}
		const auto Index = static_cast<uint32>(State->TextureViews.size());
		State->TextureViews.push_back({Texture, Range});
		return Index;
	}

	auto FRDGBuilder::CreateSRV(FRDGTextureHandle Texture,
		const FRHITextureSubresourceRange& Range) -> FRDGTextureSRVHandle
	{
		const auto Index = RegisterTextureView(Texture, Range, ETextureCreateFlags::ShaderResource);
		return Index ? FRDGTextureSRVHandle(State->Owner, *Index) : FRDGTextureSRVHandle{};
	}

	auto FRDGBuilder::CreateUAV(FRDGTextureHandle Texture,
		const FRHITextureSubresourceRange& Range) -> FRDGTextureUAVHandle
	{
		const auto Index = RegisterTextureView(Texture, Range, ETextureCreateFlags::Storage);
		return Index ? FRDGTextureUAVHandle(State->Owner, *Index) : FRDGTextureUAVHandle{};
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
				if (!ExternalContractsEqual(Canonical, Resource))
					State->DeclarationErrors.push_back(FRDGExternalConflictError{ResourceContract(Canonical), ResourceContract(Resource)});
				return {State->Owner, ExistingIndex};
			}
		}
		const uint32 Index = static_cast<uint32>(State->Resources.size());
		State->Resources.push_back(std::move(Resource));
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
		State->Resources.push_back(std::move(Resource));
		return {State->Owner, Index};
	}

	auto FRDGBuilder::FindTextureUploadDesc(FRDGTextureHandle Texture) -> const FRHITextureDesc*
	{
		if (Texture.Owner != State->Owner || Texture.Index >= State->Resources.size()
			|| State->Resources[Texture.Index].Kind != ERDGResourceKind::Texture)
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::ResourceHandleInvalid});
			return nullptr;
		}
		const auto& Desc = State->Resources[Texture.Index].TextureDesc;
		if (!EnumHasAllFlags(Desc.Flags, ETextureCreateFlags::DestinationCopy))
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::RequiredAccessInvalid});
			return nullptr;
		}
		return &Desc;
	}

	auto FRDGBuilder::QueueTextureUpload(FRDGTextureHandle Texture, uint32 Mip,
		uint32 Layer, const FUpdateTextureRegion2D& Region, uint32 SourcePitch, FByteView Source) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto* Desc = FindTextureUploadDesc(Texture);
		if (!Desc) return {};
		auto Data = FRHITextureUploadData::Pack2D(*Desc, Mip, Layer, Region, SourcePitch, Source);
		if (!Data)
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::TextureRangeInvalid});
			return {};
		}
		return QueueTextureUploadData(Texture, std::move(*Data));
	}

	auto FRDGBuilder::QueueTextureUpload(FRDGTextureHandle Texture, uint32 Mip,
		const FUpdateTextureRegion3D& Region, uint32 RowPitch, uint32 DepthPitch, FByteView Source) -> FRDGPassHandle
	{
		RequireBuilding();
		const auto* Desc = FindTextureUploadDesc(Texture);
		if (!Desc) return {};
		auto Data = FRHITextureUploadData::Pack3D(*Desc, Mip, Region, RowPitch, DepthPitch, Source);
		if (!Data)
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::TextureRangeInvalid});
			return {};
		}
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
		if (Data.empty())
		{
			State->DeclarationErrors.push_back(FRDGUseError{
				ERDGUseError::BufferRangeInvalid});
			return {};
		}
		return QueueBufferUploadData(Buffer, Offset, FRHIBufferUploadData::Copy(Data));
	}

	auto FRDGBuilder::QueueBufferUploadOwned(FRDGBufferHandle Buffer,
		uint32 Offset, FByteBuffer Data) -> FRDGPassHandle
	{
		RequireBuilding();
		if (Data.empty())
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::BufferRangeInvalid});
			return {};
		}
		return QueueBufferUploadData(Buffer, Offset, FRHIBufferUploadData::Take(std::move(Data)));
	}

	auto FRDGBuilder::QueueBufferUploadData(FRDGBufferHandle Buffer, uint32 Offset,
		std::shared_ptr<const FRHIBufferUploadData> Owned) -> FRDGPassHandle
	{
		const auto Data = Owned->GetData();
		if (Buffer.Owner != State->Owner || Buffer.Index >= State->Resources.size()
			|| State->Resources[Buffer.Index].Kind != ERDGResourceKind::Buffer)
		{
			State->DeclarationErrors.push_back(FRDGUseError{
				ERDGUseError::ResourceHandleInvalid});
			return {};
		}
		const auto& Desc = State->Resources[Buffer.Index].BufferDesc;
		if (Data.empty() || Data.size() > UINT32_MAX
			|| Offset > Desc.Size || Data.size() > Desc.Size - Offset)
		{
			State->DeclarationErrors.push_back(FRDGUseError{
				ERDGUseError::BufferRangeInvalid,
				FRDGUseErrorContext{.ResourceIndex = Buffer.Index,
					.BufferOffset = Offset, .BufferSize = Data.size(),
					.BufferCapacity = Desc.Size}});
			return {};
		}
		if (!EnumHasAllFlags(Desc.Usage, EBufferUsageFlags::DestinationCopy))
		{
			State->DeclarationErrors.push_back(FRDGUseError{
				ERDGUseError::RequiredAccessInvalid});
			return {};
		}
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
		if (Stride == 0 || Data.empty() || Data.size() % Stride != 0)
		{
			State->DeclarationErrors.push_back(FRDGUseError{
				ERDGUseError::BufferRangeInvalid});
			return {};
		}
		if (Data.size() > UINT32_MAX)
		{
			State->DeclarationErrors.push_back(FRDGUseError{ERDGUseError::BufferRangeInvalid});
			return {};
		}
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
		if (Stride == 0 || Data.empty() || Data.size() > UINT32_MAX
			|| Data.size() % Stride != 0)
		{
			State->DeclarationErrors.push_back(FRDGUseError{
				ERDGUseError::BufferRangeInvalid});
			return {};
		}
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
		State->Resources.push_back(std::move(Resource));
		return {State->Owner, Index};
	}

	auto FRDGBuilder::QueueTextureExtraction(
		FRDGTextureHandle Texture, FTextureRHIRef* Destination,
		ERHIAccess FinalAccess) -> void
	{
		RequireBuilding();
		if (Texture.Owner != State->Owner || Texture.Index >= State->Resources.size()
			|| State->Resources[Texture.Index].Kind
				!= ERDGResourceKind::Texture)
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::TextureExtractionHandleInvalid,
				FRDGIdentityErrorContext{.Index = Texture.Index,
					.Actual = static_cast<uint64>(FinalAccess)}});
			return;
		}
		if (Destination == nullptr || FinalAccess == ERHIAccess::None
			|| EnumHasAnyFlags(FinalAccess, ERHIAccess::Discard | ERHIAccess::Tracked))
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::TextureExtractionInvalid,
				FRDGIdentityErrorContext{.Index = Texture.Index,
					.Actual = static_cast<uint64>(FinalAccess)}});
			return;
		}
		if (std::ranges::any_of(State->Resources,
			[&](const FGraphResource& Existing) {
				return (&Existing == &State->Resources[Texture.Index]
						&& Existing.IsExported())
					|| Existing.TextureDestination == Destination;
			}))
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::TextureExtractionDuplicate,
				FRDGIdentityErrorContext{.Index = Texture.Index,
					.Actual = static_cast<uint64>(FinalAccess)}});
			return;
		}
		State->Resources[Texture.Index].FinalAccess = FinalAccess;
		State->Resources[Texture.Index].TextureDestination = Destination;
	}

	auto FRDGBuilder::QueueBufferExtraction(
		FRDGBufferHandle Buffer, FBufferRHIRef* Destination,
		ERHIAccess FinalAccess) -> void
	{
		RequireBuilding();
		if (Buffer.Owner != State->Owner || Buffer.Index >= State->Resources.size()
			|| State->Resources[Buffer.Index].Kind
				!= ERDGResourceKind::Buffer)
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::BufferExtractionHandleInvalid,
				FRDGIdentityErrorContext{.Index = Buffer.Index,
					.Actual = static_cast<uint64>(FinalAccess)}});
			return;
		}
		if (Destination == nullptr || FinalAccess == ERHIAccess::None
			|| EnumHasAnyFlags(FinalAccess, ERHIAccess::Discard | ERHIAccess::Tracked))
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::BufferExtractionInvalid,
				FRDGIdentityErrorContext{.Index = Buffer.Index,
					.Actual = static_cast<uint64>(FinalAccess)}});
			return;
		}
		if (std::ranges::any_of(State->Resources,
			[&](const FGraphResource& Existing) {
				return (&Existing == &State->Resources[Buffer.Index]
						&& Existing.IsExported())
					|| Existing.BufferDestination == Destination;
			}))
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::BufferExtractionDuplicate,
				FRDGIdentityErrorContext{.Index = Buffer.Index,
					.Actual = static_cast<uint64>(FinalAccess)}});
			return;
		}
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
		State->Passes.push_back(std::move(Pass));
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
		const FRDGParametersMetadata* Metadata = Layout != nullptr
			? Layout->Metadata : nullptr;

		auto* Allocation = AllocationIndex < State->ParameterStorage.Allocations.size()
			? State->ParameterStorage.Allocations[AllocationIndex].get() : nullptr;
		if (Parameters == nullptr || Lifetime == nullptr || Layout == nullptr
			|| Allocation == nullptr || Allocation != Lifetime.get()
			|| Allocation->Data != Parameters || Allocation->Layout != Layout
			|| !Allocation->bConstructed)
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::ParameterAllocationInvalid,
				FRDGIdentityErrorContext{.Name = std::string(Name),
					.TypeName = Metadata && Metadata->StructName ? Metadata->StructName : "FParameters",
					.Index = AllocationIndex}});
			return {};
		}
		if (Allocation->bFrozen)
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::ParameterAllocationSubmitted,
				FRDGIdentityErrorContext{.Name = std::string(Name),
					.TypeName = Metadata && Metadata->StructName ? Metadata->StructName : "FParameters",
					.Index = AllocationIndex}});
			return {};
		}
		Allocation->bFrozen = true;

		FGraphPass ParameterizedPass;
		ParameterizedPass.Name = State->Qualify(Name);
		ParameterizedPass.Type = Type;
		ParameterizedPass.ParameterizedExecute = std::move(ParameterizedExecute);
		ParameterizedPass.RecordingExecute = std::move(RecordingExecute);
		ParameterizedPass.RecordingPolicy = RecordingPolicy;
		ParameterizedPass.ParameterLayout = Layout;
		ParameterizedPass.Parameters = Parameters;

		std::vector<FOptionalAlias> OptionalAliases;
		const auto* Bytes = static_cast<const std::byte*>(Parameters);
		for (uint32 LayoutElementIndex = 0;
			LayoutElementIndex < Layout->Elements.size(); ++LayoutElementIndex)
		{
			const FRDGParameterLayoutElement& Element =
				Layout->Elements[LayoutElementIndex];
			const FRDGParameterMemberMetadata& Member =
				*Layout->Leaves[Element.LeafIndex].Metadata;
			const void* ElementData = Bytes + Element.Offset;
			const std::string& FieldPath = Element.FieldPath;
			if (Member.bOptional && Member.ReadOptionalValueAddress != nullptr)
			{
				const void* ValueAddress = Member.ReadOptionalValueAddress(ElementData);
				if (ValueAddress != nullptr)
				{
					const auto AliasOffset = static_cast<uint32>(
						static_cast<const std::byte*>(ValueAddress) - Bytes);
					OptionalAliases.emplace_back(
						AliasOffset, LayoutElementIndex);
				}
			}

			FLoweredParameterUse Lowered = LowerParameterUse(Member,
				ElementData, FieldPath, State->Owner, State->Resources,
				[&](FRDGTextureHandle Handle) {
					return Handle.Owner == State->Owner ? Handle.Index
						: std::numeric_limits<uint32>::max();
				},
				[&](FRDGBufferHandle Handle) {
					return Handle.Owner == State->Owner ? Handle.Index
						: std::numeric_limits<uint32>::max();
				},
				[&](FRDGTokenHandle Handle) {
					return Handle.Owner == State->Owner ? Handle.Index
						: std::numeric_limits<uint32>::max();
				},
				[&](const auto& Handle) -> const FRDGTextureParameter* {
					return Handle.Owner == State->Owner && Handle.Index < State->TextureViews.size()
						? &State->TextureViews[Handle.Index] : nullptr;
				});
			if (Lowered.bPresent)
				ParameterizedPass.Uses.push_back(std::move(Lowered.Use));
		}
		std::ranges::sort(OptionalAliases);
		ParameterizedPass.OptionalAliases = FOptionalAliasTable(OptionalAliases);

		if (auto UseError = ValidatePassDeclarations(ParameterizedPass, State->Resources);
			!UseError.has_value())
		{
			if (auto* Context = &UseError.error().Context)
				Context->PassIndex = static_cast<uint32>(State->Passes.size());
			State->DeclarationErrors.push_back(std::move(UseError.error()));
			return {};
		}
		const uint32 Index = static_cast<uint32>(State->Passes.size());
		State->Passes.push_back(std::move(ParameterizedPass));
		return {State->Owner, Index};
	}

	auto FRDGBuilder::CanDeclareManualUse(FRDGPassHandle Pass) -> bool
	{
		RequireBuilding();
		if (Pass.Owner != State->Owner || Pass.Index >= State->Passes.size())
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::PassHandleInvalid,
				FRDGIdentityErrorContext{.Index = Pass.Index}});
			return false;
		}
		if (State->Passes[Pass.Index].ParameterLayout != nullptr)
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::ManualUseOnParameterizedPass,
				FRDGIdentityErrorContext{.Name = State->Passes[Pass.Index].Name,
					.Index = Pass.Index}});
			return false;
		}
		State->Passes[Pass.Index].TrackingUseIndices.reset();
		return true;
	}

	auto FRDGBuilder::MarkPassRoot(FRDGPassHandle Pass,
		std::string_view Reason) -> void
	{
		RequireBuilding();
		if (Pass.Owner != State->Owner || Pass.Index >= State->Passes.size())
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::RootHandleInvalid,
				FRDGIdentityErrorContext{.Index = Pass.Index}});
			return;
		}
		State->Passes[Pass.Index].bRoot = true;
		State->Passes[Pass.Index].RootReason = std::string(Reason);
	}

	auto FRDGBuilder::AddDispatchHint(FRDGPassHandle Pass) -> void
	{
		RequireBuilding();
		if (Pass.Owner != State->Owner || Pass.Index >= State->Passes.size())
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::PassHandleInvalid,
				FRDGIdentityErrorContext{.Index = Pass.Index}});
			return;
		}
		State->Passes[Pass.Index].bDispatchAfter = true;
	}

	auto FRDGBuilder::SetRasterPass(FRDGPassHandle Pass, const FRDGRasterPassOptions& Options) -> void
	{
		RequireBuilding();
		if (!Pass.IsValid() || Pass.Owner != State->Owner || Pass.Index >= State->Passes.size()) return;
		auto& Declaration = State->Passes[Pass.Index];
		// Attachment eligibility is authoring intent, so it follows the declaration
		// channel: the violation is reported by Execute instead of terminating the
		// process. Only callback-time and lifecycle violations stay fatal.
		const auto RejectBinding = [&](uint32 UseIndex, ERHIAccess Access) {
			FRDGUseErrorContext Context{.PassName = Declaration.Name, .PassIndex = Pass.Index};
			Context.UseIndex = UseIndex;
			if (UseIndex < Declaration.Uses.size())
			{
				const auto& Use = Declaration.Uses[UseIndex];
				Context.ResourceIndex = Use.ResourceIndex;
				if (Use.ResourceIndex < State->Resources.size())
					Context.ResourceName = State->Resources[Use.ResourceIndex].Name;
			}
			Context.Access = Access;
			State->DeclarationErrors.push_back(FRDGUseError{
				ERDGUseError::RasterBindingUnsupported, std::move(Context)});
		};
		uint32 Colors = 0, Depths = 0;
		uint32 LastAttachment = UINT32_MAX;
		for (uint32 UseIndex = 0; UseIndex < Declaration.Uses.size(); ++UseIndex)
		{
			const auto& Use = Declaration.Uses[UseIndex];
			if (Use.bPassManagedTransition)
			{
				RejectBinding(UseIndex, Use.Access);
				return;
			}
			if (!Use.bGraphAttachment) continue;
			LastAttachment = UseIndex;
			if (Use.Access == ERHIAccess::ColorAttachmentReadWrite) ++Colors;
			else ++Depths;
		}
		if (Colors > MaxSimultaneousRenderTargets || Depths > 1 || Colors + Depths == 0)
		{
			RejectBinding(LastAttachment, ERHIAccess::None);
			return;
		}
		Declaration.Raster = Options;
	}

	auto FRDGBuilder::SetPassAsyncComputeEligible(FRDGPassHandle Pass, bool bEligible) -> void
	{
		RequireBuilding();
		if (Pass.Owner != State->Owner || Pass.Index >= State->Passes.size()
			|| (bEligible && State->Passes[Pass.Index].Type != ERDGPassType::Compute))
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::AsyncPassInvalid,
				FRDGIdentityErrorContext{.Index = Pass.Index}});
			return;
		}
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
		if (Consumer.Owner != State->Owner || Consumer.Index >= State->Passes.size())
		{
			State->DeclarationErrors.push_back(FRDGDependencyError{ERDGDependencyError::ConsumerHandleInvalid, Producer.Index, Consumer.Index});
			return;
		}
		State->Passes[Consumer.Index].Prerequisites.push_back(
			Producer.Owner == State->Owner && Producer.Index < State->Passes.size()
				? Producer.Index : std::numeric_limits<uint32>::max());
	}

	auto FRDGBuilder::DeclareTextureUse(FRDGPassHandle Pass,
		FRDGTextureHandle Texture, const FRHITextureSubresourceRange& Range,
		ERDGUse Use, ERHIAccess Access, bool bDiscard, bool bStore,
		bool bPassManagedTransition, ERHIAccess ResultAccess) -> void
	{
		if (!CanDeclareManualUse(Pass)) return;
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
		if (!CanDeclareManualUse(Pass)) return;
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
		if (!CanDeclareManualUse(Pass)) return;
		FGraphUse DeclaredUse;
		DeclaredUse.ResourceIndex = Token.Owner == State->Owner ? Token.Index
			: std::numeric_limits<uint32>::max();
		DeclaredUse.Kind = ERDGResourceKind::Token;
		DeclaredUse.Use = Use;
		DeclaredUse.bDiscard = Use != ERDGUse::Read;
		State->Passes[Pass.Index].Uses.push_back(DeclaredUse);
	}

	auto FRDGBuilder::UseValueErased(FRDGPassHandle Pass,
		uint64 Owner, uint32 Index, const void* TypeIdentity,
		ERDGUse Use) -> void
	{
		if (!CanDeclareManualUse(Pass)) return;
		if (Use != ERDGUse::Read && Use != ERDGUse::Write)
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::ValueDirectionInvalid,
				FRDGIdentityErrorContext{.Name = State->Passes[Pass.Index].Name,
					.Index = Pass.Index,
					.OtherIndex = Index,
					.Actual = static_cast<uint64>(Use)}});
			return;
		}
		if (Owner != State->Owner || Index >= State->Resources.size()
			|| State->Resources[Index].ValueTypeIdentity == nullptr
			|| State->Resources[Index].ValueTypeIdentity != TypeIdentity)
		{
			State->DeclarationErrors.push_back(FRDGIdentityError{ERDGIdentityError::ValueHandleInvalid,
				FRDGIdentityErrorContext{.Name = State->Passes[Pass.Index].Name,
					.Index = Pass.Index,
					.OtherIndex = Index,
					.Actual = static_cast<uint64>(Use)}});
			return;
		}
		FGraphUse DeclaredUse;
		DeclaredUse.ResourceIndex = Index;
		DeclaredUse.Kind = ERDGResourceKind::Token;
		DeclaredUse.Use = Use;
		DeclaredUse.bDiscard = Use == ERDGUse::Write;
		State->Passes[Pass.Index].Uses.push_back(std::move(DeclaredUse));
	}

}
