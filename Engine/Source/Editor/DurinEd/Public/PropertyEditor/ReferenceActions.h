#pragma once

#include "DObject/AssetPath.h"

namespace Durin { class AActor; }

namespace Durin::PropertyEditor
{
	struct FReferenceAssetFilter
	{
		bool bExactClass = false;
		std::string PathPrefix;
	};

	struct FReferenceActions
	{
		std::function<std::vector<FTopLevelAssetPath>()> SelectedAssets;
		std::function<AActor*()> SelectedActor;
		std::function<bool(std::string_view)> RevealAsset;
		std::function<void(AActor*)> FocusActor;
		std::function<bool(const std::string&)> Copy;
		std::function<std::optional<std::string>()> Paste;
		std::function<void()> LockDetails;
	};

	enum class EReferenceAction { UseSelected, Browse, Copy, Paste, Lock };
}
