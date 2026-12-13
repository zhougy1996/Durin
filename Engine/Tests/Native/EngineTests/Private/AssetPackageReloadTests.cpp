#include "DObject/DObjectArray.h"
#include "Tasks/TaskScheduler.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Misc/UnifiedError.h"
#include "HAL/PlatformLTS.h"
#include "Asset/Testing/PackageReloadTesting.h"
#include "Asset/Load.h"
#include "Materials/MaterialPackageReloadDiagnostic.h"
#include "NativePackageUnloadTestSupport.h"
#include "CoreGlobals.h"
#include "Asset/AssetObjectLoadTiming.h"
#include "NativeAssetBuildTestSupport.h"
#include "RenderingThread.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Materials/FunctionPortTestFixture.h"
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

namespace
{


	auto CaptureFunctionExpressions(const Durin::DMaterialFunction& Function)
		-> std::vector<Durin::TStrongObjectPtr<Durin::DMaterialExpression>>
	{
		std::vector<Durin::TStrongObjectPtr<Durin::DMaterialExpression>> Result;
		for (const auto& Expression : Function.GetExpressionCollection().Expressions)
			Result.emplace_back(Durin::DuplicateObject(Expression.Get(), Durin::GetTransientPackage(), Durin::NAME_None).value());
		for (const auto& Node : Result)
			Durin::VisitStoredMaterialInputs(*Node, [&](Durin::FMaterialExpressionInput& Input) {
				if (!Input.Expression) return;
				const auto Source = std::ranges::find_if(Result, [&](const auto& E) { return E->Id == Input.GetExpressionId(); });
				if (Source != Result.end()) Input.Expression = Source->Get();
			});
		return Result;
	}
	auto PublishFunctionExpressions(Durin::DMaterialFunction& Function,
		const std::vector<Durin::TStrongObjectPtr<Durin::DMaterialExpression>>& Expressions,
		const Durin::FMaterialFunctionSignature& Signature) -> Durin::FMaterialProgramValidationResult
	{
		std::vector<Durin::DMaterialExpression*> Values;
		for (const auto& Expression : Expressions) Values.push_back(Expression.Get());
		return Function.SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Values));
	}
	auto ConnectFunction(Durin::DMaterialFunction& Caller, Durin::DMaterialFunction& Callee, Durin::FGuid Id)
		-> Durin::FMaterialProgramValidationResult
	{
		using namespace Durin;
		auto Body = CaptureFunctionExpressions(Caller);
		TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
		const auto& Output = Callee.GetFunctionSignature().Outputs[0];
		Call->Id = Id;
		Call->Function = &Callee;
		// Initialize the port bindings even when constructing a deliberately cyclic fixture.
		Call->UpdateFromFunctionResource(false);
		for (const auto& Expression : Body)
			if (auto* Terminal = Cast<DMaterialExpressionFunctionOutput>(Expression.Get()))
				Terminal->Source = {Call.Get(), 0, Output.Id};
		Body.emplace_back(Call.Get());
		return PublishFunctionExpressions(Caller, Body, Caller.GetFunctionSignature());
	}

	class FAssetPackageReloadTests : public testing::Test
	{
	protected:
		static auto SetUpTestSuite() -> void
		{
			ASSERT_TRUE(Durin::InitializeTaskScheduler(2));
			Durin::Testing::InitializeAssetSystemForTests();
			Durin::ShutdownAssetRuntime();
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			ASSERT_TRUE(Durin::InitializeAssetRuntime(Durin::FAssetRuntimeConfiguration::Authored()));
			Durin::FModuleManager::Get().LoadModuleChecked("TextureCompressor");
			Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
			Durin::FModuleManager::Get().LoadModuleChecked("Renderer");
			Durin::InitializeAssetCompilingManager();
		}

		static auto TearDownTestSuite() -> void
		{
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
			Durin::InitRenderingThread();
			Durin::FModuleManager::Get().ShutdownModule("Renderer");
			Durin::ShutdownRenderingThread();
			Durin::ShutdownAssetCompilingManager();
			Durin::ShutdownAssetRuntime();
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			Durin::ShutdownTaskScheduler();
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

TEST_F(FAssetPackageReloadTests, FailedTextureCompilationRejectsReloadWithoutImplicitRetry)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/FailedTextureCompilation", Path));
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{17}, Error)) << Error;
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	ASSERT_TRUE(SetSource(*Texture, std::byte{29}, Error)) << Error;
	Texture->MarkPackageDirty();
	const auto EditedIdentity = Texture->GetSource().GetIdentity();
	const FObjectKey Original(Texture);
	Cloud->SetWeatherTexture(Texture);
	std::atomic_uint32_t Builds = 0;
	struct FResetPhaseHook
	{
		~FResetPhaseHook() { AssetPrivate::SetTexture2DCompilationPhaseHookForTests({}); }
	} ResetPhaseHook;
	AssetPrivate::SetTexture2DCompilationPhaseHookForTests([&](ETexture2DCompilationPhase Phase) {
		if (Phase == ETexture2DCompilationPhase::Building)
		{
			++Builds;
			throw std::runtime_error("Injected reload texture compilation failure");
		}
	});
	const auto Result = ReloadPackages({.Packages = {Texture->GetPackage()}}).Wait();
	EXPECT_EQ(Result.Status, EPackageReloadStatus::Failed);
	EXPECT_EQ(Result.Failure, EPackageReloadFailure::ResourcePreparationFailed);
	ASSERT_EQ(Result.Diagnostics.size(), 1u);
	EXPECT_EQ(Result.Diagnostics[0].Stage, EPackageReloadStage::PrepareRuntimeProducts);
	EXPECT_EQ(Result.Diagnostics[0].Stage, EPackageReloadStage::PrepareRuntimeProducts);
	EXPECT_EQ(Builds.load(), 1u);
	EXPECT_EQ(ResolveObjectKey(Original), Texture);
	EXPECT_EQ(Cloud->GetWeatherTexture(), Texture);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), EditedIdentity);
	EXPECT_TRUE(Texture->GetPackage()->IsDirty());
	Cloud->SetWeatherTexture(nullptr);
	AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	EXPECT_TRUE(UnloadPackage(Path));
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
	// An aborted replacement must leave the external child's live edge intact.
	bool ReachedCommit = false;
	FPackageReloadRequest FailedRequest{.Packages = {Material->GetPackage()}};
	{
		Testing::FScopedPackageReloadFault FaultScope([&](Testing::EPackageReloadFaultPoint Point, uint64, uint64) {
			if (Point != Testing::EPackageReloadFaultPoint::BeforeCommit) return false;
			ReachedCommit = true;
			return true;
		});
		EXPECT_EQ(ReloadPackages(FailedRequest).GetResult().Status, EPackageReloadStatus::Failed);
	}
	ASSERT_TRUE(ReachedCommit);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(External->GetParent(), Material);
	EXPECT_EQ(GetLoadedDirectMaterialChildren(Material), std::vector<FObjectKey>{FObjectKey(External.Get())});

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
	const auto Children = GetLoadedDirectMaterialChildren(Reloaded);
	EXPECT_EQ(Children.size(), 2u);
	EXPECT_TRUE(std::ranges::contains(Children, FObjectKey(External.Get())));
	EXPECT_TRUE(std::ranges::contains(Children, FObjectKey(ReloadedInstance)));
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
	ASSERT_TRUE(ConnectFunction(*Wrapper, *Function, InnerCall));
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
	ASSERT_TRUE(Material->CompileEdits()) << (Material->GetMaterialCompileDiagnostics().empty() ? "No diagnostic" : Material->GetMaterialCompileDiagnostics()[0].Message);
	const auto SavedIdentity = Material->GetGameThreadShaderMap()->ShaderMapId;
	const auto SavedFunctionState = Function->GetStateId();
	const auto SavedWrapperState = Wrapper->GetStateId();
	auto Signature = Function->GetFunctionSignature();
	Signature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.15f;
	ASSERT_TRUE(PublishFunctionExpressions(*Function, CaptureFunctionExpressions(*Function), Signature));
	EXPECT_EQ(Wrapper->GetStateId(), SavedWrapperState);
	ASSERT_TRUE(Material->CompileEdits());
	const auto Accepted = Material->GetGameThreadShaderMap();
	ASSERT_NE(Accepted->ShaderMapId, SavedIdentity);
	const auto InstanceAccepted = Instance->GetGameThreadShaderMap();
	ASSERT_TRUE(InstanceAccepted);
	EXPECT_EQ(InstanceAccepted, Accepted);
	const auto MaterialRequestId = Material->GetMaterialCompileDebugInfo().RequestId;
	const auto InstanceRequestId = Instance->GetMaterialCompileDebugInfo().RequestId;
	const auto OldHandle = FObjectKey(Function);
	auto Operation = ReloadPackages({.Packages = {Function->GetPackage()}});
	const auto Result = Operation.Wait();
	ASSERT_TRUE(Result) << (Result.Diagnostics.empty() ? "" : FormatPackageReloadDiagnostic(Result.Diagnostics[0]));
	Function = Cast<DMaterialFunction>(FindResidentPackage(Path)->FindTopLevelAsset(Name));
	ASSERT_NE(Function, nullptr);
	EXPECT_NE(FObjectKey(Function), OldHandle);
	EXPECT_EQ(Function->GetStateId(), SavedFunctionState);
	EXPECT_EQ(Wrapper->GetStateId(), SavedWrapperState);
	EXPECT_TRUE(std::ranges::any_of(Wrapper->GetExpressionCollection().Expressions, [&](const auto& Expression) {
		const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get());
		return Call && Call->Id == InnerCall && Call->Function.Get() == Function;
	}));
	// Only the material owns compilation. The non-static instance observes its parent's shader map.
	const auto Pending = Material->GetMaterialCompileStatus();
	EXPECT_TRUE(Pending.HasUnsubmittedEdits());
	EXPECT_FALSE(Pending.IsCurrent());
	EXPECT_FALSE(Pending.HasScheduledEdits());
	EXPECT_FALSE(Material->GetGameThreadShaderMap());
	EXPECT_FALSE(Instance->GetGameThreadShaderMap());
	EXPECT_FALSE(Instance->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_FALSE(Instance->GetMaterialCompileStatus().HasScheduledEdits());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, MaterialRequestId);
	EXPECT_EQ(Instance->GetMaterialCompileDebugInfo().RequestId, InstanceRequestId);

	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_FALSE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_EQ(Material->GetGameThreadShaderMap()->ShaderMapId, SavedIdentity);
	EXPECT_EQ(Instance->GetGameThreadShaderMap(), Material->GetGameThreadShaderMap());
	EXPECT_EQ(Instance->GetMaterialCompileStatus().State, EMaterialCompileState::NeverRequested);
	EXPECT_FALSE(Instance->GetMaterialCompileStatus().HasUnsubmittedEdits());
	const auto BeforeCapture = SnapshotMaterialCompilerInput(*Material.Get(), {.CompilerIdentity = "ReloadFunctionOwners"});
	ASSERT_TRUE(BeforeCapture);
	const auto& Before = BeforeCapture.Snapshot->FunctionOwners;
	EXPECT_TRUE(AreMaterialFunctionOwnersCurrent(Before));
	auto Repeated = ReloadPackages({.Packages = {Function->GetPackage()}});
	ASSERT_TRUE(Repeated.Wait());
	const auto AfterCapture = SnapshotMaterialCompilerInput(*Material.Get(), {.CompilerIdentity = "ReloadFunctionOwners"});
	ASSERT_TRUE(AfterCapture);
	const auto& After = AfterCapture.Snapshot->FunctionOwners;
	EXPECT_FALSE(AreMaterialFunctionOwnersCurrent(Before));
	EXPECT_TRUE(AreMaterialFunctionOwnersCurrent(After));
	ASSERT_EQ(Before.size(), After.size());
	EXPECT_NE(Before, After);
	for (size_t Index = 0; Index < Before.size(); ++Index)
	{
		EXPECT_EQ(Before[Index].AssetPath, After[Index].AssetPath);
		EXPECT_EQ(Before[Index].Revision, After[Index].Revision);
	}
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
	const auto Valid = CaptureFunctionExpressions(*Function);
	const auto Signature = Function->GetFunctionSignature();
	ASSERT_TRUE(ConnectFunction(*Function, *Function, {62, 1, 1, 1}));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(PublishFunctionExpressions(*Function, Valid, Signature));
	const auto Handle = FObjectKey(Function);
	auto Operation = ReloadPackages({.Packages = {Function->GetPackage()}});
	const auto Result = Operation.Wait();
	EXPECT_EQ(Result.Status, EPackageReloadStatus::Failed);
	EXPECT_EQ(Result.Failure, EPackageReloadFailure::ResourcePreparationFailed);
	ASSERT_EQ(Result.Diagnostics.size(), 1u);
	EXPECT_EQ(Result.Diagnostics[0].Stage, EPackageReloadStage::PrepareRuntimeProducts);
	EXPECT_EQ(Result.Diagnostics[0].Stage, EPackageReloadStage::PrepareRuntimeProducts);
	EXPECT_EQ(Result.Diagnostics[0].ObjectPath, Function->GetObjectPath());
	const auto* Details = dynamic_cast<const FMaterialPackageReloadDiagnosticDetails*>(Result.Diagnostics[0].Details.get());
	ASSERT_NE(Details, nullptr);
	ASSERT_FALSE(Details->Diagnostics.empty());
	EXPECT_FALSE(Details->Diagnostics[0].Message.empty());
	EXPECT_EQ(ResolveObjectKey(Handle), Function);
	EXPECT_EQ(Function->GetFunctionSignature(), Signature);
	const auto& Actual = Function->GetExpressionCollection().Expressions;
	ASSERT_EQ(Actual.size(), Valid.size());
	for (size_t Index = 0; Index < Actual.size(); ++Index)
	{
		ASSERT_EQ(Actual[Index]->GetClass(), Valid[Index]->GetClass());
		EXPECT_TRUE(HaveSameMaterialExpressionFields(*Actual[Index], *Valid[Index]));
	}
	EXPECT_TRUE(Function->GetPackage()->IsDirty());
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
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
	Testing::FScopedPackageReloadFault FaultScope([](Testing::EPackageReloadFaultPoint Point, uint64 Package, uint64) {
		return Point == Testing::EPackageReloadFaultPoint::ApplyValues && Package == 1;
	});
	const auto Result = ReloadPackages(Request).GetResult();
	EXPECT_EQ(Result.Status, EPackageReloadStatus::Failed);
	ASSERT_EQ(Result.Diagnostics.size(), 1u);
	const auto& Diagnostic = Result.Diagnostics.front();
	ASSERT_TRUE(Diagnostic.Cause);
	EXPECT_TRUE(Diagnostic.Cause->Is(PackageReadErrors::CorruptFile));
	EXPECT_EQ(Diagnostic.Cause->GetMessage(), "Injected value application failure.");
	EXPECT_TRUE(Diagnostic.Message.empty());
	EXPECT_EQ(FormatPackageReloadDiagnostic(Diagnostic), Diagnostic.Cause->ToString());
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
	{
		Testing::FScopedPackageReloadFault FaultScope([](Testing::EPackageReloadFaultPoint Point, uint64, uint64) {
			return Point == Testing::EPackageReloadFaultPoint::BeforeCommit;
		});
		EXPECT_EQ(ReloadPackages(Request).GetResult().Status, EPackageReloadStatus::Failed);
		EXPECT_EQ(Transactions->GetUndoContext().TransactionId, UndoId);
		EXPECT_EQ(Transactions->GetRedoContext().TransactionId, RedoId);
		EXPECT_TRUE(Transactions->CanUndo());
		for (size_t Index = 0; Index < Paths.size(); ++Index)
		{
			EXPECT_EQ(FindResidentPackage(Paths[Index]), Textures[Index]->GetPackage());
			EXPECT_TRUE(Textures[Index]->GetPackage()->IsDirty());
		}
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

TEST_F(FAssetPackageReloadTests, EveryCoordinatorFailurePreservesTheEditedGraphAndAllowsRetry)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/Faults", Path));
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{17}, Error));
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	auto* OriginalPackage = Texture->GetPackage();
	const FName FormalName(Path.GetView());
	const auto ExpectPublishedRoot = [&](DPackage* Expected)
	{
		EXPECT_EQ(Expected->GetFName(), FormalName);
		EXPECT_EQ(FindPackage(Path.GetView()), Expected);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(nullptr, FormalName), Expected);
		const auto Roots = GDObjectArray.GetObjectsWithOuter(nullptr, EObjectQueryScope::LiveOnly);
		EXPECT_EQ(std::ranges::count(Roots, FormalName, &DObject::GetFName), 1);
	};
	const auto Saved = Texture->GetSource().GetIdentity();
	ASSERT_TRUE(SetSource(*Texture, std::byte{91}, Error));
	Texture->GetPackage()->MarkDirty();
	Cloud->SetWeatherTexture(Texture);
	const auto Edited = Texture->GetSource().GetIdentity();
	const Testing::EPackageReloadFaultPoint Points[] = {
		Testing::EPackageReloadFaultPoint::PreflightBudget,
		Testing::EPackageReloadFaultPoint::QuiesceSelected,
		Testing::EPackageReloadFaultPoint::ReadMain,
		Testing::EPackageReloadFaultPoint::ReadBulk,
		Testing::EPackageReloadFaultPoint::CreateSkeleton,
		Testing::EPackageReloadFaultPoint::ApplyValues,
		Testing::EPackageReloadFaultPoint::RestoreLedger,
		Testing::EPackageReloadFaultPoint::PreparePostLoad,
		Testing::EPackageReloadFaultPoint::PrepareReferences,
		Testing::EPackageReloadFaultPoint::PrepareNativeParticipant,
		Testing::EPackageReloadFaultPoint::PrepareHistory,
		Testing::EPackageReloadFaultPoint::PrepareRuntimeProduct,
		Testing::EPackageReloadFaultPoint::ReserveRenderPublish,
		Testing::EPackageReloadFaultPoint::RevalidateDisk,
		Testing::EPackageReloadFaultPoint::RevalidateReferencers,
		Testing::EPackageReloadFaultPoint::BeforeCommit};
	for (auto Fault : Points)
	{
		SCOPED_TRACE(static_cast<int>(Fault));
		bool Reached = false;
		FPackageReloadRequest Request{.Packages = {Texture->GetPackage()}};
		Testing::FScopedPackageReloadFault FaultScope([&](Testing::EPackageReloadFaultPoint Point, uint64, uint64) {
			if (Point != Fault) return false;
			Reached = true;
			if (Point == Testing::EPackageReloadFaultPoint::BeforeCommit) ExpectPublishedRoot(OriginalPackage);
			return true;
		});
		const auto Result = ReloadPackages(Request).GetResult();
		ASSERT_TRUE(Reached);
		ASSERT_EQ(Result.Status, EPackageReloadStatus::Failed);
		ASSERT_EQ(Result.Diagnostics.size(), 1u);
		EXPECT_FALSE(FormatPackageReloadDiagnostic(Result.Diagnostics[0]).empty());
		if (Fault == Testing::EPackageReloadFaultPoint::CreateSkeleton
			|| Fault == Testing::EPackageReloadFaultPoint::ApplyValues || Fault == Testing::EPackageReloadFaultPoint::RestoreLedger)
		{
			EXPECT_EQ(Result.Diagnostics[0].Stage, EPackageReloadStage::ReadAndPrepare);
			EXPECT_EQ(Result.Diagnostics[0].PackagePath, Path);
			ASSERT_TRUE(Result.Diagnostics[0].Cause);
			EXPECT_TRUE(Result.Diagnostics[0].Message.empty());
			EXPECT_TRUE(Result.Diagnostics[0].Cause->Is(Fault == Testing::EPackageReloadFaultPoint::CreateSkeleton
				? AssetLoadErrors::InvalidObjectGraph : PackageReadErrors::CorruptFile));
		}
		CollectGarbage(Durin::EObjectFlags::Standalone);
		ExpectPublishedRoot(OriginalPackage);
		EXPECT_EQ(FindResidentPackage(Path), Texture->GetPackage());
		EXPECT_EQ(Cloud->GetWeatherTexture(), Texture);
		EXPECT_EQ(Texture->GetSource().GetIdentity(), Edited);
		EXPECT_TRUE(Texture->GetPackage()->IsDirty());
	}
	ASSERT_TRUE(ReloadPackages({.Packages = {Texture->GetPackage()}}).Wait());
	auto* Published = Cloud->GetWeatherTexture()->GetPackage();
	EXPECT_NE(Published, OriginalPackage);
	ExpectPublishedRoot(Published);
	EXPECT_EQ(Cloud->GetWeatherTexture()->GetSource().GetIdentity(), Saved);
	Cloud->SetWeatherTexture(nullptr);
	ASSERT_TRUE(UnloadPackage(Path));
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

