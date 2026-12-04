#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Graph/MaterialEditingOperations.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Graph/MaterialGraphCommands.h"
#include "MaterialGraph.h"
#include "MaterialGraphPinTestSupport.h"
#include "MaterialGraphTestSupport.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionDescription.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionNumeric.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionVector4Parameter.h"

#if DURIN_MATERIAL_GRAPH_WATER_TESTS
#include "MaterialExpressionGerstnerWaves.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"

namespace
{
	class FMaterialGraphWaterMountEnvironment final : public ::testing::Environment
	{
		auto SetUp() -> void override
		{
			const auto Existing = FMountPaths::GetRegisteredMountPoints();
			std::vector<FMountPoint> Definitions(Existing.begin(), Existing.end());
			// The Water component's class default validates its asset paths during DObject startup.
			Definitions.push_back({.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
				.Root = std::filesystem::path(FPaths::RootDir()) / "Engine/Plugins/Water/Content"});
			Mounts = std::make_unique<Testing::FScopedMountRegistryFixture>(Definitions);
			ASSERT_TRUE(Mounts->IsValid()) << Mounts->GetError();
		}

		auto TearDown() -> void override { Mounts.reset(); }

		std::unique_ptr<Testing::FScopedMountRegistryFixture> Mounts;
	};

	[[maybe_unused]] const auto* WaterMountEnvironment =
		::testing::AddGlobalTestEnvironment(new FMaterialGraphWaterMountEnvironment);
}
#endif

TEST(FMaterialGraphOperationsTests, TextureSamplingPinsPreserveStoredOutputIndices)
{
	InitializeDObjectSystem();

	using Type = EMaterialProgramValueType;
	using Mode = EMaterialTextureReadMode;
	const auto SampleRows = SearchCatalog("texture sample");
	for (const auto Opcode : {DMaterialExpressionTextureSample2D::StaticClass(), DMaterialExpressionTextureSampleCube::StaticClass(), DMaterialExpressionTextureSampleParameter2D::StaticClass(), DMaterialExpressionTextureSampleParameterCube::StaticClass()})
	{
		const bool bCube = (Opcode == DMaterialExpressionTextureSampleCube::StaticClass()) || (Opcode == DMaterialExpressionTextureSampleParameterCube::StaticClass());
		const bool bParameter = (Opcode == DMaterialExpressionTextureSampleParameter2D::StaticClass()) || (Opcode == DMaterialExpressionTextureSampleParameterCube::StaticClass());
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

		TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
		FMaterialProgramLink Resource;
		if (!bParameter)
		{
			EXPECT_FALSE(Testing::CreateGraphCatalogNode(*AuthoringGraph, Opcode));
			const auto Texture = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionTextureParameter::StaticClass());
			ASSERT_TRUE(Texture) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Texture);
			if (bCube) ASSERT_TRUE(AuthoringGraph->FindNode(Texture->front())->SetTextureDimension(EMaterialTextureDimension::TextureCube, false));
			Resource = {Texture->front()};
		}
		const auto Sample = Testing::CreateGraphCatalogNode(*AuthoringGraph, Opcode, Resource);
		const auto Surface = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionMakeMaterialAttributes::StaticClass());
		ASSERT_TRUE(Sample) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Sample);
		ASSERT_TRUE(Surface) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Surface);
		const auto Id = Sample->front();
		const auto Target = Surface->front();
		const auto View = Testing::CaptureGraphView(*AuthoringGraph);
		const auto* Node = FindViewNode(View, Id);
		ASSERT_NE(Node, nullptr);
		const auto Row = std::ranges::find(SampleRows, Opcode, &FMaterialGraphCatalogEntry::ExpressionClass);
		ASSERT_NE(Row, SampleRows.end());
		auto* Expression = AuthoringGraph->FindNode(Id)->GetMaterialExpression();
		const auto Duplicated = DuplicateObject(Expression, Durin::GetTransientPackage(), NAME_None);
		ASSERT_TRUE(Duplicated);
		TStrongObjectPtr<DMaterialExpression> Draft(*Duplicated);
		auto* ReadMode = Draft->GetTextureSampleReadMode();
		ASSERT_NE(ReadMode, nullptr);
		const int32 Coordinate = bParameter ? 0 : 1;
		const int32 Mip = Coordinate + 1;
		const auto CoordinateType = bCube ? Type::Float3 : Type::Float2;
		ASSERT_EQ(Node->Inputs.size(), static_cast<size_t>(Mip + 3));
		std::vector<std::string> ExpectedNames;
		if (!bParameter) ExpectedNames.emplace_back("Texture");
		ExpectedNames.insert(ExpectedNames.end(), {bCube ? "Direction" : "UV", "Mip Value", "DDX", "DDY"});
		const auto* Default = Cast<DMaterialExpression>(Row->ExpressionClass->GetDefaultObject());
		ASSERT_EQ(Default->GetAuthoredInputCount(), ExpectedNames.size());
		for (int32 Index = 0; Index < static_cast<int32>(ExpectedNames.size()); ++Index)
		{
			EXPECT_EQ(Default->GetInputInfo(Index).GetCatalogName(), ExpectedNames[Index]);
			EXPECT_EQ(Node->Inputs[Index].Name, ExpectedNames[Index]);
			EXPECT_EQ(Expression->GetInputInfo(Index).Name, ExpectedNames[Index]);
		}
		EXPECT_EQ(Expression->GetInputName(Coordinate), bCube ? "Direction" : "UV");
		EXPECT_EQ(Expression->GetInputValueType(Coordinate), CoordinateType);
		EXPECT_EQ(Expression->IsInputConnectionRequired(0), !bParameter);
		EXPECT_FALSE(Expression->IsInputConnectionRequired(Coordinate));
		const auto* CoordinateInput = Expression->GetInput(Coordinate);
		ASSERT_NE(CoordinateInput, nullptr);
		EXPECT_FALSE(CoordinateInput->IsConnected());
		EXPECT_NE(Expression->GetInput(Mip), nullptr);
		EXPECT_FALSE(Node->Inputs[Mip].bActive);
		if (bCube)
		{
			const auto Direction = Testing::ExpressionInput(Id, Coordinate);
			EXPECT_FLOAT_EQ(Node->Inputs[Coordinate].InlineDefault.Literal.X, 1.f);
			ASSERT_TRUE(Testing::WriteInputDefault(Material.Get(), Direction, Node->Inputs[Coordinate].InlineDefault, false));
			const auto* Pin = Testing::InputView(*AuthoringGraph, Direction);
			ASSERT_NE(Pin, nullptr);
			EXPECT_TRUE(Pin->bUseConstant);
			EXPECT_EQ(Pin->RetainedConstant.Type, CoordinateType);
			EXPECT_FLOAT_EQ(Pin->RetainedConstant.Literal.X, 1.f);
			ASSERT_TRUE(Testing::WriteInputDefault(Material.Get(), Direction, {}, false));
			Pin = Testing::InputView(*AuthoringGraph, Direction);
			ASSERT_NE(Pin, nullptr);
			EXPECT_FALSE(Pin->bUseConstant);
			EXPECT_FLOAT_EQ(Pin->InlineDefault.Literal.X, 1.f);
		}
		for (const auto ModeValue : {Mode::Implicit, Mode::Level, Mode::Bias, Mode::Grad})
		{
			*ReadMode = ModeValue;
			for (int32 Index = 0; Index < static_cast<int32>(ExpectedNames.size()); ++Index)
				EXPECT_EQ(Draft->GetInputInfo(Index).Name, ExpectedNames[Index]);
			EXPECT_TRUE(Draft->GetInputInfo(Coordinate).bActive);
			EXPECT_EQ(Draft->GetInputInfo(Mip).bActive, ModeValue == Mode::Level || ModeValue == Mode::Bias);
			for (int32 Index : {Mip + 1, Mip + 2})
			{
				EXPECT_EQ(Draft->GetInputValueType(Index), CoordinateType);
				EXPECT_EQ(Draft->GetInputInfo(Index).bActive, ModeValue == Mode::Grad);
			}
		}
		std::vector<uint8> Indices;
		for (const auto& Output : Node->Outputs) Indices.push_back(Output.OutputIndex);
		std::vector<uint8> Expected{1, 2, 3, 4, 5, 0};
		if (bParameter) Expected.push_back(7);
		EXPECT_EQ(Indices, Expected);
		for (size_t Ordinal = 0; Ordinal < Expected.size(); ++Ordinal)
		{
			const uint8 Index = Expected[Ordinal];
			const auto Output = Expression->GetOutput(static_cast<int32>(Ordinal));
			ASSERT_TRUE(Output);
			EXPECT_EQ(Output->StoredIndex, Index);
			EXPECT_EQ(Output->Name, Node->Outputs[Ordinal].Name);
			ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Testing::ExpressionInput(Target, 0), FMaterialProgramLink{Id, Index}, true, false).DidChange());
			const auto Connected = Testing::CaptureGraphView(*AuthoringGraph);
			EXPECT_EQ(FindViewNode(Connected, Target)->Inputs[0].SourceType, Output->Type);
		}
		EXPECT_FALSE(Expression->GetOutput(static_cast<int32>(Expected.size())));
		const auto Input = Testing::ExpressionInput(Target, 0);
		EXPECT_FALSE(Testing::WriteConnection(Material.Get(), Input, FMaterialProgramLink{Id, 6}, true, false));
		ASSERT_NE(Testing::InputView(*AuthoringGraph, Input), nullptr);
		EXPECT_EQ(Testing::InputView(*AuthoringGraph, Input)->Link, (FMaterialProgramLink{Id, Expected.back()}));
	}
}

