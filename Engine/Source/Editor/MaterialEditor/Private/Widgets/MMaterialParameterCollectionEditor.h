#pragma once

#include "Toolkits/DetailsAssetToolkit.h"

namespace Durin::MaterialEditor
{
	class MMaterialParameterCollectionEditor final : public FDetailsAssetToolkit
	{
	public:
		auto GetToolkitId() const -> const FAssetEditorToolkitId& override;
		auto OnOpenAsset(DObject& Object) -> bool override;
		auto DescribeAsset(DObject& Asset) -> std::string override;
	};
}
