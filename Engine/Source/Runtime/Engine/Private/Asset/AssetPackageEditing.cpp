#include "Materials/MaterialFunctionInterface.h"
#include "DObject/Object.h"
#include "DObject/Class.h"
#include "Asset/PackageEditing.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetRegistry/Catalog.h"
#include "AssetLiveLoadGuard.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/PackageLinker.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto PublishAssetRenamed(DObject& Asset, const FSoftObjectPath& OldPath) -> void
	{
		FAssetData Data;
		if (!FTopLevelAssetPath::TryCreate(Asset.GetObjectPath(), Data.AssetPath)) return;
		Data.AssetClassName = Asset.GetClass()->GetQualifiedName().ToString();
		Data.PrimaryAssetId = Asset.GetPrimaryAssetId();
		Data.AssetBundleData = Asset.GetAssetBundleData();
		Asset.GetAssetRegistryTags(FAssetRegistryTagsContext(Data.TagsAndValues));
		OnAssetRenamed().Broadcast(Data, OldPath);
		if (auto* Function = Cast<DMaterialFunctionInterface>(&Asset)) NotifyMaterialFunctionChanged(*Function);
	}

	namespace
	{
		auto Error(UnifiedError::FErrorId Code, std::string Message) -> std::expected<void, UnifiedError::FError>
		{
			return std::unexpected(UnifiedError::FError{Code, std::move(Message)});
		}
	}

	auto CheckAssetPackageMutationAllowed() -> std::expected<void, UnifiedError::FError>
	{
		if (!AssetPrivate::FAssetLiveLoadGuard::Check())
			return std::unexpected(AssetPrivate::FAssetLiveLoadGuard::RejectionError("mutation"));
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto& Runtime = FAssetRuntimeState::Get();
		if (auto Admission = Runtime.CheckRequestAdmission(); !Admission)
			return Admission;
		if (Runtime.GetRuntimeConfiguration().IsCooked())
			return Error(UnifiedError::FErrorId{"AssetMutation", "ReadOnlyMode"}, "Cooked runtime package mode does not permit authored package mutation.");
		return {};
	}

	auto RewriteAssetPackageReferences(FByteView Bytes, FByteView BulkBytes,
		const FPackagePath& PackagePath, std::span<const FAssetPackageReferenceMapping> Mappings,
		uint64 ExpectedRewriteCount, FByteBuffer& OutBytes) -> std::expected<void, UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		if (auto Read = AssetPrivate::TaggedPackage::ReadLinker({Bytes, BulkBytes, PackagePath}, Linker); !Read)
			return Read;
		if (auto Result = AssetPrivate::TaggedPackage::RewriteReferences(Linker, Mappings, ExpectedRewriteCount); !Result)
			return Result;
		FByteBuffer Main, Bulk;
		if (auto Result = ObjectPackage::WritePackage(Linker, Main, Bulk); !Result)
			return std::unexpected(ObjectPackage::ToError(Result));
		if (!std::ranges::equal(Bulk, BulkBytes))
			return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile,
				"Reference rewrite unexpectedly changed the package bulk closure."});
		OutBytes = std::move(Main);
		return {};
	}

}
