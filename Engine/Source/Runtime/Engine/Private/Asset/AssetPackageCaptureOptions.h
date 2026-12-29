#pragma once

#include "Asset/PackageSerialization.h"
#include "DObject/PackageCapture.h"

namespace Durin::AssetPrivate
{
	auto MakeAssetCaptureOptions(const FAssetPackageSerializationOptions& Options) -> FPackageCaptureOptions;
}
