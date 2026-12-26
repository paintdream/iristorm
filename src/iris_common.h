/*
The Iristorm Concurrency Framework

This software is a C++ 11 Header-Only reimplementation of core part from project PaintsNow.

The MIT License (MIT)

Copyright (c) 2014-2026 PaintDream

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

*/

#pragma once

#include <cstdlib>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <utility>
#include <tuple>
#include <atomic>
#include <array>
#include <algorithm>
#include <memory>
#include <cmath>
#include <mutex>
#include <vector>
#include <cstring>
#include <functional>
#include <thread>

#if (defined(__cplusplus) && __cplusplus >= 201703L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201703L)
#include <string_view>
#include <string>
#include <optional>
#include <limits>
#include <type_traits>
#define IRIS_HAS_ENUM_REFLECTION 1
#else
#define IRIS_HAS_ENUM_REFLECTION 0
#endif

#ifndef IRIS_DEFAULT_BLOCK_SIZE
#define IRIS_DEFAULT_BLOCK_SIZE (1024)
#endif

#ifndef IRIS_DEFAULT_PAGE_SIZE
#define IRIS_DEFAULT_PAGE_SIZE (IRIS_DEFAULT_BLOCK_SIZE * 64)
#endif

// destructive interference size (a.k.a. false-sharing granularity).
// 64 covers x86-64 and most ARM; override with 128 for platforms whose
// prefetcher pulls cache-line pairs (e.g. Apple Silicon, some POWER).
#ifndef IRIS_CACHE_LINE_SIZE
#define IRIS_CACHE_LINE_SIZE (64)
#endif

// non-temporal streaming stores, enabled only on x86-64 (SSE2 baseline)
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(IRIS_DISABLE_NT_STREAM)
#define IRIS_NT_STREAM 1
#include <immintrin.h>
#define IRIS_SFENCE() _mm_sfence()
#define IRIS_NT_STORE_128(dst, src) _mm_stream_si128(reinterpret_cast<__m128i*>(dst), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src)))
#else
#define IRIS_NT_STREAM 0
#endif

// spin-wait pause hint (reduces power/SMT-sibling contention in short busy waits).
#ifndef IRIS_CPU_PAUSE
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#define IRIS_CPU_PAUSE() _mm_pause()
#elif defined(__x86_64__) || defined(__i386__)
#define IRIS_CPU_PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)
#if defined(_MSC_VER)
#include <intrin.h>
#define IRIS_CPU_PAUSE() __yield()
#else
#define IRIS_CPU_PAUSE() __builtin_arm_yield()
#endif
#else
// no architecture hint available: keep the spin loop intact with a compiler barrier
#define IRIS_CPU_PAUSE() std::atomic_signal_fence(std::memory_order_seq_cst)
#endif
#endif

#ifndef IRIS_PROFILE_THREAD
#define IRIS_PROFILE_THREAD(name, i)
#endif

#ifndef IRIS_PROFILE_SCOPE
#define IRIS_PROFILE_SCOPE(name)
#endif

#ifndef IRIS_PROFILE_PUSH
#define IRIS_PROFILE_PUSH(name)
#endif

#ifndef IRIS_PROFILE_POP
#define IRIS_PROFILE_POP()
#endif

// Coroutine fiber profiling hooks (invoked by iris_coroutine.h). Profiler-
// agnostic: iris never names a concrete profiler. The host engine overrides
// these to map onto its profiler's fiber API (e.g. Tracy fibers under
// TRACY_ENABLE + TRACY_FIBERS). The defaults are empty (resume/destroy are
// called explicitly at the call sites), so upstream iris builds standalone with
// no profiler dependency.
//
//   IRIS_PROFILE_COROUTINE_CURRENT()                  -> current fiber name
//   IRIS_PROFILE_COROUTINE_SELF(fiber)                -> enter fiber for current resume
//   IRIS_PROFILE_COROUTINE_RESUME(coro, fiber)        -> before coro.resume()
//   IRIS_PROFILE_COROUTINE_DESTROY(coro, fiber)       -> before coro.destroy()
#ifndef IRIS_PROFILE_COROUTINE_CURRENT
#define IRIS_PROFILE_COROUTINE_CURRENT() (static_cast<const char*>(nullptr))
#endif

#ifndef IRIS_PROFILE_COROUTINE_SELF
#define IRIS_PROFILE_COROUTINE_SELF(fiber) do { (void)(fiber); } while (0)
#endif

#ifndef IRIS_PROFILE_COROUTINE_RESUME
#define IRIS_PROFILE_COROUTINE_RESUME(coro, fiber) do { (void)(coro); (void)(fiber); } while (0)
#endif

#ifndef IRIS_PROFILE_COROUTINE_DESTROY
#define IRIS_PROFILE_COROUTINE_DESTROY(coro, fiber) do { (void)(coro); (void)(fiber); } while (0)
#endif

#ifndef IRIS_SHARED_LIBRARY_INTERFACE
#define IRIS_SHARED_LIBRARY_INTERFACE
#endif

#ifndef IRIS_DEBUG
#ifdef _DEBUG
#define IRIS_DEBUG _DEBUG
#else
#define IRIS_DEBUG 0
#endif
#endif

#ifndef IRIS_ASSERT
#define IRIS_ASSERT assert
#endif

namespace iris {
	static constexpr size_t default_block_size = IRIS_DEFAULT_BLOCK_SIZE;
	static constexpr size_t default_page_size = IRIS_DEFAULT_PAGE_SIZE;
	static constexpr size_t default_cache_line_size = IRIS_CACHE_LINE_SIZE;

	// debug utilities for multi-thread programming
	template <typename atomic_t>
	struct iris_write_fence_t {
		explicit operator bool() const noexcept {
			return true;
		}

#if IRIS_DEBUG
		iris_write_fence_t(std::atomic<atomic_t>& var, std::thread::id& id) noexcept : variable(&var), thread_id(&id) {
			acquire(*variable, *thread_id);
		}

		iris_write_fence_t(const iris_write_fence_t&) = delete;
		iris_write_fence_t& operator = (const iris_write_fence_t&) = delete;

		iris_write_fence_t(iris_write_fence_t&& rhs) noexcept : variable(rhs.variable), thread_id(rhs.thread_id) {
			rhs.variable = nullptr;
			rhs.thread_id = nullptr;
		}

		iris_write_fence_t& operator = (iris_write_fence_t&&) = delete;

		~iris_write_fence_t() noexcept {
			if (variable != nullptr) {
				release(*variable, *thread_id);
			}
		}

		static void acquire(std::atomic<atomic_t>& variable, std::thread::id& thread_id) noexcept {
			const atomic_t prev = variable.exchange(~(atomic_t)0, std::memory_order_acquire);
			IRIS_ASSERT(prev == 0);
			(void)prev;
			thread_id = std::this_thread::get_id();
		}

		static void release(std::atomic<atomic_t>& variable, std::thread::id& thread_id) noexcept {
			thread_id = std::thread::id();
			const atomic_t prev = variable.exchange(0, std::memory_order_release);
			IRIS_ASSERT(prev == ~(atomic_t)0);
			(void)prev;
		}

	private:
		std::atomic<atomic_t>* variable;
		std::thread::id* thread_id;
#else
		iris_write_fence_t() noexcept = default;
		iris_write_fence_t(const iris_write_fence_t&) = delete;
		iris_write_fence_t& operator = (const iris_write_fence_t&) = delete;
		iris_write_fence_t(iris_write_fence_t&&) noexcept = default;
		iris_write_fence_t& operator = (iris_write_fence_t&&) = delete;
#endif
	};

	template <typename atomic_t>
	struct iris_read_fence_t {
		explicit operator bool() const noexcept {
			return true;
		}

#if IRIS_DEBUG
		iris_read_fence_t(std::atomic<atomic_t>& var, std::thread::id&) noexcept : variable(&var) {
			acquire(*variable);
		}

		iris_read_fence_t(const iris_read_fence_t&) = delete;
		iris_read_fence_t& operator = (const iris_read_fence_t&) = delete;

		iris_read_fence_t(iris_read_fence_t&& rhs) noexcept : variable(rhs.variable) {
			rhs.variable = nullptr;
		}

		iris_read_fence_t& operator = (iris_read_fence_t&&) = delete;

		~iris_read_fence_t() noexcept {
			if (variable != nullptr) {
				release(*variable);
			}
		}

		static void acquire(std::atomic<atomic_t>& variable, std::thread::id&) noexcept {
			acquire(variable);
		}

		static void acquire(std::atomic<atomic_t>& variable) noexcept {
			const atomic_t prev = variable.fetch_add(1, std::memory_order_acquire);
			IRIS_ASSERT(prev != ~(atomic_t)0);
			(void)prev;
		}

		static void release(std::atomic<atomic_t>& variable, std::thread::id&) noexcept {
			release(variable);
		}

		static void release(std::atomic<atomic_t>& variable) noexcept {
			const atomic_t prev = variable.fetch_sub(1, std::memory_order_release);
			IRIS_ASSERT(prev != 0 && prev != ~(atomic_t)0);
			(void)prev;
		}

	private:
		std::atomic<atomic_t>* variable;
#else
		iris_read_fence_t() noexcept = default;
		iris_read_fence_t(const iris_read_fence_t&) = delete;
		iris_read_fence_t& operator = (const iris_read_fence_t&) = delete;
		iris_read_fence_t(iris_read_fence_t&&) noexcept = default;
		iris_read_fence_t& operator = (iris_read_fence_t&&) = delete;
#endif
	};

	template <typename atomic_t = size_t>
	struct enable_read_write_fence_t {
#if IRIS_DEBUG
		iris_read_fence_t<atomic_t> read_fence() const noexcept {
			return iris_read_fence_t<atomic_t>(monitor, thread_id);
		}

		iris_write_fence_t<atomic_t> write_fence() const noexcept {
			return iris_write_fence_t<atomic_t>(monitor, thread_id);
		}

		void acquire_read() const noexcept {
			iris_read_fence_t<atomic_t>::acquire(monitor, thread_id);
		}

		void release_read() const noexcept {
			iris_read_fence_t<atomic_t>::release(monitor, thread_id);
		}

		void acquire_write() const noexcept {
			iris_write_fence_t<atomic_t>::acquire(monitor, thread_id);
		}

		void release_write() const noexcept {
			iris_write_fence_t<atomic_t>::release(monitor, thread_id);
		}
#else
		iris_read_fence_t<atomic_t> read_fence() const noexcept {
			return iris_read_fence_t<atomic_t>();
		}

		iris_write_fence_t<atomic_t> write_fence() const noexcept {
			return iris_write_fence_t<atomic_t>();
		}

		void acquire_read() const noexcept {}
		void release_read() const noexcept {}
		void acquire_write() const noexcept {}
		void release_write() const noexcept {}
#endif
	private:
#if IRIS_DEBUG
		mutable std::atomic<atomic_t> monitor{ 0 };
		mutable std::thread::id thread_id;
#endif
	};

	// in out fence is to protect dual input/output data structures such as queue_list_t or deque
	template <typename atomic_t = size_t>
	struct enable_in_out_fence_t {
#if IRIS_DEBUG
		iris_write_fence_t<atomic_t> in_fence() const noexcept {
			return iris_write_fence_t<atomic_t>(in_monitor, in_thread_id);
		}

		iris_write_fence_t<atomic_t> out_fence() const noexcept {
			return iris_write_fence_t<atomic_t>(out_monitor, out_thread_id);
		}

		void acquire_in() const noexcept {
			return iris_write_fence_t<atomic_t>::acquire(in_monitor, in_thread_id);
		}

		void release_in() const noexcept {
			return iris_write_fence_t<atomic_t>::release(in_monitor, in_thread_id);
		}

		void acquire_out() const noexcept {
			return iris_write_fence_t<atomic_t>::acquire(out_monitor, out_thread_id);
		}

		void release_out() const noexcept {
			return iris_write_fence_t<atomic_t>::release(out_monitor, out_thread_id);
		}
#else
		iris_write_fence_t<atomic_t> in_fence() const noexcept {
			return iris_write_fence_t<atomic_t>();
		}

		iris_write_fence_t<atomic_t> out_fence() const noexcept {
			return iris_write_fence_t<atomic_t>();
		}

		void acquire_in() const noexcept {}
		void release_in() const noexcept {}
		void acquire_out() const noexcept {}
		void release_out() const noexcept {}
#endif

	private:
#if IRIS_DEBUG
		mutable std::atomic<atomic_t> in_monitor{ 0 };
		mutable std::atomic<atomic_t> out_monitor{ 0 };
		mutable std::thread::id in_thread_id;
		mutable std::thread::id out_thread_id;
#endif
	};

	struct iris_no_mutex_t {
		void lock() noexcept {}
		void unlock() noexcept {}
	};

	namespace impl {
		template <typename value_t>
		inline typename std::enable_if<std::is_signed<value_t>::value, bool>::type iris_is_negative(value_t v) noexcept {
			return v < static_cast<value_t>(0);
		}

		template <typename value_t>
		inline typename std::enable_if<!std::is_signed<value_t>::value, bool>::type iris_is_negative(value_t) noexcept {
			return false;
		}
	}

	// check if casting from source_t to target_t is lossless
	template <typename target_t, typename source_t>
	target_t iris_verify_cast(source_t&& src) noexcept {
		using src_val_t = typename std::remove_cv<typename std::remove_reference<source_t>::type>::type;
		target_t ret = static_cast<target_t>(src);
		IRIS_ASSERT(static_cast<src_val_t>(ret) == src);
		IRIS_ASSERT(impl::iris_is_negative(src) == impl::iris_is_negative(ret));
		return ret;
	}

	template <typename return_t>
	constexpr auto iris_overload_cast(return_t (*ptr)()) {
		return ptr;
	}

	template <typename return_t, typename... args_t>
	constexpr auto iris_overload_cast(return_t (*ptr)(args_t...)) {
		return ptr;
	}

	template <typename return_t, typename... args_t, typename type_t>
	constexpr auto iris_overload_cast(return_t (type_t::*ptr)(args_t...)) {
		return ptr;
	}

	template <typename return_t, typename type_t>
	constexpr auto iris_overload_cast(return_t (type_t::*ptr)()) {
		return ptr;
	}

	template <typename return_t, typename... args_t, typename type_t>
	constexpr auto iris_overload_cast(return_t (type_t::*ptr)(args_t...) const) {
		return ptr;
	}

	template <typename return_t, typename type_t>
	constexpr auto iris_overload_cast(return_t (type_t::*ptr)() const) {
		return ptr;
	}

	// static variable provider template
	template <typename type_t>
	struct iris_static_instance_base_t {
		static type_t& get_thread_local() noexcept {
			static thread_local type_t instance;
			return instance;
		}

		static type_t& get_global() noexcept {
			static type_t instance;
			return instance;
		}

		static size_t get_unique_hash() noexcept {
			// non-const sentinel prevents linker ICF (/OPT:ICF, --icf=all) from merging distinct instantiations
			static char sentinel = 0;
			return static_cast<size_t>(reinterpret_cast<uintptr_t>(&sentinel));
		}
	};

	template <typename type_t>
	struct iris_static_instance_t : iris_static_instance_base_t<type_t> {};

	// gcc/clang cannot export template instance across shared library (i.e. 'extern template struct' not works but msvc does)
	// these lines are ugly but works in both of them
#define DECLARE_SHARED_STATIC_INSTANCE(type) \
	template <> \
	struct iris_static_instance_t<type> { \
		IRIS_SHARED_LIBRARY_INTERFACE static type& get_thread_local() noexcept; \
		IRIS_SHARED_LIBRARY_INTERFACE static type& get_global() noexcept; \
		IRIS_SHARED_LIBRARY_INTERFACE static size_t get_unique_hash() noexcept; \
	} \

#define IMPLEMENT_SHARED_STATIC_INSTANCE(type) \
	type& iris_static_instance_t<type>::get_thread_local() noexcept { \
		return iris_static_instance_base_t<type>::get_thread_local(); \
	} \
	type& iris_static_instance_t<type>::get_global() noexcept { \
		return iris_static_instance_base_t<type>::get_global(); \
	} \
	size_t iris_static_instance_t<type>::get_unique_hash() noexcept { \
		return iris_static_instance_base_t<type>::get_unique_hash(); \
	}

	// legacy constexpr log2 algorithm, compatible with C++ 11
	template <size_t i>
	struct iris_log2 : std::conditional<i / 2 != 0, std::integral_constant<size_t, 1 + iris_log2<i / 2>::value>, std::integral_constant<size_t, 0>>::type {};

	template <>
	struct iris_log2<0> : std::integral_constant<size_t, 0> {}; // let log2(0) == 0, only for template reduction compiling

	// std::make_index_sequence for C++ 11
	// seq from stackoverflow http://stackoverflow.com/questions/17424477/implementation-c14-make-integer-sequence by xeo
	template <size_t...> struct iris_sequence { using type = iris_sequence; };
	template <typename s1, typename s2> struct iris_concat;
	template <size_t... i1, size_t... i2>
	struct iris_concat<iris_sequence<i1...>, iris_sequence<i2...>> : iris_sequence<i1..., (sizeof...(i1) + i2)...> {};
	template <size_t n> struct iris_make_sequence;
	template <size_t n>
	struct iris_make_sequence : iris_concat<typename iris_make_sequence<n / 2>::type, typename iris_make_sequence<n - n / 2>::type>::type {};
	template <> struct iris_make_sequence<0> : iris_sequence<> {};
	template <> struct iris_make_sequence<1> : iris_sequence<0> {};
	template <typename type_t, typename member_t>
	constexpr auto iris_add_member_const(member_t type_t::*ptr) {
		return static_cast<const std::remove_const_t<member_t> type_t::*>(ptr);
	};

	template <typename type_t, typename member_t>
	constexpr auto iris_remove_member_const(member_t type_t::*ptr) {
		return static_cast<std::remove_const_t<member_t> type_t::*>(ptr);
	};

	template <typename value_t>
	constexpr value_t iris_get_alignment(value_t a) noexcept {
		return a & (~a + 1); // the same as a & -a, but no compiler warnings.
	}

	template <typename value_t>
	constexpr value_t iris_upper_size(value_t a, value_t c) noexcept {
		return (a + c - 1) / c;
	}

	template <typename value_t>
	constexpr value_t iris_lower_size(value_t a, value_t c) noexcept {
		return a / c;
	}

