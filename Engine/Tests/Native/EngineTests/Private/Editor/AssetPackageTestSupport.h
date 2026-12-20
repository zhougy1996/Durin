#pragma once
#include "CoreMinimal.h"
#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "NativeDObjectTestSupport.h"
#include "Texture/Texture2D.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Release retained exports before reusing a virtual root with another test directory.
	inline auto ResetMountedAssetRuntime(std::string_view VirtualRoot) -> void
	{
		ShutdownAssetRuntime();
		for (auto* Package : GetLiveAssetPackages())
			if (Package->GetPackagePath().starts_with(VirtualRoot))
				for (auto* Asset : Package->GetTopLevelAssets()) Asset->ClearFlags(EObjectFlags::Standalone);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(InitializeAssetRuntime());
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	}

	inline auto SaveTextureWithExternalBulk(const FPackagePath& Path) -> testing::AssertionResult
	{
		DTexture2D* Texture = nullptr;
		if (!CreatePackageLeafAssetForTesting(Path, Texture))
			return testing::AssertionFailure() << "Could not create texture " << Path.ToString();
		auto Pixels = Image::FImage::TryCreate({.Width = 512, .Height = 512,
			.Format = Image::ERawImageFormat::RGBA8, .GammaSpace = Image::EImageGammaSpace::SRGB},
			FByteBuffer(512 * 512 * 4, std::byte{71}));
		FTextureSource Source;
		if (!Pixels || !Source.Init2D(Pixels->GetView(), 4, 0, ETextureSourceCompression::Raw))
			return testing::AssertionFailure() << "Could not initialize the texture source";
		Texture->SetSource(Source);
		if (!SavePackage(Texture->GetPackage()))
			return testing::AssertionFailure() << "Could not save " << Path.ToString();
		const auto Data = FindPackageExact(Path);
		if (!Data || Data->BulkSegmentExtent == 0)
			return testing::AssertionFailure() << "Texture was saved without an external bulk segment";
		return testing::AssertionSuccess();
	}
}
