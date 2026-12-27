#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialUniformExpressionTrace.h"
#include "MaterialUniformTestSupport.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialPreshaderValidation.h"
#include "Serialization/Archive.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "RenderingThread.h"
#include "MaterialResourceTestSupport.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/Material.h"
#include "Texture/Texture2D.h"
#include "Materials/MaterialExpressionIO.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Rendering/SceneInterface.h"
#include "MaterialRenderRepresentationTestFixture.h"
#include "EngineTestEnvironment.h"

TEST(FMaterialRenderRepresentationTests, SelectedMaterialOutlivesPublicationAndFailedReplacement)
{
	using namespace Durin;
	FMaterialRenderRepresentation Retained;
	uint32 Offset = 0;
	{
		auto Uniforms = MakeRenderFixture();
		FMaterialRenderRepresentation Representation;
		ASSERT_TRUE(Testing::EvaluateTestUniforms(Uniforms, Representation, {
			{FGuid{1,0,0,1}, FMaterialParameterValue::MakeVector(FVector3(0.5))},
			{FGuid{2,0,0,1}, 1.0f}}));
		Offset = MaterialUniformHeaderBytes + Uniforms->Preshader.Loads[1].Destination * sizeof(float);
		Retained = Representation;
		FMaterialUniformInputs Missing(Uniforms);
		EXPECT_FALSE(FUniformExpressionSet::Evaluate(Uniforms, Missing, Representation));
		EXPECT_FALSE(Representation.GetProgram());
		EXPECT_TRUE(Representation.GetResources().empty());
	}
	const auto Copy = Retained;
	float Value = 0;
	std::thread Reader([Copy, Offset, &Value] {
		Value = ReadFloat(Copy.GetUniformPayload(), Offset);
	});
	Reader.join();
	EXPECT_FLOAT_EQ(Value, 1.0f);
}

TEST(FMaterialRenderRepresentationTests, DefaultLayoutHasStableIdentityAndPacking)
{
	using namespace Durin;
	const auto Admitted = FUniformExpressionBuilder{}.Finalize().value();
	MaterialBuildPrivate::FScopedPreshaderAdmissions Admissions;
	const FMaterialRenderRepresentation Error;
	EXPECT_FALSE(Error.GetProgram());
	EXPECT_EQ(Error.GetLayout(), Admitted->Layout);
	EXPECT_TRUE(Error.GetLayout().Identity.Id.IsValid());
	EXPECT_EQ(Error.GetLayout().Identity.Version, CompiledMaterialRenderLayoutVersion);
	EXPECT_EQ(Error.GetLayout().OutputSlotCount(), 0u);
	EXPECT_TRUE(Error.GetLayout().Resources.empty());
	EXPECT_EQ(Admissions.Count(), 0);
	ASSERT_EQ(Error.GetUniformPayload().size(), Durin::MaterialUniformHeaderBytes);
	EXPECT_TRUE(std::ranges::all_of(Error.GetUniformPayload(),
		[](std::byte Byte) { return Byte == std::byte{0}; }));
	EXPECT_TRUE(Error.GetResources().empty());

}

