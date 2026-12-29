#include "MetalDiagnostics.h"
#include "MetalAutoreleasePool.h"

namespace Durin
{
	void FMetalBreadcrumbs::Push(const FRHIBreadcrumbData& Event)
	{
		auto& Entry = Groups.emplace_back();
		if (!bEnabled) return;
		const FMetalAutoreleasePool Pool;
		std::string Scratch;
		const auto Name = Event.Render(Scratch);
		auto Label = NS::TransferPtr(NS::String::alloc()->init(std::string(Name).c_str(), NS::UTF8StringEncoding));
		if (!Label) Label = NS::RetainPtr(NS::String::string("Unnamed", NS::UTF8StringEncoding));
		Entry.Label = std::move(Label);
		if (Current) Current->pushDebugGroup(Entry.Label.get());
	}

	void FMetalBreadcrumbs::Pop()
	{
		require(!Groups.empty());
		if (Current) Current->popDebugGroup();
		Groups.pop_back();
	}

	void FMetalBreadcrumbs::Attach(MTL::CommandBuffer& Command, MTL::CommandEncoder& Encoder,
		const char* Kind, FName Pass)
	{
		if (!bEnabled) return;
		require(!Current);
		Current = &Encoder;
		std::string Name(Kind);
		if (!Groups.empty()) Name.append(": ").append(Groups.back().Label->utf8String());
		else if (!Pass.IsNone()) Name.append(": ").append(Pass.ToString());
		auto* Label = NS::String::string(Name.c_str(), NS::UTF8StringEncoding);
		if (!Command.label()) Command.setLabel(Label);
		Encoder.setLabel(Label);
		for (const auto& Group : Groups) Current->pushDebugGroup(Group.Label.get());
	}

	void FMetalBreadcrumbs::Detach()
	{
		if (!bEnabled) return;
		require(Current);
		for (size_t Index = Groups.size(); Index; --Index) Current->popDebugGroup();
		Current = nullptr;
	}
}
