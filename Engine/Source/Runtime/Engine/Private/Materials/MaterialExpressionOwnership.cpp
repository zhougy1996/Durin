#include "MaterialExpressionOwnership.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionBuild.h"
#include "DObject/Property.h"
#include "DObject/TransactionObjectEvent.h"

#include "DObject/Archive.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/StrongObjectPtr.h"
#include "Threading/RunnableThread.h"

namespace Durin::Private
{
	// Reserve final export names before publishing drafts or staged copies. An object
	// retained for undo still owns its name until it leaves the Outer index.
	class FExpressionObjectNames
	{
	public:
		explicit FExpressionObjectNames(DObject& Owner) { IncludeOuter(&Owner); }

		auto IncludeOuter(const DObject* Outer) -> void
		{
			for (const auto* Child : GDObjectArray.GetObjectsWithOuter(Outer, EObjectQueryScope::IncludeUnpublished, true))
				Occupied.insert(Child->GetFName());
		}

		auto Reserve(const DMaterialExpression& Expression) -> FName
		{
			// Game-thread allocation also keeps new names distinct from expressions
			// temporarily detached by transaction replay.
			static uint64 NextSuffix = 0;
			FName Candidate;
			do { Candidate = FName(std::format("{}_{}", Expression.GetClass()->GetName(), NextSuffix++)); }
			while (!Occupied.insert(Candidate).second);
			return Candidate;
		}

	private:
		std::unordered_set<FName> Occupied;
	};
}

#if DURIN_WITH_EDITORONLY_DATA
namespace Durin::Private
{
	auto CollectExpressionLayout(const FMaterialExpressionCollection& Collection) -> FMaterialGraphPresentation
	{
		FMaterialGraphPresentation Presentation;
		for (const auto& Expression : Collection.Expressions)
		{
			if (!Expression || !Expression->EditorLayout.bAuthored) continue;
			const auto& Layout = Expression->EditorLayout;
			Presentation.Nodes.push_back({Expression->Id, Layout.X, Layout.Y, Layout.DisplayName});
		}
		std::ranges::sort(Presentation.Nodes, {}, &FMaterialGraphNodePresentation::NodeId);
		return Presentation;
	}

	auto ApplyExpressionLayout(const FMaterialExpressionCollection& Collection, const FMaterialGraphPresentation& Presentation) -> bool
	{
		std::vector<FGuid> Ids;
		for (const auto& Expression : Collection.Expressions)
			if (Expression) Ids.push_back(Expression->Id);
		const auto Layout = SanitizeMaterialGraphPresentation(Presentation, Ids);
		bool bChanged = false;
		for (const auto& Expression : Collection.Expressions)
		{
			if (!Expression) continue;
			const auto Position = std::ranges::lower_bound(Layout.Nodes, Expression->Id, {}, &FMaterialGraphNodePresentation::NodeId);
			FMaterialExpressionLayout Candidate;
			if (Position != Layout.Nodes.end() && Position->NodeId == Expression->Id)
				Candidate = {true, Position->X, Position->Y, Position->DisplayName};
			if (Expression->EditorLayout == Candidate) continue;
			Expression->EditorLayout = std::move(Candidate);
			bChanged = true;
		}
		return bChanged;
	}
}

namespace Durin
{
	// Replay has loaded every participant before native completion. Repair child
	// ownership here so observers and package export see the same collection.
	static auto RestoreExpressionOwnership(DObject& Owner) -> void
	{
		const auto& Expressions = FMaterialExpressionEditing::GetExpressions(Owner);
		std::unordered_set<DMaterialExpression*> Members;
		for (const auto& Expression : Expressions) Members.insert(Expression.Get());
		for (auto* Child : GDObjectArray.GetObjectsWithOuter(&Owner, EObjectQueryScope::LiveOnly))
		{
			auto* Expression = Cast<DMaterialExpression>(Child);
			if (!Expression || Members.contains(Expression)) continue;
			Expression->SetOuterPrivate(nullptr);
			// Independent graphs can detach identically named exports at the root.
			// Give this instance a private Outer so both keep their recorded names.
			if (Expression->GetOuter())
				Expression->SetOuterPrivate(NewObject<DObject>(nullptr, NAME_None));
		}
		for (const auto& Expression : Expressions)
		{
			Expression->SetOuterPrivate(&Owner);
			check(Expression->GetOuter() == &Owner);
		}
	}

