#include "VertexFactory.h"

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

	auto FVertexFactoryType::CreateShaderParameters(EShaderFrequency Frequency, const FShaderParameterMap& Map) const
		-> std::optional<FShaderParameterBindings>
	{
		const auto* Metadata = GetShaderParameterLayout(Frequency);
		FShaderParameterBindings Parameters;
		if (!Parameters.Bind(Metadata, Map) || !Parameters.GetGraphUniformBuffers().empty()) return {};
		for (const auto Fields : {Parameters.GetResources(), Parameters.GetUniformBuffers()})
			for (const auto& Field : Fields)
				if (Field.OwnerName != "VertexFactory" || Field.Scope != EShaderParameterBindingScope::Draw) return {};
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