#if DURIN_MATERIAL_GRAPH_WATER_TESTS
TEST(FMaterialGraphOperationsTests, GerstnerWavesCreatesFromReflectedPins)
{
	InitializeDObjectSystem();

	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto* Class = DMaterialExpressionGerstnerWaves::StaticClass();
	const auto* Description = FindMaterialExpressionDescription(Class);
	ASSERT_NE(Description, nullptr);
	EXPECT_EQ(Description->ExpressionClass, Class);
	EXPECT_EQ(Cast<DMaterialExpression>(Class->GetDefaultObject())->GetOutputValueType(0), Type::Float3);

	const auto Rows = SearchCatalog("gerstner waves");
	ASSERT_EQ(Rows.size(), 1u);
	EXPECT_EQ(Rows.front().ExpressionClass, Class);
	EXPECT_EQ(Rows.front().ExpressionClass, Description->ExpressionClass);
	EXPECT_TRUE(SearchCatalog("gerstner waves", Type::Float).empty());
	const auto Menu = Graph->GetSchema().GetGraphContextActions(*Graph);
	const auto Id = MakeCreationAction(Rows.front()).Id;
	const auto Action = std::ranges::find(Menu, Id, &FMaterialGraphCreationAction::Id);
	ASSERT_NE(Action, Menu.end());
	const auto Created = Action->PerformAction(*Graph, 0, 0, nullptr, false);
	ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);
	const auto* Waves = (*Created)->GetMaterialExpression();
	ASSERT_NE(Waves, nullptr);
	const auto WavesId = Waves->Id;
	EXPECT_EQ(Waves->GetClass(), Class);
	EXPECT_EQ((*Created)->GetView().Node.ExpressionClass, Description->ExpressionClass);
	ASSERT_EQ((*Created)->GetView().Outputs.size(), 2u);

	EXPECT_FALSE(Testing::CreateGraphCatalogNode(*Graph, Rows.front(), 0, 0, {WavesId}, false));
	const auto Add = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionAdd::StaticClass());
	ASSERT_TRUE(Add);
	const auto Target = Testing::ExpressionInput(Add->front(), 0);
	const FMaterialProgramLink TangentNormal{WavesId, 1};
	const auto* Pin = Testing::ResolvePin(*Graph, TangentNormal);
	ASSERT_NE(Pin, nullptr);
	EXPECT_EQ(Pin->SourceIndex, 1);
	const auto& Output = Pin->GetOwningNode()->GetView().Outputs[Pin->DisplayIndex];
	EXPECT_EQ(Output.Name, "Tangent Normal");
	EXPECT_EQ(Output.Type, Type::Float3);
	EXPECT_FALSE(Output.PortId.IsValid());

	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Target, TangentNormal, false, false).DidChange());
	const auto* Input = Testing::InputView(*Graph, Target);
	ASSERT_NE(Input, nullptr);
	EXPECT_EQ(Input->Link, TangentNormal);
	EXPECT_EQ(Input->SourceType, Type::Float3);
	const auto* Expression = Testing::FindExpression(Material.Get(), Add->front());
	ASSERT_NE(Expression, nullptr);
	EXPECT_EQ(Expression->GetOutputValueType(0), Type::Float3);
	EXPECT_FALSE(Testing::WriteConnection(Material.Get(), Target, {WavesId, 2}, true, false));

	const auto Normal = EMaterialProperty::MP_Normal;
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, TangentNormal, Normal, false, false).DidChange());
	EXPECT_EQ(Material->GetExpressionInputForProperty(Normal)->OutputIndex, 1);
}
#endif

