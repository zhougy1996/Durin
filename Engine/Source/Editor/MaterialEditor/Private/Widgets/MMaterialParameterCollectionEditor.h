#pragma once

#include "DObject/ObjectKey.h"
#include "Toolkits/DetailsAssetToolkit.h"

namespace Durin::MaterialEditor
{
	class MMaterialParameterCollectionEditor final : public FDetailsAssetToolkit
	{
	public:
		auto GetToolkitId() const -> const FAssetEditorToolkitId& override;
		auto OnOpenAsset(DObject& Object) -> bool override;
		auto CreatePanels() -> FAssetEditorPanels override;
		auto Tick(float DeltaSeconds) -> void override;

	private:
		std::shared_ptr<MWrappedLabel> Description;
		FObjectKey Target;
		uint64 Schema = 0, Defaults = 0;
	};
}
