#include "VertexFactory.h"
#include "Shader/ShaderParameterSchemaInternal.h"
#include "DynamicRHI.h"
#include "PipelineStateCache.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	FVertexFactoryType::FVertexFactoryType(std::string_view InName)
		: FVertexFactoryType(InName, EVertexFactoryFlags::None) {}

	FVertexFactoryType::FVertexFactoryType(std::string_view InName, EVertexFactoryFlags InFlags,
		FGetPSOPrecacheVertexFetchElements InGetPSOPrecacheVertexFetchElements, FVertexFactoryShaderDescription InShaderDescription)
		: ShaderDescription(std::move(InShaderDescription)), Name(InName), Flags(InFlags),
		GetPSOPrecacheVertexFetchElementsFunction(InGetPSOPrecacheVertexFetchElements)
	{
		checkf(!Name.empty(), "Vertex Factory type name must not be empty");
	}

	FVertexFactoryShaderDescription::FParameterLayout::FParameterLayout(
		const FShaderParametersMetadata& Metadata, FBindElement InBind)
		: Bind(InBind), Parameters(Private::RegisterShaderParameters(Metadata))
	{
		if (!Parameters) return;
		for (const auto& Field : Parameters->Fields)
		{
			if (Field.OwnerName != "VertexFactory" || Field.Scope != EShaderParameterBindingScope::Draw
				|| Field.Kind != EShaderParameterMemberKind::Resource)
			{
				Parameters = std::unexpected(std::format("Invalid vertex factory draw field '{}'", Field.ShaderName));
				return;
			}
		}
		if (std::ranges::any_of(Parameters->Traversal, [](const auto& Field) { return IsGraphParameter(Field.Type); }))
			Parameters = std::unexpected("Vertex factory draw parameters cannot reference graph resources");
	}

	auto FVertexFactoryType::CreateShaderParameters(EShaderFrequency Frequency, const FShaderReflectionData& Reflection) const
		-> FShaderParameterBindings
	{
		FShaderParameterBindings Parameters;
		const auto* Layout = ShaderDescription.ParameterLayouts[size_t(Frequency)];
		if (!Layout || !Layout->Parameters) return Parameters;
		for (const auto& Field : Layout->Parameters->Traversal)
		{
			const auto Slot = std::ranges::find(Reflection.ResourceBindings,
				Layout->Parameters->Fields[Field.MemberIndex].ShaderName, &FShaderResourceBinding::Name);
			if (Slot != Reflection.ResourceBindings.end())
				Parameters.Add({Field.Offset, Slot->SetIndex, Slot->BindingIndex, Field.Type, Slot->ArraySize});
		}
		return Parameters;
	}

	auto FVertexFactoryType::GetPSOPrecacheVertexFetchElements(EVertexInputStreamType StreamType,
		FVertexDeclarationElementList& Elements) const -> void
	{
		Elements = {};
		if (SupportsPSOPrecaching() && StreamType < EVertexInputStreamType::Count && GetPSOPrecacheVertexFetchElementsFunction)
			GetPSOPrecacheVertexFetchElementsFunction(StreamType, Elements);
	}

	FVertexFactory::FVertexFactory() = default;
	FVertexFactory::~FVertexFactory() = default;

	auto FVertexFactory::InitDeclaration(const FVertexDeclarationElementList& Elements, int32 InPrimitiveIdStreamIndex) -> void
	{
		check(IsInRenderingThread());
		if (VertexDeclarationRHI != nullptr || GDynamicRHI == nullptr) return;
		VertexDeclarationRHI = PipelineStateCache::GetOrCreateVertexDeclaration(Elements);
		PrimitiveIdStreamIndex = InPrimitiveIdStreamIndex;
	}

	auto FVertexFactory::ReleaseRHI() -> void
	{
		check(IsInRenderingThread());
		VertexDeclarationRHI = nullptr;
		PrimitiveIdStreamIndex = INDEX_NONE;
		Streams.clear();
	}

	auto FVertexFactory::BindStreams(
		FRHICommandListImmediate& CommandList) const -> void
	{
		check(IsInRenderingThread());
		check(IsReady());
		for (const FVertexInputStream& Stream : Streams)
		{
			CommandList.BindVertexBuffer(
				Stream.StreamIndex, Stream.VertexBuffer, Stream.Offset);
		}
	}
}