	auto DMaterialEditorOnlyData::PostEditUndo() -> void
	{
		if (auto* Material = Cast<DMaterial>(GetOuter())) RestoreExpressionOwnership(*Material);
	}

	auto DMaterialEditorOnlyData::PostTransacted(const FTransactionObjectEvent& Event) -> void
	{
		if (Event.Type != ETransactionObjectEventType::UndoRedo || Event.Change.ChangedProperties.empty()) return;
		if (auto* Material = Cast<DMaterial>(GetOuter())) FMaterialExpressionEditing::Publish(*Material, Event.OperationId);
	}

	auto DMaterialFunctionEditorOnlyData::PostEditUndo() -> void
	{
		if (auto* Function = Cast<DMaterialFunction>(GetOuter())) RestoreExpressionOwnership(*Function);
	}

	auto DMaterial::PostTransacted(const FTransactionObjectEvent& Event) -> void
	{
		if (Event.Type != ETransactionObjectEventType::UndoRedo) return;
		if (std::ranges::any_of(Event.Change.ChangedProperties, [](FName Name) {
			return Name == "Domain" || Name == "StaticProperties" || Name == "bUseMaterialAttributes";
		}))
			FMaterialExpressionEditing::Publish(*this, Event.OperationId);
		else if (std::ranges::any_of(Event.Change.ChangedProperties, [](FName Name) { return Name == "EditorX" || Name == "EditorY"; }))
			GraphChanges.PublishPresentation(*this);
	}

	auto DMaterialFunctionEditorOnlyData::PostTransacted(const FTransactionObjectEvent& Event) -> void
	{
		if (Event.Type != ETransactionObjectEventType::UndoRedo) return;
		if (auto* Function = Cast<DMaterialFunction>(GetOuter());
			Function && std::ranges::contains(Event.Change.ChangedProperties, FName("ExpressionCollection")))
			FMaterialExpressionEditing::Publish(*Function, Event.OperationId);
	}

	auto DMaterialExpression::PostTransacted(const FTransactionObjectEvent& Event) -> void
	{
		if (Event.Type != ETransactionObjectEventType::UndoRedo || IsGarbage()) return;
		auto* Owner = GetOuter();
		if (!Cast<DMaterial>(Owner) && !Cast<DMaterialFunction>(Owner)) return;
		const auto& Properties = Event.Change.ChangedProperties;
		if (Properties.size() == 1 && Properties.front() == FName("EditorLayout"))
			GetMaterialGraphChangeSource(*Owner).PublishPresentation(*Owner);
		else
			FMaterialExpressionEditing::Publish(*Owner, Event.OperationId);
	}

	auto FMaterialExpressionEditing::GetCollectionOwner(DObject& Asset) -> DObject&
	{
		if (auto* Material = Cast<DMaterial>(&Asset)) return *Material->GetEditorOnlyData();
		return *Cast<DMaterialFunction>(&Asset)->GetEditorOnlyData();
	}

	auto FMaterialExpressionEditing::GetExpressions(DObject& Owner) -> std::vector<TObjectPtr<DMaterialExpression>>&
	{
		check(IsInGameThread());
		if (auto* Material = Cast<DMaterial>(&Owner)) return Material->GetEditorOnlyData()->ExpressionCollection.Expressions;
		auto* Function = Cast<DMaterialFunction>(&Owner);
		check(Function);
		return Function->GetEditorOnlyData()->ExpressionCollection.Expressions;
	}

