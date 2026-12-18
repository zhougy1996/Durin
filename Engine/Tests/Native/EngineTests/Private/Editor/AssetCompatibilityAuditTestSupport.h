#pragma once

#include "NativeTaskEnvironment.h"
#include "CoreMinimal.h"
#include "Tasks/TaskScheduler.h"

#include "AssetCompatibilityAudit.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "Threading/ThreadEvent.h"

#include "NativeTestSupport.h"

#include <gtest/gtest.h>


namespace
{
	auto MakePath(std::string_view Value) -> Durin::FPackagePath
	{
		Durin::FPackagePath Path;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(Value, Path));
		return Path;
	}

	auto MakeData(std::string_view Path, uintmax_t Size = 10, int64 Ticks = 20)
		-> Durin::FPackageData
	{
		Durin::FPackagePath AssetPath = MakePath(Path);
		return {
			.PackagePath = AssetPath,
			.PhysicalPath = std::format("C:/fixtures/{}.dasset", AssetPath.GetPackageName()),
			.FileSize = Size,
			.LastWriteTimeTicks = Ticks,
		};
	}

	auto MakeCompletedRecord(const Durin::FAssetPackageCompatibilityProbeInput& Input)
		-> Durin::FAssetPackageCompatibilityProbeResult
	{
		return {
			.Status = Durin::EAssetCompatibilityProbeStatus::Completed,
			.Record = Durin::FAssetPackageCompatibilityRecord{
				.PackagePath = Input.PackagePath,
				.PhysicalPath = Input.PhysicalPath,
				.Fingerprint = {
					.FileSize = Input.ExpectedFileSize,
					.LastWriteTimeTicks = Input.ExpectedLastWriteTimeTicks,
				},
				.Inspection = Durin::EAssetCompatibilityInspection::Ready,
				.Compatibility = Durin::EAssetPackageCompatibility::Compatible,
			},
		};
	}

	template<typename TPredicate>
	auto WaitUntil(TPredicate&& Predicate) -> bool
	{
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (std::chrono::steady_clock::now() < Deadline)
		{
			Durin::ProcessThreadUntilIdle();
			if (Predicate()) return true;
			std::this_thread::yield();
		}
		return Predicate();
	}

	template<class Base>
	class TAssetCompatibilityAuditFixture : public Base
	{
	protected:
		void SetUp() override
		{
			Root = Durin::Testing::GetTestWorkDirectory() / "AssetCompatibilityAudit";
			std::filesystem::create_directories(Root);
			const std::array Definitions{
				Durin::FMountPoint{
					.VirtualRoot = "/AuditTests/",
					.Owner = Durin::EMountOwner::ActiveProject,
					.Root = Root,
					.bAutoScan = true}};
			Mounts = std::make_unique<Durin::Testing::FScopedMountRegistryFixture>(Definitions);
			ASSERT_TRUE(Mounts->IsValid()) << Mounts->GetError();

			// Mount changes can queue asset registry updates. Drain them before any audit
			// starts so queue depth identifies the pending terminal publication.
			Durin::ProcessThreadUntilIdle();
			ASSERT_EQ(0u, Durin::GetGameThreadTaskQueueDiagnostics().QueueDepth);
		}

		std::filesystem::path Root;
		std::unique_ptr<Durin::Testing::FScopedMountRegistryFixture> Mounts;
	};

	using FAssetCompatibilityAuditFixture = TAssetCompatibilityAuditFixture<Durin::Testing::TTaskTest<2, true>>;
}
