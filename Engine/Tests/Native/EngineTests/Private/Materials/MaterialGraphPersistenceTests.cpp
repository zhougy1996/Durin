#include "NativePropertyControlTestSupport.h"
#include "DObject/Package.h"
#include "MaterialGraphPinTestSupport.h"
#include "MaterialGraph.h"
#include "DObject/PackageFormat.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCustomVersion.h"
#include "Graph/MaterialEditorPreviewParameter.h"
#include "Graph/MaterialGraphInteraction.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Asset/OfflinePreparation.h"
#include "Graph/MaterialEditingOperations.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "MaterialGraphTestSupport.h"
#include "MaterialResourceTestSupport.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "Widgets/MaterialEditingSession.h"

TEST(FMaterialGraphPersistenceTests, HiddenRootDefaultResetRetainsLiteralAndHistory)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Pin = EMaterialProperty::MP_Roughness;
	auto* Root = Graph->GetRootNode();
	ASSERT_TRUE(Root);
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	ASSERT_TRUE(Testing::InputView(*Graph, Pin));
	EXPECT_FALSE(Testing::InputView(*Graph, Pin)->bActive);
	const auto Hidden = Material->GetExpressionInputDescription(EMaterialProperty::MP_Roughness);
	ASSERT_TRUE(Hidden && Hidden->Numeric);
	EXPECT_EQ(Material->GetExpressionInputForProperty(EMaterialProperty::MP_Roughness), &Hidden->Numeric->Connection);
	EXPECT_TRUE(Testing::InputView(*Graph, EMaterialProperty::MP_MaterialAttributes)->bActive);
	EXPECT_FALSE(Material->GetExpressionInputDescription(static_cast<EMaterialProperty>(254)));
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_MaterialAttributes), std::nullopt);
	EXPECT_EQ(Material->GetNumericInputForProperty(static_cast<EMaterialProperty>(254)), std::nullopt);
	Tests::FTestEditorTransactorOwner History;
	const FMaterialInputDefault Value{.Kind = EMaterialInputDefaultKind::Literal, .Literal = {.X = .625f}};
	ASSERT_TRUE(Root->PinDefaultValueChanged(Testing::ResolvePin(*Root, Pin), Value));
	ASSERT_TRUE(Root->SetPinUseConstant(Testing::ResolvePin(*Root, Pin), false));
	const auto Input = *Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness);
	EXPECT_FALSE(Input.UseConstant);
	EXPECT_TRUE(std::ranges::equal(Input.Constant, std::array{.625f}));
	ASSERT_TRUE(History->Undo());
	EXPECT_TRUE(Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->UseConstant);
	ASSERT_TRUE(History->Redo());
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, false, false));
	const auto* Restored = Testing::InputView(*Graph, Pin);
	ASSERT_TRUE(Restored);
	EXPECT_FALSE(Restored->bUseConstant);
	EXPECT_EQ(Restored->RetainedConstant, Value);
}

TEST(FMaterialGraphPersistenceTests, CustomDataReadsPreserveComponentCountsAcrossReload)
{
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/CustomDataWidth/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CustomDataWidth/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Primitive = Testing::MakeGraphExpression<DMaterialExpressionPrimitiveCustomData>();
	auto Instance = Testing::MakeGraphExpression<DMaterialExpressionInstanceCustomData>();
	Primitive->ComponentCount = 3;
	Instance->ComponentCount = 2;
	const auto PrimitiveId = Primitive->Id;
	const auto InstanceId = Instance->Id;
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Primitive.Get(), Instance.Get()}, {}));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Material);
	const auto& Expressions = Material->GetExpressionCollection().Expressions;
	const auto* LoadedPrimitive = Cast<DMaterialExpressionPrimitiveCustomData>(FindMaterialExpression(Expressions, PrimitiveId));
	const auto* LoadedInstance = Cast<DMaterialExpressionInstanceCustomData>(FindMaterialExpression(Expressions, InstanceId));
	ASSERT_TRUE(LoadedPrimitive && LoadedInstance);
	EXPECT_EQ(LoadedPrimitive->ComponentCount, 3u);
	EXPECT_EQ(LoadedInstance->ComponentCount, 2u);
	EXPECT_EQ(LoadedPrimitive->GetOutputValueType(0), Type::Float3);
	EXPECT_EQ(LoadedInstance->GetOutputValueType(0), Type::Float2);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST(FMaterialGraphPersistenceTests, UnaryInputsPreserveVectorDefaultsAcrossReload)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/UnaryDefaults/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/UnaryDefaults/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Negate = Testing::MakeGraphExpression<DMaterialExpressionNegate>();
	auto Interpolator = Testing::MakeGraphExpression<DMaterialExpressionVertexInterpolator>();
	Negate->Input.SetConstant({1, 2});
	Interpolator->Input.SetConstant({3, 4, 5});
	const auto NegateId = Negate->Id;
	const auto InterpolatorId = Interpolator->Id;
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Negate.Get(), Interpolator.Get()}, {}));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Material);
	const auto& Expressions = Material->GetExpressionCollection().Expressions;
	auto* LoadedNegate = Cast<DMaterialExpressionNegate>(FindMaterialExpression(Expressions, NegateId));
	auto* LoadedInterpolator = Cast<DMaterialExpressionVertexInterpolator>(FindMaterialExpression(Expressions, InterpolatorId));
	ASSERT_TRUE(LoadedNegate && LoadedInterpolator);
	EXPECT_EQ(LoadedNegate->Input.Constant, (std::vector<float>{1, 2}));
	EXPECT_EQ(LoadedInterpolator->Input.Constant, (std::vector<float>{3, 4, 5}));
	EXPECT_EQ(LoadedNegate->GetOutputValueType(0), Type::Float2);
	EXPECT_EQ(LoadedInterpolator->GetOutputValueType(0), Type::Float3);
	const auto Built = MIR::BuildGraph(std::array<DMaterialExpression*, 2>{LoadedNegate, LoadedInterpolator},
		std::array{FMaterialExpressionInput{LoadedNegate}, FMaterialExpressionInput{LoadedInterpolator}});
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.IR.Nodes.at(Built.Roots.at(0)).ResultType, Type::Float2);
	EXPECT_EQ(Built.IR.Nodes.at(Built.Roots.at(1)).ResultType, Type::Float3);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST(FMaterialGraphPersistenceTests, ReopenedArithmeticDerivesWidthFromOperands)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/ArithmeticWidth/", Testing::GetTestWorkDirectory().generic_string() + "/");
	const auto RoundTrip = []<class T>(const char* PackageName, MIR::EOperator Op) {
		SCOPED_TRACE(PackageName);
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(PackageName, Path));
		DMaterial* Material = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		auto Expression = Testing::MakeGraphExpression<T>();

		const auto Id = Expression->Id;
		FMaterialRootInputs Inputs;
		Inputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Expression.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Expression.Get()}, Inputs));
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
		ASSERT_TRUE(UnloadPackage(Path));
		Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
		ASSERT_TRUE(Material);
		const auto* Loaded = Cast<T>(FindMaterialExpression(Material->GetExpressionCollection().Expressions, Id));
		ASSERT_TRUE(Loaded);
		EXPECT_EQ(Loaded->GetClass()->FindPropertyByName("ResultType"), nullptr);
		EXPECT_EQ(Loaded->GetOutputValueType(0), EMaterialProgramValueType::Float);
		const auto Capture = SnapshotMaterialCompilerInput(*Material, {.CompilerIdentity = "ArithmeticWidth"});
		ASSERT_TRUE(Capture);
		const auto& IR = Capture.Snapshot->Input.IR;
		const auto& Root = IR.GetAttribute(EMaterialProperty::MP_EmissiveColor);
		ASSERT_TRUE(Root.bExpression);
		const auto& Broadcast = IR.Nodes.at(Root.ExpressionIndex);
		ASSERT_TRUE(MIR::Matches(Broadcast.GetInstruction(), MIR::EComposite::Splat3));
		const auto& Operator = IR.Nodes.at(Broadcast.Inputs.front());
		EXPECT_TRUE(MIR::Matches(Operator.GetInstruction(), Op));
		EXPECT_EQ(Operator.ResultType, EMaterialProgramValueType::Float);
		ASSERT_TRUE(UnloadPackage(Path));
	};
	RoundTrip.operator()<DMaterialExpressionLerp>("/ArithmeticWidth/Lerp", MIR::EOperator::Lerp);
	RoundTrip.operator()<DMaterialExpressionAdd>("/ArithmeticWidth/Add", MIR::EOperator::Add);
	RoundTrip.operator()<DMaterialExpressionSubtract>("/ArithmeticWidth/Subtract", MIR::EOperator::Subtract);
	RoundTrip.operator()<DMaterialExpressionMultiply>("/ArithmeticWidth/Multiply", MIR::EOperator::Multiply);
	RoundTrip.operator()<DMaterialExpressionDivide>("/ArithmeticWidth/Divide", MIR::EOperator::Divide);
	RoundTrip.operator()<DMaterialExpressionMinimum>("/ArithmeticWidth/Minimum", MIR::EOperator::Minimum);
	RoundTrip.operator()<DMaterialExpressionMaximum>("/ArithmeticWidth/Maximum", MIR::EOperator::Maximum);
	RoundTrip.operator()<DMaterialExpressionOneMinus>("/ArithmeticWidth/OneMinus", MIR::EOperator::OneMinus);
}

