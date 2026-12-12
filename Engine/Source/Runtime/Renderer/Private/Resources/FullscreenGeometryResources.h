#pragma once

#include "CoreMinimal.h"

#include "Math/Vector.h"
#include "RendererAPI.h"
#include "RHIResources.h"

namespace Durin
{
	class FRHICommandListImmediate;

	// Owns the fullscreen triangle, vertex layout and no-cull rasterizer shared by
	// screen-space passes.
	class RENDERER_API FFullscreenGeometryResources
	{
	public:
		struct FVertex
		{
			FVector2f Position;
			FVector2f UV;
		};

		auto EnsureResources_RenderThread(
			FRHICommandListImmediate& CommandList) -> void;
		auto GetRasterizerState_RenderThread() -> const FRasterizerStateRHIRef&;
		auto GetVertexDeclaration_RenderThread() const
			-> const FVertexDeclarationRHIRef&;
		auto GetVertexBuffer_RenderThread() const -> const FBufferRHIRef&;
		auto GetIndexBuffer_RenderThread() const -> const FBufferRHIRef&;
		auto ReleaseResources_RenderThread() -> void;

	private:
		FRasterizerStateRHIRef Rasterizer;
		FVertexDeclarationRHIRef VertexDeclaration;
		FBufferRHIRef VertexBuffer;
		FBufferRHIRef IndexBuffer;
	};

} // namespace Durin