	template <typename value_t>
	constexpr value_t iris_to_alignment(value_t a, value_t t) noexcept {
		return (a + (t - 1)) & ~(t - 1);
	}

	// binary find / insert / remove extension of std::vector<> like containers.
	template <typename key_t, typename value_t>
	struct iris_key_value_t : std::pair<key_t, value_t> {
		using base = std::pair<key_t, value_t>;
		template <typename key_args_t, typename value_args_t>
		iris_key_value_t(key_args_t&& k, value_args_t&& v) : std::pair<key_t, value_t>(std::forward<key_args_t>(k), std::forward<value_args_t>(v)) {}
		iris_key_value_t(const base& b) : std::pair<key_t, value_t>(b) {}
		iris_key_value_t(base&& b) : std::pair<key_t, value_t>(std::move(b)) {}
		iris_key_value_t(const key_t& k) : std::pair<key_t, value_t>(k, value_t()) {}
		iris_key_value_t() {}

		bool operator == (const iris_key_value_t& rhs) const {
			return base::first == rhs.first;
		}

		bool operator < (const iris_key_value_t& rhs) const {
			return std::less<key_t>()(base::first, rhs.first);
		}
	};

	template <typename key_t, typename value_t>
	iris_key_value_t<typename std::decay<key_t>::type, typename std::decay<value_t>::type> iris_make_key_value(key_t&& k, value_t&& v) {
		return iris_key_value_t<typename std::decay<key_t>::type, typename std::decay<value_t>::type>(std::forward<key_t>(k), std::forward<value_t>(v));
	}

	template <typename iterator_t, typename value_t, typename pred_t>
	iterator_t iris_binary_find(iterator_t begin, iterator_t end, value_t&& value, pred_t&& pred) {
		if (begin == end) {
			return end;
		}

		typename std::decay<decltype(*begin)>::type element(std::forward<value_t>(value));
		iterator_t ip = end;
		if (pred(*--ip, element)) {
			return end; // fast path for inserting at end
		}

		iterator_t it = std::lower_bound(begin, end, element, pred);
		return it != end && !pred(std::move(element), *it) ? it : end;
	}

	template <typename iterator_t, typename value_t>
	iterator_t iris_binary_find(iterator_t begin, iterator_t end, value_t&& value) {
		if (begin == end) {
			return end;
		}

		typename std::decay<decltype(*begin)>::type element(std::forward<value_t>(value));
		iterator_t ip = end;
		if (*--ip < element) {
			return end; // fast path for inserting at end
		}

		iterator_t it = std::lower_bound(begin, end, element);
		return it != end && !(std::move(element) < *it) ? it : end;
	}

	template <typename container_t, typename value_t, typename pred_t>
	typename container_t::iterator iris_binary_insert(container_t& container, value_t&& value, pred_t&& pred) {
		typename container_t::value_type element(std::forward<value_t>(value));
		typename container_t::iterator it = std::upper_bound(container.begin(), container.end(), element, pred);
		typename container_t::iterator ip = it;

		if (it != container.begin() && !pred(*--ip, element)) {
			*ip = std::move(element);
			return ip;
		} else {
			return container.insert(it, std::move(element));
		}
	}

	template <typename container_t, typename value_t>
	typename container_t::iterator iris_binary_insert(container_t& container, value_t&& value) {
		typename container_t::value_type element(std::forward<value_t>(value));
		typename container_t::iterator it = std::upper_bound(container.begin(), container.end(), element);
		typename container_t::iterator ip = it;

		if (it != container.begin() && !(*--ip < element)) {
			*ip = std::move(element);
			return ip;
		} else {
			return container.insert(it, std::move(element));
		}
	}

	template <typename container_t, typename value_t, typename pred_t>
	bool iris_binary_erase(container_t& container, value_t&& value, pred_t&& pred) {
		typename container_t::value_type element(std::forward<value_t>(value));
		typename container_t::iterator it = std::upper_bound(container.begin(), container.end(), element, pred);
		typename container_t::iterator ip = it;

		if (it != container.begin() && !pred(*--ip, std::move(element))) {
			container.erase(ip);
			return true;
		} else {
			return false;
		}
	}

	template <typename container_t, typename value_t>
	bool iris_binary_erase(container_t& container, value_t&& value) {
		typename container_t::value_type element(std::forward<value_t>(value));
		typename container_t::iterator it = std::upper_bound(container.begin(), container.end(), element);
		typename container_t::iterator ip = it;

		if (it != container.begin() && !(*--ip < std::move(element))) {
			container.erase(ip);
			return true;
		} else {
			return false;
		}
	}

	template <typename type_t, typename = void>
	struct iris_is_iterable : std::false_type {};

	template <typename... args_t>
	struct iris_make_void { typedef void type; };
 
	template< typename... args_t>
	using iris_void_t = typename iris_make_void<args_t...>::type;

	template <typename type_t>
	struct iris_is_reference_wrapper : std::false_type {};

	template <typename type_t>
	struct iris_is_reference_wrapper<std::reference_wrapper<type_t>> : std::true_type {};

	template <typename type_t>
	struct iris_is_iterable<type_t,
		iris_void_t<decltype(std::begin(std::declval<type_t&>())), decltype(std::end(std::declval<type_t&>()))>
	> : std::true_type {};

	template <typename type_t, typename = void>
	struct iris_is_map : std::false_type {};

	template <typename type_t>
	struct iris_is_map<type_t, iris_void_t<typename type_t::mapped_type>> : std::true_type {};

	template <typename type_t, typename = void>
	struct iris_is_tuple : std::false_type {};

	template <typename type_t>
	struct iris_is_tuple<type_t, iris_void_t<typename std::tuple_size<type_t>::value_type>> : std::true_type {};

	template <typename type_t>
	struct iris_is_keyvalue : std::false_type {};

	template <typename key_t, typename value_t>
	struct iris_is_keyvalue<iris_key_value_t<key_t, value_t>> : std::true_type {};

	template <typename type_t, typename = void>
	struct iris_is_coroutine : std::false_type {};

	template <typename type_t>
	struct iris_is_coroutine<type_t, iris_void_t<typename type_t::promise_type>> : std::true_type {};

	inline uint32_t iris_get_trailing_zeros(uint32_t value) noexcept {
		IRIS_ASSERT(value != 0);
#if defined(_MSC_VER)
		unsigned long index;
		_BitScanForward(&index, value);
		return index;
#else
		return __builtin_ctz(value);
#endif
	}

	inline uint32_t iris_get_trailing_zeros(uint64_t value) noexcept {
		IRIS_ASSERT(value != 0);
#if defined(_MSC_VER)
#if !defined(_M_AMD64)
		uint32_t low_part = (uint32_t)(value & 0xffffffff);
		return low_part == 0 ? iris_get_trailing_zeros((uint32_t)((value >> 31) >> 1)) + 32 : iris_get_trailing_zeros(low_part);
#else
		unsigned long index;
		_BitScanForward64(&index, value);
		return index;
#endif
#else
		return __builtin_ctzll(value);
#endif
	}

	template <typename value_t>
	uint32_t iris_get_trailing_zeros_general(value_t value) noexcept {
		if /* constexpr */ (sizeof(value_t) == sizeof(uint32_t)) {
			return iris_get_trailing_zeros((uint32_t)value);
		} else {
			return iris_get_trailing_zeros((uint64_t)value);
		}
	}

	template <typename type_t, typename index_t>
	void iris_union_set_init(type_t&& vec, index_t from, index_t to) {
		while (from != to) {
			vec[from] = from;
			from++;
		}
	}

	template <typename type_t, typename index_t>
	index_t iris_union_set_find(type_t&& vec, index_t pos) {
		index_t next = pos;
		if (next != vec[next]) {
			do {
				next = vec[next];
			} while (next != vec[next]);

			while (pos != next) {
				index_t i = vec[pos];
				vec[pos] = next;
				pos = i;
			}
		}

		return next;
	}

	template <typename type_t, typename index_t>
	void iris_union_set_join(type_t&& vec, index_t from, index_t to) {
		vec[iris_union_set_find(vec, to)] = iris_union_set_find(vec, from);
	}

	extern IRIS_SHARED_LIBRARY_INTERFACE void* iris_alloc_aligned(size_t size, size_t alignment);
	extern IRIS_SHARED_LIBRARY_INTERFACE void iris_free_aligned(void* data, size_t size) noexcept;

	// global allocator that allocates memory blocks to local allocators.
	template <size_t alloc_size, size_t total_count>
	struct iris_root_allocator_t {
		static constexpr size_t bitmap_count = (total_count + sizeof(size_t) * 8 - 1) / (sizeof(size_t) * 8);

		~iris_root_allocator_t() noexcept {
			IRIS_ASSERT(blocks.empty());
		}

		void* allocate() {
			// do fast operations in critical section
			do {
				std::lock_guard<std::mutex> guard(lock);
				for (size_t i = 0; i < blocks.size(); i++) {
					block_t& block = blocks[i];
					for (size_t n = 0; n < bitmap_count; n++) {
						size_t& bitmap = block.bitmap[n];
						size_t bit = bitmap + 1;
						bit = bit & (~bit + 1);
						if (bit != 0) {
							size_t index = iris_verify_cast<size_t>(iris_get_trailing_zeros_general(bit)) + n * sizeof(size_t) * 8;
							if (index < total_count) {
								bitmap |= bit;
								return block.address + index * alloc_size;
							}
						}
					}
				}
			} while (false);

			// real allocation, release the critical.
			block_t block;
			block.address = reinterpret_cast<uint8_t*>(iris_alloc_aligned(alloc_size * total_count, alloc_size));
			if (block.address == nullptr) {
				return nullptr;
			}
			std::memset(block.bitmap, 0, sizeof(block.bitmap));
			block.bitmap[0] = 1;

			// write result back
			do {
				std::lock_guard<std::mutex> guard(lock);
				blocks.emplace_back(block);
			} while (false);

			return block.address;
		}

		void deallocate(void* p) {
			if (p == nullptr) {
				return;
			}

			void* t = nullptr;
			const uintptr_t addr = reinterpret_cast<uintptr_t>(p);
			bool found = false;

			do {
				std::lock_guard<std::mutex> guard(lock);

				// loop to find required one.
				for (size_t i = 0; i < blocks.size(); i++) {
					block_t& block = blocks[i];
					const uintptr_t base = reinterpret_cast<uintptr_t>(block.address);
					if (addr >= base && addr < base + alloc_size * total_count) {
						size_t index = static_cast<size_t>((addr - base) / alloc_size);
						size_t page = index / (sizeof(size_t) * 8);
						size_t offset = index & (sizeof(size_t) * 8 - 1);
						IRIS_ASSERT(page < bitmap_count);
						size_t& bitmap = block.bitmap[page];
						IRIS_ASSERT((bitmap & (size_t(1) << offset)) != 0);
						bitmap &= ~(size_t(1) << offset);
						found = true;

						if (bitmap == 0) {
							size_t n;
							for (n = 0; n < bitmap_count; n++) {
								if (block.bitmap[n] != 0)
									break;
							}

							if (n == bitmap_count) {
								t = block.address;
								blocks.erase(blocks.begin() + i);
							}
						}

						break;
					}
				}
			} while (false);

			IRIS_ASSERT(found);
			(void)found;

			if (t != nullptr) {
				// do free
				iris_free_aligned(t, alloc_size * total_count);
			}
		}

		static iris_root_allocator_t& get() {
			return iris_static_instance_t<iris_root_allocator_t>::get_global();
		}

	protected:
		struct block_t {
			uint8_t* address;
			size_t bitmap[bitmap_count];
		};

		std::mutex lock;
		std::vector<block_t> blocks;
	};

	// local allocator, allocate memory with specified alignment requirements.
	// k = element size, m = block size, r = max recycled block count, 0 for not limited, w = control block count
	template <size_t k, size_t m = default_block_size, size_t r = 8, size_t s = default_page_size / m, size_t w = 8>
	struct iris_allocator_t : protected enable_read_write_fence_t<> {
		static_assert(m != 0 && (m & (m - 1)) == 0, "block_size m must be a power of 2");
		static constexpr size_t block_size = m;
		static constexpr size_t item_count = m / k;
		static constexpr size_t bits = 8 * sizeof(size_t);
		static constexpr size_t bitmap_block_size = (item_count + bits - 1) / bits;
		static constexpr size_t mask = bits - 1;

		struct control_block_t {
			control_block_t(iris_allocator_t* alloc) noexcept : allocator(alloc), next(nullptr), ref_count(1), managed(0) {
				for (size_t i = 0; i < bitmap_block_size; i++) {
					bitmap[i].store(0, std::memory_order_relaxed);
				}
			}

			iris_allocator_t* allocator;
			control_block_t* next;
			std::atomic<size_t> ref_count;
			std::atomic<size_t> managed;
			std::atomic<size_t> bitmap[bitmap_block_size];
		};

		static constexpr size_t offset = (sizeof(control_block_t) + k - 1) / k;
		using root_allocator_t = iris_root_allocator_t<m, s>;

		iris_allocator_t() noexcept {
			proxy_get_root_allocator = &iris_allocator_t::get_root_allocator_internal;
			static_assert(item_count / 2 * k > sizeof(control_block_t), "item_count is too small");
			recycle_count.store(0, std::memory_order_relaxed);
			for (size_t n = 0; n < sizeof(control_blocks) / sizeof(control_blocks[0]); n++) {
				control_blocks[n].store(nullptr, std::memory_order_relaxed);
			}

			recycled_head.store(nullptr, std::memory_order_release);
		}

		root_allocator_t& get_root_allocator() {
			return proxy_get_root_allocator();
		}

		~iris_allocator_t() noexcept {
			// deallocate all caches
			root_allocator_t& allocator = get_root_allocator();

			for (size_t n = 0; n < sizeof(control_blocks) / sizeof(control_blocks[0]); n++) {
				control_block_t* p = control_blocks[n].load(std::memory_order_acquire);
				if (p != nullptr) {
					p->~control_block_t();
					allocator.deallocate(p);
				}
			}

			control_block_t* p = recycled_head.load(std::memory_order_acquire);
			while (p != nullptr) {
				control_block_t* t = p->next;
				p->~control_block_t();
				allocator.deallocate(p);
				p = t;
			}
		}

