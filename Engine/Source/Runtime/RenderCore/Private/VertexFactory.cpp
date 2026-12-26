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
		-> std::optional<FVertexFactoryShaderParameters>
	{
		const auto* Metadata = GetShaderParameterLayout(Frequency);
		FVertexFactoryShaderParameters Parameters;
		if (!Metadata) return Parameters;
		FShaderParameterBindings Bound;
		if (!Bound.Bind(Metadata, Map)) return {};
		for (const auto& Field : Bound.GetResources())
		{
			if (Field.OwnerName != "VertexFactory" || Field.Scope != EShaderParameterBindingScope::Draw) return {};
			Parameters.Fields.push_back(Field);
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

	auto FVertexFactory::InitRHI(FRHICommandListBase&) -> void
	{
		check(IsInRenderingThread());
		if (VertexDeclarationRHI != nullptr || GDynamicRHI == nullptr) return;
		const bool bHasElements = std::ranges::any_of(
			DeclarationElements,
			[](const FVertexElement& Element) {
				return Element.Type != EVertexElementType::None;
			});
		if (!bHasElements || Streams.empty()) return;
		VertexDeclarationRHI = PipelineStateCache::GetOrCreateVertexDeclaration(DeclarationElements);
	}

	auto FVertexFactory::ReleaseRHI() -> void
	{
		check(IsInRenderingThread());
		VertexDeclarationRHI = nullptr;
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
