#include "MaterialShaderTestOutput.h"
#include "NativeDObjectTestSupport.h"
#include "PropertyEditor/PropertyEditSession.h"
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
#include "Asset/Load.h"
#include "Graph/MaterialEditingOperations.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "MaterialGraphTestSupport.h"
#include "MaterialResourceTestSupport.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "Widgets/MaterialEditingSession.h"
#include "NestedSurfaceTestFixture.h"

TEST(FMaterialGraphPersistenceTests, CustomDataReadsPreserveComponentCountsAcrossReload)
{
	using Type = EMaterialProgramValueType;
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

TEST(FMaterialGraphPersistenceTests, ReopenedExpressionsDeriveWidthsFromStoredDefaultsAndLinks)
{
	using Type = EMaterialProgramValueType;
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Registry;
	Testing::RegisterMountPointForTests("/ExpressionWidths/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ExpressionWidths/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Negate = Testing::MakeGraphExpression<DMaterialExpressionNegate>();
	auto Interpolator = Testing::MakeGraphExpression<DMaterialExpressionVertexInterpolator>();
	auto Add = Testing::MakeGraphExpression<DMaterialExpressionAdd>();
	auto Lerp = Testing::MakeGraphExpression<DMaterialExpressionLerp>();
	Negate->Input.SetConstant({1, 2});
	Interpolator->Input.SetConstant({3, 4, 5});
	Add->A = {Negate.Get()};
	Lerp->A = {Interpolator.Get()};
	const auto NegateId = Negate->Id;
	const auto InterpolatorId = Interpolator->Id;
	const auto AddId = Add->Id;
	const auto LerpId = Lerp->Id;
	ASSERT_TRUE(Material->SetMaterialExpressions(
		std::array<DMaterialExpression*, 4>{Negate.Get(), Interpolator.Get(), Add.Get(), Lerp.Get()}, {}));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Material);
	const auto& Expressions = Material->GetExpressionCollection().Expressions;
	auto* LoadedNegate = Cast<DMaterialExpressionNegate>(FindMaterialExpression(Expressions, NegateId));
	auto* LoadedInterpolator = Cast<DMaterialExpressionVertexInterpolator>(FindMaterialExpression(Expressions, InterpolatorId));
	auto* LoadedAdd = Cast<DMaterialExpressionAdd>(FindMaterialExpression(Expressions, AddId));
	auto* LoadedLerp = Cast<DMaterialExpressionLerp>(FindMaterialExpression(Expressions, LerpId));
	ASSERT_TRUE(LoadedNegate && LoadedInterpolator && LoadedAdd && LoadedLerp);
	EXPECT_EQ(LoadedNegate->Input.Constant, (std::vector<float>{1, 2}));
	EXPECT_EQ(LoadedInterpolator->Input.Constant, (std::vector<float>{3, 4, 5}));
	EXPECT_EQ(LoadedAdd->A.Expression.Get(), LoadedNegate);
	EXPECT_EQ(LoadedLerp->A.Expression.Get(), LoadedInterpolator);
	EXPECT_EQ(LoadedNegate->GetOutputValueType(0), Type::Float2);
	EXPECT_EQ(LoadedInterpolator->GetOutputValueType(0), Type::Float3);
	EXPECT_EQ(LoadedAdd->GetOutputValueType(0), Type::Float2);
	EXPECT_EQ(LoadedLerp->GetOutputValueType(0), Type::Float3);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST(FMaterialGraphPersistenceTests, DisconnectedNormalIgnoresRetainedConstantAcrossReload)
{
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
	TStrongObjectPtr<DMaterial> DefaultMaterial(NewObject<DMaterial>());
	ASSERT_TRUE(CompileGraphAndWait(*DefaultMaterial));
	const auto FlatIdentity = Durin::Testing::StageCodeHashes(*DefaultMaterial->GetGameThreadShaderMap());
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	const auto ConnectedIdentity = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
	EXPECT_NE(ConnectedIdentity, FlatIdentity);
	{
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		Tests::FTestEditorTransactorOwner History;
		EXPECT_FALSE(Graph->GetRootNode()->InlineInputNode(Testing::ResolvePin(*Graph->GetRootNode(), Pin)));
		Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, Pin));
		ASSERT_TRUE(CompileGraphAndWait(*Material));
		EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), FlatIdentity);
		ASSERT_TRUE(History->Undo());
		ASSERT_TRUE(CompileGraphAndWait(*Material));
		EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), ConnectedIdentity);
		ASSERT_TRUE(History->Redo());
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
	}
	ASSERT_TRUE(UnloadPackage(Path));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Material);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), FlatIdentity);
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
			Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, Key), false);
			EXPECT_EQ(*Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness), Initial);
			ASSERT_TRUE(SavePackage(Material->GetPackage()));
			Tests::FTestEditorTransactorOwner History;
			const std::array Moves{FMaterialGraphNodePosition{EMaterialGraphEndpoint::MaterialRoot, 600, -80},
				FMaterialGraphNodePosition{Scalar, 300, 160}};
			const auto Move = [&] {
				const auto Revision = Material->GetMaterialContentRevision();
				std::vector<FMaterialGraphChangeSet> Changes;
				const auto Handle = Material->GetGraphChanges().Subscribe(*Material, [&](const auto& Change) { Changes.push_back(Change); });
				const bool Moved = Graph->MoveSelection(Moves);
				Material->GetGraphChanges().Unsubscribe(Handle);
				ASSERT_TRUE(Moved);
				ASSERT_EQ(Changes.size(), 1u);
				EXPECT_TRUE(Changes.front().Has(EMaterialGraphChange::RootPosition));
				ASSERT_EQ(Changes.front().Nodes.size(), 1u);
				EXPECT_EQ(Changes.front().Nodes.front().NodeId, Scalar);
				EXPECT_EQ(Material->GetMaterialContentRevision(), Revision);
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
			Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, Key));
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
		const auto Revision = [&] { return Material->GetMaterialContentRevision(); };
		const auto Literal = [&] { return Graph->FindNode(Id)->GetView().Node.GetConstantLiteral().X; };
		const auto Connected = [&] { return Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Connection.GetExpressionId() == Id; };
		ASSERT_FALSE(Material->GetPackage()->IsDirty());
		const auto InitialCompile = Revision();
		EXPECT_FALSE(Graph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(std::numeric_limits<float>::infinity())));
		EXPECT_FALSE(Material->GetPackage()->IsDirty());
		EXPECT_EQ(Revision(), InitialCompile);
		EXPECT_EQ(History->GetQueueLength(), 0u);
		auto* SourceExpression = Graph->FindNode(Id)->GetMaterialExpression();
		SourceExpression->ClearFlags(EObjectFlags::Transactional);
		ASSERT_TRUE(Graph->GetSchema().TryCreateConnection(Testing::ResolvePin(*Graph, Input), Testing::ResolvePin(*Graph, Source)));
		EXPECT_FALSE(SourceExpression->HasAnyObjectFlags(EObjectFlags::Transactional));
		EXPECT_TRUE(Connected());
		EXPECT_EQ(History->GetQueueLength(), 1u);
		auto Before = Revision();
		const bool bConnectedWasDirty = Material->GetPackage()->IsDirty();
		const auto Repeated = Graph->GetSchema().TryCreateConnection(Testing::ResolvePin(*Graph, Input), Testing::ResolvePin(*Graph, Source),
			false, true);
		EXPECT_FALSE(Repeated);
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
			Schema.BreakPinLinks(Testing::ResolvePin(*Graph, Replacement));
			const bool bDisconnectedWasDirty = Asset->GetPackage()->IsDirty();
			Schema.BreakPinLinks(nullptr, true);
			Schema.BreakPinLinks(Testing::ResolvePin(*Graph, Replacement), true);
			Schema.BreakPinLinks(Testing::ResolvePin(*Graph, Input), true);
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
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	auto* Duplicate = Cast<DMaterial>(DuplicateObject(Material, Durin::GetTransientPackage(), "CopiedCoordinates").value());
	ASSERT_NE(Duplicate, nullptr);
	const auto* Copied = FindExpression<DMaterialExpressionTextureCoordinates>(*Duplicate, CoordinatesId);
	ASSERT_NE(Copied, nullptr);
	ASSERT_TRUE(Copied->Channel.Connection.IsConnected());
	EXPECT_EQ(Copied->Channel.Connection.Expression->GetOuter(), Duplicate);
	EXPECT_EQ(Copied->Channel.Connection.GetExpressionId(), ChannelId);
	MarkObjectHierarchyAsGarbage(Duplicate);
	// Release transient source expressions before unloading their duplicated package graph.
	Channel.Reset();
	Coordinates.Reset();
	ASSERT_TRUE(UnloadPackage(Path));
	Material = nullptr;
	{
		const auto Loaded = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		ASSERT_TRUE(Loaded);
		Material = Loaded;
	}
	ASSERT_NE(Material, nullptr);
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
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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
	const auto CheckParameters = [&](const DMaterial& Candidate) {
		ASSERT_EQ(Candidate.GetParameterDefinitions().size(), 65u);
		for (const auto& Expression : Graph.Expressions)
		{
			const auto* Parameter = Cast<DMaterialExpressionVector4Parameter>(Expression.Get());
			const auto* Definition = Candidate.FindParameterDefinition(Parameter->Metadata.Id);
			ASSERT_NE(Definition, nullptr);
			EXPECT_EQ(Definition->Name, Parameter->Metadata.Name);
			EXPECT_EQ(Definition->Value.GetVector4(), Parameter->DefaultValue);
		}
	};
	for (const auto Mode : {EPackageSaveMode::Complete, EPackageSaveMode::Delta})
	{
		ASSERT_TRUE(SavePackage(Material->GetPackage(), {.Mode = Mode}));
		ASSERT_TRUE(UnloadPackage(Path));
		std::optional<Durin::UnifiedError::FError> Error;
		Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), &Error);
		ASSERT_TRUE(Material) << (Error ? Error->ToString() : "");
		CheckParameters(*Material);
	}
	auto Copy = DuplicateObject(Material, Durin::GetTransientPackage(), "LargeParameterGraphCopy");
	ASSERT_TRUE(Copy);
	CheckParameters(**Copy);
	MarkObjectHierarchyAsGarbage(*Copy);
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialAssetCreationPersistenceTests, BuiltInMaterialsHaveCompletePersistentGraphPresentation)
{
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
		const auto Loaded = LoadObject<DMaterial>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadedError);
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
	const auto Call = Testing::CreatedNodeId(RootAuthoringGraph->InsertFunctionCall(*Function, 0, 0, false));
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
	const auto* OutputExpression = OutputTerminal->GetMaterialExpression();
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
		auto* Source = LoadObject<T>(Testing::MakePackageLeafAssetObjectPathForTests(SourcePath), &Error);
		ASSERT_TRUE(Source) << (Error ? Error->ToString() : Original);
		TStrongObjectPtr<T> KeepSource(Source);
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
			const auto Version = std::ranges::find(Tables.Metadata.CustomVersions, FMaterialGraphVersion::Guid, &FCustomVersion::Guid);
			ASSERT_NE(Version, Tables.Metadata.CustomVersions.end());
			EXPECT_EQ(Version->Version, FMaterialGraphVersion::CurrentVersion);
			const auto Name = std::is_same_v<T, DMaterial> ? "GraphPresentation" : "Presentation";
			const auto Owner = std::is_same_v<T, DMaterial> ? "Durin::DMaterial" : "Durin::DMaterialFunction";
			const auto AssetExport = std::ranges::find(Tables.Exports, Owner, &ObjectPackage::FPackageExport::ClassName);
			ASSERT_NE(AssetExport, Tables.Exports.end());
			EXPECT_FALSE(std::ranges::any_of(AssetExport->Properties, [&](const auto& Field) { return Field.FieldName == Name; }));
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
		auto* Package = CreatePackage(Path);
		ASSERT_TRUE(Package);
		const auto Copy = DuplicateObject(Source, Package, FName(Name));
		ASSERT_TRUE(Copy);
		auto* Asset = *Copy;
		if constexpr (std::is_same_v<T, DMaterialFunction>)
			EXPECT_EQ(Asset->GetFunctionSignature(), Source->GetFunctionSignature());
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
			ASSERT_TRUE(Graph->MoveSelection(std::array{FMaterialGraphNodePosition{MovedNode->NodeId, MovedNode->X, MovedNode->Y}}, false));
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
		if constexpr (std::is_same_v<T, DMaterialFunction>)
			EXPECT_EQ(Reopened->GetFunctionSignature(), Source->GetFunctionSignature());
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
	CheckCopy.operator()<DMaterial>("/Plugins/Water/Materials/WaterZoneSurface", "WaterCopy");
	CheckCopy.operator()<DMaterialFunction>("/Plugins/Water/Materials/WaterTextureSurface", "WaterDetailCopy");
	CheckCopy.operator()<DMaterialFunction>("/Plugins/Water/Materials/WaterRiverFlowmaps", "RiverFlowCopy");