		void* allocate_unsafe() {
			auto guard = write_fence();

			while (true) {
				control_block_t* p = nullptr;
				for (size_t n = 0; p == nullptr && n < sizeof(control_blocks) / sizeof(control_blocks[0]); n++) {
					std::atomic<control_block_t*>& t = control_blocks[n];
					p = t.load(std::memory_order_relaxed);
					if (p != nullptr) {
						t.store(nullptr, std::memory_order_relaxed);
					}
				}

				if (p == nullptr) {
					// need a new block
					p = recycled_head.load(std::memory_order_relaxed);
					if (p != nullptr) {
						control_block_t* t = p->next;
						recycled_head.store(t, std::memory_order_relaxed);

						p->next = nullptr;
						IRIS_ASSERT(p->ref_count.load(std::memory_order_relaxed) >= 1);
						recycle_count.store(recycle_count.load(std::memory_order_relaxed) - 1, std::memory_order_relaxed);
						IRIS_ASSERT(p->managed.load(std::memory_order_relaxed) == 1);
						p->managed.store(0, std::memory_order_relaxed);
					} else {
						void* raw = get_root_allocator().allocate();
						if (raw == nullptr) {
							return nullptr;
						}
						p = new (raw) control_block_t(this);
					}
				} else {
					p->managed.store(0, std::memory_order_relaxed);
				}

				// search for an empty slot
				for (size_t n = 0; n < bitmap_block_size; n++) {
					std::atomic<size_t>& b = p->bitmap[n];
					size_t mask = b.load(std::memory_order_relaxed);
					if (mask != ~size_t(0)) {
						size_t bit = iris_get_alignment(mask + 1);
						if (!(mask & bit)) {
							b.store(mask | bit, std::memory_order_relaxed);
							// get index of bitmap
							size_t index = iris_verify_cast<size_t>(iris_get_trailing_zeros_general(bit)) + offset + n * 8 * sizeof(size_t);
							if (index < item_count) {
								p->ref_count.store(p->ref_count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
								// add to recycle system if needed
								recycle_unsafe(p);

								return reinterpret_cast<char*>(p) + index * k;
							}
						}
					}
				}

				// full?
				try_free_unsafe(p);
			}
		}

		void* allocate_safe() {
			auto guard = read_fence();

			while (true) {
				control_block_t* p = nullptr;
				for (size_t n = 0; p == nullptr && n < sizeof(control_blocks) / sizeof(control_blocks[0]); n++) {
					std::atomic<control_block_t*>& t = control_blocks[n];
					if (t.load(std::memory_order_acquire) != nullptr) {
						p = t.exchange(nullptr, std::memory_order_acquire);
					}
				}

				if (p == nullptr) {
					// need a new block
					p = recycled_head.exchange(nullptr, std::memory_order_acquire);
					if (p != nullptr) {
						control_block_t* t = p->next;
						control_block_t* expected = nullptr;
						if (!recycled_head.compare_exchange_strong(expected, t, std::memory_order_release, std::memory_order_relaxed)) {
							while (t != nullptr) {
								control_block_t* q = t->next;
								control_block_t* h = recycled_head.load(std::memory_order_relaxed);
								do {
									t->next = h;
								} while (!recycled_head.compare_exchange_weak(h, t, std::memory_order_release, std::memory_order_relaxed));

								t = q;
							}
						}

						p->next = nullptr;
						IRIS_ASSERT(p->ref_count.load(std::memory_order_acquire) >= 1);
						recycle_count.fetch_sub(1, std::memory_order_relaxed);
						IRIS_ASSERT(p->managed.load(std::memory_order_acquire) == 1);
						p->managed.store(0, std::memory_order_release);
					} else {
						void* raw = get_root_allocator().allocate();
						if (raw == nullptr) {
							return nullptr;
						}
						p = new (raw) control_block_t(this);
					}
				} else {
					p->managed.store(0, std::memory_order_release);
				}

				// search for an empty slot
				for (size_t n = 0; n < bitmap_block_size; n++) {
					std::atomic<size_t>& b = p->bitmap[n];
					size_t mask = b.load(std::memory_order_acquire);
					if (mask != ~size_t(0)) {
						size_t bit = iris_get_alignment(mask + 1);
						if (!(b.fetch_or(bit, std::memory_order_acquire) & bit)) {
							// get index of bitmap
							size_t index = iris_verify_cast<size_t>(iris_get_trailing_zeros_general(bit)) + offset + n * 8 * sizeof(size_t);
							if (index < item_count) {
								p->ref_count.fetch_add(1, std::memory_order_relaxed);
								// add to recycle system if needed
								recycle_safe(p);

								return reinterpret_cast<char*>(p) + index * k;
							}
						}
					}
				}

				// full?
				try_free_safe(p);
			}

			IRIS_ASSERT(false);
			return nullptr; // never reach here
		}

		static void deallocate_safe(void* ptr) {
			size_t t = reinterpret_cast<size_t>(ptr);
			control_block_t* p = reinterpret_cast<control_block_t*>(t & ~(block_size - 1));
			size_t id = (t - reinterpret_cast<size_t>(p)) / k - offset;
			auto guard = p->allocator->read_fence();

			IRIS_ASSERT(p->allocator != nullptr);
			p->bitmap[id / bits].fetch_and(~(size_t(1) << (id & mask)), std::memory_order_release);
			p->allocator->recycle_safe(p);
		}

		static void deallocate_unsafe(void* ptr) {
			size_t t = reinterpret_cast<size_t>(ptr);
			control_block_t* p = reinterpret_cast<control_block_t*>(t & ~(block_size - 1));
			size_t id = (t - reinterpret_cast<size_t>(p)) / k - offset;
			auto guard = p->allocator->write_fence();

			IRIS_ASSERT(p->allocator != nullptr);
			p->bitmap[id / bits].store(p->bitmap[id / bits].load(std::memory_order_relaxed) & ~(size_t(1) << (id & mask)), std::memory_order_relaxed);
			p->allocator->recycle_unsafe(p);
		}

	protected:
		static root_allocator_t& get_root_allocator_internal() {
			return root_allocator_t::get();
		}

		void try_free_safe(control_block_t* p) {
			IRIS_ASSERT(p->ref_count.load(std::memory_order_acquire) != 0);
			if (p->ref_count.fetch_sub(1, std::memory_order_release) == 1) {
				std::atomic_thread_fence(std::memory_order_acquire);
				for (size_t n = 0; n < sizeof(control_blocks) / sizeof(control_blocks[0]); n++) {
					IRIS_ASSERT(control_blocks[n].load(std::memory_order_acquire) != p);
				}

				p->~control_block_t();
				get_root_allocator().deallocate(p);
			}
		}

		void try_free_unsafe(control_block_t* p) {
			IRIS_ASSERT(p->ref_count.load(std::memory_order_relaxed) != 0);
			size_t count = p->ref_count.load(std::memory_order_relaxed);
			p->ref_count.store(count - 1, std::memory_order_relaxed);
			if (count == 1) {
				for (size_t n = 0; n < sizeof(control_blocks) / sizeof(control_blocks[0]); n++) {
					IRIS_ASSERT(control_blocks[n].load(std::memory_order_relaxed) != p);
				}

				p->~control_block_t();
				get_root_allocator().deallocate(p);
			}
		}

		void recycle_safe(control_block_t* p) {
			IRIS_ASSERT(p->ref_count.load(std::memory_order_acquire) != 0);

			// search for recycled
			if (p->managed.load(std::memory_order_acquire) == 0 && (r == 0 || recycle_count.load(std::memory_order_relaxed) < r) && p->managed.exchange(1, std::memory_order_acquire) == 0) {
				for (size_t n = 0; n < sizeof(control_blocks) / sizeof(control_blocks[0]); n++) {
					control_block_t* expected = nullptr;
					if (control_blocks[n].compare_exchange_strong(expected, p, std::memory_order_release, std::memory_order_relaxed)) {
						return;
					}
				}

				recycle_count.fetch_add(1, std::memory_order_relaxed);

				IRIS_ASSERT(p->next == nullptr);
				control_block_t* h = recycled_head.load(std::memory_order_relaxed);
				do {
					p->next = h;
				} while (!recycled_head.compare_exchange_weak(h, p, std::memory_order_release, std::memory_order_relaxed));
			} else {
				try_free_safe(p);
			}
		}

		void recycle_unsafe(control_block_t* p) {
			IRIS_ASSERT(p->ref_count.load(std::memory_order_relaxed) != 0);

			// search for recycled
			if (p->managed.load(std::memory_order_relaxed) == 0 && (r == 0 || recycle_count.load(std::memory_order_relaxed) < r)) {
				p->managed.store(1, std::memory_order_relaxed);

				for (size_t n = 0; n < sizeof(control_blocks) / sizeof(control_blocks[0]); n++) {
					if (control_blocks[n].load(std::memory_order_relaxed) == nullptr) {
						control_blocks[n].store(p, std::memory_order_relaxed);
						return;
					}
				}

				recycle_count.store(recycle_count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);

				IRIS_ASSERT(p->next == nullptr);
				p->next = recycled_head.load(std::memory_order_relaxed);
				recycled_head.store(p, std::memory_order_relaxed);
			} else {
				try_free_unsafe(p);
			}
		}

	protected:
		root_allocator_t& (*proxy_get_root_allocator)();
		std::atomic<control_block_t*> recycled_head;
		std::atomic<size_t> recycle_count;
		std::atomic<control_block_t*> control_blocks[w];
	};

	template <typename element_t, size_t allocator_block_size = default_block_size>
	struct iris_object_allocator_t : iris_allocator_t<sizeof(element_t), allocator_block_size> {
		static constexpr size_t block_size = allocator_block_size;
		using value_type = element_t;
		using pointer = element_t*;
		using const_pointer = const element_t*;
		using reference = element_t&;
		using const_reference = const element_t&;
		using size_type = size_t;
		using difference_type = ptrdiff_t;
		using propagate_on_container_move_assignment = std::true_type;
		using is_always_equal = std::false_type;

		template <typename morph_t>
		struct rebind { using other = iris_object_allocator_t<morph_t, block_size>; };
		using allocator_t = iris_allocator_t<sizeof(element_t), block_size>;

		element_t* allocate(size_t n) {
			IRIS_ASSERT(n == 1);
			return reinterpret_cast<element_t*>(allocator_t::allocate_safe());
		}

		template <typename... args_t>
		void construct(element_t* p, args_t&&... args) {
			new (p) element_t(std::forward<args_t>(args)...);
		}

		void destroy(element_t* p) {
			p->~element_t();
		}

		void deallocate(element_t* p, size_t n) {
			IRIS_ASSERT(n == 1);
			allocator_t::deallocate_safe(p);
		}
	};

	template <typename element_t, size_t allocator_block_size = default_block_size>
	struct iris_relaxed_object_allocator_t : iris_allocator_t<sizeof(element_t), allocator_block_size> {
		static constexpr size_t block_size = allocator_block_size;
		using value_type = element_t;
		using pointer = element_t*;
		using const_pointer = const element_t*;
		using reference = element_t&;
		using const_reference = const element_t&;
		using size_type = size_t;
		using difference_type = ptrdiff_t;
		using propagate_on_container_move_assignment = std::true_type;
		using is_always_equal = std::false_type;

		template <typename morph_t>
		struct rebind { using other = iris_relaxed_object_allocator_t<morph_t, block_size>; };
		using allocator_t = iris_allocator_t<sizeof(element_t), block_size>;

		element_t* allocate(size_t n) {
			IRIS_ASSERT(n == 1);
			return reinterpret_cast<element_t*>(allocator_t::allocate_unsafe());
		}

		template <typename... args_t>
		void construct(element_t* p, args_t&&... args) {
			new (p) element_t(std::forward<args_t>(args)...);
		}

		void destroy(element_t* p) {
			p->~element_t();
		}

		void deallocate(element_t* p, size_t n) {
			IRIS_ASSERT(n == 1);
			allocator_t::deallocate_unsafe(p);
		}
	};

	template <typename element_t, size_t _block_size = default_block_size>
	struct iris_shared_object_allocator_t {
		static constexpr size_t block_size = _block_size;
		using value_type = element_t;
		using pointer = element_t*;
		using const_pointer = const element_t*;
		using reference = element_t&;
		using const_reference = const element_t&;
		using size_type = size_t;
		using difference_type = ptrdiff_t;
		using propagate_on_container_move_assignment = std::true_type;
		using is_always_equal = std::false_type;

		template <typename morph_t>
		struct rebind { using other = iris_shared_object_allocator_t<morph_t, block_size>; };
		using allocator_t = iris_allocator_t<sizeof(element_t), block_size>;

		iris_shared_object_allocator_t(allocator_t& alloc) noexcept : allocator(&alloc) {}

		bool operator == (const iris_shared_object_allocator_t& rhs) const noexcept {
			return allocator == rhs.allocator;
		}

		bool operator != (const iris_shared_object_allocator_t& rhs) const noexcept {
			return allocator != rhs.allocator;
		}

		element_t* allocate(size_t n) {
			IRIS_ASSERT(n == 1);
			return reinterpret_cast<element_t*>(allocator->allocate_safe());
		}

		template <typename... args_t>
		void construct(element_t* p, args_t&&... args) {
			new (p) element_t(std::forward<args_t>(args)...);
		}

		void destroy(element_t* p) {
			p->~element_t();
		}

		void deallocate(element_t* p, size_t n) {
			IRIS_ASSERT(n == 1);
			allocator->deallocate_safe(p);
		}

		allocator_t* allocator;
	};

	template <typename element_t, size_t _block_size = default_block_size>
	struct iris_relaxed_shared_object_allocator_t {
		static constexpr size_t block_size = _block_size;
		using value_type = element_t;
		using pointer = element_t*;
		using const_pointer = const element_t*;
		using reference = element_t&;
		using const_reference = const element_t&;
		using size_type = size_t;
		using difference_type = ptrdiff_t;
		using propagate_on_container_move_assignment = std::true_type;
		using is_always_equal = std::false_type;

		template <typename morph_t>
		struct rebind { using other = iris_relaxed_shared_object_allocator_t<morph_t, block_size>; };
		using allocator_t = iris_allocator_t<sizeof(element_t), block_size>;

		iris_relaxed_shared_object_allocator_t(allocator_t& alloc) noexcept : allocator(&alloc) {}

		bool operator == (const iris_relaxed_shared_object_allocator_t& rhs) const noexcept {
			return allocator == rhs.allocator;
		}

		bool operator != (const iris_relaxed_shared_object_allocator_t& rhs) const noexcept {
			return allocator != rhs.allocator;
		}

		element_t* allocate(size_t n) {
			IRIS_ASSERT(n == 1);
			return reinterpret_cast<element_t*>(allocator->allocate_unsafe());
		}

		template <typename... args_t>
		void construct(element_t* p, args_t&&... args) {
			new (p) element_t(std::forward<args_t>(args)...);
		}

		void destroy(element_t* p) {
			p->~element_t();
		}

		void deallocate(element_t* p, size_t n) {
			IRIS_ASSERT(n == 1);
			allocator->deallocate_unsafe(p);
		}

		allocator_t* allocator;
	};

	template <typename element_t, size_t alloc_size = default_block_size, size_t page_size = default_page_size / default_block_size, template <typename...> class single_allocator_t = std::allocator>
	struct iris_block_allocator_t : single_allocator_t<element_t> {
		using value_type = element_t;
		using pointer = element_t*;
		using const_pointer = const element_t*;
		using reference = element_t&;
		using const_reference = const element_t&;
		using size_type = size_t;
		using difference_type = ptrdiff_t;
		using propagate_on_container_move_assignment = std::true_type;
		using is_always_equal = std::false_type;

		static constexpr size_t block_size = alloc_size;

		template <typename morph_t>
		struct rebind { using other = iris_block_allocator_t<morph_t, block_size, page_size, single_allocator_t>; };
		using allocator_t = iris_root_allocator_t<block_size, page_size>;

		iris_block_allocator_t() noexcept {}

		template <typename value_t>
		iris_block_allocator_t(const iris_block_allocator_t<value_t, alloc_size, page_size, single_allocator_t>& rhs) noexcept
			: single_allocator_t<element_t>(static_cast<const single_allocator_t<value_t>&>(rhs)) {}

		bool operator == (const iris_block_allocator_t& rhs) const noexcept {
			return static_cast<const single_allocator_t<element_t>&>(*this) == static_cast<const single_allocator_t<element_t>&>(rhs);
		}

		bool operator != (const iris_block_allocator_t& rhs) const noexcept {
			return !(*this == rhs);
		}

		element_t* allocate(size_t n) {
			if (n == block_size / sizeof(element_t)) {
				return reinterpret_cast<element_t*>(allocator_t::get().allocate());
			} else {
				return single_allocator_t<element_t>::allocate(n);
			}
		}

		template <typename... args_t>
		void construct(element_t* p, args_t&&... args) {
			new (p) element_t(std::forward<args_t>(args)...);
		}

		void destroy(element_t* p) {
			p->~element_t();
		}

		void deallocate(element_t* p, size_t n) {
			if (n == block_size / sizeof(element_t)) {
				allocator_t::get().deallocate(p);
			} else {
				single_allocator_t<element_t>::deallocate(p, n);
			}
		}
	};

	// iris_default_block_allocator is the most useful allocator
	// and we make it as the default parameter type for these containers
	template <typename element_t>
	using iris_default_block_allocator_t = iris_block_allocator_t<element_t>;

	template <typename element_t>
	using iris_default_object_allocator_t = iris_object_allocator_t<element_t>;

	template <typename element_t>
	using iris_default_relaxed_object_allocator_t = iris_relaxed_object_allocator_t<element_t>;

	template <typename element_t>
	using iris_default_shared_object_allocator_t = iris_shared_object_allocator_t<element_t>;

	template <typename element_t>
	using iris_default_relaxed_shared_object_allocator_t = iris_relaxed_shared_object_allocator_t<element_t>;

	template <typename element_t, template <typename...> class allocator_t>
	struct iris_extract_block_size {
		static constexpr size_t value = allocator_t<element_t>::block_size;
	};

	template <typename element_t>
	struct iris_extract_block_size<element_t, std::allocator> {
		static constexpr size_t value = default_block_size;
	};

	namespace impl {
		template <typename element_t>
		struct alignas(alignof(element_t)) element_slot_t {
			uint8_t data[sizeof(element_t)];
		};

		template <typename value_t, bool enable_atomic>
		struct atomic_or_plain_t {
			value_t value;
			explicit atomic_or_plain_t(value_t v = value_t()) noexcept : value(v) {}
			atomic_or_plain_t(const atomic_or_plain_t& rhs) noexcept : value(rhs.value) {}
			atomic_or_plain_t& operator = (const atomic_or_plain_t& rhs) noexcept { value = rhs.value; return *this; }
			value_t load_relaxed() const noexcept { return value; }
			value_t load_acquire() const noexcept { return value; }
			void store_relaxed(value_t v) noexcept { value = v; }
			void store_release(value_t v) noexcept { value = v; }
		};

		template <typename value_t>
		struct atomic_or_plain_t<value_t, true> {
			std::atomic<value_t> value;
			explicit atomic_or_plain_t(value_t v = value_t()) noexcept : value(v) {}
			atomic_or_plain_t(const atomic_or_plain_t& rhs) noexcept : value(rhs.value.load(std::memory_order_relaxed)) {}
			atomic_or_plain_t& operator = (const atomic_or_plain_t& rhs) noexcept { value.store(rhs.value.load(std::memory_order_relaxed), std::memory_order_relaxed); return *this; }
			value_t load_relaxed() const noexcept { return value.load(std::memory_order_relaxed); }
			value_t load_acquire() const noexcept { return value.load(std::memory_order_acquire); }
			void store_relaxed(value_t v) noexcept { value.store(v, std::memory_order_relaxed); }
			void store_release(value_t v) noexcept { value.store(v, std::memory_order_release); }
		};
	}

	// basic queue structure for tasks or stream-based data structures
#if defined(__cpp_lib_concepts)
	template <typename iterator_t>
	struct is_contiguous_iterator_t : std::integral_constant<bool, std::contiguous_iterator<iterator_t>> {};
#else
	template <typename iterator_t>
	struct is_contiguous_iterator_t : std::is_pointer<iterator_t> {};
#endif

	// spsc shadow counters, empty (EBO) when spsc optimize is off
	template <bool enable>
	struct iris_spsc_shadow_t {
		explicit iris_spsc_shadow_t(size_t) noexcept {}
		void shadow_init(size_t) noexcept {}
		size_t push_shadow() const noexcept { return 0; }
		size_t pop_shadow() const noexcept { return 0; }
		void set_push_shadow(size_t) const noexcept {}
		void set_pop_shadow(size_t) const noexcept {}
	};

	template <>
	struct iris_spsc_shadow_t<true> {
		alignas(IRIS_CACHE_LINE_SIZE) mutable size_t push_cached_pop; // producer-owned shadow of pop_count
		alignas(IRIS_CACHE_LINE_SIZE) mutable size_t pop_cached_push; // consumer-owned shadow of push_count

		explicit iris_spsc_shadow_t(size_t init) noexcept : push_cached_pop(init), pop_cached_push(init) {}
		void shadow_init(size_t init) noexcept { push_cached_pop = init; pop_cached_push = init; }
		size_t push_shadow() const noexcept { return push_cached_pop; }
		size_t pop_shadow() const noexcept { return pop_cached_push; }
		void set_push_shadow(size_t value) const noexcept { push_cached_pop = value; }
		void set_pop_shadow(size_t value) const noexcept { pop_cached_push = value; }
	};