TEST(FMaterialGraphPersistenceTests, DisconnectedNormalIgnoresRetainedConstantAcrossReload)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/NormalRoot/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/NormalRoot/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Property = EMaterialProperty::MP_Normal;
	const auto Pin = Property;
	const FMaterialProgramLiteral Flat{0.f, 0.f, 1.f};
	auto Normal = Testing::MakeGraphExpression<DMaterialExpressionVector3Constant>();
	Normal->Value = FVector3(0.f, 1.f, 0.f);
	Normal->bTangentSpaceNormal = true;
	FMaterialRootInputs Inputs;
	Inputs.Get(Property).SetConstant({1.f, 0.f, 0.f});
	Inputs.Get(Property).Connection = {Normal.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Normal.Get()}, Inputs));
	const auto CheckNormal = [&](bool Connected) {
		const auto Capture = SnapshotMaterialCompilerInput(*Material, {.CompilerIdentity = "NormalRoot"});
		ASSERT_TRUE(Capture);
		const auto& IR = Capture.Snapshot->Input.IR;
		const auto& Root = IR.GetAttribute(Property);
		ASSERT_EQ(Root.bExpression, Connected);
		if (Connected) EXPECT_EQ(IR.Nodes.at(Root.ExpressionIndex).GetLiteral(), (FMaterialProgramLiteral{0.f, 1.f, 0.f}));
		else EXPECT_EQ(Root.Literal, Flat);
	};
	{
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		Tests::FTestEditorTransactorOwner History;
		CheckNormal(true);
		EXPECT_FALSE(Graph->GetRootNode()->InlineInputNode(Testing::ResolvePin(*Graph->GetRootNode(), Pin)));
		ASSERT_TRUE(Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, Pin)));
		CheckNormal(false);
		ASSERT_TRUE(History->Undo());
		CheckNormal(true);
		ASSERT_TRUE(History->Redo());
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
	}
	ASSERT_TRUE(UnloadPackage(Path));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Material);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	CheckNormal(false);
	const auto Stored = *Material->GetNumericInputForProperty(Property);
	EXPECT_TRUE(Stored.UseConstant);
	EXPECT_TRUE(std::ranges::equal(Stored.Constant, std::array{1.f, 0.f, 0.f}));
	{
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		const auto* View = Testing::InputView(*Graph, Pin);
		ASSERT_TRUE(View);
		EXPECT_FALSE(View->bSupportsConstant);
		EXPECT_EQ(View->InlineDefault.Literal, Flat);
		auto* Root = Graph->GetRootNode();
		EXPECT_FALSE(Root->SetPinUseConstant(Testing::ResolvePin(*Root, Pin), false, false));
		EXPECT_FALSE(Root->PinDefaultValueChanged(Testing::ResolvePin(*Root, Pin), View->InlineDefault, false));
		ASSERT_TRUE(Root->ExtractInputDefault(Testing::ResolvePin(*Root, Pin), false));
		const auto* Extracted = Cast<DMaterialExpressionVector3Constant>(Material->GetExpressionInputForProperty(Property)->Expression.Get());
		ASSERT_TRUE(Extracted);
		EXPECT_FALSE(Extracted->bTangentSpaceNormal);
		EXPECT_EQ(Extracted->Value, FVector3(0, 0, 1));
	}
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FMaterialGraphPersistenceTests, MixedRootAndExpressionMovementReplaysWithPropertyEditsAndReload)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/RootMove/", Testing::GetTestWorkDirectory().generic_string() + "/");
	for (bool MoveFirst : {false, true})
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(MoveFirst ? "/RootMove/LayoutFirst" : "/RootMove/PropertyFirst", Path));
		DMaterial* Material = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		const auto Key = EMaterialProperty::MP_Roughness;
		FGuid Scalar;
		{
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
			auto Created = Testing::CreateGraphConstant(*Graph, .75f, 40, 60);
			ASSERT_TRUE(Created);
			Scalar = *Created;
			const auto Initial = Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Capture();
			const auto InitialPosition = Material->GetRootPosition();
			ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Key, FMaterialProgramLink{Scalar}, true, false));
			EXPECT_EQ(Testing::InputView(*Graph, Key)->Link.SourceNodeId, Scalar);
			ASSERT_TRUE(Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, Key), false));
			EXPECT_EQ(*Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness), Initial);
			ASSERT_TRUE(SavePackage(Material->GetPackage()));
			Tests::FTestEditorTransactorOwner History;
			const std::array Moves{FMaterialGraphNodePosition{EMaterialGraphEndpoint::MaterialRoot, 600, -80},
				FMaterialGraphNodePosition{Scalar, 300, 160}};
			const auto Move = [&] {
				const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
				std::vector<FMaterialGraphChangeSet> Changes;
				const auto Handle = Material->GetGraphChanges().Subscribe(*Material, [&](const auto& Change) { Changes.push_back(Change); });
				const bool Moved = Graph->MoveSelection(Moves);
				Material->GetGraphChanges().Unsubscribe(Handle);
				ASSERT_TRUE(Moved);
				ASSERT_EQ(Changes.size(), 1u);
				EXPECT_TRUE(Changes.front().Has(EMaterialGraphChange::RootPosition));
				ASSERT_EQ(Changes.front().Nodes.size(), 1u);
				EXPECT_EQ(Changes.front().Nodes.front().NodeId, Scalar);
				EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
			};
			{
				FScopedTransaction Transaction("Edit root and move selection");
				if (MoveFirst) Move();
				ASSERT_TRUE(Graph->GetRootNode()->PinDefaultValueChanged(Testing::ResolvePin(*Graph->GetRootNode(), Key), {.Kind = EMaterialInputDefaultKind::Literal, .Literal = {.X = .375f}}));
				ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Key, FMaterialProgramLink{Scalar}));
				if (!MoveFirst) Move();
			}
			ASSERT_EQ(History->GetQueueLength(), 1u);
			ASSERT_TRUE(History->Undo());
			EXPECT_EQ(Material->GetRootPosition(), InitialPosition);
			EXPECT_EQ(Graph->FindNode(Scalar)->GetView().Presentation.X, 40);
			EXPECT_EQ(*Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness), Initial);
			EXPECT_FALSE(Material->GetPackage()->IsDirty());
			ASSERT_TRUE(History->Redo());
			ASSERT_TRUE(Testing::InputView(*Graph, Key));
			EXPECT_EQ(Testing::InputView(*Graph, Key)->Link.SourceNodeId, Scalar);
			ASSERT_TRUE(Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, Key)));
			EXPECT_TRUE(Testing::InputView(*Graph, Key)->bUseConstant);
			EXPECT_FLOAT_EQ(Testing::InputView(*Graph, Key)->InlineDefault.Literal.X, .375f);
			ASSERT_TRUE(History->Undo());
			ASSERT_TRUE(SavePackage(Material->GetPackage()));
		}
		ASSERT_TRUE(UnloadPackage(Path));
		Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
		ASSERT_TRUE(Material);
		{
			TStrongObjectPtr<DMaterialGraph> Reopened(DMaterialGraph::Create(*Material));
			ASSERT_TRUE(Reopened->GetRootNode());
			EXPECT_EQ(Material->GetRootPosition(), (std::pair<int32, int32>{600, -80}));
			EXPECT_EQ(Reopened->FindNode(Scalar)->GetView().Presentation.Y, 160);
			const auto* Pin = Testing::InputView(*Reopened, Key);
			ASSERT_TRUE(Pin);
			EXPECT_EQ(Pin->Link.SourceNodeId, Scalar);
			EXPECT_TRUE(Pin->bUseConstant);
			EXPECT_FLOAT_EQ(Pin->RetainedConstant.Literal.X, .375f);
			EXPECT_EQ(Material->GetMaterialGraphPresentation().Nodes.size(), 1u);
		}
		ASSERT_TRUE(UnloadPackage(Path));
	}
}

