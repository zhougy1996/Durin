#include "PropertyEditor/EditCondition.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "Misc/StringHelper.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		enum class EOp { Not, And, Or, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };
		struct FBinary
		{
			std::string_view Text;
			EOp Op;
			int Precedence;
		};
		// UE 5.8 groups both logical operators together, below all comparisons.
		constexpr FBinary Binary[] = {
			{"&&", EOp::And, 1}, {"||", EOp::Or, 1},
			{"==", EOp::Equal, 2}, {"!=", EOp::NotEqual, 2},
			{"<=", EOp::LessEqual, 2}, {">=", EOp::GreaterEqual, 2},
			{"<", EOp::Less, 2}, {">", EOp::Greater, 2}
		};

		struct FEnumerator { FName Type, Name; };
		struct FEnumOperand { const DEnum* Type; uint64 Value; };
		using FNumber = std::variant<int64, uint64, double>;
		using FValue = std::variant<std::monostate, bool, FNumber, FEnumerator, FEnumOperand>;
		using FToken = std::variant<EOp, FName, FValue>;
		using FProgram = std::vector<FToken>;

		class FParser
		{
		public:
			explicit FParser(std::string_view Text) : Input(Text) {}

			auto Compile() -> FProgram
			{
				if (!Expression(1, 0) || !Input.empty()) return {};
				return std::move(Code);
			}

		private:
			auto SkipSpace() -> void
			{
				while (!Input.empty() && std::isspace(static_cast<unsigned char>(Input.front()))) Input.remove_prefix(1);
			}

			auto Take(std::string_view Text) -> bool
			{
				if (!Input.starts_with(Text)) return false;
				Input.remove_prefix(Text.size());
				return true;
			}

			auto Expression(int Minimum, int Depth) -> bool
			{
				if (Depth >= 64) return false;
				SkipSpace();
				if (Take("!"))
				{
					if (!Expression(3, Depth + 1)) return false;
					Code.emplace_back(EOp::Not);
				}
				else if (Take("("))
				{
					if (!Expression(1, Depth + 1) || !Take(")")) return false;
				}
				else if (!Operand()) return false;
				SkipSpace();
				while (true)
				{
					const auto* Next = std::ranges::find_if(Binary, [&](const auto& Entry) { return Input.starts_with(Entry.Text); });
					if (Next == std::end(Binary) || Next->Precedence < Minimum) return true;
					Input.remove_prefix(Next->Text.size());
					// Same precedence on the right gives UE's right-to-left associativity.
					if (!Expression(Next->Precedence, Depth + 1)) return false;
					Code.emplace_back(Next->Op);
				}
			}

			auto Identifier() -> std::string_view
			{
				size_t Count = 0;
				for (const unsigned char C : Input)
				{
					if (C != '_' && !std::isalpha(C) && !(Count && std::isdigit(C))) break;
					++Count;
				}
				const auto Name = Input.substr(0, Count);
				Input.remove_prefix(Count);
				return Name;
			}

			auto Operand() -> bool
			{
				const auto Start = Input;
				const auto First = Identifier();
				if (First.empty()) return Number();
				auto Last = First;
				while (Take("::"))
				{
					Last = Identifier();
					if (Last.empty()) return false;
				}
				if (Last.size() >= FName::MaxSize) return false;
				if (First.data() != Last.data())
				{
					const auto Type = Start.substr(0, Start.size() - Input.size() - Last.size() - 2);
					if (Type.size() >= FName::MaxSize) return false;
					Code.emplace_back(FValue{FEnumerator{FName(Type), FName(Last)}});
				}
				else if (std::ranges::equal(First, std::string_view("true"), {}, StringUtils::ToLowerAscii))
					Code.emplace_back(FValue{true});
				else if (std::ranges::equal(First, std::string_view("false"), {}, StringUtils::ToLowerAscii))
					Code.emplace_back(FValue{false});
				else Code.emplace_back(FName(First));
				return true;
			}

			auto Number() -> bool
			{
				if (Input.empty()) return false;
				const bool Positive = Take("+");
				if (Input.empty() || (Positive && Input.starts_with('-'))) return false;
				const auto* Begin = Input.data();
				const auto* End = Begin + Input.size();
				double Real;
				const auto Parsed = std::from_chars(Begin, End, Real);
				if (Parsed.ec != std::errc{} || !std::isfinite(Real)) return false;
				const std::string_view Literal(Begin, Parsed.ptr - Begin);
				Input.remove_prefix(Literal.size());
				FNumber Value = Real;
				if (Literal.find_first_of(".eE") == std::string_view::npos)
				{
					if (Literal.starts_with('-')) Value = int64{};
					else Value = uint64{};
					const bool Valid = std::visit([&](auto& Integer) {
						return std::from_chars(Begin, Parsed.ptr, Integer).ec == std::errc{};
					}, Value);
					if (!Valid) return false;
				}
				Code.emplace_back(FValue{Value});
				return true;
			}

			std::string_view Input;
			FProgram Code;
		};

		// Preserve integer precision beyond 2^53 and avoid converting a negative value to unsigned.
		template<typename T>
		auto CompareReal(double A, T B) -> std::partial_ordering
		{
			const double Limit = std::ldexp(1., std::numeric_limits<T>::digits);
			if (A >= Limit) return std::partial_ordering::greater;
			if (A < (std::is_signed_v<T> ? -Limit : 0.)) return std::partial_ordering::less;
			const auto Integral = static_cast<T>(A);
			if (Integral != B) return Integral <=> B;
			return A <=> std::trunc(A);
		}

		auto Compare(const FNumber& A, const FNumber& B) -> std::partial_ordering
		{
			return std::visit([]<typename L, typename R>(L Left, R Right) -> std::partial_ordering {
				if constexpr (std::is_same_v<L, R>) return Left <=> Right;
				else if constexpr (std::is_same_v<L, double>) return CompareReal(Left, Right);
				else if constexpr (std::is_same_v<R, double>) return 0 <=> CompareReal(Right, Left);
				else if (std::cmp_equal(Left, Right)) return std::partial_ordering::equivalent;
				else return std::cmp_less(Left, Right) ? std::partial_ordering::less : std::partial_ordering::greater;
			}, A, B);
		}

		auto EqualEnum(const FEnumOperand& Field, const FValue& Other) -> std::optional<bool>
		{
			if (auto* Peer = std::get_if<FEnumOperand>(&Other); Peer && Field.Type == Peer->Type)
				return Field.Value == Peer->Value;
			const auto* Literal = std::get_if<FEnumerator>(&Other);
			if (!Literal || (Literal->Type != Field.Type->GetShortName() && Literal->Type != Field.Type->GetQualifiedName()))
				return {};
			const auto* Record = Field.Type->FindValueRecordByName(Literal->Name);
			if (!Record) return {};
			return Field.Value == Record->Value;
		}

		auto Apply(EOp Op, const FValue& A, const FValue& B) -> FValue
		{
			if (const auto* Left = std::get_if<FNumber>(&A))
			{
				const auto* Right = std::get_if<FNumber>(&B);
				if (!Right) return {};
				const auto Order = Compare(*Left, *Right);
				switch (Op)
				{
				case EOp::Equal: return Order == 0;
				case EOp::NotEqual: return Order != 0;
				case EOp::Less: return Order < 0;
				case EOp::Greater: return Order > 0;
				case EOp::LessEqual: return Order <= 0;
				case EOp::GreaterEqual: return Order >= 0;
				default: return {};
				}
			}
			if (const auto* Left = std::get_if<bool>(&A))
			{
				const auto* Right = std::get_if<bool>(&B);
				if (!Right) return {};
				switch (Op)
				{
				case EOp::And: return *Left && *Right;
				case EOp::Or: return *Left || *Right;
				case EOp::Equal: return *Left == *Right;
				case EOp::NotEqual: return *Left != *Right;
				default: return {};
				}
			}
			if (Op != EOp::Equal && Op != EOp::NotEqual) return {};
			std::optional<bool> Equal;
			if (const auto* Left = std::get_if<FEnumOperand>(&A)) Equal = EqualEnum(*Left, B);
			else if (const auto* Right = std::get_if<FEnumOperand>(&B)) Equal = EqualEnum(*Right, A);
			if (!Equal) return {};
			return *Equal == (Op == EOp::Equal);
		}

		struct FContext
		{
			const DStructBase& Type;
			const void* Container;
			const FProperty& Field;

			auto Read(FName Name) const -> FValue
			{
				const auto* Property = Type.FindPropertyByName(Name);
				if (!Property || Property == &Field || Property->GetArrayDim() != 1) return {};
				const auto* Data = Property->GetValuePtr(Container);
				if (!Data) return {};
				using Kind = DurinCodeGen::EPropertyGenFlags;
				switch (Property->GetKind())
				{
				case Kind::Bool: return *static_cast<const bool*>(Data);
				case Kind::Int8: return FNumber{int64(*static_cast<const int8*>(Data))};
				case Kind::Int16: return FNumber{int64(*static_cast<const int16*>(Data))};
				case Kind::Int32: return FNumber{int64(*static_cast<const int32*>(Data))};
				case Kind::Int64: return FNumber{*static_cast<const int64*>(Data)};
				case Kind::UInt8: return FNumber{uint64(*static_cast<const uint8*>(Data))};
				case Kind::UInt16: return FNumber{uint64(*static_cast<const uint16*>(Data))};
				case Kind::UInt32: return FNumber{uint64(*static_cast<const uint32*>(Data))};
				case Kind::UInt64: return FNumber{*static_cast<const uint64*>(Data)};
				case Kind::Float:
				case Kind::Double:
				{
					const double Value = Property->GetKind() == Kind::Float
						? *static_cast<const float*>(Data) : *static_cast<const double*>(Data);
					if (!std::isfinite(Value)) return {};
					return FNumber{Value};
				}
				case Kind::Enum:
				{
					const auto* Enum = static_cast<const FEnumProperty*>(Property);
					const auto* Definition = Enum->GetEnum();
					if (!Definition) return {};
					const auto Value = Enum->GetValueAsUInt64(Container);
					if (!Definition->FindValueRecordByValue(Value)) return {};
					return FEnumOperand{Definition, Value};
				}
				default: return {};
				}
			}

			// Walk the compiled postfix program backwards. Both branches must be well typed.
			auto Evaluate(std::span<const FToken>& Code) const -> FValue
			{
				const auto& Token = Code.back();
				Code = Code.first(Code.size() - 1);
				if (const auto* Name = std::get_if<FName>(&Token)) return Read(*Name);
				if (const auto* Constant = std::get_if<FValue>(&Token)) return *Constant;
				const auto Op = std::get<EOp>(Token);
				const auto Right = Evaluate(Code);
				if (Op != EOp::Not) return Apply(Op, Evaluate(Code), Right);
				if (const auto* Flag = std::get_if<bool>(&Right)) return !*Flag;
				return {};
			}
		};
	}

	auto EvaluateEditCondition(std::string_view Expression, const DStructBase& Type,
		const void* Container, const FProperty& Field) -> std::optional<bool>
	{
		if (!Container || Expression.size() > 4096) return {};
		// Cache syntax only. Never retain descriptors, owners or values across reloads.
		static thread_local std::map<std::string, FProgram, std::less<>> Programs;
		auto It = Programs.find(Expression);
		if (It == Programs.end())
		{
			if (Programs.size() >= 512) Programs.clear();
			It = Programs.emplace(Expression, FParser(Expression).Compile()).first;
		}
		std::span<const FToken> Code = It->second;
		if (Code.empty()) return {};
		const auto Result = FContext{Type, Container, Field}.Evaluate(Code);
		if (const auto* Flag = std::get_if<bool>(&Result)) return *Flag;
		return {};
	}
}
