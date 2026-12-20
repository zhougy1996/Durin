#pragma once
#include "CoreMinimal.h"
#include "ContentBrowserDataCapture.h"
namespace Durin::ContentBrowser::FileDataSource::Private
{
	class FContentBrowserFileDataDiscovery
	{
	  public:
		auto CaptureItems(const std::string&, const std::string&, bool, const Tasks::FCancellationToken&) -> FContentBrowserDataCapture;

	  private:
		auto AddEnumerationDiagnostic(EEnumerationDiagnosticKind, const std::filesystem::path&, std::string) -> void;
		FContentBrowserDataCapture Result;
	};
} // namespace Durin::ContentBrowser::FileDataSource::Private