TEST(FMaterialGraphOperationsTests,
	MakeSurfaceCatalogAndAggregateCommandsAreAtomic)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	// This exercises authored graph commands and normalization, not shader publication.
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Catalog = EnumerateCatalog();
	const auto Entry = std::ranges::find(Catalog,
		DMaterialExpressionMakeMaterialAttributes::StaticClass(),
		[](const FMaterialGraphCatalogEntry& Value) {
			return Value.ExpressionClass;
		});
	ASSERT_NE(Entry, Catalog.end());
	EXPECT_EQ(Cast<DMaterialExpression>(Entry->ExpressionClass->GetDefaultObject())->GetOutputValueType(0), EMaterialProgramValueType::MaterialAttributes);
	EXPECT_TRUE(std::ranges::none_of(Catalog,
		[](const FMaterialGraphCatalogEntry& Value) {
			return Value.ExpressionClass == nullptr;
		}));
	auto AggregateGraph = Testing::MakePBRMaterialExpressionsForTest();
	auto Surface = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	const auto& Outputs = AggregateGraph.Outputs;
	for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		*Surface->GetExpressionInputForProperty(Field.Property) = Outputs.Get(Field.Property).Connection;
	AggregateGraph.Expressions.emplace_back(Surface.Get());
	AggregateGraph.Outputs = {};
	AggregateGraph.Outputs.Attributes = {Surface.Get()}; AggregateGraph.Outputs.bUseMaterialAttributes = true;
	ASSERT_TRUE(AggregateGraph.Apply(*Material));
	const FGuid SurfaceId = Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->GetExpressionId();
	ASSERT_TRUE(SurfaceId.IsValid());
	FMaterialGraphPresentation AggregatePresentation;
	AggregatePresentation.Nodes.push_back({SurfaceId, 100, 100});
	ASSERT_TRUE(Material->SetMaterialGraphPresentation(AggregatePresentation) != Durin::EMaterialGraphPresentationResult::Rejected);
	ASSERT_TRUE(Testing::WriteConnection(&*Material, EMaterialProperty::MP_MaterialAttributes, FMaterialProgramLink{}, true, false).DidChange());
	ASSERT_TRUE(Testing::WriteConnection(&*Material, EMaterialProperty::MP_MaterialAttributes, FMaterialProgramLink{SurfaceId}, true, false).DidChange());
	EXPECT_EQ(Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->GetExpressionId(),
		SurfaceId);
	EXPECT_FALSE(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.IsConnected());
	const auto Normalized = PrepareAuthoredMaterialProgram(*Material);
	ASSERT_TRUE(Normalized);
	EXPECT_FALSE(Normalized.IR.bAggregateAttributes);
	// Both authoring modes normalize to final per-property output roots.
	EXPECT_TRUE(Normalized.IR.GetAttribute(EMaterialProperty::MP_BaseColor).bExpression);

	TStrongObjectPtr<DMaterialGraph> MaterialEditorGraph(DMaterialGraph::Create(*Material));
	auto Payload = MaterialEditorGraph->CopySelection(std::array{SurfaceId});
	ASSERT_TRUE(Payload);
	EXPECT_TRUE(Payload->AggregateSurface.IsConnected());
	const auto Pasted = MaterialEditorGraph->Paste(*Payload, 300, 100, false);
	ASSERT_TRUE(Pasted);
	ASSERT_EQ(Pasted->size(), 1u);
	EXPECT_EQ(Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->Expression.Get(),
		Pasted->front()->GetMaterialExpression());
	ASSERT_TRUE(Testing::WriteConnection(&*Material, EMaterialProperty::MP_MaterialAttributes, FMaterialProgramLink{}, true, false).DidChange());
	EXPECT_FALSE(Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->IsConnected());
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, PaletteSearchFindsAliasesAndHonorsVisibility)
{
	InitializeDObjectSystem();
	const auto Rows = SearchCatalog("");
	for (const auto& Row : Rows)
	{
		const auto* Description = FindMaterialExpressionDescription(Row.ExpressionClass);
		ASSERT_NE(Description, nullptr);
		EXPECT_EQ(MakeCreationAction(Row).Category, Description->Category) << Row.OperationName;
	}
	for (const auto* Class : {DMaterialExpressionPrimitiveCustomData::StaticClass(), DMaterialExpressionInstanceCustomData::StaticClass(),
		DMaterialExpressionCollectionParameter::StaticClass(), DMaterialExpressionFunctionCall::StaticClass(),
		DMaterialExpressionFunctionInput::StaticClass(), DMaterialExpressionFunctionOutput::StaticClass()})
		EXPECT_FALSE(std::ranges::contains(Rows, Class, &FMaterialGraphCatalogEntry::ExpressionClass));

	for (const auto Query : {"texture coordinates", "UV Channel", "UVChannel"})
	{
		const auto Matches = SearchCatalog(Query);
		ASSERT_EQ(Matches.size(), 1u) << Query;
		EXPECT_EQ(Matches.front().ExpressionClass, DMaterialExpressionTextureCoordinates::StaticClass());
	}
	const auto Matches = SearchCatalog("MuLtIpLy");
	ASSERT_FALSE(Matches.empty());
	EXPECT_EQ(Matches.front().OperationName, "Multiply");
	EXPECT_EQ(MakeCreationAction(Matches.front()).Category, "Math");
}

TEST(FMaterialGraphOperationsTests, NodeCreationPolicyPreservesHostMenusAndOptionalSwitchInputs)
{
	InitializeDObjectSystem();

	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> MaterialGraph(DMaterialGraph::Create(*Material));
	TStrongObjectPtr<DMaterialGraph> FunctionGraph(DMaterialGraph::Create(*Function));
	const auto MenuEntry = [](const FMaterialGraphCreationAction& Action) -> DClass* {
		const auto* Entry = std::get_if<FMaterialGraphCatalogEntry>(&Action.Payload);
		return Entry ? Entry->ExpressionClass : nullptr;
	};
	const auto MaterialMenu = MaterialGraph->GetSchema().GetGraphContextActions(*MaterialGraph);
	const auto FunctionMenu = FunctionGraph->GetSchema().GetGraphContextActions(*FunctionGraph);
	EXPECT_TRUE(std::ranges::contains(MaterialMenu, DMaterialExpressionTextureSampleParameter2D::StaticClass(), MenuEntry));
	EXPECT_FALSE(std::ranges::contains(FunctionMenu, DMaterialExpressionTextureSampleParameter2D::StaticClass(), MenuEntry));
	EXPECT_TRUE(std::ranges::contains(FunctionMenu, DMaterialExpressionTextureSample2D::StaticClass(), MenuEntry));

	const auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	const auto FunctionInput = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	EXPECT_TRUE(Parameter->IsAllowedIn(Material.Get()));
	EXPECT_FALSE(Parameter->IsAllowedIn(Function.Get()));
	EXPECT_FALSE(FunctionInput->IsAllowedIn(Material.Get()));
	EXPECT_TRUE(FunctionInput->IsAllowedIn(Function.Get()));
	EXPECT_FALSE(FunctionGraph->CreateExpression(*Parameter, 0, 0, false));
	EXPECT_FALSE(MaterialGraph->CreateExpression(*FunctionInput, 0, 0, false));

	for (auto* Graph : {MaterialGraph.Get(), FunctionGraph.Get()})
	{
		const auto& Menu = Graph == MaterialGraph.Get() ? MaterialMenu : FunctionMenu;
		for (const auto Opcode : {DMaterialExpressionQualitySwitch::StaticClass(), DMaterialExpressionFeatureLevelSwitch::StaticClass()})
		{
			const auto Action = std::ranges::find(Menu, Opcode, MenuEntry);
			ASSERT_NE(Action, Menu.end());
			const auto Created = Action->PerformAction(*Graph, 0, 0, nullptr, false);
			ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);
			const auto* Expression = (*Created)->GetMaterialExpression();
			ASSERT_NE(Expression, nullptr);
			const auto& Inputs = (*Created)->GetView().Inputs;
			ASSERT_EQ(Inputs.size(), (Opcode == DMaterialExpressionQualitySwitch::StaticClass()) ? 3u : 4u);
			EXPECT_EQ(Inputs.front().Name, "Default");
			EXPECT_EQ(Inputs.front().InlineDefault.Kind, EMaterialInputDefaultKind::Literal);
			EXPECT_EQ(Inputs.front().InlineDefault.Type, Type::Float);
			EXPECT_FLOAT_EQ(Inputs.front().InlineDefault.Literal.X, 0.f);
			for (const auto& Input : Inputs)
			{
				EXPECT_FALSE(Expression->IsInputConnectionRequired(static_cast<int32>(Input.InputIndex)));
				EXPECT_FALSE(Input.Link.SourceNodeId.IsValid());
			}
		}
	}
}

