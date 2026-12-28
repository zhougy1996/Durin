#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/DObjectGlobals.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialParameterCollection.h"
#include "SceneView.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	struct FCollectionRenderMaterial
	{
		FGuid ColorId = FGuid::NewGuid();
		FGuid MaskId = FGuid::NewGuid();
		TStrongObjectPtr<DMaterialParameterCollection> Collection{NewObject<DMaterialParameterCollection>()};
		TStrongObjectPtr<DMaterial> Material{NewObject<DMaterial>()};

		void Initialize(FVector4 DefaultColor = FVector4(1, 0, 0, 0))
		{
			const std::array Declarations{
				FMaterialParameterCollectionDeclaration{.Id = ColorId, .Name = FName("Color"),
					.Type = EMaterialParameterType::Vector, .DefaultValue = DefaultColor},
				FMaterialParameterCollectionDeclaration{.Id = MaskId, .Name = FName("Mask"),
					.Type = EMaterialParameterType::Scalar, .DefaultValue = FVector4(1, 0, 0, 0)}};
			ASSERT_TRUE(Collection->SetDeclarations(Declarations));

			auto Parameter = [&](FGuid Id) {
				auto* Expression = NewObject<DMaterialExpressionCollectionParameter>();
				Expression->Id = FGuid::NewGuid();
				Expression->Collection = Collection.Get();
				Expression->ParameterId = Id;
				return Expression;
			};
			const std::array<DMaterialExpression*, 2> Expressions{Parameter(ColorId), Parameter(MaskId)};
			FMaterialRootInputs Outputs;
			Outputs.Get(EMaterialProperty::MP_BaseColor) = {Expressions[0]};
			Outputs.Get(EMaterialProperty::MP_OpacityMask) = {Expressions[1]};
			FMaterialStaticProperties Properties;
			Properties.BlendMode = EMaterialBlendMode::Masked;
			Properties.OpacityMaskThreshold = 0.5f;
			Properties.bTwoSided = true;
			ASSERT_TRUE(Material->SetStaticProperties(Properties));
			ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
			FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
			ASSERT_EQ(Material->GetMaterialResourceStatus().State, EMaterialResourceState::Ready);
		}
	};

	inline auto CollectionView() -> FSceneViewInitOptions
	{
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192;
		View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		return View;
	}
}