	template <typename value_t, template <typename...> class allocator_t = iris_default_block_allocator_t, bool enable_memory_fence = true, template <typename...> class _allocator_t = allocator_t, bool enable_spsc_optimize = enable_memory_fence>
	struct iris_queue_t
		// spsc optimize requires the fence protocol, see the static assert below
		: private allocator_t<impl::element_slot_t<value_t>>, protected enable_in_out_fence_t<>, protected iris_spsc_shadow_t<enable_spsc_optimize> {
		using element_t = value_t;
		using storage_t = impl::element_slot_t<element_t>;
		using node_allocator_t = _allocator_t<storage_t>;
		static constexpr bool spsc_optimized = enable_spsc_optimize;

		static_assert(!enable_spsc_optimize || enable_memory_fence, "enable_spsc_optimize requires enable_memory_fence!");


		static constexpr size_t block_size = iris_extract_block_size<element_t, _allocator_t>::value;
		static_assert(block_size >= sizeof(element_t), "block_size is too small!");
		static constexpr size_t element_count = block_size / sizeof(element_t);
		static constexpr bool element_count_pow_two = (size_t(1) << iris_log2<element_count>::value) == element_count;
		static constexpr size_t counter_limit = element_count * (size_t(1) << (sizeof(size_t) * 8 - 1 - iris_log2<element_count>::value));
		static_assert((counter_limit & (size_t(1) << (sizeof(size_t) * 8 - 1))) != 0, "not max limit!");

		explicit iris_queue_t(const node_allocator_t& alloc, size_t init_count = 0) : node_allocator_t(alloc), iris_spsc_shadow_t<enable_memory_fence && enable_spsc_optimize>(init_count), push_count(init_count), pop_count(init_count), ring_buffer(node_allocator_t::allocate(element_count)) {}

		explicit iris_queue_t(size_t init_count = 0) : iris_spsc_shadow_t<enable_memory_fence && enable_spsc_optimize>(init_count), push_count(init_count), pop_count(init_count), ring_buffer(node_allocator_t::allocate(element_count)) {}

		iris_queue_t(const iris_queue_t& rhs) = delete;
		iris_queue_t(iris_queue_t&& rhs) noexcept : node_allocator_t(std::move(static_cast<node_allocator_t&>(rhs))), iris_spsc_shadow_t<enable_memory_fence && enable_spsc_optimize>(rhs), push_count(rhs.push_count.load_relaxed()), pop_count(rhs.pop_count.load_relaxed()), ring_buffer(rhs.ring_buffer) {
			rhs.ring_buffer = nullptr;
		}

		iris_queue_t& operator = (const iris_queue_t& rhs) = delete;
		iris_queue_t& operator = (iris_queue_t&& rhs) noexcept {
			if (this != &rhs) {
				if (ring_buffer != nullptr) {
					for_each([](element_t& e) noexcept { e.~element_t(); });
					node_allocator_t::deallocate(ring_buffer, element_count);
					ring_buffer = nullptr;
				}

				static_cast<node_allocator_t&>(*this) = std::move(static_cast<node_allocator_t&>(rhs));
				ring_buffer = rhs.ring_buffer;
				rhs.ring_buffer = nullptr;
				const size_t w = rhs.push_count.load_relaxed();
				const size_t r = rhs.pop_count.load_relaxed();
				push_count.store_relaxed(w);
				pop_count.store_relaxed(r);
				rhs.push_count.store_relaxed(0);
				rhs.pop_count.store_relaxed(0);
				// push_shadow caches pop_count; pop_shadow caches push_count
				this->set_push_shadow(r);
				this->set_pop_shadow(w);
				rhs.shadow_init(0);
			}

			return *this;
		}

		~iris_queue_t() noexcept {
			if (ring_buffer != nullptr) {
				for_each([](element_t& e) noexcept { e.~element_t(); });
				node_allocator_t::deallocate(ring_buffer, element_count);
			}
		}

		const void* get_base_address() const noexcept {
			return ring_buffer;
		}

		template <typename input_element_t>
		element_t* push(input_element_t&& t) {
			auto in_guard = in_fence();

			const size_t w = push_count.load_relaxed();
			if (maybe_full_at(w)) {
				// shadow says "might be full": refresh it once with acquire, then exact check.
				const size_t r = pop_count.load_acquire();
				this->set_push_shadow(r);

				if (step_counter(r, static_cast<ptrdiff_t>(element_count)) == w) {
					return nullptr; // this queue is full, push failed
				}
			}

			element_t* result = new (&ring_buffer[w % element_count]) element_t(std::forward<input_element_t>(t));
			push_count.store_release(step_counter(w, 1));
			return result;
		}

		element_t& top() noexcept {
			auto guard = out_fence();
			IRIS_ASSERT(!empty()); // must checked before calling me (memory fence acquire implicited)
			return *reinterpret_cast<element_t*>(&ring_buffer[pop_count.load_relaxed() % element_count]);
		}

		const element_t& top() const noexcept {
			auto guard = out_fence();
			IRIS_ASSERT(!empty()); // must checked before calling me (memory fence acquire implicited)
			return *reinterpret_cast<const element_t*>(&ring_buffer[pop_count.load_relaxed() % element_count]);
		}

		element_t& get(size_t index) noexcept {
			auto guard = out_fence();
			IRIS_ASSERT(!empty()); // must checked before calling me (memory fence acquire implicited)
			IRIS_ASSERT(diff_counter(index, begin_index()) >= 0 && diff_counter(end_index(), index) > 0);
			return *reinterpret_cast<element_t*>(&ring_buffer[index % element_count]);
		}

		const element_t& get(size_t index) const noexcept {
			auto guard = out_fence();
			IRIS_ASSERT(!empty()); // must checked before calling me (memory fence acquire implicited)
			IRIS_ASSERT(diff_counter(index, begin_index()) >= 0 && diff_counter(end_index(), index) > 0);
			return *reinterpret_cast<const element_t*>(&ring_buffer[index % element_count]);
		}

		template <typename iterator_t>
		iterator_t push(iterator_t from, iterator_t to) {
			auto guard = in_fence();
			const size_t w = push_count.load_relaxed();
			const size_t r = pop_count.load_acquire();
			this->set_push_shadow(r);
			if (step_counter(r, static_cast<ptrdiff_t>(element_count)) == w) {
				return from;
			}

			size_t written = 0;
			struct publish_guard_t {
				iris_queue_t& self;
				size_t w;
				size_t& written;
				~publish_guard_t() noexcept {
					if (written != 0) {
						self.push_count.store_release(step_counter(w, static_cast<ptrdiff_t>(written)));
					}
				}
			} publish_guard{ *this, w, written };

			size_t windex = w % element_count;
			const size_t rindex = r % element_count;

			if (rindex <= windex) {
				while (from != to && windex < element_count) {
					new (&ring_buffer[windex]) element_t(*from);
					++written;
					++windex;
					++from;
				}

				windex = 0;
			}

			while (from != to && windex < rindex) {
				new (&ring_buffer[windex]) element_t(*from);
				++written;
				++windex;
				++from;
			}

			return from;
		}

		static constexpr size_t stream_min_bytes = 512;

		template <typename iterator_t>
		iterator_t stream_fill_fallback(iterator_t from, size_t wbegin, size_t n, size_t& written) {
			size_t i = wbegin;
			const size_t wend_clamped = i + n;
			while (i < wend_clamped) {
				new (&ring_buffer[i]) element_t(*from);
				++written;
				++i;
				++from;
			}
			return from;
		}

#if IRIS_NT_STREAM
		template <typename iterator_t>
		iterator_t stream_fill_dispatch(iterator_t from, size_t wbegin, size_t n, bool& streamed, size_t& written, std::true_type) {
			const size_t bytes = n * sizeof(element_t);
			if (bytes >= stream_min_bytes) {
				uint8_t* dst = reinterpret_cast<uint8_t*>(&ring_buffer[wbegin]);
				const uint8_t* src = reinterpret_cast<const uint8_t*>(&*from);
				size_t done = 0;
				const size_t head = std::min<size_t>((sizeof(__m128i) - (reinterpret_cast<uintptr_t>(dst) & (sizeof(__m128i) - 1))) & (sizeof(__m128i) - 1), bytes);
				if (head != 0) {
					std::memcpy(dst, src, head);
					done = head;
				}

				const size_t vecn = (bytes - done) & ~(sizeof(__m128i) - 1);
				for (size_t off = 0; off < vecn; off += sizeof(__m128i)) {
					IRIS_NT_STORE_128(dst + done + off, src + done + off);
				}
				done += vecn;

				if (done < bytes) {
					std::memcpy(dst + done, src + done, bytes - done);
				}

				streamed = true;
				std::advance(from, static_cast<ptrdiff_t>(n));
				written += n;
				return from;
			}

			return stream_fill_fallback(from, wbegin, n, written);
		}
#endif

		template <typename iterator_t>
		iterator_t stream_fill_dispatch(iterator_t from, size_t wbegin, size_t n, bool&, size_t& written, std::false_type) {
			return stream_fill_fallback(from, wbegin, n, written);
		}

		// copy slots [wbegin, wend) from `from` (bounded by `to`), large runs go
		// through NT stores; returns the iterator after the last element.
		template <typename iterator_t>
		iterator_t stream_fill(iterator_t from, iterator_t to, size_t wbegin, size_t wend, bool& streamed, size_t& written) {
			const size_t n = std::min(static_cast<size_t>(std::distance(from, to)), wend - wbegin);
#if IRIS_NT_STREAM
			using iter_value_t = typename std::remove_cv<typename std::iterator_traits<iterator_t>::value_type>::type;
			using can_stream_t = std::integral_constant<bool,
				spsc_optimized &&
				std::is_trivially_copyable<element_t>::value &&
				is_contiguous_iterator_t<iterator_t>::value &&
				std::is_same<iter_value_t, typename std::remove_cv<element_t>::type>::value>;
			return stream_fill_dispatch(from, wbegin, n, streamed, written, can_stream_t());
#else
			(void)streamed;
			return stream_fill_fallback(from, wbegin, n, written);
#endif
		}

		// spsc streaming bulk push, the caller promises never to read these
		// elements back on the producer side: large trivially-copyable runs go
		// through NT stores. falls back to push(from, to) otherwise.
		template <typename iterator_t>
		iterator_t push_stream(iterator_t from, iterator_t to) {
			auto guard = in_fence();
			const size_t w = push_count.load_relaxed();
			const size_t r = pop_count.load_acquire();
			this->set_push_shadow(r);
			if (step_counter(r, static_cast<ptrdiff_t>(element_count)) == w) {
				return from;
			}

			size_t written = 0;
			bool streamed = false;
			struct publish_guard_t {
				iris_queue_t& self;
				size_t w;
				size_t& written;
				bool& streamed;
				~publish_guard_t() noexcept {
					if (written != 0) {
						// non-temporal stores are weakly ordered: make them globally visible
						// before publishing the counter, regardless of enable_memory_fence.
#if IRIS_NT_STREAM
						if (streamed) {
							IRIS_SFENCE();
						}
#else
						IRIS_ASSERT(!streamed);
#endif
						self.push_count.store_release(step_counter(w, static_cast<ptrdiff_t>(written)));
					}
				}
			} publish_guard{ *this, w, written, streamed };

			size_t windex = w % element_count;
			const size_t rindex = r % element_count;

			if (rindex <= windex) {
				from = stream_fill(from, to, windex, element_count, streamed, written);
				windex = 0;
			}

			if (from != to && windex < rindex) {
				from = stream_fill(from, to, windex, rindex, streamed, written);
			}

			return from;
		}

		template <typename iterator_t>
		iterator_t copy(iterator_t from, iterator_t to, size_t offset) {
			auto guard = in_fence();
			const size_t w = push_count.load_relaxed();
			const size_t r = pop_count.load_acquire();
			IRIS_ASSERT(diff_counter(offset, r) >= 0 && diff_counter(w, offset) > 0);
			(void)r;

			size_t windex = offset % element_count;
			const size_t rindex = w % element_count;

			if (rindex <= windex) {
				while (from != to && windex < element_count) {
					*reinterpret_cast<element_t*>(&ring_buffer[windex++]) = *from++;
				}

				windex = 0;
			}

			while (from != to && windex < rindex) {
				*reinterpret_cast<element_t*>(&ring_buffer[windex++]) = *from++;
			}

			if /* constexpr */ (enable_memory_fence) {
				std::atomic_thread_fence(std::memory_order_release);
			}

			return from;
		}

		template <typename iterator_t>
		iterator_t move(iterator_t from, iterator_t to, size_t offset) {
			auto guard = in_fence();
			const size_t w = push_count.load_relaxed();
			const size_t r = pop_count.load_acquire();
			IRIS_ASSERT(diff_counter(offset, r) >= 0 && diff_counter(w, offset) > 0);
			(void)r;

			size_t windex = offset % element_count;
			const size_t rindex = w % element_count;

			if (rindex <= windex) {
				while (from != to && windex < element_count) {
					*reinterpret_cast<element_t*>(&ring_buffer[windex++]) = std::move(*from++);
				}

				windex = 0;
			}

			while (from != to && windex < rindex) {
				*reinterpret_cast<element_t*>(&ring_buffer[windex++]) = std::move(*from++);
			}

			if /* constexpr */ (enable_memory_fence) {
				std::atomic_thread_fence(std::memory_order_release);
			}

			return from;
		}

		template <typename iterator_t>
		iterator_t pop(iterator_t from, iterator_t to) {
			auto guard = out_fence();
			const size_t r = pop_count.load_relaxed();
			const size_t w = push_count.load_acquire();
			this->set_pop_shadow(w);
			if (r == w) {
				return from;
			}

			size_t popped = 0;
			struct publish_guard_t {
				iris_queue_t& self;
				size_t r;
				size_t& popped;
				~publish_guard_t() noexcept {
					if (popped != 0) {
						self.pop_count.store_release(step_counter(r, static_cast<ptrdiff_t>(popped)));
					}
				}
			} publish_guard{ *this, r, popped };

			const size_t windex = w % element_count;
			size_t rindex = r % element_count;

			if (windex <= rindex) {
				while (from != to && rindex < element_count) {
					element_t& element = *reinterpret_cast<element_t*>(&ring_buffer[rindex]);
					*from = std::move(element);
					element.~element_t();
					++popped;
					++rindex;
					++from;
				}

				rindex = 0;
			}

			while (from != to && rindex < windex) {
				element_t& element = *reinterpret_cast<element_t*>(&ring_buffer[rindex]);
				*from = std::move(element);
				element.~element_t();
				++popped;
				++rindex;
				++from;
			}

			return from;
		}

		void pop() noexcept {
			auto guard = out_fence();

			IRIS_ASSERT(!empty());  // must checked before calling me (memory fence acquire implicited)
			const size_t r = pop_count.load_relaxed();
			reinterpret_cast<element_t*>(&ring_buffer[r % element_count])->~element_t();
			pop_count.store_release(step_counter(r, 1));
		}

		// Non-concurrent rollback helper (caller must hold exclusive access, e.g. write_fence).
		// Destroys the most recently pushed back element instead of the FIFO front.
		void pop_back() noexcept {
			auto guard = in_fence();
			IRIS_ASSERT(!empty());
			const size_t w = step_counter(push_count.load_relaxed(), -1);
			reinterpret_cast<element_t*>(&ring_buffer[w % element_count])->~element_t();
			push_count.store_release(w);
		}

		size_t pop(size_t n) noexcept {
			auto guard = out_fence();

			const size_t r = pop_count.load_relaxed();
			const size_t w = push_count.load_acquire();
			this->set_pop_shadow(w);
			const size_t avail = iris_verify_cast<size_t>(diff_counter(w, r));
			const size_t m = std::min(n, avail);
			size_t rindex = r % element_count;
			size_t k = m;
			while (rindex < element_count && k != 0) {
				reinterpret_cast<element_t*>(&ring_buffer[rindex++])->~element_t();
				k--;
			}

			if (k != 0) {
				rindex = 0;
				do {
					reinterpret_cast<element_t*>(&ring_buffer[rindex++])->~element_t();
				} while (--k != 0);
			}

			pop_count.store_release(step_counter(r, static_cast<ptrdiff_t>(m)));
			return n - m;
		}

		bool full() const noexcept {
			return step_counter(pop_count.load_acquire(), static_cast<ptrdiff_t>(element_count)) == push_count.load_relaxed();
		}

		// optimistic checks with the shadow counters (see iris_spsc_shadow_t):
		// the shadow only lags behind the actual value, so a negative answer
		// is always exact, otherwise refresh it once and do the exact check
		bool maybe_full_at(size_t w) const noexcept {
			return !spsc_optimized || diff_counter(w, this->push_shadow()) >= static_cast<ptrdiff_t>(element_count);
		}

		bool maybe_empty_at(size_t r) const noexcept {
			return !spsc_optimized || diff_counter(this->pop_shadow(), r) <= 0;
		}

		bool maybe_full() const noexcept {
			return maybe_full_at(push_count.load_relaxed());
		}

		bool maybe_empty() const noexcept {
			return maybe_empty_at(pop_count.load_relaxed());
		}

		void refresh_pop_cached() noexcept {
			this->set_push_shadow(pop_count.load_acquire());
		}

		void refresh_push_cached() const noexcept {
			this->set_pop_shadow(push_count.load_acquire());
		}

		// consumer-side check: with spsc optimize on, empty() refreshes the
		// consumer-owned pop_cached_push shadow (see iris_spsc_shadow_t), so it
		// must not be called concurrently from the producer side.
		bool empty() const noexcept {
			const size_t r = pop_count.load_relaxed();
			if (maybe_empty_at(r)) {
				const size_t w = push_count.load_acquire();
				this->set_pop_shadow(w);
				return r == w;
			}

			// shadow still ahead of pop_count: definitely not empty, and those
			// elements were already acquired when the shadow was set.
			return false;
		}

		size_t size() const noexcept {
			ptrdiff_t diff = diff_counter(push_count.load_acquire(), pop_count.load_acquire());
			IRIS_ASSERT(diff >= 0);
			return iris_verify_cast<size_t>(diff);
		}

		size_t offset() const noexcept {
			return pop_count.load_relaxed();
		}

		// returns remaining possible available size with specified alignment
		size_t pack_size(size_t alignment) const noexcept {
			IRIS_ASSERT(alignment != 0 && (alignment & (alignment - 1)) == 0);
			IRIS_ASSERT(element_count >= alignment);
			const size_t w = push_count.load_relaxed();
			const size_t r = pop_count.load_acquire();
			const size_t wmod = w % element_count;
			const size_t pad = (alignment - (wmod & (alignment - 1))) & (alignment - 1);
			const size_t used = iris_verify_cast<size_t>(diff_counter(w, r));
			const size_t avail = std::min(element_count - used, element_count - wmod);
			return avail > pad ? avail - pad : 0;
		}

		template <typename operation_t>
		typename std::enable_if<std::is_constructible<std::function<void(element_t*, size_t)>, operation_t>::value>::type for_each(operation_t&& op) {
			auto guard = out_fence();

			const size_t r = pop_count.load_relaxed();
			const size_t w = push_count.load_acquire();
			this->set_pop_shadow(w);
			if (r == w)
				return;

			const size_t windex = w % element_count;
			size_t rindex = r % element_count;

			if (rindex >= windex) {
				size_t n = element_count - rindex;
				if (n != 0) {
					op(reinterpret_cast<element_t*>(ring_buffer) + rindex, n);
				}

				rindex = 0;
			}

			if (rindex < windex) {
				op(reinterpret_cast<element_t*>(ring_buffer) + rindex, windex - rindex);
			}
		}

		template <typename operation_t>
		typename std::enable_if<std::is_constructible<std::function<void(element_t&)>, operation_t>::value>::type for_each(operation_t&& op) {
			auto guard = out_fence();

			const size_t r = pop_count.load_relaxed();
			const size_t w = push_count.load_acquire();
			this->set_pop_shadow(w);
			if (r == w)
				return;

			const size_t windex = w % element_count;
			size_t rindex = r % element_count;

			if (rindex >= windex) {
				while (rindex < element_count) {
					op(*reinterpret_cast<element_t*>(&ring_buffer[rindex++]));
				}

				rindex = 0;
			}

			while (rindex < windex) {
				op(*reinterpret_cast<element_t*>(&ring_buffer[rindex++]));
			}
		}

		template <typename operation_t>
		typename std::enable_if<std::is_constructible<std::function<void(const element_t*, size_t)>, operation_t>::value>::type for_each(operation_t&& op) const {
			auto guard = out_fence();

			const size_t r = pop_count.load_relaxed();
			const size_t w = push_count.load_acquire();
			this->set_pop_shadow(w);
			if (r == w)
				return;

			const size_t windex = w % element_count;
			size_t rindex = r % element_count;

			if (rindex >= windex) {
				size_t n = element_count - rindex;
				if (n != 0) {
					op(reinterpret_cast<const element_t*>(ring_buffer) + rindex, n);
				}

				rindex = 0;
			}

			if (rindex < windex) {
				op(reinterpret_cast<const element_t*>(ring_buffer) + rindex, windex - rindex);
			}
		}

		template <typename operation_t>
		typename std::enable_if<std::is_constructible<std::function<void(const element_t&)>, operation_t>::value>::type for_each(operation_t&& op) const {
			auto guard = out_fence();

			const size_t r = pop_count.load_relaxed();
			const size_t w = push_count.load_acquire();
			this->set_pop_shadow(w);
			if (r == w)
				return;

			const size_t windex = w % element_count;
			size_t rindex = r % element_count;

			if (rindex >= windex) {
				while (rindex < element_count) {
					op(*reinterpret_cast<const element_t*>(&ring_buffer[rindex++]));
				}

				rindex = 0;
			}

			while (rindex < windex) {
				op(*reinterpret_cast<const element_t*>(&ring_buffer[rindex++]));
			}
		}

		element_t* allocate(size_t count, size_t alignment) {
			auto guard = in_fence();

			IRIS_ASSERT(alignment != 0 && (alignment & (alignment - 1)) == 0);
			IRIS_ASSERT(count <= element_count);
			const size_t w = push_count.load_relaxed();
			const size_t r = pop_count.load_acquire();
			this->set_push_shadow(r);
			const size_t push_index = w % element_count;
			const size_t pad = (alignment - (push_index & (alignment - 1))) & (alignment - 1);
			const size_t total = pad + count;
			const size_t used = iris_verify_cast<size_t>(diff_counter(w, r));
			if (total > element_count - used) return nullptr;

			const size_t next_index = push_index + total;
			if (next_index > element_count) return nullptr; // non-continuous!

			const size_t ret_index = push_index + pad;
			size_t constructed = push_index;
			struct rollback_guard_t {
				storage_t* ring;
				size_t begin;
				size_t& end;
				bool committed;
				~rollback_guard_t() noexcept {
					if (!committed) {
						for (size_t j = begin; j != end; j++) {
							reinterpret_cast<element_t*>(&ring[j])->~element_t();
						}
					}
				}
			} rollback_guard{ ring_buffer, push_index, constructed, false };

			for (size_t i = push_index; i != next_index; i++) {
				new (&ring_buffer[i]) element_t();
				constructed = i + 1;
			}

			rollback_guard.committed = true;
			push_count.store_release(step_counter(w, static_cast<ptrdiff_t>(total)));
			return reinterpret_cast<element_t*>(ring_buffer + ret_index);
		}

		void deallocate(size_t count, size_t alignment) noexcept {
			auto guard = out_fence();
			IRIS_ASSERT(alignment != 0 && (alignment & (alignment - 1)) == 0);
			IRIS_ASSERT(count <= element_count);

			const size_t r = pop_count.load_relaxed();
			const size_t pop_index = r % element_count;
			const size_t pad = (alignment - (pop_index & (alignment - 1))) & (alignment - 1);
			const size_t total = pad + count;
			IRIS_ASSERT(total <= size());

			const size_t next_index = pop_index + total;
			IRIS_ASSERT(next_index <= element_count);

			for (size_t i = pop_index; i != next_index; i++) {
				reinterpret_cast<element_t*>(&ring_buffer[i])->~element_t();
			}

			pop_count.store_release(step_counter(r, static_cast<ptrdiff_t>(total)));
		}

		void reset(size_t init_count) noexcept {
			auto in_guard = in_fence();

			if (ring_buffer != nullptr) {
				for_each([](element_t& e) { e.~element_t(); });
			}

			auto out_guard = out_fence();

			// shadows must follow the counters: they are only sound as stale
			// observations from BEHIND the actual value (counters move forward),
			// and a reset moves them backward.
			this->shadow_init(init_count);

			push_count.store_release(init_count);
			pop_count.store_release(init_count);
		}

		struct iterator {
			using difference_type = ptrdiff_t;
			using value_type = element_t;
			using reference = element_t&;
			using pointer = element_t*;
			using iterator_category = std::forward_iterator_tag;

			iterator(iris_queue_t* q, size_t i) noexcept : queue(q), index(i) {}

			iterator& operator ++ () noexcept {
				index = step_counter(index, 1);
				return *this;
			}

			iterator operator ++ (int) noexcept {
				iterator prev = *this;
				index = step_counter(index, 1);
				return prev;
			}

			iterator& operator += (ptrdiff_t count) noexcept {
				index = step_counter(index, count);
				return *this;
			}

			iterator operator + (ptrdiff_t count) const noexcept {
				return iterator(queue, step_counter(index, count));
			}

			ptrdiff_t operator - (const iterator& it) const noexcept {
				return diff_counter(index, it.index);
			}

			bool operator == (const iterator& rhs) const noexcept {
				return index == rhs.index;
			}

			bool operator != (const iterator& rhs) const noexcept {
				return index != rhs.index;
			}

			element_t* operator -> () const noexcept {
				return reinterpret_cast<element_t*>(&queue->ring_buffer[index % element_count]);
			}

			element_t& operator * () const noexcept {
				return *reinterpret_cast<element_t*>(&queue->ring_buffer[index % element_count]);
			}

			friend struct const_iterator;

		private:
			size_t index;
			iris_queue_t* queue;
		};

		friend struct iterator;

		struct const_iterator {
			using difference_type = ptrdiff_t;
			using value_type = element_t;
			using reference = const element_t&;
			using pointer = const element_t*;
			using iterator_category = std::forward_iterator_tag;

			const_iterator(const iris_queue_t* q, size_t i) noexcept : queue(q), index(i) {}
			const_iterator(const iterator& rhs) noexcept : queue(rhs.queue), index(rhs.index) {}

			const_iterator& operator ++ () noexcept {
				index = step_counter(index, 1);
				return *this;
			}

			const_iterator operator ++ (int) noexcept {
				const_iterator prev = *this;
				index = step_counter(index, 1);
				return prev;
			}

			const_iterator& operator += (ptrdiff_t count) noexcept {
				index = step_counter(index, count);
				return *this;
			}

			const_iterator operator + (ptrdiff_t count) const noexcept {
				return const_iterator(queue, step_counter(index, count));
			}

			ptrdiff_t operator - (const const_iterator& it) const noexcept {
				return diff_counter(index, it.index);
			}

			bool operator == (const const_iterator& rhs) const noexcept {
				return index == rhs.index;
			}

			bool operator != (const const_iterator& rhs) const noexcept {
				return index != rhs.index;
			}

			const element_t* operator -> () const noexcept {
				return reinterpret_cast<const element_t*>(&queue->ring_buffer[index % element_count]);
			}

			const element_t& operator * () const noexcept {
				return *reinterpret_cast<const element_t*>(&queue->ring_buffer[index % element_count]);
			}

		private:
			size_t index;
			const iris_queue_t* queue;
		};

		friend struct const_iterator;

		iterator begin() noexcept {
			return iterator(this, pop_count.load_relaxed());
		}

		iterator end() noexcept {
			return iterator(this, push_count.load_acquire());
		}

		const_iterator begin() const noexcept {
			return const_iterator(this, pop_count.load_relaxed());
		}

		const_iterator end() const noexcept {
			return const_iterator(this, push_count.load_acquire());
		}

		size_t begin_index() const noexcept {
			return pop_count.load_relaxed();
		}

		size_t end_index() const noexcept {
			return push_count.load_acquire();
		}

		size_t get_index(const element_t& e) const noexcept {
			auto guard = out_fence();
			const uintptr_t addr = reinterpret_cast<uintptr_t>(&e);
			const uintptr_t base = reinterpret_cast<uintptr_t>(ring_buffer);
			if (addr < base || addr >= base + element_count * sizeof(storage_t)) {
				return ~static_cast<size_t>(0); // not belong to me
			}

			const size_t slot = static_cast<size_t>((addr - base) / sizeof(storage_t));
			const size_t r = pop_count.load_relaxed();
			const size_t rmod = r % element_count;
			const size_t delta = slot >= rmod ? (slot - rmod) : (slot + element_count - rmod);
			return step_counter(r, static_cast<ptrdiff_t>(delta));
		}

		// why step_counter and diff_count except simple mod ?
		// if element_count_pow_two is false (e.g. max element count = 3), the overflow of integer index (2^n) is not compatible with mod operation
		static size_t step_counter(size_t count, ptrdiff_t delta) noexcept {
			if (element_count_pow_two) {
				return count + static_cast<size_t>(delta);
			} else if (delta >= 0) {
				size_t result = count + static_cast<size_t>(delta);
				return result >= counter_limit ? result - counter_limit : result;
			} else {
				size_t d = static_cast<size_t>(-delta);
				return count >= d ? count - d : count + counter_limit - d;
			}
		}

		static ptrdiff_t diff_counter(size_t lhs, size_t rhs) noexcept {
			if (element_count_pow_two) {
				return static_cast<ptrdiff_t>(lhs - rhs);
			} else {
				size_t diff = lhs >= rhs ? (lhs - rhs) : (lhs + counter_limit - rhs);
				return diff >= counter_limit / 2 ? -static_cast<ptrdiff_t>(counter_limit - diff) : static_cast<ptrdiff_t>(diff);
			}
		}

	protected:
		// spsc cache-line split: counters on separate lines so each end touches
		// its own line, read-only ring_buffer pointer gets one more line
		alignas(spsc_optimized ? IRIS_CACHE_LINE_SIZE : alignof(size_t)) impl::atomic_or_plain_t<size_t, enable_memory_fence> push_count; // write count (producer side)
		alignas(spsc_optimized ? IRIS_CACHE_LINE_SIZE : alignof(size_t)) impl::atomic_or_plain_t<size_t, enable_memory_fence> pop_count; // read count (consumer side)
		alignas(spsc_optimized ? IRIS_CACHE_LINE_SIZE : alignof(storage_t*)) storage_t* ring_buffer;
	};