TEST(FMaterialGraphPersistenceTests, ObjectTransactionsRefreshCompilationAndLeaveRejectedEditsClean)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/ExpressionUndo/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ExpressionUndo/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Scalar = Testing::CreateGraphConstant(*AuthoringGraph, 0.25f);
	ASSERT_TRUE(Scalar);
	const FGuid Id = Scalar.value();
	const auto Input = EMaterialProperty::MP_Roughness;
	const auto Source = FMaterialProgramLink{Id};
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	{
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		Tests::FTestEditorTransactorOwner History;
		const auto Revision = [&] { return Material->GetMaterialCompileDebugInfo().AuthoredRevision; };
		const auto Literal = [&] { return Graph->FindNode(Id)->GetView().Node.GetConstantLiteral().X; };
		const auto Connected = [&] { return Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Connection.GetExpressionId() == Id; };
		const bool bCleanWasDirty = Material->GetPackage()->IsDirty();
		const auto InitialCompile = Revision();
		EXPECT_FALSE(Graph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(std::numeric_limits<float>::infinity())));
		EXPECT_EQ(Graph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(.25f)).GetStatus(), EMaterialGraphCommandStatus::NoChange);
		EXPECT_FALSE(Testing::TryCreateConnection(*Graph, Input, FMaterialProgramLink{FGuid::NewGuid()}));
		auto* Root = Graph->GetRootNode();
		ASSERT_TRUE(Root);
		EXPECT_FALSE(Root->PinDefaultValueChanged(Testing::ResolvePin(*Root, Input), {.Kind = EMaterialInputDefaultKind::Literal,
			.Type = EMaterialProgramValueType::Float3, .Literal = {1.f, 2.f, 3.f}}));
		EXPECT_EQ(Material->GetPackage()->IsDirty(), bCleanWasDirty);
		EXPECT_FALSE(Material->GetPackage()->IsDirty());
		EXPECT_EQ(Revision(), InitialCompile);
		EXPECT_EQ(History->GetQueueLength(), 0u);

		const FMaterialInputDefault Default{.Kind = EMaterialInputDefaultKind::Literal,
			.Type = EMaterialProgramValueType::Float, .Literal = {.X = .375f}};
		const auto Original = Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Capture();
		ASSERT_TRUE(Root->PinDefaultValueChanged(Testing::ResolvePin(*Root, Input), Default));
		EXPECT_EQ(Root->PinDefaultValueChanged(Testing::ResolvePin(*Root, Input), Default).GetStatus(), EMaterialGraphCommandStatus::NoChange);
		EXPECT_EQ(History->GetQueueLength(), 1u);
		EXPECT_GT(Revision(), InitialCompile);
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(*Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness), Original);
		EXPECT_FALSE(Material->GetPackage()->IsDirty());
		ASSERT_TRUE(History->Redo());
		EXPECT_TRUE(std::ranges::equal(Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant, std::array{.375f}));
		EXPECT_TRUE(Testing::InputView(*Graph, Input)->bUseConstant);
		ASSERT_TRUE(Root->SetPinUseConstant(Testing::ResolvePin(*Root, Input), false));
		EXPECT_FALSE(Testing::InputView(*Graph, Input)->bUseConstant);
		EXPECT_FLOAT_EQ(Testing::InputView(*Graph, Input)->RetainedConstant.Literal.X, .375f);
		EXPECT_EQ(Root->SetPinUseConstant(Testing::ResolvePin(*Root, Input), false).GetStatus(), EMaterialGraphCommandStatus::NoChange);
		ASSERT_TRUE(History->Undo());
		EXPECT_TRUE(Testing::InputView(*Graph, Input)->bUseConstant);
		ASSERT_TRUE(History->Redo());
		EXPECT_FALSE(Testing::InputView(*Graph, Input)->bUseConstant);
		ASSERT_TRUE(History->Undo());
		ASSERT_TRUE(History->Undo());
		auto* SourceExpression = Graph->FindNode(Id)->GetMaterialExpression();
		SourceExpression->ClearFlags(EObjectFlags::Transactional);
		ASSERT_TRUE(Graph->GetSchema().TryCreateConnection(Testing::ResolvePin(*Graph, Input), Testing::ResolvePin(*Graph, Source)));
		EXPECT_FALSE(SourceExpression->HasAnyObjectFlags(EObjectFlags::Transactional));
		EXPECT_TRUE(Connected());
		EXPECT_EQ(History->GetQueueLength(), 1u);
		auto Before = Revision();
		const bool bConnectedWasDirty = Material->GetPackage()->IsDirty();
		std::string Error = "previous error";
		EXPECT_FALSE(Graph->GetSchema().TryCreateConnection(Testing::ResolvePin(*Graph, Input), Testing::ResolvePin(*Graph, Source),
			false, true, &Error));
		EXPECT_TRUE(Error.empty());
		EXPECT_EQ(Material->GetPackage()->IsDirty(), bConnectedWasDirty);
		EXPECT_EQ(Revision(), Before);
		EXPECT_EQ(History->GetQueueLength(), 1u);
		ASSERT_TRUE(Graph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(.75f)));
		EXPECT_EQ(History->GetQueueLength(), 2u);
		EXPECT_GT(Revision(), Before);
		EXPECT_FLOAT_EQ(Literal(), .75f);
		Before = Revision();
		ASSERT_TRUE(History->Undo());
		EXPECT_GT(Revision(), Before);
		EXPECT_FLOAT_EQ(Literal(), .25f);
		Before = Revision();
		ASSERT_TRUE(History->Undo());
		EXPECT_GT(Revision(), Before);
		EXPECT_FALSE(Connected());
		EXPECT_FALSE(Material->GetPackage()->IsDirty());
		Before = Revision();
		ASSERT_TRUE(History->Redo());
		EXPECT_TRUE(Connected());
		EXPECT_GT(Revision(), Before);
		Before = Revision();
		ASSERT_TRUE(History->Redo());
		EXPECT_FLOAT_EQ(Literal(), .75f);
		EXPECT_GT(Revision(), Before);
		ASSERT_TRUE(Material->CompileEdits());
	}
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST(FMaterialGraphPersistenceTests, SchemaConnectionsReplayAndReopenForMaterialAndFunction)
{
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/SchemaConnections/", Testing::GetTestWorkDirectory().generic_string() + "/");
	const auto RoundTrip = []<class T>(const char* Name) {
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Name, Path));
		T* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Asset));
		const auto Scalar = Testing::CreateGraphConstant(*AuthoringGraph, 0.25f);
		const auto OneMinus = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionOneMinus::StaticClass());
		ASSERT_TRUE(Scalar);
		ASSERT_TRUE(OneMinus);
		const FMaterialProgramLink Link{Scalar.value()};
		const auto Other = Testing::CreateGraphConstant(*AuthoringGraph, 0.75f);
		ASSERT_TRUE(Other);
		const auto Replacement = FMaterialProgramLink{Other.value()};
		const auto Input = Testing::ExpressionInput(OneMinus->front(), 0);
		const auto Output = Link;
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto CheckSource = [&](T& Owner, bool Connected) {
			const auto& Nodes = Owner.GetExpressionCollection().Expressions;
			auto* Sink = Cast<DMaterialExpressionOneMinus>(FindMaterialExpression(Nodes, Input.first));
			auto* Source = FindMaterialExpression(Nodes, Link.SourceNodeId);
			ASSERT_TRUE(Sink);
			ASSERT_TRUE(Source);
			EXPECT_EQ(Source->GetOuter(), &Owner);
			EXPECT_EQ(Sink->Input.Expression.Get(), Connected ? Source : nullptr);
			EXPECT_EQ(Sink->Input.OutputIndex, Link.SourceOutputIndex);
			EXPECT_EQ(Sink->Input.GetOutputId(), Link.SourceOutputId);
		};
		{
			Tests::FTestEditorTransactorOwner History;
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Asset));
			const auto& Schema = Graph->GetSchema();
			TStrongObjectPtr<DMaterialGraph> OtherGraph(DMaterialGraph::Create(*Asset));
			EXPECT_FALSE(Schema.CanCreateConnection(Testing::ResolvePin(*OtherGraph, Output), Testing::ResolvePin(*Graph, Input)).Reason.empty());
			EXPECT_FALSE(Schema.TryCreateConnection(Testing::ResolvePin(*OtherGraph, Output), Testing::ResolvePin(*Graph, Input)));
			EXPECT_FALSE(Asset->GetPackage()->IsDirty());
			ASSERT_TRUE(Schema.CanCreateConnection(Testing::ResolvePin(*Graph, Output), Testing::ResolvePin(*Graph, Input)).Allows(false));
			ASSERT_TRUE(Schema.TryCreateConnection(Testing::ResolvePin(*Graph, Output), Testing::ResolvePin(*Graph, Input)));
			EXPECT_EQ(Testing::InputView(*Graph, Input)->Link, Link);
			CheckSource(*Asset, true);
			const bool bWasDirty = Asset->GetPackage()->IsDirty();
			std::string Error = "previous error";
			EXPECT_FALSE(Schema.TryCreateConnection(Testing::ResolvePin(*Graph, Output), Testing::ResolvePin(*Graph, Input), false, true, &Error));
			EXPECT_TRUE(Error.empty());
			EXPECT_EQ(Asset->GetPackage()->IsDirty(), bWasDirty);
			const auto Loop = FMaterialProgramLink{OneMinus->front()};
			EXPECT_FALSE(Schema.CanCreateConnection(Testing::ResolvePin(*Graph, Input), Testing::ResolvePin(*Graph, Loop)).Allows(true));
			EXPECT_FALSE(Schema.TryCreateConnection(Testing::ResolvePin(*Graph, Input), Testing::ResolvePin(*Graph, Loop), true));
			EXPECT_EQ(Asset->GetPackage()->IsDirty(), bWasDirty);
			EXPECT_EQ(Testing::InputView(*Graph, Input)->Link, Link);
			CheckSource(*Asset, true);
			ASSERT_TRUE(History->Undo());
			EXPECT_FALSE(Testing::InputView(*Graph, Input)->Link.SourceNodeId.IsValid());
			CheckSource(*Asset, false);
			ASSERT_TRUE(History->Redo());
			EXPECT_EQ(Testing::InputView(*Graph, Input)->Link, Link);
			CheckSource(*Asset, true);
			ASSERT_TRUE(Schema.TryCreateConnection(Testing::ResolvePin(*Graph, Replacement), Testing::ResolvePin(*Graph, Input), true));
			const auto CheckReplacement = [&] {
				const auto* Source = Testing::ResolvePin(*Graph, Replacement);
				const auto* Sink = Testing::ResolvePin(*Graph, Input);
				ASSERT_EQ(Sink->LinkedTo.size(), 1u);
				EXPECT_EQ(Sink->LinkedTo.front(), Source);
				EXPECT_EQ(Cast<DMaterialExpressionOneMinus>(Sink->GetOwningNode()->GetMaterialExpression())->Input.Expression.Get(),
					Source->GetOwningNode()->GetMaterialExpression());
			};
			CheckReplacement();
			ASSERT_TRUE(History->Undo());
			CheckSource(*Asset, true);
			ASSERT_TRUE(History->Redo());
			CheckReplacement();
			ASSERT_TRUE(Schema.BreakPinLinks(Testing::ResolvePin(*Graph, Replacement)));
			const bool bDisconnectedWasDirty = Asset->GetPackage()->IsDirty();
			EXPECT_FALSE(Schema.BreakPinLinks(nullptr, true, &Error));
			EXPECT_FALSE(Error.empty());
			EXPECT_FALSE(Schema.BreakPinLinks(Testing::ResolvePin(*Graph, Replacement), true, &Error));
			EXPECT_TRUE(Error.empty());
			EXPECT_FALSE(Schema.BreakPinLinks(Testing::ResolvePin(*Graph, Input), true, &Error));
			EXPECT_TRUE(Error.empty());
			EXPECT_EQ(Asset->GetPackage()->IsDirty(), bDisconnectedWasDirty);
			CheckSource(*Asset, false);
			ASSERT_TRUE(History->Undo());
			CheckReplacement();
			ASSERT_TRUE(History->Redo());
			CheckSource(*Asset, false);
			ASSERT_TRUE(History->Undo());
			ASSERT_TRUE(History->Undo());
			CheckSource(*Asset, true);
		}
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		ASSERT_TRUE(UnloadPackage(Path));
		auto* Reopened = LoadObject<T>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
		ASSERT_TRUE(Reopened);
		{
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Reopened));
			ASSERT_TRUE(Testing::InputView(*Graph, Input));
			EXPECT_EQ(Testing::InputView(*Graph, Input)->Link, Link);
			CheckSource(*Reopened, true);
			EXPECT_FALSE(Reopened->GetPackage()->IsDirty());
		}
		ASSERT_TRUE(UnloadPackage(Path));
	};
	RoundTrip.operator()<DMaterial>("/SchemaConnections/Material");
	RoundTrip.operator()<DMaterialFunction>("/SchemaConnections/Function");
}

TEST(FMaterialGraphPersistenceTests, TextureCoordinatesRetainChannelLinkAndDefaultAcrossPackageRoundTrip)
{
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "TextureCoordinatesRoundTrip";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/TextureCoordinatesRoundTrip/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureCoordinatesRoundTrip/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	auto Channel = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	Channel->Value = 1.f;
	auto Coordinates = Testing::MakeGraphExpression<DMaterialExpressionTextureCoordinates>();
	Coordinates->Channel.Constant = {2.f};
	Coordinates->Channel.Connection = {Channel.Get()};
	const auto CoordinatesId = Coordinates->Id;
	const auto ChannelId = Channel->Id;
	ASSERT_TRUE(Material->SetMaterialExpressions(
		std::array<DMaterialExpression*, 2>{Channel.Get(), Coordinates.Get()}, {}));
	const auto Expected = CaptureExpressions(*Material);
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	auto* Duplicate = Cast<DMaterial>(DuplicateObject(Material, Durin::GetTransientPackage(), "CopiedCoordinates").value());
	ASSERT_NE(Duplicate, nullptr);
	EXPECT_EQ(CaptureExpressions(*Duplicate), Expected);
	MarkObjectHierarchyAsGarbage(Duplicate);
	// Release transient source expressions before unloading their duplicated package graph.
	Channel.Reset();
	Coordinates.Reset();
	ASSERT_TRUE(UnloadPackage(Path));
	Material = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedError;
		const auto Loaded = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedError);
		ASSERT_TRUE(Loaded);
		Material = Loaded;
	}
	ASSERT_NE(Material, nullptr);
	EXPECT_EQ(CaptureExpressions(*Material), Expected);
	const auto* LoadedCoordinates = Cast<DMaterialExpressionTextureCoordinates>(
		FindMaterialExpression(Material->GetExpressionCollection().Expressions, CoordinatesId));
	ASSERT_NE(LoadedCoordinates, nullptr);
	EXPECT_EQ(LoadedCoordinates->GetOutputValueType(0), EMaterialProgramValueType::Float2);
	EXPECT_EQ(LoadedCoordinates->GetInputName(0), "Channel");
	ASSERT_NE(LoadedCoordinates->GetInput(0), nullptr);
	EXPECT_EQ(LoadedCoordinates->GetInput(0)->GetExpressionId(), ChannelId);
	EXPECT_EQ(LoadedCoordinates->GetInput(0)->OutputIndex, 0);
	EXPECT_EQ(LoadedCoordinates->Channel.Constant, (std::vector<float>{2.f}));
	EXPECT_FALSE(Material->GetPackage()->IsDirty());
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphPersistenceTests, CustomDeclarationsPersistAndDuplicateTheirIdentity)
{
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "CustomDeclarations";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/CustomDeclarations/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CustomDeclarations/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = "LayerTint";
	Definition.Type = EMaterialParameterType::Vector4;
	Definition.Value = FMaterialParameterValue::MakeVector4({0.1, 0.2, 0.3, 0.4});
	auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
	Parameter->Metadata.Id = Definition.Id; Parameter->Metadata.Name = Definition.Name;
	Parameter->DefaultValue = Definition.Value.GetVector4();
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Parameter.Get()}, {}));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	auto* Duplicate = Cast<DMaterial>(DuplicateObject(Material, Durin::GetTransientPackage(), "CopiedCustomDeclarations").value());
	ASSERT_NE(Duplicate, nullptr);
	ASSERT_EQ(Duplicate->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Duplicate->GetParameterDefinitions().front(), Definition);
	MarkObjectHierarchyAsGarbage(Duplicate);
	ASSERT_TRUE(UnloadPackage(Path));
	Material = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Material = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Material, nullptr);
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Material->GetParameterDefinitions().front(), Definition);
	EXPECT_FALSE(Material->GetPackage()->IsDirty());
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphPersistenceTests, LargeParameterGraphSurvivesCompleteAndDeltaSaves)
{
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "LargeParameterGraph";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/LargeParameterGraph/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/LargeParameterGraph/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Testing::FTestMaterialExpressionGraph Graph;
	for (int Index = 0; Index < 65; ++Index)
	{
		FMaterialParameterDefinition Definition;
		Definition.Id = FGuid::NewGuid();
		Definition.Name = std::format("Tint{}", Index);
		Definition.Type = EMaterialParameterType::Vector4;
		Definition.Value = FMaterialParameterValue::MakeVector4({0.1, 0.0, 0.3, 1.0});
		auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
		Parameter->Metadata.Id = Definition.Id; Parameter->Metadata.Name = Definition.Name;
		Parameter->DefaultValue = Definition.Value.GetVector4();
		Graph.Expressions.emplace_back(Parameter.Get());
	}
	ASSERT_TRUE(Graph.Apply(*Material));
	const auto Expected = CaptureExpressions(*Material);
	for (const auto Mode : {EAssetPackageSaveMode::Complete, EAssetPackageSaveMode::Delta})
	{
		ASSERT_TRUE(SavePackage(Material->GetPackage(), {.Mode = Mode}));
		ASSERT_TRUE(UnloadPackage(Path));
		std::optional<Durin::UnifiedError::FError> Error;
		Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &Error);
		ASSERT_TRUE(Material) << (Error ? Error->ToString() : "");
		EXPECT_EQ(CaptureExpressions(*Material), Expected);
	}
	auto Copy = DuplicateObject(Material, Durin::GetTransientPackage(), "LargeParameterGraphCopy");
	ASSERT_TRUE(Copy);
	EXPECT_EQ(CaptureExpressions(**Copy), Expected);
	MarkObjectHierarchyAsGarbage(*Copy);
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialAssetCreationPersistenceTests, BuiltInMaterialsHaveCompletePersistentGraphPresentation)
{
	InitializeDObjectSystem();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	const FAssetCatalogRefreshResult Refresh =
		RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(Refresh) << (Refresh.Errors.empty()
		? "Asset catalog refresh failed without a diagnostic."
		: Durin::FormatAssetRegistryError(Refresh.Errors.front()));

	for (const std::string_view PathString : {
		"/Engine/Materials/DefaultMaterial"})
	{
		std::optional<Durin::UnifiedError::FError> LoadedError;
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(PathString, Path));
		DMaterial* Material = nullptr;
		const auto Loaded = LoadObject<DMaterial>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedError);
		Material = Loaded;
		ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
		ASSERT_NE(Material, nullptr);
		const FMaterialGraphPresentation& Presentation =
			Material->GetMaterialGraphPresentation();
		EXPECT_EQ(Presentation.Nodes.size(),
			Material->GetExpressionCollection().Expressions.size());
		EXPECT_TRUE(Material->GetExpressionCollection().Expressions.empty());
		EXPECT_EQ(Material->GetRootPosition(), (std::pair<int32, int32>{0, 0}));
		ASSERT_TRUE(UnloadPackage(Path));
	}
	CollectGarbage(Durin::EObjectFlags::Standalone);
}


