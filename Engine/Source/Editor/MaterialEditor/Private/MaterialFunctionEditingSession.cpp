#include "MaterialFunctionEditingSession.h"
#include "MaterialEditingWorkingPackage.h"
#include "MaterialGraph.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Materials/MaterialExpression.h"

#include "DObject/Archive.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunctionValidation.h"
#include "Templates/GuardValue.h"

namespace Durin::MaterialEditor
{
	FMaterialFunctionEditingSession::FMaterialFunctionEditingSession() = default;

	FMaterialFunctionEditingSession::~FMaterialFunctionEditingSession() = default;

	auto FMaterialFunctionEditingSession::RefreshSourceRevision() -> void
	{
		if (auto* Original = GetSource(); Original && Original->GetPackage())
			SourceRevision = ReadSourceRevision(*Original);
	}

	auto FMaterialFunctionEditingSession::Initialize(DMaterialFunction& Original,
		std::string& Error) -> bool
	{
		if (!Original.GetPackage()) { Error = "A function document requires a source package."; return false; }
		Source.Reset(&Original);
		RefreshSourceRevision();
		auto Package = CreateWorkingPackage(*Original.GetPackage(), "__FunctionEditorPreview");
		if (!Package) { Error = std::move(Package.error()); return false; }
		WorkingPackage = std::move(*Package);
		const auto Copy = StaticDuplicateObjectEx({.SourceObject = &Original, .DestOuter = WorkingPackage.Get(),
			.DestName = Original.GetFName(), .ApplyFlags = EObjectFlags::Transient});
		if (!Copy) { Error = ToString(Copy.error()); return false; }
		Working.Reset(Cast<DMaterialFunction>(Copy.value()));
		Working->ClearFlags(EObjectFlags::Standalone | EObjectFlags::Public);
		Working->SetFlags(EObjectFlags::Transient | EObjectFlags::Transactional);
		Graph.Reset(DMaterialGraph::Create(*Working));
		WorkingPackage->ClearDirty();
		DraftChanges.RecordApplied(DraftChanges.Read(*Working));

		return true;
	}

	auto FMaterialFunctionEditingSession::GetDraftChange() const -> EMaterialDraftChange
	{
		return IsValid(Working.Get()) ? DraftChanges.Read(*Working).Change : EMaterialDraftChange::None;
	}

	auto FMaterialFunctionEditingSession::GetReloadableDraftRevision() const -> std::optional<uint64>
	{
		if (!IsValid(Working.Get()) || bPublishing || HasUnappliedChanges()) return std::nullopt;
		return Working->GetGraphChanges().GetEditRevision();
	}

	auto FMaterialFunctionEditingSession::ReadSourceRevision(DMaterialFunction& Asset) -> std::pair<uint64, uint64>
	{
		return {Asset.GetFunctionRevision(), Asset.GetGraphChanges().GetEditRevision()};
	}

	auto FMaterialFunctionEditingSession::ReplaceReloadedSource(TStrongObjectPtr<DMaterialFunction> Replacement,
		std::pair<uint64, uint64> Revision) noexcept -> void
	{
		Source = std::move(Replacement);
		SourceRevision = Revision;
	}

	auto FMaterialFunctionEditingSession::Publish(std::string& Error) -> bool
	{
		if (bPublishing) { Error = "Function publication is in progress."; return false; }
		const TStrongObjectPtr<DMaterialFunction> Original(Source.Get());
		if (!Original || !Original->GetPackage() || !Function())
		{ Error = "The source function is no longer available."; return false; }
		const auto Draft = DraftChanges.Read(*Working);
		if (Draft.Change == EMaterialDraftChange::None)
		{
			WorkingPackage->ClearDirty();
			return true;
		}
		if (SourceRevision != ReadSourceRevision(*Original))
		{ Error = "The source function changed outside this document. Discard or reopen before applying."; return false; }
		const TGuardValue Publishing(bPublishing, true);
		if (Draft.Change == EMaterialDraftChange::LayoutOnly)
		{
			if (!Original->SetFunctionPresentation(Working->GetFunctionPresentation()))
			{ Error = "The function layout could not be applied to the source."; return false; }
		}
		else
		{
			std::vector<DMaterialFunctionInterface*> Roots;
			for (const auto& Dependency : Working->GetFunctionDependencies()) Roots.push_back(Dependency.Get());
			std::vector<FMaterialFunctionOwnerStamp> Closure;
			const auto Dependencies = ValidateMaterialFunctionDependencies(Roots, Closure);
			if (!Dependencies || std::ranges::contains(Roots, Original.Get())
				|| std::ranges::any_of(Closure, [&](const auto& Entry) { return Entry.AssetPath == Original->GetObjectPath(); }))
			{ Error = "Apply requires valid, non-recursive function dependencies."; return false; }
			std::vector<DMaterialExpression*> Expressions;
			for (const auto& Expression : Working->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
			if (!Original->SetFunctionExpressions(Expressions))
			{ Error = "The function changes could not be applied to the source."; return false; }
		}
		Original->GetPackage()->MarkDirty();
		// Notification listeners may edit the draft; those newer edits remain unpublished.
		DraftChanges.RecordApplied(Draft);
		if (Working->GetGraphChanges().GetEditRevision() == Draft.Revision) WorkingPackage->ClearDirty();
		RefreshSourceRevision();
		return true;
	}
}
