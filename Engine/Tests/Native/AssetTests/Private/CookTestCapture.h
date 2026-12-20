#pragma once

#include "../../../../Source/Runtime/Engine/Private/Asset/CookedPreparation.h"
#include "DObject/PackageFormat.h"

namespace Durin::Testing
{
	// Preparation tests inspect uncanonicalized writer output and scheduling metrics.
	inline auto EncodeCookFixture(DPackage* Package, FByteBuffer& Bytes, FByteBuffer& Bulk,
		const FCookPackagePreparationOptions& Options, FCookPackagePreparationReport* Report = nullptr,
		const FAssetPackageSerializationOptions& Serialization = {}) -> FObjectCookResult
	{
		FCookPackagePreparationReport Local;
		ObjectPackage::FLinkerTables Linker;
		if (auto Result = AssetPrivate::CaptureCookedLinker(Package, Linker, Options,
			Report ? *Report : Local, Serialization); !Result) return Result;
		FByteBuffer Main, Segment;
		if (auto Write = ObjectPackage::WritePackage(Linker, Main, Segment); !Write)
			return {EObjectCookError::Preparation, ObjectPackage::FormatPackageError(Write)};
		Bytes = std::move(Main);
		Bulk = std::move(Segment);
		return {};
	}
}
