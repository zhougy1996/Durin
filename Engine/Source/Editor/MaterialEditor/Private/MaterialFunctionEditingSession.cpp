#include "MaterialFunctionEditingSession.h"
#include "MaterialEditingWorkingPackage.h"
#include "MaterialGraph.h"
#include "Materials/MaterialExpression.h"

#include "DObject/Archive.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunctionValidation.h"
#include "Templates/GuardValue.h"

namespace Durin::MaterialEditor
{

	static auto HaveSameExpressions(const DMaterialFunction& Left, const DMaterialFunction& Right) -> bool
	{
		return std::ranges::equal(Left.GetExpressionCollection().Expressions, Right.GetExpressionCollection().Expressions,
			[](const auto& A, const auto& B) { return A && B && HaveSameMaterialExpressionFields(*A, *B); });
	}

	auto FMaterialFunctionEditingSession::RefreshSourceRevision() -> void
	{
		if (auto* Original = Source.Get(); Original && Original->GetPackage())
			SourceRevision = ReadSourceRevision(*Original);
	}

	auto FMaterialFunctionEditingSession::Initialize(DMaterialFunction& Original,
		std::string& Error) -> bool
	{
		if (!Original.GetPackage()) { Error = "A function document requires a source package."; return false; }
		Source = &Original;
		RefreshSourceRevision();
		auto Package = CreateWorkingPackage(*Original.GetPackage(), "__FunctionEditorPreview");
		if (!Package) { Error = std::move(Package.error()); return false; }
		WorkingPackage = std::move(*Package);
		const auto Copy = StaticDuplicateObjectEx({.SourceObject = &Original, .DestOuter = WorkingPackage.Get(),
			.DestName = Original.GetFName(), .ApplyFlags = EObjectFlags::Transient});
		if (!Copy) { Error = ToString(Copy.error()); return false; }
		Working = Cast<DMaterialFunction>(Copy.value());
		Working->ClearFlags(EObjectFlags::Standalone | EObjectFlags::Public);
		Working->SetFlags(EObjectFlags::Transient | EObjectFlags::Transactional);
		Graph = DMaterialGraph::Create(*Working);
		PublishedWorkingRevision = Working->GetGraphChanges().GetEditRevision();
		WorkingPackage->ClearDirty();

		return true;
	}

	auto FMaterialFunctionEditingSession::IsDirty() const -> bool
	{
		if (!WorkingPackage) return false;
		if (WorkingPackage->IsDirty()) return true;
		if (!Source || !Working) return false;
		if (SourceRevision != ReadSourceRevision(*Source))
			return Working->GetGraphChanges().GetEditRevision() != PublishedWorkingRevision;
		return Source->GetFunctionPresentation() != Working->GetFunctionPresentation() || !HaveSameExpressions(*Source, *Working);
	}

	auto FMaterialFunctionEditingSession::GetReloadableDraftRevision() const -> std::optional<uint64>
	{
		if (!Working || bPublishing || IsDirty()) return std::nullopt;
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
		if (!IsDirty()) return true;
		const TStrongObjectPtr<DMaterialFunction> Original(Source.Get());
		if (!Original || !Original->GetPackage() || !Working)
		{ Error = "The source function is no longer available."; return false; }
		if (SourceRevision != ReadSourceRevision(*Original))
		{ Error = "The source function changed outside this document. Discard or reopen before applying."; return false; }
		const auto WorkingRevision = Working->GetGraphChanges().GetEditRevision();
		const TGuardValue Publishing(bPublishing, true);
		if (HaveSameExpressions(*Original, *Working))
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
		if (Working->GetGraphChanges().GetEditRevision() == WorkingRevision)
		{
			PublishedWorkingRevision = WorkingRevision;
			WorkingPackage->ClearDirty();
		}
		RefreshSourceRevision();
		return true;
	}
}