TEST(FMaterialGraphOperationsTests, PaletteOffersOneActionPerCompatibleExpressionClass)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	const auto Catalog = EnumerateCatalog();
	const FMaterialSchema Schema;
	for (const auto Source : {std::optional<Type>{}, std::optional{Type::Float}, std::optional{Type::Float2},
		std::optional{Type::Float3}, std::optional{Type::Float4}, std::optional{Type::Texture2D}, std::optional{Type::StaticBool}})
	{
		const auto Rows = SearchCatalog(Catalog, {}, Source);
		for (const auto& Entry : Catalog)
		{
			if (!Entry.ExpressionClass->IsChildOf(DMaterialExpressionOperandArithmetic::StaticClass())) continue;
			SCOPED_TRACE(Entry.OperationName);
			bool bAllowed = !Source || *Source <= Type::Float4;
			if (Entry.ExpressionClass == DMaterialExpressionStaticSwitch::StaticClass()) bAllowed = !Source || Source == Type::StaticBool;
			if (Entry.ExpressionClass == DMaterialExpressionReflect::StaticClass()) bAllowed = bAllowed && Source != Type::Float;
			EXPECT_EQ(Schema.CanCreate(*Material, MakeCreationAction(Entry), Source), bAllowed);
			EXPECT_EQ(std::ranges::count(Rows, Entry.ExpressionClass, &FMaterialGraphCatalogEntry::ExpressionClass), bAllowed ? 1 : 0);
		}
	}
	const auto Rows = SearchCatalog(Catalog, {});
	for (const auto Class : {DMaterialExpressionScalarParameter::StaticClass(), DMaterialExpressionVector4Parameter::StaticClass(),
		DMaterialExpressionTextureParameter::StaticClass(), DMaterialExpressionAppendVector::StaticClass(),
		DMaterialExpressionComponentMask::StaticClass()})
		EXPECT_EQ(std::ranges::count(Rows, Class, &FMaterialGraphCatalogEntry::ExpressionClass), 1);
	for (const auto Opcode : {DMaterialExpressionMakeVector2::StaticClass(), DMaterialExpressionMakeVector3::StaticClass(), DMaterialExpressionMakeVector4::StaticClass(), DMaterialExpressionSplat2::StaticClass(), DMaterialExpressionSplat3::StaticClass(), DMaterialExpressionSplat4::StaticClass()})
	{
		EXPECT_TRUE(std::ranges::contains(Catalog, Opcode, &FMaterialGraphCatalogEntry::ExpressionClass));
		EXPECT_FALSE(std::ranges::contains(Rows, Opcode, &FMaterialGraphCatalogEntry::ExpressionClass));
	}
	for (const auto Query : {"component mask", "truncate"})
	{
		const auto Matches = SearchCatalog(Catalog, Query, Type::Float3);
		ASSERT_EQ(Matches.size(), 1u) << Query;
		EXPECT_EQ(Matches.front().ExpressionClass, DMaterialExpressionComponentMask::StaticClass());
	}
	const auto Channels = SearchCatalog(Catalog, "channels", Type::Texture2D);
	EXPECT_FALSE(std::ranges::contains(Channels, DMaterialExpressionComponentMask::StaticClass(), &FMaterialGraphCatalogEntry::ExpressionClass));
	const auto Samples = SearchCatalog(Catalog, "sample", Type::Texture2D);
	const auto Sample = std::ranges::find(Samples, DMaterialExpressionTextureSample2D::StaticClass(), &FMaterialGraphCatalogEntry::ExpressionClass);
	ASSERT_NE(Sample, Samples.end());
	EXPECT_TRUE(Schema.CanCreate(*Material, MakeCreationAction(*Sample), Type::Texture2D));
}

TEST(FMaterialGraphOperationsTests, DragFromVectorPinCreatesAndConnectsAdaptiveMath)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;

	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	for (DObject* Owner : {static_cast<DObject*>(Material.Get()), static_cast<DObject*>(Function.Get())})
	{
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Owner));
		for (const auto Width : {Type::Float, Type::Float3})
		{
			const auto Source = Testing::CreateGraphCatalogNode(*Graph, Testing::GetConstantExpressionClass(Width));
			ASSERT_TRUE(Source);
			const auto SourceId = Source->front();
			const auto Address = FMaterialProgramLink{SourceId};
			const auto Actions = Graph->GetSchema().GetGraphContextActions(*Graph, Testing::ResolvePin(*Graph, Address));
			for (const auto Opcode : {DMaterialExpressionAdd::StaticClass(), DMaterialExpressionNormalize::StaticClass()})
			{
				const auto Matches = [&](const FMaterialGraphCreationAction& Action) {
					const auto* Entry = std::get_if<FMaterialGraphCatalogEntry>(&Action.Payload);
					return Entry && Entry->ExpressionClass == Opcode;
				};
				ASSERT_EQ(std::ranges::count_if(Actions, Matches), 1);
				const auto Action = std::ranges::find_if(Actions, Matches);
				const auto Created = Action->PerformAction(*Graph, 120, 200, Testing::ResolvePin(*Graph, Address), false).transform(Testing::GraphNodeId);
				ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);
				const auto* Node = Graph->FindNode(Created.value());
				ASSERT_NE(Node, nullptr);
				const auto* Input = Node->GetInputPin(0);
				const auto* Output = Graph->FindNode(SourceId)->GetOutputPin(0);
				ASSERT_NE(Input, nullptr);
				ASSERT_NE(Output, nullptr);
				ASSERT_EQ(Input->LinkedTo.size(), 1u);
				EXPECT_EQ(Input->LinkedTo.front(), Output);
				EXPECT_TRUE(std::ranges::contains(Output->LinkedTo, Input));
				EXPECT_EQ(Node->GetView().Inputs.front().SourceType, Width);
				EXPECT_EQ(Node->GetView().Outputs.front().Type, Width);
			}
		}
	}
}

