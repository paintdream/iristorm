/*
The Iristorm Concurrency Framework

This software is a C++ 17 Header-Only reimplementation of core part from project PaintsNow.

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

#include "iris_common.h"
#include <array>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <optional>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if !USE_QUICKJS_LIBRARY
	#include "quickjs/quickjs.h"
#else
	#include "quickjs.h"
#endif

#ifndef IRIS_QUICKJS_LOGERROR
#define IRIS_QUICKJS_LOGERROR(...) std::invoke(fprintf, stderr, __VA_ARGS__)
#endif

namespace iris {
	template <typename type_t, typename placeholder_t = void>
	struct iris_quickjs_traits_t : std::false_type {
		using type = type_t;

		operator std::nullptr_t() const noexcept {
			return nullptr;
		}
	};

	// Non-intrusive QuickJS-ng C++17/20 binding modeled after iris_lua_t.
	// Holds no owned state of its own: construct directly from any JSContext*
	// without claiming JS_SetContextOpaque or JS_SetRuntimeOpaque.
	struct iris_quickjs_t : enable_read_write_fence_t<> {
		template <typename type_t>
		using remove_cvref_t = std::remove_cv_t<std::remove_reference_t<type_t>>;

		template <typename type_t, typename = void>
		struct is_queue : std::false_type {};

		template <typename type_t>
		struct is_queue<type_t, iris_void_t<
			typename type_t::value_type,
			decltype(std::declval<type_t>().size()),
			decltype(std::declval<type_t>().empty()),
			decltype(std::declval<type_t>().front()),
			decltype(std::declval<type_t>().push(std::declval<typename type_t::value_type>())),
			decltype(std::declval<type_t>().pop())
		>> : std::true_type {};

		template <typename type_t, typename = void>
		struct is_heap : std::false_type {};

		template <typename type_t>
		struct is_heap<type_t, iris_void_t<
			typename type_t::value_type,
			decltype(std::declval<type_t>().size()),
			decltype(std::declval<type_t>().empty()),
			decltype(std::declval<type_t>().top()),
			decltype(std::declval<type_t>().push(std::declval<typename type_t::value_type>())),
			decltype(std::declval<type_t>().pop())
		>> : std::true_type {};

		template <typename type_t, typename = void>
		struct is_backable : std::false_type {};

		template <typename type_t>
		struct is_backable<type_t, iris_void_t<decltype(std::declval<type_t>().back())>> : std::true_type {};

		// borrow from an existing JSContext (current is a non-owning borrowed JSValue used in set_current/with scopes)
		explicit iris_quickjs_t(JSContext* ctx, JSValueConst cur = JS_UNDEFINED) noexcept : context(ctx), current(cur) {}
		iris_quickjs_t(iris_quickjs_t&& rhs) noexcept : context(rhs.context), current(rhs.current) {
			rhs.context = nullptr;
			rhs.current = JS_UNDEFINED;
		}
		iris_quickjs_t(const iris_quickjs_t& rhs) noexcept : context(rhs.context), current(rhs.current) {}
		iris_quickjs_t& operator = (const iris_quickjs_t& rhs) noexcept {
			context = rhs.context;
			current = rhs.current;
			return *this;
		}
		iris_quickjs_t& operator = (iris_quickjs_t&& rhs) noexcept {
			if (this != &rhs) {
				context = rhs.context;
				current = rhs.current;
				rhs.context = nullptr;
				rhs.current = JS_UNDEFINED;
			}
			return *this;
		}

		operator JSContext* () const noexcept {
			return get_context();
		}

		JSContext* get_context() const noexcept {
			return context;
		}

		JSRuntime* get_runtime() const noexcept {
			return context != nullptr ? JS_GetRuntime(context) : nullptr;
		}

		// compiler-related hash from a type (matching iris_lua_t::get_hash)
		template <typename type_t>
		static size_t get_hash() noexcept {
			static size_t hash = std::hash<std::string_view>()(typeid(type_t).name()) & 0xFFFFFFFF;
			return hash;
		}

		template <typename type_t>
		static size_t get_hash(type_t* p) noexcept {
			if constexpr (std::is_final_v<type_t> || !std::has_virtual_destructor_v<type_t>) {
				return get_hash<type_t>();
			} else {
				if (p == nullptr) {
					return get_hash<type_t>();
				} else {
					return std::hash<std::string_view>()(typeid(*p).name()) & 0xFFFFFFFF;
				}
			}
		}

		struct result_error_t {
			template <typename value_t>
			result_error_t(value_t&& value) : message(std::forward<value_t>(value)) {}
			std::string message;
		};

		template <typename return_t>
		struct optional_result_t : std::conditional_t<std::is_void_v<return_t>, std::optional<std::nullptr_t>, std::optional<return_t>> {
			using base_t = std::conditional_t<std::is_void_v<return_t>, std::optional<std::nullptr_t>, std::optional<return_t>>;
			using value_t = std::conditional_t<std::is_void_v<return_t>, std::nullptr_t, return_t>;

			optional_result_t() : base_t(value_t()) {}
			optional_result_t(result_error_t&& err) : message(std::move(err.message)) {}
			optional_result_t(const result_error_t& err) : message(err.message) {}
			optional_result_t(const std::conditional_t<!std::is_void_v<return_t>, return_t, std::nullptr_t>& value) : base_t(value) {}
			optional_result_t(std::conditional_t<!std::is_void_v<return_t>, return_t, std::nullptr_t>&& value) : base_t(std::move(value)) {}

			std::string message;
		};

		// extract current exception (message + stack if Error) and clear pending exception
		static std::string extract_exception(JSContext* ctx) {
			JSValue exc = JS_GetException(ctx);
			std::string out;
			const char* msg = JS_ToCString(ctx, exc);
			if (msg != nullptr) {
				out = msg;
				JS_FreeCString(ctx, msg);
			} else {
				out = "(non-string exception)";
			}

			if (JS_IsError(exc)) {
				JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
				if (!JS_IsUndefined(stack) && !JS_IsNull(stack)) {
					const char* s = JS_ToCString(ctx, stack);
					if (s != nullptr && s[0] != '\0') {
						out.push_back('\n');
						out.append(s);
					}
					if (s != nullptr) {
						JS_FreeCString(ctx, s);
					}
				}
				JS_FreeValue(ctx, stack);
			}

			JS_FreeValue(ctx, exc);
			return out;
		}

		static std::string format_string(const char* fmt, ...) {
			va_list args;
			va_start(args, fmt);
			va_list args_copy;
			va_copy(args_copy, args);
			int needed = std::vsnprintf(nullptr, 0, fmt, args);
			va_end(args);

			std::string result;
			if (needed > 0) {
				result.resize(static_cast<size_t>(needed));
				std::vsnprintf(result.data(), result.size() + 1, fmt, args_copy);
			}
			va_end(args_copy);
			return result;
		}

		// systrap: optional error observation hook stored in hidden registry
		template <typename... args_t>
		void systrap(const char* category, const char* format, args_t&&... args) const {
			iris_quickjs_t::systrap(context, category, format, std::forward<args_t>(args)...);
		}

		template <typename... args_t>
		static void systrap(JSContext* ctx, const char* category, const char* format, args_t&&... args) {
			std::string msg = format_string(format, std::forward<args_t>(args)...);
			registry_t* reg = find_registry(ctx);
			if (reg != nullptr && JS_IsFunction(ctx, reg->systrap)) {
				JSValue argv[2];
				argv[0] = JS_NewString(ctx, category != nullptr ? category : "");
				argv[1] = JS_NewStringLen(ctx, msg.data(), msg.size());
				JSValue ret = JS_Call(ctx, reg->systrap, JS_UNDEFINED, 2, argv);
				JS_FreeValue(ctx, argv[0]);
				JS_FreeValue(ctx, argv[1]);
				if (JS_IsException(ret)) {
					std::string err = extract_exception(ctx);
					IRIS_QUICKJS_LOGERROR("iris_quickjs_t::systrap() -> Unresolved systrap function: %s\n", err.c_str());
				} else {
					JS_FreeValue(ctx, ret);
				}
			} else {
				IRIS_QUICKJS_LOGERROR("%s", msg.c_str());
			}
		}

		// throw a JS error (returns JS_EXCEPTION; never longjmps)
		template <typename... args_t>
		JSValue throw_error(const char* category, const char* format, args_t&&... args) const {
			return iris_quickjs_t::throw_error(context, category, format, std::forward<args_t>(args)...);
		}

		template <typename... args_t>
		static JSValue throw_error(JSContext* ctx, const char* category, const char* format, args_t&&... args) {
			std::string msg = format_string(format, std::forward<args_t>(args)...);
			systrap(ctx, category, "%s", msg.c_str());
			return JS_ThrowPlainError(ctx, "%s", msg.c_str());
		}

		template <typename... args_t>
		static JSValue throw_type_error(JSContext* ctx, const char* category, const char* format, args_t&&... args) {
			std::string msg = format_string(format, std::forward<args_t>(args)...);
			systrap(ctx, category, "%s", msg.c_str());
			return JS_ThrowTypeError(ctx, "%s", msg.c_str());
		}

		// microtask / job queue helpers
		bool has_pending_job() const noexcept {
			JSRuntime* rt = get_runtime();
			return rt != nullptr && JS_IsJobPending(rt);
		}

		// drain all pending jobs for the runtime; returns error if any job throws an unhandled exception
		optional_result_t<int> execute_pending_jobs() const {
			auto guard = write_fence();
			return execute_pending_jobs(context);
		}

		static optional_result_t<int> execute_pending_jobs(JSContext* ctx) {
			stack_top_guard_t st_guard(ctx);
			JSRuntime* rt = JS_GetRuntime(ctx);
			int executed = 0;
			for (;;) {
				JSContext* job_ctx = nullptr;
				int err = JS_ExecutePendingJob(rt, &job_ctx);
				if (err == 0) {
					break;
				}
				if (err < 0) {
					std::string msg = extract_exception(job_ctx != nullptr ? job_ctx : ctx);
					systrap(ctx, "error.job", "iris_quickjs_t::execute_pending_jobs() -> %s\n", msg.c_str());
					return result_error_t(std::move(msg));
				}
				executed++;
			}
			return executed;
		}

		// holding a JSValue with explicit deref() before destruction (matching iris_lua_t::ref_t)
		struct ref_t {
			explicit ref_t(JSValue v = JS_UNINITIALIZED
#if IRIS_DEBUG
				, JSRuntime* rt = nullptr
#endif
			) noexcept : value(v)
#if IRIS_DEBUG
				, owner_rt(rt)
#endif
			{}

			~ref_t() noexcept {
				IRIS_ASSERT(JS_IsUninitialized(value));
			}

			ref_t(ref_t&& rhs) noexcept : value(rhs.value)
#if IRIS_DEBUG
				, owner_rt(rhs.owner_rt)
#endif
			{
				rhs.value = JS_UNINITIALIZED;
#if IRIS_DEBUG
				rhs.owner_rt = nullptr;
#endif
			}

			ref_t(const ref_t&) = delete;
			ref_t& operator = (const ref_t&) = delete;

			ref_t& operator = (ref_t&& rhs) noexcept {
				if (this != &rhs) {
					IRIS_ASSERT(JS_IsUninitialized(value));
					std::swap(rhs.value, value);
#if IRIS_DEBUG
					std::swap(rhs.owner_rt, owner_rt);
#endif
				}
				return *this;
			}

			using internal_type_t = void;

			bool operator == (const ref_t&) = delete;
			bool operator < (const ref_t&) = delete;

			explicit operator bool() const noexcept {
				return !JS_IsUninitialized(value) && !JS_IsNull(value) && !JS_IsUndefined(value);
			}

			bool is_valid() const noexcept {
				return !JS_IsUninitialized(value);
			}

			JSValueConst get_value() const noexcept {
				return value;
			}

			JSValue release() noexcept {
				JSValue v = value;
				value = JS_UNINITIALIZED;
#if IRIS_DEBUG
				owner_rt = nullptr;
#endif
				return v;
			}

			void deref(iris_quickjs_t js) noexcept {
				js.deref(std::move(*this));
			}

			// report held JSValue to QuickJS cycle collector inside custom js_gc_mark hooks
			void mark(JSRuntime* rt, JS_MarkFunc* mark_func) const noexcept {
				if (!JS_IsUninitialized(value)) {
					JS_MarkValue(rt, value, mark_func);
				}
			}

			int get_tag() const noexcept {
				return JS_VALUE_GET_NORM_TAG(value);
			}

			template <typename func_t>
			ref_t& once(iris_quickjs_t js, func_t&& f) & {
				if (!*this) {
					if (is_valid()) {
						deref(js);
					}
					*this = f(js);
				}
				return *this;
			}

			template <typename func_t>
			ref_t&& once(iris_quickjs_t js, func_t&& f) && {
				static_cast<ref_t*>(this)->once(js, std::forward<func_t>(f));
				return std::move(*this);
			}

			template <typename func_t>
			ref_t& with(iris_quickjs_t js, func_t&& f) & {
				js.with(*this, std::forward<func_t>(f));
				return *this;
			}

			template <typename func_t>
			ref_t&& with(iris_quickjs_t js, func_t&& f) && {
				static_cast<ref_t*>(this)->with(js, std::forward<func_t>(f));
				return std::move(*this);
			}

			template <typename target_t>
			target_t as(iris_quickjs_t js) const {
				check_runtime(js.get_context());
				return iris_quickjs_t::get_variable<target_t>(js.get_context(), value);
			}

			template <typename result_t = ref_t, typename key_t>
			optional_result_t<result_t> get(iris_quickjs_t js, key_t&& key) const {
				JSContext* ctx = js.get_context();
				check_runtime(ctx);
				if (!JS_IsObject(value)) {
					return result_error_t("trying to get field of non-object");
				}

				JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
				if (atom == JS_ATOM_NULL) {
					return result_error_t(extract_exception(ctx));
				}

				int has = JS_HasProperty(ctx, value, atom);
				if (has < 0) {
					JS_FreeAtom(ctx, atom);
					return result_error_t(extract_exception(ctx));
				}
				if (has == 0) {
					JS_FreeAtom(ctx, atom);
					return result_error_t("invalid key");
				}

				JSValue prop = JS_GetProperty(ctx, value, atom);
				JS_FreeAtom(ctx, atom);
				if (JS_IsException(prop)) {
					return result_error_t(extract_exception(ctx));
				}

				if (JS_IsUndefined(prop)) {
					JS_FreeValue(ctx, prop);
					return result_error_t("invalid key");
				}

				if constexpr (std::is_same_v<remove_cvref_t<result_t>, ref_t>) {
					return make_ref_owned(ctx, prop);
				} else {
					result_t ret = get_variable<result_t>(ctx, prop);
					JS_FreeValue(ctx, prop);
					return ret;
				}
			}

			template <typename val_t, typename key_t>
			ref_t& set(iris_quickjs_t js, key_t&& key, val_t&& val) & {
				JSContext* ctx = js.get_context();
				check_runtime(ctx);
				if (JS_IsObject(value)) {
					JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
					if (atom != JS_ATOM_NULL) {
						JSValue jv = make_js_variable(ctx, std::forward<val_t>(val));
						if (!JS_IsException(jv)) {
							if (JS_SetProperty(ctx, value, atom, jv) < 0) {
								extract_exception(ctx);
							}
						} else {
							extract_exception(ctx);
						}
						JS_FreeAtom(ctx, atom);
					}
				}
				return *this;
			}

			template <typename val_t, typename key_t>
			ref_t&& set(iris_quickjs_t js, key_t&& key, val_t&& val) && {
				static_cast<ref_t*>(this)->set(js, std::forward<key_t>(key), std::forward<val_t>(val));
				return std::move(*this);
			}

			template <auto ptr, typename type_t = void, typename key_t, typename ptr_type_t = decltype(ptr)>
			ref_t& set(iris_quickjs_t js, key_t&& key) & {
				iris_quickjs_t scoped(js.get_context(), value);
				scoped.template set_current<ptr, type_t>(std::forward<key_t>(key));
				return *this;
			}

			template <auto ptr, typename type_t = void, typename key_t, typename ptr_type_t = decltype(ptr)>
			ref_t&& set(iris_quickjs_t js, key_t&& key) && {
				static_cast<ref_t*>(this)->set<ptr, type_t>(js, std::forward<key_t>(key));
				return std::move(*this);
			}

			template <typename val_t, typename key_t, typename func_t>
			ref_t& for_each(iris_quickjs_t js, func_t&& func) & {
				JSContext* ctx = js.get_context();
				check_runtime(ctx);
				if (!JS_IsObject(value)) {
					return *this;
				}

				if (JS_IsArray(value)) {
					int64_t len = 0;
					if (JS_GetLength(ctx, value, &len) == 0) {
						for (int64_t i = 0; i < len; i++) {
							JSValue elem = JS_GetPropertyInt64(ctx, value, i);
							if (JS_IsException(elem)) {
								extract_exception(ctx);
								break;
							}
							JSValue key_val = JS_NewInt64(ctx, i);
							bool stop = func(get_variable<key_t>(ctx, key_val), get_variable<val_t>(ctx, elem));
							JS_FreeValue(ctx, key_val);
							JS_FreeValue(ctx, elem);
							if (stop) {
								break;
							}
						}
					}
				} else {
					JSPropertyEnum* ptab = nullptr;
					uint32_t plen = 0;
					if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, value, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
						for (uint32_t i = 0; i < plen; i++) {
							JSValue key_val = JS_AtomToValue(ctx, ptab[i].atom);
							JSValue elem = JS_GetProperty(ctx, value, ptab[i].atom);
							if (JS_IsException(elem)) {
								JS_FreeValue(ctx, key_val);
								extract_exception(ctx);
								break;
							}
							bool stop = func(get_variable<key_t>(ctx, key_val), get_variable<val_t>(ctx, elem));
							JS_FreeValue(ctx, key_val);
							JS_FreeValue(ctx, elem);
							if (stop) {
								break;
							}
						}
						JS_FreePropertyEnum(ctx, ptab, plen);
					}
				}

				return *this;
			}

			template <typename val_t, typename key_t, typename func_t>
			ref_t&& for_each(iris_quickjs_t js, func_t&& func) && {
				static_cast<ref_t*>(this)->for_each<val_t, key_t>(js, std::forward<func_t>(func));
				return std::move(*this);
			}

			size_t size(iris_quickjs_t js) const {
				JSContext* ctx = js.get_context();
				check_runtime(ctx);
				if (JS_IsString(value)) {
					size_t len = 0;
					const char* s = JS_ToCStringLen(ctx, &len, value);
					if (s != nullptr) {
						JS_FreeCString(ctx, s);
					}
					return len;
				}
				if (JS_IsObject(value)) {
					int64_t len = 0;
					if (JS_GetLength(ctx, value, &len) == 0 && len >= 0) {
						return static_cast<size_t>(len);
					}
				}
				return 0;
			}

			friend struct iris_quickjs_t;

		protected:
			void check_runtime(JSContext* ctx) const noexcept {
#if IRIS_DEBUG
				if (owner_rt != nullptr && ctx != nullptr) {
					IRIS_ASSERT(owner_rt == JS_GetRuntime(ctx));
				}
#else
				(void)ctx;
#endif
			}

			JSValue value = JS_UNINITIALIZED;
#if IRIS_DEBUG
			JSRuntime* owner_rt = nullptr;
#endif
		};

		// ref_t for registered class types (holds the JS Constructor function object)
		template <typename subtype_t>
		struct reftype_t : ref_t {
			using type_t = subtype_t;

			reftype_t(JSValue v = JS_UNINITIALIZED
#if IRIS_DEBUG
				, JSRuntime* rt = nullptr
#endif
			) noexcept : ref_t(v
#if IRIS_DEBUG
				, rt
#endif
			) {}

			reftype_t(reftype_t&& rhs) noexcept : ref_t(std::move(static_cast<ref_t&>(rhs))) {}
			reftype_t(const reftype_t&) = delete;
			reftype_t& operator = (const reftype_t&) = delete;
			reftype_t& operator = (reftype_t&& rhs) noexcept {
				if (this != &rhs) {
					ref_t::operator = (std::move(static_cast<ref_t&>(rhs)));
				}
				return *this;
			}

			static const void* get_type_hash() noexcept {
				return reinterpret_cast<const void*>(get_hash<type_t>());
			}

			static const char* get_type_name() noexcept {
				return get_js_name<type_t>();
			}

			static reftype_t get_registry(iris_quickjs_t js) {
				return js.get_registry_type<type_t>();
			}

			ref_t get_prototype(iris_quickjs_t js) const {
				JSContext* ctx = js.get_context();
				this->check_runtime(ctx);
				if (!JS_IsObject(this->value)) {
					return ref_t();
				}
				JSValue proto = JS_GetPropertyStr(ctx, this->value, "prototype");
				if (JS_IsException(proto)) {
					extract_exception(ctx);
					return ref_t();
				}
				return make_ref_owned(ctx, proto);
			}

			template <typename refbase_t>
			reftype_t& make_cast(iris_quickjs_t js, refbase_t&& base) & {
				js.cast_type(std::forward<refbase_t>(base), *this);
				return *this;
			}

			template <typename refbase_t>
			reftype_t&& make_cast(iris_quickjs_t js, refbase_t&& base) && {
				js.cast_type(std::forward<refbase_t>(base), *this);
				return std::move(*this);
			}
		};

		// ref_t carrying an extracted C++ value / pointer
		template <typename value_t>
		struct refvalue_t : ref_t {
			refvalue_t() noexcept : ref_t(), held{} {}

			template <typename input_t>
			refvalue_t(JSValue v, input_t&& i
#if IRIS_DEBUG
				, JSRuntime* rt = nullptr
#endif
			) noexcept : ref_t(v
#if IRIS_DEBUG
				, rt
#endif
			), held(std::forward<input_t>(i)) {}

			refvalue_t(refvalue_t&& rhs) noexcept : ref_t(std::move(static_cast<ref_t&>(rhs))), held(std::move(rhs.held)) {
				if constexpr (std::is_pointer_v<value_t>) {
					rhs.held = nullptr;
				}
			}

			refvalue_t(const refvalue_t&) = delete;
			refvalue_t& operator = (const refvalue_t&) = delete;
			refvalue_t& operator = (refvalue_t&& rhs) noexcept {
				if (this != &rhs) {
					ref_t::operator = (std::move(static_cast<ref_t&>(rhs)));
					std::swap(held, rhs.held);
				}
				return *this;
			}

			using internal_type_t = value_t;

			const value_t& operator -> () const noexcept {
				return get();
			}

			value_t& operator -> () noexcept {
				return get();
			}

			const value_t& get() const noexcept {
				return held;
			}

			value_t& get() noexcept {
				return held;
			}

			bool operator == (const refvalue_t& rhs) const noexcept {
				return held == rhs.held;
			}

			bool operator < (const refvalue_t& rhs) const noexcept {
				return held < rhs.held;
			}

			friend struct iris_quickjs_t;

		protected:
			value_t held{};
		};

		template <typename type_t>
		using refview_t = refvalue_t<type_t>;

		template <typename type_t>
		using refptr_t = refvalue_t<type_t*>;

		// zero-copy view over a JS ArrayBuffer / TypedArray (Uint8Array etc.)
		struct bytes_view_t {
			const uint8_t* data = nullptr;
			size_t size = 0;

			bool empty() const noexcept {
				return data == nullptr || size == 0;
			}
		};

		// intrusive atomic reference-counted object (matching iris_lua_t::shared_ref_t)
		template <typename type_t>
		struct shared_ref_t {
			using internal_type_t = type_t*;

			shared_ref_t() noexcept : ptr(nullptr) {}
			shared_ref_t(std::nullptr_t) noexcept : ptr(nullptr) {}
			shared_ref_t(type_t* p) noexcept : ptr(p) {
				if (ptr != nullptr) {
					iris_quickjs_traits_t<type_t>::type::js_shared_acquire(ptr);
				}
			}

			~shared_ref_t() noexcept {
				reset();
			}

			template <typename cast_type_t>
			shared_ref_t<cast_type_t> cast_static() const {
				return shared_ref_t<cast_type_t>(static_cast<cast_type_t*>(ptr));
			}

			template <typename cast_type_t>
			shared_ref_t<cast_type_t> cast_dynamic() const {
				return shared_ref_t<cast_type_t>(dynamic_cast<cast_type_t*>(ptr));
			}

			template <typename... args_t>
			static shared_ref_t make(args_t&&... args) {
				return shared_ref_t(new type_t(std::forward<args_t>(args)...));
			}

			operator type_t& () const noexcept {
				IRIS_ASSERT(get() != nullptr);
				return *get();
			}

			type_t& operator * () const noexcept {
				IRIS_ASSERT(get() != nullptr);
				return *get();
			}

			type_t* operator -> () const noexcept {
				return get();
			}

			type_t* get() const noexcept {
				return ptr;
			}

			explicit operator bool() const noexcept {
				return ptr != nullptr;
			}

			shared_ref_t(shared_ref_t&& rhs) noexcept : ptr(rhs.ptr) { rhs.ptr = nullptr; }
			shared_ref_t(const shared_ref_t& rhs) noexcept : ptr(rhs.ptr) {
				if (ptr != nullptr) {
					iris_quickjs_traits_t<type_t>::type::js_shared_acquire(ptr);
				}
			}

			template <typename subtype_t>
			shared_ref_t(const shared_ref_t<subtype_t>& rhs) noexcept : ptr(rhs.ptr) {
				static_assert(std::is_convertible_v<subtype_t*, type_t*>, "Must be convertible");
				if (ptr != nullptr) {
					iris_quickjs_traits_t<type_t>::type::js_shared_acquire(ptr);
				}
			}

			shared_ref_t& operator = (const shared_ref_t& rhs) noexcept {
				if (ptr != rhs.ptr) {
					type_t* next = rhs.ptr;
					if (next != nullptr) {
						iris_quickjs_traits_t<type_t>::type::js_shared_acquire(next);
					}
					reset();
					ptr = next;
				}
				return *this;
			}

			template <typename subtype_t>
			shared_ref_t& operator = (const shared_ref_t<subtype_t>& rhs) noexcept {
				static_assert(std::is_convertible_v<subtype_t*, type_t*>, "Must be convertible");
				type_t* next = rhs.ptr;
				if (ptr != next) {
					if (next != nullptr) {
						iris_quickjs_traits_t<type_t>::type::js_shared_acquire(next);
					}
					reset();
					ptr = next;
				}
				return *this;
			}

			shared_ref_t& operator = (shared_ref_t&& rhs) noexcept {
				if (this != &rhs) {
					std::swap(ptr, rhs.ptr);
				}
				return *this;
			}

			template <typename subtype_t>
			shared_ref_t& operator = (shared_ref_t<subtype_t>&& rhs) noexcept {
				static_assert(std::is_convertible_v<subtype_t*, type_t*>, "Must be convertible");
				if (static_cast<const void*>(this) != static_cast<const void*>(&rhs)) {
					type_t* next = std::exchange(rhs.ptr, nullptr);
					reset();
					ptr = next;
				}
				return *this;
			}

			bool operator < (const shared_ref_t& rhs) const noexcept { return ptr < rhs.ptr; }
			bool operator == (const shared_ref_t& rhs) const noexcept { return ptr == rhs.ptr; }

		protected:
			void reset() noexcept {
				if (ptr != nullptr) {
					iris_quickjs_traits_t<type_t>::type::js_shared_release(ptr);
					ptr = nullptr;
				}
			}

			template <typename subtype_t>
			friend struct shared_ref_t;
			type_t* ptr;
		};

		template <typename type_t>
		struct is_shared_ref_t : std::false_type {};

		template <typename type_t>
		struct is_shared_ref_t<shared_ref_t<type_t>> : std::true_type {};

		template <typename type_t, typename... args_t>
		static auto make_shared(args_t&&... args) {
			return shared_ref_t<type_t>::make(std::forward<args_t>(args)...);
		}

		// trivial trait behavior: passing registered value types by value
		template <typename type_t>
		struct traits_trivial_t : std::false_type {
			using type = traits_trivial_t<type_t>;

			operator std::nullptr_t() const noexcept {
				return nullptr;
			}

			template <typename value_t>
			static bool js_check(iris_quickjs_t js, JSValueConst val, value_t&& value) {
				if (value != nullptr) {
					return true;
				} else {
					return js.template check_value<type_t&>(val);
				}
			}

			static type_t js_to_cpp(iris_quickjs_t js, JSValueConst val) {
				return js.template extract_value<type_t&>(val);
			}

			template <typename subtype_t>
			static JSValue js_from_cpp(iris_quickjs_t js, subtype_t&& variable) {
				return js.template native_make_registry_object<type_t>(std::forward<subtype_t>(variable));
			}
		};

		// weak cache shared via shared_ptr so object finalizers stay safe regardless of GC teardown order
		struct local_cache_t {
			std::unordered_map<void*, JSObject*> views;
			bool alive = true;
		};

		template <typename type_t>
		struct shared_object_t {
			static void js_shared_acquire(shared_object_t* base_object) {
				type_t* object = static_cast<type_t*>(base_object);
				IRIS_ASSERT(object != nullptr);
				object->ref_count.fetch_add(1, std::memory_order_relaxed);
			}

			static void js_shared_release(shared_object_t* base_object) {
				type_t* object = static_cast<type_t*>(base_object);
				if (object->ref_count.fetch_sub(1, std::memory_order_release) == 1) {
					std::atomic_thread_fence(std::memory_order_acquire);
					iris_quickjs_traits_t<type_t>::type::js_shared_delete(base_object);
				}
			}

			template <typename subtype_t>
			static JSValue js_from_cpp(iris_quickjs_t js, subtype_t&& variable) {
				type_t* obj = const_cast<type_t*>(static_cast<const type_t*>(&variable));
				return js.template native_make_registry_object_view<type_t>(obj);
			}

			template <typename subtype_t>
			static void js_view_initialize(iris_quickjs_t js, JSValueConst val, subtype_t** p) {
				iris_quickjs_traits_t<type_t>::type::js_shared_acquire(
					iris_quickjs_traits_t<type_t>::type::js_view_extract(js, val, p));
			}

			template <typename subtype_t>
			static void js_view_finalize(JSRuntime* rt, JSValueConst val, subtype_t** p) {
				(void)rt;
				(void)val;
				IRIS_ASSERT(*p != nullptr);
				iris_quickjs_traits_t<type_t>::type::js_shared_release(*p);
			}

			template <typename subtype_t>
			static size_t js_view_payload(iris_quickjs_t js, subtype_t* p) {
				(void)js;
				(void)p;
				return 0;
			}

			template <typename subtype_t>
			static type_t* js_view_extract(iris_quickjs_t js, JSValueConst val, subtype_t** p) {
				(void)js;
				(void)val;
				IRIS_ASSERT(*p != nullptr);
				return *p;
			}

			static void js_shared_delete(shared_object_t* instance) {
				delete static_cast<type_t*>(instance);
			}

		protected:
			std::atomic<uint32_t> ref_count = 0;
		};

		// shared_local_object_t: preserves JS object identity (===) within a JSContext
		template <typename type_t>
		struct shared_local_object_t : shared_object_t<type_t> {
			struct cache_slot_t {
				std::shared_ptr<local_cache_t> cache;
			};

			template <typename subtype_t>
			static JSValue js_from_cpp(iris_quickjs_t js, subtype_t&& variable) {
				JSContext* ctx = js.get_context();
				type_t* obj = const_cast<type_t*>(static_cast<const type_t*>(&variable));
				registry_t* reg = get_registry(ctx);
				if (reg != nullptr && reg->local_cache && reg->local_cache->alive) {
					auto it = reg->local_cache->views.find(static_cast<void*>(obj));
					if (it != reg->local_cache->views.end() && it->second != nullptr) {
						JSValue cached = JS_MKPTR(JS_TAG_OBJECT, it->second);
						if (JS_IsLiveObject(JS_GetRuntime(ctx), cached)) {
							return JS_DupValue(ctx, cached);
						}
					}
				}
				return js.template native_make_registry_object_view<type_t>(obj);
			}

			template <typename subtype_t>
			static size_t js_view_payload(iris_quickjs_t, subtype_t*) {
				return sizeof(cache_slot_t);
			}

			template <typename subtype_t>
			static void js_view_initialize(iris_quickjs_t js, JSValueConst val, subtype_t** p) {
				type_t* obj = iris_quickjs_traits_t<type_t>::type::js_view_extract(js, val, p);
				iris_quickjs_traits_t<type_t>::type::js_shared_acquire(obj);

				registry_t* reg = get_registry(js.get_context());
				cache_slot_t* slot = new (reinterpret_cast<void*>(p + 1)) cache_slot_t{ reg != nullptr ? reg->local_cache : nullptr };
				if (slot->cache && slot->cache->alive && JS_IsObject(val)) {
					slot->cache->views[static_cast<void*>(obj)] = static_cast<JSObject*>(JS_VALUE_GET_PTR(val));
				}
			}

			template <typename subtype_t>
			static void js_view_finalize(JSRuntime* rt, JSValueConst val, subtype_t** p) {
				(void)rt;
				type_t* obj = *p;
				cache_slot_t* slot = reinterpret_cast<cache_slot_t*>(p + 1);
				if (slot->cache && slot->cache->alive) {
					auto it = slot->cache->views.find(static_cast<void*>(obj));
					if (it != slot->cache->views.end() && it->second == static_cast<JSObject*>(JS_VALUE_GET_PTR(val))) {
						slot->cache->views.erase(it);
					}
				}
				slot->~cache_slot_t();
				iris_quickjs_traits_t<type_t>::type::js_shared_release(obj);
			}
		};

		// variadic JS call arguments view
		struct native_variadic_t {
			native_variadic_t(int n = 0, JSValueConst* a = nullptr) noexcept : count(n), argv(a) {}

			int get_count() const noexcept { return count; }
			JSValueConst get_raw(int i) const noexcept {
				return (i >= 0 && i < count && argv != nullptr) ? argv[i] : JS_UNDEFINED;
			}

			template <typename target_t>
			target_t get(iris_quickjs_t js, int i) const {
				return iris_quickjs_t::get_variable<target_t>(js.get_context(), get_raw(i));
			}

		private:
			int count;
			JSValueConst* argv;
		};

		struct required_base_t {};

		template <typename type_t>
		struct required_t : required_base_t {
			using required_type_t = type_t;

			template <typename... args_t>
			required_t(args_t&&... args) : value(std::forward<args_t>(args)...) {}

			operator type_t& () noexcept { return value; }
			operator const type_t& () const noexcept { return value; }
			type_t& get() noexcept { return value; }
			const type_t& get() const noexcept { return value; }

		private:
			type_t value;
		};

		template <size_t count>
		struct refguard_t {
			template <typename... args_t>
			refguard_t(JSContext* ctx, args_t&... r) noexcept : context(ctx), refs{ &r... } {}
			~refguard_t() noexcept {
				for (auto&& r : refs) {
					iris_quickjs_t::deref(context, std::move(*r));
				}
			}

			JSContext* context;
			std::array<ref_t*, count> refs;
		};

		template <typename... args_t>
		auto ref_guard(args_t&... args) noexcept {
			return refguard_t<sizeof...(args_t)>(context, args...);
		}

		// type trait probes
		template <typename type_t, typename = void>
		struct has_js_registar : std::false_type {};

		template <typename type_t>
		struct has_js_registar<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_registar(std::declval<iris_quickjs_t>(), std::declval<iris_quickjs_traits_t<type_t>>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct is_functor : std::false_type {};

		template <typename type_t>
		struct is_functor<type_t, iris_void_t<decltype(&type_t::operator ())>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_name : std::false_type {};

		template <typename type_t>
		struct has_js_name<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_name(std::declval<iris_quickjs_traits_t<type_t>>()))>> : std::true_type {};

		template <typename type_t>
		static constexpr const char* get_js_name() noexcept {
			if constexpr (has_js_name<type_t>::value) {
				return iris_quickjs_traits_t<type_t>::type::js_name(iris_quickjs_traits_t<type_t>());
			} else {
				return typeid(type_t).name();
			}
		}

		template <typename type_t, typename = void>
		struct has_js_sizeof : std::false_type {};

		template <typename type_t>
		struct has_js_sizeof<type_t, iris_void_t<decltype(&iris_quickjs_traits_t<type_t>::type::js_sizeof)>> : std::true_type {};

		template <typename type_t, typename... args_t>
		static size_t get_js_sizeof(args_t&&... args) noexcept {
			if constexpr (has_js_sizeof<type_t>::value) {
				return iris_quickjs_traits_t<type_t>::type::js_sizeof(std::forward<args_t>(args)...);
			} else {
				return sizeof(type_t);
			}
		}

		template <typename type_t, typename = void>
		struct has_js_initialize : std::false_type {};

		template <typename type_t>
		struct has_js_initialize<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_initialize(std::declval<iris_quickjs_t>(), std::declval<JSValueConst>(), std::declval<type_t*>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_finalize : std::false_type {};

		template <typename type_t>
		struct has_js_finalize<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_finalize(std::declval<JSRuntime*>(), std::declval<JSValueConst>(), std::declval<type_t*>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_gc_mark : std::false_type {};

		template <typename type_t>
		struct has_js_gc_mark<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_gc_mark(std::declval<JSRuntime*>(), std::declval<type_t*>(), std::declval<JS_MarkFunc*>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_view_payload : std::false_type {};

		template <typename type_t>
		struct has_js_view_payload<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_view_payload(std::declval<iris_quickjs_t>(), std::declval<type_t*>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_view_extract : std::false_type {};

		template <typename type_t>
		struct has_js_view_extract<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_view_extract(std::declval<iris_quickjs_t>(), std::declval<JSValueConst>(), std::declval<type_t**>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_view_initialize : std::false_type {};

		template <typename type_t>
		struct has_js_view_initialize<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_view_initialize(std::declval<iris_quickjs_t>(), std::declval<JSValueConst>(), std::declval<type_t**>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_view_finalize : std::false_type {};

		template <typename type_t>
		struct has_js_view_finalize<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_view_finalize(std::declval<JSRuntime*>(), std::declval<JSValueConst>(), std::declval<type_t**>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_check : std::false_type {};

		template <typename type_t>
		struct has_js_check<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_check(std::declval<iris_quickjs_t>(), std::declval<JSValueConst>(), std::declval<type_t*>()))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_method_begin : std::false_type {};

		template <typename type_t>
		struct has_js_method_begin<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_method_begin(std::declval<iris_quickjs_t>(), std::declval<type_t*>(), true))>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_js_method_end : std::false_type {};

		template <typename type_t>
		struct has_js_method_end<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_method_end(std::declval<iris_quickjs_t>(), std::declval<type_t*>(), true))>> : std::true_type {};

		// standard constructors for set_current_new
		template <typename type_t, typename... args_t>
		static optional_result_t<type_t*> place_new_object(iris_quickjs_t, type_t* object, args_t&&... args) {
			return new (object) type_t(std::forward<args_t>(args)...);
		}

		template <typename type_t, typename... args_t>
		static shared_ref_t<type_t> shared_new_object(iris_quickjs_t, type_t*, args_t&&... args) {
			return make_shared<type_t>(std::forward<args_t>(args)...);
		}

		// compile a JS script or module into a reusable ref_t (executable via call())
		optional_result_t<ref_t> load(std::string_view code, const char* filename = "<eval>", int eval_flags = JS_EVAL_TYPE_GLOBAL) {
			auto guard = write_fence();
			stack_top_guard_t st_guard(context);
			std::string nul_code(code.data() != nullptr ? code.data() : "", code.size());
			JSValue val = JS_Eval(context, nul_code.c_str(), nul_code.size(), filename != nullptr ? filename : "<eval>", eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
			if (JS_IsException(val)) {
				std::string err = extract_exception(context);
				systrap(context, "error.load", "iris_quickjs_t::load() -> %s\n", err.c_str());
				return result_error_t(std::move(err));
			}
			return make_ref_owned(context, val);
		}

		// directly evaluate a JS script and convert its result
		template <typename return_t = void>
		optional_result_t<return_t> eval(std::string_view code, const char* filename = "<eval>", int eval_flags = JS_EVAL_TYPE_GLOBAL) {
			auto guard = write_fence();
			stack_top_guard_t st_guard(context);
			std::string nul_code(code.data() != nullptr ? code.data() : "", code.size());
			JSValue val = JS_Eval(context, nul_code.c_str(), nul_code.size(), filename != nullptr ? filename : "<eval>", eval_flags);
			if (JS_IsException(val)) {
				std::string err = extract_exception(context);
				return result_error_t(std::move(err));
			}

			if constexpr (std::is_void_v<return_t>) {
				JS_FreeValue(context, val);
				return {};
			} else if constexpr (std::is_same_v<remove_cvref_t<return_t>, ref_t>) {
				return make_ref_owned(context, val);
			} else {
				return_t ret = get_variable<return_t>(context, val);
				JS_FreeValue(context, val);
				return ret;
			}
		}

		// strict equality (===)
		template <typename lhs_t, typename rhs_t>
		bool equal(lhs_t&& lhs, rhs_t&& rhs) {
			auto guard = write_fence();
			JSValue a = make_js_variable(context, std::forward<lhs_t>(lhs));
			JSValue b = make_js_variable(context, std::forward<rhs_t>(rhs));
			bool eq = false;
			if (!JS_IsException(a) && !JS_IsException(b)) {
				eq = JS_IsStrictEqual(context, a, b);
			} else {
				extract_exception(context);
			}
			JS_FreeValue(context, a);
			JS_FreeValue(context, b);
			return eq;
		}

		// register a new JS class (Constructor + Prototype)
		template <typename type_t>
		reftype_t<type_t> make_type() {
			IRIS_PROFILE_SCOPE(__FUNCTION__);
			auto guard = write_fence();

			JSContext* ctx = context;
			registry_t* reg = get_registry(ctx);

			JSValue proto = JS_NewObject(ctx);
			JSValue func_proto = JS_GetFunctionProto(ctx);
			JSValue ctor = JS_NewObjectProtoClass(ctx, func_proto, reg->ctor_class_id);
			JS_FreeValue(ctx, func_proto);

			ctor_data_t* cd = new ctor_data_t();
			cd->type_hash = reinterpret_cast<const void*>(get_hash<type_t>());
			cd->type_name = get_js_name<type_t>();
			cd->vtable = &get_object_vtable<type_t>();
			cd->ctor_class_id = reg->ctor_class_id;
			JS_SetOpaque(ctor, cd);

			JS_SetConstructorBit(ctx, ctor, true);
			JS_SetConstructor(ctx, ctor, proto);

			JS_DefinePropertyValueStr(ctx, ctor, "name", JS_NewString(ctx, cd->type_name), JS_PROP_CONFIGURABLE);

			if constexpr (has_js_registar<type_t>::value) {
				iris_quickjs_traits_t<type_t>::type::js_registar(iris_quickjs_t(ctx, ctor), iris_quickjs_traits_t<type_t>());
			}

			JS_FreeValue(ctx, proto);
			return make_reftype_owned<type_t>(ctx, ctor);
		}

		template <typename type_t, typename base_type_t>
		reftype_t<type_t> make_type(base_type_t&& base) {
			auto type = make_type<type_t>();
			cast_type(std::forward<base_type_t>(base), type);
			return type;
		}

		template <typename type_t>
		reftype_t<type_t> make_registry_type() {
			JSContext* ctx = context;
			registry_t* reg = get_registry(ctx);
			const void* hash = reftype_t<type_t>::get_type_hash();

			auto it = reg->types_by_hash.find(hash);
			if (it != reg->types_by_hash.end()) {
				return make_reftype_owned<type_t>(ctx, JS_DupValue(ctx, it->second));
			}

			reftype_t<type_t> type = make_type<type_t>();
			auto guard = write_fence();
			reg->types_by_hash[hash] = JS_DupValue(ctx, type.value);
			reg->types_by_name[reftype_t<type_t>::get_type_name()] = JS_DupValue(ctx, type.value);
			return type;
		}

		template <typename type_t, typename base_type_t>
		reftype_t<type_t> make_registry_type(base_type_t&& base) {
			auto type = make_registry_type<type_t>();
			cast_type(std::forward<base_type_t>(base), type);
			return type;
		}

		template <typename type_t>
		void clear_registry_type() {
			auto guard = write_fence();
			JSContext* ctx = context;
			registry_t* reg = find_registry(ctx);
			if (reg == nullptr) {
				return;
			}
			const void* hash = reftype_t<type_t>::get_type_hash();
			auto it = reg->types_by_hash.find(hash);
			if (it != reg->types_by_hash.end()) {
				JS_FreeValue(ctx, it->second);
				reg->types_by_hash.erase(it);
			}
			auto itn = reg->types_by_name.find(reftype_t<type_t>::get_type_name());
			if (itn != reg->types_by_name.end()) {
				JS_FreeValue(ctx, itn->second);
				reg->types_by_name.erase(itn);
			}
		}

		template <typename type_t>
		reftype_t<type_t> get_registry_type() {
			auto guard = write_fence();
			JSContext* ctx = context;
			registry_t* reg = find_registry(ctx);
			if (reg == nullptr) {
				return reftype_t<type_t>();
			}
			auto it = reg->types_by_hash.find(reftype_t<type_t>::get_type_hash());
			if (it == reg->types_by_hash.end()) {
				return reftype_t<type_t>();
			}
			return make_reftype_owned<type_t>(ctx, JS_DupValue(ctx, it->second));
		}

		template <typename base_t, typename derived_t, typename = void>
		struct is_non_virtual_base : std::false_type {};

		template <typename base_t, typename derived_t>
		struct is_non_virtual_base<base_t, derived_t, iris_void_t<decltype(static_cast<derived_t*>(std::declval<base_t*>()))>> : std::true_type {};

		// establish prototype & constructor inheritance: derived extends base
		template <typename meta_base_t, typename meta_target_t>
		void cast_type(meta_base_t&& base_meta, meta_target_t&& target_meta) {
			IRIS_PROFILE_SCOPE(__FUNCTION__);
			if constexpr (!std::is_same_v<remove_cvref_t<meta_base_t>, ref_t> && !std::is_same_v<remove_cvref_t<meta_target_t>, ref_t>) {
				using base_t = typename remove_cvref_t<meta_base_t>::type_t;
				using target_t = typename remove_cvref_t<meta_target_t>::type_t;
				static_assert(std::is_base_of_v<base_t, target_t>, "Incompatible type cast!");
				static_assert(is_non_virtual_base<base_t, target_t>::value, "Virtual base inheritance is not supported by cast_type!");
				constexpr uintptr_t sentinel = uintptr_t(0x1000);
				IRIS_ASSERT(reinterpret_cast<uintptr_t>(static_cast<base_t*>(reinterpret_cast<target_t*>(sentinel))) == sentinel);
			}

			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue base_ctor = make_js_variable(ctx, std::forward<meta_base_t>(base_meta));
			JSValue target_ctor = make_js_variable(ctx, std::forward<meta_target_t>(target_meta));

			if (JS_IsObject(base_ctor) && JS_IsObject(target_ctor)) {
				JSValue base_proto = JS_GetPropertyStr(ctx, base_ctor, "prototype");
				JSValue target_proto = JS_GetPropertyStr(ctx, target_ctor, "prototype");
				if (JS_IsObject(base_proto) && JS_IsObject(target_proto)) {
					JS_SetPrototype(ctx, target_proto, base_proto);
				}
				JS_SetPrototype(ctx, target_ctor, base_ctor);
				if (ctor_data_t* base_cd = get_ctor_data(ctx, base_ctor)) {
					if (ctor_data_t* target_cd = get_ctor_data(ctx, target_ctor)) {
						target_cd->base_hash = base_cd->type_hash;
					}
				}
				JS_FreeValue(ctx, base_proto);
				JS_FreeValue(ctx, target_proto);
			}

			JS_FreeValue(ctx, base_ctor);
			JS_FreeValue(ctx, target_ctor);
		}

		// create an owned JS-managed C++ object with explicit type (ctor)
		template <typename type_t, typename meta_t, typename... args_t>
		refptr_t<type_t> make_object(meta_t&& meta, args_t&&... args) {
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue ctor = make_js_variable(ctx, std::forward<meta_t>(meta));
			type_t* ptr = nullptr;
			JSValue obj = native_make_object_with_ctor<type_t>(ctx, ctor, &ptr, std::forward<args_t>(args)...);
			JS_FreeValue(ctx, ctor);
			if (JS_IsException(obj)) {
				extract_exception(ctx);
				return refptr_t<type_t>();
			}
			return make_refptr_owned<type_t>(ctx, obj, ptr);
		}

		template <typename type_t, typename... args_t>
		refptr_t<type_t> make_registry_object(args_t&&... args) {
			auto guard = write_fence();
			JSContext* ctx = context;
			type_t* ptr = nullptr;
			JSValue obj = native_make_registry_object_internal<type_t>(ctx, &ptr, std::forward<args_t>(args)...);
			if (JS_IsException(obj)) {
				extract_exception(ctx);
				return refptr_t<type_t>();
			}
			return make_refptr_owned<type_t>(ctx, obj, ptr);
		}

		template <typename type_t, typename meta_t>
		refptr_t<type_t> make_object_view(meta_t&& meta, type_t* object) {
			IRIS_ASSERT(object != nullptr);
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue ctor = make_js_variable(ctx, std::forward<meta_t>(meta));
			JSValue obj = native_make_object_view_with_ctor<type_t>(ctx, ctor, object);
			JS_FreeValue(ctx, ctor);
			if (JS_IsException(obj)) {
				extract_exception(ctx);
				return refptr_t<type_t>();
			}
			return make_refptr_owned<type_t>(ctx, obj, object);
		}

		template <typename type_t>
		refptr_t<type_t> make_registry_object_view(type_t* object) {
			IRIS_ASSERT(object != nullptr);
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue obj = native_make_registry_object_view<type_t>(object);
			if (JS_IsException(obj)) {
				extract_exception(ctx);
				return refptr_t<type_t>();
			}
			return make_refptr_owned<type_t>(ctx, obj, object);
		}

		// native helpers returning owned JSValue (caller must JS_FreeValue or transfer ownership)
		template <typename type_t, typename... args_t>
		JSValue native_make_registry_object(args_t&&... args) {
			return native_make_registry_object_internal<type_t>(context, nullptr, std::forward<args_t>(args)...);
		}

		template <typename type_t>
		JSValue native_make_registry_object_view(type_t* object) {
			JSContext* ctx = context;
			registry_t* reg = find_registry(ctx);
			const void* hash = reinterpret_cast<const void*>(get_hash<type_t>(object));
			if (reg == nullptr) {
				return throw_type_error(ctx, "error.type", "Type %s is not registered in registry.\n", get_js_name<type_t>());
			}
			auto it = reg->types_by_hash.find(hash);
			if (it == reg->types_by_hash.end()) {
				// fallback to static type hash if dynamic type was not registered separately
				it = reg->types_by_hash.find(reinterpret_cast<const void*>(get_hash<type_t>()));
			}
			if (it == reg->types_by_hash.end()) {
				return throw_type_error(ctx, "error.type", "Type %s is not registered in registry.\n", get_js_name<type_t>());
			}
			return native_make_object_view_with_ctor<type_t>(ctx, it->second, object);
		}

		// build JS string from printf-style format
		template <typename... args_t>
		ref_t make_string(const char* fmt, args_t&&... args) {
			auto guard = write_fence();
			std::string s = format_string(fmt, std::forward<args_t>(args)...);
			return make_ref_owned(context, JS_NewStringLen(context, s.data(), s.size()));
		}

		// build JS string from streaming callback
		struct buffer_t {
			template <typename value_t>
			buffer_t& operator << (value_t&& value) {
				using type_t = remove_cvref_t<value_t>;
				if constexpr (std::is_convertible_v<value_t, std::string_view>) {
					std::string_view view = value;
					data.append(view.data(), view.size());
				} else if constexpr (std::is_integral_v<type_t> && sizeof(type_t) > sizeof(char)) {
					data.append(reinterpret_cast<const char*>(&value), sizeof(value));
				} else {
					data.push_back(static_cast<char>(value));
				}
				return *this;
			}
			std::string data;
		};

		template <typename func_t>
		ref_t make_string(func_t&& func) {
			auto guard = write_fence();
			buffer_t buf;
			func(buf);
			return make_ref_owned(context, JS_NewStringLen(context, buf.data.data(), buf.data.size()));
		}

		template <typename value_t>
		ref_t make_value(value_t&& value) {
			auto guard = write_fence();
			JSValue v = make_js_variable(context, std::forward<value_t>(value));
			if (JS_IsException(v)) {
				extract_exception(context);
				return ref_t();
			}
			return make_ref_owned(context, v);
		}

		template <auto ptr, typename type_t = void, typename value_type_t = decltype(ptr), typename... envs_t>
		ref_t make_value(envs_t&&... envs) {
			auto guard = write_fence();
			JSValue v = make_js_callable<ptr, type_t>(context, "", JS_UNDEFINED, std::forward<envs_t>(envs)...);
			if (JS_IsException(v)) {
				extract_exception(context);
				return ref_t();
			}
			return make_ref_owned(context, v);
		}

		// create a plain JS Object, populating fields via set_current inside func
		template <typename func_t>
		ref_t make_table(func_t&& func) {
			auto guard = write_fence();
			JSValue obj = JS_NewObject(context);
			func(iris_quickjs_t(context, obj));
			return make_ref_owned(context, obj);
		}

		ref_t make_table() {
			auto guard = write_fence();
			return make_ref_owned(context, JS_NewObject(context));
		}

		// create a JS Array, populating elements inside func
		template <typename func_t>
		ref_t make_array(func_t&& func) {
			auto guard = write_fence();
			JSValue arr = JS_NewArray(context);
			func(iris_quickjs_t(context, arr));
			return make_ref_owned(context, arr);
		}

		ref_t make_array() {
			auto guard = write_fence();
			return make_ref_owned(context, JS_NewArray(context));
		}

		// create a frozen JS Object { Name: value, ... } for an enum type
		template <typename enum_t>
		ref_t make_enum() {
			static_assert(std::is_enum_v<enum_t>, "make_enum requires an enum type.");
			auto guard = write_fence();

			JSContext* ctx = context;
			JSValue obj = JS_NewObject(ctx);
			if (JS_IsException(obj)) {
				extract_exception(ctx);
				return ref_t();
			}
			const auto& entries = iris_enum_entries<enum_t>();
			for (size_t i = 0; i < entries.size(); ++i) {
				JSAtom atom = JS_NewAtomLen(ctx, entries[i].name.data(), entries[i].name.size());
				if (atom != JS_ATOM_NULL) {
					JSValue val = make_js_variable(ctx, entries[i].value);
					if (!JS_IsException(val)) {
						if (JS_SetProperty(ctx, obj, atom, val) < 0) {
							extract_exception(ctx);
						}
					} else {
						extract_exception(ctx);
					}
					JS_FreeAtom(ctx, atom);
				}
			}
			if (JS_FreezeObject(ctx, obj) < 0) {
				extract_exception(ctx);
			}
			return make_ref_owned(ctx, obj);
		}

		// create a frozen JS Array [value1, value2, ...] for an enum type
		template <typename enum_t>
		ref_t make_enum_list() {
			static_assert(std::is_enum_v<enum_t>, "make_enum_list requires an enum type.");
			auto guard = write_fence();

			JSContext* ctx = context;
			JSValue arr = JS_NewArray(ctx);
			if (JS_IsException(arr)) {
				extract_exception(ctx);
				return ref_t();
			}
			const auto& entries = iris_enum_entries<enum_t>();
			for (size_t i = 0; i < entries.size(); ++i) {
				JSValue val = make_js_variable(ctx, entries[i].value);
				if (!JS_IsException(val)) {
					if (JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(i), val) < 0) {
						extract_exception(ctx);
					}
				} else {
					extract_exception(ctx);
				}
			}
			if (JS_FreezeObject(ctx, arr) < 0) {
				extract_exception(ctx);
			}
			return make_ref_owned(ctx, arr);
		}

		// dereference a ref_t / reftype_t / refvalue_t
		template <typename value_t>
		void deref(value_t&& r) noexcept {
			auto guard = write_fence();
			deref(context, std::move(r));
		}

		// hidden user registry (non-visible to JS, per-JSContext)
		template <typename value_t, typename key_t>
		value_t get_registry(key_t&& key) {
			auto guard = write_fence();
			JSContext* ctx = context;
			registry_t* reg = find_registry(ctx);
			if (reg == nullptr || !JS_IsObject(reg->user_registry)) {
				return value_t();
			}
			JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
			if (atom == JS_ATOM_NULL) {
				extract_exception(ctx);
				return value_t();
			}
			JSValue prop = JS_GetProperty(ctx, reg->user_registry, atom);
			JS_FreeAtom(ctx, atom);
			if (JS_IsException(prop)) {
				extract_exception(ctx);
				return value_t();
			}
			if constexpr (std::is_same_v<remove_cvref_t<value_t>, ref_t>) {
				return make_ref_owned(ctx, prop);
			} else {
				value_t ret = get_variable<value_t>(ctx, prop);
				JS_FreeValue(ctx, prop);
				return ret;
			}
		}

		template <typename value_t, typename key_t>
		void set_registry(key_t&& key, value_t&& value) {
			auto guard = write_fence();
			JSContext* ctx = context;
			registry_t* reg = get_registry(ctx);
			JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
			if (atom == JS_ATOM_NULL) {
				extract_exception(ctx);
				return;
			}
			JSValue jv = make_js_variable(ctx, std::forward<value_t>(value));
			if (!JS_IsException(jv)) {
				if (JS_SetProperty(ctx, reg->user_registry, atom, jv) < 0) {
					extract_exception(ctx);
				}
			} else {
				extract_exception(ctx);
			}
			JS_FreeAtom(ctx, atom);
		}

		template <typename callable_t>
		void set_systrap(callable_t&& hook) {
			auto guard = write_fence();
			JSContext* ctx = context;
			registry_t* reg = get_registry(ctx);
			JS_FreeValue(ctx, reg->systrap);
			reg->systrap = make_js_variable(ctx, std::forward<callable_t>(hook));
			if (JS_IsException(reg->systrap)) {
				extract_exception(ctx);
				reg->systrap = JS_UNDEFINED;
			}
		}

		void clear_systrap() {
			auto guard = write_fence();
			JSContext* ctx = context;
			registry_t* reg = find_registry(ctx);
			if (reg != nullptr) {
				JS_FreeValue(ctx, reg->systrap);
				reg->systrap = JS_UNDEFINED;
			}
		}

		// globalThis access
		template <typename value_t>
		optional_result_t<value_t> get_global(std::string_view key) {
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue global = JS_GetGlobalObject(ctx);
			JSAtom atom = JS_NewAtomLen(ctx, key.data() != nullptr ? key.data() : "", key.size());
			JSValue val = JS_GetProperty(ctx, global, atom);
			JS_FreeAtom(ctx, atom);
			JS_FreeValue(ctx, global);

			if (JS_IsException(val)) {
				return result_error_t(extract_exception(ctx));
			}
			if (!check_single_parameter<value_t>(ctx, val, false)) {
				JS_FreeValue(ctx, val);
				return result_error_t("unable to get variable.");
			}
			if constexpr (std::is_same_v<remove_cvref_t<value_t>, ref_t>) {
				return make_ref_owned(ctx, val);
			} else {
				value_t ret = get_variable<value_t>(ctx, val);
				JS_FreeValue(ctx, val);
				return ret;
			}
		}

		template <typename value_t, typename... envs_t>
		void set_global(std::string_view key, value_t&& value, envs_t&&... envs) {
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue global = JS_GetGlobalObject(ctx);
			JSAtom atom = JS_NewAtomLen(ctx, key.data() != nullptr ? key.data() : "", key.size());
			JSValue jv = make_js_variable(ctx, std::forward<value_t>(value), std::forward<envs_t>(envs)...);
			if (!JS_IsException(jv)) {
				if (JS_SetProperty(ctx, global, atom, jv) < 0) {
					extract_exception(ctx);
				}
			} else {
				extract_exception(ctx);
			}
			JS_FreeAtom(ctx, atom);
			JS_FreeValue(ctx, global);
		}

		template <auto ptr, typename type_t = void, typename value_type_t = decltype(ptr), typename... envs_t>
		void set_global(std::string_view key, envs_t&&... envs) {
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue global = JS_GetGlobalObject(ctx);
			std::string name(key);
			JSAtom atom = JS_NewAtomLen(ctx, name.data(), name.size());
			JSValue jv = make_js_callable<ptr, type_t>(ctx, name.c_str(), JS_UNDEFINED, std::forward<envs_t>(envs)...);
			if (!JS_IsException(jv)) {
				if (JS_SetProperty(ctx, global, atom, jv) < 0) {
					extract_exception(ctx);
				}
			} else {
				extract_exception(ctx);
			}
			JS_FreeAtom(ctx, atom);
			JS_FreeValue(ctx, global);
		}

		// set property on current target (ctor or plain object).
		// On a class ctor: member pointers bind onto prototype, static/values bind onto ctor.
		template <typename value_t, typename key_t, typename... envs_t>
		void set_current(key_t&& key, value_t&& value, envs_t&&... envs) {
			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));
			JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
			if (atom == JS_ATOM_NULL) {
				extract_exception(ctx);
				return;
			}
			JSValue jv = make_js_variable(ctx, std::forward<value_t>(value), std::forward<envs_t>(envs)...);
			if (!JS_IsException(jv)) {
				if (JS_SetProperty(ctx, current, atom, jv) < 0) {
					extract_exception(ctx);
				}
			} else {
				extract_exception(ctx);
			}
			JS_FreeAtom(ctx, atom);
		}

		template <auto ptr, typename type_t = void, typename ptr_type_t = decltype(ptr), typename key_t, typename... envs_t>
		void set_current(key_t&& key, envs_t&&... envs) {
			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));

			if constexpr (std::is_member_object_pointer_v<decltype(ptr)>) {
				check_matched_class_type<ptr, type_t>(ctx, current);
				registry_t* reg = get_registry(ctx);
				JSValue target = resolve_member_target(ctx, current);
				JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
				if (atom != JS_ATOM_NULL) {
					using member_traits_t = member_object_traits_t<decltype(ptr)>;
					using owner_t = std::conditional_t<std::is_void_v<type_t>, typename member_traits_t::owner, type_t>;
					JSValue getter = make_getter_magic_fn(ctx, &iris_quickjs_t::property_get_proxy<ptr, owner_t, ptr_type_t>, reg->object_class_id);
					JSValue setter = make_setter_magic_fn(ctx, &iris_quickjs_t::property_set_proxy<ptr, owner_t, ptr_type_t>, reg->object_class_id);
					if (JS_DefinePropertyGetSet(ctx, target, atom, getter, setter, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE) < 0) {
						extract_exception(ctx);
					}
					JS_FreeAtom(ctx, atom);
				} else {
					extract_exception(ctx);
				}
				JS_FreeValue(ctx, target);
			} else if constexpr (std::is_member_function_pointer_v<decltype(ptr)>) {
				check_matched_class_type<ptr, type_t>(ctx, current);
				JSValue target = resolve_member_target(ctx, current);
				JSAtom atom = to_atom(ctx, key);
				std::string name = key_to_string(key);
				if (atom != JS_ATOM_NULL) {
					JSValue fn = make_js_callable<ptr, type_t>(ctx, name.c_str(), JS_UNDEFINED, std::forward<envs_t>(envs)...);
					if (!JS_IsException(fn)) {
						if (JS_SetProperty(ctx, target, atom, fn) < 0) {
							extract_exception(ctx);
						}
					} else {
						extract_exception(ctx);
					}
					JS_FreeAtom(ctx, atom);
				} else {
					extract_exception(ctx);
				}
				JS_FreeValue(ctx, target);
			} else {
				JSAtom atom = to_atom(ctx, key);
				std::string name = key_to_string(key);
				if (atom != JS_ATOM_NULL) {
					JSValue fn = make_js_callable<ptr, type_t>(ctx, name.c_str(), JS_UNDEFINED, std::forward<envs_t>(envs)...);
					if (!JS_IsException(fn)) {
						if (JS_SetProperty(ctx, current, atom, fn) < 0) {
							extract_exception(ctx);
						}
					} else {
						extract_exception(ctx);
					}
					JS_FreeAtom(ctx, atom);
				} else {
					extract_exception(ctx);
				}
			}
		}

		// explicitly bind a free/static function or JSCFunction onto prototype (when current is a ctor)
		template <auto ptr, typename type_t = void, typename ptr_type_t = decltype(ptr), typename key_t, typename... envs_t>
		void set_current_method(key_t&& key, envs_t&&... envs) {
			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));
			check_matched_class_type<ptr, type_t>(ctx, current);
			JSValue target = resolve_member_target(ctx, current);
			JSAtom atom = to_atom(ctx, key);
			std::string name = key_to_string(key);
			if (atom != JS_ATOM_NULL) {
				JSValue fn = make_js_callable<ptr, type_t>(ctx, name.c_str(), JS_UNDEFINED, std::forward<envs_t>(envs)...);
				if (!JS_IsException(fn)) {
					if (JS_SetProperty(ctx, target, atom, fn) < 0) {
						extract_exception(ctx);
					}
				} else {
					extract_exception(ctx);
				}
				JS_FreeAtom(ctx, atom);
			} else {
				extract_exception(ctx);
			}
			JS_FreeValue(ctx, target);
		}

		// bind a member container as an in-place exotic proxy view (zero read-modify-write).
		// const members become read-only proxies; owner is anchored against GC via gc_mark.
		template <auto ptr, typename type_t = void, typename key_t, typename ptr_type_t = decltype(ptr)>
		void set_current_proxy(key_t&& key) {
			static_assert(std::is_member_object_pointer_v<decltype(ptr)>, "set_current_proxy only accepts member object pointers.");

			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));
			check_matched_class_type<ptr, type_t>(ctx, current);

			using traits_t = member_object_traits_t<decltype(ptr)>;
			using member_t = typename traits_t::value;
			constexpr bool has_setter = !std::is_const_v<member_t> && std::is_copy_assignable_v<std::remove_const_t<member_t>>;

			JSValue target = resolve_member_target(ctx, current);
			JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
			if (atom != JS_ATOM_NULL) {
				registry_t* reg = get_registry(ctx);
				JSValue gfn = make_getter_magic_fn(ctx, &iris_quickjs_t::property_proxy_get_proxy<ptr, type_t, ptr_type_t>, reg->object_class_id);
				JSValue sfn = JS_UNDEFINED;
				if constexpr (has_setter) {
					sfn = make_setter_magic_fn(ctx, &iris_quickjs_t::property_proxy_set_proxy<ptr, type_t, ptr_type_t>, reg->object_class_id);
				} else {
					sfn = JS_NewCFunction2(ctx, &iris_quickjs_t::property_readonly_set_proxy, "set", 1, JS_CFUNC_generic, 0);
				}
				if (JS_DefinePropertyGetSet(ctx, target, atom, gfn, sfn, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE) < 0) {
					extract_exception(ctx);
				}
				JS_FreeAtom(ctx, atom);
			} else {
				extract_exception(ctx);
			}
			JS_FreeValue(ctx, target);
		}

		// bind a computed property (getter + optional setter) via native JS_DefinePropertyGetSet
		template <auto getter, auto setter = nullptr, typename type_t = void, typename key_t, typename getter_type_t = decltype(getter), typename setter_type_t = decltype(setter)>
		void set_current_prop(key_t&& key) {
			static_assert(std::is_member_function_pointer_v<decltype(getter)> || (std::is_pointer_v<decltype(getter)> && std::is_function_v<std::remove_pointer_t<decltype(getter)>>),
				"A property getter must be a member or free function pointer.");

			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));
			check_matched_class_type<getter, type_t>(ctx, current);

			JSValue target = resolve_member_target(ctx, current);
			JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
			if (atom != JS_ATOM_NULL) {
				registry_t* reg = get_registry(ctx);
				JSValue gfn = make_getter_magic_fn(ctx, &iris_quickjs_t::property_custom_get_proxy<getter, type_t, getter_type_t>, reg->object_class_id);
				JSValue sfn = JS_UNDEFINED;
				if constexpr (setter != nullptr) {
					static_assert(std::is_member_function_pointer_v<decltype(setter)> || (std::is_pointer_v<decltype(setter)> && std::is_function_v<std::remove_pointer_t<decltype(setter)>>),
						"A property setter must be a member or free function pointer.");
					check_matched_class_type<setter, type_t>(ctx, current);
					sfn = make_setter_magic_fn(ctx, &iris_quickjs_t::property_custom_set_proxy<setter, type_t, setter_type_t>, reg->object_class_id);
				} else {
					sfn = JS_NewCFunction2(ctx, &iris_quickjs_t::property_readonly_set_proxy, "set", 1, JS_CFUNC_generic, 0);
				}

				if (JS_DefinePropertyGetSet(ctx, target, atom, gfn, sfn, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE) < 0) {
					extract_exception(ctx);
				}
				JS_FreeAtom(ctx, atom);
			} else {
				extract_exception(ctx);
			}
			JS_FreeValue(ctx, target);
		}

		// functor form of set_current_prop
		template <typename key_t, typename getter_t>
		void set_current_prop(key_t&& key, getter_t&& getter) {
			set_current_prop_functor_internal(std::forward<key_t>(key), std::forward<getter_t>(getter));
		}

		template <typename key_t, typename getter_t, typename setter_t>
		void set_current_prop(key_t&& key, getter_t&& getter, setter_t&& setter) {
			set_current_prop_functor_internal(std::forward<key_t>(key), std::forward<getter_t>(getter), std::forward<setter_t>(setter));
		}

		// bind constructor for both `new Type(...)` and `Type.<key>(...)`
		template <auto ptr, typename key_t, typename... envs_t>
		void set_current_new(key_t&& key, envs_t&&... envs) {
			set_current_new_internal<ptr>(ptr, std::forward<key_t>(key), std::forward<envs_t>(envs)...);
		}

		// bind overloaded method/function (chaining onto previous function via func_data[0])
		template <auto ptr, typename type_t = void, typename ptr_type_t = decltype(ptr), typename key_t, typename... envs_t>
		void set_current_overload(key_t&& key, envs_t&&... envs) {
			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));

			JSValue target = JS_UNDEFINED;
			if constexpr (std::is_member_function_pointer_v<decltype(ptr)>) {
				check_matched_class_type<ptr, type_t>(ctx, current);
				target = resolve_member_target(ctx, current);
			} else {
				target = JS_DupValue(ctx, current);
			}

			JSAtom atom = to_atom(ctx, key);
			std::string name = key_to_string(key);
			if (atom != JS_ATOM_NULL) {
				JSValue prev = JS_GetProperty(ctx, target, atom);
				if (JS_IsException(prev)) {
					extract_exception(ctx);
					prev = JS_UNDEFINED;
				}
				JSValue fn = make_js_callable<ptr, type_t>(ctx, name.c_str(), prev, std::forward<envs_t>(envs)...);
				JS_FreeValue(ctx, prev);

				if (!JS_IsException(fn)) {
					if (JS_SetProperty(ctx, target, atom, fn) < 0) {
						extract_exception(ctx);
					}
				} else {
					extract_exception(ctx);
				}
				JS_FreeAtom(ctx, atom);
			} else {
				extract_exception(ctx);
			}

			JS_FreeValue(ctx, target);
		}

		template <typename value_t, typename key_t>
		value_t get_current(key_t&& key) {
			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));
			JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
			if (atom == JS_ATOM_NULL) {
				extract_exception(ctx);
				return value_t();
			}
			JSValue prop = JS_GetProperty(ctx, current, atom);
			JS_FreeAtom(ctx, atom);
			if (JS_IsException(prop)) {
				extract_exception(ctx);
				return value_t();
			}
			if constexpr (std::is_same_v<remove_cvref_t<value_t>, ref_t>) {
				return make_ref_owned(ctx, prop);
			} else {
				value_t ret = get_variable<value_t>(ctx, prop);
				JS_FreeValue(ctx, prop);
				return ret;
			}
		}

		// execute op with target bound as `current`
		template <typename value_t, typename operation_t>
		bool with(value_t&& value, operation_t&& op) {
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue target = make_js_variable(ctx, std::forward<value_t>(value));
			if (JS_IsException(target)) {
				extract_exception(ctx);
				return false;
			}
			bool ok = JS_IsObject(target);
			if (ok) {
				op(iris_quickjs_t(ctx, target));
			}
			JS_FreeValue(ctx, target);
			return ok;
		}

		// call a JS function or compiled bytecode (from load())
		template <typename return_t, typename callable_t, typename... args_t>
		optional_result_t<return_t> call(callable_t&& callable, args_t&&... args) {
			return call_with_this<return_t>(std::forward<callable_t>(callable), JS_UNDEFINED, std::forward<args_t>(args)...);
		}

		// call a JS method bound to `this_obj` (callable may be a ref_t function or string method name)
		template <typename return_t, typename obj_t, typename method_t, typename... args_t>
		optional_result_t<return_t> call_method(obj_t&& this_obj, method_t&& method, args_t&&... args) {
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue self = make_js_variable(ctx, std::forward<obj_t>(this_obj));
			if (JS_IsException(self)) {
				return result_error_t(extract_exception(ctx));
			}

			JSValue fn = JS_UNDEFINED;
			if constexpr (std::is_convertible_v<method_t, std::string_view>) {
				std::string_view name = method;
				JSAtom atom = JS_NewAtomLen(ctx, name.data() != nullptr ? name.data() : "", name.size());
				fn = JS_GetProperty(ctx, self, atom);
				JS_FreeAtom(ctx, atom);
			} else {
				fn = make_js_variable(ctx, std::forward<method_t>(method));
			}

			if (JS_IsException(fn)) {
				JS_FreeValue(ctx, self);
				return result_error_t(extract_exception(ctx));
			}

			auto res = call_internal<return_t>(ctx, fn, self, std::forward<args_t>(args)...);
			JS_FreeValue(ctx, fn);
			JS_FreeValue(ctx, self);
			return res;
		}

		// invoke a C++ function/method/functor directly from a raw JSCFunction callback
		template <typename function_t>
		static JSValue forward(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, function_t&& ptr) {
			if constexpr (std::is_convertible_v<function_t, JSValue (*)(JSContext*, JSValueConst, int, JSValueConst*)> ||
				std::is_convertible_v<function_t, JSValue (*)(JSContext*, JSValueConst, int, JSValueConst*) noexcept>) {
				return ptr(ctx, this_val, argc, argv);
			} else if constexpr (std::is_member_function_pointer_v<remove_cvref_t<function_t>>) {
				return forward_method(ctx, this_val, argc, argv, ptr);
			} else if constexpr (std::is_pointer_v<remove_cvref_t<function_t>> && std::is_function_v<std::remove_pointer_t<remove_cvref_t<function_t>>>) {
				return forward_function(ctx, this_val, argc, argv, ptr);
			} else {
				using fn_val_t = remove_cvref_t<function_t>;
				return forward_functor(ctx, this_val, argc, argv, std::forward<function_t>(ptr), &fn_val_t::operator ());
			}
		}

		// serialize a JS value (objects, arrays, cycles, pure bytecode) via JS_WriteObject
		template <typename value_t>
		optional_result_t<std::string> encode(value_t&& value, int flags = JS_WRITE_OBJ_REFERENCE | JS_WRITE_OBJ_BYTECODE) {
			auto guard = write_fence();
			JSContext* ctx = context;
			stack_top_guard_t st_guard(ctx);
			JSValue val = make_js_variable(ctx, std::forward<value_t>(value));
			if (JS_IsException(val)) {
				return result_error_t(extract_exception(ctx));
			}
			size_t size = 0;
			uint8_t* buf = JS_WriteObject(ctx, &size, val, flags);
			JS_FreeValue(ctx, val);
			if (buf == nullptr) {
				return result_error_t(extract_exception(ctx));
			}
			std::string out(reinterpret_cast<const char*>(buf), size);
			js_free(ctx, buf);
			return out;
		}

		// deserialize bytes produced by encode() via JS_ReadObject
		template <typename return_t = ref_t>
		optional_result_t<return_t> decode(std::string_view bytes, int flags = JS_READ_OBJ_REFERENCE | JS_READ_OBJ_BYTECODE) {
			auto guard = write_fence();
			JSContext* ctx = context;
			stack_top_guard_t st_guard(ctx);
			JSValue val = JS_ReadObject(ctx, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), flags);
			if (JS_IsException(val)) {
				return result_error_t(extract_exception(ctx));
			}
			if constexpr (std::is_void_v<return_t>) {
				JS_FreeValue(ctx, val);
				return {};
			} else if constexpr (std::is_same_v<remove_cvref_t<return_t>, ref_t>) {
				return make_ref_owned(ctx, val);
			} else {
				return_t ret = get_variable<return_t>(ctx, val);
				JS_FreeValue(ctx, val);
				return ret;
			}
		}

		// transfer a value to another JSRuntime/JSContext (supports primitives, ArrayBuffer/TypedArray,
		// arrays, plain objects with cycles, and registered C++ objects via copy/move/view)
		static constexpr int cross_transfer_max_depth = 64;

		template <bool move, typename value_t>
		ref_t cross_transfer_variable(iris_quickjs_t& target, value_t&& value) {
			auto guard = write_fence();
			JSContext* src_ctx = context;
			JSContext* dst_ctx = target.get_context();
			stack_top_guard_t src_st(src_ctx);
			stack_top_guard_t dst_st(dst_ctx);
			JSValue src_val = make_js_variable(src_ctx, std::forward<value_t>(value));
			if (JS_IsException(src_val)) {
				extract_exception(src_ctx);
				return ref_t();
			}

			std::unordered_map<void*, JSValue> seen;
			JSValue dst_val = cross_transfer_internal<move>(src_ctx, dst_ctx, src_val, seen, 0);
			for (auto& kv : seen) {
				JS_FreeValue(dst_ctx, kv.second);
			}
			JS_FreeValue(src_ctx, src_val);

			if (JS_IsException(dst_val)) {
				extract_exception(dst_ctx);
				return ref_t();
			}
			return make_ref_owned(dst_ctx, dst_val);
		}

		// check / extract helpers for custom traits
		template <typename value_t>
		bool check_value(JSValueConst val) const {
			return check_single_parameter<value_t>(context, val, false);
		}

		template <typename value_t>
		value_t extract_value(JSValueConst val) const {
			return get_variable<value_t, true>(context, val);
		}

	protected:
		struct object_header_t;

		struct object_vtable_t {
			void (*finalize)(JSRuntime* rt, JSValueConst val, object_header_t* hdr) noexcept = nullptr;
			void (*gc_mark)(JSRuntime* rt, JSValueConst val, object_header_t* hdr, JS_MarkFunc* mark_func) noexcept = nullptr;
			void* (*extract)(JSContext* ctx, JSValueConst val, object_header_t* hdr) = nullptr;
			JSValue (*copy_construct)(JSContext* dst_ctx, const void* src_obj, JSValueConst dst_ctor) = nullptr;
			JSValue (*move_construct)(JSContext* dst_ctx, void* src_obj, JSValueConst dst_ctor) = nullptr;
			JSValue (*view_construct)(JSContext* dst_ctx, JSContext* src_ctx, JSValueConst src_val, JSValueConst dst_ctor) = nullptr;
			const JSClassExoticMethods* exotic = nullptr;
		};

		struct object_header_t {
			static constexpr uint64_t magic_value = 0x49524953514A5331ULL;
			uint64_t magic = magic_value;
			const void* type_hash = nullptr;
			const void* base_hash = nullptr;
			const object_vtable_t* vtable = nullptr;
			void* instance = nullptr;
			JSClassID ctor_class_id = JS_INVALID_CLASS_ID;
			bool is_view = false;
		};

		struct ctor_data_t {
			static constexpr uint64_t magic_value = 0x4952495343544F52ULL;
			uint64_t magic = magic_value;
			const void* type_hash = nullptr;
			const void* base_hash = nullptr;
			const char* type_name = nullptr;
			const object_vtable_t* vtable = nullptr;
			JSClassID ctor_class_id = JS_INVALID_CLASS_ID;
			JSValue new_handler = JS_UNDEFINED;
		};

		static JSValue make_getter_magic_fn(JSContext* ctx, JSValue (*fn)(JSContext*, JSValueConst, int), JSClassID cid) {
			JSCFunctionType ft;
			ft.getter_magic = fn;
			return JS_NewCFunction2(ctx, ft.generic, "get", 0, JS_CFUNC_getter_magic, static_cast<int>(cid));
		}

		static JSValue make_setter_magic_fn(JSContext* ctx, JSValue (*fn)(JSContext*, JSValueConst, JSValueConst, int), JSClassID cid) {
			JSCFunctionType ft;
			ft.setter_magic = fn;
			return JS_NewCFunction2(ctx, ft.generic, "set", 1, JS_CFUNC_setter_magic, static_cast<int>(cid));
		}

		struct pending_promise_t {
			JSValue resolve = JS_UNDEFINED;
			JSValue reject = JS_UNDEFINED;
			void* self = nullptr;
			void (*method_end)(JSContext*, void*) noexcept = nullptr;

			void invoke_method_end(JSContext* ctx) noexcept {
				if (method_end != nullptr) {
					auto fn = std::exchange(method_end, nullptr);
					fn(ctx, self);
				}
			}
		};

		struct registry_t {
			JSClassID registry_class_id = JS_INVALID_CLASS_ID;
			JSClassID ctor_class_id = JS_INVALID_CLASS_ID;
			JSClassID object_class_id = JS_INVALID_CLASS_ID;
			JSClassID exotic_class_id = JS_INVALID_CLASS_ID;
			std::shared_ptr<std::atomic<bool>> vm_alive = std::make_shared<std::atomic<bool>>(true);
			std::shared_ptr<local_cache_t> local_cache = std::make_shared<local_cache_t>();
			std::unordered_map<const void*, JSValue> types_by_hash;
			std::unordered_map<std::string, JSValue> types_by_name;
			std::unordered_map<uint64_t, pending_promise_t> pending_promises;
			uint64_t next_promise_id = 1;
			JSValue user_registry = JS_UNDEFINED;
			JSValue systrap = JS_UNDEFINED;
		};

		// Refresh QuickJS stack_top on outermost C++ -> JS entry (or cross-runtime nesting)
		// using zero-allocation thread-local tracking so M:N warps can migrate across OS threads
		// without paying find_registry() lookup overhead on every call().
		struct stack_top_guard_t {
			JSRuntime* prev_rt = nullptr;
			bool active = false;

			explicit stack_top_guard_t(JSContext* ctx) noexcept {
				if (ctx != nullptr) {
					JSRuntime* rt = JS_GetRuntime(ctx);
					auto& depth = tls_depth();
					auto& cur_rt = tls_rt();
					prev_rt = cur_rt;
					if (depth++ == 0 || cur_rt != rt) {
						JS_UpdateStackTop(rt);
						cur_rt = rt;
					}
					active = true;
				}
			}

			~stack_top_guard_t() noexcept {
				if (active) {
					auto& depth = tls_depth();
					auto& cur_rt = tls_rt();
					if (--depth == 0) {
						cur_rt = nullptr;
					} else {
						cur_rt = prev_rt;
					}
				}
			}

			static int& tls_depth() noexcept {
				static thread_local int depth = 0;
				return depth;
			}

			static JSRuntime*& tls_rt() noexcept {
				static thread_local JSRuntime* rt = nullptr;
				return rt;
			}

			stack_top_guard_t(const stack_top_guard_t&) = delete;
			stack_top_guard_t& operator = (const stack_top_guard_t&) = delete;
		};

		static ref_t make_ref_owned(JSContext* ctx, JSValue v) noexcept {
#if IRIS_DEBUG
			return ref_t(v, ctx != nullptr ? JS_GetRuntime(ctx) : nullptr);
#else
			(void)ctx;
			return ref_t(v);
#endif
		}

		template <typename type_t>
		static reftype_t<type_t> make_reftype_owned(JSContext* ctx, JSValue v) noexcept {
#if IRIS_DEBUG
			return reftype_t<type_t>(v, ctx != nullptr ? JS_GetRuntime(ctx) : nullptr);
#else
			(void)ctx;
			return reftype_t<type_t>(v);
#endif
		}

		template <typename type_t>
		static refptr_t<type_t> make_refptr_owned(JSContext* ctx, JSValue v, type_t* ptr) noexcept {
#if IRIS_DEBUG
			return refptr_t<type_t>(v, ptr, ctx != nullptr ? JS_GetRuntime(ctx) : nullptr);
#else
			(void)ctx;
			return refptr_t<type_t>(v, ptr);
#endif
		}

		static void deref(JSContext* ctx, ref_t&& r) noexcept {
			if (!JS_IsUninitialized(r.value)) {
				r.check_runtime(ctx);
				if (ctx != nullptr) {
					JS_FreeValue(ctx, r.value);
				}
				r.value = JS_UNINITIALIZED;
#if IRIS_DEBUG
				r.owner_rt = nullptr;
#endif
			}
		}

		// --- Hidden non-invasive registry class callbacks ---
		static void registry_finalizer(JSRuntime* rt, JSValueConst val) {
			JSClassID cid = JS_GetClassID(val);
			registry_t* reg = static_cast<registry_t*>(JS_GetOpaque(val, cid));
			if (reg == nullptr) {
				return;
			}
			JS_SetOpaque(val, nullptr);

			if (reg->vm_alive) {
				reg->vm_alive->store(false, std::memory_order_release);
			}
			if (reg->local_cache) {
				reg->local_cache->alive = false;
				reg->local_cache->views.clear();
			}

			for (auto& kv : reg->types_by_hash) {
				JS_FreeValueRT(rt, kv.second);
			}
			reg->types_by_hash.clear();

			for (auto& kv : reg->types_by_name) {
				JS_FreeValueRT(rt, kv.second);
			}
			reg->types_by_name.clear();

			for (auto& kv : reg->pending_promises) {
				JS_FreeValueRT(rt, kv.second.resolve);
				JS_FreeValueRT(rt, kv.second.reject);
			}
			reg->pending_promises.clear();

			JS_FreeValueRT(rt, reg->user_registry);
			JS_FreeValueRT(rt, reg->systrap);
			delete reg;
		}

		static void registry_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
			JSClassID cid = JS_GetClassID(val);
			registry_t* reg = static_cast<registry_t*>(JS_GetOpaque(val, cid));
			if (reg == nullptr) {
				return;
			}
			for (auto& kv : reg->types_by_hash) {
				JS_MarkValue(rt, kv.second, mark_func);
			}
			for (auto& kv : reg->types_by_name) {
				JS_MarkValue(rt, kv.second, mark_func);
			}
			for (auto& kv : reg->pending_promises) {
				JS_MarkValue(rt, kv.second.resolve, mark_func);
				JS_MarkValue(rt, kv.second.reject, mark_func);
			}
			JS_MarkValue(rt, reg->user_registry, mark_func);
			JS_MarkValue(rt, reg->systrap, mark_func);
		}

		// --- Constructor class callbacks ---
		static void ctor_finalizer(JSRuntime* rt, JSValueConst val) {
			JSClassID cid = JS_GetClassID(val);
			ctor_data_t* cd = static_cast<ctor_data_t*>(JS_GetOpaque(val, cid));
			if (cd != nullptr) {
				JS_SetOpaque(val, nullptr);
				JS_FreeValueRT(rt, cd->new_handler);
				delete cd;
			}
		}

		static void ctor_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
			JSClassID cid = JS_GetClassID(val);
			ctor_data_t* cd = static_cast<ctor_data_t*>(JS_GetOpaque(val, cid));
			if (cd != nullptr) {
				JS_MarkValue(rt, cd->new_handler, mark_func);
			}
		}

		static JSValue ctor_call(JSContext* ctx, JSValueConst func_obj, JSValueConst this_val, int argc, JSValueConst* argv, int flags) {
			(void)this_val;
			(void)flags;
			JSClassID cid = JS_GetClassID(func_obj);
			ctor_data_t* cd = static_cast<ctor_data_t*>(JS_GetOpaque(func_obj, cid));
			if (cd == nullptr || JS_IsUndefined(cd->new_handler)) {
				return throw_type_error(ctx, "error.new", "Type %s is not constructible.\n", cd != nullptr && cd->type_name != nullptr ? cd->type_name : "(unknown)");
			}
			return JS_Call(ctx, cd->new_handler, func_obj, argc, argv);
		}

		// --- Managed C++ object class callbacks ---
		static void object_finalizer(JSRuntime* rt, JSValueConst val) {
			JSClassID cid = JS_GetClassID(val);
			object_header_t* hdr = static_cast<object_header_t*>(JS_GetOpaque(val, cid));
			if (hdr != nullptr) {
				JS_SetOpaque(val, nullptr);
				if (hdr->vtable != nullptr && hdr->vtable->finalize != nullptr) {
					hdr->vtable->finalize(rt, val, hdr);
				}
				js_free_rt(rt, hdr);
			}
		}

		static void object_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
			JSClassID cid = JS_GetClassID(val);
			object_header_t* hdr = static_cast<object_header_t*>(JS_GetOpaque(val, cid));
			if (hdr != nullptr && hdr->vtable != nullptr && hdr->vtable->gc_mark != nullptr) {
				hdr->vtable->gc_mark(rt, val, hdr, mark_func);
			}
		}

		// --- Exotic class dispatchers (used by proxy_view_t) ---
		// Entering these callbacks guarantees `obj` belongs to iris's exotic_class_id,
		// so direct JS_GetOpaque avoids find_registry() completely.
		static object_header_t* get_exotic_header_direct(JSValueConst obj) noexcept {
			object_header_t* hdr = static_cast<object_header_t*>(JS_GetOpaque(obj, JS_GetClassID(obj)));
			return (hdr != nullptr && hdr->magic == object_header_t::magic_value) ? hdr : nullptr;
		}

		static int exotic_get_own_property(JSContext* ctx, JSPropertyDescriptor* desc, JSValueConst obj, JSAtom prop) {
			object_header_t* hdr = get_exotic_header_direct(obj);
			if (hdr != nullptr && hdr->vtable != nullptr && hdr->vtable->exotic != nullptr && hdr->vtable->exotic->get_own_property != nullptr) {
				return hdr->vtable->exotic->get_own_property(ctx, desc, obj, prop);
			}
			return 0;
		}

		static int exotic_get_own_property_names(JSContext* ctx, JSPropertyEnum** ptab, uint32_t* plen, JSValueConst obj) {
			object_header_t* hdr = get_exotic_header_direct(obj);
			if (hdr != nullptr && hdr->vtable != nullptr && hdr->vtable->exotic != nullptr && hdr->vtable->exotic->get_own_property_names != nullptr) {
				return hdr->vtable->exotic->get_own_property_names(ctx, ptab, plen, obj);
			}
			*ptab = nullptr;
			*plen = 0;
			return 0;
		}

		static int exotic_delete_property(JSContext* ctx, JSValueConst obj, JSAtom prop) {
			object_header_t* hdr = get_exotic_header_direct(obj);
			if (hdr != nullptr && hdr->vtable != nullptr && hdr->vtable->exotic != nullptr && hdr->vtable->exotic->delete_property != nullptr) {
				return hdr->vtable->exotic->delete_property(ctx, obj, prop);
			}
			return 0;
		}

		static int exotic_has_property(JSContext* ctx, JSValueConst obj, JSAtom atom) {
			object_header_t* hdr = get_exotic_header_direct(obj);
			if (hdr != nullptr && hdr->vtable != nullptr && hdr->vtable->exotic != nullptr && hdr->vtable->exotic->has_property != nullptr) {
				return hdr->vtable->exotic->has_property(ctx, obj, atom);
			}
			JSValue proto = JS_GetPrototype(ctx, obj);
			int has = JS_IsObject(proto) ? JS_HasProperty(ctx, proto, atom) : 0;
			JS_FreeValue(ctx, proto);
			return has;
		}

		static JSValue exotic_get_property(JSContext* ctx, JSValueConst obj, JSAtom atom, JSValueConst receiver) {
			object_header_t* hdr = get_exotic_header_direct(obj);
			if (hdr != nullptr && hdr->vtable != nullptr && hdr->vtable->exotic != nullptr && hdr->vtable->exotic->get_property != nullptr) {
				return hdr->vtable->exotic->get_property(ctx, obj, atom, receiver);
			}
			JSValue proto = JS_GetPrototype(ctx, obj);
			JSValue ret = JS_IsObject(proto) ? JS_GetProperty(ctx, proto, atom) : JS_UNDEFINED;
			JS_FreeValue(ctx, proto);
			return ret;
		}

		static int exotic_set_property(JSContext* ctx, JSValueConst obj, JSAtom atom, JSValueConst value, JSValueConst receiver, int flags) {
			object_header_t* hdr = get_exotic_header_direct(obj);
			if (hdr != nullptr && hdr->vtable != nullptr && hdr->vtable->exotic != nullptr && hdr->vtable->exotic->set_property != nullptr) {
				return hdr->vtable->exotic->set_property(ctx, obj, atom, value, receiver, flags);
			}
			return -1;
		}

		static JSAtom get_registry_symbol_atom(JSContext* ctx) {
			JSValue sym = JS_NewSymbol(ctx, "__iris_quickjs_registry__", true);
			if (JS_IsException(sym)) {
				extract_exception(ctx);
				return JS_ATOM_NULL;
			}
			JSAtom atom = JS_ValueToAtom(ctx, sym);
			JS_FreeValue(ctx, sym);
			return atom;
		}

		static registry_t* find_registry(JSContext* ctx) {
			if (ctx == nullptr) {
				return nullptr;
			}
			JSAtom atom = get_registry_symbol_atom(ctx);
			if (atom == JS_ATOM_NULL) {
				return nullptr;
			}
			JSValue global = JS_GetGlobalObject(ctx);
			JSValue reg_obj = JS_GetProperty(ctx, global, atom);
			JS_FreeAtom(ctx, atom);
			JS_FreeValue(ctx, global);

			registry_t* result = nullptr;
			if (JS_IsObject(reg_obj)) {
				JSClassID cid = JS_GetClassID(reg_obj);
				if (cid != JS_INVALID_CLASS_ID) {
					JSValue proto = JS_GetClassProto(ctx, cid);
					if (JS_IsStrictEqual(ctx, proto, reg_obj)) {
						result = static_cast<registry_t*>(JS_GetOpaque(reg_obj, cid));
					}
					JS_FreeValue(ctx, proto);
				}
			} else if (JS_IsException(reg_obj)) {
				extract_exception(ctx);
			}
			JS_FreeValue(ctx, reg_obj);
			return result;
		}

		static registry_t* get_registry(JSContext* ctx) {
			registry_t* existing = find_registry(ctx);
			if (existing != nullptr) {
				return existing;
			}

			JSRuntime* rt = JS_GetRuntime(ctx);
			registry_t* reg = new registry_t();

			static const JSClassDef registry_def = {
				"IrisQuickJSRegistry",
				&iris_quickjs_t::registry_finalizer,
				&iris_quickjs_t::registry_gc_mark,
				nullptr,
				nullptr
			};
			static const JSClassDef ctor_def = {
				"IrisQuickJSConstructor",
				&iris_quickjs_t::ctor_finalizer,
				&iris_quickjs_t::ctor_gc_mark,
				&iris_quickjs_t::ctor_call,
				nullptr
			};
			static JSClassExoticMethods exotic_methods = {
				&iris_quickjs_t::exotic_get_own_property,
				&iris_quickjs_t::exotic_get_own_property_names,
				&iris_quickjs_t::exotic_delete_property,
				nullptr,
				&iris_quickjs_t::exotic_has_property,
				&iris_quickjs_t::exotic_get_property,
				&iris_quickjs_t::exotic_set_property
			};
			static const JSClassDef object_def = {
				"IrisQuickJSObject",
				&iris_quickjs_t::object_finalizer,
				&iris_quickjs_t::object_gc_mark,
				nullptr,
				nullptr
			};
			static const JSClassDef exotic_def = {
				"IrisQuickJSExoticObject",
				&iris_quickjs_t::object_finalizer,
				&iris_quickjs_t::object_gc_mark,
				nullptr,
				&exotic_methods
			};

			JS_NewClassID(rt, &reg->registry_class_id);
			JS_NewClass(rt, reg->registry_class_id, &registry_def);

			JS_NewClassID(rt, &reg->ctor_class_id);
			JS_NewClass(rt, reg->ctor_class_id, &ctor_def);

			JS_NewClassID(rt, &reg->object_class_id);
			JS_NewClass(rt, reg->object_class_id, &object_def);

			JS_NewClassID(rt, &reg->exotic_class_id);
			JS_NewClass(rt, reg->exotic_class_id, &exotic_def);

			reg->user_registry = JS_NewObjectProto(ctx, JS_NULL);

			JSValue reg_obj = JS_NewObjectProtoClass(ctx, JS_NULL, reg->registry_class_id);
			JS_SetOpaque(reg_obj, reg);
			JS_SetClassProto(ctx, reg->registry_class_id, JS_DupValue(ctx, reg_obj));

			JSAtom atom = get_registry_symbol_atom(ctx);
			JSValue global = JS_GetGlobalObject(ctx);
			JS_DefinePropertyValue(ctx, global, atom, reg_obj, 0);
			JS_FreeAtom(ctx, atom);
			JS_FreeValue(ctx, global);

			return reg;
		}

		static bool is_ctor_object(JSContext* ctx, JSValueConst val) {
			if (!JS_IsObject(val)) {
				return false;
			}
			registry_t* reg = find_registry(ctx);
			return reg != nullptr && JS_GetClassID(val) == reg->ctor_class_id;
		}

		static ctor_data_t* get_ctor_data(JSContext* ctx, JSValueConst val) {
			if (!is_ctor_object(ctx, val)) {
				return nullptr;
			}
			ctor_data_t* cd = static_cast<ctor_data_t*>(JS_GetOpaque(val, JS_GetClassID(val)));
			return (cd != nullptr && cd->magic == ctor_data_t::magic_value) ? cd : nullptr;
		}

		static object_header_t* get_object_header(JSContext* ctx, JSValueConst val) {
			if (!JS_IsObject(val)) {
				return nullptr;
			}
			registry_t* reg = find_registry(ctx);
			if (reg == nullptr) {
				return nullptr;
			}
			JSClassID cid = JS_GetClassID(val);
			if (cid != reg->object_class_id && (reg->exotic_class_id == JS_INVALID_CLASS_ID || cid != reg->exotic_class_id)) {
				return nullptr;
			}
			object_header_t* hdr = static_cast<object_header_t*>(JS_GetOpaque(val, cid));
			return (hdr != nullptr && hdr->magic == object_header_t::magic_value) ? hdr : nullptr;
		}

		// Zero-lookup fast path when object_class_id was cached in callback `magic`.
		static object_header_t* get_object_header_fast(JSContext* ctx, JSValueConst val, JSClassID known_cid) noexcept {
			if (!JS_IsObject(val)) {
				return nullptr;
			}
			if (known_cid != JS_INVALID_CLASS_ID) {
				object_header_t* hdr = static_cast<object_header_t*>(JS_GetOpaque(val, known_cid));
				if (hdr != nullptr && hdr->magic == object_header_t::magic_value) {
					return hdr;
				}
				return get_object_header(ctx, val);
			}
			return get_object_header(ctx, val);
		}

		// return owned JSValue for the target object where member functions/properties should be attached:
		// if `cur` is a registered class constructor, returns its `prototype`; otherwise dups `cur`.
		static JSValue resolve_member_target(JSContext* ctx, JSValueConst cur) {
			if (is_ctor_object(ctx, cur)) {
				JSValue proto = JS_GetPropertyStr(ctx, cur, "prototype");
				if (JS_IsObject(proto)) {
					return proto;
				}
				JS_FreeValue(ctx, proto);
			}
			return JS_DupValue(ctx, cur);
		}

		// --- Per-type object vtable ---
		template <typename type_t>
		static void typed_finalize(JSRuntime* rt, JSValueConst val, object_header_t* hdr) noexcept {
			if (hdr->is_view) {
				if constexpr (has_js_view_finalize<type_t>::value) {
					iris_quickjs_traits_t<type_t>::type::js_view_finalize(rt, val, static_cast<type_t**>(hdr->instance));
				}
			} else {
				type_t* p = static_cast<type_t*>(hdr->instance);
				if (p != nullptr) {
					if constexpr (has_js_finalize<type_t>::value) {
						iris_quickjs_traits_t<type_t>::type::js_finalize(rt, val, p);
					}
					p->~type_t();
				}
			}
		}

		template <typename type_t>
		static void typed_gc_mark(JSRuntime* rt, JSValueConst val, object_header_t* hdr, JS_MarkFunc* mark_func) noexcept {
			(void)val;
			if constexpr (has_js_gc_mark<type_t>::value) {
				if (!hdr->is_view) {
					type_t* p = static_cast<type_t*>(hdr->instance);
					if (p != nullptr) {
						iris_quickjs_traits_t<type_t>::type::js_gc_mark(rt, p, mark_func);
					}
				}
			} else {
				(void)rt;
				(void)hdr;
				(void)mark_func;
			}
		}

		template <typename type_t>
		static void* typed_extract(JSContext* ctx, JSValueConst val, object_header_t* hdr) {
			if (hdr->is_view) {
				type_t** pp = static_cast<type_t**>(hdr->instance);
				if constexpr (has_js_view_extract<type_t>::value) {
					return static_cast<void*>(iris_quickjs_traits_t<type_t>::type::js_view_extract(iris_quickjs_t(ctx), val, pp));
				} else {
					return static_cast<void*>(*pp);
				}
			} else {
				return hdr->instance;
			}
		}

		template <typename type_t>
		static JSValue typed_copy_construct(JSContext* dst_ctx, const void* src_obj, JSValueConst dst_ctor) {
			if constexpr (std::is_copy_constructible_v<type_t>) {
				return native_make_object_with_ctor<type_t>(dst_ctx, dst_ctor, nullptr, *static_cast<const type_t*>(src_obj));
			} else {
				(void)dst_ctx;
				(void)src_obj;
				(void)dst_ctor;
				return JS_UNDEFINED;
			}
		}

		template <typename type_t>
		static JSValue typed_move_construct(JSContext* dst_ctx, void* src_obj, JSValueConst dst_ctor) {
			if constexpr (std::is_move_constructible_v<type_t>) {
				return native_make_object_with_ctor<type_t>(dst_ctx, dst_ctor, nullptr, std::move(*static_cast<type_t*>(src_obj)));
			} else {
				(void)dst_ctx;
				(void)src_obj;
				(void)dst_ctor;
				return JS_UNDEFINED;
			}
		}

		template <typename type_t>
		static JSValue typed_view_construct(JSContext* dst_ctx, JSContext* src_ctx, JSValueConst src_val, JSValueConst dst_ctor) {
			type_t* src = extract_object_ptr<type_t>(src_ctx, src_val);
			if (src == nullptr) {
				return JS_NULL;
			}
			return native_make_object_view_with_ctor<type_t>(dst_ctx, dst_ctor, src);
		}

		template <typename type_t, typename = void>
		struct has_js_exotic_methods : std::false_type {};

		template <typename type_t>
		struct has_js_exotic_methods<type_t, iris_void_t<decltype(iris_quickjs_traits_t<type_t>::type::js_exotic_methods())>> : std::true_type {};

		template <typename type_t>
		static const JSClassExoticMethods* get_exotic_methods() noexcept {
			if constexpr (has_js_exotic_methods<type_t>::value) {
				return iris_quickjs_traits_t<type_t>::type::js_exotic_methods();
			} else {
				return nullptr;
			}
		}

		template <typename type_t>
		static const object_vtable_t& get_object_vtable() noexcept {
			static const object_vtable_t vtable = {
				&typed_finalize<type_t>,
				&typed_gc_mark<type_t>,
				&typed_extract<type_t>,
				&typed_copy_construct<type_t>,
				&typed_move_construct<type_t>,
				&typed_view_construct<type_t>,
				get_exotic_methods<type_t>()
			};
			return vtable;
		}

		// --- Object allocation helpers (single js_malloc for header + aligned payload) ---
		template <typename type_t, typename... args_t>
		static JSValue native_make_object_with_ctor(JSContext* ctx, JSValueConst ctor, type_t** out_ptr, args_t&&... args) {
			registry_t* reg = get_registry(ctx);
			JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
			if (!JS_IsObject(proto)) {
				JS_FreeValue(ctx, proto);
				return throw_type_error(ctx, "error.new", "Invalid constructor for type %s.\n", get_js_name<type_t>());
			}

			size_t obj_size = get_js_sizeof<type_t>(args...);
			IRIS_ASSERT(obj_size >= sizeof(type_t));
			constexpr size_t alignment = alignof(type_t) > alignof(object_header_t) ? alignof(type_t) : alignof(object_header_t);
			size_t header_offset = iris_to_alignment(sizeof(object_header_t), alignment);
			void* raw = js_malloc(ctx, header_offset + obj_size);
			if (raw == nullptr) {
				JS_FreeValue(ctx, proto);
				return JS_ThrowOutOfMemory(ctx);
			}

			object_header_t* hdr = new (raw) object_header_t();
			type_t* p = reinterpret_cast<type_t*>(static_cast<uint8_t*>(raw) + header_offset);
			new (p) type_t(std::forward<args_t>(args)...);

			hdr->type_hash = reinterpret_cast<const void*>(get_hash<type_t>());
			hdr->vtable = &get_object_vtable<type_t>();
			hdr->instance = p;
			hdr->ctor_class_id = reg->ctor_class_id;
			hdr->is_view = false;
			if (ctor_data_t* cd = static_cast<ctor_data_t*>(JS_GetOpaque(ctor, reg->ctor_class_id))) {
				if (cd->magic == ctor_data_t::magic_value) {
					hdr->base_hash = cd->base_hash;
				}
			}

			JSValue obj = JS_NewObjectProtoClass(ctx, proto, reg->object_class_id);
			JS_FreeValue(ctx, proto);
			if (JS_IsException(obj)) {
				p->~type_t();
				js_free(ctx, raw);
				return obj;
			}

			JS_SetOpaque(obj, hdr);
			if constexpr (has_js_initialize<type_t>::value) {
				iris_quickjs_traits_t<type_t>::type::js_initialize(iris_quickjs_t(ctx), obj, p);
			}

			if (out_ptr != nullptr) {
				*out_ptr = p;
			}
			return obj;
		}

		template <typename type_t, typename... args_t>
		static JSValue native_make_registry_object_internal(JSContext* ctx, type_t** out_ptr, args_t&&... args) {
			registry_t* reg = find_registry(ctx);
			if (reg == nullptr) {
				return throw_type_error(ctx, "error.type", "Type %s is not registered in registry.\n", get_js_name<type_t>());
			}
			auto it = reg->types_by_hash.find(reinterpret_cast<const void*>(get_hash<type_t>()));
			if (it == reg->types_by_hash.end()) {
				return throw_type_error(ctx, "error.type", "Type %s is not registered in registry.\n", get_js_name<type_t>());
			}
			return native_make_object_with_ctor<type_t>(ctx, it->second, out_ptr, std::forward<args_t>(args)...);
		}

		template <typename type_t>
		static JSValue native_make_object_view_with_ctor(JSContext* ctx, JSValueConst ctor, type_t* object) {
			registry_t* reg = get_registry(ctx);
			JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
			if (!JS_IsObject(proto)) {
				JS_FreeValue(ctx, proto);
				return throw_type_error(ctx, "error.view", "Invalid constructor for view type %s.\n", get_js_name<type_t>());
			}

			size_t payload_size = 0;
			if constexpr (has_js_view_payload<type_t>::value) {
				payload_size = iris_quickjs_traits_t<type_t>::type::js_view_payload(iris_quickjs_t(ctx), object);
			}

			constexpr size_t alignment = alignof(std::max_align_t);
			size_t header_offset = iris_to_alignment(sizeof(object_header_t), alignment);
			size_t slot_size = sizeof(type_t*) + payload_size;
			void* raw = js_malloc(ctx, header_offset + slot_size);
			if (raw == nullptr) {
				JS_FreeValue(ctx, proto);
				return JS_ThrowOutOfMemory(ctx);
			}

			object_header_t* hdr = new (raw) object_header_t();
			type_t** pp = reinterpret_cast<type_t**>(static_cast<uint8_t*>(raw) + header_offset);
			*pp = object;

			hdr->type_hash = reinterpret_cast<const void*>(get_hash<type_t>(object));
			hdr->vtable = &get_object_vtable<type_t>();
			hdr->instance = pp;
			hdr->ctor_class_id = reg->ctor_class_id;
			hdr->is_view = true;
			if (ctor_data_t* cd = static_cast<ctor_data_t*>(JS_GetOpaque(ctor, reg->ctor_class_id))) {
				if (cd->magic == ctor_data_t::magic_value) {
					hdr->base_hash = cd->base_hash;
				}
			}

			JSValue obj = JS_NewObjectProtoClass(ctx, proto, reg->object_class_id);
			JS_FreeValue(ctx, proto);
			if (JS_IsException(obj)) {
				js_free(ctx, raw);
				return obj;
			}

			JS_SetOpaque(obj, hdr);
			if constexpr (has_js_view_initialize<type_t>::value) {
				iris_quickjs_traits_t<type_t>::type::js_view_initialize(iris_quickjs_t(ctx), obj, pp);
			}

			return obj;
		}

		// --- Object type check (O(1) exact & single-base fast path + zero-registry prototype chain walk) ---
		template <typename type_t>
		static bool check_object_header_type(JSContext* ctx, JSValueConst val, const object_header_t* hdr) noexcept {
			const void* target_hash = reinterpret_cast<const void*>(get_hash<remove_cvref_t<type_t>>());
			if (hdr->type_hash == target_hash) {
				return true;
			}

			if constexpr (std::is_final_v<remove_cvref_t<type_t>>) {
				return false;
			} else {
				if (hdr->base_hash == target_hash) {
					return true;
				}
				JSClassID ctor_cid = hdr->ctor_class_id;
				JSValue proto = JS_GetPrototype(ctx, val);
				while (JS_IsObject(proto)) {
					JSValue ctor = JS_GetPropertyStr(ctx, proto, "constructor");
					if (JS_IsObject(ctor)) {
						ctor_data_t* cd = (ctor_cid != JS_INVALID_CLASS_ID)
							? static_cast<ctor_data_t*>(JS_GetOpaque(ctor, ctor_cid))
							: get_ctor_data(ctx, ctor);
						if (cd != nullptr && cd->magic == ctor_data_t::magic_value && cd->type_hash == target_hash) {
							JS_FreeValue(ctx, ctor);
							JS_FreeValue(ctx, proto);
							return true;
						}
					}
					JS_FreeValue(ctx, ctor);

					JSValue next = JS_GetPrototype(ctx, proto);
					JS_FreeValue(ctx, proto);
					proto = next;
				}
				JS_FreeValue(ctx, proto);
				return false;
			}
		}

		template <typename type_t>
		static bool check_object_type(JSContext* ctx, JSValueConst val, JSClassID known_cid = JS_INVALID_CLASS_ID) noexcept {
			object_header_t* hdr = get_object_header_fast(ctx, val, known_cid);
			if (hdr == nullptr) {
				return false;
			}
			return check_object_header_type<type_t>(ctx, val, hdr);
		}

		template <typename type_t>
		static type_t* extract_object_ptr_from_header(JSContext* ctx, JSValueConst val, object_header_t* hdr) {
			if (hdr->vtable != nullptr && hdr->vtable->extract != nullptr) {
				return static_cast<type_t*>(hdr->vtable->extract(ctx, val, hdr));
			}
			return hdr->is_view ? *static_cast<type_t**>(hdr->instance) : static_cast<type_t*>(hdr->instance);
		}

		template <typename type_t>
		static type_t* extract_object_ptr(JSContext* ctx, JSValueConst val, JSClassID known_cid = JS_INVALID_CLASS_ID) {
			object_header_t* hdr = get_object_header_fast(ctx, val, known_cid);
			if (hdr == nullptr) {
				return nullptr;
			}
			return extract_object_ptr_from_header<type_t>(ctx, val, hdr);
		}

		// --- Key / Atom conversion helpers ---
		template <typename key_t>
		static JSAtom to_atom(JSContext* ctx, key_t&& key) {
			using val_t = remove_cvref_t<key_t>;
			if constexpr (std::is_same_v<val_t, JSAtom>) {
				return JS_DupAtom(ctx, key);
			} else if constexpr (std::is_same_v<val_t, const char*> || std::is_same_v<val_t, char*>) {
				return JS_NewAtom(ctx, key != nullptr ? key : "");
			} else if constexpr (std::is_constructible_v<std::string_view, val_t>) {
				std::string_view view(key);
				return JS_NewAtomLen(ctx, view.data() != nullptr ? view.data() : "", view.size());
			} else if constexpr (iris_is_string_enum_v<val_t>) {
				if constexpr (!iris_is_flags_enum_v<val_t>) {
					std::string_view name = iris_enum_name(key);
					if (!name.empty()) {
						return JS_NewAtomLen(ctx, name.data(), name.size());
					}
					return JS_ATOM_NULL;
				} else {
					auto s = iris_enum_to_string(key);
					if (s) {
						return JS_NewAtomLen(ctx, s->data(), s->size());
					}
					return JS_ATOM_NULL;
				}
			} else if constexpr (std::is_integral_v<val_t> && !std::is_same_v<val_t, bool>) {
				if (key >= 0 && static_cast<uint64_t>(key) <= UINT32_MAX) {
					return JS_NewAtomUInt32(ctx, static_cast<uint32_t>(key));
				}
				std::string s = std::to_string(key);
				return JS_NewAtomLen(ctx, s.data(), s.size());
			} else {
				JSValue v = make_js_variable(ctx, std::forward<key_t>(key));
				if (JS_IsException(v)) {
					return JS_ATOM_NULL;
				}
				JSAtom atom = JS_ValueToAtom(ctx, v);
				JS_FreeValue(ctx, v);
				return atom;
			}
		}

		template <typename key_t>
		static std::string key_to_string(const key_t& key) {
			using val_t = remove_cvref_t<key_t>;
			if constexpr (std::is_same_v<val_t, const char*> || std::is_same_v<val_t, char*>) {
				return key != nullptr ? std::string(key) : std::string();
			} else if constexpr (std::is_constructible_v<std::string_view, val_t>) {
				std::string_view view(key);
				return std::string(view.data() != nullptr ? view.data() : "", view.size());
			} else if constexpr (iris_is_string_enum_v<val_t>) {
				auto s = iris_enum_to_string(key);
				return s ? std::move(*s) : std::string();
			} else if constexpr (std::is_integral_v<val_t>) {
				return std::to_string(key);
			} else {
				return "";
			}
		}

		// --- Class type matching assertion in debug builds ---
		template <auto ptr, typename subtype_t, typename ptr_type_t = decltype(ptr)>
		static void check_matched_class_type(JSContext* ctx, JSValueConst cur) {
			if constexpr (std::is_member_function_pointer_v<decltype(ptr)> || std::is_member_object_pointer_v<decltype(ptr)>) {
				check_matched_member_class_type<subtype_t>(ctx, cur, ptr);
			}
		}

		template <typename subtype_t, typename return_t, typename type_t>
		static void check_matched_member_class_type(JSContext* ctx, JSValueConst cur, return_t type_t::*) {
			check_matched_class_type_internal(ctx, cur, reinterpret_cast<const void*>(get_hash<std::conditional_t<std::is_void_v<subtype_t>, type_t, subtype_t>>()));
		}

		template <typename subtype_t, typename return_t, typename type_t, typename... args_t>
		static void check_matched_member_class_type(JSContext* ctx, JSValueConst cur, return_t (type_t::*)(args_t...)) {
			check_matched_class_type_internal(ctx, cur, reinterpret_cast<const void*>(get_hash<std::conditional_t<std::is_void_v<subtype_t>, type_t, subtype_t>>()));
		}

		template <typename subtype_t, typename return_t, typename type_t, typename... args_t>
		static void check_matched_member_class_type(JSContext* ctx, JSValueConst cur, return_t (type_t::*)(args_t...) noexcept) {
			check_matched_class_type_internal(ctx, cur, reinterpret_cast<const void*>(get_hash<std::conditional_t<std::is_void_v<subtype_t>, type_t, subtype_t>>()));
		}

		template <typename subtype_t, typename return_t, typename type_t, typename... args_t>
		static void check_matched_member_class_type(JSContext* ctx, JSValueConst cur, return_t (type_t::*)(args_t...) const) {
			check_matched_class_type_internal(ctx, cur, reinterpret_cast<const void*>(get_hash<std::conditional_t<std::is_void_v<subtype_t>, type_t, subtype_t>>()));
		}

		template <typename subtype_t, typename return_t, typename type_t, typename... args_t>
		static void check_matched_member_class_type(JSContext* ctx, JSValueConst cur, return_t (type_t::*)(args_t...) const noexcept) {
			check_matched_class_type_internal(ctx, cur, reinterpret_cast<const void*>(get_hash<std::conditional_t<std::is_void_v<subtype_t>, type_t, subtype_t>>()));
		}

		static void check_matched_class_type_internal(JSContext* ctx, JSValueConst cur, const void* hash) {
#if IRIS_DEBUG
			ctor_data_t* cd = get_ctor_data(ctx, cur);
			IRIS_ASSERT(cd == nullptr || cd->type_hash == hash);
#else
			(void)ctx;
			(void)cur;
			(void)hash;
#endif
		}

		// --- Registered type parameter resolution (matching iris_lua_t::cast_arg_type_t) ---
		template <typename type_t>
		using cast_arg_type_t = std::conditional_t<
			has_js_registar<remove_cvref_t<type_t>>::value && !iris_quickjs_traits_t<remove_cvref_t<type_t>>::value && std::is_lvalue_reference_v<type_t>,
			type_t,
			remove_cvref_t<type_t>>;

		template <typename type_t>
		struct is_optional : std::false_type {};
		template <typename type_t>
		struct is_optional<std::optional<type_t>> : std::true_type {};
		template <typename type_t>
		struct is_optional<optional_result_t<type_t>> : std::true_type {};

		template <typename type_t>
		struct is_optional_result : std::false_type {};
		template <typename type_t>
		struct is_optional_result<optional_result_t<type_t>> : std::true_type {};

		template <typename type_t, typename = void>
		struct has_reserve : std::false_type {};
		template <typename type_t>
		struct has_reserve<type_t, iris_void_t<decltype(std::declval<type_t>().reserve(1))>> : std::true_type {};

		// --- RAII C-string holder for temporary string_view / const char* call arguments ---
		template <typename type_t, typename = void>
		struct arg_holder_t {
			type_t value;
			arg_holder_t(JSContext* ctx, JSValueConst val, JSClassID known_cid = JS_INVALID_CLASS_ID) : value(get_variable<type_t, true>(ctx, val, known_cid)) {}
			type_t&& get() noexcept { return std::move(value); }
		};

		template <typename type_t, typename dummy_t>
		struct arg_holder_t<type_t&, dummy_t> {
			type_t& value;
			arg_holder_t(JSContext* ctx, JSValueConst val, JSClassID known_cid = JS_INVALID_CLASS_ID) : value(get_variable<type_t&, true>(ctx, val, known_cid)) {}
			type_t& get() noexcept { return value; }
		};

		template <typename dummy_t>
		struct arg_holder_t<std::string_view, dummy_t> {
			JSContext* ctx = nullptr;
			const char* ptr = nullptr;
			size_t len = 0;

			arg_holder_t(JSContext* c, JSValueConst val, JSClassID = JS_INVALID_CLASS_ID) noexcept : ctx(c) {
				if (JS_IsString(val)) {
					ptr = JS_ToCStringLen(ctx, &len, val);
				}
			}

			~arg_holder_t() noexcept {
				if (ptr != nullptr) {
					JS_FreeCString(ctx, ptr);
				}
			}

			arg_holder_t(const arg_holder_t&) = delete;
			arg_holder_t& operator = (const arg_holder_t&) = delete;

			std::string_view get() const noexcept {
				return ptr != nullptr ? std::string_view(ptr, len) : std::string_view();
			}
		};

		template <typename dummy_t>
		struct arg_holder_t<const char*, dummy_t> {
			JSContext* ctx = nullptr;
			const char* ptr = nullptr;

			arg_holder_t(JSContext* c, JSValueConst val, JSClassID = JS_INVALID_CLASS_ID) noexcept : ctx(c) {
				if (JS_IsString(val)) {
					ptr = JS_ToCString(ctx, val);
				}
			}

			~arg_holder_t() noexcept {
				if (ptr != nullptr) {
					JS_FreeCString(ctx, ptr);
				}
			}

			arg_holder_t(const arg_holder_t&) = delete;
			arg_holder_t& operator = (const arg_holder_t&) = delete;

			const char* get() const noexcept {
				return ptr != nullptr ? ptr : "";
			}
		};

		// --- JSValue -> C++ conversion ---
		template <int index, typename type_t, typename... args_t>
		static type_t get_tuple_variables(JSContext* ctx, JSValueConst arr, args_t&&... args) {
			if constexpr (index < std::tuple_size_v<type_t>) {
				JSValue elem = JS_GetPropertyUint32(ctx, arr, static_cast<uint32_t>(index));
				if (JS_IsException(elem)) {
					extract_exception(ctx);
					elem = JS_UNDEFINED;
				}
				auto v = get_variable<std::tuple_element_t<index, type_t>>(ctx, elem);
				JS_FreeValue(ctx, elem);
				return get_tuple_variables<index + 1, type_t>(ctx, arr, std::forward<args_t>(args)..., std::move(v));
			} else {
				return type_t{ std::forward<args_t>(args)... };
			}
		}

		template <typename type_t, bool skip_checks = false>
		static type_t get_variable(JSContext* ctx, JSValueConst val, JSClassID known_cid = JS_INVALID_CLASS_ID) {
			using value_t = remove_cvref_t<type_t>;

			if constexpr (iris_quickjs_traits_t<value_t>::value) {
				return iris_quickjs_traits_t<value_t>::type::js_to_cpp(iris_quickjs_t(ctx), val);
			} else if constexpr (std::is_null_pointer_v<value_t>) {
				return nullptr;
			} else if constexpr (std::is_same_v<value_t, JSValue>) {
				return JS_DupValue(ctx, val);
			} else if constexpr (std::is_base_of_v<ref_t, value_t>) {
				using internal_type_t = typename value_t::internal_type_t;
				if constexpr (!std::is_void_v<internal_type_t>) {
					auto internal_value = get_variable<internal_type_t, skip_checks>(ctx, val, known_cid);
					return value_t(JS_DupValue(ctx, val), std::move(internal_value)
#if IRIS_DEBUG
						, JS_GetRuntime(ctx)
#endif
					);
				} else {
					return value_t(JS_DupValue(ctx, val)
#if IRIS_DEBUG
						, JS_GetRuntime(ctx)
#endif
					);
				}
			} else if constexpr (is_shared_ref_t<value_t>::value) {
				return value_t(get_variable<typename value_t::internal_type_t, skip_checks>(ctx, val, known_cid));
			} else if constexpr (std::is_same_v<value_t, bytes_view_t>) {
				size_t len = 0;
				uint8_t* data = JS_GetArrayBuffer(ctx, &len, val);
				if (data != nullptr) {
					return bytes_view_t{ data, len };
				}
				size_t byte_offset = 0, byte_length = 0, bpe = 0;
				JSValue ab = JS_GetTypedArrayBuffer(ctx, val, &byte_offset, &byte_length, &bpe);
				if (!JS_IsException(ab)) {
					size_t ab_len = 0;
					uint8_t* ab_data = JS_GetArrayBuffer(ctx, &ab_len, ab);
					JS_FreeValue(ctx, ab);
					if (ab_data != nullptr && byte_offset + byte_length <= ab_len) {
						return bytes_view_t{ ab_data + byte_offset, byte_length };
					}
				} else {
					extract_exception(ctx);
				}
				return bytes_view_t{};
			} else if constexpr (std::is_same_v<value_t, bool>) {
				int b = JS_ToBool(ctx, val);
				if (b < 0) {
					extract_exception(ctx);
					return false;
				}
				return b != 0;
			} else if constexpr (iris_is_string_enum_v<value_t>) {
				auto parsed = parse_enum_variable<value_t>(ctx, val);
				return parsed ? *parsed : static_cast<value_t>(0);
			} else if constexpr (std::is_integral_v<value_t> || std::is_enum_v<value_t>) {
				if constexpr (std::is_same_v<value_t, uint64_t>) {
					if (JS_IsBigInt(val)) {
						uint64_t r = 0;
						if (JS_ToBigUint64(ctx, &r, val) < 0) {
							extract_exception(ctx);
							return 0;
						}
						return r;
					}
				}
				int64_t r = 0;
				if (JS_ToInt64Ext(ctx, &r, val) < 0) {
					extract_exception(ctx);
					return static_cast<value_t>(0);
				}
				return static_cast<value_t>(r);
			} else if constexpr (std::is_floating_point_v<value_t>) {
				double d = 0.0;
				if (JS_ToFloat64(ctx, &d, val) < 0) {
					extract_exception(ctx);
					return static_cast<value_t>(0);
				}
				return static_cast<value_t>(d);
			} else if constexpr (std::is_same_v<value_t, std::string>) {
				if (JS_IsString(val)) {
					size_t len = 0;
					const char* s = JS_ToCStringLen(ctx, &len, val);
					if (s != nullptr) {
						std::string out(s, len);
						JS_FreeCString(ctx, s);
						return out;
					}
				}
				return std::string();
			} else if constexpr (iris_is_tuple<value_t>::value) {
				if (JS_IsObject(val)) {
					return get_tuple_variables<0, value_t>(ctx, val);
				}
				return value_t();
			} else if constexpr (iris_is_keyvalue<value_t>::value) {
				if (JS_IsObject(val)) {
					return get_variable<typename value_t::base>(ctx, val);
				}
				return typename value_t::base();
			} else if constexpr (iris_is_iterable<value_t>::value) {
				value_t result;
				if (JS_IsObject(val)) {
					if constexpr (iris_is_map<value_t>::value) {
						using key_type = typename value_t::key_type;
						using mapped_type = typename value_t::mapped_type;
						JSPropertyEnum* ptab = nullptr;
						uint32_t plen = 0;
						if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, val, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
							for (uint32_t i = 0; i < plen; i++) {
								JSValue k = JS_AtomToValue(ctx, ptab[i].atom);
								JSValue v = JS_GetProperty(ctx, val, ptab[i].atom);
								if (!JS_IsException(v)) {
									result[get_variable<key_type>(ctx, k)] = get_variable<mapped_type>(ctx, v);
								} else {
									extract_exception(ctx);
								}
								JS_FreeValue(ctx, k);
								JS_FreeValue(ctx, v);
							}
							JS_FreePropertyEnum(ctx, ptab, plen);
						}
					} else {
						int64_t len = 0;
						if (JS_GetLength(ctx, val, &len) == 0 && len > 0) {
							if constexpr (has_reserve<value_t>::value) {
								result.reserve(static_cast<size_t>(len));
							}
							for (int64_t i = 0; i < len; i++) {
								JSValue elem = JS_GetPropertyInt64(ctx, val, i);
								if (!JS_IsException(elem)) {
									result.emplace_back(get_variable<typename value_t::value_type>(ctx, elem));
								} else {
									extract_exception(ctx);
								}
								JS_FreeValue(ctx, elem);
							}
						}
					}
				}
				return result;
			} else if constexpr (std::is_pointer_v<value_t>) {
				using target_t = remove_cvref_t<std::remove_pointer_t<value_t>>;
				if constexpr (!skip_checks) {
					if (!check_object_type<target_t>(ctx, val, known_cid)) {
						return nullptr;
					}
				}
				return extract_object_ptr<target_t>(ctx, val, known_cid);
			} else if constexpr (std::is_base_of_v<required_base_t, value_t>) {
				return get_variable<typename value_t::required_type_t, true>(ctx, val, known_cid);
			} else if constexpr (std::is_reference_v<type_t> && !std::is_rvalue_reference_v<type_t>) {
				return *get_variable<std::remove_reference_t<type_t>*, skip_checks>(ctx, val, known_cid);
			} else if constexpr (has_js_registar<value_t>::value) {
				return std::move(*get_variable<value_t*, skip_checks>(ctx, val, known_cid));
			} else {
				return iris_quickjs_traits_t<value_t>::type::js_to_cpp(iris_quickjs_t(ctx), val);
			}
		}

		// --- C++ -> JSValue conversion (always returns owned JSValue) ---
		template <int index, typename type_t>
		static void push_tuple_variables(JSContext* ctx, JSValueConst arr, type_t&& variable) {
			using value_t = remove_cvref_t<type_t>;
			if constexpr (index < std::tuple_size_v<value_t>) {
				JSValue elem = JS_UNDEFINED;
				if constexpr (std::is_rvalue_reference_v<type_t&&>) {
					elem = make_js_variable(ctx, std::move(std::get<index>(variable)));
				} else {
					elem = make_js_variable(ctx, std::get<index>(variable));
				}
				if (!JS_IsException(elem)) {
					JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(index), elem);
				} else {
					extract_exception(ctx);
				}
				push_tuple_variables<index + 1>(ctx, arr, std::forward<type_t>(variable));
			}
		}

		template <typename type_t, typename first_t, typename... envs_t>
		static JSValue make_js_variable(JSContext* ctx, type_t&& variable, first_t&& first, envs_t&&... envs) {
			using value_t = remove_cvref_t<type_t>;
			static_assert(is_functor<value_t>::value, "Extra env arguments require a functor.");
			return make_functor_callable(ctx, "", std::forward<type_t>(variable), &value_t::operator (), JS_UNDEFINED, std::forward<first_t>(first), std::forward<envs_t>(envs)...);
		}

		template <typename type_t>
		static JSValue make_js_variable(JSContext* ctx, type_t&& variable) {
			using value_t = remove_cvref_t<type_t>;

			if constexpr (iris_quickjs_traits_t<value_t>::value) {
				return iris_quickjs_traits_t<value_t>::type::js_from_cpp(iris_quickjs_t(ctx), std::forward<type_t>(variable));
			} else if constexpr (is_optional<value_t>::value) {
				if (variable) {
					if constexpr (std::is_rvalue_reference_v<type_t&&>) {
						return make_js_variable(ctx, std::move(variable.value()));
					} else {
						return make_js_variable(ctx, variable.value());
					}
				} else {
					return JS_NULL;
				}
			} else if constexpr (std::is_null_pointer_v<value_t>) {
				return JS_NULL;
			} else if constexpr (std::is_same_v<value_t, JSValue>) {
				return JS_DupValue(ctx, variable);
			} else if constexpr (std::is_base_of_v<ref_t, value_t>) {
				variable.check_runtime(ctx);
				if (JS_IsUninitialized(variable.value)) {
					return JS_UNDEFINED;
				}
				if constexpr (std::is_rvalue_reference_v<type_t&&>) {
					return variable.release();
				} else {
					return JS_DupValue(ctx, variable.value);
				}
			} else if constexpr (std::is_convertible_v<value_t, JSValue (*)(JSContext*, JSValueConst, int, JSValueConst*)> ||
				std::is_convertible_v<value_t, JSValue (*)(JSContext*, JSValueConst, int, JSValueConst*) noexcept>) {
				return JS_NewCFunction(ctx, variable, "", 0);
			} else if constexpr (std::is_same_v<value_t, bytes_view_t>) {
				if (variable.empty()) {
					return JS_NewUint8ArrayCopy(ctx, nullptr, 0);
				}
				return JS_NewUint8ArrayCopy(ctx, variable.data, variable.size);
			} else if constexpr (std::is_same_v<value_t, bool>) {
				return JS_NewBool(ctx, variable);
			} else if constexpr (iris_is_string_enum_v<value_t>) {
				if constexpr (!iris_is_flags_enum_v<value_t>) {
					std::string_view name = iris_enum_name(variable);
					return !name.empty() ? JS_NewStringLen(ctx, name.data(), name.size()) : JS_NULL;
				} else {
					auto str = iris_enum_to_string(variable);
					return str ? JS_NewStringLen(ctx, str->data(), str->size()) : JS_NULL;
				}
			} else if constexpr (std::is_integral_v<value_t> || std::is_enum_v<value_t>) {
				if constexpr (std::is_signed_v<value_t>) {
					return JS_NewInt64(ctx, static_cast<int64_t>(variable));
				} else {
					return JS_NewUint64(ctx, static_cast<uint64_t>(variable));
				}
			} else if constexpr (std::is_floating_point_v<value_t>) {
				return JS_NewFloat64(ctx, static_cast<double>(variable));
			} else if constexpr (std::is_same_v<value_t, const char*> || std::is_same_v<value_t, char*>) {
				return variable != nullptr ? JS_NewString(ctx, variable) : JS_NULL;
			} else if constexpr (std::is_constructible_v<std::string_view, value_t>) {
				std::string_view view(variable);
				return JS_NewStringLen(ctx, view.data() != nullptr ? view.data() : "", view.size());
			} else if constexpr (iris_is_tuple<value_t>::value) {
				JSValue arr = JS_NewArray(ctx);
				push_tuple_variables<0>(ctx, arr, std::forward<type_t>(variable));
				return arr;
			} else if constexpr (iris_is_keyvalue<value_t>::value) {
				if constexpr (std::is_rvalue_reference_v<type_t&&>) {
					return make_js_variable(ctx, std::move(static_cast<typename value_t::base&>(variable)));
				} else {
					return make_js_variable(ctx, static_cast<const typename value_t::base&>(variable));
				}
			} else if constexpr (iris_is_iterable<value_t>::value) {
				if constexpr (iris_is_map<value_t>::value) {
					JSValue obj = JS_NewObject(ctx);
					for (auto&& pair : variable) {
						JSAtom atom = to_atom(ctx, pair.first);
						if (atom != JS_ATOM_NULL) {
							JSValue v = JS_UNDEFINED;
							if constexpr (std::is_rvalue_reference_v<type_t&&>) {
								v = make_js_variable(ctx, std::move(pair.second));
							} else {
								v = make_js_variable(ctx, pair.second);
							}
							if (!JS_IsException(v)) {
								JS_SetProperty(ctx, obj, atom, v);
							} else {
								extract_exception(ctx);
							}
							JS_FreeAtom(ctx, atom);
						}
					}
					return obj;
				} else {
					JSValue arr = JS_NewArray(ctx);
					uint32_t i = 0;
					for (auto&& elem : variable) {
						JSValue v = JS_UNDEFINED;
						if constexpr (std::is_rvalue_reference_v<type_t&&>) {
							v = make_js_variable(ctx, std::move(elem));
						} else {
							v = make_js_variable(ctx, elem);
						}
						if (!JS_IsException(v)) {
							JS_SetPropertyUint32(ctx, arr, i++, v);
						} else {
							extract_exception(ctx);
						}
					}
					return arr;
				}
			} else if constexpr (std::is_base_of_v<required_base_t, value_t>) {
				if constexpr (std::is_rvalue_reference_v<type_t&&>) {
					return make_js_variable(ctx, std::move(variable.get()));
				} else {
					return make_js_variable(ctx, variable.get());
				}
			} else if constexpr (is_shared_ref_t<value_t>::value) {
				return make_js_variable(ctx, variable.get());
			} else if constexpr (std::is_pointer_v<value_t>) {
				if (variable != nullptr) {
					return make_js_variable(ctx, *variable);
				} else {
					return JS_NULL;
				}
			} else if constexpr (is_functor<value_t>::value) {
				return make_functor_callable(ctx, "", std::forward<type_t>(variable), &value_t::operator (), JS_UNDEFINED);
			} else {
				return iris_quickjs_traits_t<value_t>::type::js_from_cpp(iris_quickjs_t(ctx), std::forward<type_t>(variable));
			}
		}

		// Compile-time detection of whether a type (or nested container/tuple) contains a string-reflected enum
		template <typename type_t>
		static constexpr bool has_strict_enum_check() noexcept {
			using value_t = remove_cvref_t<type_t>;
			if constexpr (iris_quickjs_traits_t<value_t>::value) {
				return false;
			} else if constexpr (iris_is_string_enum_v<value_t>) {
				return true;
			} else if constexpr (iris_is_keyvalue<value_t>::value) {
				return has_strict_enum_check<typename value_t::base>();
			} else if constexpr (iris_is_iterable<value_t>::value) {
				if constexpr (iris_is_map<value_t>::value) {
					return has_strict_enum_check<typename value_t::key_type>() || has_strict_enum_check<typename value_t::mapped_type>();
				} else {
					return has_strict_enum_check<typename value_t::value_type>();
				}
			} else if constexpr (iris_is_tuple<value_t>::value) {
				return has_strict_enum_tuple_entry<value_t>();
			} else {
				return false;
			}
		}

		template <typename tuple_t>
		static constexpr bool has_strict_enum_tuple_entry() noexcept {
			return has_strict_enum_tuple<tuple_t>(std::make_index_sequence<std::tuple_size<tuple_t>::value>{});
		}

		template <typename tuple_t, size_t... I>
		static constexpr bool has_strict_enum_tuple(std::index_sequence<I...>) noexcept {
			return (has_strict_enum_check<std::tuple_element_t<I, tuple_t>>() || ...);
		}

		// Parse a JS value into a string-reflected enum (non-flags: strict string; flags: strict "A|B" string or string Array)
		template <typename enum_t>
		static std::optional<enum_t> parse_enum_variable(JSContext* ctx, JSValueConst val) {
			if (JS_IsString(val)) {
				size_t len = 0;
				const char* s = JS_ToCStringLen(ctx, &len, val);
				if (s == nullptr) {
					extract_exception(ctx);
					return std::nullopt;
				}
				auto parsed = iris_enum_from_string<enum_t>(std::string_view(s, len));
				JS_FreeCString(ctx, s);
				return parsed;
			}

			if constexpr (iris_is_flags_enum_v<enum_t>) {
				if (JS_IsArray(val)) {
					int64_t len = 0;
					if (JS_GetLength(ctx, val, &len) < 0 || len < 0) {
						extract_exception(ctx);
						return std::nullopt;
					}
					using underlying_t = std::underlying_type_t<enum_t>;
					using unsigned_t = std::make_unsigned_t<underlying_t>;
					unsigned_t acc = 0;
					for (int64_t i = 0; i < len; ++i) {
						JSValue elem = JS_GetPropertyInt64(ctx, val, i);
						if (JS_IsException(elem)) {
							extract_exception(ctx);
							return std::nullopt;
						}
						if (!JS_IsString(elem)) {
							JS_FreeValue(ctx, elem);
							return std::nullopt;
						}
						size_t slen = 0;
						const char* s = JS_ToCStringLen(ctx, &slen, elem);
						if (s == nullptr) {
							extract_exception(ctx);
							JS_FreeValue(ctx, elem);
							return std::nullopt;
						}
						auto parsed = iris_enum_from_string<enum_t>(std::string_view(s, slen), false);
						JS_FreeCString(ctx, s);
						JS_FreeValue(ctx, elem);
						if (!parsed) {
							return std::nullopt;
						}
						acc |= static_cast<unsigned_t>(static_cast<underlying_t>(*parsed));
					}
					return static_cast<enum_t>(static_cast<underlying_t>(acc));
				}
			}

			return std::nullopt;
		}

		// --- Parameter validation ---
		template <int index, typename tuple_t>
		static bool check_tuple_enum_elements(JSContext* ctx, JSValueConst arr) {
			if constexpr (index < std::tuple_size_v<tuple_t>) {
				using elem_t = std::tuple_element_t<index, tuple_t>;
				if constexpr (has_strict_enum_check<elem_t>()) {
					JSValue elem = JS_GetPropertyUint32(ctx, arr, static_cast<uint32_t>(index));
					if (JS_IsException(elem)) {
						extract_exception(ctx);
						return false;
					}
					bool ok = check_single_parameter<elem_t>(ctx, elem, false);
					JS_FreeValue(ctx, elem);
					if (!ok) {
						return false;
					}
				}
				return check_tuple_enum_elements<index + 1, tuple_t>(ctx, arr);
			} else {
				return true;
			}
		}
		template <typename type_t>
		static bool check_single_parameter(JSContext* ctx, JSValueConst val, bool is_missing, JSClassID known_cid = JS_INVALID_CLASS_ID) {
			using value_t = remove_cvref_t<type_t>;

			if constexpr (iris_quickjs_traits_t<value_t>::value) {
				if constexpr (has_js_check<value_t>::value) {
					return iris_quickjs_traits_t<value_t>::type::js_check(iris_quickjs_t(ctx), val, nullptr);
				}
				return !is_missing;
			} else if constexpr (std::is_null_pointer_v<value_t> || std::is_same_v<value_t, JSValue> || std::is_same_v<value_t, iris_quickjs_t> || std::is_same_v<value_t, native_variadic_t>) {
				return true;
			} else if constexpr (std::is_base_of_v<ref_t, value_t>) {
				using internal_type_t = typename value_t::internal_type_t;
				if constexpr (!std::is_void_v<internal_type_t>) {
					return check_single_parameter<internal_type_t>(ctx, val, is_missing, known_cid);
				}
				return true;
			} else if constexpr (is_shared_ref_t<value_t>::value) {
				return check_single_parameter<typename value_t::internal_type_t>(ctx, val, is_missing, known_cid);
			} else if constexpr (std::is_same_v<value_t, bytes_view_t>) {
				return JS_IsArrayBuffer(val) || JS_GetTypedArrayType(val) >= 0;
			} else if constexpr (std::is_same_v<value_t, bool>) {
				return JS_IsBool(val);
			} else if constexpr (iris_is_string_enum_v<value_t>) {
				return parse_enum_variable<value_t>(ctx, val).has_value();
			} else if constexpr (std::is_integral_v<value_t> || std::is_enum_v<value_t>) {
				return JS_IsNumber(val) || JS_IsBigInt(val);
			} else if constexpr (std::is_floating_point_v<value_t>) {
				return JS_IsNumber(val);
			} else if constexpr (std::is_same_v<value_t, const char*> || std::is_same_v<value_t, char*> || std::is_same_v<value_t, std::string_view> || std::is_same_v<value_t, std::string>) {
				return JS_IsString(val);
			} else if constexpr (iris_is_tuple<value_t>::value) {
				if (!JS_IsObject(val)) {
					return false;
				}
				if constexpr (has_strict_enum_check<value_t>()) {
					return check_tuple_enum_elements<0, value_t>(ctx, val);
				}
				return true;
			} else if constexpr (iris_is_keyvalue<value_t>::value) {
				if (!JS_IsObject(val)) {
					return false;
				}
				if constexpr (has_strict_enum_check<typename value_t::base>()) {
					return check_single_parameter<typename value_t::base>(ctx, val, false);
				}
				return true;
			} else if constexpr (iris_is_iterable<value_t>::value) {
				if (!JS_IsObject(val)) {
					return false;
				}
				if constexpr (has_strict_enum_check<value_t>()) {
					if constexpr (iris_is_map<value_t>::value) {
						using key_type = typename value_t::key_type;
						using mapped_type = typename value_t::mapped_type;
						JSPropertyEnum* ptab = nullptr;
						uint32_t plen = 0;
						if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, val, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) != 0) {
							extract_exception(ctx);
							return false;
						}
						bool ok = true;
						for (uint32_t i = 0; i < plen; ++i) {
							if constexpr (has_strict_enum_check<key_type>()) {
								JSValue k = JS_AtomToValue(ctx, ptab[i].atom);
								bool kok = check_single_parameter<key_type>(ctx, k, false);
								JS_FreeValue(ctx, k);
								if (!kok) {
									ok = false;
									break;
								}
							}
							if constexpr (has_strict_enum_check<mapped_type>()) {
								JSValue v = JS_GetProperty(ctx, val, ptab[i].atom);
								if (JS_IsException(v)) {
									extract_exception(ctx);
									ok = false;
									break;
								}
								bool vok = check_single_parameter<mapped_type>(ctx, v, false);
								JS_FreeValue(ctx, v);
								if (!vok) {
									ok = false;
									break;
								}
							}
						}
						JS_FreePropertyEnum(ctx, ptab, plen);
						return ok;
					} else {
						using elem_type = typename value_t::value_type;
						int64_t len = 0;
						if (JS_GetLength(ctx, val, &len) != 0 || len < 0) {
							extract_exception(ctx);
							return false;
						}
						for (int64_t i = 0; i < len; ++i) {
							JSValue elem = JS_GetPropertyInt64(ctx, val, i);
							if (JS_IsException(elem)) {
								extract_exception(ctx);
								return false;
							}
							bool eok = check_single_parameter<elem_type>(ctx, elem, false);
							JS_FreeValue(ctx, elem);
							if (!eok) {
								return false;
							}
						}
						return true;
					}
				}
				return true;
			} else if constexpr (std::is_pointer_v<value_t>) {
				using internal_type_t = remove_cvref_t<std::remove_pointer_t<value_t>>;
				if (is_missing || JS_IsUndefined(val) || JS_IsNull(val)) {
					return true;
				}
				object_header_t* hdr = get_object_header_fast(ctx, val, known_cid);
				if (hdr == nullptr || !check_object_header_type<internal_type_t>(ctx, val, hdr)) {
					return false;
				}
				if constexpr (has_js_check<internal_type_t>::value) {
					value_t ptr = extract_object_ptr_from_header<internal_type_t>(ctx, val, hdr);
					if (ptr != nullptr && !iris_quickjs_traits_t<internal_type_t>::type::js_check(iris_quickjs_t(ctx), val, ptr)) {
						return false;
					}
				}
				return true;
			} else if constexpr (std::is_base_of_v<required_base_t, value_t>) {
				using req_t = typename value_t::required_type_t;
				if (is_missing || JS_IsUndefined(val) || JS_IsNull(val)) {
					return false;
				}
				if constexpr (std::is_pointer_v<req_t>) {
					using inner_t = remove_cvref_t<std::remove_pointer_t<req_t>>;
					object_header_t* hdr = get_object_header_fast(ctx, val, known_cid);
					if (hdr == nullptr || !check_object_header_type<inner_t>(ctx, val, hdr)) {
						return false;
					}
					inner_t* ptr = extract_object_ptr_from_header<inner_t>(ctx, val, hdr);
					if (ptr == nullptr) {
						return false;
					}
					if constexpr (has_js_check<inner_t>::value) {
						if (!iris_quickjs_traits_t<inner_t>::type::js_check(iris_quickjs_t(ctx), val, ptr)) {
							return false;
						}
					}
					return true;
				} else {
					if (!check_single_parameter<req_t>(ctx, val, false, known_cid)) {
						return false;
					}
					if constexpr (is_shared_ref_t<req_t>::value) {
						return extract_object_ptr<remove_cvref_t<std::remove_pointer_t<typename req_t::internal_type_t>>>(ctx, val, known_cid) != nullptr;
					} else if constexpr (std::is_base_of_v<ref_t, req_t>) {
						using inner_t = typename req_t::internal_type_t;
						if constexpr (std::is_pointer_v<inner_t>) {
							return extract_object_ptr<remove_cvref_t<std::remove_pointer_t<inner_t>>>(ctx, val, known_cid) != nullptr;
						}
						return true;
					}
					return true;
				}
			} else if constexpr (std::is_reference_v<type_t> && !std::is_rvalue_reference_v<type_t>) {
				return check_single_parameter<required_t<std::remove_reference_t<type_t>*>>(ctx, val, is_missing, known_cid);
			} else if constexpr (has_js_registar<value_t>::value) {
				object_header_t* hdr = get_object_header_fast(ctx, val, known_cid);
				if (hdr == nullptr || hdr->is_view || !check_object_header_type<value_t>(ctx, val, hdr)) {
					return false;
				}
				return extract_object_ptr_from_header<value_t>(ctx, val, hdr) != nullptr;
			} else {
				if constexpr (has_js_check<value_t>::value) {
					return iris_quickjs_traits_t<value_t>::type::js_check(iris_quickjs_t(ctx), val, nullptr);
				}
				return !is_missing;
			}
		}

		// slot mapping across (this_val, func_data[1..env_count], argv[0..argc-1])
		// logical_index 0 corresponds to `this` when use_this == true; otherwise first arg
		static std::pair<JSValueConst, bool> resolve_arg_slot(JSValueConst this_val, int argc, JSValueConst* argv, JSValueConst* func_data, int env_count, bool use_this, int logical_index) noexcept {
			if (use_this && logical_index == 0) {
				return { this_val, JS_IsUndefined(this_val) };
			}
			int non_this_idx = use_this ? (logical_index - 1) : logical_index;
			if (non_this_idx < env_count) {
				return { func_data[1 + non_this_idx], false };
			}
			int arg_idx = non_this_idx - env_count;
			if (arg_idx < argc) {
				return { argv[arg_idx], false };
			}
			return { JS_UNDEFINED, true };
		}

		template <typename first_t, typename... rest_t>
		static bool check_call_parameters(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, JSValueConst* func_data, int env_count, bool use_this, int logical_index, bool throw_err, JSClassID known_cid = JS_INVALID_CLASS_ID) {
			using val_t = remove_cvref_t<first_t>;
			if constexpr (std::is_same_v<val_t, iris_quickjs_t>) {
				if constexpr (sizeof...(rest_t) > 0) {
					return check_call_parameters<rest_t...>(ctx, this_val, argc, argv, func_data, env_count, use_this, logical_index, throw_err, known_cid);
				}
				return true;
			} else if constexpr (std::is_same_v<val_t, native_variadic_t>) {
				return true;
			} else {
				auto [slot_val, missing] = resolve_arg_slot(this_val, argc, argv, func_data, env_count, use_this, logical_index);
				bool ok = check_single_parameter<first_t>(ctx, slot_val, missing, known_cid);
				if (!ok) {
					if (throw_err) {
						throw_type_error(ctx, "error.parameter", "Required parameter %d of type %s is invalid or missing.\n", logical_index, get_js_name<first_t>());
					}
					return false;
				}
				if constexpr (sizeof...(rest_t) > 0) {
					return check_call_parameters<rest_t...>(ctx, this_val, argc, argv, func_data, env_count, use_this, logical_index + 1, throw_err, known_cid);
				}
				return true;
			}
		}

		template <typename left_tuple_t, typename right_tuple_t, size_t index>
		static void check_matched_parameters() {
			using left_t = remove_cvref_t<std::tuple_element_t<index - 1, left_tuple_t>>;
			using right_t = remove_cvref_t<std::tuple_element_t<index - 1, right_tuple_t>>;
			static_assert(std::is_convertible_v<left_t, right_t> || std::is_convertible_v<right_t, left_t>, "Env parameter type must match function signature.");
			if constexpr (index > 1) {
				check_matched_parameters<left_tuple_t, right_tuple_t, index - 1>();
			}
		}

		// --- Synchronous C++ invocation ---
		template <typename function_t, int index, typename return_t, typename tuple_t, typename... params_t>
		static JSValue function_invoke(JSContext* ctx, const function_t& function, JSValueConst this_val, int argc, JSValueConst* argv, JSValueConst* func_data, int env_count, bool use_this, int logical_index, JSClassID known_cid, params_t&&... params) {
			if constexpr (index < std::tuple_size_v<tuple_t>) {
				using arg_t = std::tuple_element_t<index, tuple_t>;
				if constexpr (std::is_same_v<iris_quickjs_t, remove_cvref_t<arg_t>>) {
					return function_invoke<function_t, index + 1, return_t, tuple_t>(ctx, function, this_val, argc, argv, func_data, env_count, use_this, logical_index, known_cid, std::forward<params_t>(params)..., iris_quickjs_t(ctx));
				} else if constexpr (std::is_same_v<native_variadic_t, remove_cvref_t<arg_t>>) {
					int non_this_idx = use_this ? (logical_index - 1) : logical_index;
					int start_idx = non_this_idx > env_count ? (non_this_idx - env_count) : 0;
					int remain = argc > start_idx ? (argc - start_idx) : 0;
					native_variadic_t var(remain, remain > 0 ? (argv + start_idx) : nullptr);
					return function_invoke<function_t, index + 1, return_t, tuple_t>(ctx, function, this_val, argc, argv, func_data, env_count, use_this, logical_index + 1, known_cid, std::forward<params_t>(params)..., std::move(var));
				} else {
					auto [slot_val, missing] = resolve_arg_slot(this_val, argc, argv, func_data, env_count, use_this, logical_index);
					(void)missing;
					arg_holder_t<arg_t> holder(ctx, slot_val, known_cid);
					return function_invoke<function_t, index + 1, return_t, tuple_t>(ctx, function, this_val, argc, argv, func_data, env_count, use_this, logical_index + 1, known_cid, std::forward<params_t>(params)..., holder.get());
				}
			} else {
				IRIS_PROFILE_SCOPE(__FUNCTION__);
				if constexpr (std::is_void_v<return_t>) {
					function(std::forward<params_t>(params)...);
					return JS_UNDEFINED;
				} else {
					auto ret = function(std::forward<params_t>(params)...);
					if constexpr (is_optional_result<return_t>::value) {
						if (!ret) {
							return throw_error(ctx, "error.exec", "%s", ret.message.c_str());
						}
						if constexpr (std::is_same_v<typename return_t::value_t, std::nullptr_t>) {
							return JS_UNDEFINED;
						} else {
							return make_js_variable(ctx, std::move(ret.value()));
						}
					} else {
						return make_js_variable(ctx, std::move(ret));
					}
				}
			}
		}

		template <typename function_t, bool use_this, typename return_t, typename... args_t>
		static JSValue function_proxy_dispatch(JSContext* ctx, const function_t& function, JSValueConst this_val, int argc, JSValueConst* argv, JSValueConst* func_data, int env_count, JSClassID known_cid = JS_INVALID_CLASS_ID) {
			if constexpr (sizeof...(args_t) > 0) {
				if (!check_call_parameters<args_t...>(ctx, this_val, argc, argv, func_data, env_count, use_this, 0, false, known_cid)) {
					if (func_data != nullptr && JS_IsFunction(ctx, func_data[0])) {
						return JS_Call(ctx, func_data[0], this_val, argc, argv);
					}
					check_call_parameters<args_t...>(ctx, this_val, argc, argv, func_data, env_count, use_this, 0, true, known_cid);
					return JS_EXCEPTION;
				}
			}

			if constexpr (use_this) {
				using this_type = std::remove_pointer_t<typename std::remove_reference_t<std::tuple_element_t<0, std::tuple<args_t...>>>::required_type_t>;
				if constexpr (has_js_method_begin<this_type>::value) {
					this_type::js_method_begin(iris_quickjs_t(ctx), get_variable<this_type*, true>(ctx, this_val, known_cid), false);
				}
			}

			JSValue ret = function_invoke<function_t, 0, return_t, std::tuple<cast_arg_type_t<args_t>...>>(ctx, function, this_val, argc, argv, func_data, env_count, use_this, 0, known_cid);

			if constexpr (use_this) {
				using this_type = std::remove_pointer_t<typename std::remove_reference_t<std::tuple_element_t<0, std::tuple<args_t...>>>::required_type_t>;
				if constexpr (has_js_method_end<this_type>::value) {
					this_type::js_method_end(iris_quickjs_t(ctx), get_variable<this_type*, true>(ctx, this_val, known_cid), false);
				}
			}

			return ret;
		}

		// --- Coroutine <-> Promise bridge (M2) ---
		static void settle_pending_promise(JSContext* ctx, const std::shared_ptr<std::atomic<bool>>& vm_alive, uint64_t promise_id, bool is_error, JSValue value_or_msg) {
			if (!vm_alive || !vm_alive->load(std::memory_order_acquire)) {
				return;
			}
			stack_top_guard_t st_guard(ctx);
			registry_t* reg = find_registry(ctx);
			if (reg == nullptr) {
				JS_FreeValue(ctx, value_or_msg);
				return;
			}
			auto it = reg->pending_promises.find(promise_id);
			if (it == reg->pending_promises.end()) {
				JS_FreeValue(ctx, value_or_msg);
				return;
			}
			pending_promise_t pp = std::move(it->second);
			reg->pending_promises.erase(it);

			pp.invoke_method_end(ctx);

			JSValue fn = is_error ? pp.reject : pp.resolve;
			JSValue arg = value_or_msg;
			JSValue call_ret = JS_Call(ctx, fn, JS_UNDEFINED, 1, &arg);
			JS_FreeValue(ctx, arg);
			JS_FreeValue(ctx, pp.resolve);
			JS_FreeValue(ctx, pp.reject);
			if (JS_IsException(call_ret)) {
				std::string err = extract_exception(ctx);
				systrap(ctx, "error.promise", "iris_quickjs_t::settle_pending_promise() -> %s\n", err.c_str());
			} else {
				JS_FreeValue(ctx, call_ret);
			}

			// drain microtasks so `await` continuations resume immediately on this warp
			execute_pending_jobs(ctx);
		}

		template <typename function_t, bool use_this, int index, typename coroutine_t, typename tuple_t, typename... params_t>
		static JSValue function_coroutine_invoke(JSContext* ctx, const function_t& function, JSValueConst this_val, int argc, JSValueConst* argv, JSValueConst* func_data, int env_count, int logical_index, params_t&&... params) {
			if constexpr (index < std::tuple_size_v<tuple_t>) {
				using arg_t = std::tuple_element_t<index, tuple_t>;
				if constexpr (std::is_same_v<iris_quickjs_t, remove_cvref_t<arg_t>>) {
					return function_coroutine_invoke<function_t, use_this, index + 1, coroutine_t, tuple_t>(ctx, function, this_val, argc, argv, func_data, env_count, logical_index, std::forward<params_t>(params)..., iris_quickjs_t(ctx));
				} else if constexpr (std::is_same_v<native_variadic_t, remove_cvref_t<arg_t>>) {
					int non_this_idx = use_this ? (logical_index - 1) : logical_index;
					int start_idx = non_this_idx > env_count ? (non_this_idx - env_count) : 0;
					int remain = argc > start_idx ? (argc - start_idx) : 0;
					native_variadic_t var(remain, remain > 0 ? (argv + start_idx) : nullptr);
					return function_coroutine_invoke<function_t, use_this, index + 1, coroutine_t, tuple_t>(ctx, function, this_val, argc, argv, func_data, env_count, logical_index + 1, std::forward<params_t>(params)..., std::move(var));
				} else {
					auto [slot_val, missing] = resolve_arg_slot(this_val, argc, argv, func_data, env_count, use_this, logical_index);
					(void)missing;
					arg_holder_t<arg_t> holder(ctx, slot_val);
					return function_coroutine_invoke<function_t, use_this, index + 1, coroutine_t, tuple_t>(ctx, function, this_val, argc, argv, func_data, env_count, logical_index + 1, std::forward<params_t>(params)..., holder.get());
				}
			} else {
				IRIS_PROFILE_SCOPE(__FUNCTION__);
				using return_t = typename coroutine_t::return_type_t;

				JSValue resolving[2] = { JS_UNDEFINED, JS_UNDEFINED };
				JSValue promise = JS_NewPromiseCapability(ctx, resolving);
				if (JS_IsException(promise)) {
					return promise;
				}

				registry_t* reg = get_registry(ctx);
				uint64_t promise_id = reg->next_promise_id++;
				auto vm_alive = reg->vm_alive;

				pending_promise_t entry;
				entry.resolve = resolving[0];
				entry.reject = resolving[1];

				if constexpr (use_this) {
					using this_type = std::remove_pointer_t<typename std::remove_reference_t<std::tuple_element_t<0, std::tuple<params_t...>>>::required_type_t>;
					if constexpr (has_js_method_end<this_type>::value) {
						entry.self = get_variable<this_type*, true>(ctx, this_val);
						entry.method_end = [](JSContext* c, void* obj) noexcept {
							this_type::js_method_end(iris_quickjs_t(c), reinterpret_cast<this_type*>(obj), true);
						};
					}
				}

				reg->pending_promises.emplace(promise_id, std::move(entry));

				auto coroutine = function(std::forward<params_t>(params)...);
				if constexpr (!std::is_void_v<return_t>) {
					coroutine.complete([ctx, vm_alive, promise_id](void*, return_t&& value) {
						if (!vm_alive || !vm_alive->load(std::memory_order_acquire)) {
							return;
						}
						IRIS_PROFILE_COROUTINE_RESUME(ctx, static_cast<const char*>(nullptr));
						if constexpr (is_optional_result<return_t>::value) {
							if (value) {
								if constexpr (std::is_same_v<typename return_t::value_t, std::nullptr_t>) {
									settle_pending_promise(ctx, vm_alive, promise_id, false, JS_UNDEFINED);
								} else {
									JSValue res = make_js_variable(ctx, std::move(value.value()));
									if (JS_IsException(res)) {
										std::string err = extract_exception(ctx);
										settle_pending_promise(ctx, vm_alive, promise_id, true, JS_NewPlainError(ctx, "%s", err.c_str()));
									} else {
										settle_pending_promise(ctx, vm_alive, promise_id, false, res);
									}
								}
							} else {
								settle_pending_promise(ctx, vm_alive, promise_id, true, JS_NewPlainError(ctx, "%s", value.message.c_str()));
							}
						} else {
							JSValue res = make_js_variable(ctx, std::move(value));
							if (JS_IsException(res)) {
								std::string err = extract_exception(ctx);
								settle_pending_promise(ctx, vm_alive, promise_id, true, JS_NewPlainError(ctx, "%s", err.c_str()));
							} else {
								settle_pending_promise(ctx, vm_alive, promise_id, false, res);
							}
						}
					}).run();
				} else {
					coroutine.complete([ctx, vm_alive, promise_id](void*) {
						if (!vm_alive || !vm_alive->load(std::memory_order_acquire)) {
							return;
						}
						IRIS_PROFILE_COROUTINE_RESUME(ctx, static_cast<const char*>(nullptr));
						settle_pending_promise(ctx, vm_alive, promise_id, false, JS_UNDEFINED);
					}).run();
				}

				return promise;
			}
		}

		template <typename function_t, bool use_this, typename coroutine_t, typename... args_t>
		static JSValue function_coroutine_proxy_dispatch(JSContext* ctx, const function_t& function, JSValueConst this_val, int argc, JSValueConst* argv, JSValueConst* func_data, int env_count, JSClassID known_cid = JS_INVALID_CLASS_ID) {
			if constexpr (sizeof...(args_t) > 0) {
				if (!check_call_parameters<args_t...>(ctx, this_val, argc, argv, func_data, env_count, use_this, 0, false, known_cid)) {
					if (func_data != nullptr && JS_IsFunction(ctx, func_data[0])) {
						return JS_Call(ctx, func_data[0], this_val, argc, argv);
					}
					check_call_parameters<args_t...>(ctx, this_val, argc, argv, func_data, env_count, use_this, 0, true, known_cid);
					return JS_EXCEPTION;
				}
			}

			if constexpr (use_this) {
				using this_type = std::remove_pointer_t<typename std::remove_reference_t<std::tuple_element_t<0, std::tuple<args_t...>>>::required_type_t>;
				if constexpr (has_js_method_begin<this_type>::value) {
					this_type::js_method_begin(iris_quickjs_t(ctx), get_variable<this_type*, true>(ctx, this_val, known_cid), true);
				}
			}

			return function_coroutine_invoke<function_t, use_this, 0, coroutine_t, std::tuple<cast_arg_type_t<args_t>...>>(ctx, function, this_val, argc, argv, func_data, env_count, 0);
		}

		// --- Method / Function / Functor wrappers ---
		template <auto method, typename return_t, typename type_t, typename... args_t>
		static return_t method_function_adapter(required_t<type_t*>&& object, args_t&&... args) {
			if constexpr (!std::is_void_v<return_t>) {
				return (object.get()->*method)(std::forward<args_t>(args)...);
			} else {
				(object.get()->*method)(std::forward<args_t>(args)...);
			}
		}

		template <auto function, typename return_t, int env_count, bool use_this, typename... args_t>
		static JSValue function_data_proxy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* func_data) {
			JSClassID known_cid = static_cast<JSClassID>(magic);
			if constexpr (iris_is_coroutine<return_t>::value) {
				return function_coroutine_proxy_dispatch<decltype(function), use_this, return_t, args_t...>(ctx, function, this_val, argc, argv, func_data, env_count, known_cid);
			} else {
				return function_proxy_dispatch<decltype(function), use_this, return_t, args_t...>(ctx, function, this_val, argc, argv, func_data, env_count, known_cid);
			}
		}

		template <auto function, typename return_t, bool use_this, typename... args_t, typename... envs_t>
		static JSValue make_function_callable_internal(JSContext* ctx, const char* name, JSValueConst prev_overload, envs_t&&... envs) {
			if constexpr (sizeof...(envs_t) > 0) {
				if constexpr (use_this) {
					check_matched_parameters<std::tuple<std::tuple_element_t<0, std::tuple<args_t...>>, envs_t...>, std::tuple<args_t...>, sizeof...(envs_t)>();
				} else {
					check_matched_parameters<std::tuple<envs_t...>, std::tuple<args_t...>, sizeof...(envs_t)>();
				}
			}

			registry_t* reg = get_registry(ctx);
			constexpr int data_len = 1 + static_cast<int>(sizeof...(envs_t));
			JSValue data[data_len];
			data[0] = JS_DupValue(ctx, prev_overload);
			fill_js_array(ctx, data + 1, std::forward<envs_t>(envs)...);

			constexpr int arity = static_cast<int>(sizeof...(args_t)) - (use_this ? 1 : 0) - static_cast<int>(sizeof...(envs_t));
			JSValue fn = JS_NewCFunctionData2(
				ctx,
				&iris_quickjs_t::function_data_proxy<function, return_t, static_cast<int>(sizeof...(envs_t)), use_this, args_t...>,
				name != nullptr ? name : "",
				arity > 0 ? arity : 0,
				static_cast<int>(reg->object_class_id),
				data_len,
				data);

			for (int i = 0; i < data_len; i++) {
				JS_FreeValue(ctx, data[i]);
			}
			return fn;
		}

		static void fill_js_array(JSContext*, JSValue*) {}
		template <typename first_t, typename... rest_t>
		static void fill_js_array(JSContext* ctx, JSValue* out, first_t&& first, rest_t&&... rest) {
			*out = make_js_variable(ctx, std::forward<first_t>(first));
			fill_js_array(ctx, out + 1, std::forward<rest_t>(rest)...);
		}

		template <typename ptr_t>
		struct method_callable_dispatcher_t;

		template <typename return_t, typename type_t, typename... args_t>
		struct method_callable_dispatcher_t<return_t (type_t::*)(args_t...)> {
			template <auto method, typename subtype_t, typename... envs_t>
			static JSValue make(JSContext* ctx, const char* name, JSValueConst prev_overload, envs_t&&... envs) {
				using owner_t = std::conditional_t<std::is_void_v<subtype_t>, type_t, subtype_t>;
				return make_function_callable_internal<
					&method_function_adapter<method, return_t, type_t, args_t...>,
					return_t,
					true,
					required_t<owner_t*>&&,
					args_t...
				>(ctx, name, prev_overload, std::forward<envs_t>(envs)...);
			}
		};

		template <typename return_t, typename type_t, typename... args_t>
		struct method_callable_dispatcher_t<return_t (type_t::*)(args_t...) noexcept> : method_callable_dispatcher_t<return_t (type_t::*)(args_t...)> {};
		template <typename return_t, typename type_t, typename... args_t>
		struct method_callable_dispatcher_t<return_t (type_t::*)(args_t...) const> : method_callable_dispatcher_t<return_t (type_t::*)(args_t...)> {};
		template <typename return_t, typename type_t, typename... args_t>
		struct method_callable_dispatcher_t<return_t (type_t::*)(args_t...) const noexcept> : method_callable_dispatcher_t<return_t (type_t::*)(args_t...)> {};

		template <typename ptr_t>
		struct free_callable_dispatcher_t;

		template <typename return_t, typename... args_t>
		struct free_callable_dispatcher_t<return_t (*)(args_t...)> {
			template <auto func, typename... envs_t>
			static JSValue make(JSContext* ctx, const char* name, JSValueConst prev_overload, envs_t&&... envs) {
				return make_function_callable_internal<func, return_t, false, args_t...>(ctx, name, prev_overload, std::forward<envs_t>(envs)...);
			}
		};

		template <typename return_t, typename... args_t>
		struct free_callable_dispatcher_t<return_t (*)(args_t...) noexcept> : free_callable_dispatcher_t<return_t (*)(args_t...)> {};

		template <auto ptr, typename subtype_t = void, typename... envs_t>
		static JSValue make_js_callable(JSContext* ctx, const char* name, JSValueConst prev_overload, envs_t&&... envs) {
			if constexpr (std::is_convertible_v<decltype(ptr), JSValue (*)(JSContext*, JSValueConst, int, JSValueConst*)> ||
				std::is_convertible_v<decltype(ptr), JSValue (*)(JSContext*, JSValueConst, int, JSValueConst*) noexcept>) {
				(void)prev_overload;
				return JS_NewCFunction(ctx, ptr, name != nullptr ? name : "", 0);
			} else if constexpr (std::is_member_function_pointer_v<decltype(ptr)>) {
				return method_callable_dispatcher_t<remove_cvref_t<decltype(ptr)>>::template make<ptr, subtype_t>(ctx, name, prev_overload, std::forward<envs_t>(envs)...);
			} else {
				return free_callable_dispatcher_t<remove_cvref_t<decltype(ptr)>>::template make<ptr>(ctx, name, prev_overload, std::forward<envs_t>(envs)...);
			}
		}

		// --- Functor (lambda) wrapping via internal boxed object ---
		template <typename functor_t, typename return_t, int env_count, typename... args_t>
		static JSValue functor_data_proxy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* func_data) {
			JSClassID known_cid = static_cast<JSClassID>(magic);
			// func_data[0] = prev_overload, func_data[1..env_count] = envs, func_data[1 + env_count] = functor holder object
			functor_t* fn = extract_object_ptr<functor_t>(ctx, func_data[1 + env_count], known_cid);
			IRIS_ASSERT(fn != nullptr);
			if constexpr (iris_is_coroutine<return_t>::value) {
				return function_coroutine_proxy_dispatch<functor_t, false, return_t, args_t...>(ctx, *fn, this_val, argc, argv, func_data, env_count, known_cid);
			} else {
				return function_proxy_dispatch<functor_t, false, return_t, args_t...>(ctx, *fn, this_val, argc, argv, func_data, env_count, known_cid);
			}
		}

		template <typename functor_t>
		static JSValue make_functor_box(JSContext* ctx, functor_t&& functor) {
			using val_t = remove_cvref_t<functor_t>;
			registry_t* reg = get_registry(ctx);
			constexpr size_t alignment = alignof(val_t) > alignof(object_header_t) ? alignof(val_t) : alignof(object_header_t);
			size_t header_offset = iris_to_alignment(sizeof(object_header_t), alignment);
			void* raw = js_malloc(ctx, header_offset + sizeof(val_t));
			if (raw == nullptr) {
				return JS_ThrowOutOfMemory(ctx);
			}
			object_header_t* hdr = new (raw) object_header_t();
			val_t* p = reinterpret_cast<val_t*>(static_cast<uint8_t*>(raw) + header_offset);
			new (p) val_t(std::forward<functor_t>(functor));
			hdr->type_hash = reinterpret_cast<const void*>(get_hash<val_t>());
			hdr->vtable = &get_object_vtable<val_t>();
			hdr->instance = p;
			hdr->is_view = false;

			JSValue box = JS_NewObjectProtoClass(ctx, JS_NULL, reg->object_class_id);
			if (JS_IsException(box)) {
				p->~val_t();
				js_free(ctx, raw);
				return box;
			}
			JS_SetOpaque(box, hdr);
			return box;
		}

		template <typename functor_t, typename return_t, typename class_t, typename... args_t, typename... envs_t>
		static JSValue make_functor_callable_impl(JSContext* ctx, const char* name, functor_t&& functor, JSValueConst prev_overload, envs_t&&... envs) {
			using val_t = remove_cvref_t<functor_t>;
			constexpr int env_count = static_cast<int>(sizeof...(envs_t));
			constexpr int data_len = 2 + env_count;
			JSValue data[data_len];
			data[0] = JS_DupValue(ctx, prev_overload);
			fill_js_array(ctx, data + 1, std::forward<envs_t>(envs)...);
			data[1 + env_count] = make_functor_box(ctx, std::forward<functor_t>(functor));

			if (JS_IsException(data[1 + env_count])) {
				for (int i = 0; i <= env_count; i++) {
					JS_FreeValue(ctx, data[i]);
				}
				return JS_EXCEPTION;
			}

			registry_t* reg = get_registry(ctx);
			constexpr int arity = static_cast<int>(sizeof...(args_t)) - env_count;
			JSValue fn = JS_NewCFunctionData2(
				ctx,
				&iris_quickjs_t::functor_data_proxy<val_t, return_t, env_count, args_t...>,
				name != nullptr ? name : "",
				arity > 0 ? arity : 0,
				static_cast<int>(reg->object_class_id),
				data_len,
				data);

			for (int i = 0; i < data_len; i++) {
				JS_FreeValue(ctx, data[i]);
			}
			return fn;
		}

		template <typename functor_t, typename return_t, typename class_t, typename... args_t, typename... envs_t>
		static JSValue make_functor_callable(JSContext* ctx, const char* name, functor_t&& f, return_t (class_t::*)(args_t...), JSValueConst prev, envs_t&&... envs) {
			return make_functor_callable_impl<functor_t, return_t, class_t, args_t...>(ctx, name, std::forward<functor_t>(f), prev, std::forward<envs_t>(envs)...);
		}
		template <typename functor_t, typename return_t, typename class_t, typename... args_t, typename... envs_t>
		static JSValue make_functor_callable(JSContext* ctx, const char* name, functor_t&& f, return_t (class_t::*)(args_t...) const, JSValueConst prev, envs_t&&... envs) {
			return make_functor_callable_impl<functor_t, return_t, class_t, args_t...>(ctx, name, std::forward<functor_t>(f), prev, std::forward<envs_t>(envs)...);
		}
		template <typename functor_t, typename return_t, typename class_t, typename... args_t, typename... envs_t>
		static JSValue make_functor_callable(JSContext* ctx, const char* name, functor_t&& f, return_t (class_t::*)(args_t...) noexcept, JSValueConst prev, envs_t&&... envs) {
			return make_functor_callable_impl<functor_t, return_t, class_t, args_t...>(ctx, name, std::forward<functor_t>(f), prev, std::forward<envs_t>(envs)...);
		}
		template <typename functor_t, typename return_t, typename class_t, typename... args_t, typename... envs_t>
		static JSValue make_functor_callable(JSContext* ctx, const char* name, functor_t&& f, return_t (class_t::*)(args_t...) const noexcept, JSValueConst prev, envs_t&&... envs) {
			return make_functor_callable_impl<functor_t, return_t, class_t, args_t...>(ctx, name, std::forward<functor_t>(f), prev, std::forward<envs_t>(envs)...);
		}

		// --- Forward helpers ---
		template <typename return_t, typename type_t, typename... args_t>
		static JSValue forward_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, return_t (type_t::*method)(args_t...)) {
			return forward_method_internal<decltype(method), return_t, type_t, args_t...>(ctx, this_val, argc, argv, method);
		}
		template <typename return_t, typename type_t, typename... args_t>
		static JSValue forward_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, return_t (type_t::*method)(args_t...) const) {
			return forward_method_internal<decltype(method), return_t, type_t, args_t...>(ctx, this_val, argc, argv, method);
		}
		template <typename return_t, typename type_t, typename... args_t>
		static JSValue forward_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, return_t (type_t::*method)(args_t...) noexcept) {
			return forward_method_internal<decltype(method), return_t, type_t, args_t...>(ctx, this_val, argc, argv, method);
		}
		template <typename return_t, typename type_t, typename... args_t>
		static JSValue forward_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, return_t (type_t::*method)(args_t...) const noexcept) {
			return forward_method_internal<decltype(method), return_t, type_t, args_t...>(ctx, this_val, argc, argv, method);
		}

		template <typename function_t, typename return_t, typename type_t, typename... args_t>
		static JSValue forward_method_internal(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, const function_t& method) {
			auto adapter = [&method](required_t<type_t*>&& object, args_t&&... args) {
				if constexpr (!std::is_void_v<return_t>) {
					return (object.get()->*method)(std::forward<args_t>(args)...);
				} else {
					(object.get()->*method)(std::forward<args_t>(args)...);
				}
			};
			if constexpr (iris_is_coroutine<return_t>::value) {
				return function_coroutine_proxy_dispatch<decltype(adapter), true, return_t, required_t<type_t*>&&, args_t...>(ctx, adapter, this_val, argc, argv, nullptr, 0);
			} else {
				return function_proxy_dispatch<decltype(adapter), true, return_t, required_t<type_t*>&&, args_t...>(ctx, adapter, this_val, argc, argv, nullptr, 0);
			}
		}

		template <typename return_t, typename... args_t>
		static JSValue forward_function(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, return_t (*fn)(args_t...)) {
			return forward_function_internal<decltype(fn), return_t, args_t...>(ctx, this_val, argc, argv, fn);
		}
		template <typename return_t, typename... args_t>
		static JSValue forward_function(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, return_t (*fn)(args_t...) noexcept) {
			return forward_function_internal<decltype(fn), return_t, args_t...>(ctx, this_val, argc, argv, fn);
		}

		template <typename function_t, typename return_t, typename... args_t>
		static JSValue forward_function_internal(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, const function_t& fn) {
			if constexpr (iris_is_coroutine<return_t>::value) {
				return function_coroutine_proxy_dispatch<function_t, false, return_t, args_t...>(ctx, fn, this_val, argc, argv, nullptr, 0);
			} else {
				return function_proxy_dispatch<function_t, false, return_t, args_t...>(ctx, fn, this_val, argc, argv, nullptr, 0);
			}
		}

		template <typename function_t, typename return_t, typename type_t, typename... args_t>
		static JSValue forward_functor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, function_t&& f, return_t (type_t::*)(args_t...)) {
			return forward_function_internal<function_t, return_t, args_t...>(ctx, this_val, argc, argv, f);
		}
		template <typename function_t, typename return_t, typename type_t, typename... args_t>
		static JSValue forward_functor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, function_t&& f, return_t (type_t::*)(args_t...) const) {
			return forward_function_internal<function_t, return_t, args_t...>(ctx, this_val, argc, argv, f);
		}
		template <typename function_t, typename return_t, typename type_t, typename... args_t>
		static JSValue forward_functor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, function_t&& f, return_t (type_t::*)(args_t...) noexcept) {
			return forward_function_internal<function_t, return_t, args_t...>(ctx, this_val, argc, argv, f);
		}
		template <typename function_t, typename return_t, typename type_t, typename... args_t>
		static JSValue forward_functor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, function_t&& f, return_t (type_t::*)(args_t...) const noexcept) {
			return forward_function_internal<function_t, return_t, args_t...>(ctx, this_val, argc, argv, f);
		}

		// --- Object constructor (set_current_new) ---
		template <typename type_t, typename args_tuple_t, typename creator_t, int index, typename... params_t>
		static auto invoke_create_impl(type_t* p, JSContext* ctx, creator_t func, int argc, JSValueConst* argv, JSValueConst* func_data, int env_count, params_t&&... params) {
			if constexpr (index < std::tuple_size_v<args_tuple_t>) {
				using arg_t = std::tuple_element_t<index, args_tuple_t>;
				auto [slot_val, missing] = resolve_arg_slot(JS_UNDEFINED, argc, argv, func_data, env_count, false, index);
				(void)missing;
				arg_holder_t<arg_t> holder(ctx, slot_val);
				return invoke_create_impl<type_t, args_tuple_t, creator_t, index + 1>(p, ctx, func, argc, argv, func_data, env_count, std::forward<params_t>(params)..., holder.get());
			} else {
				return func(iris_quickjs_t(ctx), p, std::forward<params_t>(params)...);
			}
		}

		template <typename type_t, typename args_tuple_t, int index, typename... params_t>
		static size_t invoke_sizeof_impl(JSContext* ctx, int argc, JSValueConst* argv, JSValueConst* func_data, int env_count, params_t&&... params) {
			if constexpr (index < std::tuple_size_v<args_tuple_t>) {
				using arg_t = std::tuple_element_t<index, args_tuple_t>;
				auto [slot_val, missing] = resolve_arg_slot(JS_UNDEFINED, argc, argv, func_data, env_count, false, index);
				(void)missing;
				arg_holder_t<arg_t> holder(ctx, slot_val);
				return invoke_sizeof_impl<type_t, args_tuple_t, index + 1>(ctx, argc, argv, func_data, env_count, std::forward<params_t>(params)..., holder.get());
			} else {
				return get_js_sizeof<type_t>(std::forward<params_t>(params)...);
			}
		}

		template <auto ptr, typename return_t, typename type_t, int env_count, typename... args_t>
		static JSValue new_object_proxy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* func_data) {
			(void)this_val;
			JSClassID obj_cid = static_cast<JSClassID>(magic);
			// func_data[0] = ctor, func_data[1] = proto, func_data[2..1+env_count] = envs
			JSValueConst* env_base = func_data + 1;
			if constexpr (sizeof...(args_t) > 0) {
				if (!check_call_parameters<args_t...>(ctx, JS_UNDEFINED, argc, argv, env_base, env_count, false, 0, true, obj_cid)) {
					return JS_EXCEPTION;
				}
			}

			JSValueConst ctor = func_data[0];
			JSValueConst proto = func_data[1];
			if constexpr (!is_shared_ref_t<return_t>::value) {
				size_t obj_size = sizeof(type_t);
				if constexpr (has_js_sizeof<type_t>::value) {
					obj_size = invoke_sizeof_impl<type_t, std::tuple<cast_arg_type_t<args_t>...>, 0>(ctx, argc, argv, env_base, env_count);
					if (obj_size < sizeof(type_t)) {
						return throw_error(ctx, "error.new", "iris_quickjs_t::new_object() -> Size too small for %s.\n", get_js_name<type_t>());
					}
				}

				if (!JS_IsObject(proto)) {
					return throw_type_error(ctx, "error.new", "Invalid constructor prototype for %s.\n", get_js_name<type_t>());
				}

				constexpr size_t alignment = alignof(type_t) > alignof(object_header_t) ? alignof(type_t) : alignof(object_header_t);
				size_t header_offset = iris_to_alignment(sizeof(object_header_t), alignment);
				void* raw = js_malloc(ctx, header_offset + obj_size);
				if (raw == nullptr) {
					return JS_ThrowOutOfMemory(ctx);
				}

				object_header_t* hdr = new (raw) object_header_t();
				type_t* p = reinterpret_cast<type_t*>(static_cast<uint8_t*>(raw) + header_offset);

				auto result = invoke_create_impl<type_t, std::tuple<cast_arg_type_t<args_t>...>, decltype(ptr), 0>(p, ctx, ptr, argc, argv, env_base, env_count);
				if (!result) {
					js_free(ctx, raw);
					return throw_error(ctx, "error.new", "Unable to create object of type %s: %s\n", get_js_name<type_t>(), result.message.c_str());
				}
				IRIS_ASSERT(result.value() == p);

				hdr->type_hash = reinterpret_cast<const void*>(get_hash<type_t>());
				hdr->vtable = &get_object_vtable<type_t>();
				hdr->instance = p;
				hdr->is_view = false;
				if (ctor_data_t* cd = static_cast<ctor_data_t*>(JS_GetOpaque(ctor, JS_GetClassID(ctor)))) {
					if (cd->magic == ctor_data_t::magic_value) {
						hdr->ctor_class_id = cd->ctor_class_id;
						hdr->base_hash = cd->base_hash;
					}
				}

				JSValue obj = JS_NewObjectProtoClass(ctx, proto, obj_cid);
				if (JS_IsException(obj)) {
					p->~type_t();
					js_free(ctx, raw);
					return obj;
				}
				JS_SetOpaque(obj, hdr);
				if constexpr (has_js_initialize<type_t>::value) {
					iris_quickjs_traits_t<type_t>::type::js_initialize(iris_quickjs_t(ctx), obj, p);
				}
				return obj;
			} else {
				auto result = invoke_create_impl<type_t, std::tuple<cast_arg_type_t<args_t>...>, decltype(ptr), 0>(static_cast<type_t*>(nullptr), ctx, ptr, argc, argv, env_base, env_count);
				if (!result) {
					return throw_error(ctx, "error.new", "Unable to create shared object of type %s.\n", get_js_name<type_t>());
				}
				return native_make_object_view_with_ctor<type_t>(ctx, ctor, result.get());
			}
		}

		template <auto ptr, typename return_t, typename key_t, typename type_t, typename... args_t, typename... envs_t>
		void set_current_new_internal(return_t (*)(iris_quickjs_t, type_t*, args_t...), key_t&& key, envs_t&&... envs) {
			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));

			if constexpr (sizeof...(envs_t) > 0) {
				check_matched_parameters<std::tuple<envs_t...>, std::tuple<std::remove_reference_t<args_t>...>, sizeof...(envs_t)>();
			}

			registry_t* reg = get_registry(ctx);
			constexpr int data_len = 2 + static_cast<int>(sizeof...(envs_t));
			JSValue data[data_len];
			data[0] = JS_DupValue(ctx, current);
			data[1] = JS_GetPropertyStr(ctx, current, "prototype");
			fill_js_array(ctx, data + 2, std::forward<envs_t>(envs)...);

			constexpr int arity = static_cast<int>(sizeof...(args_t)) - static_cast<int>(sizeof...(envs_t));
			std::string name = key_to_string(key);
			JSValue fn = JS_NewCFunctionData2(
				ctx,
				&iris_quickjs_t::new_object_proxy<ptr, return_t, type_t, static_cast<int>(sizeof...(envs_t)), args_t...>,
				name.c_str(),
				arity > 0 ? arity : 0,
				static_cast<int>(reg->object_class_id),
				data_len,
				data);

			for (int i = 0; i < data_len; i++) {
				JS_FreeValue(ctx, data[i]);
			}

			if (JS_IsException(fn)) {
				extract_exception(ctx);
				return;
			}

			// wire into `new Type(...)` constructor call if current is a registered ctor
			ctor_data_t* cd = get_ctor_data(ctx, current);
			if (cd != nullptr) {
				JS_FreeValue(ctx, cd->new_handler);
				cd->new_handler = JS_DupValue(ctx, fn);
			}

			// also bind as static factory method `Type.<key>(...)`
			JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
			if (atom != JS_ATOM_NULL) {
				if (JS_SetProperty(ctx, current, atom, fn) < 0) {
					extract_exception(ctx);
				}
				JS_FreeAtom(ctx, atom);
			} else {
				JS_FreeValue(ctx, fn);
				extract_exception(ctx);
			}
		}

		// --- Property getter / setter proxies ---
		template <typename ptr_t>
		struct member_object_traits_t;
		template <typename value_t, typename class_t>
		struct member_object_traits_t<value_t class_t::*> {
			using value = value_t;
			using owner = class_t;
		};

		template <typename ptr_t>
		struct member_callable_traits_t;
		template <typename return_t, typename class_t, typename... args_t>
		struct member_callable_traits_t<return_t (class_t::*)(args_t...)> {
			using owner = class_t;
			using result = return_t;
			using args_tuple = std::tuple<args_t...>;
			static constexpr size_t arg_count = sizeof...(args_t);
		};
		template <typename return_t, typename class_t, typename... args_t>
		struct member_callable_traits_t<return_t (class_t::*)(args_t...) noexcept> : member_callable_traits_t<return_t (class_t::*)(args_t...)> {};
		template <typename return_t, typename class_t, typename... args_t>
		struct member_callable_traits_t<return_t (class_t::*)(args_t...) const> : member_callable_traits_t<return_t (class_t::*)(args_t...)> {};
		template <typename return_t, typename class_t, typename... args_t>
		struct member_callable_traits_t<return_t (class_t::*)(args_t...) const noexcept> : member_callable_traits_t<return_t (class_t::*)(args_t...)> {};
		template <typename return_t, typename first_t, typename... args_t>
		struct member_callable_traits_t<return_t (*)(first_t, args_t...)> {
			using owner = std::remove_pointer_t<first_t>;
			using result = return_t;
			using args_tuple = std::tuple<args_t...>;
			static constexpr size_t arg_count = sizeof...(args_t);
		};

		template <typename functor_t>
		struct functor_property_traits_t;
		template <typename functor_t, typename return_t, typename... args_t>
		struct functor_property_traits_t<return_t (functor_t::*)(args_t...)> {
			using result = return_t;
			using args_tuple = std::tuple<args_t...>;
			static constexpr size_t arg_count = sizeof...(args_t);
		};
		template <typename functor_t, typename return_t, typename... args_t>
		struct functor_property_traits_t<return_t (functor_t::*)(args_t...) const> : functor_property_traits_t<return_t (functor_t::*)(args_t...)> {};

		template <typename functor_t>
		using functor_property_owner_t = std::conditional_t<
			std::is_pointer_v<std::tuple_element_t<0, typename functor_property_traits_t<decltype(&functor_t::operator ())>::args_tuple>>,
			std::remove_pointer_t<std::tuple_element_t<0, typename functor_property_traits_t<decltype(&functor_t::operator ())>::args_tuple>>,
			std::remove_reference_t<std::tuple_element_t<0, typename functor_property_traits_t<decltype(&functor_t::operator ())>::args_tuple>>>;

		template <typename owner_t>
		static owner_t* check_property_owner(JSContext* ctx, JSValueConst this_val, JSClassID known_cid = JS_INVALID_CLASS_ID) {
			object_header_t* hdr = get_object_header_fast(ctx, this_val, known_cid);
			if (hdr == nullptr || !check_object_header_type<owner_t>(ctx, this_val, hdr)) {
				throw_type_error(ctx, "error.parameter", "Property owner must be an instance of %s.\n", get_js_name<owner_t>());
				return nullptr;
			}
			owner_t* obj = extract_object_ptr_from_header<owner_t>(ctx, this_val, hdr);
			if (obj == nullptr) {
				throw_type_error(ctx, "error.parameter", "Property owner of type %s is null or expired.\n", get_js_name<owner_t>());
				return nullptr;
			}
			if constexpr (has_js_check<owner_t>::value) {
				if (!iris_quickjs_traits_t<owner_t>::type::js_check(iris_quickjs_t(ctx), this_val, obj)) {
					throw_type_error(ctx, "error.parameter", "Property owner of type %s is invalid.\n", get_js_name<owner_t>());
					return nullptr;
				}
			}
			return obj;
		}

		template <auto prop, typename owner_t, typename prop_type_t = decltype(prop)>
		static JSValue property_get_proxy(JSContext* ctx, JSValueConst this_val, int magic) {
			owner_t* obj = check_property_owner<owner_t>(ctx, this_val, static_cast<JSClassID>(magic));
			if (obj == nullptr) {
				return JS_EXCEPTION;
			}
			return make_js_variable(ctx, obj->*prop);
		}

		template <auto prop, typename owner_t, typename prop_type_t = decltype(prop)>
		static JSValue property_set_proxy(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic) {
			JSClassID obj_cid = static_cast<JSClassID>(magic);
			owner_t* obj = check_property_owner<owner_t>(ctx, this_val, obj_cid);
			if (obj == nullptr) {
				return JS_EXCEPTION;
			}
			using field_t = std::remove_reference_t<decltype(obj->*prop)>;
			if constexpr (std::is_const_v<field_t>) {
				(void)val;
				return throw_type_error(ctx, "error.exec", "Cannot modify const member of type %s.\n", get_js_name<owner_t>());
			} else {
				if (!check_single_parameter<field_t>(ctx, val, false, obj_cid)) {
					return throw_type_error(ctx, "error.parameter", "Invalid value for property of type %s.\n", get_js_name<field_t>());
				}
				arg_holder_t<cast_arg_type_t<field_t>> holder(ctx, val, obj_cid);
				obj->*prop = holder.get();
				return JS_UNDEFINED;
			}
		}

		template <auto getter, typename subtype_t, typename getter_type_t = decltype(getter)>
		static JSValue property_custom_get_proxy(JSContext* ctx, JSValueConst this_val, int magic) {
			using traits_t = member_callable_traits_t<decltype(getter)>;
			using owner_t = std::conditional_t<std::is_void_v<subtype_t>, typename traits_t::owner, subtype_t>;
			static_assert(!std::is_void_v<typename traits_t::result>, "A property getter must not return void.");
			static_assert(!is_optional_result<remove_cvref_t<typename traits_t::result>>::value, "Property getters returning optional_result_t are not supported.");
			static_assert(traits_t::arg_count == 0, "A property getter must take no arguments besides the owner.");

			owner_t* obj = check_property_owner<owner_t>(ctx, this_val, static_cast<JSClassID>(magic));
			if (obj == nullptr) {
				return JS_EXCEPTION;
			}
			if constexpr (std::is_member_function_pointer_v<decltype(getter)>) {
				return make_js_variable(ctx, (obj->*getter)());
			} else {
				return make_js_variable(ctx, getter(obj));
			}
		}

		template <auto setter, typename subtype_t, typename setter_type_t = decltype(setter)>
		static JSValue property_custom_set_proxy(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic) {
			using traits_t = member_callable_traits_t<decltype(setter)>;
			using owner_t = std::conditional_t<std::is_void_v<subtype_t>, typename traits_t::owner, subtype_t>;
			static_assert(!is_optional_result<remove_cvref_t<typename traits_t::result>>::value, "Property setters returning optional_result_t are not supported.");
			static_assert(traits_t::arg_count == 1, "A property setter must take exactly one value argument besides the owner.");

			JSClassID obj_cid = static_cast<JSClassID>(magic);
			owner_t* obj = check_property_owner<owner_t>(ctx, this_val, obj_cid);
			if (obj == nullptr) {
				return JS_EXCEPTION;
			}
			using param_t = std::tuple_element_t<0, typename traits_t::args_tuple>;
			if (!check_single_parameter<param_t>(ctx, val, false, obj_cid)) {
				return throw_type_error(ctx, "error.parameter", "Invalid value for property of type %s.\n", get_js_name<param_t>());
			}
			arg_holder_t<cast_arg_type_t<param_t>> holder(ctx, val, obj_cid);
			if constexpr (std::is_member_function_pointer_v<decltype(setter)>) {
				(obj->*setter)(holder.get());
			} else {
				setter(obj, holder.get());
			}
			return JS_UNDEFINED;
		}

		static JSValue property_readonly_set_proxy(JSContext* ctx, JSValueConst, int, JSValueConst*) {
			return throw_type_error(ctx, "error.exec", "Cannot modify a read-only property.\n");
		}

		template <typename owner_t, typename getter_t>
		static JSValue property_functor_get_proxy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* func_data) {
			(void)argc;
			(void)argv;
			JSClassID obj_cid = static_cast<JSClassID>(magic);
			getter_t* functor = extract_object_ptr<getter_t>(ctx, func_data[0], obj_cid);
			owner_t* obj = check_property_owner<owner_t>(ctx, this_val, obj_cid);
			if (functor == nullptr || obj == nullptr) {
				return JS_EXCEPTION;
			}
			using traits_t = functor_property_traits_t<decltype(&getter_t::operator ())>;
			using first_t = std::tuple_element_t<0, typename traits_t::args_tuple>;
			if constexpr (std::is_pointer_v<first_t>) {
				return make_js_variable(ctx, (*functor)(obj));
			} else {
				return make_js_variable(ctx, (*functor)(*obj));
			}
		}

		template <typename owner_t, typename setter_t>
		static JSValue property_functor_set_proxy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* func_data) {
			JSClassID obj_cid = static_cast<JSClassID>(magic);
			setter_t* functor = extract_object_ptr<setter_t>(ctx, func_data[0], obj_cid);
			owner_t* obj = check_property_owner<owner_t>(ctx, this_val, obj_cid);
			if (functor == nullptr || obj == nullptr) {
				return JS_EXCEPTION;
			}
			using traits_t = functor_property_traits_t<decltype(&setter_t::operator ())>;
			using first_t = std::tuple_element_t<0, typename traits_t::args_tuple>;
			using param_t = std::tuple_element_t<1, typename traits_t::args_tuple>;
			if (argc < 1 || !check_single_parameter<param_t>(ctx, argv[0], false, obj_cid)) {
				return throw_type_error(ctx, "error.parameter", "Invalid value for property of type %s.\n", get_js_name<param_t>());
			}
			arg_holder_t<cast_arg_type_t<param_t>> holder(ctx, argv[0], obj_cid);
			if constexpr (std::is_pointer_v<first_t>) {
				(*functor)(obj, holder.get());
			} else {
				(*functor)(*obj, holder.get());
			}
			return JS_UNDEFINED;
		}

		template <typename key_t, typename getter_t, typename... setter_t>
		void set_current_prop_functor_internal(key_t&& key, getter_t&& getter, setter_t&&... setter) {
			using getter_value_t = remove_cvref_t<getter_t>;
			static_assert(is_functor<getter_value_t>::value, "A property getter must be a functor.");
			using getter_traits_t = functor_property_traits_t<decltype(&getter_value_t::operator ())>;
			static_assert(getter_traits_t::arg_count == 1, "A property getter functor must take only the owner.");
			static_assert(!std::is_void_v<typename getter_traits_t::result>, "A property getter must not return void.");
			using owner_t = functor_property_owner_t<getter_value_t>;

			auto guard = write_fence();
			JSContext* ctx = context;
			IRIS_ASSERT(JS_IsObject(current));
			registry_t* reg = get_registry(ctx);
			JSValue target = resolve_member_target(ctx, current);
			JSAtom atom = to_atom(ctx, std::forward<key_t>(key));
			if (atom != JS_ATOM_NULL) {
				JSValue gbox = make_functor_box(ctx, std::forward<getter_t>(getter));
				JSValue gfn = JS_NewCFunctionData2(ctx, &iris_quickjs_t::property_functor_get_proxy<owner_t, getter_value_t>, "get", 0, static_cast<int>(reg->object_class_id), 1, &gbox);
				JS_FreeValue(ctx, gbox);

				JSValue sfn = JS_UNDEFINED;
				if constexpr (sizeof...(setter_t) != 0) {
					using setter_value_t = remove_cvref_t<std::tuple_element_t<0, std::tuple<setter_t...>>>;
					static_assert(sizeof...(setter_t) == 1, "Only one setter functor is allowed.");
					static_assert(is_functor<setter_value_t>::value, "A property setter must be a functor.");
					using setter_traits_t = functor_property_traits_t<decltype(&setter_value_t::operator ())>;
					static_assert(setter_traits_t::arg_count == 2, "A property setter functor must take owner and value.");
					JSValue sbox = make_functor_box(ctx, std::forward<setter_t>(setter)...);
					sfn = JS_NewCFunctionData2(ctx, &iris_quickjs_t::property_functor_set_proxy<functor_property_owner_t<setter_value_t>, setter_value_t>, "set", 1, static_cast<int>(reg->object_class_id), 1, &sbox);
					JS_FreeValue(ctx, sbox);
				} else {
					sfn = JS_NewCFunction2(ctx, &iris_quickjs_t::property_readonly_set_proxy, "set", 1, JS_CFUNC_generic, 0);
				}

				if (JS_DefinePropertyGetSet(ctx, target, atom, gfn, sfn, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE) < 0) {
					extract_exception(ctx);
				}
				JS_FreeAtom(ctx, atom);
			} else {
				extract_exception(ctx);
			}
			JS_FreeValue(ctx, target);
		}

		// --- Exotic proxy_view_t for in-place container access (M3) ---
		template <typename container_type>
		struct proxy_view_t {
			using container_t = container_type;
			using mutable_container_t = std::remove_const_t<container_type>;
			static constexpr bool const_view = std::is_const_v<container_type>;
			static constexpr bool map_view = iris_is_map<mutable_container_t>::value;
			static constexpr bool queue_view = !map_view && is_queue<mutable_container_t>::value;
			static constexpr bool heap_view = !map_view && !queue_view && is_heap<mutable_container_t>::value;
			static constexpr bool sequence_view = !map_view && !queue_view && !heap_view;

			container_t* ptr = nullptr;
			bool owned = false;
			JSValue owner = JS_UNDEFINED;

			proxy_view_t() = default;
			proxy_view_t(const proxy_view_t&) = delete;
			proxy_view_t& operator = (const proxy_view_t&) = delete;

			static void js_gc_mark(JSRuntime* rt, proxy_view_t* self, JS_MarkFunc* mark_func) {
				if (!JS_IsUndefined(self->owner)) {
					JS_MarkValue(rt, self->owner, mark_func);
				}
			}

			static void js_finalize(JSRuntime* rt, JSValueConst, proxy_view_t* self) noexcept {
				if (self->owned && self->ptr != nullptr) {
					const_cast<mutable_container_t*>(self->ptr)->~mutable_container_t();
					self->ptr = nullptr;
				}
				if (!JS_IsUndefined(self->owner)) {
					JS_FreeValueRT(rt, self->owner);
					self->owner = JS_UNDEFINED;
				}
			}

			// Fast O(1) extractor for exotic callbacks where QuickJS guarantees `obj` has our exotic_class_id
			static proxy_view_t* get_self_exotic(JSValueConst obj) noexcept {
				object_header_t* hdr = get_exotic_header_direct(obj);
				if (hdr == nullptr || hdr->type_hash != reinterpret_cast<const void*>(get_hash<proxy_view_t>())) {
					return nullptr;
				}
				return static_cast<proxy_view_t*>(hdr->instance);
			}

			static proxy_view_t* get_self(JSContext* ctx, JSValueConst val) {
				object_header_t* hdr = get_object_header(ctx, val);
				if (hdr == nullptr || hdr->type_hash != reinterpret_cast<const void*>(get_hash<proxy_view_t>())) {
					return nullptr;
				}
				return static_cast<proxy_view_t*>(hdr->instance);
			}

			static JSValue self_error(JSContext* ctx) {
				return throw_type_error(ctx, "error.parameter", "Expected a proxy of %s.\n", get_js_name<proxy_view_t>());
			}

			static bool parse_int_cstr(const char* s, int64_t& out) noexcept {
				if (s == nullptr || s[0] == '\0') {
					return false;
				}
				if (s[0] != '-' && (s[0] < '0' || s[0] > '9')) {
					return false;
				}
				char* end = nullptr;
				long long v = std::strtoll(s, &end, 10);
				if (end != s && *end == '\0') {
					out = static_cast<int64_t>(v);
					return true;
				}
				return false;
			}

			// Fast path: non-negative array-index atoms convert to JS_TAG_INT without any string allocation.
			static bool parse_int_atom(JSContext* ctx, JSAtom atom, int64_t& out) {
				JSValue kv = JS_AtomToValue(ctx, atom);
				if (JS_VALUE_GET_TAG(kv) == JS_TAG_INT) {
					out = static_cast<int64_t>(JS_VALUE_GET_INT(kv));
					return true;
				}
				if (!JS_IsString(kv)) {
					JS_FreeValue(ctx, kv);
					return false;
				}
				const char* s = JS_ToCString(ctx, kv);
				bool ok = parse_int_cstr(s, out);
				if (s != nullptr) {
					JS_FreeCString(ctx, s);
				}
				JS_FreeValue(ctx, kv);
				return ok;
			}

			static JSValue get_from_proto(JSContext* ctx, JSValueConst obj, JSAtom atom, JSValueConst receiver) {
				JSValue proto = JS_GetPrototype(ctx, obj);
				if (!JS_IsObject(proto)) {
					JS_FreeValue(ctx, proto);
					return JS_UNDEFINED;
				}
				(void)receiver;
				JSValue ret = JS_GetProperty(ctx, proto, atom);
				JS_FreeValue(ctx, proto);
				return ret;
			}

			// --- JSClassExoticMethods ---
			static int exotic_get_own_property(JSContext* ctx, JSPropertyDescriptor* desc, JSValueConst obj, JSAtom prop) {
				proxy_view_t* self = get_self_exotic(obj);
				if (self == nullptr) {
					return 0;
				}

				if constexpr (sequence_view) {
					JSValue kv = JS_AtomToValue(ctx, prop);
					int64_t idx = 0;
					bool is_idx = false;
					if (JS_VALUE_GET_TAG(kv) == JS_TAG_INT) {
						idx = static_cast<int64_t>(JS_VALUE_GET_INT(kv));
						is_idx = true;
					} else if (JS_IsString(kv)) {
						const char* s = JS_ToCString(ctx, kv);
						if (s != nullptr) {
							if (std::strcmp(s, "length") == 0) {
								JS_FreeCString(ctx, s);
								JS_FreeValue(ctx, kv);
								if (desc != nullptr) {
									desc->flags = JS_PROP_CONFIGURABLE;
									desc->value = JS_NewInt64(ctx, static_cast<int64_t>(self->ptr->size()));
									desc->getter = JS_UNDEFINED;
									desc->setter = JS_UNDEFINED;
								}
								return 1;
							}
							is_idx = parse_int_cstr(s, idx);
							JS_FreeCString(ctx, s);
						}
						JS_FreeValue(ctx, kv);
					} else {
						JS_FreeValue(ctx, kv);
					}

					if (is_idx) {
						int64_t sz = static_cast<int64_t>(self->ptr->size());
						if (idx < 0) {
							idx += sz;
						}
						if (idx >= 0 && idx < sz) {
							if (desc != nullptr) {
								desc->flags = JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE | (!const_view ? JS_PROP_WRITABLE : 0);
								desc->value = make_js_variable(ctx, (*self->ptr)[static_cast<size_t>(idx)]);
								desc->getter = JS_UNDEFINED;
								desc->setter = JS_UNDEFINED;
							}
							return 1;
						}
					}
					return 0;
				} else if constexpr (map_view) {
					using key_t = typename mutable_container_t::key_type;
					JSValue kv = JS_AtomToValue(ctx, prop);
					if (JS_IsSymbol(kv)) {
						JS_FreeValue(ctx, kv);
						return 0;
					}
					if constexpr (std::is_same_v<key_t, std::string>) {
						if (!JS_IsString(kv)) {
							JS_FreeValue(ctx, kv);
							return 0;
						}
						size_t len = 0;
						const char* s = JS_ToCStringLen(ctx, &len, kv);
						JS_FreeValue(ctx, kv);
						if (s == nullptr) {
							return 0;
						}
						std::string key(s, len);
						JS_FreeCString(ctx, s);
						auto it = self->ptr->find(key);
						if (it == self->ptr->end()) {
							return 0;
						}
						if (desc != nullptr) {
							desc->flags = JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE | (!const_view ? JS_PROP_WRITABLE : 0);
							desc->value = make_js_variable(ctx, it->second);
							desc->getter = JS_UNDEFINED;
							desc->setter = JS_UNDEFINED;
						}
						return 1;
					} else {
						bool key_ok = check_single_parameter<key_t>(ctx, kv, false);
						if (!key_ok) {
							if constexpr (std::is_integral_v<key_t> && !std::is_same_v<key_t, bool>) {
								int64_t parsed = 0;
								if (parse_int_atom(ctx, prop, parsed)) {
									JS_FreeValue(ctx, kv);
									auto it = self->ptr->find(static_cast<key_t>(parsed));
									if (it == self->ptr->end()) {
										return 0;
									}
									if (desc != nullptr) {
										desc->flags = JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE | (!const_view ? JS_PROP_WRITABLE : 0);
										desc->value = make_js_variable(ctx, it->second);
										desc->getter = JS_UNDEFINED;
										desc->setter = JS_UNDEFINED;
									}
									return 1;
								}
							}
							JS_FreeValue(ctx, kv);
							return 0;
						}
						key_t key = get_variable<key_t>(ctx, kv);
						JS_FreeValue(ctx, kv);
						auto it = self->ptr->find(key);
						if (it == self->ptr->end()) {
							return 0;
						}
						if (desc != nullptr) {
							desc->flags = JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE | (!const_view ? JS_PROP_WRITABLE : 0);
							desc->value = make_js_variable(ctx, it->second);
							desc->getter = JS_UNDEFINED;
							desc->setter = JS_UNDEFINED;
						}
						return 1;
					}
				} else {
					return 0;
				}
			}

			static int exotic_get_own_property_names(JSContext* ctx, JSPropertyEnum** ptab, uint32_t* plen, JSValueConst obj) {
				proxy_view_t* self = get_self_exotic(obj);
				if (self == nullptr) {
					*ptab = nullptr;
					*plen = 0;
					return 0;
				}

				if constexpr (sequence_view) {
					uint32_t n = static_cast<uint32_t>(self->ptr->size());
					if (n == 0) {
						*ptab = nullptr;
						*plen = 0;
						return 0;
					}
					JSPropertyEnum* tab = static_cast<JSPropertyEnum*>(js_malloc(ctx, sizeof(JSPropertyEnum) * n));
					if (tab == nullptr) {
						return -1;
					}
					for (uint32_t i = 0; i < n; i++) {
						tab[i].is_enumerable = true;
						tab[i].atom = JS_NewAtomUInt32(ctx, i);
					}
					*ptab = tab;
					*plen = n;
					return 0;
				} else if constexpr (map_view) {
					uint32_t n = static_cast<uint32_t>(self->ptr->size());
					if (n == 0) {
						*ptab = nullptr;
						*plen = 0;
						return 0;
					}
					JSPropertyEnum* tab = static_cast<JSPropertyEnum*>(js_malloc(ctx, sizeof(JSPropertyEnum) * n));
					if (tab == nullptr) {
						return -1;
					}
					uint32_t i = 0;
					for (const auto& pair : *self->ptr) {
						tab[i].is_enumerable = true;
						tab[i].atom = to_atom(ctx, pair.first);
						i++;
					}
					*ptab = tab;
					*plen = i;
					return 0;
				} else {
					*ptab = nullptr;
					*plen = 0;
					return 0;
				}
			}

			static int exotic_delete_property(JSContext* ctx, JSValueConst obj, JSAtom prop) {
				proxy_view_t* self = get_self_exotic(obj);
				if (self == nullptr) {
					return 0;
				}
				if constexpr (const_view) {
					throw_type_error(ctx, "error.exec", "Cannot delete property on a const proxy of %s.\n", get_js_name<proxy_view_t>());
					return -1;
				} else if constexpr (map_view) {
					using key_t = typename mutable_container_t::key_type;
					JSValue kv = JS_AtomToValue(ctx, prop);
					if (JS_IsSymbol(kv)) {
						JS_FreeValue(ctx, kv);
						return 0;
					}
					if constexpr (std::is_integral_v<key_t> && !std::is_same_v<key_t, bool>) {
						int64_t parsed = 0;
						if (parse_int_atom(ctx, prop, parsed)) {
							JS_FreeValue(ctx, kv);
							self->ptr->erase(static_cast<key_t>(parsed));
							return 1;
						}
					}
					if (check_single_parameter<key_t>(ctx, kv, false)) {
						key_t key = get_variable<key_t>(ctx, kv);
						JS_FreeValue(ctx, kv);
						self->ptr->erase(key);
						return 1;
					}
					JS_FreeValue(ctx, kv);
					return 0;
				} else {
					return 0;
				}
			}

			static int exotic_has_property(JSContext* ctx, JSValueConst obj, JSAtom atom) {
				if (exotic_get_own_property(ctx, nullptr, obj, atom) > 0) {
					return 1;
				}
				JSValue proto = JS_GetPrototype(ctx, obj);
				int has = JS_IsObject(proto) ? JS_HasProperty(ctx, proto, atom) : 0;
				JS_FreeValue(ctx, proto);
				return has;
			}

			static JSValue exotic_get_property(JSContext* ctx, JSValueConst obj, JSAtom atom, JSValueConst receiver) {
				proxy_view_t* self = get_self_exotic(obj);
				if (self == nullptr) {
					return JS_UNDEFINED;
				}

				if constexpr (sequence_view) {
					JSValue kv = JS_AtomToValue(ctx, atom);
					if (JS_VALUE_GET_TAG(kv) == JS_TAG_INT) {
						int32_t idx = JS_VALUE_GET_INT(kv);
						if (idx >= 0 && static_cast<size_t>(idx) < self->ptr->size()) {
							return make_js_variable(ctx, (*self->ptr)[static_cast<size_t>(idx)]);
						}
						return JS_UNDEFINED;
					}
					if (JS_IsString(kv)) {
						const char* s = JS_ToCString(ctx, kv);
						if (s != nullptr) {
							if (std::strcmp(s, "length") == 0) {
								JS_FreeCString(ctx, s);
								JS_FreeValue(ctx, kv);
								return JS_NewInt64(ctx, static_cast<int64_t>(self->ptr->size()));
							}
							int64_t idx = 0;
							bool is_idx = parse_int_cstr(s, idx);
							JS_FreeCString(ctx, s);
							if (is_idx) {
								JS_FreeValue(ctx, kv);
								int64_t sz = static_cast<int64_t>(self->ptr->size());
								if (idx < 0) {
									idx += sz;
								}
								if (idx < 0 || idx >= sz) {
									return JS_UNDEFINED;
								}
								return make_js_variable(ctx, (*self->ptr)[static_cast<size_t>(idx)]);
							}
						}
					}
					JS_FreeValue(ctx, kv);
					return get_from_proto(ctx, obj, atom, receiver);
				} else if constexpr (map_view) {
					JSPropertyDescriptor desc;
					if (exotic_get_own_property(ctx, &desc, obj, atom) > 0) {
						return desc.value;
					}
					return get_from_proto(ctx, obj, atom, receiver);
				} else {
					return get_from_proto(ctx, obj, atom, receiver);
				}
			}

			static int exotic_set_property(JSContext* ctx, JSValueConst obj, JSAtom atom, JSValueConst value, JSValueConst receiver, int flags) {
				(void)receiver;
				(void)flags;
				proxy_view_t* self = get_self_exotic(obj);
				if (self == nullptr) {
					self_error(ctx);
					return -1;
				}
				if constexpr (const_view) {
					throw_type_error(ctx, "error.exec", "Cannot modify a const proxy of %s.\n", get_js_name<proxy_view_t>());
					return -1;
				} else if constexpr (queue_view || heap_view) {
					throw_type_error(ctx, "error.exec", "Queue/heap proxies do not support property assignment; use push()/pop().\n");
					return -1;
				} else if constexpr (map_view) {
					using key_t = typename mutable_container_t::key_type;
					using mapped_t = typename mutable_container_t::mapped_type;
					if (!check_single_parameter<mapped_t>(ctx, value, false)) {
						throw_type_error(ctx, "error.parameter", "Map proxy expects a valid value of type %s.\n", get_js_name<mapped_t>());
						return -1;
					}
					JSValue kv = JS_AtomToValue(ctx, atom);
					if constexpr (std::is_integral_v<key_t> && !std::is_same_v<key_t, bool>) {
						int64_t parsed = 0;
						if (parse_int_atom(ctx, atom, parsed)) {
							JS_FreeValue(ctx, kv);
							arg_holder_t<cast_arg_type_t<mapped_t>> vholder(ctx, value);
							(*self->ptr)[static_cast<key_t>(parsed)] = vholder.get();
							return 1;
						}
					}
					if (!check_single_parameter<key_t>(ctx, kv, false)) {
						JS_FreeValue(ctx, kv);
						throw_type_error(ctx, "error.parameter", "Map proxy expects a valid key of type %s.\n", get_js_name<key_t>());
						return -1;
					}
					key_t key = get_variable<key_t>(ctx, kv);
					JS_FreeValue(ctx, kv);
					arg_holder_t<cast_arg_type_t<mapped_t>> vholder(ctx, value);
					(*self->ptr)[std::move(key)] = vholder.get();
					return 1;
				} else {
					using value_t = typename mutable_container_t::value_type;
					int64_t idx = 0;
					if (!parse_int_atom(ctx, atom, idx)) {
						throw_type_error(ctx, "error.parameter", "Sequence proxy expects an integer index.\n");
						return -1;
					}
					if (!check_single_parameter<value_t>(ctx, value, false)) {
						throw_type_error(ctx, "error.parameter", "Sequence proxy expects a valid element value.\n");
						return -1;
					}
					int64_t sz = static_cast<int64_t>(self->ptr->size());
					if (idx < 0) {
						idx += sz;
					}
					if (idx < 0 || idx >= sz) {
						throw_error(ctx, "error.parameter", "Sequence proxy index %lld out of range [0, %lld).\n", static_cast<long long>(idx), static_cast<long long>(sz));
						return -1;
					}
					arg_holder_t<cast_arg_type_t<value_t>> vholder(ctx, value);
					(*self->ptr)[static_cast<size_t>(idx)] = vholder.get();
					return 1;
				}
			}

			static const JSClassExoticMethods* js_exotic_methods() noexcept {
				static const JSClassExoticMethods methods = {
					&proxy_view_t::exotic_get_own_property,
					&proxy_view_t::exotic_get_own_property_names,
					&proxy_view_t::exotic_delete_property,
					nullptr,
					&proxy_view_t::exotic_has_property,
					&proxy_view_t::exotic_get_property,
					&proxy_view_t::exotic_set_property
				};
				return &methods;
			}

			// --- Sequence iterator (Symbol.iterator) ---
			struct seq_iter_state_t {
				JSValue proxy = JS_UNDEFINED;
				size_t index = 0;

				static void js_gc_mark(JSRuntime* rt, seq_iter_state_t* self, JS_MarkFunc* mark_func) {
					JS_MarkValue(rt, self->proxy, mark_func);
				}

				static void js_finalize(JSRuntime* rt, JSValueConst, seq_iter_state_t* self) noexcept {
					JS_FreeValueRT(rt, self->proxy);
					self->proxy = JS_UNDEFINED;
				}
			};

			static JSValue js_iter_next(JSContext* ctx, JSValueConst, int, JSValueConst*, int, JSValueConst* func_data) {
				seq_iter_state_t* state = extract_object_ptr<seq_iter_state_t>(ctx, func_data[0]);
				if (state == nullptr) {
					return JS_ThrowTypeError(ctx, "Invalid iterator state");
				}
				proxy_view_t* self = get_self(ctx, state->proxy);
				JSValue res = JS_NewObject(ctx);
				if constexpr (sequence_view) {
					if (self != nullptr && state->index < self->ptr->size()) {
						JS_SetPropertyStr(ctx, res, "value", make_js_variable(ctx, (*self->ptr)[state->index++]));
						JS_SetPropertyStr(ctx, res, "done", JS_FALSE);
						return res;
					}
				}
				JS_SetPropertyStr(ctx, res, "value", JS_UNDEFINED);
				JS_SetPropertyStr(ctx, res, "done", JS_TRUE);
				return res;
			}

			static JSValue js_iterator(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				seq_iter_state_t st;
				st.proxy = JS_DupValue(ctx, this_val);
				st.index = 0;
				JSValue box = make_functor_box(ctx, std::move(st));
				if (JS_IsException(box)) {
					JS_FreeValue(ctx, st.proxy);
					return box;
				}
				JSValue next_fn = JS_NewCFunctionData2(ctx, &proxy_view_t::js_iter_next, "next", 0, 0, 1, &box);
				JS_FreeValue(ctx, box);
				JSValue iter = JS_NewObject(ctx);
				JS_SetPropertyStr(ctx, iter, "next", next_fn);
				return iter;
			}

			// --- Container prototype methods ---
			static JSValue js_size(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				return self != nullptr ? make_js_variable(ctx, self->ptr->size()) : self_error(ctx);
			}

			static JSValue js_empty(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				return self != nullptr ? make_js_variable(ctx, self->ptr->empty()) : self_error(ctx);
			}

			static JSValue js_clear(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (!const_view) {
					if constexpr (queue_view || heap_view) {
						while (!self->ptr->empty()) {
							self->ptr->pop();
						}
					} else {
						self->ptr->clear();
					}
					return JS_UNDEFINED;
				} else {
					return throw_type_error(ctx, "error.exec", "Cannot clear a const proxy.\n");
				}
			}

			static JSValue js_clone(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (std::is_copy_constructible_v<mutable_container_t>) {
					return make_proxy_owned_object<proxy_view_t<mutable_container_t>>(ctx, *self->ptr);
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_front(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (queue_view) {
					if (self->ptr->empty()) {
						return throw_error(ctx, "error.exec", "front() on an empty queue.\n");
					}
					return make_js_variable(ctx, self->ptr->front());
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_back(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (queue_view && is_backable<mutable_container_t>::value) {
					if (self->ptr->empty()) {
						return throw_error(ctx, "error.exec", "back() on an empty queue.\n");
					}
					return make_js_variable(ctx, self->ptr->back());
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_top(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (heap_view) {
					if (self->ptr->empty()) {
						return throw_error(ctx, "error.exec", "top() on an empty heap.\n");
					}
					return make_js_variable(ctx, self->ptr->top());
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_push(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (!const_view && (queue_view || heap_view)) {
					using value_t = typename mutable_container_t::value_type;
					if (argc < 1 || !check_single_parameter<value_t>(ctx, argv[0], false)) {
						return throw_type_error(ctx, "error.parameter", "push() expects a valid element value.\n");
					}
					arg_holder_t<cast_arg_type_t<value_t>> h(ctx, argv[0]);
					self->ptr->push(h.get());
					return JS_UNDEFINED;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_pop(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (!const_view && (queue_view || heap_view)) {
					if (self->ptr->empty()) {
						return throw_error(ctx, "error.exec", "pop() on an empty queue/heap.\n");
					}
					self->ptr->pop();
					return JS_UNDEFINED;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_at(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (sequence_view) {
					if (argc < 1 || !JS_IsNumber(argv[0])) {
						return throw_type_error(ctx, "error.parameter", "at() expects an integer index.\n");
					}
					int64_t idx = 0;
					JS_ToInt64(ctx, &idx, argv[0]);
					int64_t sz = static_cast<int64_t>(self->ptr->size());
					if (idx < 0) {
						idx += sz;
					}
					if (idx < 0 || idx >= sz) {
						return throw_error(ctx, "error.parameter", "Sequence proxy index out of range.\n");
					}
					return make_js_variable(ctx, (*self->ptr)[static_cast<size_t>(idx)]);
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_resize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (!const_view && sequence_view) {
					if (argc < 1 || !JS_IsNumber(argv[0])) {
						return throw_type_error(ctx, "error.parameter", "resize() expects a non-negative integer.\n");
					}
					double d = 0;
					JS_ToFloat64(ctx, &d, argv[0]);
					int64_t n = static_cast<int64_t>(d);
					if (d < 0 || static_cast<double>(n) != d) {
						return throw_type_error(ctx, "error.parameter", "resize() expects a non-negative integer.\n");
					}
					self->ptr->resize(static_cast<size_t>(n));
					return JS_UNDEFINED;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_push_back(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (!const_view && sequence_view) {
					using value_t = typename mutable_container_t::value_type;
					if (argc < 1 || !check_single_parameter<value_t>(ctx, argv[0], false)) {
						return throw_type_error(ctx, "error.parameter", "push_back() expects a valid element value.\n");
					}
					arg_holder_t<cast_arg_type_t<value_t>> h(ctx, argv[0]);
					self->ptr->push_back(h.get());
					return JS_UNDEFINED;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_pop_back(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (!const_view && sequence_view) {
					if (self->ptr->empty()) {
						return throw_error(ctx, "error.exec", "pop_back() on an empty sequence.\n");
					}
					self->ptr->pop_back();
					return JS_UNDEFINED;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_insert(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (!const_view && map_view) {
					using key_t = typename mutable_container_t::key_type;
					using mapped_t = typename mutable_container_t::mapped_type;
					if (argc < 2 || !check_single_parameter<key_t>(ctx, argv[0], false) || !check_single_parameter<mapped_t>(ctx, argv[1], false)) {
						return throw_type_error(ctx, "error.parameter", "insert() expects a valid key and value.\n");
					}
					arg_holder_t<cast_arg_type_t<key_t>> kh(ctx, argv[0]);
					arg_holder_t<cast_arg_type_t<mapped_t>> vh(ctx, argv[1]);
					(*self->ptr)[kh.get()] = vh.get();
					return JS_UNDEFINED;
				} else if constexpr (!const_view && sequence_view) {
					using value_t = typename mutable_container_t::value_type;
					if (argc < 2 || !JS_IsNumber(argv[0]) || !check_single_parameter<value_t>(ctx, argv[1], false)) {
						return throw_type_error(ctx, "error.parameter", "insert() expects an index and valid value.\n");
					}
					int64_t idx = 0;
					JS_ToInt64(ctx, &idx, argv[0]);
					int64_t sz = static_cast<int64_t>(self->ptr->size());
					if (idx < 0) {
						idx += sz + 1;
					}
					if (idx < 0 || idx > sz) {
						return throw_error(ctx, "error.parameter", "insert() index out of range.\n");
					}
					arg_holder_t<cast_arg_type_t<value_t>> vh(ctx, argv[1]);
					self->ptr->insert(self->ptr->begin() + static_cast<size_t>(idx), vh.get());
					return JS_UNDEFINED;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_erase(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (!const_view && map_view) {
					using key_t = typename mutable_container_t::key_type;
					if (argc < 1 || !check_single_parameter<key_t>(ctx, argv[0], false)) {
						return throw_type_error(ctx, "error.parameter", "erase() expects a valid key.\n");
					}
					arg_holder_t<cast_arg_type_t<key_t>> kh(ctx, argv[0]);
					self->ptr->erase(kh.get());
					return JS_UNDEFINED;
				} else if constexpr (!const_view && sequence_view) {
					if (argc < 1 || !JS_IsNumber(argv[0])) {
						return throw_type_error(ctx, "error.parameter", "erase() expects an integer index.\n");
					}
					int64_t idx = 0;
					JS_ToInt64(ctx, &idx, argv[0]);
					int64_t sz = static_cast<int64_t>(self->ptr->size());
					if (idx < 0) {
						idx += sz;
					}
					if (idx < 0 || idx >= sz) {
						return throw_error(ctx, "error.parameter", "erase() index out of range.\n");
					}
					self->ptr->erase(self->ptr->begin() + static_cast<size_t>(idx));
					return JS_UNDEFINED;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_count(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (map_view) {
					using key_t = typename mutable_container_t::key_type;
					if (argc < 1 || !check_single_parameter<key_t>(ctx, argv[0], false)) {
						return throw_type_error(ctx, "error.parameter", "count() expects a valid key.\n");
					}
					arg_holder_t<cast_arg_type_t<key_t>> kh(ctx, argv[0]);
					return make_js_variable(ctx, self->ptr->count(kh.get()));
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_keys(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (map_view) {
					JSValue arr = JS_NewArray(ctx);
					uint32_t i = 0;
					for (const auto& pair : *self->ptr) {
						JS_SetPropertyUint32(ctx, arr, i++, make_js_variable(ctx, pair.first));
					}
					return arr;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_values(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (map_view) {
					JSValue arr = JS_NewArray(ctx);
					uint32_t i = 0;
					for (const auto& pair : *self->ptr) {
						JS_SetPropertyUint32(ctx, arr, i++, make_js_variable(ctx, pair.second));
					}
					return arr;
				} else {
					return self_error(ctx);
				}
			}

			static JSValue js_items(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
				proxy_view_t* self = get_self(ctx, this_val);
				if (self == nullptr) {
					return self_error(ctx);
				}
				if constexpr (map_view) {
					JSValue arr = JS_NewArray(ctx);
					uint32_t i = 0;
					for (const auto& pair : *self->ptr) {
						JSValue tuple = JS_NewArray(ctx);
						JS_SetPropertyUint32(ctx, tuple, 0, make_js_variable(ctx, pair.first));
						JS_SetPropertyUint32(ctx, tuple, 1, make_js_variable(ctx, pair.second));
						JS_SetPropertyUint32(ctx, arr, i++, tuple);
					}
					return arr;
				} else {
					return self_error(ctx);
				}
			}

			template <typename traits_t>
			static void js_registar(iris_quickjs_t js, traits_t) {
				js.set_current_method<&proxy_view_t::js_size>("size");
				js.set_current_method<&proxy_view_t::js_empty>("empty");
				if constexpr (std::is_copy_constructible_v<mutable_container_t>) {
					js.set_current_method<&proxy_view_t::js_clone>("clone");
				}

				if constexpr (map_view) {
					js.set_current_method<&proxy_view_t::js_count>("count");
					js.set_current_method<&proxy_view_t::js_keys>("keys");
					js.set_current_method<&proxy_view_t::js_values>("values");
					js.set_current_method<&proxy_view_t::js_items>("items");
					if constexpr (!const_view) {
						js.set_current_method<&proxy_view_t::js_insert>("insert");
						js.set_current_method<&proxy_view_t::js_erase>("erase");
						js.set_current_method<&proxy_view_t::js_clear>("clear");
					}
				} else if constexpr (queue_view) {
					js.set_current_method<&proxy_view_t::js_front>("front");
					if constexpr (is_backable<mutable_container_t>::value) {
						js.set_current_method<&proxy_view_t::js_back>("back");
					}
					if constexpr (!const_view) {
						js.set_current_method<&proxy_view_t::js_push>("push");
						js.set_current_method<&proxy_view_t::js_pop>("pop");
						js.set_current_method<&proxy_view_t::js_clear>("clear");
					}
				} else if constexpr (heap_view) {
					js.set_current_method<&proxy_view_t::js_top>("top");
					if constexpr (!const_view) {
						js.set_current_method<&proxy_view_t::js_push>("push");
						js.set_current_method<&proxy_view_t::js_pop>("pop");
						js.set_current_method<&proxy_view_t::js_clear>("clear");
					}
				} else {
					js.set_current_method<&proxy_view_t::js_at>("at");
					if constexpr (!const_view) {
						js.set_current_method<&proxy_view_t::js_insert>("insert");
						js.set_current_method<&proxy_view_t::js_erase>("erase");
						js.set_current_method<&proxy_view_t::js_clear>("clear");
						js.set_current_method<&proxy_view_t::js_resize>("resize");
						js.set_current_method<&proxy_view_t::js_push_back>("push_back");
						js.set_current_method<&proxy_view_t::js_pop_back>("pop_back");
					}

					// install [Symbol.iterator] on prototype for native `for..of` and `[...proxy]`
					JSContext* ctx = js.get_context();
					JSValue proto = resolve_member_target(ctx, js.current);
					JSValue global = JS_GetGlobalObject(ctx);
					JSValue sym_ctor = JS_GetPropertyStr(ctx, global, "Symbol");
					JSValue iter_sym = JS_GetPropertyStr(ctx, sym_ctor, "iterator");
					if (JS_IsSymbol(iter_sym)) {
						JSAtom iter_atom = JS_ValueToAtom(ctx, iter_sym);
						JSValue iter_fn = JS_NewCFunction(ctx, &proxy_view_t::js_iterator, "[Symbol.iterator]", 0);
						JS_DefinePropertyValue(ctx, proto, iter_atom, iter_fn, JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
						JS_FreeAtom(ctx, iter_atom);
					}
					JS_FreeValue(ctx, iter_sym);
					JS_FreeValue(ctx, sym_ctor);
					JS_FreeValue(ctx, global);
					JS_FreeValue(ctx, proto);
				}
			}
		};

		template <typename proxy_t>
		static JSValue make_proxy_view_object(JSContext* ctx, typename proxy_t::container_t* container, JSValueConst owner_obj) {
			IRIS_ASSERT(container != nullptr);
			iris_quickjs_t js(ctx);
			auto type = js.make_registry_type<proxy_t>();
			JSValue proto = JS_GetPropertyStr(ctx, type.get_value(), "prototype");
			js.deref(std::move(type));

			registry_t* reg = get_registry(ctx);
			constexpr size_t alignment = alignof(proxy_t) > alignof(object_header_t) ? alignof(proxy_t) : alignof(object_header_t);
			size_t header_offset = iris_to_alignment(sizeof(object_header_t), alignment);
			void* raw = js_malloc(ctx, header_offset + sizeof(proxy_t));
			if (raw == nullptr) {
				JS_FreeValue(ctx, proto);
				return JS_ThrowOutOfMemory(ctx);
			}

			object_header_t* hdr = new (raw) object_header_t();
			proxy_t* proxy = new (static_cast<uint8_t*>(raw) + header_offset) proxy_t();
			proxy->ptr = container;
			proxy->owned = false;
			proxy->owner = JS_IsObject(owner_obj) ? JS_DupValue(ctx, owner_obj) : JS_UNDEFINED;

			hdr->type_hash = reinterpret_cast<const void*>(get_hash<proxy_t>());
			hdr->vtable = &get_object_vtable<proxy_t>();
			hdr->instance = proxy;
			hdr->is_view = false;

			JSValue obj = JS_NewObjectProtoClass(ctx, proto, reg->exotic_class_id);
			JS_FreeValue(ctx, proto);
			if (JS_IsException(obj)) {
				JS_FreeValue(ctx, proxy->owner);
				proxy->~proxy_t();
				js_free(ctx, raw);
				return obj;
			}
			JS_SetOpaque(obj, hdr);
			return obj;
		}

		template <typename proxy_t>
		static JSValue make_proxy_owned_object(JSContext* ctx, const typename proxy_t::container_t& source) {
			using container_t = typename proxy_t::container_t;
			static_assert(!std::is_const_v<container_t>, "Owned proxy requires a mutable container.");

			iris_quickjs_t js(ctx);
			auto type = js.make_registry_type<proxy_t>();
			JSValue proto = JS_GetPropertyStr(ctx, type.get_value(), "prototype");
			js.deref(std::move(type));

			registry_t* reg = get_registry(ctx);
			constexpr size_t proxy_align = alignof(proxy_t) > alignof(object_header_t) ? alignof(proxy_t) : alignof(object_header_t);
			size_t proxy_offset = iris_to_alignment(sizeof(object_header_t), proxy_align);
			size_t container_offset = iris_to_alignment(proxy_offset + sizeof(proxy_t), alignof(container_t));
			void* raw = js_malloc(ctx, container_offset + sizeof(container_t));
			if (raw == nullptr) {
				JS_FreeValue(ctx, proto);
				return JS_ThrowOutOfMemory(ctx);
			}

			object_header_t* hdr = new (raw) object_header_t();
			proxy_t* proxy = new (static_cast<uint8_t*>(raw) + proxy_offset) proxy_t();
			proxy->ptr = new (static_cast<uint8_t*>(raw) + container_offset) container_t(source);
			proxy->owned = true;
			proxy->owner = JS_UNDEFINED;

			hdr->type_hash = reinterpret_cast<const void*>(get_hash<proxy_t>());
			hdr->vtable = &get_object_vtable<proxy_t>();
			hdr->instance = proxy;
			hdr->is_view = false;

			JSValue obj = JS_NewObjectProtoClass(ctx, proto, reg->exotic_class_id);
			JS_FreeValue(ctx, proto);
			if (JS_IsException(obj)) {
				proxy->ptr->~container_t();
				proxy->~proxy_t();
				js_free(ctx, raw);
				return obj;
			}
			JS_SetOpaque(obj, hdr);
			return obj;
		}

		template <auto ptr, typename subtype_t, typename ptr_type_t = decltype(ptr)>
		static JSValue property_proxy_get_proxy(JSContext* ctx, JSValueConst this_val, int magic) {
			using traits_t = member_object_traits_t<decltype(ptr)>;
			using owner_t = std::conditional_t<std::is_void_v<subtype_t>, typename traits_t::owner, subtype_t>;
			using member_t = typename traits_t::value;

			owner_t* obj = check_property_owner<owner_t>(ctx, this_val, static_cast<JSClassID>(magic));
			if (obj == nullptr) {
				return JS_EXCEPTION;
			}
			return make_proxy_view_object<proxy_view_t<member_t>>(ctx, &(obj->*ptr), this_val);
		}

		template <auto ptr, typename subtype_t, typename ptr_type_t = decltype(ptr)>
		static JSValue property_proxy_set_proxy(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic) {
			using traits_t = member_object_traits_t<decltype(ptr)>;
			using owner_t = std::conditional_t<std::is_void_v<subtype_t>, typename traits_t::owner, subtype_t>;
			using member_t = typename traits_t::value;

			owner_t* obj = check_property_owner<owner_t>(ctx, this_val, static_cast<JSClassID>(magic));
			if (obj == nullptr) {
				return JS_EXCEPTION;
			}

			member_t& member = obj->*ptr;

			// assign from another proxy of the same container type (mutable or const)
			if (auto* source = get_variable<proxy_view_t<member_t>*>(ctx, val)) {
				member = *source->ptr;
				return JS_UNDEFINED;
			}
			if (auto* source_const = get_variable<proxy_view_t<const member_t>*>(ctx, val)) {
				member = *source_const->ptr;
				return JS_UNDEFINED;
			}

			// assign from JS Array / Object
			if (JS_IsObject(val)) {
				if constexpr (is_queue<member_t>::value || is_heap<member_t>::value) {
					using elem_t = typename member_t::value_type;
					int64_t len = 0;
					if (JS_GetLength(ctx, val, &len) == 0) {
						if constexpr (has_strict_enum_check<elem_t>()) {
							for (int64_t i = 0; i < len; i++) {
								JSValue elem = JS_GetPropertyInt64(ctx, val, i);
								if (JS_IsException(elem)) {
									extract_exception(ctx);
									return throw_type_error(ctx, "error.parameter", "Unable to assign property, invalid element for %s.\n", get_js_name<member_t>());
								}
								bool ok = check_single_parameter<elem_t>(ctx, elem, false);
								JS_FreeValue(ctx, elem);
								if (!ok) {
									return throw_type_error(ctx, "error.parameter", "Unable to assign property, invalid element for %s.\n", get_js_name<member_t>());
								}
							}
						}
						while (!member.empty()) {
							member.pop();
						}
						for (int64_t i = 0; i < len; i++) {
							JSValue elem = JS_GetPropertyInt64(ctx, val, i);
							if (!JS_IsException(elem)) {
								member.push(get_variable<elem_t>(ctx, elem));
							} else {
								extract_exception(ctx);
							}
							JS_FreeValue(ctx, elem);
						}
					}
				} else {
					if constexpr (has_strict_enum_check<member_t>()) {
						if (!check_single_parameter<member_t>(ctx, val, false)) {
							return throw_type_error(ctx, "error.parameter", "Unable to assign property, invalid enum key or value for %s.\n", get_js_name<member_t>());
						}
					}
					member = get_variable<member_t>(ctx, val);
				}
				return JS_UNDEFINED;
			}

			return throw_type_error(ctx, "error.parameter", "Unable to assign property, expected a proxy of %s or a JS object/array.\n", get_js_name<member_t>());
		}

		// --- Cross-Runtime value transfer (M3) ---
		template <bool move>
		static JSValue cross_transfer_internal(JSContext* src_ctx, JSContext* dst_ctx, JSValueConst src_val, std::unordered_map<void*, JSValue>& seen, int depth) {
			if (depth > cross_transfer_max_depth) {
				systrap(src_ctx, "error.cross", "cross_transfer_variable() -> depth limit exceeded (%d)\n", cross_transfer_max_depth);
				return JS_UNDEFINED;
			}

			int tag = JS_VALUE_GET_NORM_TAG(src_val);
			switch (tag) {
				case JS_TAG_UNDEFINED:
				case JS_TAG_UNINITIALIZED:
					return JS_UNDEFINED;
				case JS_TAG_NULL:
					return JS_NULL;
				case JS_TAG_BOOL:
					return JS_NewBool(dst_ctx, JS_VALUE_GET_BOOL(src_val) != 0);
				case JS_TAG_INT:
					return JS_NewInt32(dst_ctx, JS_VALUE_GET_INT(src_val));
				case JS_TAG_FLOAT64:
					return JS_NewFloat64(dst_ctx, JS_VALUE_GET_FLOAT64(src_val));
				case JS_TAG_BIG_INT:
				case JS_TAG_SHORT_BIG_INT: {
					int64_t v = 0;
					if (JS_ToBigInt64(src_ctx, &v, src_val) == 0) {
						return JS_NewBigInt64(dst_ctx, v);
					}
					extract_exception(src_ctx);
					uint64_t uv = 0;
					if (JS_ToBigUint64(src_ctx, &uv, src_val) == 0) {
						return JS_NewBigUint64(dst_ctx, uv);
					}
					extract_exception(src_ctx);
					return JS_UNDEFINED;
				}
				case JS_TAG_STRING:
				case JS_TAG_STRING_ROPE: {
					size_t len = 0;
					const char* s = JS_ToCStringLen(src_ctx, &len, src_val);
					if (s == nullptr) {
						return JS_UNDEFINED;
					}
					JSValue dst = JS_NewStringLen(dst_ctx, s, len);
					JS_FreeCString(src_ctx, s);
					return dst;
				}
				case JS_TAG_OBJECT: {
					void* key_ptr = JS_VALUE_GET_PTR(src_val);
					auto seen_it = seen.find(key_ptr);
					if (seen_it != seen.end()) {
						return JS_DupValue(dst_ctx, seen_it->second);
					}

					// 1. Registered C++ objects (exclude exotic proxies which are per-VM views)
					if (object_header_t* hdr = get_object_header(src_ctx, src_val)) {
						registry_t* src_reg = find_registry(src_ctx);
						if (src_reg != nullptr && JS_GetClassID(src_val) == src_reg->exotic_class_id) {
							return JS_UNDEFINED;
						}
						registry_t* dst_reg = find_registry(dst_ctx);
						if (dst_reg == nullptr) {
							return JS_UNDEFINED;
						}
						auto it = dst_reg->types_by_hash.find(hdr->type_hash);
						if (it == dst_reg->types_by_hash.end() || hdr->vtable == nullptr) {
							return JS_UNDEFINED;
						}
						JSValue dst_obj = JS_UNDEFINED;
						if (hdr->is_view) {
							if (hdr->vtable->view_construct != nullptr) {
								dst_obj = hdr->vtable->view_construct(dst_ctx, src_ctx, src_val, it->second);
							}
						} else if constexpr (move) {
							if (hdr->vtable->move_construct != nullptr) {
								dst_obj = hdr->vtable->move_construct(dst_ctx, hdr->instance, it->second);
							}
						} else {
							if (hdr->vtable->copy_construct != nullptr) {
								dst_obj = hdr->vtable->copy_construct(dst_ctx, hdr->instance, it->second);
							}
						}
						if (JS_IsObject(dst_obj)) {
							seen.emplace(key_ptr, JS_DupValue(dst_ctx, dst_obj));
						}
						return dst_obj;
					}

					// 2. ArrayBuffer / Uint8Array
					if (JS_IsArrayBuffer(src_val)) {
						size_t len = 0;
						uint8_t* data = JS_GetArrayBuffer(src_ctx, &len, src_val);
						JSValue dst = JS_NewArrayBufferCopy(dst_ctx, data, len);
						seen.emplace(key_ptr, JS_DupValue(dst_ctx, dst));
						return dst;
					}
					if (JS_GetTypedArrayType(src_val) == JS_TYPED_ARRAY_UINT8) {
						size_t len = 0;
						uint8_t* data = JS_GetUint8Array(src_ctx, &len, src_val);
						JSValue dst = JS_NewUint8ArrayCopy(dst_ctx, data, len);
						seen.emplace(key_ptr, JS_DupValue(dst_ctx, dst));
						return dst;
					}

					// 3. Functions: QuickJS cannot enumerate/reconstruct arbitrary JS closure captures;
					//    attempt pure bytecode transfer, otherwise degrade safely to undefined.
					if (JS_IsFunction(src_ctx, src_val)) {
						size_t sz = 0;
						uint8_t* buf = JS_WriteObject(src_ctx, &sz, src_val, JS_WRITE_OBJ_BYTECODE);
						if (buf == nullptr) {
							extract_exception(src_ctx);
							return JS_UNDEFINED;
						}
						JSValue dst = JS_ReadObject(dst_ctx, buf, sz, JS_READ_OBJ_BYTECODE);
						js_free(src_ctx, buf);
						if (JS_IsException(dst)) {
							extract_exception(dst_ctx);
							return JS_UNDEFINED;
						}
						return dst;
					}

					// 4. Arrays (cycle-safe)
					if (JS_IsArray(src_val)) {
						JSValue dst = JS_NewArray(dst_ctx);
						seen.emplace(key_ptr, JS_DupValue(dst_ctx, dst));
						int64_t len = 0;
						if (JS_GetLength(src_ctx, src_val, &len) == 0) {
							for (int64_t i = 0; i < len; i++) {
								JSValue elem = JS_GetPropertyInt64(src_ctx, src_val, i);
								if (JS_IsException(elem)) {
									extract_exception(src_ctx);
									continue;
								}
								JSValue dst_elem = cross_transfer_internal<move>(src_ctx, dst_ctx, elem, seen, depth + 1);
								JS_FreeValue(src_ctx, elem);
								JS_SetPropertyInt64(dst_ctx, dst, i, dst_elem);
							}
						}
						return dst;
					}

					// 5. Plain JS objects (cycle-safe)
					JSValue dst = JS_NewObject(dst_ctx);
					seen.emplace(key_ptr, JS_DupValue(dst_ctx, dst));
					JSPropertyEnum* ptab = nullptr;
					uint32_t plen = 0;
					if (JS_GetOwnPropertyNames(src_ctx, &ptab, &plen, src_val, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
						for (uint32_t i = 0; i < plen; i++) {
							size_t klen = 0;
							const char* kstr = JS_AtomToCStringLen(src_ctx, &klen, ptab[i].atom);
							JSValue val = JS_GetProperty(src_ctx, src_val, ptab[i].atom);
							if (kstr != nullptr && !JS_IsException(val)) {
								JSValue dst_prop = cross_transfer_internal<move>(src_ctx, dst_ctx, val, seen, depth + 1);
								JSAtom dst_atom = JS_NewAtomLen(dst_ctx, kstr, klen);
								JS_SetProperty(dst_ctx, dst, dst_atom, dst_prop);
								JS_FreeAtom(dst_ctx, dst_atom);
							} else if (JS_IsException(val)) {
								extract_exception(src_ctx);
							}
							if (kstr != nullptr) {
								JS_FreeCString(src_ctx, kstr);
							}
							JS_FreeValue(src_ctx, val);
						}
						JS_FreePropertyEnum(src_ctx, ptab, plen);
					}
					return dst;
				}
				default:
					return JS_UNDEFINED;
			}
		}

		// --- Call helpers ---
		template <typename return_t, typename callable_t, typename... args_t>
		optional_result_t<return_t> call_with_this(callable_t&& callable, JSValueConst this_obj, args_t&&... args) {
			IRIS_PROFILE_SCOPE(__FUNCTION__);
			auto guard = write_fence();
			JSContext* ctx = context;
			JSValue fn = make_js_variable(ctx, std::forward<callable_t>(callable));
			if (JS_IsException(fn)) {
				return result_error_t(extract_exception(ctx));
			}
			auto res = call_internal<return_t>(ctx, fn, this_obj, std::forward<args_t>(args)...);
			JS_FreeValue(ctx, fn);
			return res;
		}

		template <typename return_t, typename... args_t>
		static optional_result_t<return_t> call_internal(JSContext* ctx, JSValueConst fn, JSValueConst this_obj, args_t&&... args) {
			stack_top_guard_t st_guard(ctx);
			JSValue ret = JS_UNDEFINED;
			int tag = JS_VALUE_GET_TAG(fn);
			if (tag == JS_TAG_FUNCTION_BYTECODE || tag == JS_TAG_MODULE) {
				ret = JS_EvalFunction(ctx, JS_DupValue(ctx, fn));
			} else {
				if constexpr (sizeof...(args_t) == 0) {
					ret = JS_Call(ctx, fn, this_obj, 0, nullptr);
				} else {
					JSValue argv[sizeof...(args_t)];
					fill_js_array(ctx, argv, std::forward<args_t>(args)...);
					bool failed = false;
					for (size_t i = 0; i < sizeof...(args_t); i++) {
						if (JS_IsException(argv[i])) {
							failed = true;
							break;
						}
					}
					if (!failed) {
						ret = JS_Call(ctx, fn, this_obj, static_cast<int>(sizeof...(args_t)), argv);
					} else {
						ret = JS_EXCEPTION;
					}
					for (size_t i = 0; i < sizeof...(args_t); i++) {
						JS_FreeValue(ctx, argv[i]);
					}
				}
			}

			if (JS_IsException(ret)) {
				return result_error_t(extract_exception(ctx));
			}

			if constexpr (std::is_void_v<return_t>) {
				JS_FreeValue(ctx, ret);
				return {};
			} else if constexpr (std::is_same_v<remove_cvref_t<return_t>, ref_t>) {
				return make_ref_owned(ctx, ret);
			} else {
				return_t result = get_variable<return_t>(ctx, ret);
				JS_FreeValue(ctx, ret);
				return result;
			}
		}

	protected:
		JSContext* context = nullptr;
		JSValueConst current = JS_UNDEFINED;
	};
}