TEST_F(FAssetPackageReloadTests, ScopedFaultsRestoreOuterHookAndDoNotLeakIntoLaterRequests)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetDiscardTests/ScopedFaults", Path));
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	std::string Error;
	ASSERT_TRUE(SetSource(*Texture, std::byte{23}, Error)) << Error;
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	const FPackageReloadRequest Request{.Packages = {Texture->GetPackage()}};
	uint32 OuterHits = 0, InnerHits = 0;
	{
		Testing::FScopedPackageReloadFault Outer([&](auto Point, uint64, uint64) {
			if (Point != Testing::EPackageReloadFaultPoint::PreflightBudget) return false;
			++OuterHits;
			return true;
		});
		EXPECT_EQ(ReloadPackages(Request).GetResult().Failure, EPackageReloadFailure::BudgetExceeded);
		try
		{
			Testing::FScopedPackageReloadFault Inner([&](auto Point, uint64, uint64) {
				if (Point != Testing::EPackageReloadFaultPoint::ReadMain) return false;
				++InnerHits;
				return true;
			});
			EXPECT_EQ(ReloadPackages(Request).GetResult().Failure, EPackageReloadFailure::IoError);
			throw std::runtime_error("Unwind the nested reload fault scope.");
		}
		catch (const std::runtime_error&) {}
		EXPECT_EQ(ReloadPackages(Request).GetResult().Failure, EPackageReloadFailure::BudgetExceeded);
	}
	EXPECT_EQ(OuterHits, 2u);
	EXPECT_EQ(InnerHits, 1u);
	ASSERT_TRUE(ReloadPackages(Request).Wait());
	EXPECT_EQ(OuterHits, 2u);
	EXPECT_EQ(InnerHits, 1u);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST(FPackageReloadReceiptTests, MaterialDetailsSurviveResultCopiesAndKeepEveryDiagnostic)
{
	using namespace Durin;
	FPackageReloadResult Retained;
	{
		auto Details = std::make_shared<FMaterialPackageReloadDiagnosticDetails>();
		Details->CompileStatus = FMaterialCompileStatus{.State = EMaterialCompileState::Failed};
		Details->Diagnostics.push_back({.Message = "First compiler failure."});
		Details->Diagnostics.push_back({.Message = "Second compiler failure."});
		FPackageReloadResult Original{.Status = EPackageReloadStatus::Failed,
			.Failure = EPackageReloadFailure::ResourcePreparationFailed,
			.Diagnostics = {{.ObjectPath = "/Test/Material.Material",
				.Stage = EPackageReloadStage::PrepareRuntimeProducts, .Details = std::move(Details)}}};
		Retained = Original;
	}
	ASSERT_EQ(Retained.Diagnostics.size(), 1u);
	const auto& Diagnostic = Retained.Diagnostics.front();
	const auto* Details = dynamic_cast<const FMaterialPackageReloadDiagnosticDetails*>(Diagnostic.Details.get());
	ASSERT_NE(Details, nullptr);
	ASSERT_TRUE(Details->CompileStatus);
	EXPECT_EQ(Details->CompileStatus->State, EMaterialCompileState::Failed);
	ASSERT_EQ(Details->Diagnostics.size(), 2u);
	EXPECT_EQ(Details->Diagnostics[1].Message, "Second compiler failure.");
	EXPECT_EQ(FormatPackageReloadDiagnostic(Diagnostic), "First compiler failure.");
	FPackageReloadResourceReceipt Receipt;
	ASSERT_TRUE(Receipt.SetFailed(Diagnostic));
	Retained = {};
	EXPECT_EQ(FormatPackageReloadDiagnostic(Receipt.GetFailure()), "First compiler failure.");
	const auto Saved = Receipt.GetFailure();
	EXPECT_EQ(Saved.ObjectPath, "/Test/Material.Material");
	auto WithSummary = Saved;
	WithSummary.Message = "Package-level explanation.";
	EXPECT_EQ(FormatPackageReloadDiagnostic(WithSummary), "Package-level explanation.");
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

TEST(FObjectLoadTimingTests, SeparatesNestedPackagesAndDeferredPostLoadWithoutDoubleCounting)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Timing/", Testing::CreateTestFixtureDirectory("ObjectLoadTiming").generic_string() + "/");
	FPackagePath A, B;
	ASSERT_TRUE(FPackagePath::TryCreate("/Timing/A", A));
	ASSERT_TRUE(FPackagePath::TryCreate("/Timing/B", B));
	static int64 Tick = 0;
	Tick = 0;
	FObjectLoadTimingSession Session(A, false, +[]() -> int64 { return Tick; }, true);
	FObjectLoadTimingSession::RecordPackage(A, 2, 3);
	FObjectLoadTimingSession::RecordPackage(B, 1, 7);
	{
		FScopedObjectLoadPhase Root(A, EObjectLoadPhase::ObjectApplication, 2, 3);
		Tick = 10;
		{
			FScopedObjectLoadPhase Serialize(A, EObjectLoadPhase::SerializeExports, 2, 3);
			Tick = 20;
			{
				FScopedObjectLoadPhase Dependency(B, EObjectLoadPhase::LoadPackage);
				Tick = 25;
				{ FScopedObjectLoadPhase Defaults(B, EObjectLoadPhase::InitDefaults, 1); Tick = 35; }
				Tick = 50;
			}
			Tick = 60;
		}
		Tick = 70;
		{ FScopedObjectLoadPhase Validate(A, EObjectLoadPhase::ValidateLoadedGraph, 2); Tick = 80; }
		Tick = 100;
		{ FScopedObjectLoadPhase DeferredPostLoad(B, EObjectLoadPhase::PostLoad, 1); Tick = 110; }
		Tick = 120;
	}
	const auto& Packages = Session.GetPackages();
	ASSERT_EQ(Packages.size(), 2u);
	const auto& Root = Packages[0].Phases[static_cast<size_t>(EObjectLoadPhase::ObjectApplication)];
	EXPECT_EQ(Root.Inclusive, 120);
	EXPECT_EQ(Root.Dependencies, 40);
	EXPECT_EQ(Root.Children, 70);
	EXPECT_EQ(Root.Objects, 2u);
	EXPECT_EQ(Root.Properties, 3u);
	EXPECT_EQ(Packages[1].Objects, 1u);
	EXPECT_EQ(Packages[1].Properties, 7u);
	int64 OwnA = 0, OwnB = 0;
	for (const auto& Phase : Packages[0].Phases) OwnA += Phase.Inclusive - Phase.Children;
	for (const auto& Phase : Packages[1].Phases) OwnB += Phase.Inclusive - Phase.Children;
	EXPECT_EQ(OwnA, 80);
	EXPECT_EQ(OwnB, 40);
	EXPECT_EQ(OwnA + OwnB, Root.Inclusive);
}