#endif
	CheckCopy.operator()<DMaterial>("/Game/Materials/Metal/M_MetalRust", "MetalCopy");
	CheckCopy.operator()<DMaterialFunction>("/Engine/Materials/Functions/SampleNormal", "NormalCopy");
	CheckCopy.operator()<DMaterialFunction>("/Engine/Materials/Functions/SampleORM", "OrmCopy");
	CheckCopy.operator()<DMaterialFunction>("/Engine/Materials/Functions/UVTransform", "FunctionCopy");
}

TEST(FMaterialGraphPersistenceTests, PackedFunctionAndRetainedIndividualInputsRoundTripThroughInstance)
{
	FScopedOfflinePreparation Offline;
	Testing::FNestedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Material = Fixture.LoadMaterial();
	ASSERT_TRUE(Material);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	const auto Packed = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, false, false));
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	const auto Individual = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());
	ASSERT_NE(Packed, Individual);

	FPackagePath InstancePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/NestedSurface/MI_Surface", InstancePath));
	DMaterialInstanceConstant* Instance = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(InstancePath, Instance));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(UnloadPackage(InstancePath));
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());

	Instance = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(InstancePath));
	ASSERT_TRUE(Instance);
	Material = Cast<DMaterial>(Instance->GetParent());
	ASSERT_TRUE(Material);
	EXPECT_EQ(Material->GetObjectPath(), Testing::MakePackageLeafAssetObjectPathForTests(Fixture.MaterialPath).ToString());
	const auto Stored = Material->CaptureRootInputs();
	EXPECT_FALSE(Stored.bUseMaterialAttributes);
	const auto& Roughness = Stored.Get(EMaterialProperty::MP_Roughness);
	const auto* Scalar = Cast<DMaterialExpressionScalarConstant>(Roughness.Connection.Expression.Get());
	ASSERT_TRUE(Scalar);
	EXPECT_EQ(Scalar->Value, .75f);
	EXPECT_TRUE(Roughness.UseConstant);
	EXPECT_EQ(Roughness.Constant, std::vector<float>{.375f});

	ASSERT_TRUE(CompileGraphAndWait(*Material));
	ASSERT_TRUE(Instance->GetGameThreadShaderMap());
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Instance->GetGameThreadShaderMap()), Individual);
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	ASSERT_TRUE(Instance->GetGameThreadShaderMap());
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Instance->GetGameThreadShaderMap()), Packed);

	ASSERT_TRUE(UnloadPackage(InstancePath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Fixture.MaterialPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());
}