TEST(FMaterialGraphPersistenceTests, SecondFunctionOutputRetainsItsIndexAcrossHistoryAndReload)
{
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/IndexedCall/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath MaterialPath, FunctionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/IndexedCall/Caller", MaterialPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/IndexedCall/Callee", FunctionPath));
	DMaterial* Material = nullptr;
	DMaterialFunction* Function = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FunctionPath, Function));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> RootAuthoringGraph(DMaterialGraph::Create(*Material));
	TStrongObjectPtr<DMaterialGraph> BodyAuthoringGraph(DMaterialGraph::Create(*Function));
	const auto Call = RootAuthoringGraph->InsertFunctionCall(*Function, 0, 0, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Call);
	FMaterialFunctionPort Port;
	Port.Id = FGuid::NewGuid();
	Port.Name = "Weight";
	Port.Type = EMaterialProgramValueType::Float;
	Port.DisplayOrder = 1;
	const auto Constant = Testing::CreateGraphConstant(*BodyAuthoringGraph, .25f);
	ASSERT_TRUE(Constant);
	const auto OutputTerminal = BodyAuthoringGraph->AddPort(true, Port, {Constant.value()}, 0, 0, false);
	ASSERT_TRUE(OutputTerminal);
	const auto* OutputExpression = (*OutputTerminal)->GetMaterialExpression();
	ASSERT_NE(OutputExpression, nullptr);
	EXPECT_EQ(OutputExpression->GetInputName(0), Port.Name);
	EXPECT_EQ(OutputExpression->GetInputValueType(0), Port.Type);
	EXPECT_FALSE(OutputExpression->GetOutput(0));
	const auto Check = [&](DMaterial& Owner) {
		const auto& Input = Owner.GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Connection;
		auto* Upstream = Cast<DMaterialExpressionFunctionCall>(Input.Expression.Get());
		ASSERT_TRUE(Upstream);
		EXPECT_EQ(Upstream->GetOuter(), &Owner);
		EXPECT_EQ(Upstream->Id, Call.value());
		ASSERT_EQ(Upstream->FunctionOutputs.size(), 2u);
		EXPECT_EQ(Input.OutputIndex, 1);
		EXPECT_EQ(Input.GetOutputId(), Port.Id);
		EXPECT_EQ(Upstream->FunctionOutputs[1].OutputId, Port.Id);
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(Owner));
		const auto* RootNode = Graph->GetRootNode();
		ASSERT_TRUE(RootNode);
		const auto* RootInput = Testing::ResolvePin(*Graph, EMaterialProperty::MP_Roughness);
		ASSERT_TRUE(RootInput);
		ASSERT_EQ(RootInput->LinkedTo.size(), 1u);
		const auto* Output = RootInput->LinkedTo.front();
		EXPECT_EQ(Output->SourceIndex, 1);
		EXPECT_EQ(Output->DisplayIndex, 1);
		EXPECT_EQ(Output->GetOwningNode()->GetView().Outputs[Output->DisplayIndex].PortId, Port.Id);
		EXPECT_EQ(Output->GetOwningNode(), Graph->FindNode(Upstream->Id));
		ASSERT_EQ(Output->LinkedTo.size(), 1u);
		EXPECT_EQ(Output->LinkedTo.front(), &*RootInput);
	};
	{
		Tests::FTestEditorTransactorOwner History;
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		const auto Pin = EMaterialProperty::MP_Roughness;
		const auto Source = FMaterialProgramLink{Call.value(), 0, Port.Id};
		ASSERT_TRUE(Graph->GetSchema().TryCreateConnection(Testing::ResolvePin(*Graph, Source), Testing::ResolvePin(*Graph, Pin)));
		Check(*Material);
		ASSERT_TRUE(History->Undo());
		EXPECT_FALSE(Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Connection.IsConnected());
		ASSERT_TRUE(History->Redo());
		Check(*Material);
	}
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(MaterialPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath));
	ASSERT_TRUE(Material);
	Check(*Material);
	ASSERT_TRUE(UnloadPackage(MaterialPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
}

TEST(FMaterialGraphPersistenceTests, ShippedMaterialAndFunctionRetainAuthoredGraphAfterEditingAndReopen)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir(), true, false);
	Testing::RegisterMountPointForTests("/Plugins/Water/", (std::filesystem::path(FPaths::EngineDir()) / "Plugins/Water/Content").generic_string() + "/", true, false);
	Testing::RegisterMountPointForTests("/Game/", (std::filesystem::path(FPaths::EngineDir()) / "../Sandbox/Content").generic_string() + "/", true, false);
	const auto Scratch = Testing::GetTestWorkDirectory() / "ShippedGraphs";
	Testing::RegisterMountPointForTests("/ShippedGraphs/", Scratch.generic_string(), false);
	const auto Scan = RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(Scan) << (Scan.Errors.empty() ? "Asset scan failed" : Durin::FormatAssetRegistryError(Scan.Errors.front()));
	const auto CheckCopy = []<class T>(const char* Original, const char* Name) {
		FPackagePath SourcePath, Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Original, SourcePath));
		ASSERT_TRUE(FPackagePath::TryCreate(std::string("/ShippedGraphs/") + Name, Path));
		std::optional<Durin::UnifiedError::FError> Error;
		auto* Source = LoadObject<T>(Testing::MakePackageLeafAssetObjectPathForTests(SourcePath), nullptr, &Error);
		ASSERT_TRUE(Source) << (Error ? Error->ToString() : Original);
		TStrongObjectPtr<T> KeepSource(Source);
		const auto Before = CaptureExpressions(*Source);
		const auto ReadLayout = [](const T& Asset) {
			if constexpr (std::is_same_v<T, DMaterial>) return Asset.GetMaterialGraphPresentation().Nodes;
			else return Asset.GetFunctionPresentation().Nodes;
		};
		const auto BeforeLayout = ReadLayout(*Source);
		const auto CheckVersion = [](const FPackagePath& PackagePath) {
			const auto Data = FindPackageExact(PackagePath);
			ASSERT_TRUE(Data);
			const auto Bytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
			ASSERT_TRUE(Bytes);
			ObjectPackage::FLinkerTables Tables;
			ASSERT_TRUE(ObjectPackage::ReadPackage(*Bytes, {}, PackagePath, Tables));
			const auto Version = std::ranges::find(Tables.CustomVersions, FMaterialGraphVersion::Guid, &FCustomVersion::Guid);
			ASSERT_NE(Version, Tables.CustomVersions.end());
			EXPECT_EQ(Version->Version, FMaterialGraphVersion::CurrentVersion);
			const auto InputSchema = std::ranges::find_if(Tables.Schemas, [](const auto& Schema) {
				return Schema.QualifiedName.ends_with("FMaterialExpressionInput");
			});
			ASSERT_NE(InputSchema, Tables.Schemas.end());
			ASSERT_EQ(InputSchema->Fields.size(), 2u);
			const auto Index = std::ranges::find(InputSchema->Fields, "OutputIndex", &ObjectPackage::FSerializedField::Name);
			ASSERT_NE(Index, InputSchema->Fields.end());
			EXPECT_EQ(Index->Type.Kind, ObjectPackage::EValueKind::I32);
			const auto Expression = std::ranges::find(InputSchema->Fields, "Expression", &ObjectPackage::FSerializedField::Name);
			ASSERT_NE(Expression, InputSchema->Fields.end());
			EXPECT_EQ(Expression->Type.Kind, ObjectPackage::EValueKind::HardReference);
			const auto Name = std::is_same_v<T, DMaterial> ? "GraphPresentation" : "Presentation";
			const auto Owner = std::is_same_v<T, DMaterial> ? "Durin::DMaterial" : "Durin::DMaterialFunction";
			const auto AssetExport = std::ranges::find(Tables.Exports, Owner, &ObjectPackage::FPackageExport::ClassName);
			ASSERT_NE(AssetExport, Tables.Exports.end());
			EXPECT_FALSE(std::ranges::any_of(AssetExport->Properties, [&](const auto& Field) { return Field.FieldName == Name; }));
			for (const auto& Schema : Tables.Schemas)
				if (Schema.QualifiedName == Owner)
					EXPECT_FALSE(std::ranges::contains(Schema.Fields, Name, &ObjectPackage::FSerializedField::Name));
		};
		CheckVersion(SourcePath);
		if (std::string_view(Name) == "MetalCopy")
		{
			ASSERT_EQ(BeforeLayout.size(), 4u);
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Source));
			FMaterialGraphPresentation Expected;
			ASSERT_TRUE(Graph->CalculateLayout({}, Expected));
			for (const auto& Node : Graph->GetNodes())
			{
				const auto& Position = Node->GetView().Presentation;
				const auto It = std::ranges::find(Expected.Nodes, Position.NodeId, &FMaterialGraphNodePresentation::NodeId);
				ASSERT_NE(It, Expected.Nodes.end());
				EXPECT_EQ(Position.X, It->X);
				EXPECT_EQ(Position.Y, It->Y);
			}
		}
		if constexpr (std::is_same_v<T, DMaterialFunction>)
			EXPECT_TRUE(std::ranges::any_of(Before.Sources, [](const FGuid& Id) { return Id.IsValid(); }));
		auto* Package = CreatePackage(Path);
		ASSERT_TRUE(Package);
		const auto Copy = DuplicateObject(Source, Package, FName(Name));
		ASSERT_TRUE(Copy);
		auto* Asset = *Copy;
		EXPECT_EQ(CaptureExpressions(*Asset), Before);
		EXPECT_EQ(ReadLayout(*Asset), BeforeLayout);
		const auto CheckMaterial = [&](const DMaterial& Candidate) {
			if constexpr (std::is_same_v<T, DMaterial>)
			{
				ASSERT_NE(Candidate.GetEditorOnlyData(), nullptr);
				EXPECT_EQ(Candidate.GetEditorOnlyData()->GetOuter(), &Candidate);
				EXPECT_NE(Candidate.GetEditorOnlyData(), Source->GetEditorOnlyData());
				const auto Root = Candidate.CaptureRootInputs();
				EXPECT_EQ(CaptureMaterialOutputBindings(Root), CaptureMaterialOutputBindings(*Source));
				const auto CheckOwner = [&](const FMaterialExpressionInput& Input) {
					if (Input.IsConnected()) EXPECT_EQ(Input.Expression->GetOuter(), &Candidate);
				};
				CheckOwner(Root.Attributes);
				for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions()) CheckOwner(Root.Get(Field.Property).Connection);
			}
		};
		std::optional<FMaterialGraphNodePresentation> MovedNode;
		if (!Asset->GetExpressionCollection().Expressions.empty())
		{
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Asset));
			ASSERT_FALSE(Graph->GetNodes().empty());
			MovedNode = Graph->FindNode(Asset->GetExpressionCollection().Expressions.front()->Id)->GetView().Presentation;
			MovedNode->X += 24;
			ASSERT_TRUE(Graph->MoveNodes(std::span(&*MovedNode, 1), false));
			auto Layout = ReadLayout(*Asset);
			const auto Position = std::ranges::find(Layout, MovedNode->NodeId, &FMaterialGraphNodePresentation::NodeId);
			ASSERT_NE(Position, Layout.end());
			Position->DisplayName = "Saved node label";
			if constexpr (std::is_same_v<T, DMaterial>)
				ASSERT_EQ(Asset->SetMaterialGraphPresentation({.Nodes = std::move(Layout)}), EMaterialGraphPresentationResult::Changed);
			else
				ASSERT_TRUE(Asset->SetFunctionPresentation({.Nodes = std::move(Layout)}));
		}
		if constexpr (std::is_same_v<T, DMaterial>)
		{
			CheckMaterial(*Asset);
			const auto [X, Y] = Source->GetRootPosition();
			EXPECT_EQ(Asset->GetRootPosition(), Source->GetRootPosition());
			Asset->SetRootPosition(X + 24, Y);
			ASSERT_TRUE(Asset->CompileEdits());
		}
		const auto SavedLayout = ReadLayout(*Asset);
		ASSERT_TRUE(SavePackage(Package));
		ASSERT_TRUE(UnloadPackage(Path));
		auto* Reopened = LoadObject<T>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
		ASSERT_TRUE(Reopened);
		CheckVersion(Path);
		if (std::string_view(Original) == "/Engine/Materials/Functions/UVTransform")
		{
			size_t Checked = 0;
			for (const auto& Expression : Reopened->GetExpressionCollection().Expressions)
			{
				auto* Add = Cast<DMaterialExpressionAdd>(Expression.Get());
				if (!Add) continue;
				ASSERT_TRUE(Add->B.IsConnected());
				EXPECT_EQ(Add->ConstB, 0.f);
				++Checked;
			}
			EXPECT_EQ(Checked, 2u);
		}
		EXPECT_EQ(CaptureExpressions(*Reopened), Before);
		EXPECT_EQ(ReadLayout(*Reopened), SavedLayout);
		if (MovedNode)
		{
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Reopened));
			ASSERT_TRUE(Graph->FindNode(MovedNode->NodeId));
			EXPECT_EQ(Graph->FindNode(MovedNode->NodeId)->GetView().Presentation.X, MovedNode->X);
		}
		if constexpr (std::is_same_v<T, DMaterial>)
		{
			CheckMaterial(*Reopened);
			EXPECT_EQ(Reopened->GetRootPosition().first, Source->GetRootPosition().first + 24);
		}

		ASSERT_TRUE(UnloadPackage(Path));
	};
	CheckCopy.operator()<DMaterial>("/Engine/Materials/DefaultMaterial", "MaterialCopy");
