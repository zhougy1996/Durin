#include "Resources/FullscreenGeometryResources.h"

#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	auto FFullscreenGeometryResources::EnsureResources_RenderThread(
		FRHICommandListImmediate& CommandList) -> void
	{
		check(IsInRenderingThread());
		if (VertexBuffer) return;

		FVertexDeclarationElementList Elements;
		constexpr uint32 Stride = sizeof(FVertex);
		Elements[0] = FVertexElement(
			0, offsetof(FVertex, Position),
			EVertexElementType::Float2, 0, Stride);
		Elements[1] = FVertexElement(
			0, offsetof(FVertex, UV),
			EVertexElementType::Float2, 1, Stride);
		const std::array<FVertex, 3> Vertices = {
			FVertex{FVector2f{-1.0f, -1.0f}, FVector2f{0.0f, 0.0f}},
			FVertex{FVector2f{3.0f, -1.0f}, FVector2f{2.0f, 0.0f}},
			FVertex{FVector2f{-1.0f, 3.0f}, FVector2f{0.0f, 2.0f}},
		};
		const std::array<uint32, 3> Indices = {0, 1, 2};
		VertexDeclaration =
			GDynamicRHI->RHICreateVertexDeclaration(Elements);
		FRHIBufferCreateDesc VertexDesc =
			FRHIBufferCreateDesc::CreateVertex(
				"RendererFullscreenVertexBuffer",
				sizeof(FVertex)
					* static_cast<uint32>(Vertices.size()));
		VertexDesc.Usage |= EBufferUsageFlags::Static;
		VertexDesc.InitialData = {
			Vertices.data(),
			static_cast<uint32>(
				sizeof(FVertex) * Vertices.size())};
		VertexBuffer =
			GDynamicRHI->RHICreateBuffer(CommandList, VertexDesc);
		FRHIBufferCreateDesc IndexDesc =
			FRHIBufferCreateDesc::CreateIndex(
				"RendererFullscreenIndexBuffer",
				sizeof(uint32)
					* static_cast<uint32>(Indices.size()),
				sizeof(uint32));
		IndexDesc.Usage |= EBufferUsageFlags::Static;
		IndexDesc.InitialData = {
			Indices.data(),
			static_cast<uint32>(
				sizeof(uint32) * Indices.size())};
		IndexBuffer =
			GDynamicRHI->RHICreateBuffer(CommandList, IndexDesc);
	}

	auto FFullscreenGeometryResources::GetRasterizerState_RenderThread() -> const FRasterizerStateRHIRef&
	{
		check(IsInRenderingThread());
		if (!Rasterizer) Rasterizer = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		return Rasterizer;
	}

	auto FFullscreenGeometryResources::GetVertexDeclaration_RenderThread() const
		-> const FVertexDeclarationRHIRef&
	{
		check(IsInRenderingThread());
		return VertexDeclaration;
	}

	auto FFullscreenGeometryResources::GetVertexBuffer_RenderThread() const
		-> const FBufferRHIRef&
	{
		check(IsInRenderingThread());
		return VertexBuffer;
	}

	auto FFullscreenGeometryResources::GetIndexBuffer_RenderThread() const
		-> const FBufferRHIRef&
	{
		check(IsInRenderingThread());
		return IndexBuffer;
	}

	auto FFullscreenGeometryResources::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		Rasterizer.reset();
		IndexBuffer = nullptr;
		VertexBuffer = nullptr;
		VertexDeclaration = nullptr;
	}

} // namespace Durin
