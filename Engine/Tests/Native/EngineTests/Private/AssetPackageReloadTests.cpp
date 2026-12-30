#include "Materials/MaterialShaderMap.h"
#include "NativeAssetBaseline.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshCompilation.h"
#include "Physics/BodySetup.h"
#include "Profiling/Profiling.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeRenderingThreadEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "DObject/DObjectArray.h"
#include "Tasks/TaskScheduler.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Misc/UnifiedError.h"
#include "Asset/Load.h"
#include "NativePackageUnloadTestSupport.h"
#include "CoreGlobals.h"
#include "NativeAssetBuildTestSupport.h"
#include "RenderingThread.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Materials/SurfaceFunctionTestSupport.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Actors/SkyLightActor.h"
#include "Components/SkyLightComponent.h"
#include "Asset/Asset.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/PackageSerialization.h"
#include "Asset/PackageReload.h"
#include "Components/VolumetricCloudComponent.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/Archive.h"
#include "DObject/ObjectGraphReplacement.h"
#include "Transactions/Transactor.h"
#include "Toolkits/AssetEditorSession.h"
#include "Asset/PackageRemoval.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialFunction.h"
#include "Asset/OfflinePreparation.h"
#include "Misc/MountPathTestSupport.h"
#include "Modules/ModuleManager.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilationTestSupport.h"
#include "Texture/VolumeTexture.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment> Environments;
}

namespace
{
	class FAssetPackageReloadTests : public Durin::Testing::TTaskTest<2>
	{
	protected:
		static auto SetUpTestSuite() -> void
		{
			Durin::Testing::LoadAssetBuildModulesForTests();
			ASSERT_NO_FATAL_FAILURE(TTaskTest::SetUpTestSuite());
			Durin::Testing::InitializeAssetSystemForTests();
			Durin::ShutdownAssetRuntime();
			Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
			ASSERT_TRUE(Durin::InitializeAssetRuntime(Durin::FAssetRuntimeConfiguration::Authored()));
			Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
			Durin::FModuleManager::Get().LoadModuleChecked("Renderer");
			Durin::InitializeAssetCompilingManager();
		}

		static auto TearDownTestSuite() -> void
		{
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
			{
				Durin::Testing::FScopedRenderingThread Queue;
				Durin::FModuleManager::Get().UnloadModule("Renderer", true);
			}
			Durin::ShutdownAssetCompilingManager();
			Durin::ShutdownAssetRuntime();
			Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
			TTaskTest::TearDownTestSuite();
		}

		auto SetUp() -> void override
		{
			const auto Root = Durin::Testing::CreateTestFixtureDirectory("AssetDiscard");
			Durin::Testing::RegisterMountPointForTests(
				"/AssetDiscardTests/", Root.generic_string() + "/");
			Cloud = Durin::TStrongObjectPtr<Durin::DVolumetricCloudComponent>(
				Durin::NewObject<Durin::DVolumetricCloudComponent>());
		}

		auto TearDown() -> void override
		{
			Cloud.Reset();
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		}

		template<typename T>
		auto VerifyDiscard(T* Texture) -> void
		{
			const auto Path = Texture->GetPackage()->GetPackagePathIdentity();
			const auto SavedIdentity = Texture->GetSource().GetIdentity();
			ASSERT_TRUE(Durin::SavePackage(Texture->GetPackage()));
			// Establish that the expected baseline really survives a fresh load.
			ASSERT_TRUE(Durin::UnloadPackage(Path));
			Texture = nullptr;
			{
				auto LoadedValue = Durin::LoadObject<T>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
				Texture = LoadedValue;
				ASSERT_TRUE(LoadedValue);
			}
			ASSERT_EQ(Texture->GetSource().GetIdentity(), SavedIdentity);
			if constexpr (std::is_same_v<T, Durin::DTexture2D>) Cloud->SetWeatherTexture(Texture);
			else Cloud->SetBaseDensityTexture(Texture);

			Durin::FAssetEditorSession Documents;
			const std::array Paths{Path};
			ASSERT_TRUE(Documents.Activate(Texture));
			std::string Error;
			ASSERT_TRUE(SetSource(*Texture, std::byte{91}, Error)) << Error;
			Texture->GetPackage()->MarkDirty();
			ASSERT_NE(Texture->GetSource().GetIdentity(), SavedIdentity);
			ASSERT_TRUE(Documents.Discard(Texture));

			T* Referenced = nullptr;
			if constexpr (std::is_same_v<T, Durin::DTexture2D>) Referenced = Cloud->GetWeatherTexture();
			else Referenced = Cloud->GetBaseDensityTexture();
			ASSERT_NE(Referenced, nullptr);
			EXPECT_FALSE(Referenced->GetPackage()->IsDirty());
			EXPECT_EQ(Referenced->GetSource().GetIdentity(), SavedIdentity);

			ASSERT_TRUE(Durin::SavePackage(Referenced->GetPackage()));
			Cloud->SetWeatherTexture(nullptr);
			Cloud->SetBaseDensityTexture(nullptr);
			EXPECT_TRUE(Durin::ValidatePackageRemovalReferences(Paths));
			ASSERT_TRUE(Durin::UnloadPackage(Path));
			Texture = nullptr;
			{
				auto LoadedValue = Durin::LoadObject<T>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
				Texture = LoadedValue;
				ASSERT_TRUE(LoadedValue);
			}
			EXPECT_EQ(Texture->GetSource().GetIdentity(), SavedIdentity);
			ASSERT_TRUE(Durin::UnloadPackage(Path));
		}

