#include "Tools/EditorToolSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Logging/LogMacros.h"
#include "Tools/EditorScriptPump.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		auto Unavailable(EToolError Code = EToolError::ToolUnavailable) -> FToolResult
		{
			return {EToolStatus::Failed, {}, {{Code, "Editor tool service is unavailable or called from the wrong thread.", {}}}};
		}
	}
	DEditorToolSubsystem::DEditorToolSubsystem(const FObjectInitializer& Initializer) : Super(Initializer) {}
	auto DEditorToolSubsystem::CanCallNow() const -> bool
	{
		return IsInGameThread() && Service && Service->CanDispatch();
	}
	auto DEditorToolSubsystem::Initialize(FSubsystemCollection& Collection) -> void
	{
		Service = std::shared_ptr<FEditorToolService>(new FEditorToolService(*GetEditor()));
		Service->RefreshCatalog();
	}
	auto DEditorToolSubsystem::RequestShutdown() noexcept -> void
	{
		if (Service) Service->Close();
	}
	auto DEditorToolSubsystem::Deinitialize() noexcept -> void
	{
		if (Service)
		{
			Service->Close();
			ForEachModularFeature<IEditorScriptPump>([&](auto& Pump) {
				try { Pump.CloseEndpoint(Service); }
				catch (...) { DURIN_ERROR("Editor script pump failed to close its endpoint."); }
			});
		}
		Service.reset();
	}
	auto DEditorToolSubsystem::GetService() const -> std::shared_ptr<FEditorToolService>
	{
		require(IsInGameThread());
		return Service;
	}
	auto DEditorToolSubsystem::ListToolAddresses() -> std::vector<FToolAddress>
	{
		if (!IsInGameThread() || !Service) return {};
		Service->RefreshCatalog();
		return Service->ListToolAddresses();
	}
	auto DEditorToolSubsystem::ListToolsets() -> FEditorToolCatalog
	{
		if (!IsInGameThread()) { FEditorToolCatalog Result; Result.Diagnostics = Unavailable(EToolError::WrongThread).Diagnostics; return Result; }
		if (!Service) { FEditorToolCatalog Result; Result.Diagnostics = Unavailable().Diagnostics; return Result; }
		Service->RefreshCatalog();
		return Service->GetCatalog();
	}
	auto DEditorToolSubsystem::DescribeToolset(std::string_view Name) -> std::expected<FEditorToolsetCatalogEntry, FToolDiagnostic>
	{
		auto Catalog = ListToolsets();
		for (auto& Entry : Catalog.Toolsets) if (Entry.Descriptor.Name == Name) return std::move(Entry);
		if (!Catalog.Diagnostics.empty() && Catalog.Diagnostics.front().Code == EToolError::WrongThread) return std::unexpected(Catalog.Diagnostics.front());
		return std::unexpected(FToolDiagnostic{EToolError::ToolUnavailable, "Toolset is not present in the editor catalog.", {}});
	}
	auto DEditorToolSubsystem::DescribeTool(const FToolAddress& Address) -> std::expected<FToolDescriptor, FToolDiagnostic>
	{
		if (!IsInGameThread()) return std::unexpected(Unavailable(EToolError::WrongThread).Diagnostics.front());
		if (!Service) return std::unexpected(Unavailable().Diagnostics.front());
		Service->RefreshCatalog();
		return Service->FindTool(Address);
	}
	auto DEditorToolSubsystem::CheckAvailability(const FToolRequest& Request, EToolSource Source) -> FToolAvailability
	{
		if (!IsInGameThread()) return {false, Unavailable(EToolError::WrongThread).Diagnostics};
		if (!CanCallNow()) return {false, {{EToolError::Busy, "Editor is outside the tool dispatch safe point.", {}}}};
		FToolAvailability Availability{false, Unavailable().Diagnostics};
		auto Result = Service->Call(Request, Source, true, &Availability);
		if (Result.Status == EToolStatus::Failed) Availability = {false, std::move(Result.Diagnostics)};
		return Availability;
	}
	auto DEditorToolSubsystem::CallNow(const FToolRequest& Request, EToolSource Source,
		const FToolClientContext& Client, FToolCancellationToken Cancellation) -> FToolResult
	{
		if (!IsInGameThread()) return Unavailable(EToolError::WrongThread);
		if (!CanCallNow()) return {EToolStatus::Failed, {}, {{EToolError::Busy, "Editor is outside the tool dispatch safe point.", {}}}};
		return Service->Call(Request, Source, false, nullptr, Client, Cancellation);
	}
	auto DEditorToolSubsystem::SubmitNow(const FToolRequest& Request, EToolSource Source,
		const FToolClientContext& Client, FToolCancellationToken Cancellation) -> std::expected<FEditorToolSubmission, FToolDiagnostic>
	{
		if (!IsInGameThread()) return std::unexpected(Unavailable(EToolError::WrongThread).Diagnostics.front());
		if (!CanCallNow()) return std::unexpected(Unavailable(EToolError::Busy).Diagnostics.front());
		return Service->SubmitNow(Request, Source, Client, Cancellation);
	}
	auto DEditorToolSubsystem::TickTools() -> void
	{
		require(IsInGameThread());
		if (!CanCallNow()) return;
		Service->Drain();
	}
	auto DEditorToolSubsystem::TickScripts() -> void
	{
		require(IsInGameThread());
		if (!CanCallNow()) return;
		Service->PumpScripts(Service);
	}
}
