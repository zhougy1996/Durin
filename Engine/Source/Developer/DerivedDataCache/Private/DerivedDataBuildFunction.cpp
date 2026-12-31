#include "DerivedDataBuildExecutionPrivate.h"
#include "DerivedDataBuildFunctionFactory.h"
#include "DerivedDataBuildValidation.h"
#include "Logging/LogMacros.h"

namespace Durin::DerivedData
{
	auto FBuildInputs::FromInputs(std::vector<FBuildInput> Inputs) -> FBuildInputs
	{
		std::ranges::sort(Inputs, {}, [](const FBuildInput& Input) -> const std::string& { return Input.Identity.Name; });
		for (auto& Input : Inputs) std::ranges::sort(Input.Values, {}, &FBuildInputValue::Name);
		FBuildInputs Result;
		Result.Values = std::make_shared<const std::vector<FBuildInput>>(std::move(Inputs));
		return Result;
	}

	auto Private::FBuildExecutionAccess::Configure(const IBuildFunction& Function) -> FBuildFunctionDescriptor
	{
		FBuildConfigContext Context; Context.Descriptor.Name = std::string(Function.GetName()); Context.Descriptor.Version = Function.GetVersion(); Function.Configure(Context); return std::move(Context.Descriptor);
	}
	auto FBuildContext::FindConstant(std::string_view Name) const -> const FBuildConstantValue*
	{
		return Action.FindConstant(Name);
	}
	auto FBuildContext::FindInput(std::string_view Name) const -> const FBuildInput*
	{
		const auto It = std::ranges::lower_bound(Inputs, Name, {}, [](const FBuildInput& Input) -> const std::string& { return Input.Identity.Name; }); return It != Inputs.end() && It->Identity.Name == Name ? &*It : nullptr;
	}
	auto FBuildContext::AddObservation(FValueId Id, FCbObject Object) -> bool { return Output.AddObservation(Id, std::move(Object)); }
	auto FBuildContext::AddMessage(std::string Text) -> bool { return Output.AddMessage(EBuildMessageSeverity::Note, std::move(Text)); }
	auto FBuildContext::AddWarning(std::string Text) -> bool { return Output.AddMessage(EBuildMessageSeverity::Warning, std::move(Text)); }
	auto FBuildContext::AddError(std::string Text) -> bool { return Output.AddMessage(EBuildMessageSeverity::Error, std::move(Text)); }
	auto FBuildContext::FailExecution(std::string Text) -> void
	{ AddLog("DerivedData", EBuildLogSeverity::Error, Private::BuildErrorText(std::move(Text))); }
	auto FBuildContext::AddLog(std::string Category, EBuildLogSeverity Severity,
		std::string Text) -> bool
	{ return Output.AddLog(std::move(Category), Severity, std::move(Text)); }

	namespace Private
	{
		FBuildRegistry::FBuildRegistry(bool InDiscoverFactories) : DiscoverFactories(InDiscoverFactories)
		{
			if (!DiscoverFactories) return;
			auto& Features = IModularFeatures::Get();
			IModularFeatures::FScopedLockModularFeatureList Lock;
			for (auto* Factory : Features.GetModularFeatureImplementations<IBuildFunctionFactory>(FName(IBuildFunctionFactory::FeatureName)))
				AddFactory(Factory);
			Features.OnModularFeatureRegistered().AddRaw(this, &FBuildRegistry::OnFactoryChanged);
			try
			{
				Features.OnModularFeatureUnregistered().AddRaw(this, &FBuildRegistry::OnFactoryChanged);
			}
			catch (...)
			{
				Features.OnModularFeatureRegistered().RemoveAll(this);
				throw;
			}
		}

		FBuildRegistry::~FBuildRegistry()
		{
			if (!DiscoverFactories) return;
			auto& Features = IModularFeatures::Get();
			IModularFeatures::FScopedLockModularFeatureList Lock;
			Features.OnModularFeatureRegistered().RemoveAll(this);
			Features.OnModularFeatureUnregistered().RemoveAll(this);
		}

		auto FBuildRegistry::Find(std::string_view Name) const -> std::shared_ptr<const FRegisteredBuildFunction>
		{
			std::lock_guard Lock(Mutex);
			const auto It = Entries.find(Name);
			return It == Entries.end() ? nullptr : It->second.Function;
		}

		auto FBuildRegistry::Register(std::shared_ptr<const IBuildFunction> Function) -> std::expected<void, std::string>
		{
			if (DiscoverFactories) return std::unexpected("Publish a build function factory for this service.");
			return Add(std::move(Function), nullptr);
		}

		auto FBuildRegistry::Add(std::shared_ptr<const IBuildFunction> Function, const IModularFeature* Factory)
			-> std::expected<void, std::string>
		try
		{
			if (!Function) return std::unexpected("Build function is missing.");
			auto Descriptor = FBuildExecutionAccess::Configure(*Function);
			if (!ValidateBuildFunction(Descriptor)) return std::unexpected("Build function descriptor is invalid.");
			auto Entry = std::make_shared<const FRegisteredBuildFunction>(std::move(Descriptor), std::move(Function));
			std::lock_guard Lock(Mutex);
			if (Entries.size() >= 4096) return std::unexpected("Build registry entry limit exceeded.");
			if (!Entries.try_emplace(Entry->Descriptor.Name, FEntry{Factory, Entry}).second)
				return std::unexpected("Build function name is already registered: " + Entry->Descriptor.Name);
			return {};
		}
		catch (const std::exception& E) { return std::unexpected(E.what()); }
		catch (...) { return std::unexpected("Build function registration threw an exception."); }

		auto FBuildRegistry::AddFactory(IModularFeature* Factory) -> void
		{
			auto Function = static_cast<const IBuildFunctionFactory*>(Factory)->GetFunction();
			if (auto Result = Add(std::move(Function), Factory); !Result)
				DURIN_ERROR("[DerivedData] Build function factory rejected: {}", Result.error());
		}

		auto FBuildRegistry::OnFactoryChanged(const FName& Type, IModularFeature* Factory) -> void
		{
			if (Type != FName(IBuildFunctionFactory::FeatureName)) return;
			// Nested notifications can change membership before this listener runs.
			const auto Factories = IModularFeatures::Get().GetModularFeatureImplementations<IModularFeature>(Type);
			const bool Present = std::ranges::find(Factories, Factory) != Factories.end();
			// Provider destructors may call back into the registry.
			decltype(Entries)::node_type Retired;
			{
				std::lock_guard Lock(Mutex);
				const auto It = std::ranges::find_if(Entries, [Factory](const auto& Pair) { return Pair.second.Factory == Factory; });
				if (It != Entries.end())
				{
					if (!Present) Retired = Entries.extract(It);
					return;
				}
			}
			if (Present) AddFactory(Factory);
		}
	}
}