	auto FMaterialExpressionEditing::GetParameterDeclarations(const DMaterial& Owner, const FMaterialParameterDefinition& Definition)
		-> std::expected<std::vector<DMaterialExpressionParameter*>, std::string>
	{
		std::vector<DMaterialExpressionParameter*> Declarations;
		for (const auto& Expression : Owner.GetExpressionCollection().Expressions)
			if (auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()); Parameter && Parameter->Metadata.Id == Definition.Id)
			{
				if (Parameter->GetParameterDefinition() != Definition)
					return std::unexpected(std::format("The parameter expression disagrees with its declaration. [parameter {}]", Definition.Id.ToString()));
				Declarations.push_back(Parameter);
			}
		if (Declarations.empty())
			return std::unexpected(std::format("The parameter has no authored expression owner. [parameter {}]", Definition.Id.ToString()));
		return Declarations;
	}

	auto FMaterialExpressionEditing::SetRootInputs(DMaterial& Owner, FMaterialRootInputs Inputs) -> bool
	{
		if (!Owner.GetEditorOnlyData() || Inputs.FindInvalidConstantWidth()) return false;
		Owner.ApplyRootInputs(std::move(Inputs));
		return true;
	}

	void FMaterialExpressionEditing::VisitRootConnections(DMaterial& Owner, const std::function<void(FMaterialExpressionInput&)>& Visit)
	{
		Visit(Owner.GetEditorOnlyData()->MaterialAttributes);
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			Visit(const_cast<FMaterialExpressionInput&>(*Owner.GetExpressionInputForProperty(Field.Property)));
	}

	auto FMaterialExpressionEditing::ValidateStorage(DObject& Owner) -> FMaterialProgramValidationResult
	{
		const auto* Material = Cast<DMaterial>(&Owner);
		return ValidateStorage(Owner, Material ? Material->GetExpressionCollection() : Cast<DMaterialFunction>(&Owner)->GetExpressionCollection());
	}

	auto FMaterialExpressionEditing::ValidateStorage(const DObject& Owner, const FMaterialExpressionCollection& Collection,
		const FMaterialParameterDefinition* SharedParameter) -> FMaterialProgramValidationResult
	{
		const auto& Expressions = Collection.Expressions;
		const auto Fail = [](std::string Message) -> FMaterialProgramValidationResult {
			return {.Diagnostics = {{.Message = std::move(Message)}}};
		};
		if (Expressions.size() > MaterialProgramMaxNodeCount) return Fail("Material graph exceeds the node limit.");
		std::unordered_set<FGuid> Ids;
		for (const auto& E : Expressions)
		{
			if (!IsValid(E.Get()) || !E->Id.IsValid() || !Ids.insert(E->Id).second)
				return Fail("Expression identities must be valid and unique.");
			if (E->GetOuter() && E->GetOuter() != &Owner
				&& (Cast<DMaterial>(E->GetOuter()) || Cast<DMaterialFunction>(E->GetOuter())))
				return Fail("Expression children cannot be shared between graph owners.");
		}
		if (auto* Material = Cast<DMaterial>(&Owner))
		{
			if (GetMaterialDomainInputProperties(Material->Domain).empty()) return Fail("Unsupported material domain.");
			std::vector<FMaterialParameterDefinition> Schema;
			return DMaterial::DeriveExpressionParameterSchema(Collection, Schema, SharedParameter);
		}
		std::vector<DMaterialExpression*> Nodes;
		for (const auto& E : Expressions)
		{
			if (Cast<DMaterialExpressionParameter>(E.Get()))
				return Fail("Functions cannot own root parameters.");
			Nodes.push_back(E.Get());
		}
		return ValidateMaterialFunctionSignature(DeriveMaterialFunctionSignature(Nodes));
	}

	auto FMaterialExpressionEditing::AdoptNewExpressions(DObject& Owner) -> void
	{
		std::optional<Private::FExpressionObjectNames> Names;
		std::unordered_set<const DObject*> DraftOuters;
		for (const auto& Expression : GetExpressions(Owner))
		{
			if (Expression->GetOuter() == &Owner) continue;
			if (!Names) Names.emplace(Owner);
			// Rename still checks siblings in the draft's current Outer.
			if (DraftOuters.insert(Expression->GetOuter()).second) Names->IncludeOuter(Expression->GetOuter());
			require(Expression->Rename(Names->Reserve(*Expression), ERenameFlags::DoNotDirty));
			Expression->SetOuterPrivate(&Owner);
			check(Expression->GetOuter() == &Owner);
		}
	}

	auto FMaterialExpressionEditing::Publish(DObject& Owner, uint64 OperationId) -> void
	{
		// Native replay reports every changed expression. Recompute the settled
		// owner's signature, revisions and previews once for this operation.
		if (OperationId)
		{
			auto* Material = Cast<DMaterial>(&Owner);
			auto& Published = Material ? Material->LastGraphReplayOperation : Cast<DMaterialFunction>(&Owner)->LastGraphReplayOperation;
			if (std::exchange(Published, OperationId) == OperationId) return;
		}
		FPropertyChangedEvent Event;
		Event.MemberProperty = GetCollectionOwner(Owner).GetClass()->FindPropertyByName("ExpressionCollection");
		Owner.MarkPackageDirty();
		Owner.PostEditChangeProperty(Event);
	}
}
#endif