		static auto SetSource(Durin::DTexture2D& Texture, std::byte Value,
			std::string& Error) -> bool
		{
			Durin::Image::FImage Image;
			Durin::FTextureSource Source;
			auto ImageResult1 = Durin::Image::FImage::TryCreate({.Width = 2, .Height = 2,
				.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(16, Value));
			Error = ImageResult1 ? std::string{} : ImageResult1.error().ToString();
			if (!ImageResult1) return false;
			Image = std::move(*ImageResult1);
			if (!Source.Init2D(Image.GetView(), 4)) return false;
			Texture.SetSource(std::move(Source));
			return true;
		}

		static auto SetSource(Durin::DVolumeTexture& Texture, std::byte Value,
			std::string& Error) -> bool
		{
			Durin::FVolumeTextureSourceData Source{
				.Width = 2, .Height = 2, .Depth = 2,
				.Format = Durin::EVolumeTextureFormat::R8_UNORM};
			if (!Source.SetVoxelBytes(Durin::FByteBuffer(8, Value))) return false;
			auto PreparedSource = Durin::PrepareVolumeTextureSource(Source);
			if (!PreparedSource)
			{
				Error = "Volume source preparation failed; see log for details.";
				return false;
			}
			Texture.SetSource(std::move(*PreparedSource));
			return true;
		}

		Durin::Testing::FScopedMountRegistryFixture Mounts;
		Durin::TStrongObjectPtr<Durin::DVolumetricCloudComponent> Cloud;
	};
}

TEST_F(FAssetPackageReloadTests, AssetFamilyPostLoadCompletesSamePackageParentAndDefersResourceSubmission)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/FamilyPostLoad", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Base = NewObject<DMaterial>(Package, "Base", EObjectFlags::Public);
	auto* Child = NewObject<DMaterialInstanceConstant>(Package, "Instance", EObjectFlags::Public);
	ASSERT_TRUE(Child->SetParentEditorOnly(Base));
	ASSERT_TRUE(Base->SetStaticProperties({.bTwoSided = true}));
	auto* Texture = NewObject<DTexture2D>(Package, "Texture", EObjectFlags::Public);
	std::string SourceError;
	ASSERT_TRUE(SetSource(*Texture, std::byte{91}, SourceError)) << SourceError;
	auto* Mesh = NewObject<DStaticMesh>(Package, "Mesh", EObjectFlags::Public);
	FMeshDescription Geometry;
	Geometry.PolygonGroups.push_back({"Material", 0, "Material"});
	auto& Triangle = Geometry.Sections.emplace_back();
	Triangle.Name = "Triangle";
	Triangle.Positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
	Triangle.Indices = {0, 1, 2};
	FStaticMeshSource MeshSource;
	ASSERT_TRUE(MeshSource.Initialize(std::move(Geometry)));
	auto* Import = NewObject<DAssetImportData>(Mesh, "Import");
	const auto Imported = Mesh->SetImportedSource(std::move(MeshSource), {{.Name = "Material", .SourceName = "Material"}}, *Import);
	ASSERT_TRUE(Imported) << Imported.error();
	NewObject<DBodySetup>(Package, "IndependentBody", EObjectFlags::Public);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Testing::AwaitAssetBaselineCapture());
	for (int Pass = 1; Pass <= 2; ++Pass)
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Test.FamilyPostLoad");
		std::optional<UnifiedError::FError> Error;
		Package = LoadPackage(Path, &Error);
		ASSERT_NE(Package, nullptr) << Error->ToString();
		Base = Cast<DMaterial>(Package->FindTopLevelAsset("Base"));
		Child = Cast<DMaterialInstanceConstant>(Package->FindTopLevelAsset("Instance"));
		Texture = Cast<DTexture2D>(Package->FindTopLevelAsset("Texture"));
		Mesh = Cast<DStaticMesh>(Package->FindTopLevelAsset("Mesh"));
		ASSERT_TRUE(Base && Child && Texture && Mesh);
		EXPECT_EQ(Child->GetParent(), Base);
		EXPECT_TRUE(Base->GetStaticProperties().bTwoSided);
		EXPECT_NE(Cast<DBodySetup>(Package->FindTopLevelAsset("IndependentBody")), nullptr);
		const std::array<DObject*, 4> Assets{Base, Child, Texture, Mesh};
		FAssetCompilingManager::Get().FinishCompilationForObjects(Assets);
		EXPECT_NE(Texture->GetPlatformData(), nullptr);
		EXPECT_NE(Mesh->GetRenderData(), nullptr) << FormatStaticMeshCompilationDiagnostic(Mesh->GetCompilationDiagnostic());
		ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	}
}

TEST_F(FAssetPackageReloadTests, Texture2DDiscardRestoresSceneReferenceAndPreservesSavedContent)
{
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/AssetDiscardTests/Texture", Path));
	Durin::DTexture2D* Texture = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{17}, Error)) << Error;
	VerifyDiscard(Texture);
}

TEST_F(FAssetPackageReloadTests, VolumeDiscardRestoresSceneReferenceAndPreservesSavedContent)
{
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/AssetDiscardTests/Volume", Path));
	Durin::DVolumeTexture* Texture = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{17}, Error)) << Error;
	VerifyDiscard(Texture);
}

