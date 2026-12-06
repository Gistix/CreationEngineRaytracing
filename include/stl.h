#pragma once

#if defined(SKYRIM)
namespace CESE = SKSE;
#elif defined(FALLOUT4)
namespace CESE = F4SE;
#endif

namespace stl
{
#if defined(SKYRIM)
	using namespace CESE::stl;
#elif defined(FALLOUT4)
	template <class E, class U = std::underlying_type_t<E>>
	struct enumeration : public REX::TEnumSet<E, U>
	{
		using base = REX::TEnumSet<E, U>;
		using base::base;

		constexpr enumeration() noexcept = default;
		constexpr enumeration(E a_val) noexcept : base(a_val) {}
		constexpr enumeration(base a_val) noexcept : base(a_val) {}
	};

	[[nodiscard]] inline auto utf16_to_utf8(std::wstring_view a_in) noexcept
		-> std::optional<std::string>
	{
		std::string out;
		REX::UTF16_TO_UTF8(a_in, out);
		return out;
	}
#endif

	template <class T, std::size_t Size = 5>
	void write_thunk_call(std::uintptr_t a_src)
	{
		auto& trampoline = CESE::GetTrampoline();
		if (Size == 6) {
			T::func = *(uintptr_t*)trampoline.write_call<6>(a_src, T::thunk);
		}
		else {
			T::func = trampoline.write_call<Size>(a_src, T::thunk);
		}
	}

	template <class F, size_t index, class T>
	void write_vfunc()
	{
		REL::Relocation<std::uintptr_t> vtbl{ F::VTABLE[index] };
		T::func = vtbl.write_vfunc(T::size, T::thunk);
	}

	template <std::size_t idx, class T>

	void write_vfunc(REL::VariantID id)
	{
		REL::Relocation<std::uintptr_t> vtbl{ id };
		T::func = vtbl.write_vfunc(idx, T::thunk);
	}

	template <std::size_t idx, class T>
	void write_vfunc(REL::VariantOffset offset)
	{
		REL::Relocation<std::uintptr_t> vtbl{ offset };
		T::func = vtbl.write_vfunc(idx, T::thunk);
	}

	template <class T>
	void write_thunk_jmp(std::uintptr_t a_src)
	{
		auto& trampoline = CESE::GetTrampoline();
#if defined(SKYRIM)
		T::func = trampoline.write_branch<5>(a_src, T::thunk);
#elif defined(FALLOUT4)
		T::func = trampoline.write_jmp<5>(a_src, T::thunk);
#endif
	}

	template <class F, class T>
	void write_vfunc()
	{
		write_vfunc<F, 0, T>();
	}

	template <class T>
	void detour_thunk(REL::RelocationID a_relId)
	{
		T::func = a_relId.address();
		DetourTransactionBegin();
		DetourUpdateThread(GetCurrentThread());
		DetourAttach(reinterpret_cast<PVOID*>(&T::func), reinterpret_cast<PVOID>(T::thunk));
		DetourTransactionCommit();
	}

#if defined(FALLOUT4)
	template <class T>
	void detour_thunk(REL::VariantID a_relId)
	{
		T::func = a_relId.address();
		DetourTransactionBegin();
		DetourUpdateThread(GetCurrentThread());
		DetourAttach(reinterpret_cast<PVOID*>(&T::func), reinterpret_cast<PVOID>(T::thunk));
		DetourTransactionCommit();
	}
#endif

	template <class T>
	void detour_thunk_ignore_func(REL::RelocationID a_relId)
	{
		auto target = reinterpret_cast<PVOID>(a_relId.address());
		DetourTransactionBegin();
		DetourUpdateThread(GetCurrentThread());
		DetourAttach(&target, reinterpret_cast<PVOID>(T::thunk));
		DetourTransactionCommit();
	}

	template <std::size_t idx, class T>
	void detour_vfunc(void* target)
	{
		auto vtable = *reinterpret_cast<uintptr_t**>(target);
		T::func = vtable[idx];
		DetourTransactionBegin();
		DetourUpdateThread(GetCurrentThread());
		DetourAttach(reinterpret_cast<PVOID*>(&T::func), reinterpret_cast<PVOID>(T::thunk));
		DetourTransactionCommit();
	}
}