	namespace impl {
		template <typename element_t, template <typename...> class allocator_t, bool enable_memory_fence, bool enable_spsc_optimize = enable_memory_fence>
		using sub_queue_t = iris_queue_t<element_t, allocator_t, enable_memory_fence, allocator_t, enable_spsc_optimize>;

		template <typename element_t, template <typename...> class allocator_t, bool enable_memory_fence, template <typename...> class debug_allocator_t = allocator_t, bool enable_spsc_optimize = enable_memory_fence>
		struct node_t : sub_queue_t<element_t, debug_allocator_t, enable_memory_fence, enable_spsc_optimize> {
			template <typename alloc_rebind_t>
			explicit node_t(const alloc_rebind_t& allocator, size_t init_count) : sub_queue_t<element_t, debug_allocator_t, enable_memory_fence, enable_spsc_optimize>(allocator, init_count), next(nullptr) {}
			atomic_or_plain_t<node_t*, enable_memory_fence> next; // chain next queue
		};
	}

	// chain kfifos to make variant capacity.
	template <typename value_t, template <typename...> class queue_allocator_t = iris_default_block_allocator_t, bool enable_memory_fence = true, typename listener_t = void, template <typename...> class debug_allocator_t = queue_allocator_t, bool enable_spsc_optimize = enable_memory_fence>
	struct iris_queue_list_t : protected debug_allocator_t<impl::node_t<value_t, queue_allocator_t, enable_memory_fence, debug_allocator_t, enable_spsc_optimize>>, protected enable_in_out_fence_t<> {
		using element_t = value_t;
		using value_type = value_t; // ducktype surface alias for container contracts
		using node_t = impl::node_t<element_t, queue_allocator_t, enable_memory_fence, debug_allocator_t, enable_spsc_optimize>;
		using node_allocator_t = debug_allocator_t<node_t>;

		static constexpr size_t block_size = iris_extract_block_size<element_t, debug_allocator_t>::value;
		static constexpr size_t element_count = block_size / sizeof(element_t);

		// do not copy this structure, only to move
		iris_queue_list_t(const iris_queue_list_t& rhs) = delete;
		iris_queue_list_t& operator = (const iris_queue_list_t& rhs) = delete;

		struct alloc_node_guard_t {
			iris_queue_list_t& self;
			node_t* node;
			bool constructed;

			alloc_node_guard_t(iris_queue_list_t& s, node_t* p) noexcept : self(s), node(p), constructed(false) {}
			~alloc_node_guard_t() noexcept {
				if (node != nullptr) {
					if (constructed) {
						node->~node_t();
					}
					self.node_allocator_t::deallocate(node, 1);
				}
			}

			void release() noexcept {
				node = nullptr;
			}
		};

		explicit iris_queue_list_t(const node_allocator_t& allocator) : node_allocator_t(allocator), push_head(nullptr), pop_head(nullptr) {
			node_t* p = node_allocator_t::allocate(1);
			alloc_node_guard_t alloc_guard(*this, p);
			new (p) node_t(static_cast<node_allocator_t&>(*this), 0);
			alloc_guard.release();
			push_head.store_relaxed(p);
			pop_head.store_relaxed(p);
			iterator_counter = element_count;
		}

		iris_queue_list_t() : push_head(nullptr), pop_head(nullptr) {
			node_t* p = node_allocator_t::allocate(1);
			alloc_node_guard_t alloc_guard(*this, p);
			new (p) node_t(static_cast<node_allocator_t&>(*this), 0);
			alloc_guard.release();
			push_head.store_relaxed(p);
			pop_head.store_relaxed(p);
			iterator_counter = element_count;
		}

		iris_queue_list_t(iris_queue_list_t&& rhs) noexcept : node_allocator_t(std::move(static_cast<node_allocator_t&>(rhs))), push_head(rhs.push_head.load_relaxed()), pop_head(rhs.pop_head.load_relaxed()), iterator_counter(rhs.iterator_counter) {
			rhs.push_head.store_relaxed(nullptr);
			rhs.pop_head.store_relaxed(nullptr);
		}

		iris_queue_list_t& operator = (iris_queue_list_t&& rhs) noexcept {
			if (this != &rhs) {
				IRIS_ASSERT(static_cast<node_allocator_t&>(*this) == static_cast<node_allocator_t&>(rhs));
				// just swap pointers.
				node_t* ph = push_head.load_relaxed();
				push_head.store_relaxed(rhs.push_head.load_relaxed());
				rhs.push_head.store_relaxed(ph);

				node_t* poh = pop_head.load_relaxed();
				pop_head.store_relaxed(rhs.pop_head.load_relaxed());
				rhs.pop_head.store_relaxed(poh);

				std::swap(iterator_counter, rhs.iterator_counter);
			}

			return *this;
		}

		~iris_queue_list_t() noexcept {
			node_t* q = pop_head.load_relaxed();
			if (q != nullptr) {
				while (q != nullptr) {
					node_t* p = q;
					q = q->next.load_relaxed();

					p->~node_t();
					node_allocator_t::deallocate(p, 1);
				}
			}
		}
	
		// Chain a new node_t at the head and return it (empty, ready for pushes).
		node_t* chain_node() {
			node_t* head = push_head.load_relaxed();
			const size_t begin = head->end_index();
			node_t* existing = head->next.load_relaxed();
			if (existing != nullptr) {
				existing->reset(begin);
				invoke_node_insert<listener_t>(existing);
				iterator_counter = node_t::step_counter(begin, element_count);
				push_head.store_release(existing);
				return existing;
			}

			node_t* p = node_allocator_t::allocate(1);
			alloc_node_guard_t alloc_guard(*this, p);
			new (p) node_t(static_cast<node_allocator_t&>(*this), begin);
			alloc_guard.constructed = true;
			invoke_node_insert<listener_t>(p);
			alloc_guard.release();

			iterator_counter = node_t::step_counter(begin, element_count);

			// chain new node_t at head.
			head->next.store_release(p);
			push_head.store_release(p);
			return p;
		}