TEST_F(FAssetPackageReloadTests, MaterialDiscardRestoresBaseAndInstanceAuthoredState)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	const FName MaterialName = Material->GetFName();
	auto* Instance = NewObject<DMaterialInstanceConstant>(Material->GetPackage(), "Instance");
	ASSERT_NE(Instance, nullptr);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material));
	TStrongObjectPtr<DMaterialInstanceConstant> External(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(External->SetParentEditorOnly(Material));
	ASSERT_TRUE(Material->SetStaticProperties({.bTwoSided = true}));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(Instance->SetParentEditorOnly(nullptr));
	ASSERT_TRUE(Material->SetStaticProperties({.bTwoSided = false}));
	ASSERT_FALSE(Material->GetStaticProperties().bTwoSided);
	FAssetEditorSession Documents;
	std::string ReloadError;
	ASSERT_TRUE(Documents.Discard(Material, {},
		[&](std::string Message) { ReloadError = std::move(Message); })) << ReloadError;
	auto* Reloaded = Cast<DMaterial>(FindResidentPackage(Path)->FindTopLevelAsset(MaterialName));
	ASSERT_NE(Reloaded, nullptr);
	auto* ReloadedInstance = Cast<DMaterialInstance>(
		Reloaded->GetPackage()->FindTopLevelAsset("Instance"));
	ASSERT_NE(ReloadedInstance, nullptr);
	EXPECT_EQ(ReloadedInstance->GetParent(), Reloaded);
	EXPECT_EQ(External->GetParent(), Reloaded);
	EXPECT_TRUE(Reloaded->GetStaticProperties().bTwoSided);
	EXPECT_FALSE(Reloaded->GetPackage()->IsDirty());
	ASSERT_TRUE(External->SetParentEditorOnly(nullptr));
	MarkAsGarbage(External.Get());
	External.Reset();
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FAssetPackageReloadTests, FunctionReloadInvalidatesNestedCallersUntilExplicitCompile)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/Function", Path));
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Function));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	const auto Name = Function->GetFName();
	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	const FGuid InnerCall{61, 1, 1, 1}, RootCall{61, 1, 1, 2};
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Function, InnerCall));
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material.Get()));
	{
		TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
		Call->Id = RootCall;
		ASSERT_TRUE(Call->SetMaterialFunction(Wrapper.Get()));
		const std::array<DMaterialExpression*, 1> Expressions{Call.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Attributes = {Call.Get(), 0, Output.Id}; Outputs.bUseMaterialAttributes = true;
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	}
	ASSERT_TRUE(Material->CompileEdits()) << (Material->GetMaterialResourceDiagnostics().empty() ? "No diagnostic" : Material->GetMaterialResourceDiagnostics()[0].Message);
	const auto SavedFunctionState = Function->GetStateId();
	const auto SavedWrapperState = Wrapper->GetStateId();
	auto Input = Function->GetFunctionSignature().Inputs.front();
	Input.Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.15f;
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Function, Input));
	auto* Weight = NewObject<DMaterialExpressionScalarParameter>();
	Weight->Id = FGuid::NewGuid();
	Weight->Metadata = {.Id = FGuid::NewGuid(), .Name = "UnsavedWeight"};
	const auto& Body = Function->GetExpressionCollection().Expressions;
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 3>{Body[0].Get(), Body[1].Get(), Weight}));
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Wrapper->GetStateId(), SavedWrapperState);
	ASSERT_TRUE(Material->CompileEdits());
	const auto OldHandle = FObjectKey(Function);
	auto Operation = ReloadPackages({.Packages = {Function->GetPackage()}});
	const auto Result = Operation.Wait();
	ASSERT_TRUE(Result) << (Result.Diagnostics.empty() ? "" : FormatPackageReloadDiagnostic(Result.Diagnostics[0]));
	Function = Cast<DMaterialFunction>(FindResidentPackage(Path)->FindTopLevelAsset(Name));
	ASSERT_NE(Function, nullptr);
	EXPECT_NE(FObjectKey(Function), OldHandle);
	EXPECT_EQ(Function->GetStateId(), SavedFunctionState);
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
	EXPECT_EQ(Wrapper->GetStateId(), SavedWrapperState);
	EXPECT_TRUE(std::ranges::any_of(Wrapper->GetExpressionCollection().Expressions, [&](const auto& Expression) {
		const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get());
		return Call && Call->Id == InnerCall && Call->Function.Get() == Function;
	}));
	// Only the material owns compilation. The non-static instance observes its parent's shader map.
	const auto Pending = Material->GetMaterialResourceStatus();
	EXPECT_TRUE(Material->HasUnsubmittedEdits());
	EXPECT_FALSE(Pending.IsReady());
	EXPECT_FALSE(Material->HasScheduledEdits());
	EXPECT_FALSE(Material->GetGameThreadShaderMap());
	EXPECT_FALSE(Instance->GetGameThreadShaderMap());
	EXPECT_FALSE(Instance->HasUnsubmittedEdits());
	EXPECT_FALSE(Instance->HasScheduledEdits());

	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_TRUE(Material->GetMaterialResourceStatus().IsReady());
	EXPECT_FALSE(Material->HasUnsubmittedEdits());
	EXPECT_TRUE(Instance->GetMaterialResourceStatus().IsReady());
	EXPECT_FALSE(Instance->HasUnsubmittedEdits());
	const FObjectKey PreviousFunction(Function);
	auto Repeated = ReloadPackages({.Packages = {Function->GetPackage()}});
	ASSERT_TRUE(Repeated.Wait());
	Function = Cast<DMaterialFunction>(FindResidentPackage(Path)->FindTopLevelAsset(Name));
	ASSERT_NE(Function, nullptr);
	EXPECT_NE(FObjectKey(Function), PreviousFunction);
	EXPECT_TRUE(std::ranges::any_of(Wrapper->GetExpressionCollection().Expressions, [&](const auto& Expression) {
		const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get());
		return Call && Call->Id == InnerCall && Call->Function.Get() == Function;
	}));
	EXPECT_TRUE(Material->GetAuthoredParameterReachability()->Validation);
	Instance.Reset();
	Material.Reset();
	Wrapper.Reset();
	// Exercise actual references after the editor owners release their assets.
	CollectGarbage(Durin::EObjectFlags::NoFlags);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAssetPackageReloadTests, InvalidSavedFunctionClosureCannotReplaceValidLiveGraph)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/InvalidFunction", Path));
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Function));
	const auto Signature = Function->GetFunctionSignature();
	// Both edits are valid until reloading the saved edge against the new dependency.
	FPackagePath DependencyPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/Dependency", DependencyPath));
	DMaterialFunction* Dependency = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Function, Dependency));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(Testing::SetSurfacePassThrough(*Function, Signature.Inputs.front()));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Dependency, Function));
	const auto LiveState = Function->GetStateId();
	const auto Handle = FObjectKey(Function);
	auto Operation = ReloadPackages({.Packages = {Function->GetPackage()}});
	const auto Result = Operation.Wait();
	EXPECT_EQ(Result.Status, EPackageReloadStatus::Failed);
	EXPECT_EQ(Result.Failure, EPackageReloadFailure::InvalidClosure);
	ASSERT_EQ(Result.Diagnostics.size(), 1u);
	EXPECT_EQ(Result.Diagnostics[0].Stage, EPackageReloadStage::ReadAndPrepare);
	const auto Message = FormatPackageReloadDiagnostic(Result.Diagnostics.front());
	EXPECT_NE(Message.find("Recursive"), std::string::npos) << Message;
	EXPECT_EQ(Handle.ResolveObjectPtr(), Function);
	EXPECT_EQ(Function->GetFunctionSignature(), Signature);
	EXPECT_EQ(Function->GetStateId(), LiveState);
	EXPECT_TRUE(Function->GetFunctionDependencies().empty());
	EXPECT_TRUE(Function->GetPackage()->IsDirty());
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(DependencyPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST_F(FAssetPackageReloadTests, RejectsUnsavedCancelledAndOverBudgetRequestsWithoutMutation)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/Admission", Path));
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{23}, Error)) << Error;
	DPackage* Package = Texture->GetPackage();
	Package->MarkDirty();

	auto Unsaved = ReloadPackages({.Packages = {Package}}).GetResult();
	EXPECT_EQ(Unsaved.Status, EPackageReloadStatus::Failed);
	EXPECT_EQ(Unsaved.Failure, EPackageReloadFailure::Unsaved);
	ASSERT_EQ(Unsaved.Diagnostics.size(), 1u);
	EXPECT_EQ(Unsaved.Diagnostics[0].Stage, EPackageReloadStage::Preflight);
	EXPECT_EQ(Unsaved.Diagnostics[0].PackagePath, Path);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_TRUE(Package->IsDirty());

	ASSERT_TRUE(SavePackage(Package));
	const auto SavedIdentity = Texture->GetSource().GetIdentity();
	ASSERT_TRUE(SetSource(*Texture, std::byte{45}, Error)) << Error;
	Package->MarkDirty();
	auto Cancelled = ReloadPackages({.Packages = {Package},
		.IsCancelled = [] { return true; }}).GetResult();
	EXPECT_EQ(Cancelled.Status, EPackageReloadStatus::Cancelled);
	ASSERT_EQ(Cancelled.Diagnostics.size(), 1u);
	EXPECT_EQ(Cancelled.Diagnostics[0].Stage, EPackageReloadStage::Preflight);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_NE(Texture->GetSource().GetIdentity(), SavedIdentity);
	EXPECT_TRUE(Package->IsDirty());

	FPackageReloadRequest BudgetRequest{.Packages = {Package}};
	BudgetRequest.Budget.MaximumRetainedCpuBytes = 1;
	auto Budget = ReloadPackages(BudgetRequest).GetResult();
	EXPECT_EQ(Budget.Status, EPackageReloadStatus::Failed);
	EXPECT_EQ(Budget.Failure, EPackageReloadFailure::BudgetExceeded);
	ASSERT_EQ(Budget.Diagnostics.size(), 1u);
	EXPECT_EQ(Budget.Diagnostics[0].Stage, EPackageReloadStage::ReadAndPrepare);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_NE(Texture->GetSource().GetIdentity(), SavedIdentity);
	EXPECT_TRUE(Package->IsDirty());

	FPackageReloadRequest GpuBudgetRequest{.Packages = {Package}};
	GpuBudgetRequest.Budget.MaximumCandidateGpuBytes = 0;
	auto GpuBudget = ReloadPackages(GpuBudgetRequest).GetResult();
	EXPECT_EQ(GpuBudget.Status, EPackageReloadStatus::Failed);
	EXPECT_EQ(GpuBudget.Failure, EPackageReloadFailure::BudgetExceeded);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_TRUE(Package->IsDirty());

	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FAssetPackageReloadTests, RejectsAnUnintegratedAssetFamilyWithoutClearingDirtyState)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/StaticMesh", Path));
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	Asset->GetPackage()->MarkDirty();

	const auto Result = ReloadPackages({.Packages = {Asset->GetPackage()}}).GetResult();
	EXPECT_EQ(Result.Status, EPackageReloadStatus::Failed);
	EXPECT_EQ(Result.Failure, EPackageReloadFailure::Unsupported);
	EXPECT_EQ(FindResidentPackage(Path), Asset->GetPackage());
	EXPECT_TRUE(Asset->GetPackage()->IsDirty());

	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FAssetPackageReloadTests, ReloadsEveryTopLevelExportAndRebindsExternalReferencesTogether)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/MultiTexture", Path));
	DTexture2D* Primary = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Primary));
	auto* Secondary = NewObject<DTexture2D>(Primary->GetPackage(), "Secondary");
	ASSERT_NE(Secondary, nullptr);
	std::string Error;
	ASSERT_TRUE(SetSource(*Primary, std::byte{11}, Error)) << Error;
	ASSERT_TRUE(SetSource(*Secondary, std::byte{22}, Error)) << Error;
	Primary->SetFlags(EObjectFlags::Standalone);
	const auto PrimaryName = Primary->GetFName();
	const auto SecondaryName = Secondary->GetFName();
	const auto PrimarySaved = Primary->GetSource().GetIdentity();
	const auto SecondarySaved = Secondary->GetSource().GetIdentity();
	ASSERT_TRUE(SavePackage(Primary->GetPackage()));
	Primary->ClearFlags(EObjectFlags::Standalone);
	Secondary->SetFlags(EObjectFlags::Standalone);
	Cloud->SetWeatherTexture(Secondary);
	ASSERT_TRUE(SetSource(*Primary, std::byte{33}, Error)) << Error;
	ASSERT_TRUE(SetSource(*Secondary, std::byte{44}, Error)) << Error;
	Primary->GetPackage()->MarkDirty();

	FAssetEditorSession Documents;
	std::string DiscardError;
	ASSERT_TRUE(Documents.Discard(Primary, {},
		[&](std::string Message) { DiscardError = std::move(Message); })) << DiscardError;
	DPackage* Reloaded = FindResidentPackage(Path);
	ASSERT_NE(Reloaded, nullptr);
	auto* ReloadedPrimary = Cast<DTexture2D>(Reloaded->FindTopLevelAsset(PrimaryName));
	auto* ReloadedSecondary = Cast<DTexture2D>(Reloaded->FindTopLevelAsset(SecondaryName));
	ASSERT_NE(ReloadedPrimary, nullptr);
	ASSERT_NE(ReloadedSecondary, nullptr);
	EXPECT_TRUE(ReloadedPrimary->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_FALSE(ReloadedSecondary->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_EQ(ReloadedPrimary->GetSource().GetIdentity(), PrimarySaved);
	EXPECT_EQ(ReloadedSecondary->GetSource().GetIdentity(), SecondarySaved);
	EXPECT_EQ(Cloud->GetWeatherTexture(), ReloadedSecondary);
	EXPECT_FALSE(Reloaded->IsDirty());
	Cloud->SetWeatherTexture(nullptr);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FAssetPackageReloadTests, SecondPackagePreparationFailurePreservesTheWholeLiveBatch)
{
	using namespace Durin;
	std::array<FPackagePath, 2> Paths;
	std::array<DTexture2D*, 2> Textures{};
	std::array<FXxHash128, 2> Edited{};
	std::string Error;
	for (size_t Index = 0; Index < Paths.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(
			std::format("/AssetDiscardTests/Batch{}", Index), Paths[Index]));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Paths[Index], Textures[Index]));
		Textures[Index]->SetFlags(EObjectFlags::Standalone);
		ASSERT_TRUE(SetSource(*Textures[Index], std::byte{static_cast<unsigned char>(10 + Index)}, Error)) << Error;
		ASSERT_TRUE(SavePackage(Textures[Index]->GetPackage()));
		ASSERT_TRUE(SetSource(*Textures[Index], std::byte{static_cast<unsigned char>(40 + Index)}, Error)) << Error;
		Textures[Index]->GetPackage()->MarkDirty();
		Edited[Index] = Textures[Index]->GetSource().GetIdentity();
	}
	FPackageReloadRequest Request{.Packages = {
		Textures[0]->GetPackage(), Textures[1]->GetPackage()}};
	Request.Budget.MaximumObjects = 2; // Only one package and its export fit.
	const auto Result = ReloadPackages(Request).GetResult();
	EXPECT_EQ(Result.Status, EPackageReloadStatus::Failed);
	ASSERT_EQ(Result.Diagnostics.size(), 1u);
	const auto& Diagnostic = Result.Diagnostics.front();
	EXPECT_EQ(Result.Failure, EPackageReloadFailure::BudgetExceeded);
	EXPECT_EQ(Diagnostic.PackagePath, Paths[1]);
	EXPECT_EQ(Diagnostic.Stage, EPackageReloadStage::ReadAndPrepare);
	for (size_t Index = 0; Index < Paths.size(); ++Index)
	{
		EXPECT_EQ(FindResidentPackage(Paths[Index]), Textures[Index]->GetPackage());
		EXPECT_EQ(Textures[Index]->GetSource().GetIdentity(), Edited[Index]);
		EXPECT_TRUE(Textures[Index]->GetPackage()->IsDirty());
		ASSERT_TRUE(SavePackage(Textures[Index]->GetPackage()));
		ASSERT_TRUE(UnloadPackage(Paths[Index]));
	}
}

