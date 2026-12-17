#include "NativeTestEnvironments.h"
#include "NativeTestSupport.h"
#include "NativeObjectEnvironment.h"
#include "Modules/ModuleManager.h"
#include <gtest/gtest.h>
#include "Texture/Texture2D.h"
#include "Materials/MaterialExpressionFunctionCall.h"

#include "DObject/DObjectGlobals.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MeshMaterialSlot.h"
#include "Physics/BodySetup.h"
#include "StaticMesh/StaticMesh.h"
#include "Texture/TextureCube.h"
#include "Texture/VolumeTexture.h"

namespace Durin::Testing
{
	static FDisableAutomaticDDC DisableAutomaticDDC;
	static TTestEnvironments<FObjectEnvironment> Environments;
}

namespace
{
	using namespace Durin;

	template<class T>
	concept CanSetParent = requires(T& Instance, DMaterialInterface* Parent) { Instance.SetParentEditorOnly(Parent); };

	template<class T>
	concept CanSetParentAndOverrides = requires(T& Instance, DMaterialInterface* Parent, const FMaterialPropertyOverrides& Overrides)
	{
		Instance.SetParentAndPropertyOverrides(Parent, Overrides);
	};

	static_assert(!CanSetParent<DMaterialInstance> && !CanSetParentAndOverrides<DMaterialInstance>);
	static_assert(!CanSetParent<DMaterialInstanceDynamic> && !CanSetParentAndOverrides<DMaterialInstanceDynamic>);
	static_assert(CanSetParent<DMaterialInstanceConstant> == bool(DURIN_WITH_EDITOR));
	static_assert(CanSetParentAndOverrides<DMaterialInstanceConstant> == bool(DURIN_WITH_EDITOR));

	template<class T>
	constexpr bool HasExpectedStaticSwitchAPI()
	{
		constexpr bool WithEditorData = bool(DURIN_WITH_EDITORONLY_DATA);
		return requires(const T& Instance) { Instance.GetStaticBoolOverrides(); }
			&& (requires(T& Instance, FMaterialParameterInfo Info) { Instance.SetStaticBoolOverrideByInfo(Info, true); } == WithEditorData)
			&& (requires(T& Instance, FMaterialParameterInfo Info) { Instance.ClearStaticBoolOverrideByInfo(Info); } == WithEditorData)
			&& (requires(T& Instance, FGuid Id) { Instance.ClearOrphanedStaticBoolOverride(Id); } == WithEditorData);
	}

	static_assert(HasExpectedStaticSwitchAPI<DMaterialInstance>());

	template<class T>
	concept CanSetPropertyOverrides = requires(T& Instance, const FMaterialPropertyOverrides& Overrides) { Instance.SetPropertyOverrides(Overrides); };

	static_assert(CanSetPropertyOverrides<DMaterialInstance> == bool(DURIN_WITH_EDITOR));
	static_assert(requires(const DMaterialInstance& Instance) { Instance.GetPropertyOverrides(); });

	auto ExpectEditorFields(DStructBase* Type, std::initializer_list<const char*> Names) -> void
	{
		ASSERT_NE(Type, nullptr);
		for (const auto* Name : Names)
		{
			const auto* Property = Type->FindPropertyByName(Name);
#if DURIN_WITH_EDITORONLY_DATA
			ASSERT_NE(Property, nullptr) << Name;
			EXPECT_TRUE(Property->HasAnyPropertyFlags(EPropertyFlags::EditorOnly)) << Name;
#else
			EXPECT_EQ(Property, nullptr) << Name;
#endif
		}
	}
}

TEST(FAssetEditorDataTests, ReflectionDoesNotStartDerivedDataCache)
{
	EXPECT_FALSE(Durin::FModuleManager::Get().IsModuleLoaded("DerivedDataCache"));
}

TEST(FAssetEditorDataTests, VariantReflectionMatchesNativeAssetLayout)
{
	ExpectEditorFields(DTexture::StaticClass(), {"Source", "AssetImportData"});
	ExpectEditorFields(DTexture2D::StaticClass(), {"MaxResolution", "CompressionQuality", "AlphaMipMode", "AlphaCoverageThreshold"});
	ExpectEditorFields(DTextureCube::StaticClass(), {"SourceLayout", "PanoramaFaceDimension", "PanoramaExposureEV",
		"Output", "OriginalSourceWidth", "OriginalSourceHeight"});
	ExpectEditorFields(DVolumeTexture::StaticClass(), {"BuildSettings"});
	ExpectEditorFields(DStaticMesh::StaticClass(), {"Source", "AssetImportData"});
	ExpectEditorFields(DMaterialInterface::StaticClass(), {"AssetImportData", "EditorOnlyData"});
	EXPECT_EQ(DMaterial::StaticClass()->FindPropertyByName("EditorOnlyData", Durin::EPropertyScope::DeclaredOnly), nullptr);
	EXPECT_EQ(DMaterialInstance::StaticClass()->FindPropertyByName("EditorOnlyData", Durin::EPropertyScope::DeclaredOnly), nullptr);
	ExpectEditorFields(DMaterial::StaticClass(), {"EditorX", "bUseMaterialAttributes"});
	ExpectEditorFields(DMaterialEditorOnlyData::StaticClass(), {"ExpressionCollection", "BaseColor", "MaterialAttributes"});
	EXPECT_TRUE(DMaterialInterface::StaticClass()->HasAnyClassFlags(EClassFlags::Abstract));
	EXPECT_EQ(DMaterialEditorOnlyData::StaticClass()->GetSuperClass(), DMaterialInterfaceEditorOnlyData::StaticClass());
	EXPECT_EQ(DMaterialInstanceEditorOnlyData::StaticClass()->GetSuperClass(), DMaterialInterfaceEditorOnlyData::StaticClass());
	ExpectEditorFields(DMaterialFunctionInterface::StaticClass(), {"EditorOnlyData"});
	EXPECT_EQ(DMaterialFunctionEditorOnlyData::StaticClass()->GetSuperClass(), DMaterialFunctionInterfaceEditorOnlyData::StaticClass());
	ExpectEditorFields(DMaterialFunctionEditorOnlyData::StaticClass(), {"ExpressionCollection"});
	ExpectEditorFields(DMaterialExpression::StaticClass(), {"EditorLayout"});
	ExpectEditorFields(DMaterialExpressionFunctionCall::StaticClass(), {"Function"});
	ExpectEditorFields(FMeshMaterialSlotDefinition::StaticStruct(), {"SourceName", "SourceMaterialIndex"});
	ExpectEditorFields(DBodySetup::StaticClass(), {"CollisionBuildRevision"});
	EXPECT_NE(DStaticMesh::StaticClass()->FindPropertyByName("MaterialSlots"), nullptr);
	EXPECT_NE(DTexture2D::StaticClass()->FindPropertyByName("Usage"), nullptr);
	EXPECT_NE(FMeshMaterialSlotDefinition::StaticStruct()->FindPropertyByName("Name"), nullptr);
}