		// Exception-safe chain + initial fill: fill and register the next node BEFORE
		// publishing head->next / push_head, so any throw in allocation, element
		// construction, or listener registration rolls back cleanly without leaking or
		// publishing an empty push_head or desyncing quick_list indices.
		template <typename fill_t>
		auto chain_and_fill(fill_t&& fill) -> decltype(fill(std::declval<node_t*>())) {
			node_t* head = push_head.load_relaxed();
			const size_t begin = head->end_index();
			node_t* existing = head->next.load_relaxed();
			if (existing != nullptr) {
				existing->reset(begin);
				struct existing_guard_t {
					node_t* node;
					size_t begin;
					~existing_guard_t() noexcept {
						if (node != nullptr) {
							node->reset(begin);
						}
					}
				} existing_guard{ existing, begin };

				auto result = fill(existing);
				invoke_node_insert<listener_t>(existing);
				existing_guard.node = nullptr;

				iterator_counter = node_t::step_counter(begin, element_count);
				push_head.store_release(existing);
				return result;
			}

			node_t* p = node_allocator_t::allocate(1);
			alloc_node_guard_t alloc_guard(*this, p);
			new (p) node_t(static_cast<node_allocator_t&>(*this), begin);
			alloc_guard.constructed = true;

			auto result = fill(p);
			invoke_node_insert<listener_t>(p);
			alloc_guard.release();

			iterator_counter = node_t::step_counter(begin, element_count);

			// chain new node_t at head.
			head->next.store_release(p);
			push_head.store_release(p);
			return result;
		}

		template <typename input_element_t>
		element_t* push(input_element_t&& t) {
			auto guard = in_fence();

			// push into the current node; on full, chain a new node and retry there.
			// (the node's push performs the optimistic SPSC check internally, so the
			// exact cross-line full() read only happens once per capacity window.)
			element_t* w = push_head.load_relaxed()->push(std::forward<input_element_t>(t));
			if (w == nullptr) {
				w = chain_and_fill([&t](node_t* n) {
					return n->push(std::forward<input_element_t>(t));
				});
			}

			return w;
		}

		template <typename iterator_t>
		iterator_t push(iterator_t from, iterator_t to) {
			auto guard = in_fence();
			from = push_head.load_relaxed()->push(from, to);

			while (from != to) {
				// full
				from = chain_and_fill([&from, &to](node_t* n) {
					return n->push(from, to);
				});
			}

			return from;
		}

		// SPSC streaming bulk push, see iris_queue_t::push_stream for the contract:
		// the producer side will never read these elements back.
		template <typename iterator_t>
		iterator_t push_stream(iterator_t from, iterator_t to) {
			auto guard = in_fence();
			from = push_head.load_relaxed()->push_stream(from, to);

			while (from != to) {
				// full
				from = chain_and_fill([&from, &to](node_t* n) {
					return n->push_stream(from, to);
				});
			}

			return from;
		}

		template <typename iterator_t>
		iterator_t copy(iterator_t from, iterator_t to, size_t offset) {
			node_t* tail = push_head.load_acquire();
			for (node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				if (node_t::diff_counter(p->end_index(), offset) > 0) {
					// copy from current node_t
					iterator_t org = from;
					from = p->copy(from, to, offset);
					if (from == to) {
						return from; // copied all elements
					}

					offset = node_t::step_counter(offset, from - org);
				}

				if (p == tail) break;
				p = p->next.load_acquire();
			}

			return from;
		}

		template <typename iterator_t>
		iterator_t move(iterator_t from, iterator_t to, size_t offset) {
			node_t* tail = push_head.load_acquire();
			for (node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				if (node_t::diff_counter(p->end_index(), offset) > 0) {
					// move from current node_t
					iterator_t org = from;
					from = p->move(from, to, offset);
					if (from == to) {
						return from; // copied all elements
					}

					offset = node_t::step_counter(offset, from - org);
				}

				if (p == tail) break;
				p = p->next.load_acquire();
			}

			return from;
		}

		size_t end_index() const noexcept {
			return push_head.load_acquire()->end_index();
		}

		size_t begin_index() const noexcept {
			return pop_head.load_relaxed()->begin_index();
		}

		size_t get_index(const element_t& element) const noexcept {
			auto guard = out_fence();
			const node_t* tail = push_head.load_acquire();
			for (const node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				size_t index = p->get_index(element);
				if (index != ~static_cast<size_t>(0)) {
					return index;
				}

				if (p == tail) break;
				p = p->next.load_acquire();
			}

			return ~static_cast<size_t>(0);
		}

		const element_t& get(size_t index) const noexcept {
			auto guard = out_fence();
			const node_t* tail = push_head.load_acquire();
			for (const node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				if (node_t::diff_counter(p->end_index(), index) > 0) {
					return p->get(index);
				}

				if (p == tail) break;
				p = p->next.load_acquire();
			}

			return tail->get(index);
		}

		element_t& get(size_t index) noexcept {
			auto guard = out_fence();
			node_t* tail = push_head.load_acquire();
			for (node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				if (node_t::diff_counter(p->end_index(), index) > 0) {
					return p->get(index);
				}

				if (p == tail) break;
				p = p->next.load_acquire();
			}

			return tail->get(index);
		}

		template <typename iterator_t>
		iterator_t pop(iterator_t from, iterator_t to) {
			auto guard = out_fence();

			while (true) {
				iterator_t next = pop_head.load_relaxed()->pop(from, to);
				if (from == next) {
					if (next == to || !cleanup_empty()) {
						return next;
					}
				}

				from = next;
			}
		}

		bool cleanup_empty() noexcept {
			// current queue is empty, remove it from list.
			node_t* head = pop_head.load_relaxed();
			node_t* tail = push_head.load_acquire();
			if (head != tail && head->empty()) {
				node_t* next = head->next.load_acquire();
				pop_head.store_release(next);

				invoke_node_remove<listener_t>(head);
				head->~node_t();
				node_allocator_t::deallocate(head, 1);
				return true;
			} else {
				return false;
			}
		}

		element_t& top() noexcept {
			auto guard = out_fence();
			if /* constexpr */ (enable_memory_fence) {
				while (cleanup_empty()) {}
			}

			return pop_head.load_relaxed()->top();
		}

		// front() is the next element to pop, same as top()
		element_t& front() noexcept { return top(); }
		const element_t& front() const noexcept { return top(); }

		const element_t& top() const noexcept {
			auto guard = out_fence();
			if /* constexpr */ (enable_memory_fence) {
				while (const_cast<iris_queue_list_t*>(this)->cleanup_empty()) {}
			}

			return pop_head.load_relaxed()->top();
		}

		void pop() noexcept {
			auto guard = out_fence();

			if /* constexpr */ (enable_memory_fence) {
				while (cleanup_empty()) {}
			}

			pop_head.load_relaxed()->pop();
			cleanup_empty();
		}

		size_t pop(size_t n) noexcept {
			auto guard = out_fence();

			if /* constexpr */ (enable_memory_fence) {
				while (cleanup_empty()) {}
			}

			while (n != 0) {
				node_t* head = pop_head.load_relaxed();
				size_t m = std::min(n, head->size());
				head->pop(m);
				n -= m;

				// current queue is empty, remove it from list.
				if (!cleanup_empty()) {
					break;
				}
			}

			return n;
		}

		bool empty() const noexcept {
			const node_t* head = pop_head.load_relaxed();
			if (!head->empty()) {
				return false;
			}

			const node_t* tail = push_head.load_acquire();
			if (head == tail) {
				return true;
			}

			const node_t* next = head->next.load_acquire();
			if (next == nullptr) {
				return true;
			}

			// middle nodes between head and tail are guaranteed non-empty
			if (next != tail) {
				return false;
			}

			return next->empty();
		}

		bool probe(size_t request_size) const noexcept {
			size_t counter = 0;
			// sum up all sub queues
			const node_t* tail = push_head.load_acquire();
			for (const node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				counter += p->size();
				if (counter >= request_size) {
					return true;
				}

				if (p == tail) break;
				p = p->next.load_acquire();
			}

			return false;
		}

		size_t size() const noexcept {
			size_t counter = 0;
			// sum up all sub queues
			const node_t* tail = push_head.load_acquire();
			for (const node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				counter += p->size();

				if (p == tail) break;
				p = p->next.load_acquire();
			}

			return counter;
		}

		size_t offset() const noexcept {
			return pop_head.load_relaxed()->offset();
		}

		// returns pack size in current node
		size_t pack_size(size_t alignment) const noexcept {
			size_t v = push_head.load_acquire()->pack_size(alignment);
			return v == 0 ? full_pack_size() : v;
		}

		static constexpr size_t full_pack_size() noexcept {
			return element_count;
		}

		// reset all nodes
		void reset(size_t reserved) noexcept {
			auto in_guard = in_fence();
			auto out_guard = out_fence();

			node_t* p = pop_head.load_relaxed();
			node_t* old_tail = push_head.load_relaxed();
			bool was_active = (p != old_tail);
			push_head.store_relaxed(p);
			p->reset(0); // always reserved
			iterator_counter = element_count;

			node_t* q = p;
			p = p->next.load_relaxed();

			while (p != nullptr && iterator_counter < reserved) {
				if (was_active) {
					invoke_node_remove<listener_t>(p);
					if (p == old_tail) {
						was_active = false;
					}
				}
				p->reset(iterator_counter);
				iterator_counter = node_t::step_counter(iterator_counter, element_count);
				q = p;
				p = p->next.load_relaxed();
			}

			while (p != nullptr) {
				node_t* t = p;
				p = p->next.load_relaxed();

				if (was_active) {
					invoke_node_remove<listener_t>(t);
					if (t == old_tail) {
						was_active = false;
					}
				}
				t->~node_t();
				node_allocator_t::deallocate(t, 1);
			}

			q->next.store_release(nullptr);
		}

		void clear() noexcept {
			reset(0);
		}

		template <typename operation_t>
		void for_each(operation_t&& op) {
			auto guard = out_fence();
			node_t* tail = push_head.load_acquire();
			for (node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				p->for_each(op);
				if (p == tail) break;
				p = p->next.load_acquire();
			}
		}

		template <typename operation_t>
		void for_each(operation_t&& op) const {
			auto guard = out_fence();
			const node_t* tail = push_head.load_acquire();
			for (const node_t* p = pop_head.load_relaxed(); p != nullptr; ) {
				p->for_each(op);
				if (p == tail) break;
				p = p->next.load_acquire();
			}
		}

		struct iterator {
			using difference_type = ptrdiff_t;
			using value_type = element_t;
			using reference = element_t&;
			using pointer = element_t*;
			using iterator_category = std::forward_iterator_tag;

			iterator(node_t* n = nullptr, size_t i = 0u) noexcept : it(i), current_node(n) {}

			iterator& operator ++ () noexcept {
				step();
				return *this;
			}

			iterator operator ++ (int) noexcept {
				iterator r = *this;
				step();

				return r;
			}

			iterator& operator += (ptrdiff_t count) noexcept {
				iterator p = *this + count;
				*this = std::move(p);
				return *this;
			}

			iterator operator + (ptrdiff_t count) const noexcept {
				node_t* n = current_node;
				size_t sub = it;
				while (true) {
					node_t* t = n->next.load_acquire();
					ptrdiff_t c = node_t::diff_counter(n->end_index(), sub);
					if (count >= c) {
						count -= c;
						if (t == nullptr || t->empty()) {
							return iterator(n, n->end_index());
						}

						n = t;
						sub = t->begin_index();
					} else {
						return iterator(n, node_t::step_counter(sub, count));
					}
				}
			}

			ptrdiff_t operator - (const iterator& rhs) const noexcept {
				node_t* t = rhs.current_node;
				size_t sub = rhs.it;
				ptrdiff_t count = 0;

				while (t != current_node) {
					node_t* next = t->next.load_acquire();
					count += node_t::diff_counter(t->end_index(), sub);
					t = next;
					sub = t->begin_index();
				}

				count += node_t::diff_counter(it, sub);
				return count;
			}

			bool operator == (const iterator& rhs) const noexcept {
				return /* current_node == rhs.current_node && */ it == rhs.it;
			}

			bool operator != (const iterator& rhs) const noexcept {
				return /* current_node != rhs.current_node || */ it != rhs.it;
			}

			element_t* operator -> () const noexcept {
				return &current_node->get(it);
			}

			element_t& operator * () const noexcept {
				return current_node->get(it);
			}

			bool step() noexcept {
				it = node_t::step_counter(it, 1);
				if (it == current_node->end_index()) {
					node_t* n = current_node->next.load_acquire();
					// Re-check end_index() after acquire-loading next to prevent TOCTOU
					// when producer pushes more items into current_node and chains next
					// between the initial end_index() check and next.load_acquire();
					// also never advance into an empty reserved tail node from reset(reserved).
					if (n == nullptr || it != current_node->end_index() || n->empty()) {
						return false;
					}

					current_node = n;
					it = n->begin_index();
				}

				return true;
			}

			friend struct const_iterator;

		private:
			size_t it;
			node_t* current_node;
		};

		friend struct iterator;

		struct const_iterator {
			using difference_type = ptrdiff_t;
			using value_type = element_t;
			using reference = const element_t&;
			using pointer = const element_t*;
			using iterator_category = std::forward_iterator_tag;

			const_iterator(const node_t* n = nullptr, size_t i = 0u) noexcept : it(i), current_node(n) {}
			const_iterator(const iterator& rhs) noexcept : it(rhs.it), current_node(rhs.current_node) {}

			const_iterator& operator ++ () noexcept {
				step();
				return *this;
			}

			const_iterator operator ++ (int) noexcept {
				const_iterator r = *this;
				step();

				return r;
			}

			const_iterator& operator += (ptrdiff_t count) noexcept {
				const_iterator p = *this + count;
				*this = std::move(p);
				return *this;
			}

			const_iterator operator + (ptrdiff_t count) const noexcept {
				const node_t* n = current_node;
				size_t sub = it;
				while (true) {
					const node_t* t = n->next.load_acquire();
					ptrdiff_t c = node_t::diff_counter(n->end_index(), sub);
					if (count >= c) {
						count -= c;
						if (t == nullptr || t->empty()) {
							return const_iterator(n, n->end_index());
						}

						n = t;
						sub = t->begin_index();
					} else {
						return const_iterator(n, node_t::step_counter(sub, count));
					}
				}
			}

			ptrdiff_t operator - (const const_iterator& rhs) const noexcept {
				const node_t* t = rhs.current_node;
				size_t sub = rhs.it;
				ptrdiff_t count = 0;

				while (t != current_node) {
					const node_t* next = t->next.load_acquire();
					count += node_t::diff_counter(t->end_index(), sub);
					t = next;
					sub = t->begin_index();
				}

				count += node_t::diff_counter(it, sub);
				return count;
			}

			bool operator == (const const_iterator& rhs) const noexcept {
				return /* current_node == rhs.current_node && */ it == rhs.it;
			}

			bool operator != (const const_iterator& rhs) const noexcept {
				return /* current_node != rhs.current_node || */ it != rhs.it;
			}

			const element_t* operator -> () const noexcept {
				return &current_node->get(it);
			}

			const element_t& operator * () const noexcept {
				return current_node->get(it);
			}

			bool step() noexcept {
				it = node_t::step_counter(it, 1);
				if (it == current_node->end_index()) {
					const node_t* n = current_node->next.load_acquire();
					if (n == nullptr || it != current_node->end_index() || n->empty()) {
						return false;
					}

					current_node = n;
					it = n->begin_index();
				}

				return true;
			}

		private:
			size_t it;
			const node_t* current_node;
		};

		friend struct const_iterator;

		iterator begin() noexcept {
			if /* constexpr */ (enable_memory_fence) {
				while (cleanup_empty()) {}
			}

			node_t* p = pop_head.load_relaxed();
			return iterator(p, p->begin_index());
		}

		iterator end() noexcept {
			node_t* p = push_head.load_acquire();
			return iterator(p, p->end_index());
		}

		const_iterator begin() const noexcept {
			if /* constexpr */ (enable_memory_fence) {
				while (const_cast<iris_queue_list_t*>(this)->cleanup_empty()) {}
			}

			const node_t* p = pop_head.load_relaxed();
			return const_iterator(p, p->begin_index());
		}

		const_iterator end() const noexcept {
			const node_t* p = push_head.load_acquire();
			return const_iterator(p, p->end_index());
		}

	protected:
		template <typename tag_t>
		typename std::enable_if<std::is_void<tag_t>::value>::type invoke_node_insert(node_t* node) {}

		template <typename tag_t>
		typename std::enable_if<!std::is_void<tag_t>::value>::type invoke_node_insert(node_t* node) {
			static_cast<tag_t*>(this)->node_insert(node);
		}

		template <typename tag_t>
		typename std::enable_if<std::is_void<tag_t>::value>::type invoke_node_remove(node_t* node) {}

		template <typename tag_t>
		typename std::enable_if<!std::is_void<tag_t>::value>::type invoke_node_remove(node_t* node) {
			static_cast<tag_t*>(this)->node_remove(node);
		}

	protected:
		impl::atomic_or_plain_t<node_t*, enable_memory_fence> push_head;
		impl::atomic_or_plain_t<node_t*, enable_memory_fence> pop_head; // pop_head is always prior to push_head.
		size_t iterator_counter = 0;
	};

	template <typename value_t, template <typename...> class queue_allocator_t = iris_default_block_allocator_t, template <typename...> class debug_allocator_t = queue_allocator_t>
	struct iris_queue_quick_list_t : iris_queue_list_t<value_t, queue_allocator_t, false, iris_queue_quick_list_t<value_t, queue_allocator_t, debug_allocator_t>, debug_allocator_t> {
		using base_t = iris_queue_list_t<value_t, queue_allocator_t, false, iris_queue_quick_list_t<value_t, queue_allocator_t, debug_allocator_t>, debug_allocator_t>;
		using element_t = typename base_t::element_t;
		using node_t = typename base_t::node_t;
		using node_allocator_t = typename base_t::node_allocator_t;

		// do not copy this structure, only to move
		iris_queue_quick_list_t(const iris_queue_quick_list_t& rhs) = delete;
		iris_queue_quick_list_t& operator = (const iris_queue_quick_list_t& rhs) = delete;

		explicit iris_queue_quick_list_t(const node_allocator_t& allocator) : base_t(allocator), address_to_nodes(allocator), nodes(allocator) {
			node_insert(base_t::pop_head.load_relaxed());
		}

		iris_queue_quick_list_t() : base_t(), address_to_nodes(), nodes() {
			node_insert(base_t::pop_head.load_relaxed());
		}
		
		~iris_queue_quick_list_t() noexcept {
			nodes.clear();
			address_to_nodes.clear();
		}

		iris_queue_quick_list_t(iris_queue_quick_list_t&& rhs) noexcept : base_t(std::move(rhs)), address_to_nodes(std::move(rhs.address_to_nodes)), nodes(std::move(rhs.nodes)) {}
		iris_queue_quick_list_t& operator = (iris_queue_quick_list_t&& rhs) noexcept {
			if (this != &rhs) {
				base_t::operator = (std::move(rhs));
				std::swap(nodes, rhs.nodes);
				std::swap(address_to_nodes, rhs.address_to_nodes);
			}

			return *this;
		}