TEST_F(FAssetPackageReloadTests, PublishedBatchResetsHistoryOnceAndRejectedBatchesPreserveTheCursor)
{
	using namespace Durin;
	std::array<FPackagePath, 2> Paths;
	std::array<DTexture2D*, 2> Textures{};
	std::string Error;
	for (size_t Index = 0; Index < Paths.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(
			std::format("/AssetDiscardTests/History{}", Index), Paths[Index]));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Paths[Index], Textures[Index]));
		Textures[Index]->SetFlags(EObjectFlags::Standalone);
		ASSERT_TRUE(SetSource(*Textures[Index], std::byte{static_cast<unsigned char>(20 + Index)}, Error)) << Error;
		ASSERT_TRUE(SavePackage(Textures[Index]->GetPackage()));
	}

	const std::array SavedSRGB{Textures[0]->IsSRGB(), Textures[1]->IsSRGB()};
	Tests::FTestEditorTransactorOwner EditorOwner("ReloadHistory");
	auto* Transactions = EditorOwner.Get();
	Textures[0]->GetPackage()->ClearDirty();
	Textures[1]->GetPackage()->ClearDirty();
	{
		Tests::FBufferRecording Scope(Transactions, {"test", "Cross-package edit"});
		for (DTexture2D* Texture : Textures)
		{
			Texture->SetFlags(EObjectFlags::Transactional);
			ASSERT_TRUE(Texture->Modify());
			Texture->SetBuildSettings(Texture->GetUsage(), !Texture->IsSRGB(),
				Texture->GetMaxResolution(), Texture->GetCompressionQuality(),
				Texture->GetAlphaMipMode(), Texture->GetAlphaCoverageThreshold());
		}
	}
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	ASSERT_TRUE(Textures[1]->GetPackage()->IsDirty());

	TStrongObjectPtr<DObject> Unrelated(NewObject<DObject>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transactional));
	{
		Tests::FBufferRecording Scope(Transactions, {"test", "Unrelated redo entry"});
		ASSERT_TRUE(Unrelated->Modify());
		ASSERT_TRUE(Unrelated->Rename("EditedUnrelatedReloadHistory"));
	}
	ASSERT_TRUE(Transactions->Undo());
	const auto UndoId = Transactions->GetUndoContext().TransactionId;
	const auto RedoId = Transactions->GetRedoContext().TransactionId;
	FPackageReloadRequest Request{.Packages = {Textures[0]->GetPackage(), Textures[1]->GetPackage()}};
	ASSERT_TRUE(GEditor->PreparePackageReload(Request));
	ASSERT_TRUE(GEditor->PreparePackageReload(Request));
	Request.IsCancelled = [] { return true; };
	EXPECT_EQ(ReloadPackages(Request).GetResult().Status, EPackageReloadStatus::Cancelled);
	EXPECT_EQ(Transactions->GetUndoContext().TransactionId, UndoId);
	EXPECT_EQ(Transactions->GetRedoContext().TransactionId, RedoId);
	Request.IsCancelled = {};
	EXPECT_TRUE(Transactions->CanUndo());
	for (size_t Index = 0; Index < Paths.size(); ++Index)
	{
		EXPECT_EQ(FindResidentPackage(Paths[Index]), Textures[Index]->GetPackage());
		EXPECT_TRUE(Textures[Index]->GetPackage()->IsDirty());
	}
	class FCommitProbe final : public IObjectReplacementParticipant
	{
	public:
		std::function<void()> OnCommit;
		auto Prepare(const FObjectReplacementMap&) -> std::expected<void, FObjectReplacementError> override { return {}; }
		auto Validate() const -> bool override { return true; }
		auto CoversNativeReferences(const DObject&) const -> bool override { return false; }
		auto GetStrongReferenceCount(const DObject&) const -> uint32 override { return 0; }
		auto Commit() noexcept -> void override { OnCommit(); }
		auto Abort() noexcept -> void override {}
		auto CanRetire() const -> bool override { return true; }
	};
	int Probes = 0, Resets = 0;
	auto Probe = std::make_shared<FCommitProbe>();
	Probe->OnCommit = [&] {
		++Probes;
		EXPECT_EQ(Resets, 0);
		EXPECT_FALSE(Transactions->CanTransact());
		EXPECT_LT(Transactions->Begin("test", "During reload publication"), 0);
		EXPECT_FALSE(Transactions->Undo());
		Transactions->Reset("During reload publication");
		EXPECT_EQ(Transactions->GetQueueLength(), 2u);
		EXPECT_EQ(Transactions->GetUndoCount(), 1u);
		EXPECT_EQ(Transactions->FindTransactionIndex(UndoId), 0);
		EXPECT_EQ(Transactions->GetUndoContext().TransactionId, UndoId);
		EXPECT_EQ(Transactions->GetRedoContext().TransactionId, RedoId);
	};
	// The history participant commits first. All commits precede the first PostCommit.
	Request.Participants.push_back(Probe);
	Request.OnPublished = [&] {
		EXPECT_EQ(Probes, 1);
		EXPECT_EQ(Resets, 1);
		EXPECT_TRUE(Transactions->CanTransact());
	};
	const auto Handle = Transactions->OnUndoBufferChanged().AddLambda([&] {
		++Resets;
		EXPECT_EQ(Probes, 1);
		EXPECT_FALSE(Transactions->CanTransact());
		EXPECT_EQ(Transactions->GetQueueLength(), 0u);
		EXPECT_EQ(Transactions->FindTransactionIndex(UndoId), INDEX_NONE);
		for (size_t Index = 0; Index < Paths.size(); ++Index)
		{
			EXPECT_TRUE(IsValid(Textures[Index]));
			EXPECT_NE(FindResidentPackage(Paths[Index]), Textures[Index]->GetPackage());
		}
	});
	auto Operation = ReloadPackages(Request);
	Transactions->OnUndoBufferChanged().Remove(Handle);
	EXPECT_EQ(Resets, 1);
	ASSERT_TRUE(Operation.Wait());
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_FALSE(Transactions->CanRedo());
	for (size_t Index = 0; Index < Paths.size(); ++Index)
	{
		auto* Reloaded = LoadObject<DTexture2D>(Testing::MakePackageLeafAssetObjectPathForTests(Paths[Index]), Durin::EObjectLoadFlags::NoWarn);
		ASSERT_TRUE(Reloaded);
		EXPECT_EQ(Reloaded->IsSRGB(), SavedSRGB[Index]);
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Reloaded);
		FAssetCompilingManager::Get().FinishCompilationForObject(*Reloaded);
	}
	// Exercise actual references after the editor owners release their assets.
	CollectGarbage(Durin::EObjectFlags::NoFlags);
	EXPECT_EQ(FindResidentPackage(Paths[0]), nullptr);
	EXPECT_EQ(FindResidentPackage(Paths[1]), nullptr);
}