TEST(FMaterialGraphPersistenceTests, PostProcessCompilesStoredRootModeAcrossDomainChangesAndReload)
{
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
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	const auto Original = Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap());

	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	FMaterialConfiguration Effect{.Domain = EMaterialDomain::PostProcess};
	Effect.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	ASSERT_TRUE(Material->SetMaterialConfiguration(Effect));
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
	ASSERT_TRUE(CompileGraphAndWait(*Reference));
	const auto DefaultEffect = Durin::Testing::StageCodeHashes(*Reference->GetGameThreadShaderMap());
	FMaterialRootInputs ReferenceInputs;
	ReferenceInputs.Get(Emissive) = Roots.Get(Emissive);
	ASSERT_TRUE(Reference->SetMaterialExpressions({}, ReferenceInputs));
	ASSERT_TRUE(CompileGraphAndWait(*Reference));
	const auto IndividualEffect = Durin::Testing::StageCodeHashes(*Reference->GetGameThreadShaderMap());
	ASSERT_NE(IndividualEffect, DefaultEffect);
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
		ReferenceInputs.Get(Emissive).Connection = {Glow.Get()};
		ASSERT_TRUE(Reference->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Glow.Get()}, ReferenceInputs));
		ASSERT_TRUE(CompileGraphAndWait(*Reference));
		ASSERT_NE(Durin::Testing::StageCodeHashes(*Reference->GetGameThreadShaderMap()), IndividualEffect);
		ASSERT_TRUE(CompileGraphAndWait(*Material));
		EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), Durin::Testing::StageCodeHashes(*Reference->GetGameThreadShaderMap()));
		Tests::FTestEditorTransactorOwner History;
		Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, PackedPin));
		ASSERT_TRUE(CompileGraphAndWait(*Material));
		EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), DefaultEffect);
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
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), IndividualEffect);
	LoadedCall->Function = SavedFunction.Get();
	ASSERT_TRUE(Material->SetMaterialConfiguration({}));
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->GetCompilationOutput().Domain, EMaterialDomain::Surface);
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, false, false));
	LoadedCall = Cast<DMaterialExpressionFunctionCall>(Material->GetExpressionInputForProperty(Roughness)->Expression.Get());
	ASSERT_TRUE(LoadedCall);
	LoadedCall->Function = nullptr;
	EXPECT_FALSE(CompileGraphAndWait(*Material));
	EXPECT_FALSE(Material->GetMaterialResourceDiagnostics().empty());
	{
		TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
		FMaterialPropertyOverrides Overrides;
		Overrides.bOverrideShadingModel = true;
		Overrides.Values.ShadingModel = EMaterialShadingModel::Unlit;
		ASSERT_TRUE(Instance->SetParentAndPropertyOverrides(Material, Overrides));
		Instance->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
		ASSERT_TRUE(Instance->GetGameThreadShaderMap());
		EXPECT_EQ(Instance->GetGameThreadShaderMap()->GetCompilationOutput().StaticProperties.ShadingModel, EMaterialShadingModel::Unlit);
		ASSERT_TRUE(Instance->SetParentEditorOnly(nullptr));
	}
	LoadedCall->Function = SavedFunction.Get();
	ASSERT_TRUE(CompileGraphAndWait(*Material));
	EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), Original);
	SavedFunction.Reset();
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MaterialPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
}

