#pragma once

#include "DObject/Class.h"
#include "DObject/DefaultObjectGraph.h"
#include "DObject/Object.h"

namespace Durin::Private
{
	// Selected exports arrive in Outer pre-order. A dynamic child starts a new
	// correspondence. Its siblings resume the nearest enclosing template graph.
	class FPackageDefaults
	{
	public:
		auto Enter(DObject* Live, FDefaultObjectGraphDiagnostic& Diagnostic) -> bool
		{
			const auto* Outer = Live->GetOuter();
			while (!Scopes.empty() && Scopes.back().Root != Outer && !Scopes.back().Graph.FindTemplate(Outer))
				Scopes.pop_back();

			Default = Scopes.empty() ? nullptr : Scopes.back().Graph.FindTemplate(Live);
			if (!Default)
			{
				auto& Scope = Scopes.emplace_back(FScope{.Root = Live});
				Default = Live->GetClass()->GetDefaultObject();
				if (!Default)
				{
					if (Live->GetClass() == DObject::StaticClass()) return true;
					Diagnostic.Reason = EDefaultObjectGraphFailureReason::InvalidTemplateRoot;
					Diagnostic.LogicalPath = Live->GetClass()->GetQualifiedName().ToString();
					return false;
				}
				return Scope.Graph.Build(Default, Live, &Diagnostic);
			}
			return true;
		}

		auto GetObject() const -> const DObject* { return Default; }
		auto GetGraph() const -> const FDefaultObjectGraphMap& { return Scopes.back().Graph; }

	private:
		struct FScope
		{
			DObject* Root;
			FDefaultObjectGraphMap Graph;
		};
		std::vector<FScope> Scopes;
		const DObject* Default = nullptr;
	};
}
