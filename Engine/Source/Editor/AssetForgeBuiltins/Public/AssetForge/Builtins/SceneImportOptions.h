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
		// Direct file imports read these inputs. Configured previews capture both in Prepared.
		FStaticMeshImportSettings MeshSettings = FStaticMeshImportSettings::MakeYUpNegativeZForward();
		FAssetImportOptions Assets;
		FSceneMaterialImportOptions Materials;
	private:
		friend class FSceneImportPreview;
		friend struct FSceneImportState;
		std::shared_ptr<const FPreparedSceneImport> Prepared;
	};
}