TEST(FMaterialGraphPersistenceTests, SharedTextureDefaultsAndLocalSampleOperandsRoundTrip)
{
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "TextureSamplingRoundTrip";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/TextureSamplingRoundTrip/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureSamplingRoundTrip/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Sample = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Sample"};
	Sample->ReadMode = EMaterialTextureReadMode::Level;
	Sample->MipValue.SetConstant({2.f});
	Sample->DDX.SetConstant({.125f,.25f});
	Sample->DDY.SetConstant({.5f,.75f});
	auto UV = Testing::MakeGraphExpression<DMaterialExpressionVector2Constant>();
	UV->Value = {.2f, .7f};
	auto Peer = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	Peer->Metadata = Sample->Metadata;
	Peer->UV = {UV.Get()};
	auto Cube = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameterCube>();
	Cube->Metadata = {.Id = FGuid::NewGuid(), .Name = "Cube"};
	Cube->ReadMode = EMaterialTextureReadMode::Grad;
	Cube->DDX.SetConstant({.125f,.25f,.5f});
	Cube->DDY.SetConstant({.5f,.75f,1.f});
	Cube->DefaultValue.SamplerSource = ESamplerSourceMode::SharedClamp;
	Cube->DefaultValue.TextureFallback = EMaterialTextureFallback::Black;
	const auto SampleId = Sample->Id;
	const auto PeerId = Peer->Id;
	const auto UVId = UV->Id;
	const auto SharedId = Sample->Metadata.Id;
	const auto CubeId = Cube->Id;
	Cube->MipValue.Connection = {Sample.Get(), 2};
	FMaterialRootInputs Inputs;
	Inputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample.Get(), 1};
	Inputs.Get(EMaterialProperty::MP_Metallic) = {Cube.Get(), 3};
	ASSERT_TRUE(Material->SetMaterialExpressions(
		std::array<DMaterialExpression*, 4>{Sample.Get(), Peer.Get(), UV.Get(), Cube.Get()}, Inputs));
	Tests::FTestEditorTransactorOwner History;
	auto Default = Sample->DefaultValue;
	Default.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
	ASSERT_TRUE(Testing::WritePreviewParameter(*Material, SharedId, Default));
	ASSERT_TRUE(History->Undo());
	ASSERT_TRUE(History->Redo());
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	History->Reset();
	Sample.Reset();
	Peer.Reset();
	UV.Reset();
	Cube.Reset();
	ASSERT_TRUE(UnloadPackage(Path));
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Material, nullptr);
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 2u);
	const auto* Shared = Material->FindParameterDefinition(SharedId);
	ASSERT_NE(Shared, nullptr);
	EXPECT_EQ(Shared->Value.GetTexture().TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	const auto* LoadedSample = FindExpression<DMaterialExpressionTextureSampleParameter2D>(*Material, SampleId);
	const auto* LoadedPeer = FindExpression<DMaterialExpressionTextureSampleParameter2D>(*Material, PeerId);
	ASSERT_TRUE(LoadedSample && LoadedPeer);
	EXPECT_EQ(LoadedSample->Metadata.Id, SharedId);
	EXPECT_EQ(LoadedPeer->Metadata.Id, SharedId);
	EXPECT_FALSE(LoadedSample->UV.Connection.IsConnected());
	EXPECT_EQ(LoadedPeer->UV.Connection.GetExpressionId(), UVId);
	EXPECT_EQ(LoadedPeer->DefaultValue.TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	EXPECT_EQ(LoadedSample->ReadMode, EMaterialTextureReadMode::Level);
	EXPECT_EQ(LoadedSample->DDX.Constant, (std::vector<float>{.125f,.25f}));
	EXPECT_EQ(LoadedSample->DDY.Constant, (std::vector<float>{.5f,.75f}));
	const auto* LoadedCube = FindExpression<DMaterialExpressionTextureSampleParameterCube>(*Material, CubeId);
	ASSERT_NE(LoadedCube, nullptr);
	EXPECT_EQ(LoadedCube->ReadMode, EMaterialTextureReadMode::Grad);
	EXPECT_EQ(LoadedCube->DefaultValue.Dimension, EMaterialTextureDimension::TextureCube);
	EXPECT_EQ(LoadedCube->DefaultValue.SamplerSource, ESamplerSourceMode::SharedClamp);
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

static void CheckSceneInputRoundTrip(EMaterialSceneTextureId Id, bool Legacy = false)
{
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
	EXPECT_EQ(Configuration.Properties.BlendableLocation, EBlendableLocation::BL_SceneColorAfterTonemapping);
	EXPECT_EQ(Configuration.Properties.BlendablePriority, 0);
	EXPECT_TRUE(Configuration.Properties.bIsBlendable);
	EXPECT_FALSE(Configuration.Properties.bBlendableOutputAlpha);
	if (!Legacy)
	{
		Configuration.Properties.BlendableLocation = EBlendableLocation::BL_ReplacingTonemapper;
		Configuration.Properties.BlendablePriority = -23;
		Configuration.Properties.bBlendableOutputAlpha = true;
	}
	ASSERT_TRUE(Material->SetMaterialConfiguration(Configuration));
	auto Scene = Testing::MakeGraphExpression<DMaterialExpressionSceneTexture>();
	Scene->SceneTextureId = Id;
	Scene->bFiltered = false; Scene->Coordinates.SetConstant({.25f,.75f});
	auto RGB = Testing::MakeGraphExpression<DMaterialExpressionComponentMask>(); RGB->SetChannels({true, true, true, false}); RGB->Input = {Scene.Get()};
	FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {RGB.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,2>{Scene.Get(),RGB.Get()}, Outputs));
	ASSERT_TRUE(SavePackage(Material->GetPackage())); Scene.Reset(); RGB.Reset();
	ASSERT_TRUE(UnloadPackage(Path));
	if (Legacy)
	{
		const auto File = Root / "Effect.dasset";
		const auto Bytes = FFileHelper::LoadFileToArray(File);
		ASSERT_TRUE(Bytes);
		ObjectPackage::FLinkerTables Tables;
		ASSERT_TRUE(ObjectPackage::ReadPackage(*Bytes, {}, Path, Tables));
		const auto Version = std::ranges::find(Tables.Metadata.CustomVersions, FMaterialOutputVersion::Guid, &FCustomVersion::Guid);
		ASSERT_NE(Version, Tables.Metadata.CustomVersions.end());
		Version->Version = FMaterialOutputVersion::EditorOnlyRoots;
		Configuration.Properties.bIsBlendable = false;
		FByteBuffer Old, Bulk;
		ASSERT_TRUE(ObjectPackage::WritePackage(Tables, Old, Bulk));
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Old, File));
		Configuration.Properties.BlendableLocation = EBlendableLocation::BL_SceneColorBeforeBloom;
	}
	Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path)); ASSERT_NE(Material,nullptr);
	EXPECT_EQ(Material->GetDomain(), EMaterialDomain::PostProcess);
	EXPECT_EQ(Material->GetStaticProperties(), Configuration.Properties);
	auto* Copy = Cast<DMaterial>(DuplicateObject(Material, Durin::GetTransientPackage(), "BlendableCopy").value());
	ASSERT_TRUE(Copy);
	EXPECT_EQ(Copy->GetStaticProperties(), Configuration.Properties);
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
	EXPECT_EQ(Loaded->SceneTextureId, Id);
	EXPECT_EQ(Loaded->GetInputName(0), "Coordinates");
	EXPECT_EQ(Loaded->GetInputValueType(0), EMaterialProgramValueType::Float2);
	EXPECT_EQ(Loaded->GetInput(0), &Loaded->Coordinates.Connection);
	EXPECT_EQ(Loaded->GetOutputValueType(0), EMaterialProgramValueType::Float4);
	EXPECT_EQ(Loaded->Coordinates.Constant,(std::vector<float>{.25f,.75f}));
	ASSERT_TRUE(Material->CompileEdits()) << FormatMaterialProgramDiagnostics(Material->GetMaterialResourceDiagnostics());
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Material->GetGameThreadShaderMap()->GetCompilationOutput().Domain,EMaterialDomain::PostProcess);
	const auto& Entries = Material->GetGameThreadShaderMap()->GetCompilationOutput().Entries;
	ASSERT_EQ(Entries.size(), 1u);
	EXPECT_TRUE(std::ranges::contains(Entries.front().Requirements.SceneTextures,
		FMaterialSceneTextureRequirement{Id, EMaterialSceneTextureFilter::Point}));
	const auto Before = Material->GetGameThreadShaderMap();
	Configuration.Properties.BlendablePriority = 51;
	Configuration.Properties.bIsBlendable = !Configuration.Properties.bIsBlendable;
	Configuration.Properties.BlendableLocation = EBlendableLocation::BL_SceneColorAfterTonemapping;
	ASSERT_TRUE(Material->SetMaterialConfiguration(Configuration));
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Before);
	EXPECT_TRUE(Material->GetMaterialResourceStatus().IsReady());
	Configuration.Properties.bBlendableOutputAlpha = !Configuration.Properties.bBlendableOutputAlpha;
	ASSERT_TRUE(Material->SetMaterialConfiguration(Configuration));
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_NE(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()), Durin::Testing::StageCodeHashes(*Before));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(EObjectFlags::Standalone);
}

