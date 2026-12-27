#pragma once

#include "CoreMinimal.h"

#include "ImGui/ImGuiCommon.h"

#include "RHIResources.h"

struct ImDrawData;
struct ImGuiViewport;

namespace Durin::MonaImGui
{
	// Holds transient vertex and index buffers for one in-flight ImGui frame.
	struct FImGuiRHIImpl_FrameRenderBuffers
	{
		FBufferRHIRef VertexBuffer;
		FBufferRHIRef IndexBuffer;
	};

	// Rotates ImGui render buffers across the engine's frames in flight.
	struct FImGuiRHIImpl_WindowRenderBuffers
	{
		std::array<FImGuiRHIImpl_FrameRenderBuffers, FrameInFlight> FrameRenderBuffers;
		std::shared_ptr<uint64> PendingPresentationSerial;

		auto Clear() -> void;
	};

	auto ImGuiRHIImpl_Init() -> void;

	auto ImGuiRHIImpl_Shutdown() -> void;

	auto ImGuiRHIImpl_EnsureMainViewportData(ImGuiViewport* Viewport) -> void;

	auto ImGuiRHIImpl_RenderMainViewport(ImGuiViewport* Viewport) -> void;

	auto ImGuiRHIImpl_RenderDrawData(const FViewportRHIRef& InViewport, ImDrawData* DrawData, FImGuiRHIImpl_WindowRenderBuffers* WindowRenderBuffers = nullptr, bool bPresent = true) -> void;

	auto ImGuiRHIImpl_PresentViewport(const FViewportRHIRef& InViewport, FImGuiRHIImpl_WindowRenderBuffers& Buffers) -> void;

}
