#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/Guid.h"
#include "Misc/MountPaths.h"

namespace Durin::MaterialEditor
{
	inline auto CreateWorkingPackage(const DPackage& SourcePackage, std::string_view Directory)
		-> std::expected<TStrongObjectPtr<DPackage>, std::string>
	{
		const auto Mount = FMountPaths::FindMountForVirtualPath(SourcePackage.GetPackagePath());
		if (!Mount) return std::unexpected(ToString(Mount.error()));
		FPackagePath Path;
		if (const auto Result = FPackagePath::TryCreateWithDiagnostic(std::format("{}{}/{}",
			Mount->Mount->VirtualRoot, Directory, FGuid::NewGuid().ToString()), Path); !Result)
			return std::unexpected(ToString(Result.error()));
		TStrongObjectPtr<DPackage> Package(NewObject<DPackage>(nullptr, FName(Path.GetView()), EObjectFlags::Transient));
		Package->InitializeAssetPackage(Path);
		return Package;
	}
}
