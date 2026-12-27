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

	auto MakeRenderFixture() -> std::shared_ptr<Durin::FUniformExpressionSet>
	{
		using namespace Durin;
		const std::array Parameters{
			FMaterialCompilerParameterDeclaration{FGuid{1,0,0,1}, EMaterialParameterType::Vector},
			FMaterialCompilerParameterDeclaration{FGuid{2,0,0,1}, EMaterialParameterType::Scalar}};
		return std::make_shared<FUniformExpressionSet>(Testing::CompileDirectUniforms(Parameters).value());
	}

	auto ReadFloat(Durin::FByteView Bytes, uint32 Offset) -> float
	{
		float Value = 0.0f;
		std::memcpy(&Value, Bytes.data() + Offset, sizeof(Value));
		return Value;
	}

}