TEST(FMaterialProgramIdentityTests,
	CompiledLayoutSeparatesDynamicShaderAndPipelineIdentity)
{
	auto* Base = MakeExpandedMaterial("M5FixedPathBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));

	const auto InitialProperties = Base->GetMaterialResource()->GetEffectiveProperties();
	EXPECT_EQ(
		InitialProperties.BlendMode,
		Durin::EMaterialBlendMode::Opaque);
	EXPECT_EQ(
		InitialProperties.ShadingModel,
		Durin::EMaterialShadingModel::DefaultLit);
	EXPECT_FLOAT_EQ(
		InitialProperties.OpacityMaskThreshold,
		0.333f);
	EXPECT_FALSE(InitialProperties.bTwoSided);
	EXPECT_EQ(
		InitialProperties.DepthWritePolicy,
		Durin::EMaterialDepthWritePolicy::Automatic);

	ASSERT_TRUE(Base->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.2, 0.4, 0.8)));
	const auto DynamicProperties = Base->GetMaterialResource()->GetEffectiveProperties();
	const auto DynamicMap = Durin::Testing::CaptureMaterialShaderMap(*Base);
	EXPECT_EQ(
		DynamicProperties,
		InitialProperties);
	EXPECT_EQ(
		Instance->GetMaterialResource()->GetEffectiveProperties(),
		DynamicProperties);

	Durin::FMaterialStaticProperties PipelineOnly =
		Base->GetStaticProperties();
	PipelineOnly.DepthWritePolicy =
		Durin::EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Base->SetStaticProperties(PipelineOnly));
	const auto PipelineMap = Durin::Testing::CaptureMaterialShaderMap(*Base);
	EXPECT_EQ(PipelineMap, DynamicMap);
	EXPECT_NE(Base->GetMaterialResource()->GetEffectiveProperties(), DynamicProperties);

	Durin::FMaterialStaticProperties ShaderProperties = PipelineOnly;
	ShaderProperties.BlendMode = Durin::EMaterialBlendMode::Masked;
	ShaderProperties.ShadingModel = Durin::EMaterialShadingModel::Unlit;
	ShaderProperties.OpacityMaskThreshold = 0.625f;
	ASSERT_TRUE(Base->SetStaticProperties(ShaderProperties));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	EXPECT_NE(Durin::Testing::CaptureMaterialShaderMap(*Base), PipelineMap);
	EXPECT_EQ(Instance->GetMaterialResource()->GetEffectiveProperties(), Base->GetMaterialResource()->GetEffectiveProperties());

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialProgramIdentityTests,
	DualLayerRustFixtureUsesOneCompiledLayoutAcrossIndependentInstances)
{
	using namespace Durin;
	auto [Definitions, Program] = MakeDualLayerRustFixture();
	const FGuid RustAmountId = Definitions[5].Id;
	const auto RustMaskInfo = Definitions[4].GetParameterInfo();

	auto* Root = NewObject<DMaterial>();
	auto* LightRust = NewObject<DMaterialInstanceConstant>();
	auto* HeavyRust = NewObject<DMaterialInstanceConstant>();
	Program.SetParameterDefaults(Definitions);
	ASSERT_TRUE(Program.Apply(*Root));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Root));
	ASSERT_TRUE(LightRust->SetParentEditorOnly(Root));
	ASSERT_TRUE(HeavyRust->SetParentEditorOnly(Root));
	ASSERT_TRUE(LightRust->SetScalarParameterValue(FName("RustAmount"), 0.1f));
	ASSERT_TRUE(HeavyRust->SetScalarParameterValue(FName("RustAmount"), 0.9f));
	auto HeavyMask = Definitions[4].Value;
	HeavyMask.GetTexture().TextureFallback = EMaterialTextureFallback::White;
	HeavyMask.GetTexture().SamplerSource = ESamplerSourceMode::SharedClamp;
	ASSERT_TRUE(HeavyRust->SetParameterValueByInfo(RustMaskInfo, HeavyMask));
	const auto Accepted = Root->GetGameThreadShaderMap();
	ASSERT_NE(Accepted, nullptr);
	EXPECT_EQ(Accepted->GetUniformExpressionSet().Layout.Resources.size(), 5u);
	EXPECT_EQ(Accepted->GetUniformExpressionSet().InputCount(), 7u);
	const auto MaskField = std::ranges::find(Accepted->GetUniformExpressionSet().TextureParameters,
		Definitions[4].Name.ToString(), &FMaterialTextureParameter::Id);
	ASSERT_NE(MaskField, Accepted->GetUniformExpressionSet().TextureParameters.end());
	const auto CheckRust = [&](const DMaterialInterface& Material, float Amount, EMaterialTextureFallback Fallback) {
		float Rust = 0;
		ASSERT_TRUE(Material.GetScalarParameterValue("RustAmount", Rust));
		EXPECT_FLOAT_EQ(Rust, Amount);
		EXPECT_TRUE(Testing::ReadMaterialProxy(Material, [&](const FMaterialRenderProxy& Proxy) {
			if (!Proxy.EvaluateUniformExpressions_RenderThread()) return false;
			const auto& Data = Proxy.GetUniformExpressionCache().GetRepresentation();
			EXPECT_EQ(Proxy.GetMaterialNoFallback(Proxy.GetFeatureLevel())->GetRenderingThreadShaderMap(), Accepted);
			return MaskField->ResourceIndex < Data.GetResources().size()
				&& Data.GetResources()[MaskField->ResourceIndex].Fallback == Fallback;
		}));
	};
	CheckRust(*LightRust, 0.1f, EMaterialTextureFallback::Black);
	CheckRust(*HeavyRust, 0.9f, EMaterialTextureFallback::White);
	MarkAsGarbage(HeavyRust); MarkAsGarbage(LightRust); MarkAsGarbage(Root);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDefaultMaterialTests, LoadsAndRetainsOneNeutralAuthoredProxy)
{
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	const Durin::FAssetCatalogRefreshResult Refresh =
		Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(Refresh) << (Refresh.Errors.empty()
		? "Asset catalog refresh failed without a diagnostic."
		: Durin::FormatAssetRegistryError(Refresh.Errors.front()));
	Durin::Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	auto* Default = Durin::DMaterial::GetDefaultMaterial();
	ASSERT_NE(Default, nullptr);
	EXPECT_TRUE(Default->HasAnyInternalFlags(Durin::EObjectInternalFlags::RootSet));
	{
		FMaterialTestEngine Host;
		Durin::Testing::FEngineTestEnvironment Outer(&Host);
		{
			Durin::Testing::FEngineTestEnvironment Inner(nullptr);
			EXPECT_EQ(Durin::GEngine, nullptr);
			ASSERT_TRUE(Inner.InitDefaultMaterials());
		}
		EXPECT_EQ(Durin::GEngine, &Host);
		ASSERT_EQ(Durin::DMaterial::GetDefaultMaterial(), Default);
	}
	auto* First = Default->GetRenderProxy();
	ASSERT_TRUE(First);
	EXPECT_EQ(First, Default->GetRenderProxy());

	Durin::EnqueueRenderCommand("CaptureDefaultMaterial",
		[First](Durin::FRHICommandListImmediate&) {
			const Durin::FMaterialRenderProxy* Selected = nullptr;
			const auto& Direct = First->GetMaterialWithFallback(First->GetFeatureLevel(), Selected);
			ASSERT_EQ(Selected, First);
			ASSERT_TRUE(Selected->EvaluateUniformExpressions_RenderThread());
			EXPECT_EQ(Direct.GetShadingModel(), Durin::EMaterialShadingModel::DefaultLit);
			EXPECT_FALSE(Direct.IsTwoSided());
			ASSERT_TRUE(Direct.GetRenderingThreadShaderMap());
			for (const auto Level : Durin::SupportedMaterialFeatureLevels)
			{
				if (Level > Durin::FSceneInterface::GetDefaultFeatureLevel()) continue;
				auto* Proxy = Durin::FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level);
				ASSERT_NE(Proxy, nullptr);
				const auto* Ready = Proxy->GetMaterialNoFallback(Level);
				ASSERT_NE(Ready, nullptr);
				EXPECT_EQ(Ready->GetRenderingThreadShaderMap()->GetCompilationOutput().FeatureLevel, Level);
				EXPECT_TRUE(Ready->GetRenderingThreadShaderMap()->IsCompleteDefaultSurface());
				auto Pending = Durin::FMaterialRenderProxy::Create(Level);
				Durin::Testing::InstallTestShaderMap_RenderThread(*Pending, nullptr, {}, true);
				EXPECT_EQ(Pending->GetFallback(Level), Proxy);
				EXPECT_EQ(&Pending->GetMaterialWithFallback(Level, Selected), Ready);
				ASSERT_EQ(Selected, Proxy);
				EXPECT_EQ(&Selected->GetUniformExpressionCache(), &Proxy->GetUniformExpressionCache());
				Pending->SetMaterial_RenderThread(nullptr, {});
				EXPECT_EQ(&Pending->GetMaterialWithFallback(Level, Selected), Ready);
				EXPECT_EQ(Selected, Proxy);
			}
		});
	WaitForRenderingThread();
	Defaults.Reset();
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	EXPECT_FALSE(Default->HasAnyInternalFlags(Durin::EObjectInternalFlags::RootSet));
	Durin::EnqueueRenderCommand("CheckDefaultMaterialClear", [](Durin::FRHICommandListImmediate&) {
		for (const auto Level : Durin::SupportedMaterialFeatureLevels)
			EXPECT_EQ(Durin::FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level), nullptr);
	});
	Durin::FPackagePath DefaultPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath));
	ASSERT_TRUE(Durin::UnloadPackage(DefaultPath));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	WaitForRenderingThread();
}

