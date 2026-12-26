#pragma once

#include "CoreMinimal.h"

#include "StaticMeshEditorAPI.h"

namespace Durin { class DStaticMesh; class MWidget; }

namespace Durin::StaticMeshEditor
{
	// Owns one isolated world, mesh component, light, viewport, and camera.
	class STATICMESHEDITOR_API FStaticMeshPreview final
	{
	public:
		explicit FStaticMeshPreview(uint64 PreviewId);
		~FStaticMeshPreview();

		auto SetVisible(bool bVisible) -> void;
		auto GetViewportWidget() -> std::shared_ptr<MWidget>;
		auto Update(DStaticMesh& Mesh) -> std::string;
		auto ResetView() -> void;
		auto SetWireframe(bool bWireframe) -> void;
		auto IsWireframe() const -> bool;

	private:
		class FImpl;
		std::unique_ptr<FImpl> Impl;
	};
}