#if DURIN_MATERIAL_WATER_TESTS
	ASSERT_NE(FModuleManager::Get().LoadModule("Water"), nullptr);
	CheckCopy.operator()<DMaterial>("/Plugins/Water/Materials/DefaultWater", "WaterCopy");
#endif
	CheckCopy.operator()<DMaterial>("/Game/Materials/Metal/M_MetalRust", "MetalCopy");
	CheckCopy.operator()<DMaterialFunction>("/Engine/Materials/Functions/SampleNormal", "NormalCopy");
	CheckCopy.operator()<DMaterialFunction>("/Engine/Materials/Functions/SampleORM", "OrmCopy");
	CheckCopy.operator()<DMaterialFunction>("/Engine/Materials/Functions/UVTransform", "FunctionCopy");
}

TEST(FMaterialGraphPersistenceTests, PackedFunctionAndRetainedIndividualInputsRoundTripThroughInstance)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/RootBaseline/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath FunctionPath, MaterialPath, InstancePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/RootBaseline/AttributeFunction", FunctionPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/RootBaseline/Surface", MaterialPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/RootBaseline/Instance", InstancePath));
	DMaterialFunction* Function = nullptr;
	DMaterial* Material = nullptr;
	DMaterialInstanceConstant* Instance = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FunctionPath, Function));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(InstancePath, Instance));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	auto Weight = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>({71, 1, 1, 1});
	Weight->Value = .625f;
	auto Make = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>({71, 1, 1, 2});
	Make->Metallic = {Weight.Get()};
	auto RoughnessValue = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>({71, 1, 1, 4});
	RoughnessValue->Value = .25f;
	const auto RoughnessProperty = EMaterialProperty::MP_Roughness;
	auto Set = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>({71, 1, 1, 5});
	Set->Surface = {Make.Get()};
	Set->Attributes = {{RoughnessProperty, {RoughnessValue.Get()}}};
	auto Output = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>({71, 1, 1, 3});
	Output->Port = Function->GetFunctionSignature().Outputs.front();
	Output->Port.Id = {71, 2, 1, 1};
	Output->Port.Name = "SurfaceAttributes";
	Output->Source = {Set.Get()};
	const std::array<DMaterialExpression*, 5> Body{Weight.Get(), Make.Get(), Output.Get(), RoughnessValue.Get(), Set.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>({71, 3, 1, 1});
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	auto Individual = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>({71, 3, 1, 2});
	Individual->Value = .75f;
	FMaterialRootInputs Root;
	Root.Attributes = {Call.Get(), 0, Output->Port.Id};
	Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.375f});
	Root.Get(EMaterialProperty::MP_Roughness).Connection = {Individual.Get()};
	const std::array<DMaterialExpression*, 2> Nodes{Call.Get(), Individual.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Nodes, Root));
	Material->SetRootPosition(520, -80);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	Call->Function = nullptr; // Release the detached draft's reference to the saved function.
	ASSERT_TRUE(UnloadPackage(InstancePath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));

	Instance = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(InstancePath));
	ASSERT_TRUE(Instance);
	Material = Cast<DMaterial>(Instance->GetParent());
	ASSERT_TRUE(Material);
	EXPECT_EQ(Material->GetObjectPath(), "/RootBaseline/Surface.Surface");
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto& Stored = Material->CaptureRootInputs();
	EXPECT_FALSE(Stored.bUseMaterialAttributes);
	EXPECT_EQ(Stored.Attributes.GetExpressionId(), Call->Id);
	EXPECT_EQ(Stored.Attributes.GetOutputId(), Output->Port.Id);
	const auto* LoadedCall = Cast<DMaterialExpressionFunctionCall>(Stored.Attributes.Expression.Get());
	ASSERT_NE(LoadedCall, nullptr);
	const auto* LoadedFunction = Cast<DMaterialFunction>(LoadedCall->Function.Get());
	ASSERT_NE(LoadedFunction, nullptr);
	auto* LoadedSet = Cast<DMaterialExpressionSetMaterialAttributes>(
		FindMaterialExpression(LoadedFunction->GetExpressionCollection().Expressions, Set->Id));
	ASSERT_NE(LoadedSet, nullptr);
	ASSERT_EQ(LoadedSet->Attributes.size(), 1u);
	EXPECT_EQ(LoadedSet->Attributes.front().AttributeID, FMaterialAttributeDefinitionMap::GetID(RoughnessProperty));
	const auto OverrideSlot = static_cast<uint32>(RoughnessProperty) + 1;
	std::vector<std::pair<uint32, FGuid>> StoredInputs;
	VisitMaterialExpressionInputs(*LoadedSet, [&](uint32 Index, FMaterialExpressionInput& Link) {
		StoredInputs.emplace_back(Index, Link.GetExpressionId());
	});
	EXPECT_EQ(StoredInputs, (std::vector<std::pair<uint32, FGuid>>{{0, Make->Id}, {OverrideSlot, RoughnessValue->Id}}));
	EXPECT_EQ(LoadedSet->GetInput(1), nullptr);
	const auto& Roughness = Stored.Get(EMaterialProperty::MP_Roughness);
	EXPECT_EQ(Roughness.Connection.GetExpressionId(), Individual->Id);
	EXPECT_TRUE(Roughness.UseConstant);
	EXPECT_EQ(Roughness.Constant, std::vector<float>{.375f});
	EXPECT_EQ(Material->GetRootPosition(), (std::pair<int32, int32>{520, -80}));
	for (bool Packed : {false, true})
	{
		if (Packed) ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
		const auto Snapshot = SnapshotMaterialCompilerInput(*Instance, {.CompilerIdentity = "RootInputBaseline"});
		ASSERT_TRUE(Snapshot) << FormatMaterialProgramDiagnostics(Snapshot.Diagnostics);
		const auto Normalized = MIR::Normalize(Snapshot.Snapshot->Input);
		ASSERT_TRUE(Normalized) << FormatMaterialProgramDiagnostics(Normalized.Diagnostics);
		const auto Generated = GenerateMaterialProgramSlang(Normalized.IR, Normalized.Layout);
		ASSERT_TRUE(Generated);
		const auto& IR = Normalized.IR;
		const auto Literal = [&](EMaterialProperty Property) {
			const auto& Attribute = IR.GetAttribute(Property);
			return Attribute.bExpression ? IR.Nodes.at(Attribute.ExpressionIndex).GetLiteral().X : Attribute.Literal.X;
		};
		EXPECT_FLOAT_EQ(Literal(EMaterialProperty::MP_Roughness), Packed ? .25f : .75f);
		if (Packed) EXPECT_FLOAT_EQ(Literal(EMaterialProperty::MP_Metallic), .625f);
	}
	ASSERT_TRUE(UnloadPackage(InstancePath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
}

TEST(FMaterialGraphPersistenceTests, PostProcessCompilesStoredRootModeAcrossDomainChangesAndReload)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/DomainRoots/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath FunctionPath, MaterialPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/DomainRoots/Weight", FunctionPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/DomainRoots/Material", MaterialPath));
	DMaterialFunction* Function = nullptr;
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FunctionPath, Function));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaterialPath, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	auto Weight = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	Weight->Value = .625f;
	auto Output = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Output->Port = Function->GetFunctionSignature().Outputs.front();
	Output->Port.Type = EMaterialProgramValueType::Float;
	Output->Source = {Weight.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Weight.Get(), Output.Get()}));
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function));
	const auto Roughness = EMaterialProperty::MP_Roughness;
	const auto Emissive = EMaterialProperty::MP_EmissiveColor;
	FMaterialRootInputs Roots;
	Roots.Get(Emissive).SetConstant({.125f, .25f, .5f});
	Roots.Get(Roughness).SetConstant({.375f});
	Roots.Get(Roughness).Connection = {Call.Get(), 0, Output->Port.Id};
	auto Make = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	Make->Roughness = Roots.Get(Roughness).Connection;
	auto Glow = Testing::MakeGraphExpression<DMaterialExpressionVector3Constant>();
	Glow->Value = FVector3(.75f, .5f, .25f);
	Make->EmissiveColor = {Glow.Get()};
	Roots.Attributes = {Make.Get()};
	const std::array<DMaterialExpression*, 3> Expressions{Call.Get(), Make.Get(), Glow.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Roots));
	const FMaterialCompilerEnvironment Environment{.CompilerIdentity = "DomainRoots"};
	const auto Surface = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(Surface);
	ASSERT_EQ(Surface.Snapshot->FunctionOwners.size(), 1u);
	const auto Original = MIR::Normalize(Surface.Snapshot->Input);
	ASSERT_TRUE(Original) << FormatMaterialProgramDiagnostics(Original.Diagnostics);

	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	FMaterialConfiguration Effect{.Domain = EMaterialDomain::PostProcess};
	Effect.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	ASSERT_TRUE(Material->SetMaterialConfiguration(Effect));
	auto Invalid = Roots;
	Invalid.Get(Roughness).Connection.OutputIndex = 1;
	EXPECT_FALSE(Material->SetMaterialExpressions(Expressions, Invalid));
	ASSERT_TRUE(SavePackage(Function->GetPackage()));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	Call->Function = nullptr;
	ASSERT_TRUE(UnloadPackage(MaterialPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(MaterialPath));
	ASSERT_TRUE(Material);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_EQ(Material->GetDomain(), EMaterialDomain::PostProcess);
	ASSERT_TRUE(Material->UsesMaterialAttributes());
	EXPECT_FALSE(Material->CanEditMaterialAttributesMode());
	EXPECT_FALSE(MaterialEditing::SetUseMaterialAttributes(*Material, false, false));
	const auto Hidden = *Material->GetNumericInputForProperty(Roughness);
	ASSERT_EQ(Hidden.Connection.GetExpressionId(), Call->Id);
	ASSERT_EQ(Hidden.Connection.GetOutputId(), Output->Port.Id);
	EXPECT_TRUE(std::ranges::equal(Hidden.Constant, std::array{.375f}));

	TStrongObjectPtr<DMaterial> Reference(NewObject<DMaterial>());
	Reference->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Reference->SetMaterialConfiguration(Effect));
	FMaterialRootInputs ReferenceInputs;
	ReferenceInputs.Get(Emissive) = Roots.Get(Emissive);
	ASSERT_TRUE(Reference->SetMaterialExpressions({}, ReferenceInputs));
	const auto Clean = SnapshotMaterialCompilerInput(*Reference, Environment);
	ASSERT_TRUE(Clean);
	const auto Expected = MIR::Normalize(Clean.Snapshot->Input);
	ASSERT_TRUE(Expected);
	auto* LoadedCall = Cast<DMaterialExpressionFunctionCall>(Hidden.Connection.Expression.Get());
	ASSERT_TRUE(LoadedCall);
	TStrongObjectPtr<DMaterialFunctionInterface> SavedFunction(LoadedCall->Function.Get());
	ASSERT_TRUE(SavedFunction);
	const auto PackedPin = EMaterialProperty::MP_MaterialAttributes;
	const auto ColorPin = Emissive;
	{
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		EXPECT_TRUE(Testing::InputView(*Graph, PackedPin));
		ASSERT_TRUE(Testing::InputView(*Graph, ColorPin));
		EXPECT_FALSE(Testing::InputView(*Graph, ColorPin)->bActive);
		const auto Packed = SnapshotMaterialCompilerInput(*Material, Environment);
		ASSERT_TRUE(Packed);
		EXPECT_EQ(Packed.Snapshot->FunctionOwners.size(), 1u);
		const auto& IR = Packed.Snapshot->Input.IR;
		const auto& Color = IR.GetAttribute(Emissive);
		ASSERT_TRUE(Color.bExpression);
		EXPECT_EQ(IR.Nodes.at(Color.ExpressionIndex).GetLiteral(), (FMaterialProgramLiteral{.75f, .5f, .25f}));
		Tests::FTestEditorTransactorOwner History;
		ASSERT_TRUE(Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, PackedPin)));
		const auto Open = SnapshotMaterialCompilerInput(*Material, Environment);
		ASSERT_TRUE(Open);
		EXPECT_TRUE(Open.Snapshot->FunctionOwners.empty());
		const auto& Default = Open.Snapshot->Input.IR.GetAttribute(Emissive);
		EXPECT_FALSE(Default.bExpression);
		EXPECT_EQ(Default.Literal, FMaterialProgramLiteral{});
		ASSERT_TRUE(History->Undo());
		EXPECT_TRUE(Material->GetExpressionInputForProperty(PackedPin)->IsConnected());
	}
	ASSERT_TRUE(Material->SetMaterialConfiguration({}));
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, false, false));
	ASSERT_TRUE(Material->SetMaterialConfiguration(Effect));
	{
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		EXPECT_TRUE(Testing::InputView(*Graph, Emissive)->bActive);
		EXPECT_FALSE(Testing::InputView(*Graph, PackedPin)->bActive);
	}
	LoadedCall = Cast<DMaterialExpressionFunctionCall>(Material->GetExpressionInputForProperty(Roughness)->Expression.Get());
	ASSERT_TRUE(LoadedCall);
	LoadedCall->Function = nullptr;
	const auto Individual = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(Individual);
	EXPECT_TRUE(Individual.Snapshot->FunctionOwners.empty());
	EXPECT_TRUE(Individual.Snapshot->Input.Sources.empty());
	const auto IndividualCompiled = MIR::Normalize(Individual.Snapshot->Input);
	ASSERT_TRUE(IndividualCompiled);
	EXPECT_EQ(IndividualCompiled.MaterialIdentity, Expected.MaterialIdentity);
	LoadedCall->Function = SavedFunction.Get();
	ASSERT_TRUE(Material->SetMaterialConfiguration({}));
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	const auto PackedSurface = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(PackedSurface);
	EXPECT_EQ(PackedSurface.Snapshot->FunctionOwners.size(), 1u);
	const auto& PackedIR = PackedSurface.Snapshot->Input.IR;
	const auto& Normal = PackedIR.GetAttribute(EMaterialProperty::MP_Normal);
	ASSERT_TRUE(Normal.bExpression);
	EXPECT_EQ(PackedIR.Nodes[Normal.ExpressionIndex].GetLiteral().Z, 1.f);
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, false, false));
	LoadedCall = Cast<DMaterialExpressionFunctionCall>(Material->GetExpressionInputForProperty(Roughness)->Expression.Get());
	ASSERT_TRUE(LoadedCall);
	LoadedCall->Function = nullptr;
	EXPECT_FALSE(SnapshotMaterialCompilerInput(*Material, Environment));
	{
		TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
		FMaterialPropertyOverrides Overrides;
		Overrides.bOverrideShadingModel = true;
		Overrides.Values.ShadingModel = EMaterialShadingModel::Unlit;
		ASSERT_TRUE(Instance->SetParentAndPropertyOverrides(Material, Overrides));
		const auto Unlit = SnapshotMaterialCompilerInput(*Instance, Environment);
		ASSERT_TRUE(Unlit) << FormatMaterialProgramDiagnostics(Unlit.Diagnostics);
		EXPECT_TRUE(Unlit.Snapshot->FunctionOwners.empty());
		ASSERT_TRUE(Instance->SetParentEditorOnly(nullptr));
	}
	LoadedCall->Function = SavedFunction.Get();
	const auto Restored = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(Restored);
	EXPECT_EQ(Restored.Snapshot->FunctionOwners.size(), 1u);
	const auto Compiled = MIR::Normalize(Restored.Snapshot->Input);
	ASSERT_TRUE(Compiled);
	EXPECT_EQ(Compiled.MaterialIdentity, Original.MaterialIdentity);
	SavedFunction.Reset();
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
}