		size_t get_index(const element_t& element) const noexcept {
			auto guard = base_t::out_fence();
			const void* address = &element;
			auto it = std::upper_bound(address_to_nodes.begin(), address_to_nodes.end(), iris_make_key_value(address, static_cast<node_t*>(nullptr)));
			if (it != address_to_nodes.begin()) {
				--it;
				return it->second->get_index(element);
			} else {
				return ~static_cast<size_t>(0);
			}
		}

		// Locate the node owning `index`. Nodes are chained in increasing index
		// order with DISJOINT live ranges [begin_index(), end_index()) (every
		// node is chained at the previous head's end index), but a range is NOT
		// aligned to element_count windows: the ring reuses freed slots with
		// monotonically increasing indices, so a node that was popped from and
		// pushed again spans past its first window. The former
		// nodes[(index - base) / element_count] lookup therefore picked a
		// neighbour for those indices - a Debug range assert in
		// iris_queue_t::get, or a wrong component in release builds.
		node_t* locate_node(size_t index) const noexcept {
			size_t lo = 0;
			size_t hi = nodes.size();
			while (lo < hi) {
				size_t mid = lo + (hi - lo) / 2;
				if (node_t::diff_counter(nodes[mid]->end_index(), index) <= 0) {
					lo = mid + 1;
				} else {
					hi = mid;
				}
			}

			// An index past the list end resolves to the head, whose get()
			// reports the out-of-range slot (same contract as the base class).
			return lo < nodes.size() ? nodes[lo] : base_t::push_head.load_relaxed();
		}

		const element_t& get(size_t index) const noexcept {
			auto guard = base_t::out_fence();
			return locate_node(index)->get(index);
		}

		element_t& get(size_t index) noexcept {
			auto guard = base_t::out_fence();
			return locate_node(index)->get(index);
		}

		void pop_back() noexcept {
			auto guard = base_t::in_fence();
			node_t* head = base_t::push_head.load_relaxed();
			IRIS_ASSERT(!head->empty());
			head->pop_back();
			if (head->empty() && head != base_t::pop_head.load_relaxed()) {
				IRIS_ASSERT(nodes.size() >= 2 && nodes.back() == head);
				node_t* prev = nodes[nodes.size() - 2];
				node_t* tail_reserved = head->next.load_relaxed();
				node_remove(head);
				base_t::push_head.store_relaxed(prev);
				prev->next.store_relaxed(tail_reserved);
				head->~node_t();
				node_allocator_t::deallocate(head, 1);
			}
		}

		void node_insert(node_t* node) {
			IRIS_ASSERT(iris_binary_find(address_to_nodes.begin(), address_to_nodes.end(), node->get_base_address()) == address_to_nodes.end());
			nodes.reserve(nodes.size() + 1);
			iris_binary_insert(address_to_nodes, iris_make_key_value(node->get_base_address(), node));
			nodes.emplace_back(node);
		}

		void node_remove(node_t* node) {
			iris_binary_erase(address_to_nodes, node->get_base_address());
			auto it = std::find(nodes.begin(), nodes.end(), node);
			IRIS_ASSERT(it != nodes.end());
			nodes.erase(it);
		}

	protected:
		// The bookkeeping tables follow the SAME allocator as the node blocks,
		// so a container on a ROUTED allocator (e.g. a snapshot region) keeps
		// ALL of its storage there. Host-heap side tables reallocate when a
		// node is added inside a rolled-back window and leave the restored
		// control words pointing at freed memory (Space ECS, 2026-11-26).
		std::vector<iris_key_value_t<const void*, node_t*>, debug_allocator_t<iris_key_value_t<const void*, node_t*>>> address_to_nodes;
		std::vector<node_t*, debug_allocator_t<node_t*>> nodes;
	};

	// crtp-based resource handle reuse pool
	template <typename interface_t, typename queue_t, size_t block_size = default_block_size>
	struct iris_pool_t : protected enable_in_out_fence_t<> {
		using element_t = typename queue_t::element_t;
		iris_pool_t(size_t size = block_size / sizeof(element_t)) : max_size(size), pooled_count(0) {
#if IRIS_DEBUG
			allocated.store(0, std::memory_order_release);
#endif
		}
		~iris_pool_t() noexcept {
			clear();
		}

		void clear() noexcept {
#if IRIS_DEBUG
			IRIS_ASSERT(allocated.load(std::memory_order_acquire) == pooled_count.load(std::memory_order_acquire)); // all acquire() must release() before destruction
			allocated.store(0, std::memory_order_relaxed);
#endif
			queue.for_each([this](element_t& element) {
				static_cast<interface_t*>(this)->template release_element<element_t>(std::move(element));
			});

			pooled_count.store(0, std::memory_order_relaxed);
			queue.reset(0);
		}

		// acquire an element from pool or by allocating a new one
		element_t acquire() {
			auto guard = out_fence();

			if (queue.empty()) {
#if IRIS_DEBUG
				allocated.fetch_add(1, std::memory_order_relaxed);
#endif
				return static_cast<interface_t*>(this)->template acquire_element<element_t>();
			} else {
				element_t value = std::move(queue.top());
				queue.pop();
				pooled_count.fetch_sub(1, std::memory_order_relaxed);
				return value;
			}
		}

		// release an element to pool, or destroy it if pool is already full
		void release(element_t&& element) {
			auto guard = in_fence();

			if (pooled_count.load(std::memory_order_relaxed) < max_size) {
				queue.push(std::move(element));
				pooled_count.fetch_add(1, std::memory_order_relaxed);
			} else {
#if IRIS_DEBUG
				allocated.fetch_sub(1, std::memory_order_relaxed);
#endif
				static_cast<interface_t*>(this)->template release_element<element_t>(std::move(element));
			}
		}

	protected:
		size_t max_size;
		std::atomic<size_t> pooled_count;
#if IRIS_DEBUG
		std::atomic<size_t> allocated;
#endif
		queue_t queue;
	};

	// frame adapter for iris_queue_list_t
	template <typename queue_t, size_t block_size = default_block_size, template <typename...> class allocator_t = iris_default_block_allocator_t>
	struct iris_queue_frame_t : protected enable_in_out_fence_t<> {
		explicit iris_queue_frame_t(queue_t& q) : queue(q), barrier(q.end()) {}

		using iterator = typename queue_t::iterator;
		using const_iterator = typename queue_t::const_iterator;

		iterator begin() noexcept {
			return queue.begin();
		}

		iterator end() noexcept {
			return barrier;
		}

		const_iterator begin() const noexcept {
			return queue.begin();
		}

		const_iterator end() const noexcept {
			return const_iterator(barrier);
		}

		size_t size() const noexcept {
			return static_cast<size_t>(end() - begin());
		}

		template <typename... args_t>
		void push(args_t&&... args) {
			auto guard = in_fence();
			queue.push(std::forward<args_t>(args)...);
		}

		template <typename iterator_t>
		iterator_t pop(iterator_t from, iterator_t to) {
			auto guard = out_fence();
			return queue.pop(from, to);
		}

		// acquire a frame, returns true on success, or false when there is no frame prepared
		bool acquire() noexcept {
			auto guard = out_fence();
			queue.pop(barrier - begin());

			if (!frames.empty()) {
				barrier = frames.top();
				frames.pop();
				return true;
			} else {
				// refresh barrier so it does not dangle if pop() reclaimed the old head node
				barrier = queue.begin();
				return false;
			}
		}

		// release a frame
		void release() {
			auto guard = in_fence();
			frames.push(queue.end());
		}

	protected:
		queue_t& queue;
		iterator barrier;
		iris_queue_list_t<iterator, allocator_t> frames;
	};

	template <typename quantity_t, size_t n>
	struct iris_quota_t {
		using amount_t = std::array<quantity_t, n>;
		iris_quota_t(const amount_t& amount) noexcept {
			for (size_t i = 0; i < n; i++) {
				quantities[i].store(amount[i], std::memory_order_relaxed);
			}

			std::atomic_thread_fence(std::memory_order_release);
		}

		bool acquire(const amount_t& amount) noexcept {
			for (size_t i = 0; i < n; i++) {
				quantity_t m = amount[i];
				if (m == 0)
					continue;

				std::atomic<quantity_t>& q = quantities[i];
				quantity_t expected = q.load(std::memory_order_acquire);
				while (!(expected < m)) {
					if (q.compare_exchange_weak(expected, expected - m, std::memory_order_acq_rel, std::memory_order_acquire)) {
						break;
					}
				}

				if (expected < m) {
					// failed, return back
					for (size_t k = 0; k < i; k++) {
						if (amount[k] == 0)
							continue;

						quantities[k].fetch_add(amount[k], std::memory_order_release);
					}

					return false;
				}
			}

			return true;
		}

		void release(const amount_t& amount) noexcept {
			for (size_t k = 0; k < n; k++) {
				if (amount[k] == 0)
					continue;

				quantities[k].fetch_add(amount[k], std::memory_order_release);
			}
		}

		struct guard_t {
			guard_t(iris_quota_t& h, const amount_t& m) noexcept : host(&h) {
				if (host->acquire(m)) {
					amount = m;
				} else {
					host = nullptr;
					amount = amount_t();
				}
			}

			~guard_t() noexcept {
				if (host != nullptr) {
					host->release(amount);
				}
			}

			guard_t(const guard_t&) noexcept = delete;
			guard_t(guard_t&& rhs) noexcept : host(rhs.host), amount(rhs.amount) { rhs.host = nullptr; }

			explicit operator bool() const noexcept {
				return host != nullptr;
			}

		protected:
			iris_quota_t* host;
			amount_t amount;
		};

		guard_t guard(const amount_t& amount) noexcept {
			return guard_t(*this, amount);
		}

		amount_t get() const noexcept {
			amount_t ret;
			for (size_t i = 0; i < n; i++) {
				ret[i] = quantities[i].load(std::memory_order_acquire);
			}

			return ret;
		}

	protected:
		std::array<std::atomic<quantity_t>, n> quantities;
	};

	template <typename element_t, size_t block_size = default_block_size, template <typename...> class base_allocator_t = iris_default_block_allocator_t>
	struct iris_cache_t : protected iris_queue_list_t<element_t, base_allocator_t, false> {
		using storage_t = iris_queue_list_t<element_t, base_allocator_t, false>;

		iris_cache_t() {}
		template <typename allocator_t>
		iris_cache_t(allocator_t&& alloc) : storage_t(std::forward<allocator_t>(alloc)) {}

		// only support const for_each
		template <typename operation_t>
		void for_each(operation_t&& op) const {
			auto guard = storage_t::out_fence();
			const typename storage_t::node_t* tail = storage_t::push_head.load_relaxed();
			for (const typename storage_t::node_t* p = storage_t::pop_head.load_relaxed(); p != nullptr; ) {
				p->for_each([&op](const element_t* t, size_t n) {
					op(t, n);
				});
				if (p == tail) break;
				p = p->next.load_relaxed();
			}
		}

		static constexpr size_t full_pack_size() {
			return storage_t::full_pack_size();
		}

		void reset() noexcept {
			storage_t::reset(~size_t(0));
		}

		void clear() noexcept {
			storage_t::reset(0);
		}

		size_t offset() const noexcept {
			return storage_t::offset();
		}

		size_t size() const noexcept {
			return storage_t::size();
		}

		// allocate continuous array from queue_list
		// may lead holes in low-level storage if current node is not enough
		element_t* allocate_linear(size_t count, size_t alignment) {
			auto guard = storage_t::in_fence();

			element_t* address;
			typename storage_t::node_t* head = storage_t::push_head.load_relaxed();
			while ((address = head->allocate(count, alignment)) == nullptr) {
				typename storage_t::node_t* next = head->next.load_relaxed();
				if (next == nullptr) {
					auto* p = storage_t::node_allocator_t::allocate(1);
					typename storage_t::alloc_node_guard_t alloc_guard(*this, p);
					new (p) typename storage_t::node_t(static_cast<typename storage_t::node_allocator_t&>(*this), storage_t::iterator_counter);
					alloc_guard.constructed = true;

					address = p->allocate(count, alignment); // must success
					IRIS_ASSERT(address != nullptr);
					alloc_guard.release();

					storage_t::iterator_counter = storage_t::node_t::step_counter(storage_t::iterator_counter, storage_t::element_count);
					head->next.store_relaxed(p);
					// no memory fence
					storage_t::push_head.store_relaxed(p);
					break;
				}

				head = next;
				storage_t::push_head.store_relaxed(head);
			}

			return address;
		}
	};

	using bytes_cache_t = iris_cache_t<uint8_t>;

	template <typename element_t, typename base_t = uint8_t, size_t block_size = default_block_size, template <typename...> class large_allocator_t = std::allocator>
	struct iris_cache_allocator_t : private large_allocator_t<element_t> {
		using value_type = element_t;
		using pointer = element_t*;
		using const_pointer = const element_t*;
		using reference = element_t&;
		using const_reference = const element_t&;
		using size_type = size_t;
		using difference_type = ptrdiff_t;
		using propagate_on_container_move_assignment = std::true_type;
		using is_always_equal = std::false_type;

		template <typename morph_t>
		struct rebind { using other = iris_cache_allocator_t<morph_t, base_t, block_size, large_allocator_t>; };
		using allocator_t = iris_cache_t<base_t, block_size>;
		allocator_t* allocator;

		iris_cache_allocator_t(allocator_t* alloc) noexcept : allocator(alloc) {}
		iris_cache_allocator_t(const iris_cache_allocator_t& al) noexcept : allocator(al.allocator) {}

		template <typename morph_t>
		iris_cache_allocator_t(const iris_cache_allocator_t<morph_t, base_t, block_size, large_allocator_t>& rhs) noexcept : allocator(rhs.allocator) {}

		template <typename morph_t>
		bool operator == (const morph_t& rhs) const noexcept {
			return allocator == rhs.allocator;
		}

		template <typename morph_t>
		bool operator != (const morph_t& rhs) const noexcept {
			return allocator != rhs.allocator;
		}

		pointer address(reference x) const noexcept {
			return &x;
		}

		const_pointer address(const_reference x) const noexcept {
			return &x;
		}

		size_type max_size() const noexcept {
			return ~(size_type)0 / sizeof(element_t);
		}

		void construct(pointer p) {
			new (static_cast<void*>(p)) element_t();
		}

		void construct(pointer p, const_reference val) {
			new (static_cast<void*>(p)) element_t(val);
		}

		template <typename morph_t, typename... args_t>
		void construct(morph_t* p, args_t&&... args) {
			new (static_cast<void*>(p)) morph_t(std::forward<args_t>(args)...);
		}

		template <typename morph_t>
		void destroy(morph_t* p) noexcept {
			p->~morph_t();
		}

		pointer allocate(size_type n, const void* hint = nullptr) {
			(void)hint;
			IRIS_ASSERT(allocator != nullptr);
			static_assert(sizeof(element_t) % sizeof(base_t) == 0, "must be aligned.");
			if (n > max_size()) {
				return nullptr;
			}
			size_t count = n * sizeof(element_t) / sizeof(base_t);
			const size_t align_elems = (alignof(element_t) + sizeof(base_t) - 1) / sizeof(base_t);
			if (count <= allocator_t::full_pack_size()) {
				return reinterpret_cast<pointer>(allocator->allocate_linear(count, align_elems));
			} else {
				return reinterpret_cast<pointer>(large_allocator_t<element_t>::allocate(n));
			}
		}

		void deallocate(element_t* p, size_t n) noexcept {
			size_t count = n * sizeof(element_t) / sizeof(base_t);
			if (count <= allocator_t::full_pack_size()) {
				// do not deallocate in cache allocator.
			} else {
				large_allocator_t<element_t>::deallocate(p, n);
			}
		}
	};

#if IRIS_HAS_ENUM_REFLECTION
	// Compile-time enum reflection (C++17+, header-only, zero external dependencies).
	// Specialize iris_enum_traits_t<MyEnum> to customize:
	//   - static constexpr bool is_string = false;   // opt out of string binding (bind as integer)
	//   - static constexpr bool is_flags = true;     // force bitmask mode (auto-detected if E|E -> E)
	//   - static constexpr auto min = ...;           // custom linear scan lower bound
	//   - static constexpr auto max = ...;           // custom linear scan upper bound
	template <typename enum_t, typename = void>
	struct iris_enum_traits_t {};

	template <typename enum_t>
	struct iris_enum_entry_t {
		enum_t value{};
		std::string_view name{};
	};

	namespace detail {
		template <typename enum_t, typename = void>
		struct iris_has_enum_is_string : std::false_type {};
		template <typename enum_t>
		struct iris_has_enum_is_string<enum_t, std::void_t<decltype(iris_enum_traits_t<enum_t>::is_string)>> : std::true_type {};

		template <typename enum_t, typename = void>
		struct iris_has_enum_is_flags : std::false_type {};
		template <typename enum_t>
		struct iris_has_enum_is_flags<enum_t, std::void_t<decltype(iris_enum_traits_t<enum_t>::is_flags)>> : std::true_type {};

		template <typename enum_t, typename = void>
		struct iris_has_enum_min : std::false_type {};
		template <typename enum_t>
		struct iris_has_enum_min<enum_t, std::void_t<decltype(iris_enum_traits_t<enum_t>::min)>> : std::true_type {};

		template <typename enum_t, typename = void>
		struct iris_has_enum_max : std::false_type {};
		template <typename enum_t>
		struct iris_has_enum_max<enum_t, std::void_t<decltype(iris_enum_traits_t<enum_t>::max)>> : std::true_type {};

		template <typename enum_t, typename = void>
		struct iris_is_enum_flags_auto : std::false_type {};
		template <typename enum_t>
		struct iris_is_enum_flags_auto<enum_t, std::enable_if_t<
			std::is_enum_v<enum_t> &&
			std::is_same_v<decltype(std::declval<enum_t>() | std::declval<enum_t>()), enum_t>
		>> : std::true_type {};

