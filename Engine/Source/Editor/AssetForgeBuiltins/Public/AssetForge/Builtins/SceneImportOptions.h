#pragma once
#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "AssetForge/Builtins/AssetImport.h"
#include "AssetForgeBuiltinsAPI.h"
#include "SceneImportOptions.gen.h"
namespace Durin::AssetForge::Builtins
{
	// Typed scene inputs. A configured task retains its frozen preparation independently of the preview.
	DCLASS()
	class DSceneImportOptions : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DSceneImportOptions(const FObjectInitializer& Initializer) : Super(Initializer) {}
		FStaticMeshImportSettings MeshSettings = FStaticMeshImportSettings::MakeYUpNegativeZForward();
		FAssetImportOptions Assets;
		FSceneMaterialImportOptions Materials;
		auto GetExecution() const -> std::shared_ptr<FSceneImportStatus> { return Execution; }
	private:
		friend class FSceneImportPreview;
		friend struct FSceneImportState;
		std::shared_ptr<const FPreparedSceneImport> Prepared;
		std::shared_ptr<FSceneImportStatus> Execution;
	};
}