TEST_F(FAssetPackageReloadTests, DiscardUsesLatestSaveDespiteDirtyActivationAndFailedSave)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/LatestSave", Path));
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{17}, Error));
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	ASSERT_TRUE(SetSource(*Texture, std::byte{41}, Error));
	Texture->GetPackage()->MarkDirty();
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	const auto SavedB = Texture->GetSource().GetIdentity();
	ASSERT_TRUE(SetSource(*Texture, std::byte{91}, Error));
	Texture->GetPackage()->MarkDirty();
	Cloud->SetWeatherTexture(Texture);
	FAssetEditorSession Documents;
	ASSERT_TRUE(Documents.Activate(Texture));
	EXPECT_FALSE(Documents.Save(Texture, [] { return false; }, [](std::string) {}));
	EXPECT_TRUE(Texture->GetPackage()->IsDirty());
	ASSERT_TRUE(Documents.Discard(Texture));
	EXPECT_EQ(Cloud->GetWeatherTexture()->GetSource().GetIdentity(), SavedB);
	EXPECT_FALSE(Cloud->GetWeatherTexture()->GetPackage()->IsDirty());
	Cloud->SetWeatherTexture(nullptr);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FAssetPackageReloadTests, SkyLightUndoRedoAndPackageReopenPreserveSourceAndIdentity)
{
    using namespace Durin;
    FPackagePath Path;
    ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/SkyLightHistory",Path));
    ASkyLightActor* Actor=nullptr;
    ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path,Actor));
    auto* Light=Actor->GetSkyLightComponent();
    const auto Identity=Light->GetPersistentId();
    Light->SetFlags(EObjectFlags::Transactional);
    auto* Transactions=NewObject<DTransBuffer>();
    TStrongObjectPtr<DTransBuffer> Root(Transactions);
    {
        Tests::FBufferRecording Scope(Transactions, {"test", "Change Sky Light"});
        (void)Light->Modify();
        Light->SetSource(ESkyLightSourceMode::CapturedSky,nullptr);
        Light->SetIntensity(3);
    }
    ASSERT_TRUE(Transactions->Undo());
    EXPECT_EQ(Light->GetSourceMode(),ESkyLightSourceMode::SpecifiedCube);
    EXPECT_EQ(Light->GetIntensity(),1);
    ASSERT_TRUE(Transactions->Redo());
    EXPECT_EQ(Light->GetSourceMode(),ESkyLightSourceMode::CapturedSky);
    EXPECT_EQ(Light->GetIntensity(),3);
    Transactions->Reset(); Root.Reset();
    ASSERT_TRUE(SavePackage(Actor->GetPackage()));
    ASSERT_TRUE(UnloadPackage(Path));
    ASkyLightActor* Reopened=nullptr;
    {
        auto LoadedValue = LoadObject<ASkyLightActor>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
        Reopened = LoadedValue;
        ASSERT_TRUE(LoadedValue);
    }
    EXPECT_EQ(Reopened->GetSkyLightComponent()->GetPersistentId(),Identity);
    EXPECT_EQ(Reopened->GetSkyLightComponent()->GetSourceMode(),ESkyLightSourceMode::CapturedSky);
    EXPECT_EQ(Reopened->GetSkyLightComponent()->GetIntensity(),3);
    ASSERT_TRUE(UnloadPackage(Path));
}