TEST(FObjectLoadTimingTests, DisabledSessionDoesNotReadClockOrRetainStatistics)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	static uint32 ClockReads = 0;
	ClockReads = 0;
	EXPECT_FALSE(Profiling::AreStartupDiagnosticsEnabled());
	const FPackagePath UnusedPath;
	{
		FObjectLoadTimingSession Session(UnusedPath, true,
			+[]() -> int64 { ++ClockReads; return 0; });
		EXPECT_FALSE(FObjectLoadTimingSession::IsActive());
		{
			FScopedObjectLoadPhase Phase(UnusedPath, EObjectLoadPhase::ObjectApplication, 1, 2);
			FObjectLoadTimingSession::RecordPackage(UnusedPath, 1, 2);
			FObjectLoadTimingSession::RecordBindingWork(UnusedPath, 3, 4);
			FObjectLoadTimingSession::RecordOverrideRestoration(UnusedPath, false,
				EOverrideRestoreFallbackReason::CustomObjectSerializer, {});
		}
		EXPECT_TRUE(Session.GetPackages().empty());
		EXPECT_EQ(Session.GetPackages().capacity(), 0u);
	}
	EXPECT_EQ(ClockReads, 0u);
	EXPECT_FALSE(FObjectLoadTimingSession::IsActive());
}