TEST(FMaterialGraphPersistenceTests, SceneInputDomainCoordinatesAndFilteringSurvivePackageReload)
{
	CheckSceneInputRoundTrip(EMaterialSceneTextureId::PostProcessInput0);
}

TEST(FMaterialGraphPersistenceTests, LegacyGenericDepthPreservesNumericPackageIdentity)
{
	// Reflected generic reads stored device depth as byte 1 before linear depth existed.
	constexpr auto LegacyDepth = static_cast<EMaterialSceneTextureId>(1);
	ASSERT_EQ(LegacyDepth, EMaterialSceneTextureId::DeviceDepth);
	CheckSceneInputRoundTrip(LegacyDepth, true);
}

TEST(FMaterialGraphPersistenceTests, LinearSceneDepthSurvivesPackageReload)
{
	CheckSceneInputRoundTrip(EMaterialSceneTextureId::SceneDepth);
}

TEST(FMaterialGraphPersistenceTests, ConfigurationsAndParameterValuesSurviveHistoryAndReopen)
{
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "ConfigurationHistory";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/Game/", Root.generic_string() + "/");
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/Game/MaterialContracts/M_ConfigurationHistory", Path));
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
	const auto WeightNode = Weight->Id;
	const auto CheckRoots = [&] {
		EXPECT_NE(Material->FindParameterDefinition(WeightId), nullptr);
		EXPECT_NE(Material->FindParameterDefinition(ColorId), nullptr);
		for (const auto Property : {EMaterialProperty::MP_Specular, EMaterialProperty::MP_ClearCoat, EMaterialProperty::MP_ClearCoatRoughness})
		{
			const auto* Input = Material->GetExpressionInputForProperty(Property);
			ASSERT_NE(Input, nullptr);
			EXPECT_EQ(Input->GetExpressionId(), WeightNode);
		}
	};
	Weight.Reset(); Color.Reset();
	std::array<FMaterialConfiguration,4> Configurations;
	Configurations[1].Properties.ShadingModel=EMaterialShadingModel::ClearCoat;
	Configurations[2].Properties.ShadingModel=EMaterialShadingModel::Unlit;
	Configurations[3].Domain=EMaterialDomain::PostProcess;
	Configurations[3].Properties.ShadingModel=EMaterialShadingModel::Unlit;
	Configurations[3].Properties.BlendableLocation = EBlendableLocation::BL_SceneColorBeforeBloom;
	Configurations[3].Properties.BlendablePriority = -7;
	std::vector<std::vector<FXxHash128>> Identities;
	for (uint32 Index=0;Index<Configurations.size();++Index)
	{
		SCOPED_TRACE(Index);
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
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
			ASSERT_TRUE(Material->CompileEdits()); ASSERT_TRUE(Material->GetGameThreadShaderMap());
			EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()),Identities.back());
			ASSERT_TRUE(Transactions->Redo());
		}
		Material->GetGraphChanges().Unsubscribe(Subscription);
		EXPECT_EQ(Material->GetDomain(),Configurations[Index].Domain); EXPECT_EQ(Material->GetStaticProperties(),Configurations[Index].Properties);
		CheckRoots();
		Transactions->Reset();
		const auto Revision=Material->GetMaterialContentRevision();
		auto Invalid=Configurations[Index]; Invalid.Domain=EMaterialDomain::PostProcess; Invalid.Properties.ShadingModel=EMaterialShadingModel::ClearCoat;
		EXPECT_FALSE(MaterialEditing::SetConfiguration(*Material, Invalid)); EXPECT_FALSE(Transactions->CanUndo());
		Invalid.Domain=EMaterialDomain::Surface; Invalid.Properties.BlendMode=EMaterialBlendMode::Translucent;
		EXPECT_FALSE(MaterialEditing::SetConfiguration(*Material, Invalid)); EXPECT_FALSE(Transactions->CanUndo());
		EXPECT_EQ(Material->GetMaterialContentRevision(), Revision);
		ASSERT_TRUE(Material->CompileEdits()) << FormatMaterialProgramDiagnostics(Material->GetMaterialResourceDiagnostics());
		const auto Program=Material->GetGameThreadShaderMap(); ASSERT_TRUE(Program);
		EXPECT_FALSE(std::ranges::contains(Identities,Durin::Testing::StageCodeHashes(*Program))); Identities.push_back(Durin::Testing::StageCodeHashes(*Program));
		EXPECT_EQ(Program->CompilationOutput.Domain,Configurations[Index].Domain);
		const auto OriginalRevision=Material->GetMaterialContentRevision();
		Material->SetEditCompileMode(EMaterialEditCompileMode::Immediate);
		const auto CheckParameter = [&](const DMaterialInterface& Owner, const FGuid& Id, const FMaterialParameterValue& Expected) {
			const auto Field = Program->FindParameterInput({.Name = Material->FindParameterDefinition(Id)->Name});
			ASSERT_EQ(Field.has_value(), Id == ColorId || Index < 2);
			if (!Field) return;
			const auto Actual = Owner.GetMaterialRenderParameters().FindNumeric(*Field);
			ASSERT_TRUE(Actual);
			ASSERT_EQ(Field->Type, Expected.GetType());
			if (Id == WeightId) EXPECT_FLOAT_EQ((*Actual)[0], Expected.GetScalar());
			else ExpectColorNear(FVector4f((*Actual)[0], (*Actual)[1], (*Actual)[2], (*Actual)[3]), FVector4f(Expected.GetVector4()));
		};
		for (const auto Id : {WeightId,ColorId})
		{
			const auto Original=Material->FindParameterDefinition(Id)->Value;
			const auto Value=Id==WeightId ? FMaterialParameterValue::MakeScalar(.5f+Index*.0625f)
				: FMaterialParameterValue::MakeVector4({.3+Index*.1,.2,.7,1});
			FMaterialEditorPreviewParameters Parameters(Material);
			auto Preview = Parameters.Find(Id);
			ASSERT_TRUE(Preview);
			PropertyEditor::FPropertyEditSession Edit;
			ASSERT_TRUE(Edit.Begin(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true));
			if (Id == WeightId) { ASSERT_TRUE(Edit.Update(Value.GetScalar())); }
			else { ASSERT_TRUE(Edit.Update(Value.GetVector4())); }
			ASSERT_TRUE(Edit.Commit());
			EXPECT_EQ(Testing::CaptureMaterialShaderMap(*Material), Program);
			CheckParameter(*Material, Id, Value);
			ASSERT_TRUE(Transactions->Undo()); EXPECT_EQ(Material->FindParameterDefinition(Id)->Value,Original);
			ASSERT_TRUE(Transactions->Redo()); EXPECT_EQ(Material->FindParameterDefinition(Id)->Value,Value);
			ASSERT_TRUE(Material->GetGameThreadShaderMap()); EXPECT_EQ(Material->GetGameThreadShaderMap(),Program);
			EXPECT_EQ(Material->GetMaterialContentRevision(),OriginalRevision);
		}
		{
			TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material)); ASSERT_TRUE(Instance);
			FAssetCompilingManager::Get().FinishCompilationForObject(*Instance);
			const auto Weight = FMaterialParameterValue::MakeScalar(.875f);
			const auto Emission = FMaterialParameterValue::MakeVector4({.8, .2, .1, 1});
			ASSERT_EQ(Instance->SetParameterValueByInfo({.Name = "LayerWeight"}, Weight).has_value(), Index < 2);
			ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = "Emission"}, Emission));
			ASSERT_EQ(Testing::CaptureMaterialShaderMap(*Instance), Program);
			CheckParameter(*Instance, WeightId, Weight);
			CheckParameter(*Instance, ColorId, Emission);
			if (Index < 2) ASSERT_TRUE(Instance->ClearParameterValueByInfo({.Name = "LayerWeight"}));
			ASSERT_TRUE(Instance->ClearParameterValueByInfo({.Name = "Emission"}));
			for (const auto Id : {WeightId, ColorId})
				CheckParameter(*Instance, Id, Material->FindParameterDefinition(Id)->Value);
			MarkAsGarbage(Instance.Get());
		}
		Transactions->Reset();
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
		ASSERT_TRUE(UnloadPackage(Path)); Material=nullptr;
		Material=LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path)); ASSERT_TRUE(Material);
		CheckRoots();
		EXPECT_FALSE(Material->GetPackage()->IsDirty());
		EXPECT_EQ(Material->GetDomain(),Configurations[Index].Domain); EXPECT_EQ(Material->GetStaticProperties(),Configurations[Index].Properties);
		ASSERT_TRUE(Material->CompileEdits()); ASSERT_TRUE(Material->GetGameThreadShaderMap());
		EXPECT_EQ(Material->GetGameThreadShaderMap()->ShaderMapId,Program->ShaderMapId);
	}
	// A combined domain/model edit in Immediate mode is one generation, including a return to a prior identity.
	Material->SetEditCompileMode(EMaterialEditCompileMode::Immediate);
	const auto ImmediateRevision=Material->GetMaterialContentRevision();
	uint32 Notifications=0;
	const auto Subscription=Material->GetGraphChanges().Subscribe(*Material,[&](const auto&) { ++Notifications; });
	ASSERT_TRUE(MaterialEditing::SetConfiguration(*Material, Configurations.front(),false));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	EXPECT_EQ(Material->GetMaterialContentRevision(),ImmediateRevision+1);
	EXPECT_EQ(Notifications,1u); Material->GetGraphChanges().Unsubscribe(Subscription);
	ASSERT_TRUE(Material->GetGameThreadShaderMap()); EXPECT_EQ(Durin::Testing::StageCodeHashes(*Material->GetGameThreadShaderMap()),Identities.front());
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(EObjectFlags::Standalone);
}