namespace
{
	void ExpectCatalogNodeView(const FMaterialGraphCatalogEntry& Entry, DMaterial& Material,
		DMaterialGraph& AuthoringGraph, DMaterialExpression& Created)
	{
		EXPECT_EQ(Created.GetClass(), Entry.ExpressionClass);
		EXPECT_EQ(Created.GetOuter(), &Material);
		const auto View = Testing::CaptureGraphView(AuthoringGraph);
		EXPECT_EQ(View.Nodes.size(), Material.GetExpressionCollection().Expressions.size() + 1);
		for (const FMaterialGraphNodeView& Node : View.Nodes)
		{
			EXPECT_FALSE(Node.PrimaryLabel.empty());
			if (Node.Node.bMaterialOutput) { EXPECT_EQ(Node.Inputs.size(), FMaterialAttributeDefinitionMap::GetDefinitions().size() + 1); continue; }
			const auto Expression = std::ranges::find_if(Material.GetExpressionCollection().Expressions,
				[&](const auto& Value) { return Value->Id == Node.Node.Id; });
			ASSERT_NE(Expression, Material.GetExpressionCollection().Expressions.end());
			EXPECT_EQ(Node.Inputs.size(), (*Expression)->GetAuthoredInputCount());
			for (const FMaterialGraphPinView& Input : Node.Inputs)
			{
				EXPECT_FALSE(Input.Name.empty());
				EXPECT_FALSE(Input.AcceptedTypes.empty());
			}
		}
		const auto* Viewed = FindViewNode(View, Created.Id);
		ASSERT_NE(Viewed, nullptr);
		EXPECT_EQ(Viewed->Node.ExpressionClass, Entry.ExpressionClass);
		EXPECT_EQ(Viewed->Inputs.size(), Created.GetAuthoredInputCount());
		for (int32 Ordinal = 0; Ordinal < static_cast<int32>(Viewed->Outputs.size()); ++Ordinal)
			EXPECT_EQ(Created.GetOutputValueType(Ordinal), Viewed->Outputs[Ordinal].Type);
		EXPECT_FALSE(Created.GetOutput(static_cast<int32>(Viewed->Outputs.size())));
		if (Created.GetOutput(0) && !Created.GetTextureSampleInfo() && !Cast<DMaterialExpressionGetMaterialAttributes>(&Created))
		{
			EXPECT_EQ(Created.GetClass(), Viewed->Node.ExpressionClass);
			EXPECT_EQ(Created.GetOutputValueType(0), Viewed->Node.ResultType);
			for (const auto& Input : Viewed->Inputs)
			{
				const auto Index = static_cast<int32>(Input.InputIndex);
				EXPECT_EQ(Created.GetInputName(Index), Input.Name);
				EXPECT_NE(Created.GetInput(Index), nullptr);
				if (const auto Type = Created.GetInputValueType(Index))
					EXPECT_TRUE(std::ranges::contains(Input.AcceptedTypes, *Type));
			}
		}
		if (Entry.ExpressionClass == DMaterialExpressionVector3Constant::StaticClass())
		{
			EXPECT_EQ(Viewed->PrimaryLabel, "Constant");
			ASSERT_EQ(Viewed->Outputs.size(), 1u);
			EXPECT_EQ(Viewed->Outputs.front().Type, EMaterialProgramValueType::Float3);
		}
		VisitMaterialExpressionInputs(Created, [&](uint32 Index, FMaterialExpressionInput& Input) {
			ASSERT_LT(Index, Viewed->Inputs.size());
			const auto& Link = Viewed->Inputs[Index].Link;
			EXPECT_EQ(Link.SourceNodeId, Input.GetExpressionId());
			EXPECT_EQ(Link.SourceOutputId, Input.GetOutputId());
			if (!Link.SourceOutputId.IsValid()) EXPECT_EQ(Link.SourceOutputIndex, Input.OutputIndex);
			const auto Numeric = Created.GetNumericInputDefault(static_cast<int32>(Index));
			if (!Numeric) return;
			EXPECT_EQ(Viewed->Inputs[Index].bUseConstant, Numeric->UseConstant);
			const auto& Retained = Viewed->Inputs[Index].RetainedConstant;
			const std::array Components{Retained.Literal.X, Retained.Literal.Y, Retained.Literal.Z, Retained.Literal.W};
			ASSERT_LE(Numeric->Constant.size(), Components.size());
			for (size_t C = 0; C < Numeric->Constant.size(); ++C) EXPECT_EQ(Numeric->Constant[C], Components[C]);
		});
	}
}