TEST(FDefaultMaterialTests, MissingEngineContentLeavesDefaultMaterialUnset)
{
	Durin::DMaterial::ShutdownDefaultMaterials();
	Durin::FPackagePath DefaultPath;
	if (Durin::FPackagePath::TryCreate(
			Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath))
	{
		Durin::UnloadPackage(DefaultPath);
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	const std::filesystem::path Root =
		Durin::Testing::CreateTestFixtureDirectory("MissingDefaultMaterial");
	const std::array Definitions{
		Durin::FMountPoint{
			.VirtualRoot = "/Engine/",
			.Owner = Durin::EMountOwner::Engine,
			.Root = Root,
			.bAutoScan = true,
			.bContentWritable = false}};
	Durin::Testing::FScopedMountRegistryFixture Registry(Definitions);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	EXPECT_FALSE(Durin::DMaterial::InitDefaultMaterials());
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	Durin::DMaterial::ShutdownDefaultMaterials();
}

TEST(FMaterialRenderRepresentationTests, RejectsMalformedLayoutsAtTheBoundary)
{
	using namespace Durin;
	static_assert(!std::is_default_constructible_v<FUniformExpressionSet>);
	static_assert(!std::is_copy_constructible_v<FUniformExpressionSet>);
	static_assert(!std::is_assignable_v<FMaterialShaderMapContent&, FMaterialShaderMapContent&&>);
	static_assert(!std::is_invocable_v<decltype(&FUniformExpressionSet::Evaluate),
		std::shared_ptr<const FUniformExpressionData>, const FMaterialUniformInputs&, FMaterialRenderRepresentation&>);
	FUniformExpressionData Candidate = *MakeRenderFixture();
	auto& Destination = Candidate.Preshader.Loads.front().Destination;
	const auto Program = FUniformExpressionBuilder(Candidate).FinalizeDecoded().value();
	Destination = static_cast<uint16>(4 * Candidate.Layout.OutputSlotCount());
	EXPECT_NE(Destination, Program->Preshader.Loads.front().Destination);
	EXPECT_FALSE(FUniformExpressionBuilder(Candidate).FinalizeDecoded());
	Candidate = *Program;
	++Candidate.Layout.Identity.Version;
	EXPECT_FALSE(FUniformExpressionBuilder(Candidate).FinalizeDecoded());
}

TEST(FMaterialRenderRepresentationTests, InputOrderAndLoadDestinationsAreIndependent)
{
	using namespace Durin;
	auto Uniforms = MakeRenderFixture();
	const auto Scalar = Uniforms->FindInput(FGuid{2,0,0,1}).value();
	const auto Vector = Uniforms->FindInput(FGuid{1,0,0,1}).value();
	FMaterialRenderRepresentation Data;
	FMaterialUniformInputs Values(Uniforms);
	Values.SetParameter(Vector, FVector3(.2, .4, .6));
	EXPECT_FALSE(FUniformExpressionSet::Evaluate(Uniforms, Values, Data));
	Values.SetParameter(Scalar, 0.f);
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(Uniforms, Values, Data));
	Values.SetParameter(Scalar, .35f);
	FUniformExpressionData Candidate = *Uniforms;
	Candidate.Preshader.Loads[0].Destination = 1;
	Candidate.Preshader.Loads[1].Destination = 0;
	const auto Rebound = FUniformExpressionBuilder(Candidate).FinalizeDecoded().value();
	EXPECT_FALSE(FUniformExpressionSet::Evaluate(Rebound, Values, Data));
	Values = FMaterialUniformInputs(Rebound);
	ASSERT_TRUE(Values.SetParameter(Scalar, .35f));
	ASSERT_TRUE(Values.SetParameter(Vector, FVector3(.2, .4, .6)));
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(Rebound, Values, Data));
	EXPECT_FLOAT_EQ(ReadFloat(Data.GetUniformPayload(), MaterialUniformHeaderBytes), .35f);
	EXPECT_FLOAT_EQ(ReadFloat(Data.GetUniformPayload(), MaterialUniformHeaderBytes + 4), .2f);
	std::swap(Candidate.NumericParameters[0], Candidate.NumericParameters[1]);
	std::swap(Candidate.Preshader.Loads[0].InputIndex, Candidate.Preshader.Loads[1].InputIndex);
	const auto Reordered = FUniformExpressionBuilder(Candidate).FinalizeDecoded().value();
	EXPECT_FALSE(FUniformExpressionSet::Evaluate(Reordered, Values, Data));
	EXPECT_TRUE(Testing::EvaluateTestUniforms(Reordered, Data, {{Scalar.Id, .25f}, {Vector.Id, FVector3(.5)}}));
	EXPECT_FLOAT_EQ(ReadFloat(Data.GetUniformPayload(), MaterialUniformHeaderBytes), .25f);
}

