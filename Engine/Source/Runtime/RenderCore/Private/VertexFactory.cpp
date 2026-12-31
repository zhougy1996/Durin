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
			// Mesh element bindings supply direct resources before graph recording.
			if (Field.ValueSize || IsGraphParameter(Field.Type)
				|| Field.StaticUniform.Slot != ERHIUniformBufferStaticSlot::Count)
			{
				Parameters = std::unexpected(std::format("Vertex factory parameter '{}' requires a direct resource", Field.ShaderName));
				return;
			}
		}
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