TEST(FMaterialGraphOperationsTests, CatalogShapesCreateExpectedNodesAndAgreeWithRuntimeValidation)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Catalog = EnumerateCatalog();
	ASSERT_TRUE(std::ranges::contains(Catalog, DMaterialExpressionVector3Constant::StaticClass(),
		&FMaterialGraphCatalogEntry::ExpressionClass));
	ASSERT_TRUE(std::ranges::contains(Catalog, DMaterialExpressionSingleLayerWaterOutput::StaticClass(),
		&FMaterialGraphCatalogEntry::ExpressionClass));
	// Build the immutable source expressions once for the pin compatibility matrix.
	Testing::FTestMaterialExpressionGraph Graph;
	FMaterialParameterDefinition Texture;
	Texture.Id = FGuid::NewGuid(); Texture.Name = "SignatureTexture";
	Texture.Type = EMaterialParameterType::Texture; Texture.Value = FMaterialParameterValue::MakeTexture(nullptr);
	auto Cube = Texture; Cube.Id = FGuid::NewGuid(); Cube.Name = "SignatureCube"; Cube.Value = FMaterialParameterValue::MakeTextureCube(nullptr);
	const std::array Definitions{Texture, Cube};
	std::function<FMaterialExpressionInput(Type)> AddSource = [&](Type ValueType) {
		if (ValueType == Type::Texture2D || ValueType == Type::TextureCube)
			return Testing::MakeLink(Graph.Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::TextureParameter, {}}}, ValueType, {}, ValueType == Type::TextureCube ? Cube.Id : Texture.Id, {}, Definitions));
		std::vector<FMaterialExpressionInput> Inputs;
			if (ValueType == Type::MaterialAttributes)
				for (uint32 Index = 0; Index < FMaterialAttributeDefinitionMap::GetDefinitions().size(); ++Index)
				{
					auto Source = AddSource(GetMaterialSurfaceOutputType(FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property));
					if (FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property == EMaterialProperty::MP_Normal)
					{
						Cast<DMaterialExpressionVector3Constant>(Source.Expression.Get())->bTangentSpaceNormal = true;
					}
					Inputs.push_back(Source);
				}
		return Testing::MakeLink(Graph.Add(ValueType == Type::MaterialAttributes ? MIR::FInstruction{MIR::FMakeMaterialAttributes{}} : MIR::FInstruction{MIR::FConstant{}},
			ValueType, std::move(Inputs), {}, ValueType == Type::Float3 ? FMaterialProgramLiteral{1,0,0} : FMaterialProgramLiteral{}));
	};
	std::array<FMaterialExpressionInput, static_cast<size_t>(Type::MaterialAttributes) + 1> Sources;
	std::array<std::vector<DMaterialExpression*>, static_cast<size_t>(Type::MaterialAttributes) + 1> SourceExpressions;
		for (uint32 I = 0; I < Sources.size(); ++I)
	{
		const auto First = Graph.Expressions.size();
		Sources[I] = AddSource(static_cast<Type>(I));
			for (size_t J = First; J < Graph.Expressions.size(); ++J) SourceExpressions[I].push_back(Graph.Expressions[J].Get());
		}
		const auto NormalFirst = Graph.Expressions.size();
		const auto NormalSource = AddSource(Type::Float3);
		Cast<DMaterialExpressionVector3Constant>(NormalSource.Expression.Get())->bTangentSpaceNormal = true;
		std::vector<DMaterialExpression*> NormalExpressions;
		for (size_t J = NormalFirst; J < Graph.Expressions.size(); ++J)
			NormalExpressions.push_back(Graph.Expressions[J].Get());
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Entry : Catalog)
	{
		SCOPED_TRACE(Entry.OperationName);
		const auto* Default = Cast<DMaterialExpression>(Entry.ExpressionClass->GetDefaultObject());
		const auto InputCount = Default->GetAuthoredInputCount();
		const auto TypesForInput = [&](uint32 Index) { return Default->GetInputInfo(Index).GetAcceptedValueTypes(); };
		ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
		FMaterialProgramLink Prerequisite;
		std::optional<Type> FirstType;
		if (InputCount > 0)
		{
			ASSERT_FALSE(TypesForInput(0).empty());
			FirstType = TypesForInput(0).front();
		}
		const bool bWaterOutput = Entry.ExpressionClass == DMaterialExpressionSingleLayerWaterOutput::StaticClass();
		if (bWaterOutput)
		{
			const auto Blank = Testing::CreateGraphCatalogNode(*AuthoringGraph, Entry, 0, 0, {}, false);
			ASSERT_TRUE(Blank) << FormatMaterialGraphCommandResult(Blank);
			ASSERT_EQ(Blank->size(), 1u);
			const auto* Node = AuthoringGraph->FindNode(Blank->front());
			ASSERT_TRUE(Node);
			ASSERT_EQ(Node->GetView().Inputs.size(), InputCount);
			for (const auto& Input : Node->GetView().Inputs)
				EXPECT_FALSE(Input.Link.SourceNodeId.IsValid());
			ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
		}
		const bool bClamp = Entry.ExpressionClass == DMaterialExpressionClamp::StaticClass();
		if (bClamp || bWaterOutput || FirstType == Type::MaterialAttributes || FirstType == Type::Texture2D || FirstType == Type::TextureCube)
		{
			const auto Opcode = (bWaterOutput || bClamp) ? Testing::GetConstantExpressionClass(*FirstType)
				: FirstType == Type::MaterialAttributes ? DMaterialExpressionMakeMaterialAttributes::StaticClass() : DMaterialExpressionTextureParameter::StaticClass();
			const auto Found = std::ranges::find_if(Catalog, [&](const auto& Entry) { return Entry.ExpressionClass == Opcode; });
			ASSERT_NE(Found, Catalog.end());
			const auto Created = Testing::CreateGraphCatalogNode(*AuthoringGraph, *Found, 0, 0, {}, false);
			ASSERT_TRUE(Created);
			if (FirstType == Type::TextureCube)
				ASSERT_TRUE(AuthoringGraph->FindNode(Created->front())->SetTextureDimension(EMaterialTextureDimension::TextureCube, false));
			Prerequisite = {Created->front()};
		}
		const auto Created = Testing::CreateGraphCatalogNode(*AuthoringGraph, Entry, 0, 0, Prerequisite, false);
		ASSERT_TRUE(Created) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Created);
		ASSERT_EQ(Created->size(), (Entry.ExpressionClass == DMaterialExpressionStaticSwitch::StaticClass()) ? 2u : 1u);
		const auto* Node = AuthoringGraph->FindNode(Created->front());
		ASSERT_NE(Node, nullptr);
		auto* Original = Node->GetMaterialExpression();
		ASSERT_NE(Original, nullptr);
		ASSERT_NO_FATAL_FAILURE(ExpectCatalogNodeView(Entry, *Material, *AuthoringGraph, *Original));
		if (bWaterOutput)
		{
			ASSERT_FALSE(Node->GetView().Inputs.empty());
			EXPECT_EQ(Node->GetView().Inputs.front().Link, Prerequisite);
			for (const auto& Input : Node->GetView().Inputs | std::views::drop(1))
				EXPECT_FALSE(Input.Link.SourceNodeId.IsValid());
		}
		if (InputCount == 0) continue;
		// Static selectors have an authoring-only condition or optional exact
		// branches with Default fallback; their semantic matrix is covered by
		// dedicated selector tests rather than this all-pins-required shape test.
		if ((Entry.ExpressionClass == DMaterialExpressionStaticSwitch::StaticClass())
			|| (Entry.ExpressionClass == DMaterialExpressionQualitySwitch::StaticClass())
			|| (Entry.ExpressionClass == DMaterialExpressionFeatureLevelSwitch::StaticClass())) continue;
		ASSERT_EQ(Original->GetAuthoredInputCount(), InputCount);
		TStrongObjectPtr<DMaterialExpression> Target(DuplicateObject(Original, Durin::GetTransientPackage(), NAME_None).value());
		for (uint32 Pin = 0; Pin < InputCount; ++Pin)
			for (Type SourceType : {Type::Float, Type::Float2, Type::Float3, Type::Float4,
				Type::Texture2D, Type::TextureCube, Type::MaterialAttributes})
			{
				SCOPED_TRACE(std::format("{} pin {} source {}", Entry.OperationName, Pin, static_cast<uint8>(SourceType)));
					Expressions.clear();
					std::array<bool, static_cast<size_t>(Type::MaterialAttributes) + 1> Included{};
					bool bNormalIncluded = false;
			VisitMaterialExpressionInputs(*Target, [&](uint32 Index, FMaterialExpressionInput& Input) {
					if ((Entry.ExpressionClass == DMaterialExpressionAppendVector::StaticClass()) && Index == 1 && Pin == 0 && SourceType == Type::Float4)
					{
						Input = {};
						return;
					}
					// Reflect requires a matching vector on the other operand.
					const bool MatchReflect = Entry.ExpressionClass == DMaterialExpressionReflect::StaticClass()
						&& SourceType >= Type::Float2 && SourceType <= Type::Float4;
					const auto TypeIndex = static_cast<size_t>(Index == Pin || MatchReflect
						? SourceType : TypesForInput(Index).front());
					const bool bNormalInput = (Entry.ExpressionClass == DMaterialExpressionBlendNormalsRNM::StaticClass())
						|| ((Entry.ExpressionClass == DMaterialExpressionMakeMaterialAttributes::StaticClass())
							&& Index == static_cast<uint32>(EMaterialProperty::MP_Normal));
					Input = bNormalInput && static_cast<Type>(TypeIndex) == Type::Float3
						? NormalSource : Sources[TypeIndex];
					if (bNormalInput && static_cast<Type>(TypeIndex) == Type::Float3)
					{
						if (!Included[TypeIndex])
						{
							Included[TypeIndex] = true;
							Expressions.insert(Expressions.end(), SourceExpressions[TypeIndex].begin(), SourceExpressions[TypeIndex].end());
						}
						if (!bNormalIncluded)
						{
							bNormalIncluded = true;
							Expressions.insert(Expressions.end(), NormalExpressions.begin(), NormalExpressions.end());
						}
					}
					else if (!Included[TypeIndex])
					{
						Included[TypeIndex] = true;
						Expressions.insert(Expressions.end(), SourceExpressions[TypeIndex].begin(), SourceExpressions[TypeIndex].end());
					}
				});
				const auto ActivateSampleOperand = [&](auto* Sample, uint32 FirstOptional) {
					if (Sample) Sample->ReadMode = Pin < FirstOptional ? EMaterialTextureReadMode::Implicit
						: Pin == FirstOptional ? EMaterialTextureReadMode::Level : EMaterialTextureReadMode::Grad;
				};
				ActivateSampleOperand(Cast<DMaterialExpressionTextureSampleCube>(Target.Get()), 2);
				ActivateSampleOperand(Cast<DMaterialExpressionTextureSampleParameterCube>(Target.Get()), 1);
				ActivateSampleOperand(Cast<DMaterialExpressionTextureSample2D>(Target.Get()), 2);
				ActivateSampleOperand(Cast<DMaterialExpressionTextureSampleParameter2D>(Target.Get()), 1);
				Expressions.push_back(Target.Get());
				const auto& Accepted = TypesForInput(Pin);
				const bool bAccepted = std::ranges::contains(Accepted, SourceType);
				const auto Validation = MIR::FGraphBuilder::ValidateSurface(Expressions, {});
				EXPECT_EQ(static_cast<bool>(Validation), bAccepted)
					<< (Validation.Diagnostics.empty() ? std::string{}
						: Validation.Diagnostics.front().Message);
			}
	}
}