namespace Durin::Private
{
	auto ValidateExpressionOwnership(const DObject& Owner,
		const FMaterialExpressionCollection& Collection) -> std::expected<void, std::string>
	{
		std::unordered_set<const DObject*> Owned;
		for (const auto& Expression : Collection.Expressions)
			if (!IsValid(Expression.Get()) || Expression->GetOuter() != &Owner || !Owned.insert(Expression.Get()).second)
			{
				return std::unexpected("Expression collection contains a missing, shared, or wrongly owned child.");
			}
		for (const auto& Node : Collection.Expressions)
		{
			bool Valid = true;
			VisitStoredMaterialInputs(*Node, [&](const FMaterialExpressionInput& Input) {
				if (Input.OutputIndex < 0 || (Input.Expression && !Owned.contains(Input.Expression.Get())))
					Valid = false;
			});
			if (!Valid) return std::unexpected("Expression input has a negative output index or refers outside its graph.");
		}
		for (const DObject* Child : GDObjectArray.GetObjectsWithOuter(&Owner, EObjectQueryScope::LiveOnly))
			if (Child->IsA(DMaterialExpression::StaticClass()) && !Owned.contains(Child))
			{
				return std::unexpected("Owner contains an abandoned expression child outside its collection.");
			}
		return {};
	}

	auto ReplaceOwnedExpressions(DObject& Owner, FMaterialExpressionCollection& Collection,
		std::span<DMaterialExpression* const> Expressions, FMaterialRootInputs* Root) -> FMaterialProgramValidationResult
	{
		check(IsInGameThread());
		TStrongObjectPtr<DObject> Staging(NewObject<DObject>(nullptr, "MaterialExpressionApply"));
		FMaterialExpressionCollection Copies;
		Copies.Expressions.reserve(Expressions.size());
		FExpressionObjectNames Names(Owner);
		for (auto* Expression : Expressions)
		{
			const auto Duplicated = DuplicateObject(Expression, Staging.Get(), Names.Reserve(*Expression));
			if (!Duplicated)
			{
				FMaterialProgramValidationResult Result;
				Result.Diagnostics.push_back({.Message = ToString(Duplicated.error())});
				return Result;
			}
			auto* Copy = *Duplicated;
			Copies.Expressions.emplace_back(Copy);
			if (auto* Get = Cast<DMaterialExpressionGetMaterialAttributes>(Copy)) std::ranges::sort(Get->AttributeIDs);
			if (auto* Set = Cast<DMaterialExpressionSetMaterialAttributes>(Copy))
				std::ranges::sort(Set->Attributes, {}, &FMaterialExpressionAttributeBinding::AttributeID);
			if (auto* Input = Cast<DMaterialExpressionFunctionInput>(Copy))
				std::ranges::sort(Input->Port.Default.Surface.Bindings, {}, &FMaterialAttributeValue::AttributeID);
		}
		std::unordered_map<const DMaterialExpression*, DMaterialExpression*> Remap;
		for (size_t Index = 0; Index < Expressions.size(); ++Index) Remap.emplace(Expressions[Index], Copies.Expressions[Index].Get());
		bool Valid = true;
		const auto RemapInput = [&](FMaterialExpressionInput& Input) {
			if (!Input.Expression) return;
			const auto Source = Remap.find(Input.Expression.Get());
			if (Source == Remap.end()) Valid = false;
			else Input.Expression = Source->second;
		};
		for (const auto& Copy : Copies.Expressions) VisitStoredMaterialInputs(*Copy, RemapInput);
		if (Root)
		{
			RemapInput(Root->Attributes);
			for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
				RemapInput(Root->Get(Field.Property).Connection);
		}
		if (!Valid) return {.Diagnostics = {{.Message = "Connection refers outside the candidate graph."}}};
		// Retire the old identities for history and remove them from the package
		// hierarchy before a prepared graph can be published.
		for (auto& Expression : Collection.Expressions)
			if (Expression)
			{
				Expression->MarkAsGarbage();
				Expression->SetOuterPrivate(nullptr);
			}
		for (auto& Expression : Copies.Expressions) Expression->SetOuterPrivate(&Owner);
		Collection = std::move(Copies);
		return {.bSucceeded = true};
	}
}
