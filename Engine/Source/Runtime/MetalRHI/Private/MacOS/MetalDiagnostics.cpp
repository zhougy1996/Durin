#include "MetalDiagnostics.h"
#include "MetalAutoreleasePool.h"

namespace Durin
{
	void FMetalEncoderLabels::PushNative(NS::String* Name)
	{
		Current->pushDebugGroup(Name);
		auto& Stats = Diagnostics->Naming;
		++Stats.LabelBegins;
		++Stats.ActiveRegionDepth;
		Stats.RegionHighWater = std::max(Stats.RegionHighWater, Stats.ActiveRegionDepth);
	}

	void FMetalEncoderLabels::PopNative()
	{
		Current->popDebugGroup();
		++Diagnostics->Naming.LabelEnds;
		--Diagnostics->Naming.ActiveRegionDepth;
	}

	void FMetalEncoderLabels::Push(std::string_view Name)
	{
		if (!Diagnostics) return;
		const FMetalAutoreleasePool Pool;
		auto Label = NS::TransferPtr(NS::String::alloc()->init(std::string(Name).c_str(), NS::UTF8StringEncoding));
		if (!Label) Label = NS::RetainPtr(NS::String::string("Unnamed", NS::UTF8StringEncoding));
		Groups.push_back(std::move(Label));
		if (Current)
		{
			std::lock_guard Lock(Diagnostics->Mutex);
			PushNative(Groups.back().get());
		}
	}

	void FMetalEncoderLabels::Pop()
	{
		if (!Diagnostics) return;
		require(!Groups.empty());
		if (Current)
		{
			std::lock_guard Lock(Diagnostics->Mutex);
			PopNative();
		}
		Groups.pop_back();
	}

	void FMetalEncoderLabels::Begin(MTL::CommandBuffer& Command, MTL::CommandEncoder& Encoder,
		const char* Kind, FName Pass)
	{
		if (!Diagnostics) return;
		require(!Current);
		Current = &Encoder;
		std::string Name(Kind);
		if (!Groups.empty()) Name.append(": ").append(Groups.back()->utf8String());
		else if (!Pass.IsNone()) Name.append(": ").append(Pass.ToString());
		auto* Label = NS::String::string(Name.c_str(), NS::UTF8StringEncoding);
		std::lock_guard Lock(Diagnostics->Mutex);
		if (!Command.label())
		{
			Command.setLabel(Label);
			++Diagnostics->Naming.NamingAttempts;
		}
		Encoder.setLabel(Label);
		++Diagnostics->Naming.NamingAttempts;
		for (const auto& Group : Groups) PushNative(Group.get());
	}

	void FMetalEncoderLabels::End(MTL::CommandEncoder& Encoder)
	{
		if (Diagnostics)
		{
			require(Current == &Encoder);
			std::lock_guard Lock(Diagnostics->Mutex);
			for (size_t Index = Groups.size(); Index; --Index) PopNative();
			Current = nullptr;
		}
		Encoder.endEncoding();
	}

	void FMetalEncoderLabels::Reset()
	{
		Groups.clear();
		Diagnostics = nullptr;
	}
}