TEST(FMaterialGraphOperationsTests, PaletteCreationAddsVisibleDefaultsInOneTransaction)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	const std::vector<FMaterialGraphCatalogEntry> Catalog =
		SearchCatalog("multiply", EMaterialProgramValueType::Float3);
	const auto Multiply = std::ranges::find_if(Catalog,
		[](const FMaterialGraphCatalogEntry& Entry) {
			return Entry.ExpressionClass == DMaterialExpressionMultiply::StaticClass();
		});
	ASSERT_NE(Multiply, Catalog.end());

	const auto Before = CaptureExpressions(*Material);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Created = Testing::CreateGraphCatalogNode(*DMaterialGraph::Create(*Material), *Multiply, 400, 200, {});
	ASSERT_TRUE(Created) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Created);
	ASSERT_EQ(Created->size(), 1u);
	TStrongObjectPtr<DMaterialGraph> InspectionGraph(DMaterialGraph::Create(*Material));
	const FMaterialGraphView View = Testing::CaptureGraphView(*InspectionGraph);
	const FMaterialGraphNodeView* Node = FindViewNode(View, Created->front());
	ASSERT_NE(Node, nullptr);
	ASSERT_EQ(Node->Inputs.size(), 2u);
	for (const auto& Pin : Node->Inputs)
	{
		EXPECT_FALSE(Pin.Link.SourceNodeId.IsValid());
		EXPECT_EQ(Pin.InlineDefault.Kind, EMaterialInputDefaultKind::Literal);
		EXPECT_EQ(Pin.InlineDefault.Type, EMaterialProgramValueType::Float);
	}
	EXPECT_FLOAT_EQ(Node->Inputs[1].InlineDefault.Literal.X, 1.0f);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);

	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, StaticSwitchCreationOwnsUniqueDeclarationAndReplaysAtomically)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Catalog = EnumerateCatalog();
	const auto Entry = std::ranges::find_if(Catalog, [](const auto& Candidate) {
		return (Candidate.ExpressionClass == DMaterialExpressionStaticSwitch::StaticClass());
	});
	ASSERT_NE(Entry, Catalog.end());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Before = CaptureExpressions(*Material);
	{
		FScopedMaterialGraphChange Batch(*Material);
		std::vector<DMaterialGraphNode*> Auxiliary;
		const auto First = MakeCreationAction(*Entry).PerformAction(*AuthoringGraph, 400, 200, {}, true, &Auxiliary);
		ASSERT_TRUE(First) << FormatMaterialGraphCommandResult(First);
		ASSERT_EQ(Auxiliary.size(), 1u);
		EXPECT_EQ((*First)->GetView().Node.ExpressionClass, DMaterialExpressionStaticSwitch::StaticClass());
		EXPECT_EQ(Auxiliary.front()->GetView().Node.ExpressionClass, DMaterialExpressionStaticBool::StaticClass());
		const auto* Switch = (*First)->GetMaterialExpression();
		const auto* Declaration = Auxiliary.front()->GetMaterialExpression();
		EXPECT_EQ(Declaration->GetOutputValueType(0), EMaterialProgramValueType::StaticBool);
		EXPECT_FALSE(Declaration->GetOutput(1));
		EXPECT_EQ(Switch->GetInputName(0), "Condition");
		EXPECT_EQ(Switch->GetInputValueType(0), EMaterialProgramValueType::StaticBool);
		ASSERT_NE(Switch->GetInput(0), nullptr);
		EXPECT_EQ(Switch->GetInput(0)->Expression.Get(), Declaration);
		EXPECT_EQ(Switch->GetInput(0)->OutputIndex, 0);
	}
	const auto Second = Testing::CreateGraphCatalogNode(*AuthoringGraph, *Entry, 700, 200, {});
	ASSERT_TRUE(Second) << FormatMaterialGraphCommandResult(Second);
	ASSERT_EQ(Second->size(), 2u);
	std::vector<FName> DeclarationNames;
	std::vector<FGuid> DeclarationIds;
	for (const auto& Expression : Material->GetExpressionCollection().Expressions)
		if (const auto* Declaration = Cast<DMaterialExpressionStaticBool>(Expression.Get()))
		{
			DeclarationNames.push_back(Declaration->Name);
			DeclarationIds.push_back(Declaration->DeclarationId);
		}
	ASSERT_EQ(DeclarationNames.size(), 2u);
	EXPECT_NE(DeclarationNames[0], DeclarationNames[1]);
	EXPECT_TRUE(DeclarationIds[0].IsValid());
	EXPECT_TRUE(DeclarationIds[1].IsValid());
	EXPECT_NE(DeclarationIds[0], DeclarationIds[1]);
	const auto After = CaptureExpressions(*Material);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), Before.Expressions.size() + 2u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(CaptureExpressions(*Material), After);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, ConstantPaletteUsesOneEntryAndTypeChangesPreserveValidGraphs)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	auto Entries = SearchCatalog("constant");
	std::erase_if(Entries, [](const FMaterialGraphCatalogEntry& Entry) {
		return Entry.ExpressionClass != DMaterialExpressionScalarConstant::StaticClass();
	});
	ASSERT_EQ(Entries.size(), 1u);
	EXPECT_EQ(Entries.front().ExpressionClass, DMaterialExpressionScalarConstant::StaticClass());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Created = Testing::CreateGraphCatalogNode(*DMaterialGraph::Create(*Material), Entries.front(), 0, 0, {});
	ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);
	const auto NodeId = Created->front();
	auto ResultType = EMaterialProgramValueType::Float;
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_NE(EditorGraph->FindNode(NodeId), nullptr);
	EXPECT_EQ(EditorGraph->FindNode(NodeId)->GetMaterialExpression()->GetOutputValueType(0), ResultType);
	const auto ApplyValue = [&]() {
		FMaterialParameterValue Value;
		switch (ResultType)
		{
		case EMaterialProgramValueType::Float2: Value = FMaterialParameterValue::MakeVector2({0.2f, 0.4f}); break;
		case EMaterialProgramValueType::Float3: Value = FMaterialParameterValue::MakeVector({0.2f, 0.4f, 0.6f}); break;
		case EMaterialProgramValueType::Float4: Value = FMaterialParameterValue::MakeVector4({0.2f, 0.4f, 0.6f, 0.8f}); break;
		default: Value = FMaterialParameterValue::MakeScalar(0.2f); break;
		}
		return EditorGraph->FindNode(NodeId)->SetConstantValue(Value);
	};
	ASSERT_TRUE(ApplyValue());
	for (auto Type : {EMaterialProgramValueType::Float2, EMaterialProgramValueType::Float3,
		EMaterialProgramValueType::Float4})
	{
		const auto Before = CaptureExpressions(*Material);
		ResultType = Type;
		ASSERT_TRUE(ApplyValue());
		const auto CheckValue = [&]() {
			const auto* Node = EditorGraph->FindNode(NodeId);
			ASSERT_NE(Node, nullptr);
			EXPECT_EQ(Node->GetMaterialExpression()->GetOutputValueType(0), Type);
			EXPECT_FALSE(Node->GetMaterialExpression()->GetOutput(1));
			if (Type == EMaterialProgramValueType::Float2)
			{
				const auto* Value = FindExpression<DMaterialExpressionVector2Constant>(*Material, NodeId);
				ASSERT_NE(Value, nullptr); EXPECT_EQ(Value->Value, FVector2(.2f, .4f));
			}
			else if (Type == EMaterialProgramValueType::Float3)
			{
				const auto* Value = FindExpression<DMaterialExpressionVector3Constant>(*Material, NodeId);
				ASSERT_NE(Value, nullptr); EXPECT_EQ(Value->Value, FVector3(.2f, .4f, .6f));
			}
			else
			{
				const auto* Value = FindExpression<DMaterialExpressionVector4Constant>(*Material, NodeId);
				ASSERT_NE(Value, nullptr); EXPECT_EQ(Value->Value, FVector4(.2f, .4f, .6f, .8f));
			}
		};
		CheckValue();
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(CaptureExpressions(*Material), Before);
		ASSERT_TRUE(Transactions->Redo());
		CheckValue();
	}
	ResultType = EMaterialProgramValueType::Float;
	ASSERT_TRUE(ApplyValue());
	ASSERT_TRUE(Testing::WriteConnection(&*Material, EMaterialProperty::MP_Roughness, FMaterialProgramLink{NodeId}, true).DidChange());
	const auto Connected = CaptureExpressions(*Material);
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	ResultType = EMaterialProgramValueType::Float4;
	ASSERT_TRUE(ApplyValue());
	EXPECT_FALSE(HasGraphDiagnostics(*Material));
	EXPECT_GT(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Connected);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Connection.IsConnected());
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, ClassActionsUseEditedMaskAndTextureOutputsForWiringAndMIR)
{
	using Type = EMaterialProgramValueType;
	using Dimension = EMaterialTextureDimension;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	Tests::FTestEditorTransactorOwner Transactions;
	const auto Catalog = EnumerateCatalog();
	for (auto* Class : {DMaterialExpressionComponentMask::StaticClass(), DMaterialExpressionTextureParameter::StaticClass()})
		EXPECT_EQ(std::ranges::count(Catalog, Class, &FMaterialGraphCatalogEntry::ExpressionClass), 1);

	const auto CheckOutput = [&](FGuid Id, Type Expected) {
		auto* Node = Graph->FindNode(Id);
		ASSERT_NE(Node, nullptr);
		ASSERT_FALSE(Node->GetView().Outputs.empty());
		EXPECT_EQ(Node->GetView().Outputs.front().Type, Expected);
		std::vector<DMaterialExpression*> Expressions;
		for (const auto& Expression : Material->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
		const auto Built = MIR::BuildGraph(Expressions, std::array{FMaterialExpressionInput{Node->GetMaterialExpression()}});
		ASSERT_TRUE(Built);
		EXPECT_EQ(Built.IR.Nodes[Built.Roots.front()].ResultType, Expected);
	};
	const auto Texture = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionTextureParameter::StaticClass());
	ASSERT_TRUE(Texture);
	const auto TextureId = Texture->front();
	CheckOutput(TextureId, Type::Texture2D);
	ASSERT_TRUE(Graph->FindNode(TextureId)->SetTextureDimension(Dimension::TextureCube));
	CheckOutput(TextureId, Type::TextureCube);
	ASSERT_TRUE(Transactions->Undo());
	CheckOutput(TextureId, Type::Texture2D);
	ASSERT_TRUE(Transactions->Redo());
	CheckOutput(TextureId, Type::TextureCube);

	const auto Sample = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionTextureSampleCube::StaticClass(), {TextureId});
	ASSERT_TRUE(Sample);
	const auto Mask = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionComponentMask::StaticClass(), {Sample->front()});
	ASSERT_TRUE(Mask);
	CheckOutput(Mask->front(), Type::Float);
	ASSERT_TRUE(Graph->FindNode(Mask->front())->SetComponentMask({true, false, true, false}));
	CheckOutput(Mask->front(), Type::Float2);
}