TEST(FMaterialGraphPersistenceTests, TextureSamplingModeAndInactiveOperandsRoundTrip)
{
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "TextureSamplingRoundTrip";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/TextureSamplingRoundTrip/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureSamplingRoundTrip/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	auto Sample = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Sample"};
	Sample->ReadMode = EMaterialTextureReadMode::Level;
	Sample->MipValue.SetConstant({2.f});
	Sample->DDX.SetConstant({.125f,.25f});
	Sample->DDY.SetConstant({.5f,.75f});
	auto Cube = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameterCube>();
	Cube->Metadata = {.Id = FGuid::NewGuid(), .Name = "Cube"};
	Cube->ReadMode = EMaterialTextureReadMode::Grad;
	Cube->DDX.SetConstant({.125f,.25f,.5f});
	Cube->DDY.SetConstant({.5f,.75f,1.f});
	Cube->DefaultValue.SamplerState.AddressW = EMaterialSamplerAddressMode::ClampToEdge;
	Cube->DefaultValue.TextureFallback = EMaterialTextureFallback::Black;
	const auto SampleId = Sample->Id;
	const auto CubeId = Cube->Id;
	Cube->MipValue.Connection = {Sample.Get(), 2};
	FMaterialRootInputs Inputs;
	Inputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample.Get(), 1};
	Inputs.Get(EMaterialProperty::MP_Metallic) = {Cube.Get(), 3};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Sample.Get(), Cube.Get()}, Inputs));
	const auto Expected = CaptureExpressions(*Material);
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	Sample.Reset();
	Cube.Reset();
	ASSERT_TRUE(UnloadPackage(Path));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Material, nullptr);
	EXPECT_EQ(CaptureExpressions(*Material), Expected);
	const auto It = std::ranges::find_if(Material->GetExpressionCollection().Expressions,
		[](const auto& E) { return Cast<DMaterialExpressionTextureSampleParameter2D>(E.Get()) != nullptr; });
	ASSERT_NE(It, Material->GetExpressionCollection().Expressions.end());
	const auto* LoadedSample = Cast<DMaterialExpressionTextureSampleParameter2D>(It->Get());
	EXPECT_EQ(LoadedSample->ReadMode, EMaterialTextureReadMode::Level);
	EXPECT_EQ(LoadedSample->DDX.Constant, (std::vector<float>{.125f,.25f}));
	EXPECT_EQ(LoadedSample->DDY.Constant, (std::vector<float>{.5f,.75f}));
	const auto CubeIt = std::ranges::find_if(Material->GetExpressionCollection().Expressions,
		[](const auto& E) { return Cast<DMaterialExpressionTextureSampleParameterCube>(E.Get()) != nullptr; });
	ASSERT_NE(CubeIt, Material->GetExpressionCollection().Expressions.end());
	const auto* LoadedCube = Cast<DMaterialExpressionTextureSampleParameterCube>(CubeIt->Get());
	EXPECT_EQ(LoadedCube->ReadMode, EMaterialTextureReadMode::Grad);
	EXPECT_EQ(LoadedCube->DefaultValue.Dimension, EMaterialTextureDimension::TextureCube);
	EXPECT_EQ(LoadedCube->DefaultValue.SamplerState.AddressW, EMaterialSamplerAddressMode::ClampToEdge);
	EXPECT_EQ(LoadedCube->DefaultValue.TextureFallback, EMaterialTextureFallback::Black);
	EXPECT_EQ(LoadedCube->DDX.Constant, (std::vector<float>{.125f,.25f,.5f}));
	EXPECT_EQ(LoadedCube->MipValue.Connection.GetExpressionId(), SampleId);
	EXPECT_EQ(LoadedCube->MipValue.Connection.OutputIndex, 2);
	const auto* Emissive = Material->GetExpressionInputForProperty(EMaterialProperty::MP_EmissiveColor);
	ASSERT_NE(Emissive, nullptr);
	EXPECT_EQ(Emissive->GetExpressionId(), SampleId);
	EXPECT_EQ(Emissive->OutputIndex, 1);
	const auto* Metallic = Material->GetExpressionInputForProperty(EMaterialProperty::MP_Metallic);
	ASSERT_NE(Metallic, nullptr);
	EXPECT_EQ(Metallic->GetExpressionId(), CubeId);
	EXPECT_EQ(Metallic->OutputIndex, 3);
	const auto* Definition = Material->FindParameterDefinition("Cube");
	ASSERT_NE(Definition, nullptr);
	EXPECT_EQ(Definition->Value.GetTexture().Dimension, EMaterialTextureDimension::TextureCube);
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphPersistenceTests, SceneInputDomainCoordinatesAndFilteringSurvivePackageReload)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "SceneInputRoundTrip";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/SceneInputRoundTrip/", Root.generic_string() + "/");
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/SceneInputRoundTrip/Effect", Path));
	DMaterial* Material = nullptr; ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialConfiguration Configuration; Configuration.Domain = EMaterialDomain::PostProcess;
	Configuration.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	ASSERT_TRUE(Material->SetMaterialConfiguration(Configuration));
	auto Scene = Testing::MakeGraphExpression<DMaterialExpressionSceneTexture>();
	Scene->bFiltered = false; Scene->Coordinates.SetConstant({.25f,.75f});
	auto RGB = Testing::MakeGraphExpression<DMaterialExpressionComponentMask>(); RGB->SetChannels({true, true, true, false}); RGB->Input = {Scene.Get()};
	FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {RGB.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,2>{Scene.Get(),RGB.Get()}, Outputs));
	const auto Expected = CaptureExpressions(*Material);
	ASSERT_TRUE(SavePackage(Material->GetPackage())); Scene.Reset(); RGB.Reset();
	ASSERT_TRUE(UnloadPackage(Path));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path)); ASSERT_NE(Material,nullptr);
	EXPECT_EQ(Material->GetDomain(),EMaterialDomain::PostProcess); EXPECT_EQ(CaptureExpressions(*Material),Expected);
	{
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		const auto Emissive = EMaterialProperty::MP_EmissiveColor;
		const auto* Pin = Testing::ResolvePin(*Graph, Emissive);
		ASSERT_TRUE(Pin);
		EXPECT_EQ(Pin->GetOwningNode()->GetView().Inputs[Pin->DisplayIndex].MaterialProperty, Emissive);
		ASSERT_EQ(Pin->LinkedTo.size(), 1u);
		EXPECT_EQ(Pin->LinkedTo.front()->GetOwningNode()->GetMaterialExpression(),
			Material->GetExpressionInputForProperty(Emissive)->Expression.Get());
		ASSERT_TRUE(Testing::InputView(*Graph, EMaterialProperty::MP_BaseColor));
		EXPECT_FALSE(Testing::InputView(*Graph, EMaterialProperty::MP_BaseColor)->bActive);
		EXPECT_TRUE(Material->GetExpressionInputForProperty(EMaterialProperty::MP_BaseColor));
	}
	const auto Node = std::ranges::find_if(Material->GetExpressionCollection().Expressions, [](const auto& E) { return Cast<DMaterialExpressionSceneTexture>(E.Get()) != nullptr; });
	ASSERT_NE(Node,Material->GetExpressionCollection().Expressions.end());
	const auto* Loaded = Cast<DMaterialExpressionSceneTexture>(Node->Get()); EXPECT_FALSE(Loaded->bFiltered);
	EXPECT_EQ(Loaded->SceneTextureId,EMaterialSceneTextureId::PostProcessInput0);
	EXPECT_EQ(Loaded->GetInputName(0), "Coordinates");
	EXPECT_EQ(Loaded->GetInputValueType(0), EMaterialProgramValueType::Float2);
	EXPECT_EQ(Loaded->GetInput(0), &Loaded->Coordinates.Connection);
	EXPECT_EQ(Loaded->GetOutputValueType(0), EMaterialProgramValueType::Float4);
	EXPECT_EQ(Loaded->Coordinates.Constant,(std::vector<float>{.25f,.75f}));
	ASSERT_TRUE(Material->CompileEdits()) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics());
	ASSERT_TRUE(Material->GetAcceptedCompiledProgram());
	EXPECT_EQ(Material->GetAcceptedCompiledProgram()->GetShaderMap().Domain,EMaterialDomain::PostProcess);
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(EObjectFlags::Standalone);
}