namespace
{
	auto MakeComputedCandidate() -> Durin::FUniformExpressionData
	{
		using enum Durin::EPreshaderOpcode;
		Durin::FUniformExpressionData Set = *MakeRenderFixture();
		auto& Program = Set.Preshader;
		Program.Loads = {{0, 4, 0, 3}, {1, 7, 0, 1}};
		Program.Constants = {{11, 1, {1.f}}};
		Program.Instructions = {
			{Swizzle, 3, 8, {{{7, 1}}}, 1},
			{Multiply, 3, 4, {{{4, 3}, {8, 3}}}, 2},
			{Make, 3, 8, {{{7, 1}, {11, 1}, {7, 1}}}, 3},
			{Swizzle, 3, 0, {{{4, 3}}}, 1, 6}, // zyx
			{Dot, 1, 3, {{{0, 3}, {8, 3}}}, 2}};
		Program.ScratchSlots = 2;
		return Set;
	}

	auto MakeComputedFixture() -> Durin::FUniformProgram
	{
		return Durin::FUniformExpressionBuilder(MakeComputedCandidate()).FinalizeDecoded().value();
	}

	auto PreshaderInputs(const Durin::FUniformProgram& Set, float Scale) -> Durin::FMaterialUniformInputs
	{
		using namespace Durin;
		FMaterialUniformInputs Values(Set);
		Values.SetParameter(*Set->FindInput(FGuid{1,0,0,1}), FVector3(1, 2, 3));
		Values.SetParameter(*Set->FindInput(FGuid{2,0,0,1}), Scale);
		return Values;
	}
}

TEST(FMaterialRenderRepresentationTests, ComputedInstancesShareCodeButNeverScratch)
{
	using namespace Durin;
	const auto Set = MakeComputedFixture();
	auto Check = [&](float Scale) {
		FMaterialRenderRepresentation Result;
		const auto Values = PreshaderInputs(Set, Scale);
		for (int I = 0; I < 100; ++I)
		{
			ASSERT_TRUE(FUniformExpressionSet::Evaluate(Set, Values, Result));
			const auto Bytes = Result.GetUniformPayload();
			ASSERT_EQ(Bytes.size(), MaterialUniformHeaderBytes + 16);
			const std::array<float, 4> Expected{3 * Scale, 2 * Scale, Scale, 4 * Scale * Scale + 2 * Scale};
			EXPECT_EQ(0, std::memcmp(Bytes.data() + MaterialUniformHeaderBytes, Expected.data(), sizeof(Expected)));
		}
	};
	std::thread Other(Check, .5f);
	Check(2.f);
	Other.join();

	auto Candidate = MakeComputedCandidate();
	Candidate.Preshader.Instructions[1] = {EPreshaderOpcode::Lerp, 3, 4, {{{4, 3}, {8, 3}, {7, 1}}}, 3};
	Candidate.Preshader.Instructions[3] = {EPreshaderOpcode::Cross, 3, 0, {{{4, 3}, {8, 3}}}, 2};
	const auto Mixed = FUniformExpressionBuilder(Candidate).FinalizeDecoded().value();
	FMaterialRenderRepresentation Result;
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(Mixed, PreshaderInputs(Mixed, .5f), Result));
	EXPECT_FLOAT_EQ(ReadFloat(Result.GetUniformPayload(), MaterialUniformHeaderBytes), -1.125f);
	EXPECT_FLOAT_EQ(ReadFloat(Result.GetUniformPayload(), MaterialUniformHeaderBytes + 12), 0.f);
}

TEST(FMaterialRenderRepresentationTests, LongChainReusesScratchAcrossDisjointLifetimes)
{
	using namespace Durin;
	using enum EPreshaderOpcode;
	for (const uint16 Slots : std::array<uint16, 4>{2, 32, 33, FMaterialPreshader::MaxScratchSlots})
	{
		SCOPED_TRACE(Slots);
		FUniformExpressionData Candidate = *MakeRenderFixture();
		auto& P = Candidate.Preshader;
		P.ScratchSlots = Slots;
		const auto Last = static_cast<uint16>(Slots * 4); // One output slot precedes scratch.
		const auto Scalar = static_cast<uint16>(Last + 3);
		P.Loads = {{0, Last, 0, 3}, {1, Scalar, 0, 1}};
		P.Constants = {{4, 3, {1.f, 2.f, 3.f}}};
		P.Instructions.assign(1025, {Negate, 3, Last, {{{Last, 3}}}, 1});
		P.Instructions.push_back({Dot, 1, 3, {{{Last, 3}, {4, 3}}}, 2});
		// Reuse the retired vector without disturbing the adjacent scalar.
		P.Instructions.push_back({Swizzle, 3, Last, {{{Scalar, 1}}}, 1});
		P.Instructions.push_back({Multiply, 3, 0, {{{Last, 3}, {4, 3}}}, 2});
		const auto Program = FUniformExpressionBuilder(Candidate).FinalizeDecoded();
		ASSERT_TRUE(Program);
		FMaterialRenderRepresentation Result;
		MaterialBuildPrivate::FScopedPreshaderAdmissions Admissions;
		for (const float Scale : {2.f, -.5f})
		{
			ASSERT_TRUE(FUniformExpressionSet::Evaluate(*Program, PreshaderInputs(*Program, Scale), Result));
			const std::array<float, 4> Expected{Scale, Scale * 2, Scale * 3, -14.f};
			const auto Payload = Result.GetUniformPayload();
			ASSERT_EQ(Payload.size(), MaterialUniformHeaderBytes + sizeof(Expected));
			EXPECT_EQ(std::memcmp(Payload.data() + MaterialUniformHeaderBytes, Expected.data(), sizeof(Expected)), 0);
		}
		EXPECT_EQ(Admissions.Count(), 0);
	}
}