TEST(FPackageReloadReceiptTests, RetainsCauseWithoutRequiringDuplicateMessage)
{
	using namespace Durin;
	FPackageReloadResourceReceipt Receipt;
	Durin::UnifiedError::FError Cause{PackageReadErrors::CorruptFile, "Invalid serialized field."};
	Cause.PushContext("field", "Settings.Value");
	ASSERT_TRUE(Receipt.SetFailed({.Cause = Cause}));
	Cause.PushContext("later mutation", "caller only");
	const auto Saved = Receipt.GetFailure();
	ASSERT_TRUE(Saved.Cause);
	EXPECT_TRUE(Saved.Message.empty());
	EXPECT_TRUE(Saved.Cause->Is(PackageReadErrors::CorruptFile));
	ASSERT_EQ(Saved.Cause->GetContexts().size(), 1u);
	EXPECT_EQ(Saved.Cause->GetContexts()[0].Value, "Settings.Value");
	EXPECT_EQ(FormatPackageReloadDiagnostic(Saved), Saved.Cause->ToString());
}

TEST(FPackageReloadReceiptTests, RetainsOwnedFailureAndRejectsInvalidTransitions)
{
	using namespace Durin;
	FPackageReloadResourceReceipt Receipt;
	EXPECT_EQ(Receipt.GetState(), EPackageReloadReceiptState::Pending);
	EXPECT_FALSE(Receipt.SetFailed({}));
	EXPECT_FALSE(Receipt.SetRetired());
	FPackageReloadDiagnostic Error{.ObjectPath = "TemporaryObject",
		.Stage = EPackageReloadStage::PrepareRuntimeProducts,
		.Message = "Replacement participant is busy."};
	ASSERT_TRUE(Receipt.SetFailed(Error));
	Error.ObjectPath.clear();
	Error.Message.clear();
	EXPECT_EQ(Receipt.GetState(), EPackageReloadReceiptState::Failed);
	EXPECT_FALSE(Receipt.SetReady());
	EXPECT_FALSE(Receipt.SetRetired());
	EXPECT_FALSE(Receipt.SetFailed({.Message = "Allocation failed."}));
	const auto Saved = Receipt.GetFailure();
	EXPECT_EQ(Saved.ObjectPath, "TemporaryObject");
	EXPECT_EQ(Saved.Message, "Replacement participant is busy.");
	FPackageReloadResourceReceipt Ready;
	ASSERT_TRUE(Ready.SetReady());
	EXPECT_FALSE(Ready.SetFailed(Saved));
	ASSERT_TRUE(Ready.SetRetired());
	EXPECT_EQ(Ready.GetState(), EPackageReloadReceiptState::Retired);
	EXPECT_TRUE(Ready.GetFailure().Message.empty());
}