TEST(FMaterialGraphPersistenceTests, WorkingCopyAppliesDomainAndModelAcrossSaveAndReopen)
{
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root=Testing::GetTestWorkDirectory()/"ConfigurationApply";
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
			EXPECT_NE(Draft->GetPackage(), Source->GetPackage());
			EXPECT_EQ(Draft->GetStateId(), Source->GetStateId());
			EXPECT_EQ(CaptureMaterialOutputBindings(*Draft), CaptureMaterialOutputBindings(*Source));
			EXPECT_EQ(Draft->GetEditCompileMode(), EMaterialEditCompileMode::Manual);
			ASSERT_TRUE(Draft->GetGameThreadShaderMap());
			EXPECT_EQ(Draft->GetGameThreadShaderMap()->GetCompilationOutput().Domain, OriginalDomain);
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
			ASSERT_TRUE(Source->GetGameThreadShaderMap()); EXPECT_EQ(Source->GetGameThreadShaderMap()->GetCompilationOutput().Domain,Configuration.Domain);
			ASSERT_TRUE(SavePackage(Source->GetPackage()));
		}
		ASSERT_TRUE(UnloadPackage(Path)); Source=LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path)); ASSERT_TRUE(Source);
		EXPECT_EQ(Source->GetDomain(),Configuration.Domain); EXPECT_EQ(Source->GetStaticProperties(),Configuration.Properties); EXPECT_EQ(CaptureMaterialOutputBindings(*Source), ExpectedBindings);
	}
	ASSERT_TRUE(UnloadPackage(Path)); CollectGarbage(EObjectFlags::Standalone);
}
