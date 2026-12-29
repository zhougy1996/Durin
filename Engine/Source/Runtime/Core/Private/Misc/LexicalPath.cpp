#include "Misc/Paths.h"

#ifdef _WIN32
#include "Windows/WindowsPlatform.h"
#endif

namespace Durin
{
	namespace
	{
		auto HasParentComponent(const std::filesystem::path& Path) -> bool
		{
			return std::ranges::any_of(Path, [](const std::filesystem::path& Component) { return Component == ".."; });
		}

		auto WithoutTrailingSeparator(std::filesystem::path Path) -> std::filesystem::path
		{
			while (Path.has_relative_path() && Path.filename().empty()) Path = Path.parent_path();
			return Path;
		}

		// Use the same mapping for whole keys and individual components, even
		// if a caller changes the process locale while an index is populated.
		auto ComparisonKey(const std::filesystem::path& Path) -> std::filesystem::path
		{
#ifdef _WIN32
			const auto& Text = Path.native();
			if (Text.empty()) return {};
			const auto Map = [&](wchar_t* Output, int Capacity) {
				return LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE,
					Text.data(), static_cast<int>(Text.size()), Output, Capacity, nullptr, nullptr, 0);
			};
			const int Size = Map(nullptr, 0);
			if (!Size) throw std::system_error(GetLastError(), std::system_category());
			std::wstring Key(Size, L'\0');
			if (!Map(Key.data(), Size)) throw std::system_error(GetLastError(), std::system_category());
			return std::filesystem::path(std::move(Key));
#else
			return Path;
#endif
		}

		auto ComponentsEqual(const std::filesystem::path& A, const std::filesystem::path& B) -> bool
		{
#ifdef _WIN32
			return A == B || ComparisonKey(A) == ComparisonKey(B);
#else
			return A == B;
#endif
		}
	}

	auto FPaths::MakePathComparisonKey(const std::filesystem::path& NormalizedPath) -> std::filesystem::path
	{
		return ComparisonKey(NormalizedPath);
	}

	auto FPaths::TryMakeLexicalRelativePath(
		const std::filesystem::path& Candidate,
		const std::filesystem::path& Parent,
		std::filesystem::path& OutRelative) -> bool
	{
		OutRelative.clear();
		if (Candidate.empty() || Parent.empty() || !Candidate.is_absolute() || !Parent.is_absolute()) return false;
		if (HasParentComponent(Candidate) || HasParentComponent(Parent)) return false;

		const std::filesystem::path ComparableCandidate = WithoutTrailingSeparator(Candidate);
		const std::filesystem::path ComparableParent = WithoutTrailingSeparator(Parent);
		auto CandidateIt = ComparableCandidate.begin();
		for (auto ParentIt = ComparableParent.begin(); ParentIt != ComparableParent.end(); ++ParentIt, ++CandidateIt)
		{
			if (CandidateIt == ComparableCandidate.end() || !ComponentsEqual(*CandidateIt, *ParentIt)) return false;
		}
		for (; CandidateIt != ComparableCandidate.end(); ++CandidateIt)
			OutRelative /= *CandidateIt;
		return true;
	}

	auto FPaths::IsLexicalDescendantPath(
		const std::filesystem::path& Candidate,
		const std::filesystem::path& Parent,
		bool bRecursive) -> bool
	{
		std::filesystem::path Relative;
		if (!FPaths::TryMakeLexicalRelativePath(Candidate, Parent, Relative) || Relative.empty()) return false;
		return bRecursive || Relative.parent_path().empty();
	}

	auto FPaths::TryResolveContainedPath(
		const std::filesystem::path& Candidate,
		const std::filesystem::path& Root,
		std::filesystem::path& OutResolvedCandidate,
		std::error_code& OutError) -> bool
	{
		OutResolvedCandidate.clear();
		OutError.clear();
		if (Candidate.empty() || Root.empty() || !Candidate.is_absolute() || !Root.is_absolute())
		{
			OutError = std::make_error_code(std::errc::invalid_argument);
			return false;
		}

		const std::filesystem::path ResolvedRoot = std::filesystem::weakly_canonical(Root, OutError);
		if (OutError) return false;
		const std::filesystem::path ResolvedCandidate = std::filesystem::weakly_canonical(Candidate, OutError);
		if (OutError) return false;
		if (!FPaths::IsLexicalDescendantPath(ResolvedCandidate, ResolvedRoot, true)) return false;
		OutResolvedCandidate = ResolvedCandidate;
		return true;
	}
}
