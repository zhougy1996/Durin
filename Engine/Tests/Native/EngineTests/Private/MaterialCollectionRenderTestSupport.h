#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/DObjectGlobals.h"
#include "GeometrySubmissionTestSupport.h"
#include "LightSceneTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialRenderProxy.h"
#include "RenderingThread.h"
#include "SceneTestAccess.h"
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
		FMaterialParameterCollectionLayout Layout;

		void Initialize(FVector4 DefaultColor = FVector4(1, 0, 0, 0))
		{
			const std::array Declarations{
				FMaterialParameterCollectionDeclaration{.Id = ColorId, .Name = FName("Color"),
					.Type = EMaterialParameterType::Vector, .DefaultValue = DefaultColor},
				FMaterialParameterCollectionDeclaration{.Id = MaskId, .Name = FName("Mask"),
					.Type = EMaterialParameterType::Scalar, .DefaultValue = FVector4(1, 0, 0, 0)}};
			ASSERT_TRUE(Collection->SetDeclarations(Declarations));
			auto Built = Collection->BuildLayout();
			ASSERT_TRUE(Built);
			Layout = std::move(*Built);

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
			ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		}

		auto MakeSnapshot(FVector4f Color, float Mask = 1.0f) const
		{
			auto Snapshot = std::make_shared<FMaterialParameterCollectionSnapshot>();
			Snapshot->Layout = Layout;
			Snapshot->Payload = Layout.DefaultPayload;
			auto Write = [&](FGuid Id, const FVector4f& Value) {
				const auto& Fields = Layout.UniformLayout.Fields;
				const auto Field = std::ranges::find(Fields, Id, &FMaterialRenderField::ParameterId);
				ASSERT_NE(Field, Fields.end());
				ASSERT_LE(Field->Size, sizeof(Value));
				ASSERT_LE(size_t(Field->Offset) + Field->Size, Snapshot->Payload.size());
				std::memcpy(Snapshot->Payload.data() + Field->Offset, &Value, Field->Size);
			};
			Write(ColorId, Color);
			Write(MaskId, FVector4f(Mask, 0, 0, 0));
			return Snapshot;
		}
	};

	inline void AddCollectionGeometry(FScene& Scene, const FProceduralGeometry& Geometry,
		const FMaterialRenderProxyRef& Material)
	{
		auto Proxy = std::make_unique<FProceduralProxy>();
		Proxy->Geometry = Geometry;
		Proxy->Materials = {Material, Material};
		ASSERT_TRUE(Proxy->PublishGeometry());
		FMatrix Transform(1.0);
		Transform[0][0] = Transform[1][1] = Transform[2][2] = 0.8;
		Transform[3][0] = 0.05;
		FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(901), std::move(Proxy), Transform);
	}

	inline void AddCollectionLight(FScene& Scene)
	{
		FDirectionalLightSceneData Light;
		Light.Intensity = 3.0f;
		ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(Scene, FLightComponentId(901), Light), nullptr);
	}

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