TEST(FMaterialGraphOperationsTests, InvalidCreationActionsLeaveGraphAndHistoryUnchanged)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Constant = Testing::CreateGraphConstant(*Graph, .5f);
	ASSERT_TRUE(Constant);

	const auto Catalog = EnumerateCatalog();
	const auto Entry = std::ranges::find(Catalog, DMaterialExpressionMakeMaterialAttributes::StaticClass(),
		&FMaterialGraphCatalogEntry::ExpressionClass);
	ASSERT_NE(Entry, Catalog.end());
	Tests::FTestEditorTransactorOwner History;
	const auto Before = CaptureExpressions(*Material);
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto CheckUnchanged = [&] {
		EXPECT_EQ(CaptureExpressions(*Material), Before);
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
		EXPECT_FALSE(History->CanUndo());
	};
	for (const auto Class : {static_cast<DClass*>(nullptr), DMaterialExpressionPrimitiveCustomData::StaticClass(),
		DMaterialExpressionCollectionParameter::StaticClass()})
	{
		SCOPED_TRACE(Class ? Class->GetName() : "null class");
		auto Invalid = *Entry;
		Invalid.ExpressionClass = Class;
		const auto Rejected = Testing::CreateGraphCatalogNode(*Graph, Invalid, 40, 80, {});
		ASSERT_FALSE(Rejected);
		EXPECT_EQ(Rejected.error().GetStatus(), EMaterialGraphCommandStatus::Rejected);
		if (Class == DMaterialExpressionPrimitiveCustomData::StaticClass())
			EXPECT_TRUE(Rejected.error().Message.starts_with("The catalog expression class is unavailable for direct creation."));
		CheckUnchanged();
	}

	constexpr const char* InvalidPath = "invalid-relative-function";
	const auto Source = FMaterialProgramLink{Constant.value()};
	const auto Rejected = MakeFunctionCreationAction(InvalidPath).PerformAction(*Graph, 0, 0, Testing::ResolvePin(*Graph, Source));
	ASSERT_FALSE(Rejected);
	FTopLevelAssetPath Path;
	const auto Parsed = FTopLevelAssetPath::TryCreateWithDiagnostic(InvalidPath, Path);
	ASSERT_FALSE(Parsed);
	EXPECT_NE(Rejected.error().Message.find(ToString(Parsed.error())), std::string::npos);
	CheckUnchanged();

	ASSERT_TRUE(MakeCreationAction(*Entry).PerformAction(*Graph, 40, 160));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
}
