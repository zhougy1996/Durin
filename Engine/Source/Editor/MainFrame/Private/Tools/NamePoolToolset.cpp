#include "Tools/NamePoolToolset.h"
#include "Misc/Name.h"

namespace Durin::MainFrame
{
	auto CreateNamePoolToolset() -> std::unique_ptr<FNativeToolset>
	{
		FToolBinding Binding;
		auto& Descriptor = Binding.Descriptor;
		Descriptor.Name = "stats";
		Descriptor.Description = "Samples process-wide name_count (case-insensitive base names), used_bytes and allocated_bytes.";
		Descriptor.Effects = EToolEffect::ReadOnly;
		Descriptor.RetryPolicy = EToolRetryPolicy::Idempotent;
		for (const auto* Name : {"name_count", "used_bytes", "allocated_bytes"})
		{
			Descriptor.Output.Properties.emplace(Name, FToolSchema(EToolValueType::UnsignedInteger));
			Descriptor.Output.Required.emplace_back(Name);
		}
		Binding.Handler = [](const FToolRequest&, const FToolContext&) -> FToolResult {
			const auto Stats = GetNamePoolStats();
			return {EToolStatus::Succeeded, FToolValue::FObject{
				{"name_count", Stats.NameCount}, {"used_bytes", Stats.UsedBytes}, {"allocated_bytes", Stats.AllocatedBytes}}};
		};
		return std::make_unique<FNativeToolset>("core.namepool", "Process-wide name-pool diagnostics.",
			std::vector<FToolBinding>{std::move(Binding)});
	}
}
