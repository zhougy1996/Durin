#include "MetalDiagnostics.h"
#include "MetalAutoreleasePool.h"

namespace Durin
{
	void FMetalEncoderLabels::Push(std::string_view Name)
	{
		if (!bEnabled) return;
		const FMetalAutoreleasePool Pool;
		auto Label = NS::TransferPtr(NS::String::alloc()->init(std::string(Name).c_str(), NS::UTF8StringEncoding));
		if (!Label) Label = NS::RetainPtr(NS::String::string("Unnamed", NS::UTF8StringEncoding));
		Groups.push_back(std::move(Label));
		if (Current) Current->pushDebugGroup(Groups.back().get());
	}

	void FMetalEncoderLabels::Pop()
	{
		if (!bEnabled) return;
		require(!Groups.empty());
		if (Current) Current->popDebugGroup();
		Groups.pop_back();
	}

	void FMetalEncoderLabels::Attach(MTL::CommandBuffer& Command, MTL::CommandEncoder& Encoder,
		const char* Kind, FName Pass)
	{
		if (!bEnabled) return;
		require(!Current);
		Current = &Encoder;
		std::string Name(Kind);
		if (!Groups.empty()) Name.append(": ").append(Groups.back()->utf8String());
		else if (!Pass.IsNone()) Name.append(": ").append(Pass.ToString());
		auto* Label = NS::String::string(Name.c_str(), NS::UTF8StringEncoding);
		if (!Command.label()) Command.setLabel(Label);
		Encoder.setLabel(Label);
		for (const auto& Group : Groups) Current->pushDebugGroup(Group.get());
	}

	void FMetalEncoderLabels::Detach()
	{
		if (!bEnabled) return;
		require(Current);
		for (size_t Index = Groups.size(); Index; --Index) Current->popDebugGroup();
		Current = nullptr;
	}
}