TEST(FMaterialRenderRepresentationTests, EmptyAndDirectExecutionSkipAdmissionAndRejectInvalidValues)
{
	using namespace Durin;
	const auto Empty = std::make_shared<FMaterialShaderMap>(FUniformExpressionBuilder{}.Finalize().value());
	const auto Direct = std::make_shared<FMaterialShaderMap>(MakeRenderFixture());
	const auto& Program = Direct->GetUniformExpressionSet();
	const auto Scale = Program.FindInput(FGuid{2,0,0,1}).value();
	const auto Values = PreshaderInputs(Direct->GetUniformProgram(), .25f);
	FUniformExpressionCache Cache;
	MaterialBuildPrivate::FScopedPreshaderAdmissions Admissions;
	ASSERT_TRUE(Cache.Evaluate(Empty, FMaterialUniformInputs(Empty->GetUniformProgram())));
	EXPECT_EQ(Cache.GetRepresentation().GetUniformPayload().size(), MaterialUniformHeaderBytes);
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	const auto Retained = Cache.GetRepresentation();
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	const std::array<float, 4> Expected{1.f, 2.f, 3.f, .25f};
	ASSERT_EQ(Retained.GetUniformPayload().size(), MaterialUniformHeaderBytes + sizeof(Expected));
	EXPECT_EQ(std::memcmp(Retained.GetUniformPayload().data() + MaterialUniformHeaderBytes, Expected.data(), sizeof(Expected)), 0);
	auto Invalid = Values;
	EXPECT_FALSE(Invalid.SetParameter(Scale, FVector3(1)));
	EXPECT_FALSE(Invalid.SetParameter(Scale, std::numeric_limits<float>::infinity()));
	EXPECT_EQ(Invalid, Values);
	EXPECT_FALSE(Cache.Evaluate(Direct, FMaterialUniformInputs(Direct->GetUniformProgram())));
	EXPECT_FALSE(Cache.IsEvaluatedFor(Direct.get()));
	EXPECT_FALSE(Cache.GetRetainedUniformRange(Direct.get()).Buffer);
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	EXPECT_EQ(Cache.GetRepresentation(), Retained);
	EXPECT_EQ(Admissions.Count(), 0);
}

TEST(FMaterialRenderRepresentationTests, SnapshotsRetainProgramsAndCacheReuseRequiresTheSameMap)
{
	using namespace Durin;
	FMaterialRenderRepresentation Retained;
	std::weak_ptr<const FUniformExpressionSet> Program;
	{
		auto Map = std::make_shared<FMaterialShaderMap>(MakeRenderFixture());
		auto Copy = std::make_shared<FMaterialShaderMap>(*Map);
		const std::weak_ptr<const FMaterialShaderMap> Owner = Map;
		Program = Map->GetUniformProgram();
		const auto First = PreshaderInputs(Map->GetUniformProgram(), .25f);
		const auto Second = PreshaderInputs(Copy->GetUniformProgram(), .75f);
		FUniformExpressionCache Cache;
		FScopedUniformExpressionTrace Trace(Cache);
		ASSERT_TRUE(Cache.Evaluate(Map, First));
		Retained = Cache.GetRepresentation();
		EXPECT_EQ(Retained.GetProgram(), Map->GetUniformProgram().get());
		Cache.InvalidateResources();
		EXPECT_TRUE(Cache.IsEvaluatedFor(Map.get()));
		EXPECT_FALSE(Cache.IsEvaluatedFor(Copy.get()));
		ASSERT_TRUE(Cache.Evaluate(Map, First));
		EXPECT_EQ(Trace.Executions, 1u);
		ASSERT_TRUE(Cache.Evaluate(Copy, Second));
		EXPECT_EQ(Trace.Executions, 2u);
		EXPECT_EQ(Trace.Rebindings, 0u);
		EXPECT_NE(Cache.GetRepresentation(), Retained);
		ASSERT_TRUE(Cache.Evaluate(Map, First));
		EXPECT_EQ(Trace.Executions, 3u);
		EXPECT_EQ(Cache.GetRepresentation(), Retained);
		Map.reset();
		EXPECT_TRUE(Owner.expired());
	}
	EXPECT_FALSE(Program.expired());
	EXPECT_FLOAT_EQ(ReadFloat(Retained.GetUniformPayload(), MaterialUniformHeaderBytes + 12), .25f);
	Retained = {};
	EXPECT_TRUE(Program.expired());
}

TEST(FMaterialRenderRepresentationTests, CacheTracksProgramAndRecoversAfterArithmeticFailure)
{
	using namespace Durin;
	auto Direct = std::make_shared<FMaterialShaderMap>(MakeRenderFixture());
	auto Computed = std::make_shared<FMaterialShaderMap>(MakeComputedFixture());
	ASSERT_EQ(Direct->GetUniformExpressionSet().Layout, Computed->GetUniformExpressionSet().Layout);
	const auto Values = PreshaderInputs(Direct->GetUniformProgram(), 2.f);
	FUniformExpressionCache Cache;
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	const auto First = Cache.GetRepresentation();
	const auto Absent = std::make_shared<FMaterialShaderMap>();
	EXPECT_FALSE(Cache.Evaluate(Absent, Values));
	EXPECT_FALSE(Cache.IsEvaluatedFor(Direct.get()));
	EXPECT_FALSE(FMaterialShaderMap::Register(Absent));
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	ASSERT_TRUE(Cache.Evaluate(Computed, PreshaderInputs(Computed->GetUniformProgram(), 2.f)));
	EXPECT_NE(First, Cache.GetRepresentation());
	EXPECT_TRUE(Cache.IsEvaluatedFor(Computed.get()));
	EXPECT_FALSE(Cache.IsUpToDate(Computed.get()));
	const auto Retained = Cache.GetRepresentation();
	Cache.InvalidateUniformExpressionCache();
	EXPECT_FALSE(Cache.Evaluate(Computed, PreshaderInputs(Computed->GetUniformProgram(), 1.e30f)));
	EXPECT_FALSE(Cache.IsEvaluatedFor(Computed.get()));
	EXPECT_FALSE(Cache.IsUpToDate(Computed.get()));
	EXPECT_FALSE(Cache.GetRetainedUniformRange(Computed.get()).Buffer);
	EXPECT_FALSE(Cache.GetRepresentation().GetProgram());
	EXPECT_FLOAT_EQ(ReadFloat(Retained.GetUniformPayload(), MaterialUniformHeaderBytes), 6.f);
	ASSERT_TRUE(Cache.Evaluate(Computed, PreshaderInputs(Computed->GetUniformProgram(), 2.f)));
	EXPECT_EQ(Retained, Cache.GetRepresentation());
}