TEST(FMaterialGraphPersistenceTests, Stage4ConfigurationsUndoRedoValueUpdatesAndReopenPreserveContracts)
{
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "Stage4History";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/Game/", Root.generic_string() + "/");
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/Game/MaterialContracts/M_Stage4History", Path));
	DMaterial* Material = nullptr; ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Weight = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Weight->Metadata = {.Id=FGuid::NewGuid(), .Name="LayerWeight"}; Weight->DefaultValue=.25f;
	auto Color = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
	Color->Metadata = {.Id=FGuid::NewGuid(), .Name="Emission"}; Color->DefaultValue={.2,.4,.6,1};
	const auto WeightId=Weight->Metadata.Id, ColorId=Color->Metadata.Id;
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Specular)={Weight.Get()};
	Outputs.Get(EMaterialProperty::MP_ClearCoat)={Weight.Get()};
	Outputs.Get(EMaterialProperty::MP_ClearCoatRoughness)={Weight.Get()};
	Outputs.Get(EMaterialProperty::MP_EmissiveColor)={Color.Get(), Color->GetOutput(0)->StoredIndex.value_or(0)};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,2>{Weight.Get(),Color.Get()},Outputs));
	Weight.Reset(); Color.Reset();
	std::array<FMaterialConfiguration,4> Configurations;
	Configurations[1].Properties.ShadingModel=EMaterialShadingModel::ClearCoat;
	Configurations[2].Properties.ShadingModel=EMaterialShadingModel::Unlit;
	Configurations[3].Domain=EMaterialDomain::PostProcess;
	Configurations[3].Properties.ShadingModel=EMaterialShadingModel::Unlit;
	std::vector<FXxHash128> Identities;
	std::string Evidence="variant,domain,model,identity,entries,value_compile_requests\n";
	for (uint32 Index=0;Index<Configurations.size();++Index)
	{
		SCOPED_TRACE(Index);
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		const auto Before=CaptureExpressions(*Material);
		const FMaterialConfiguration Previous{Material->GetDomain(),Material->GetStaticProperties()};
		Tests::FTestEditorTransactorOwner Transactions;

		std::vector<FMaterialGraphChangeSet> Changes;
		const auto Subscription=Material->GetGraphChanges().Subscribe(*Material,[&](const auto& Change) { Changes.push_back(Change); });
		ASSERT_TRUE(MaterialEditing::SetConfiguration(*Material, Configurations[Index]));
		if (Index)
		{
			ASSERT_EQ(Changes.size(),1u);
			EXPECT_TRUE(Changes.back().Has(EMaterialGraphChange::RootInputs));
			ASSERT_TRUE(Transactions->Undo()); EXPECT_EQ(Material->GetDomain(),Previous.Domain); EXPECT_EQ(Material->GetStaticProperties(),Previous.Properties);
			ASSERT_TRUE(Material->CompileEdits()); ASSERT_TRUE(Material->GetAcceptedCompiledProgram());
			EXPECT_EQ(Material->GetAcceptedCompiledProgram()->GetShaderMap().MaterialIdentity,Identities.back());
			ASSERT_TRUE(Transactions->Redo());
		}
		Material->GetGraphChanges().Unsubscribe(Subscription);
		EXPECT_EQ(Material->GetDomain(),Configurations[Index].Domain); EXPECT_EQ(Material->GetStaticProperties(),Configurations[Index].Properties);
		EXPECT_EQ(CaptureExpressions(*Material),Before); // Inactive roots and stable parameter IDs are retained.
		Transactions->Reset();
		const auto Revision=Material->GetMaterialCompileDebugInfo().AuthoredRevision;
		auto Invalid=Configurations[Index]; Invalid.Domain=EMaterialDomain::PostProcess; Invalid.Properties.ShadingModel=EMaterialShadingModel::ClearCoat;
		EXPECT_FALSE(MaterialEditing::SetConfiguration(*Material, Invalid)); EXPECT_FALSE(Transactions->CanUndo());
		Invalid.Domain=EMaterialDomain::Surface; Invalid.Properties.BlendMode=EMaterialBlendMode::Translucent;
		EXPECT_FALSE(MaterialEditing::SetConfiguration(*Material, Invalid)); EXPECT_FALSE(Transactions->CanUndo());
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision,Revision); EXPECT_EQ(CaptureExpressions(*Material),Before);
		ASSERT_TRUE(Material->CompileEdits()) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics());
		const auto Program=Material->GetAcceptedCompiledProgram(); ASSERT_TRUE(Program);
		EXPECT_FALSE(std::ranges::contains(Identities,Program->GetShaderMap().MaterialIdentity)); Identities.push_back(Program->GetShaderMap().MaterialIdentity);
		EXPECT_EQ(Program->GetShaderMap().Domain,Configurations[Index].Domain);
		const auto OriginalDebug=Material->GetMaterialCompileDebugInfo();
		Material->SetEditCompileMode(EMaterialEditCompileMode::Immediate);
		const auto Requests=GetMaterialCompilationStatistics().AcceptedRequests;
		for (const auto Id : {WeightId,ColorId})
		{
			const auto Original=Material->FindParameterDefinition(Id)->Value;
			const auto Value=Id==WeightId ? FMaterialParameterValue::MakeScalar(.5f+Index*.0625f)
				: FMaterialParameterValue::MakeVector4({.3+Index*.1,.2,.7,1});
			FMaterialEditorPreviewParameters Parameters(Material);
			auto Preview = Parameters.Find(Id);
			ASSERT_TRUE(Preview);
			PropertyEditor::FPropertyControl Edit;
			ASSERT_TRUE(Edit.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true));
			if (Id == WeightId) { ASSERT_TRUE(Durin::Testing::ApplyControlInput(Edit, Value.GetScalar())); }
			else { ASSERT_TRUE(Durin::Testing::ApplyControlInput(Edit, Value.GetVector4())); }
			ASSERT_TRUE(Edit.Finish(false));
			const auto Updated=Testing::CaptureMaterialRenderData(*Material); EXPECT_FALSE(Updated.IsError());
			ASSERT_TRUE(Updated.CompiledProgram); EXPECT_EQ(Updated.CompiledProgram->ShaderMap,Program->ShaderMap);
			const auto Field=std::ranges::find(Updated.Representation.GetLayout().Fields,Material->FindParameterDefinition(Id)->Name.ToString(),&FMaterialRenderField::ParameterId);
			EXPECT_EQ(Field!=Updated.Representation.GetLayout().Fields.end(),Id==ColorId || Index<2);
			if (Field!=Updated.Representation.GetLayout().Fields.end())
			{
				float Actual=0; std::memcpy(&Actual,Updated.Representation.GetUniformPayload().data()+Field->Offset,sizeof(float));
				EXPECT_FLOAT_EQ(Actual,Id==WeightId ? Value.GetScalar() : float(Value.GetVector4().x));
			}
			ASSERT_TRUE(Transactions->Undo()); EXPECT_EQ(Material->FindParameterDefinition(Id)->Value,Original);
			ASSERT_TRUE(Transactions->Redo()); EXPECT_EQ(Material->FindParameterDefinition(Id)->Value,Value);
			ASSERT_TRUE(Material->GetAcceptedCompiledProgram()); EXPECT_EQ(Material->GetAcceptedCompiledProgram()->ShaderMap,Program->ShaderMap);
			EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision,OriginalDebug.AuthoredRevision);
			EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId,OriginalDebug.RequestId);
		}
		EXPECT_EQ(GetMaterialCompilationStatistics().AcceptedRequests,Requests);
		Evidence+=std::format("{},{},{},{},{},{}\n",Index,uint32(Configurations[Index].Domain),uint32(Configurations[Index].Properties.ShadingModel),Program->GetShaderMap().ShaderMapId.ToString(),Program->GetShaderMap().Entries.size(),Material->GetMaterialCompileDebugInfo().RequestId-OriginalDebug.RequestId);
		{
			TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstance::CreateDynamic(Material)); ASSERT_TRUE(Instance);
			FAssetCompilingManager::Get().FinishCompilationForObject(*Instance);
			const auto BeforeInstance=Testing::CaptureMaterialRenderData(*Instance); ASSERT_TRUE(BeforeInstance.CompiledProgram); EXPECT_FALSE(BeforeInstance.IsError());
			const auto InstanceRequests=GetMaterialCompilationStatistics().AcceptedRequests;
			if (Index<2) ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = "LayerWeight"},FMaterialParameterValue::MakeScalar(.875f)));
			else EXPECT_FALSE(Instance->SetParameterValueByInfo({.Name = "LayerWeight"},FMaterialParameterValue::MakeScalar(.875f)));
			ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = "Emission"},FMaterialParameterValue::MakeVector4({.8,.2,.1,1})));
			const auto Updated=Testing::CaptureMaterialRenderData(*Instance); EXPECT_FALSE(Updated.IsError()); ASSERT_TRUE(Updated.CompiledProgram);
			EXPECT_EQ(Updated.CompiledProgram->ShaderMap,BeforeInstance.CompiledProgram->ShaderMap);
			for (const auto& Field:Updated.Representation.GetLayout().Fields)
				if (Field.ParameterId == std::string("LayerWeight") || Field.ParameterId == std::string("Emission")) { float Value; std::memcpy(&Value,Updated.Representation.GetUniformPayload().data()+Field.Offset,sizeof(Value)); EXPECT_FLOAT_EQ(Value,Field.ParameterId == std::string("LayerWeight") ? .875f : .8f); }
			if (Index<2) ASSERT_TRUE(Instance->ClearParameterValueByInfo({.Name = "LayerWeight"}));
			ASSERT_TRUE(Instance->ClearParameterValueByInfo({.Name = "Emission"}));
			const auto Cleared=Testing::CaptureMaterialRenderData(*Instance);
			EXPECT_EQ(Cleared.Representation.GetContentHash(),Testing::CaptureMaterialRenderData(*Material).Representation.GetContentHash());
			EXPECT_EQ(GetMaterialCompilationStatistics().AcceptedRequests,InstanceRequests);
			MarkAsGarbage(Instance.Get());
		}
		Transactions->Reset();
		const auto Expected=CaptureExpressions(*Material);
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
		ASSERT_TRUE(UnloadPackage(Path)); Material=nullptr;
		Material=LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path)); ASSERT_TRUE(Material);
		EXPECT_EQ(CaptureExpressions(*Material),Expected); EXPECT_FALSE(Material->GetPackage()->IsDirty());
		EXPECT_EQ(Material->GetDomain(),Configurations[Index].Domain); EXPECT_EQ(Material->GetStaticProperties(),Configurations[Index].Properties);
		ASSERT_TRUE(Material->CompileEdits()); ASSERT_TRUE(Material->GetAcceptedCompiledProgram());
		EXPECT_EQ(Material->GetAcceptedCompiledProgram()->GetShaderMap().ShaderMapId,Program->GetShaderMap().ShaderMapId);
	}
	// A combined domain/model edit in Immediate mode is one generation, including a return to a prior identity.
	Material->SetEditCompileMode(EMaterialEditCompileMode::Immediate);
	const auto ImmediateRequests=Material->GetMaterialCompileDebugInfo().RequestId;
	const auto ImmediateRevision=Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	uint32 Notifications=0;
	const auto Subscription=Material->GetGraphChanges().Subscribe(*Material,[&](const auto&) { ++Notifications; });
	ASSERT_TRUE(MaterialEditing::SetConfiguration(*Material, Configurations.front(),false));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId,ImmediateRequests+1);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision,ImmediateRevision+1);
	EXPECT_EQ(Notifications,1u); Material->GetGraphChanges().Unsubscribe(Subscription);
	ASSERT_TRUE(Material->GetAcceptedCompiledProgram()); EXPECT_EQ(Material->GetAcceptedCompiledProgram()->GetShaderMap().MaterialIdentity,Identities.front());
	if (const auto* Directory=std::getenv("DURIN_MATERIAL_STAGE4_CLOSURE_EVIDENCE_DIR")) ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Evidence)),std::filesystem::path(Directory)/"history-contracts.csv"));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(EObjectFlags::Standalone);
}

