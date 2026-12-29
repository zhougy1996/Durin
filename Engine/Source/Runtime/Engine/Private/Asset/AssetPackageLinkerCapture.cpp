#include "AssetPackageCaptureOptions.h"
#include "Asset/Redirector.h"
#include "DObject/Package.h"

namespace Durin::AssetPrivate
{
	auto MakeAssetCaptureOptions(const FAssetPackageSerializationOptions& Options) -> FPackageCaptureOptions
	{
		FPackageCaptureOptions Capture;
		Capture.bRetainEditorOnlyData = Options.bRetainEditorOnlyData;
		Capture.SaveOverrides = Options.SaveOverrides;
		Capture.PropertyFilter = Options.PropertyFilter;
		Capture.ExternalPackageRoots = Options.ExternalPackageRoots;
		Capture.ResolveRedirect = [](DObject* Asset) -> std::expected<FSoftObjectPath, FPackageCaptureError> {
			auto* Redirector = Cast<DAssetRedirector>(Asset);
			if (!Redirector) return FSoftObjectPath{};
			auto* Destination = Redirector->GetDestinationObject();
			FSoftObjectPath Path;
			if (!Destination || Destination == Asset || !Destination->GetPackage()
				|| !FSoftObjectPath::TryCreate(Destination->GetObjectPath(), Path))
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::AssetIdentity,
					.Message = "Redirector destination is invalid."});
			return Path;
		};
		return Capture;
	}
}