TEST(FMaterialRenderRepresentationTests, RejectsInvalidPreshaderRecordsAndBounds)
{
	using namespace Durin;
	const auto Reject = [](auto Mutate) {
		auto Candidate = MakeComputedCandidate();
		Mutate(Candidate.Preshader);
		EXPECT_FALSE(FUniformExpressionBuilder(Candidate).FinalizeDecoded());
	};
	Reject([](auto& P) { P.Loads[1].InputIndex = 0; });
	Reject([](auto& P) { P.Loads[0].FirstLane = 1; });
	Reject([](auto& P) { P.OutputWidths.front() = 3; });
	Reject([](auto& P) { P.Instructions[0].Sources[0].Offset = 8; }); // unwritten
	Reject([](auto& P) { P.Instructions[1].Sources[0] = {5, 3}; }); // merges two owners
	Reject([](auto& P) { P.Instructions[1].Destination = 6; }); // crosses slot boundary
	Reject([](auto& P) { P.Instructions[2].Destination = 11; });
	Reject([](auto& P) { P.Constants[0].Destination = 4; });
	Reject([](auto& P) { P.Constants[0].Width = 5; });
	Reject([](auto& P) { P.Constants[0].Value[0] = std::numeric_limits<float>::infinity(); });
	Reject([](auto& P) { P.Constants[0].Value[2] = 3; });
	Reject([](auto& P) { P.Instructions[0].Swizzle = 1; });
	Reject([](auto& P) { P.Instructions[1].Op = static_cast<EPreshaderOpcode>(255); });
	Reject([](auto& P) { P.Instructions[1].Width = 2; });
	Reject([](auto& P) { P.Instructions[1].Arity = 4; });
	Reject([](auto& P) { P.Instructions[1].Sources[1].Offset = 7; });
	Reject([](auto& P) { P.Instructions[1].Sources[1].Offset = UINT16_MAX; });
	Reject([](auto& P) { P.Instructions[2].Sources[0].Offset = 2; });
	Reject([](auto& P) { P.Instructions.back().Destination = 0; });
	Reject([](auto& P) { P.Instructions.pop_back(); });
	Reject([](auto& P) { P.ScratchSlots = UINT16_MAX; });
	auto Large = MakeComputedCandidate();
	Large.Layout.UniformPayloadSize = MaterialRenderMaxUniformPayloadBytes + 16;
	EXPECT_FALSE(FUniformExpressionBuilder(Large).FinalizeDecoded());
}

TEST(FMaterialRenderRepresentationTests, PreshaderEnvelopeLimitsBeforeAllocation)
{
	using namespace Durin;
	using P = FMaterialPreshader;
	EXPECT_TRUE(P::Fits(MaterialMaxParameterDefinitionCount, 0, 0, 0, 0));
	EXPECT_FALSE(P::Fits(MaterialMaxParameterDefinitionCount + 1, 0, 0, 0, 0));
	EXPECT_TRUE(P::Fits(0, P::MaxConstants, 0, 0, 0));
	EXPECT_FALSE(P::Fits(0, P::MaxConstants + 1, 0, 0, 0));
	EXPECT_TRUE(P::Fits(0, 0, 0, P::MaxScratchSlots, 0));
	EXPECT_FALSE(P::Fits(0, 0, 0, P::MaxScratchSlots + 1, 0));
	EXPECT_TRUE(P::Fits(0, 0, 0, 0, P::MaxOutputs));
	EXPECT_FALSE(P::Fits(0, 0, 0, 0, P::MaxOutputs + 1));

	EXPECT_TRUE(P::Fits(0, 0, P::MaxInstructions, 0, 0));
	EXPECT_FALSE(P::Fits(0, 0, P::MaxInstructions + 1, 0, 0));
	constexpr size_t Ops = P::MaxInstructions;
	static_assert(10 + P::RecordBytes(1, 0, Ops, 0) == P::MaxSerializedBytes);
	EXPECT_TRUE(P::Fits(1, 0, Ops, 0, 0));
	EXPECT_FALSE(P::Fits(1, 0, Ops, 0, 1));
	P Program;
	Program.Loads.resize(1);
	Program.Instructions.resize(Ops);
	FByteBuffer Bytes;
	FCanonicalMemoryWriter Writer(Bytes, EArchivePurpose::CookedPayload);
	Program.Serialize(Writer);
	ASSERT_FALSE(Writer.IsError());
	ASSERT_EQ(Bytes.size(), P::MaxSerializedBytes);
	FCanonicalMemoryReader Reader(Bytes, EArchivePurpose::CookedPayload);
	P Restored;
	Restored.Serialize(Reader);
	ASSERT_TRUE(RequireArchiveEnd(Reader));
	EXPECT_EQ(Program, Restored);

	// One additional width byte, with a complete body, must fail on counts alone.
	Bytes[8] = std::byte{1};
	Bytes.push_back(std::byte{});
	FCanonicalMemoryReader Oversize(Bytes, EArchivePurpose::CookedPayload);
	P Rejected;
	Rejected.Serialize(Oversize);
	EXPECT_TRUE(Oversize.IsError());
	EXPECT_TRUE(Rejected.Instructions.empty());
	EXPECT_TRUE(Rejected.Loads.empty());
	EXPECT_TRUE(Rejected.OutputWidths.empty());
}

