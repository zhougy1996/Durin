#pragma once

#include "CoreMinimal.h"
#include "Asset/Cook.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageFilePath.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Only fixtures may synthesize plans for prebuilt files and negative store tests.
	struct FCookPlanFixture
	{
		static auto Make(const FPackagePath& Path, FCookCapturedPackage Capture,
			EPackageExtension Extension = EPackageExtension::Asset) -> FCookSavePlan
		{
			FCookSavePlan Plan;
			Plan.PackagePath = Path;
			Plan.TargetPlatform = ECookTargetPlatform::Win64;
			Plan.TargetProfile = ECookTargetProfile::Game;
			Plan.Extension = Extension;
			Plan.PackageDigest = FXxHash128::HashBuffer(Capture.PackageBytes);
			Plan.SegmentDigest = FXxHash128::HashBuffer(Capture.BulkBytes);
			Plan.Source = std::move(Capture);
			return Plan;
		}

		static auto Refer(FCookSavePlan& Plan, FByteBuffer Header = {}, bool CorruptDigest = false) -> void
		{
			Plan.Source = FCookPublishedReference{Plan.GetPackageFileSize(), Plan.GetSegmentFileSize(), std::move(Header)};
			if (CorruptDigest) Plan.PackageDigest.HashLow ^= 1;
		}
	};

	inline auto PublishCookFixture(FCookContext& Context, const std::filesystem::path& Root) -> ::testing::AssertionResult
	{
		std::vector<FCookSavePlan> Plans;
		if (auto Result = Context.TakeSavePlans(Plans); !Result)
			return ::testing::AssertionFailure() << FormatCookPlanError(Result.Error);
		for (const auto& Plan : Plans)
			if (!std::get<FCookCapturedPackage>(Plan.GetSource()).MaterialShaderCode.empty())
				return ::testing::AssertionFailure() << "Use FCookCoordinator for material shader libraries";
		auto Index = BuildCookedRegistryIndex(Plans);
		if (!Index) return ::testing::AssertionFailure() << Index.error();
		FCookState State{Context.GetTargetPlatform(), Context.GetTargetProfile()};
		auto Store = CreateLocalLooseCookOutputStore(Root, State.TargetPlatform, State.TargetProfile);
		FCookRunResult Run;
		auto Published = Store->Publish(Plans, std::span(&*Index, 1), State, Run);
		if (!Published) return ::testing::AssertionFailure() << FormatCookPublishError(Published);
		return ::testing::AssertionSuccess();
	}

	// Bind prebuilt DAST fixtures without constructing reflected objects or recooking them.
	inline auto WriteCookFixtureManifest(const std::filesystem::path& Root,
		std::initializer_list<std::string_view> Packages = {},
		FCookManifest Manifest = {ECookTargetPlatform::Win64, ECookTargetProfile::Game}) -> ::testing::AssertionResult
	{
		std::vector<FCookSavePlan> Plans;
		for (const auto Relative : Packages)
		{
			const auto File = std::filesystem::path("Content") / Relative;
			FPackagePath Path;
			const auto Name = "/" + std::filesystem::path(Relative).replace_extension().generic_string();
			if (!FPackagePath::TryCreate(Name, Path) && !FPackagePath::TryCreateProjectContent(Name, Path))
				return ::testing::AssertionFailure() << File;
			auto Main = FFileHelper::LoadFileToArray(Root / File);
			if (!Main) return ::testing::AssertionFailure() << File;
			FCookCapturedPackage Capture{.PackageBytes = std::move(*Main)};
			const auto Companion = PackageFiles::Bulk(File);
			if (std::filesystem::exists(Root / Companion))
			{
				auto Bulk = FFileHelper::LoadFileToArray(Root / Companion);
				if (!Bulk) return ::testing::AssertionFailure() << Companion;
				Capture.BulkBytes = std::move(*Bulk);
			}
			const auto& Plan = Plans.emplace_back(FCookPlanFixture::Make(Path, std::move(Capture),
				PackageFiles::ParseExtension(File.extension().generic_string())));
			Manifest.Entries.push_back({ECookManifestEntryKind::CookedPackage,
				File.generic_string(), Plan.GetPackageFileSize(), Plan.GetPackageDigest().HashLow, Plan.GetPackageDigest().HashHigh});
			if (Plan.GetSegmentFileSize())
				Manifest.Entries.push_back({ECookManifestEntryKind::PackageBulk,
					Companion.generic_string(), Plan.GetSegmentFileSize(), Plan.GetSegmentDigest().HashLow, Plan.GetSegmentDigest().HashHigh});
		}
		const auto Index = BuildCookedRegistryIndex(Plans);
		if (!Index) return ::testing::AssertionFailure() << Index.error();
		Manifest.Entries.push_back({Index->Kind, Index->RelativePath,
			Index->Bytes.size(), Index->Digest.HashLow, Index->Digest.HashHigh});
		std::filesystem::create_directories(Root);
		FByteBuffer Bytes;
		if (!EncodeCookManifest(Manifest, Bytes) || !FFileHelper::SaveArrayToFile(Index->Bytes, Root / Index->RelativePath)
			|| !FFileHelper::SaveArrayToFile(Bytes, Root / "CookManifest.bin"))
			return ::testing::AssertionFailure() << Root;
		return ::testing::AssertionSuccess();
	}
}