TEST_F(FAssetPackageReloadTests, EditorDiscardResetsHistoryAndPreservesTransactionalAdmission)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner EditorOwner("DiscardReinstancing");
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/DocumentHistory", Path));
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{31}, Error));
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	Texture->SetFlags(EObjectFlags::Transactional);
	const auto SavedSRGB = Texture->IsSRGB();
	{
		Durin::FScopedTransaction Scope("test", "Discarded texture settings", Texture);
		ASSERT_TRUE(Texture->Modify());
		Texture->SetBuildSettings(Texture->GetUsage(), !SavedSRGB, Texture->GetMaxResolution(), Texture->GetCompressionQuality(),
			Texture->GetAlphaMipMode(), Texture->GetAlphaCoverageThreshold());
	}
	Cloud->SetWeatherTexture(Texture);
	FAssetEditorSession Session;
	ASSERT_TRUE(Session.Activate(Texture));
	ASSERT_TRUE(Session.Discard(Texture, {}, [&](std::string Message) { Error = std::move(Message); })) << Error;
	Texture = Cloud->GetWeatherTexture(); ASSERT_NE(Texture, nullptr);
	EXPECT_TRUE(Texture->HasAnyObjectFlags(EObjectFlags::Transactional));
	ASSERT_EQ(EditorOwner->GetQueueLength(), 0u);
	EXPECT_FALSE(Session.Undo());
	EXPECT_FALSE(Session.Redo());
	EXPECT_EQ(Texture->IsSRGB(), SavedSRGB);
	EXPECT_FALSE(Texture->GetPackage()->IsDirty());
	Cloud->SetWeatherTexture(nullptr);
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Texture);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FAssetPackageReloadTests, FunctionTextureReplacementPreservesExplicitNullAndClearRestoresInheritance)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/FunctionTexture", Path));
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{17}, Error)) << Error;
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	const FObjectKey Original(Texture);
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto* Sample = NewObject<DMaterialExpressionTextureSampleParameter2D>();
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Detail"};
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Output->Id = FGuid::NewGuid();
	Output->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float3, .Name = "Color"};
	Output->Source = {Sample, 1};
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Sample, Output}));
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Call};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Call}, Outputs));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material.Get()));
	const FMaterialParameterInfo Info{.Name = "Detail"};
	ASSERT_TRUE(Instance->SetParameterValueByInfo(Info, FMaterialParameterValue::MakeTexture(nullptr)));
	auto* Owned = Cast<DMaterialExpressionTextureSampleParameter2D>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Owned);
	const auto ShaderState = Function->GetStateId();
	ASSERT_TRUE(Owned->SetParameterValue(Info.Name, FMaterialParameterMetadata(FMaterialParameterValue::MakeTexture(Texture)),
		EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
	EXPECT_EQ(Function->GetStateId(), ShaderState);
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Material->GetParameterDefinitions().front().Value.GetTexture().Texture.Get(), Texture);
	ASSERT_TRUE(SetSource(*Texture, std::byte{91}, Error)) << Error;
	Texture->GetPackage()->MarkDirty();
	auto Reload = ReloadPackages({.Packages = {Texture->GetPackage()}});
	const auto Result = Reload.Wait();
	ASSERT_TRUE(Result) << (Result.Diagnostics.empty() ? "" : FormatPackageReloadDiagnostic(Result.Diagnostics.front()));
	CollectGarbage(EObjectFlags::Standalone);
	const auto* Stored = Cast<DMaterialExpressionTextureSampleParameter2D>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Stored);
	auto* Replacement = Stored->DefaultValue.Texture.Get();
	ASSERT_TRUE(IsValid(Replacement));
	EXPECT_NE(FObjectKey(Replacement), Original);
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Texture, Info, Resolved));
	EXPECT_TRUE(Resolved.bHasLocalOverride);
	EXPECT_EQ(Resolved.Value.GetTexture().Texture.Get(), nullptr);
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(EMaterialParameterType::Texture, Info));
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Texture, Info, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().Texture.Get(), Replacement);
}