TEST(FMaterialRenderRepresentationTests, AdmissionTracksOwnershipWithoutImposingAllocatorLiveness)
{
	using namespace Durin;
	auto Candidate = MakeComputedCandidate();
	auto& P = Candidate.Preshader;
	// The extra constant dies unread when its range is reused. The last slot stays unused.
	P.ScratchSlots = 4;
	P.Constants.push_back({12, 3, {1, 2, 3}});
	P.Instructions.insert(P.Instructions.begin(), {EPreshaderOpcode::Swizzle, 3, 12, {{{4, 3}}}, 1, 36});
	P.Instructions[2].Sources[0] = {12, 3};
	const auto Program = FUniformExpressionBuilder(Candidate).FinalizeDecoded();
	ASSERT_TRUE(Program);
	FMaterialRenderRepresentation Actual, Reference;
	const auto Values = PreshaderInputs(*Program, 2.f);
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(*Program, Values, Actual));
	const auto Default = MakeComputedFixture();
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(Default, PreshaderInputs(Default, 2.f), Reference));
	EXPECT_EQ(Actual, Reference);

	// Overwriting lane 12 invalidates the whole old value, including lane 13.
	P.Constants.push_back({12, 1, {1.f}});
	P.Instructions.front().Sources[0] = {13, 1};
	P.Instructions.front().Swizzle = 0;
	EXPECT_FALSE(FUniformExpressionBuilder(Candidate).FinalizeDecoded());
}

TEST(FMaterialRenderRepresentationTests, CookedPreshaderRejectsEveryTruncatedPrefix)
{
	using namespace Durin;
	auto Fixture = MakeComputedCandidate();
	FByteBuffer Bytes;
	FCanonicalMemoryWriter Writer(Bytes, EArchivePurpose::CookedPayload);
	Fixture.Preshader.Serialize(Writer);
	ASSERT_FALSE(Writer.IsError());
	ASSERT_EQ(Bytes.size(), 10 + 1 + 2 * 6 + 19 + 5 * 18);
	for (size_t End = 0; End < Bytes.size(); ++End)
	{
		FCanonicalMemoryReader Reader(FByteView(Bytes).first(End), EArchivePurpose::CookedPayload);
		FMaterialPreshader Partial;
		Partial.Serialize(Reader);
		ASSERT_TRUE(Reader.IsError()) << End;
		EXPECT_TRUE(Partial.Loads.empty() && Partial.Constants.empty() && Partial.Instructions.empty()
			&& Partial.OutputWidths.empty()) << End;
	}
	FCanonicalMemoryReader Reader(Bytes, EArchivePurpose::CookedPayload);
	FUniformExpressionData Restored = *MakeRenderFixture();
	Restored.Preshader.Serialize(Reader);
	ASSERT_TRUE(RequireArchiveEnd(Reader));
	ASSERT_TRUE(FUniformExpressionBuilder(Restored).FinalizeDecoded());
	EXPECT_EQ(Restored.Preshader, Fixture.Preshader);
	for (size_t Field = 0; Field < 5; ++Field)
	{
		auto Bad = Bytes;
		Bad[Field * 2] = Bad[Field * 2 + 1] = std::byte{0xff};
		FCanonicalMemoryReader Invalid(Bad, EArchivePurpose::CookedPayload);
		FMaterialPreshader Program;
		Program.Serialize(Invalid);
		EXPECT_TRUE(Invalid.IsError());
		EXPECT_TRUE(Program.Loads.empty());
		EXPECT_TRUE(Program.Constants.empty());
		EXPECT_TRUE(Program.Instructions.empty());
	}
}

TEST(FMaterialRenderRepresentationTests, RejectingNonFiniteInputPreservesAuthoredRoughness)
{
	Durin::DMaterial* Material = MakeExpandedMaterial("CanonicalPBRMaterial");
	ASSERT_TRUE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(), 2.5f));

	EXPECT_FALSE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(),
		std::numeric_limits<float>::quiet_NaN()));
	float Roughness = 0;
	ASSERT_TRUE(Material->GetScalarParameterValue("Roughness", Roughness));
	EXPECT_FLOAT_EQ(Roughness, 2.5f);

	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderRepresentationTests, CompiledLayoutPreservesTypedValuesAndSampling)
{
	using namespace Durin;
	const FGuid UV = FGuid::NewGuid(), Tint = FGuid::NewGuid(), Texture = FGuid::NewGuid();
	const std::array<FMaterialCompilerParameterDeclaration, 3> Parameters{{
		{UV, EMaterialParameterType::Vector2}, {Tint, EMaterialParameterType::Vector4},
		{Texture, EMaterialParameterType::Texture}}};
	auto Builder = FUniformExpressionBuilder::DeclareInputs(Parameters).value();
	Builder.AddLoad({1, Builder.AllocateOutput(4).value(), 0, 4});
	Builder.AddLoad({0, Builder.AllocateOutput(2).value(), 0, 2});
	const auto Compiled = std::move(Builder).Finalize().value();
	ASSERT_TRUE(Compiled);
	FMaterialRenderRepresentation Representation;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Compiled, Representation, {
		{UV, FMaterialParameterValue::MakeVector2(FVector2(2.0, 3.0))},
		{Tint, FMaterialParameterValue::MakeVector4(FVector4(0.1, 0.2, 0.3, 0.4))},
		{Texture, FMaterialParameterValue::MakeTexture(nullptr, ESamplerSourceMode::SharedClamp, EMaterialTextureFallback::FlatRGNormal)}}));
	EXPECT_EQ(Representation.GetLayout().Identity, Compiled->Layout.Identity);
	ASSERT_EQ(Representation.GetResources().size(), 1u);
	EXPECT_FALSE(Representation.GetResources()[0].Sampler);
	EXPECT_EQ(Representation.GetResources()[0].Fallback, EMaterialTextureFallback::FlatRGNormal);
	const auto UVOffset = MaterialUniformHeaderBytes + 16;
	const auto TintOffset = MaterialUniformHeaderBytes;
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), UVOffset), 2.0f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), UVOffset + 4), 3.0f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), UVOffset + 8), 0.0f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), TintOffset + 12), 0.4f);
	EXPECT_TRUE(std::ranges::all_of(Representation.GetUniformPayload().first(MaterialUniformHeaderBytes),
		[](std::byte Byte) { return Byte == std::byte{}; }));
	EXPECT_FALSE(Testing::EvaluateTestUniforms(Compiled, Representation, {
		{UV, FVector2(0)}, {Tint, FVector4(0)}, {Texture, FMaterialParameterValue::MakeTexture(nullptr, {}, static_cast<EMaterialTextureFallback>(255))}}));
	EXPECT_FALSE(Testing::EvaluateTestUniforms(Compiled, Representation, {
		{UV, FVector2(0)}, {Tint, FVector4(0)}, {Texture, FMaterialParameterValue::MakeTextureCube(nullptr)}}));
	const auto Cube = FUniformExpressionBuilder::DeclareInputs(std::array{FMaterialCompilerParameterDeclaration{
		Texture, EMaterialParameterType::Texture, EMaterialTextureDimension::TextureCube}}).value().Finalize().value();
	ASSERT_TRUE(Cube);
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Cube, Representation, {}));
	ASSERT_EQ(Representation.GetResources().size(), 1u);
	EXPECT_EQ(Representation.GetResources()[0].Dimension, EMaterialTextureDimension::TextureCube);
	EXPECT_EQ(Representation.GetResources()[0].Fallback, EMaterialTextureFallback::White);
	const auto Empty = FUniformExpressionBuilder{}.Finalize().value();
	ASSERT_TRUE(Empty);
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Empty, Representation, {}));
	EXPECT_TRUE(Representation.GetResources().empty());
	EXPECT_EQ(Representation.GetUniformPayload().size(), MaterialUniformHeaderBytes);
}

