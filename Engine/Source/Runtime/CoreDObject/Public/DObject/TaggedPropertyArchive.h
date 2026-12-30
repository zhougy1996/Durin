#pragma once

#include "DObject/Archive.h"

namespace Durin
{
	// A tagged reader can drive the normal reflected transfer with stored fields.
	// Return false before visiting any fields when declaration order is required.
	class FTaggedPropertyArchive : public FObjectArchive
	{
	public:
		using FObjectArchive::FObjectArchive;
		virtual auto VisitStoredProperties(const std::function<void(FProperty*)>& Visit) -> bool = 0;
	};
}
