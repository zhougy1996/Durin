#pragma once

#include "CoreMinimal.h"
#include "DObject/StrongObjectPtr.h"
#include "MaterialDraft.h"
#include "Materials/Material.h"

namespace Durin::MaterialEditor
{
	class DMaterialGraph;
	class FMaterialGraphCanvas;
	class FMaterialPreview;

	// Owns a transient base-material working copy. Publication keeps source identity
	// and refuses to overwrite an externally edited source material.
	class FMaterialEditingSession : public TMaterialDraft<DMaterial>
	{
	public:
		FMaterialEditingSession();
		~FMaterialEditingSession();
		auto Initialize(DMaterial& InSource, std::string& Error) -> bool;
		auto GetWorkingMaterial() const -> DMaterial* { return GetWorkingObject(); }
		auto Apply(std::string& Error) -> bool;
		auto CompilePreview() -> void;
		auto CancelPreview() -> void;
		auto TickPreview(bool Live, std::chrono::steady_clock::time_point Now = std::chrono::steady_clock::now()) -> void;

		TStrongObjectPtr<DMaterialGraph> Graph;
		std::unique_ptr<FMaterialGraphCanvas> Canvas;
		std::shared_ptr<FMaterialPreview> Preview;

	private:
		uint64 ObservedContent = 0;
		std::optional<std::chrono::steady_clock::time_point> PreviewDeadline;
	};
}
