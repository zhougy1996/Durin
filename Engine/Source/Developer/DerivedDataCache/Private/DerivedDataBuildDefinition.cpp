#include "DerivedDataBuildExecutionPrivate.h"
#include "Serialization/BinaryEncoding.h"

namespace Durin::DerivedData
{
	namespace
	{
		constexpr size_t MaximumFields = 4096;
		constexpr size_t MaximumConstantBytes = 1024 * 1024;

		auto IsName(std::string_view Name) -> bool
		{
			return !Name.empty() && Name.size() <= 128
				&& std::ranges::all_of(Name, [](unsigned char Ch) {
					return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z')
						|| (Ch >= '0' && Ch <= '9') || Ch == '_' || Ch == '.' || Ch == '-';
				});
		}

		// This wire encoding is intentionally independent of host ABI and Archive target.
		template<CBinaryInteger T>
		auto WriteInteger(FByteBuffer& Bytes, T Value) -> void
		{
			const auto Encoded = EncodeBinaryInteger(Value);
			Bytes.insert(Bytes.end(), Encoded.begin(), Encoded.end());
		}
		auto WriteString(FByteBuffer& Bytes, std::string_view Value) -> void
		{
			WriteInteger(Bytes, static_cast<uint64>(Value.size()));
			const auto View = std::as_bytes(std::span(Value.data(), Value.size()));
			Bytes.insert(Bytes.end(), View.begin(), View.end());
		}
		auto WriteHash(FByteBuffer& Bytes, FXxHash128 Hash) -> void
		{
			WriteInteger(Bytes, static_cast<uint64>(Hash.HashLow));
			WriteInteger(Bytes, static_cast<uint64>(Hash.HashHigh));
		}
		auto WriteGuid(FByteBuffer& Bytes, const FGuid& Guid) -> void
		{
			WriteInteger(Bytes, Guid.A);
			WriteInteger(Bytes, Guid.B);
			WriteInteger(Bytes, Guid.C);
			WriteInteger(Bytes, Guid.D);
		}
		auto MakeFunctionVersion(const FBuildFunctionDescriptor& Function) -> FGuid
		{
			// Reserve one word for the existing recipe revision so version bumps are lossless.
			const auto NameHash = FXxHash128::HashBuffer(Function.Name);
			return {uint32(NameHash.HashLow), uint32(NameHash.HashLow >> 32), uint32(NameHash.HashHigh), Function.Version};
		}
		auto NormalizeConstants(std::vector<FBuildConstant>& Constants) -> std::expected<void, FBuildDefinitionError>
		{
			if (Constants.size() > MaximumFields)
				return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::LimitExceeded, {}});
			std::ranges::sort(Constants, {}, &FBuildConstant::Name);
			size_t ConstantBytes = 0;
			for (size_t Index = 0; Index < Constants.size(); ++Index)
			{
				auto& Constant = Constants[Index];
				if (!IsName(Constant.Name))
					return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidName, Constant.Name});
				if (Index && Constants[Index - 1].Name == Constant.Name)
					return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::DuplicateName, Constant.Name});
				if (auto* Value = std::get_if<float>(&Constant.Value))
				{
					if (!std::isfinite(*Value))
						return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidConstant, Constant.Name});
					if (*Value == 0) *Value = 0.0f;
				}
				if (const auto* Value = std::get_if<std::string>(&Constant.Value))
				{
					if (Value->size() > MaximumConstantBytes - ConstantBytes)
						return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::LimitExceeded, Constant.Name});
					ConstantBytes += Value->size();
				}
			}
			return {};
		}

		auto NormalizeInputs(std::vector<FBuildInputReference>& Inputs) -> std::expected<void, FBuildDefinitionError>
		{
			if (Inputs.size() > MaximumFields)
				return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::LimitExceeded, {}});
			std::ranges::sort(Inputs, {}, &FBuildInputReference::Name);
			for (size_t Index = 0; Index < Inputs.size(); ++Index)
			{
				const auto& Input = Inputs[Index];
				if (!IsName(Input.Name) || !IsName(Input.IdentityScheme) || !IsName(Input.Representation)
					|| Input.Identity.IsZero() || !Input.IdentityVersion || !Input.RepresentationVersion)
					return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidInput, Input.Name});
				if (Index && Inputs[Index - 1].Name == Input.Name)
					return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::DuplicateName, Input.Name});
			}

			return {};
		}

		auto EncodeAction(const FBuildAction& Action) -> FByteBuffer
		{
			const auto& Function = Action.GetFunction();
			const auto& Constants = Action.GetConstants();
			const auto& Inputs = Action.GetInputs();
			FByteBuffer Bytes;
			WriteString(Bytes, "Durin.DerivedData.BuildAction");
			WriteGuid(Bytes, Action.GetBuildSystemVersion());
			WriteString(Bytes, Function.Name);
			WriteGuid(Bytes, Action.GetFunctionVersion());
			WriteInteger(Bytes, static_cast<uint32>(Function.ConstantsSchema));
			WriteString(Bytes, Function.OutputType);
			WriteInteger(Bytes, static_cast<uint32>(Function.OutputSchema));
			WriteString(Bytes, Function.Bucket.ToString());
			WriteInteger(Bytes, static_cast<uint32>(Constants.size()));
			for (const auto& Constant : Constants)
			{
				WriteString(Bytes, Constant.Name);
				WriteInteger(Bytes, static_cast<uint8>(Constant.Value.index() + 1));
				std::visit([&](const auto& Value) {
					using T = std::decay_t<decltype(Value)>;
					if constexpr (std::is_same_v<T, bool>) WriteInteger(Bytes, static_cast<uint8>(Value));
					else if constexpr (std::is_same_v<T, uint64>) WriteInteger(Bytes, static_cast<uint64>(Value));
					else if constexpr (std::is_same_v<T, float>) WriteInteger(Bytes, static_cast<uint32>(std::bit_cast<uint32>(Value)));
					else if constexpr (std::is_same_v<T, std::string>) WriteString(Bytes, Value);
					else WriteHash(Bytes, Value);
				}, Constant.Value);
			}
			WriteInteger(Bytes, static_cast<uint32>(Inputs.size()));
			for (const auto& Input : Inputs)
			{
				WriteString(Bytes, Input.Name);
				WriteHash(Bytes, Input.Identity);
				WriteString(Bytes, Input.IdentityScheme);
				WriteInteger(Bytes, static_cast<uint32>(Input.IdentityVersion));
				WriteString(Bytes, Input.Representation);
				WriteInteger(Bytes, static_cast<uint32>(Input.RepresentationVersion));
			}
			return Bytes;
		}

	}

	auto Private::ValidateBuildFunction(const FBuildFunctionDescriptor& Function) -> std::expected<void, FBuildDefinitionError>
	{
		if (!IsName(Function.Name) || !IsName(Function.OutputType)
			|| !Function.Version || !Function.ConstantsSchema || !Function.OutputSchema
			|| !Function.Bucket.IsValid())
			return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidFunction, Function.Name});
		return {};
	}

	auto FBuildDefinition::TryCreate(std::string FunctionName,
		std::vector<FBuildConstant> Constants, std::vector<FBuildSourceReference> Sources)
		-> std::expected<FBuildDefinition, FBuildDefinitionError>
	{
		if (!IsName(FunctionName))
			return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidFunction, FunctionName});
		if (auto Valid = NormalizeConstants(Constants); !Valid) return std::unexpected(Valid.error());
		if (Sources.size() > MaximumFields)
			return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::LimitExceeded, {}});
		std::ranges::sort(Sources, {}, &FBuildSourceReference::Name);
		for (size_t Index = 0; Index < Sources.size(); ++Index)
		{
			const auto& Source = Sources[Index];
			if (!IsName(Source.Name) || !IsName(Source.Source))
				return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidInput, Source.Name});
			if (Index && Sources[Index - 1].Name == Source.Name)
				return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::DuplicateName, Source.Name});
		}
		FBuildDefinition Result;
		Result.FunctionName = std::move(FunctionName);
		Result.Constants = std::move(Constants);
		Result.Sources = std::move(Sources);
		return Result;
	}
	auto FBuildDefinitionBuilder::Add(std::string Name, FBuildConstantValue Value) -> FBuildDefinitionBuilder&
	{
		if (!Error && std::ranges::any_of(Constants, [&](const auto& Item) { return Item.Name == Name; })) Error = FBuildDefinitionError{EBuildDefinitionError::DuplicateName, Name};
		else if (!Error) Constants.push_back({std::move(Name), std::move(Value)}); return *this;
	}
	auto FBuildDefinitionBuilder::AddConstant(std::string N, bool V) -> FBuildDefinitionBuilder& { return Add(std::move(N), V); }
	auto FBuildDefinitionBuilder::AddConstant(std::string N, uint64 V) -> FBuildDefinitionBuilder& { return Add(std::move(N), V); }
	auto FBuildDefinitionBuilder::AddConstant(std::string N, float V) -> FBuildDefinitionBuilder& { return Add(std::move(N), V); }
	auto FBuildDefinitionBuilder::AddConstant(std::string N, std::string V) -> FBuildDefinitionBuilder& { return Add(std::move(N), std::move(V)); }
	auto FBuildDefinitionBuilder::AddConstant(std::string N, FXxHash128 V) -> FBuildDefinitionBuilder& { return Add(std::move(N), V); }
	auto FBuildDefinitionBuilder::AddInput(std::string Name, std::string Source) -> FBuildDefinitionBuilder&
	{
		if (!Error && std::ranges::any_of(Sources, [&](const auto& Item) { return Item.Name == Name; })) Error = FBuildDefinitionError{EBuildDefinitionError::DuplicateName, Name};
		else if (!Error) Sources.push_back({std::move(Name), std::move(Source)}); return *this;
	}
	auto FBuildDefinitionBuilder::Build() && -> std::expected<FBuildDefinition, FBuildDefinitionError>
	{ if (Error) return std::unexpected(std::move(*Error)); return FBuildDefinition::TryCreate(std::move(FunctionName), std::move(Constants), std::move(Sources)); }

	auto FBuildAction::TryCreate(const FBuildDefinition& Definition,
		FBuildFunctionDescriptor Function, std::vector<FBuildInputReference> Inputs)
		-> std::expected<FBuildAction, FBuildDefinitionError>
	{
		if (Function.Name != Definition.GetFunctionName())
			return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidFunction, Function.Name});
		if (auto Valid = Private::ValidateBuildFunction(Function); !Valid) return std::unexpected(Valid.error());
		if (auto Valid = NormalizeInputs(Inputs); !Valid) return std::unexpected(Valid.error());
		const auto& Sources = Definition.GetSources();
		if (Inputs.size() != Sources.size())
			return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidInput, {}});
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
			if (Inputs[Index].Name != Sources[Index].Name)
				return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidInput, Inputs[Index].Name});
		FBuildAction Result;
		Result.FunctionVersion = MakeFunctionVersion(Function);
		Result.BuildSystemVersion = CurrentBuildSystemVersion;
		Result.Function = std::move(Function);
		Result.Constants.assign(Definition.GetConstants().begin(), Definition.GetConstants().end());
		Result.Inputs = std::move(Inputs);
		Result.CanonicalBytes = EncodeAction(Result);
		Result.Key = FCacheKey::FromHash(Result.Function.Bucket, FXxHash128::HashBuffer(Result.CanonicalBytes));
		return Result;
	}
	auto FBuildActionBuilder::AddInput(FBuildInputReference Input) -> FBuildActionBuilder&
	{
		if (!Error && std::ranges::any_of(Inputs, [&](const auto& Item) { return Item.Name == Input.Name; })) Error = FBuildDefinitionError{EBuildDefinitionError::DuplicateName, Input.Name};
		else if (!Error) Inputs.push_back(std::move(Input)); return *this;
	}
	auto FBuildActionBuilder::Build() && -> std::expected<FBuildAction, FBuildDefinitionError>
	{ if (Error) return std::unexpected(std::move(*Error)); return FBuildAction::TryCreate(Definition, std::move(Function), std::move(Inputs)); }
}
