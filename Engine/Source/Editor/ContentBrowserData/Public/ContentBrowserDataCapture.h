#pragma once
#include "CoreMinimal.h"
#include "Tasks/CancellationToken.h"
#include "ContentBrowserItemData.h"

namespace Durin::ContentBrowser
{
	enum class EEnumerationDiagnosticKind : uint8
	{
		Entry,
		Traversal
	};
	struct FEnumerationDiagnostic
	{
		EEnumerationDiagnosticKind Kind = EEnumerationDiagnosticKind::Entry;
		std::string PhysicalPath;
		std::string Message;
	};
	struct FContentBrowserDataCapture
	{
		std::vector<FContentBrowserItemData> Items;
		std::vector<FEnumerationDiagnostic> Diagnostics;
	};
	// Prepared on the owner thread. Implementations own immutable values and never
	// dereference a reflected source while executing on a worker.
	class IContentBrowserDataCompiledFilter
	{
	  public:
		virtual ~IContentBrowserDataCompiledFilter() = default;
		virtual auto Capture(const Tasks::FCancellationToken&) const -> FContentBrowserDataCapture = 0;
	};
} // namespace Durin::ContentBrowser
