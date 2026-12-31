#include "DerivedDataBuildExecutionPrivate.h"
#include "DerivedDataBuildValidation.h"
#include "Logging/LogMacros.h"

namespace Durin::DerivedData::Private
{
	auto PrepareBuildAction(const FBuildDefinition& Definition,
		const FBuildFunctionDescriptor& Descriptor, std::span<const FBuildInputReference> Identities) -> std::expected<FBuildAction, std::string>
	{
		FBuildActionBuilder Builder(Definition, Descriptor);
		for (const auto& Identity : Identities) Builder.AddInput(Identity);
		auto Result = std::move(Builder).Build();
		if (!Result) return std::unexpected("Resolved metadata does not match the build definition.");
		return std::move(*Result);
	}

	auto ExecuteBuildLocal(const FBuildAction& Action, const IBuildFunction& Function,
		const FBuildInputs& ResolvedInputs, const FBuildRequestLimits& Limits, IRequestOwner& Owner,
		EBuildExecutionFlags& BuildStatus) -> FBuildOutput
	{
		const auto CacheKey = Action.GetKey();
		auto Failed = [&](std::string Message) -> FBuildOutput
		{
			DURIN_ERROR("[DerivedData] {} build failed [{}]: {}", Action.GetFunction().Name,
				CacheKey.ToString(), Message);
			return FBuildOutput::MakeError(std::move(Message));
		};
		const auto Inputs = ResolvedInputs.GetInputs();
		const auto& Identities = Action.GetInputs();
		if (Inputs.size() != Identities.size()) return Failed("Resolved input count mismatch.");
		uint64 Total = 0;
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
		{
			const auto& Input = Inputs[Index];
			if (Input.Identity != Identities[Index]) return Failed("Resolved input identity mismatch.");
			if (Input.Values.size() > std::min<uint32>(Limits.Input.MaximumValues, FBuildInput::MaximumValues)
				|| Input.Metadata.GetSize() > Limits.Input.MaximumMetadataBytes
				|| Input.Metadata.GetSize() > Limits.Input.MaximumTotalBytes - Total) return Failed("Resolved input table or metadata budget exceeded.");
			Total += Input.Metadata.GetSize();
			std::string_view Previous;
			for (const auto& Value : Input.Values)
			{
				if (!Private::IsBuildValueIdentifier(Value.Name) || (!Previous.empty() && Previous >= Value.Name))
					return Failed("Resolved input has invalid or duplicate value names.");
				Previous = Value.Name;
				if (Value.Data.GetSize() > Limits.Input.MaximumTotalBytes - Total) return Failed("Resolved input byte budget exceeded.");
				Total += Value.Data.GetSize();
			}
		}
		BuildStatus |= EBuildExecutionFlags::BuildLocal;
		FBuildOutputBuilder Builder(Action.GetFunction().OutputType, Action.GetFunction().OutputSchema, Limits.Output);
		auto Context = FBuildExecutionAccess::MakeContext(Action, Inputs, Builder, Owner);
		try { Function.Build(Context); }
		catch (const std::exception& E) { Context.FailExecution(E.what()); }
		catch (...) { Context.FailExecution("Build execution threw an exception."); }
		if (Owner.IsCanceled()) Context.FailExecution("Build was canceled.");
		auto Output = std::move(Builder).Build();
		if (!Output) return Failed(std::move(Output.error()));
		return std::move(*Output);
	}
}
