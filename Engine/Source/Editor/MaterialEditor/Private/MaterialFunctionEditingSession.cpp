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
#include "Materials/MaterialGraphChanges.h"

namespace Durin::MaterialEditor
{
	FMaterialFunctionEditingSession::FMaterialFunctionEditingSession() = default;

	FMaterialFunctionEditingSession::~FMaterialFunctionEditingSession() = default;

	auto FMaterialFunctionEditingSession::Initialize(DMaterialFunction& Original,
		std::string& Error) -> bool
	{
		if (Working || !Original.GetPackage()) { Error = "A function document requires a source package."; return false; }
		Source.Reset(&Original);
		SourceWatch = std::make_unique<FMaterialEditWatch>(Original);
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
		ObserveDraft();
		return true;
	}

	auto FMaterialFunctionEditingSession::Publish(std::string& Error) -> bool
	{
		return ApplyDraft(Error, [&](EMaterialGraphChange Change) {
			if (Change == EMaterialGraphChange::Layout)
			{
				if (!Source->SetFunctionPresentation(Working->GetFunctionPresentation()))
				{ Error = "The function layout could not be applied to the source."; return false; }
			}
			else
			{
				std::vector<DMaterialFunctionInterface*> Roots;
				for (const auto& Dependency : Working->GetFunctionDependencies()) Roots.push_back(Dependency.Get());
				if (!ValidateMaterialFunctionDependencies(Roots, Source->GetObjectPath()))
				{ Error = "Apply requires valid, non-recursive function dependencies."; return false; }
				std::vector<DMaterialExpression*> Expressions;
				for (const auto& Expression : Working->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
				if (!Source->SetFunctionExpressions(Expressions))
				{ Error = "The function changes could not be applied to the source."; return false; }
			}
			return true;
		});
	}
}