TEST(FMaterialRenderRepresentationTests, TextureSamplingOverridesChangePayloadWithoutRecompiling)
{
	using namespace Durin;
	auto* Root = NewObject<DMaterial>();
	auto* Child = NewObject<DMaterialInstanceConstant>();
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid(); Definition.Name = FName("IndependentTexture");
	Definition.DisplayName = "Independent Texture"; Definition.Type = EMaterialParameterType::Texture;
	Definition.Value = FMaterialParameterValue::MakeTexture(nullptr);
	Definition.Value.GetTexture().SamplerSource = ESamplerSourceMode::SharedClamp;
	Definition.Value.GetTexture().TextureFallback = EMaterialTextureFallback::FlatRGNormal;
	Testing::FTestMaterialExpressionGraph Graph;
	const std::array Definitions{Definition};
	const auto Add = [&](auto Opcode, EMaterialProgramValueType Type,
		std::vector<FMaterialExpressionInput> Inputs = {}, FGuid Id = {}) {
		return Testing::MakeLink(Graph.Add(Opcode, Type, std::move(Inputs), Id, {}, Definitions));
	};
	const auto Texture = Add(MIR::EParameter::TextureParameter, EMaterialProgramValueType::Texture2D, {}, Definition.Id);
	const auto UV = Add(MIR::EValueKind::Constant, EMaterialProgramValueType::Float2);
	const auto Sample = Add(MIR::ETexture::TextureSample2D, EMaterialProgramValueType::Float4, {Texture, UV});
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = Add(MIR::EValueKind::Swizzle, EMaterialProgramValueType::Float3, {Sample});
	ASSERT_TRUE(Graph.Apply(*Root));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Root));
	ASSERT_TRUE(Child->SetParentEditorOnly(Root));
	const auto Accepted = Root->GetGameThreadShaderMap();
	ASSERT_NE(Accepted, nullptr);
	ASSERT_EQ(Accepted->GetUniformExpressionSet().Layout.Identity.Version, CompiledMaterialRenderLayoutVersion);
	const auto ChildAccepted = Child->GetGameThreadShaderMap();
	ASSERT_TRUE(ChildAccepted);
	EXPECT_EQ(ChildAccepted, Accepted);
	const auto ReadFallback = [&] {
		return Testing::ReadMaterialProxy(*Child, [](const FMaterialRenderProxy& Proxy) -> std::optional<EMaterialTextureFallback> {
			if (!Proxy.EvaluateUniformExpressions_RenderThread()) return {};
			const auto Resources = Proxy.GetUniformExpressionCache().GetRepresentation().GetResources();
			if (Resources.size() != 1) return {};
			return Resources.front().Fallback;
		});
	};
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.Value.GetTexture().SamplerSource);
	EXPECT_EQ(ReadFallback(), EMaterialTextureFallback::FlatRGNormal);
	auto Value = Definition.Value;
	Value.GetTexture().SamplerSource = ESamplerSourceMode::SharedWrap;
	Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
	ASSERT_TRUE(Child->SetParameterValueByInfo(Definition.GetParameterInfo(), Value));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(ReadFallback(), EMaterialTextureFallback::Black);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(*Child), ChildAccepted);
	ASSERT_TRUE(Root->SetParameterValueByInfo(Definition.GetParameterInfo(), Value));
	EXPECT_EQ(Root->GetGameThreadShaderMap(), Accepted);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(*Root)->ShaderMapId, Accepted->ShaderMapId);
	ASSERT_TRUE(Child->ClearParameterValueByInfo(Definition.GetParameterInfo()));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Definition.GetParameterInfo(), Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(ReadFallback(), EMaterialTextureFallback::Black);
	MarkAsGarbage(Child); MarkAsGarbage(Root); CollectGarbage(Durin::EObjectFlags::Standalone);
}