		constexpr size_t enum_sv_find(std::string_view haystack, std::string_view needle, size_t pos = 0) noexcept {
			if (needle.empty()) {
				return pos <= haystack.size() ? pos : std::string_view::npos;
			}
			if (pos >= haystack.size() || needle.size() > haystack.size() - pos) {
				return std::string_view::npos;
			}
			const size_t last = haystack.size() - needle.size();
			for (size_t i = pos; i <= last; ++i) {
				size_t j = 0;
				while (j < needle.size() && haystack[i + j] == needle[j]) {
					++j;
				}
				if (j == needle.size()) {
					return i;
				}
			}
			return std::string_view::npos;
		}

		constexpr size_t enum_sv_find(std::string_view haystack, char ch, size_t pos = 0) noexcept {
			for (size_t i = pos; i < haystack.size(); ++i) {
				if (haystack[i] == ch) {
					return i;
				}
			}
			return std::string_view::npos;
		}

		constexpr bool enum_is_ident_start(char c) noexcept {
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
		}

		constexpr bool enum_is_ident_char(char c) noexcept {
			return enum_is_ident_start(c) || (c >= '0' && c <= '9');
		}

		constexpr std::string_view enum_extract_ident(std::string_view raw) noexcept {
			while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) {
				raw.remove_suffix(1);
			}
			if (raw.empty()) {
				return {};
			}

			size_t pos = raw.size();
			while (pos > 0 && enum_is_ident_char(raw[pos - 1])) {
				--pos;
			}

			std::string_view ident = raw.substr(pos);
			if (ident.empty() || !enum_is_ident_start(ident.front())) {
				return {};
			}

			// Valid enumerator tokens are either unqualified (`Foo`) or scope-qualified (`...::Foo`).
			if (pos == 0) {
				return ident;
			}
			if (pos >= 2 && raw[pos - 1] == ':' && raw[pos - 2] == ':') {
				return ident;
			}
			return {};
		}

#if defined(__clang__)
#pragma clang diagnostic push
#if defined(__has_warning)
#if __has_warning("-Wenum-constexpr-conversion")
#pragma clang diagnostic ignored "-Wenum-constexpr-conversion"
#endif
#endif
#endif
		template <typename enum_t, enum_t V>
		constexpr std::string_view enum_value_name_probe() noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
			constexpr std::string_view sig(__FUNCSIG__, sizeof(__FUNCSIG__) - 1);
			constexpr std::string_view prefix("enum_value_name_probe<", sizeof("enum_value_name_probe<") - 1);
			const size_t start = enum_sv_find(sig, prefix);
			if (start == std::string_view::npos) {
				return {};
			}
			const size_t args_start = start + prefix.size();
			size_t depth = 0;
			size_t val_start = std::string_view::npos;
			size_t val_end = std::string_view::npos;
			for (size_t i = args_start; i < sig.size(); ++i) {
				const char c = sig[i];
				if (c == '<') {
					++depth;
				} else if (c == '>') {
					if (depth == 0) {
						val_end = i;
						break;
					}
					--depth;
				} else if (c == ',' && depth == 0 && val_start == std::string_view::npos) {
					val_start = i + 1;
				}
			}
			if (val_start == std::string_view::npos || val_end == std::string_view::npos || val_end <= val_start) {
				return {};
			}
			while (val_start < val_end && (sig[val_start] == ' ' || sig[val_start] == '\t')) {
				++val_start;
			}
			return enum_extract_ident(sig.substr(val_start, val_end - val_start));
#elif defined(__GNUC__) || defined(__clang__)
			constexpr std::string_view sig(__PRETTY_FUNCTION__, sizeof(__PRETTY_FUNCTION__) - 1);
			const size_t bracket = enum_sv_find(sig, '[');
			if (bracket == std::string_view::npos) {
				return {};
			}
			constexpr std::string_view marker("V = ", sizeof("V = ") - 1);
			const size_t mark = enum_sv_find(sig, marker, bracket);
			if (mark == std::string_view::npos) {
				return {};
			}
			const size_t val_start = mark + marker.size();
			size_t val_end = enum_sv_find(sig, ';', val_start);
			const size_t close = enum_sv_find(sig, ']', val_start);
			if (val_end == std::string_view::npos || (close != std::string_view::npos && close < val_end)) {
				val_end = close;
			}
			if (val_end == std::string_view::npos || val_end <= val_start) {
				return {};
			}
			return enum_extract_ident(sig.substr(val_start, val_end - val_start));
#else
			return {};
#endif
		}

		template <typename enum_t, typename std::underlying_type_t<enum_t> raw_val>
		inline constexpr std::string_view enum_value_name_v = enum_value_name_probe<enum_t, static_cast<enum_t>(raw_val)>();

		template <typename enum_t, typename std::underlying_type_t<enum_t> raw_val>
		constexpr std::string_view enum_value_name_at() noexcept {
			return enum_value_name_v<enum_t, raw_val>;
		}

		template <typename enum_t>
		constexpr bool enum_is_string_impl() noexcept {
			if constexpr (!std::is_enum_v<enum_t>) {
				return false;
			} else if constexpr (iris_has_enum_is_string<enum_t>::value) {
				return iris_enum_traits_t<enum_t>::is_string;
			} else {
				return true;
			}
		}

		template <typename enum_t>
		constexpr bool enum_is_flags_impl() noexcept {
			if constexpr (!std::is_enum_v<enum_t>) {
				return false;
			} else if constexpr (iris_has_enum_is_flags<enum_t>::value) {
				return iris_enum_traits_t<enum_t>::is_flags;
			} else {
				return iris_is_enum_flags_auto<enum_t>::value;
			}
		}

		template <typename underlying_t, typename bound_t>
		constexpr underlying_t clamp_enum_bound(bound_t b) noexcept {
			using lim = std::numeric_limits<underlying_t>;
			if constexpr (std::is_signed_v<underlying_t>) {
				if constexpr (std::is_signed_v<bound_t>) {
					if (b < static_cast<intmax_t>(lim::min())) {
						return lim::min();
					}
					if (b > static_cast<intmax_t>(lim::max())) {
						return lim::max();
					}
					return static_cast<underlying_t>(b);
				} else {
					if (static_cast<uintmax_t>(b) > static_cast<uintmax_t>(lim::max())) {
						return lim::max();
					}
					return static_cast<underlying_t>(b);
				}
			} else {
				if constexpr (std::is_signed_v<bound_t>) {
					if (b <= 0) {
						return static_cast<underlying_t>(0);
					}
					if (static_cast<uintmax_t>(b) > static_cast<uintmax_t>(lim::max())) {
						return lim::max();
					}
					return static_cast<underlying_t>(b);
				} else {
					if (static_cast<uintmax_t>(b) > static_cast<uintmax_t>(lim::max())) {
						return lim::max();
					}
					return static_cast<underlying_t>(b);
				}
			}
		}

		template <typename enum_t>
		constexpr auto enum_scan_min() noexcept {
			using underlying_t = std::underlying_type_t<enum_t>;
			if constexpr (iris_has_enum_min<enum_t>::value) {
				return clamp_enum_bound<underlying_t>(iris_enum_traits_t<enum_t>::min);
			} else if constexpr (enum_is_flags_impl<enum_t>()) {
				return static_cast<underlying_t>(0);
			} else if constexpr (std::is_signed_v<underlying_t>) {
				return clamp_enum_bound<underlying_t>(static_cast<int64_t>(-128));
			} else {
				return static_cast<underlying_t>(0);
			}
		}

		template <typename enum_t>
		constexpr auto enum_scan_max() noexcept {
			using underlying_t = std::underlying_type_t<enum_t>;
			if constexpr (iris_has_enum_max<enum_t>::value) {
				return clamp_enum_bound<underlying_t>(iris_enum_traits_t<enum_t>::max);
			} else if constexpr (enum_is_flags_impl<enum_t>()) {
				return clamp_enum_bound<underlying_t>(static_cast<int64_t>(63));
			} else if constexpr (std::is_signed_v<underlying_t>) {
				return clamp_enum_bound<underlying_t>(static_cast<int64_t>(128));
			} else {
				return clamp_enum_bound<underlying_t>(static_cast<int64_t>(255));
			}
		}

		template <typename underlying_t>
		constexpr underlying_t enum_add_offset(underlying_t min_val, size_t offset) noexcept {
			using unsigned_t = std::make_unsigned_t<underlying_t>;
			if constexpr (std::is_signed_v<underlying_t>) {
				if (min_val < 0) {
					const unsigned_t neg_dist = static_cast<unsigned_t>(-(min_val + 1)) + static_cast<unsigned_t>(1);
					if (offset < neg_dist) {
						return static_cast<underlying_t>(-static_cast<underlying_t>(neg_dist - static_cast<unsigned_t>(offset) - static_cast<unsigned_t>(1)) - 1);
					}
					return static_cast<underlying_t>(static_cast<unsigned_t>(offset) - neg_dist);
				}
			}
			return static_cast<underlying_t>(static_cast<unsigned_t>(min_val) + static_cast<unsigned_t>(offset));
		}

		template <typename enum_t, typename std::underlying_type_t<enum_t> min_val, size_t... I>
		constexpr auto enum_probe_linear(std::index_sequence<I...>) noexcept {
			using underlying_t = std::underlying_type_t<enum_t>;
			return std::array<iris_enum_entry_t<enum_t>, sizeof...(I)>{
				iris_enum_entry_t<enum_t>{
					static_cast<enum_t>(enum_add_offset<underlying_t>(min_val, I)),
					enum_value_name_at<enum_t, enum_add_offset<underlying_t>(min_val, I)>()
				}...
			};
		}

		template <typename enum_t, size_t... B>
		constexpr auto enum_probe_bits(std::index_sequence<B...>) noexcept {
			using underlying_t = std::underlying_type_t<enum_t>;
			using unsigned_t = std::make_unsigned_t<underlying_t>;
			return std::array<iris_enum_entry_t<enum_t>, 1 + sizeof...(B)>{
				iris_enum_entry_t<enum_t>{
					static_cast<enum_t>(static_cast<underlying_t>(0)),
					enum_value_name_at<enum_t, static_cast<underlying_t>(0)>()
				},
				iris_enum_entry_t<enum_t>{
					static_cast<enum_t>(static_cast<underlying_t>(static_cast<unsigned_t>(1) << B)),
					enum_value_name_at<enum_t, static_cast<underlying_t>(static_cast<unsigned_t>(1) << B)>()
				}...
			};
		}

		template <typename enum_t>
		struct iris_enum_table_t {
			using underlying_t = std::underlying_type_t<enum_t>;
			using unsigned_t = std::make_unsigned_t<underlying_t>;
			using entry_t = iris_enum_entry_t<enum_t>;

			static constexpr bool is_flags = enum_is_flags_impl<enum_t>();
			static constexpr underlying_t min_val = enum_scan_min<enum_t>();
			static constexpr underlying_t max_val = enum_scan_max<enum_t>();
			static constexpr size_t linear_count = (max_val >= min_val)
				? (static_cast<size_t>(static_cast<unsigned_t>(max_val) - static_cast<unsigned_t>(min_val)) + 1u)
				: 0u;
			static constexpr size_t bit_count = is_flags ? static_cast<size_t>(std::numeric_limits<underlying_t>::digits) : 0u;

			static constexpr auto make_raw_linear() noexcept {
				return enum_probe_linear<enum_t, min_val>(std::make_index_sequence<linear_count>{});
			}

			static constexpr auto make_raw_bits() noexcept {
				return enum_probe_bits<enum_t>(std::make_index_sequence<bit_count>{});
			}

			static constexpr size_t count_valid() noexcept {
				size_t count = 0;
				if constexpr (is_flags) {
					constexpr auto bits = make_raw_bits();
					for (size_t i = 0; i < bits.size(); ++i) {
						if (!bits[i].name.empty()) {
							++count;
						}
					}
					constexpr auto lin = make_raw_linear();
					for (size_t i = 0; i < lin.size(); ++i) {
						if (!lin[i].name.empty()) {
							bool dup = false;
							for (size_t j = 0; j < bits.size(); ++j) {
								if (!bits[j].name.empty() && bits[j].value == lin[i].value) {
									dup = true;
									break;
								}
							}
							if (!dup) {
								++count;
							}
						}
					}
				} else {
					constexpr auto lin = make_raw_linear();
					for (size_t i = 0; i < lin.size(); ++i) {
						if (!lin[i].name.empty()) {
							++count;
						}
					}
				}
				return count;
			}

			static constexpr size_t valid_count = count_valid();

			static constexpr std::array<entry_t, valid_count> make_entries() noexcept {
				std::array<entry_t, valid_count> out{};
				size_t idx = 0;
				if constexpr (is_flags) {
					constexpr auto bits = make_raw_bits();
					for (size_t i = 0; i < bits.size(); ++i) {
						if (!bits[i].name.empty()) {
							out[idx++] = bits[i];
						}
					}
					constexpr auto lin = make_raw_linear();
					for (size_t i = 0; i < lin.size(); ++i) {
						if (!lin[i].name.empty()) {
							bool dup = false;
							for (size_t j = 0; j < idx; ++j) {
								if (out[j].value == lin[i].value) {
									dup = true;
									break;
								}
							}
							if (!dup) {
								out[idx++] = lin[i];
							}
						}
					}
				} else {
					constexpr auto lin = make_raw_linear();
					for (size_t i = 0; i < lin.size(); ++i) {
						if (!lin[i].name.empty()) {
							out[idx++] = lin[i];
						}
					}
				}
				return out;
			}

			static constexpr std::array<entry_t, valid_count> entries = make_entries();
		};
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

		constexpr std::string_view enum_trim_spaces(std::string_view sv) noexcept {
			while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
				sv.remove_prefix(1);
			}
			while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
				sv.remove_suffix(1);
			}
			return sv;
		}
	}

	template <typename enum_t>
	inline constexpr bool iris_is_string_enum_v = detail::enum_is_string_impl<std::remove_cv_t<std::remove_reference_t<enum_t>>>();

	template <typename enum_t>
	inline constexpr bool iris_is_flags_enum_v = detail::enum_is_flags_impl<std::remove_cv_t<std::remove_reference_t<enum_t>>>();

	template <typename enum_t>
	constexpr const auto& iris_enum_entries() noexcept {
		static_assert(std::is_enum_v<enum_t>, "iris_enum_entries requires an enum type.");
		return detail::iris_enum_table_t<enum_t>::entries;
	}

	template <typename enum_t>
	constexpr std::string_view iris_enum_name(enum_t value) noexcept {
		static_assert(std::is_enum_v<enum_t>, "iris_enum_name requires an enum type.");
		const auto& entries = detail::iris_enum_table_t<enum_t>::entries;
		for (size_t i = 0; i < entries.size(); ++i) {
			if (entries[i].value == value) {
				return entries[i].name;
			}
		}
		return {};
	}

	template <typename enum_t>
	inline std::optional<std::string> iris_enum_to_string(enum_t value) {
		static_assert(std::is_enum_v<enum_t>, "iris_enum_to_string requires an enum type.");
		if constexpr (!iris_is_flags_enum_v<enum_t>) {
			std::string_view name = iris_enum_name(value);
			if (name.empty()) {
				return std::nullopt;
			}
			return std::string(name);
		} else {
			using underlying_t = std::underlying_type_t<enum_t>;
			using unsigned_t = std::make_unsigned_t<underlying_t>;
			const auto& entries = detail::iris_enum_table_t<enum_t>::entries;
			unsigned_t remaining = static_cast<unsigned_t>(static_cast<underlying_t>(value));
			if (remaining == 0) {
				std::string_view zero_name = iris_enum_name(value);
				return std::string(zero_name);
			}

			std::string out;
			// First decompose into named single-bit flags in ascending bit order.
			for (size_t i = 0; i < entries.size(); ++i) {
				unsigned_t bit = static_cast<unsigned_t>(static_cast<underlying_t>(entries[i].value));
				if (bit != 0 && (bit & (bit - 1)) == 0 && (remaining & bit) == bit) {
					if (!out.empty()) {
						out.push_back('|');
					}
					out.append(entries[i].name.data(), entries[i].name.size());
					remaining &= ~bit;
				}
			}

			// Fallback for any remaining bits covered by named composite masks.
			if (remaining != 0) {
				for (size_t i = 0; i < entries.size(); ++i) {
					unsigned_t mask = static_cast<unsigned_t>(static_cast<underlying_t>(entries[i].value));
					if (mask != 0 && (mask & (mask - 1)) != 0 && (remaining & mask) == mask) {
						if (!out.empty()) {
							out.push_back('|');
						}
						out.append(entries[i].name.data(), entries[i].name.size());
						remaining &= ~mask;
					}
				}
			}

			if (remaining != 0) {
				return std::nullopt;
			}
			return out;
		}
	}

	template <typename enum_t>
	constexpr std::optional<enum_t> iris_enum_from_string(std::string_view str, bool allow_empty_flags = true) noexcept {
		static_assert(std::is_enum_v<enum_t>, "iris_enum_from_string requires an enum type.");
		const auto& entries = detail::iris_enum_table_t<enum_t>::entries;
		if constexpr (!iris_is_flags_enum_v<enum_t>) {
			for (size_t i = 0; i < entries.size(); ++i) {
				if (entries[i].name == str) {
					return entries[i].value;
				}
			}
			return std::nullopt;
		} else {
			using underlying_t = std::underlying_type_t<enum_t>;
			using unsigned_t = std::make_unsigned_t<underlying_t>;
			if (str.empty()) {
				if (allow_empty_flags) {
					return static_cast<enum_t>(static_cast<underlying_t>(0));
				}
				return std::nullopt;
			}

			unsigned_t acc = 0;
			size_t pos = 0;
			while (true) {
				const size_t sep = str.find('|', pos);
				std::string_view seg = (sep == std::string_view::npos) ? str.substr(pos) : str.substr(pos, sep - pos);
				std::string_view tok = detail::enum_trim_spaces(seg);
				if (tok.empty()) {
					return std::nullopt;
				}

				bool matched = false;
				for (size_t i = 0; i < entries.size(); ++i) {
					if (entries[i].name == tok) {
						acc |= static_cast<unsigned_t>(static_cast<underlying_t>(entries[i].value));
						matched = true;
						break;
					}
				}
				if (!matched) {
					return std::nullopt;
				}

				if (sep == std::string_view::npos) {
					break;
				}
				pos = sep + 1;
			}
			return static_cast<enum_t>(static_cast<underlying_t>(acc));
		}
	}
#endif
}