TEST(FObjectLoadTimingTests, FailureUnwindsTimingScopesAndPreservesLaterSamples)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Timing/", Testing::CreateTestFixtureDirectory("ObjectLoadTiming").generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Timing/Failure", Path));
	static int64 Tick = 0;
	Tick = 0;
	FObjectLoadTimingSession Session(Path, false, +[]() -> int64 { return Tick; }, true);
	EXPECT_THROW(( [&] {
		FScopedObjectLoadPhase Outer(Path, EObjectLoadPhase::LoadPackage);
		Tick = 10;
		FScopedObjectLoadPhase Inner(Path, EObjectLoadPhase::SerializeExports, 1, 4);
		Tick = 30;
		throw std::runtime_error("timing unwind");
	}()), std::runtime_error);
	Tick = 40;
	{ FScopedObjectLoadPhase Later(Path, EObjectLoadPhase::PostLoad, 1); Tick = 50; }
	const auto& Phases = Session.GetPackages()[0].Phases;
	EXPECT_EQ(Phases[static_cast<size_t>(EObjectLoadPhase::LoadPackage)].Inclusive, 30);
	EXPECT_EQ(Phases[static_cast<size_t>(EObjectLoadPhase::LoadPackage)].Children, 20);
	EXPECT_EQ(Phases[static_cast<size_t>(EObjectLoadPhase::PostLoad)].Inclusive, 10);
}
