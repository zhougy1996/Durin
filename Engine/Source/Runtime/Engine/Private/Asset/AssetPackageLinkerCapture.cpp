#include "AssetPackageLinker.h"

#include "Asset/Redirector.h"
#include "DObject/Package.h"
#include "DObject/PackagePersistence.h"

namespace Durin::AssetPrivate
{
 auto CaptureRedirectDestinations(DPackage* Package, FPackageCaptureOptions& Capture)
  -> std::expected<void, FPackageCaptureError>
 {
  if (Package) for (DObject* Asset : Package->GetTopLevelAssets())
   if (auto* Redirector = Cast<DAssetRedirector>(Asset))
   {
    DObject* Destination = Redirector->GetDestinationObject();
    FSoftObjectPath Path;
    if (!Destination || Destination == Asset || !Destination->GetPackage()
     || !FSoftObjectPath::TryCreate(Destination->GetObjectPath(), Path))
     return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::AssetIdentity, .Message = "Redirector destination is invalid."});
    Capture.RedirectDestinations.emplace(Asset, std::move(Path));
   }
  return {};
 }

 auto CaptureLivePackageLinker(DPackage* Package,
  const FAssetPackageCaptureOptions& Options, ObjectPackage::FLinkerTables& OutLinker) -> std::expected<void, FPackageCaptureError>
 {
  FSavePackageContext SaveContext;
  SaveContext.Options.Mode = Options.Serialization.Mode;
  auto& Capture = SaveContext.Options.Capture;
  Capture.bCooking = Options.CookTarget.has_value();
  Capture.TargetPlatform = Options.TargetPlatform;
  Capture.bRetainEditorOnlyData = Options.Serialization.bRetainEditorOnlyData;
  if (Options.CookTarget) Capture.Target = *Options.CookTarget;
  Capture.SaveOverrides = Options.Serialization.SaveOverrides;
  Capture.PropertyFilter = Options.Serialization.PropertyFilter;
  Capture.ExternalPackageRoots = Options.Serialization.ExternalPackageRoots;
  if (auto Result = CaptureRedirectDestinations(Package, Capture); !Result) return Result;
  return SaveContext.Capture(Package, OutLinker);
 }
}