TEST_F(FAssetPackageReloadTests, SavedFunctionDefaultKeepsCallerShaderKeyAcrossReload)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/FunctionDefault", Path));
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Function));
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, FGuid::NewGuid(), .25f));
	TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>());
	Root->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid();
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call};
	ASSERT_TRUE(Root->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Call}, Outputs));
	ASSERT_TRUE(Root->CompileEdits());
	const auto Map = Root->GetGameThreadShaderMap();
	ASSERT_TRUE(Map);
	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	const auto SetWeight = [&](float Value) {
		return Weight->SetParameterValue("Weight", FMaterialParameterMetadata(FMaterialParameterValue::MakeScalar(Value)),
			EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty);
	};
	ASSERT_TRUE(SetWeight(.5f));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(SetWeight(.75f));
	EXPECT_EQ(Root->GetGameThreadShaderMap(), Map);
	auto Reload = ReloadPackages({.Packages = {Function->GetPackage()}});
	const auto Result = Reload.Wait();
	ASSERT_TRUE(Result) << (Result.Diagnostics.empty() ? "" : FormatPackageReloadDiagnostic(Result.Diagnostics.front()));
	ASSERT_TRUE(Root->CompileEdits());
	ASSERT_TRUE(Root->GetGameThreadShaderMap());
	EXPECT_EQ(Root->GetGameThreadShaderMap()->GetShaderMapId(), Map->GetShaderMapId());
	ASSERT_EQ(Root->GetParameterDefinitions().size(), 1u);
	EXPECT_FLOAT_EQ(Root->GetParameterDefinitions().front().Value.GetScalar(), .5f);
}
