#pragma once

#include "CoreMinimal.h"
#include "DerivedDataBuildSession.h"
#include "Modules/ModularFeature.h"

namespace Durin::DerivedData::Private
{
	struct FBuildExecutionAccess
	{
		static auto Configure(const IBuildFunction& Function) -> FBuildFunctionDescriptor;
		static auto MakeContext(const FBuildAction& Action, std::span<const FBuildInput> Inputs,
			FBuildOutputBuilder& Output, IRequestOwner& Owner) -> FBuildContext
		{ return FBuildContext(Action, Inputs, Output, Owner); }
	};

	struct FRegisteredBuildFunction
	{
		FBuildFunctionDescriptor Descriptor;
		std::shared_ptr<const IBuildFunction> Function;
	};

	auto ValidateBuildFunction(const FBuildFunctionDescriptor& Function) -> std::expected<void, FBuildDefinitionError>;

	class FBuildRegistry
	{
	public:
		explicit FBuildRegistry(bool DiscoverFactories);
		~FBuildRegistry();
		auto Register(std::shared_ptr<const IBuildFunction> Function) -> std::expected<void, std::string>;
		auto Find(std::string_view Name) const -> std::shared_ptr<const FRegisteredBuildFunction>;

	private:
		auto Add(std::shared_ptr<const IBuildFunction> Function, const IModularFeature* Factory) -> std::expected<void, std::string>;
		auto OnFactoryChanged(const FName& Type, IModularFeature* Factory) -> void;
		auto AddFactory(IModularFeature* Factory) -> void;

		struct FEntry
		{
			const IModularFeature* Factory;
			std::shared_ptr<const FRegisteredBuildFunction> Function;
		};
		const bool DiscoverFactories;
		mutable std::mutex Mutex;
		std::map<std::string, FEntry, std::less<>> Entries;
	};

	auto PrepareBuildAction(const FBuildDefinition& Definition,
		const FBuildFunctionDescriptor& Descriptor, std::span<const FBuildInputReference> Identities) -> std::expected<FBuildAction, std::string>;
	auto ExecuteBuildLocal(const FBuildAction& Action, const IBuildFunction& Function,
		const FBuildInputs& Inputs, const FBuildRequestLimits& Limits, IRequestOwner& Owner,
		EBuildExecutionFlags& BuildStatus) -> FBuildOutput;
}
