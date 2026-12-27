#pragma once

#include "DObject/Property.h"

namespace Durin::Private
{
	auto ComparePersistentProperty(const FProperty& Property, const void* Live, const void* Defaults,
		const FDefaultObjectGraphMap& Graph, FPropertyIdentityDiagnostic& Diagnostic) -> EPropertyIdentityResult;
}
