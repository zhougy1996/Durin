#pragma once

#include "CoreMinimal.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "MaterialUniformTestSupport.h"
#include "DObject/Package.h"

#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "MaterialTestSupport.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "Materials/MaterialTypes.h"
#include "Modules/ModuleManager.h"
#include "NativeTestSupport.h"


namespace
{
	auto MakeExpandedMaterial(const char* Name) -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Material)) return nullptr;
		if (!FinishMaterialCompileForTest(*Material)) return nullptr;
		return Material;
	}

	auto MakeRenderFixture() -> Durin::FUniformProgram
	{
		using namespace Durin;
		FUniformExpressionData Data;
		Data.NumericParameters = {{FGuid{1,0,0,1}, EMaterialParameterType::Vector},
			{FGuid{2,0,0,1}, EMaterialParameterType::Scalar}};
		Data.Preshader.OutputWidths = {4};
		Data.Preshader.Loads = {{0, 0, 0, 3}, {1, 3, 0, 1}};
		return FUniformExpressionBuilder(Data).Finalize().value();
	}

	auto ReadFloat(Durin::FByteView Bytes, uint32 Offset) -> float
	{
		float Value = 0.0f;
		std::memcpy(&Value, Bytes.data() + Offset, sizeof(Value));
		return Value;
	}

}