TEST(FMaterialGraphPersistenceTests, Stage4WorkingCopyAppliesDomainAndModelAcrossSaveAndReopen)
{
	InitializeDObjectSystem(); FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root=Testing::GetTestWorkDirectory()/"Stage4Apply";
	Testing::RemoveTestWorkDirectory(Root); Testing::RegisterMountPointForTests("/Game/",Root.generic_string()+"/");
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/Game/MaterialContracts/M_Apply",Path));
	DMaterial* Source=nullptr; ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path,Source));
	Source->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialConfiguration Initial; Initial.Properties.ShadingModel=EMaterialShadingModel::Unlit;
	ASSERT_TRUE(Source->SetMaterialConfiguration(Initial));
	FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({.25f,.5f,1.f});
	ASSERT_TRUE(Source->SetMaterialExpressions({},Outputs)); ASSERT_TRUE(SavePackage(Source->GetPackage()));
	std::array<FMaterialConfiguration,3> Configurations;
	Configurations[0]=Initial; Configurations[0].Domain=EMaterialDomain::PostProcess;
	Configurations[1].Properties.ShadingModel=EMaterialShadingModel::ClearCoat;
	for (const auto& Configuration:Configurations)
	{
		SCOPED_TRACE(uint32(Configuration.Domain));
		const auto OriginalDomain=Source->GetDomain(); const auto OriginalProperties=Source->GetStaticProperties();
		FMaterialRootInputs ExpectedOutputs=Outputs;
		auto ExpectedBindings = CaptureMaterialOutputBindings(ExpectedOutputs);
		{
			Tests::FTestEditorTransactorOwner Transactions;
			FMaterialEditingSession Session; std::string Error;
			ASSERT_TRUE(Session.Initialize(*Source,EMaterialEditCompileMode::Manual,Error)) << Error;
			auto* Draft=Session.GetWorkingMaterial(); ASSERT_TRUE(Draft);
			EXPECT_EQ(Draft->GetDomain(),OriginalDomain); EXPECT_EQ(Draft->GetStaticProperties(),OriginalProperties); EXPECT_FALSE(Session.HasUnappliedChanges());
			ASSERT_TRUE(MaterialEditing::SetConfiguration(*Draft, Configuration)); EXPECT_TRUE(Session.HasUnappliedChanges());
			EXPECT_EQ(Source->GetDomain(),OriginalDomain); EXPECT_EQ(Source->GetStaticProperties(),OriginalProperties); EXPECT_FALSE(Source->GetPackage()->IsDirty());
			ASSERT_TRUE(Transactions->Undo()); EXPECT_FALSE(Session.HasUnappliedChanges());
			ASSERT_TRUE(Transactions->Redo()); EXPECT_TRUE(Session.HasUnappliedChanges());
			if (Configuration.Domain==EMaterialDomain::PostProcess)
			{
				auto Scene=Testing::MakeGraphExpression<DMaterialExpressionSceneTexture>();
				auto RGB=Testing::MakeGraphExpression<DMaterialExpressionComponentMask>(); RGB->Input={Scene.Get()}; RGB->SetChannels({true, true, true, false});
				ExpectedOutputs.Get(EMaterialProperty::MP_EmissiveColor)={RGB.Get()};
				ExpectedBindings = CaptureMaterialOutputBindings(ExpectedOutputs);
				ASSERT_TRUE(Draft->SetMaterialExpressions(std::array<DMaterialExpression*,2>{Scene.Get(),RGB.Get()},ExpectedOutputs));
			}
			else ASSERT_TRUE(Draft->SetMaterialExpressions({},ExpectedOutputs));
			ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
			EXPECT_FALSE(Session.HasUnappliedChanges()); EXPECT_EQ(Source->GetDomain(),Configuration.Domain); EXPECT_EQ(Source->GetStaticProperties(),Configuration.Properties);
			ASSERT_TRUE(Source->GetAcceptedCompiledProgram()); EXPECT_EQ(Source->GetAcceptedCompiledProgram()->GetShaderMap().Domain,Configuration.Domain);
			ASSERT_TRUE(SavePackage(Source->GetPackage()));
		}
		ASSERT_TRUE(UnloadPackage(Path)); Source=LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path)); ASSERT_TRUE(Source);
		EXPECT_EQ(Source->GetDomain(),Configuration.Domain); EXPECT_EQ(Source->GetStaticProperties(),Configuration.Properties); EXPECT_EQ(CaptureMaterialOutputBindings(*Source), ExpectedBindings);
	}
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(EObjectFlags::Standalone);
}
