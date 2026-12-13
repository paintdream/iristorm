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

#include "iris_common.h"

// include some platform headers for native memory allocations
// for example, allocating memory with 64KB on windows prevents application-awared fragments
#ifdef _WIN32
	#define WIN32_LEAN_AND_MEAN
	#include <windows.h>

	#ifdef min
		#undef min
	#endif

	#ifdef max
		#undef max
	#endif
#else
	#include <sys/mman.h>
	#include <stdlib.h>
	#include <unistd.h>
#endif

#if defined(USE_VLD)
#if USE_VLD
#include <vld.h>
#endif
#endif

namespace iris {
	static constexpr size_t large_page = 64 * 1024;
	IRIS_SHARED_LIBRARY_INTERFACE void* iris_alloc_aligned(size_t size, size_t alignment) {
#ifdef _WIN32
		// 64k page, use low-level allocation
		if (size >= large_page && ((size & (large_page - 1)) == 0)) {
			IRIS_ASSERT(alignment <= large_page);
			// usually, VirtualAlloc allocates memory in page with 64k
			return ::VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
		} else {
			return _aligned_malloc(size, alignment);
		}
#else
		if (size >= large_page && ((size & (large_page - 1)) == 0)) {
			IRIS_ASSERT(alignment <= large_page);
			IRIS_ASSERT(alignment != 0 && (alignment & (alignment - 1)) == 0);
			void* data = mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			if (data == MAP_FAILED) {
				return nullptr;
			}

			if (alignment <= 1 || (reinterpret_cast<uintptr_t>(data) & (alignment - 1)) == 0) {
				return data;
			}

			// Fallback when OS page size < alignment (e.g. 4KB/16KB pages with 64KB alignment):
			// over-allocate and trim prefix/suffix so iris_free_aligned(data, size) can munmap(data, size).
			munmap(data, size);
			const size_t over_size = size + alignment;
			void* raw = mmap(0, over_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			if (raw == MAP_FAILED) {
				return nullptr;
			}

			const uintptr_t base = reinterpret_cast<uintptr_t>(raw);
			const uintptr_t aligned = (base + alignment - 1) & ~(alignment - 1);
			const size_t prefix = static_cast<size_t>(aligned - base);
			const size_t suffix = over_size - prefix - size;
			if (prefix != 0) {
				munmap(raw, prefix);
			}
			if (suffix != 0) {
				munmap(reinterpret_cast<void*>(aligned + size), suffix);
			}
			return reinterpret_cast<void*>(aligned);
		} else {
			void* data = nullptr;
			const size_t effective_align = alignment < sizeof(void*) ? sizeof(void*) : alignment;
			return posix_memalign(&data, effective_align, size) == 0 ? data : nullptr;
		}
#endif
	}

	IRIS_SHARED_LIBRARY_INTERFACE void iris_free_aligned(void* data, size_t size) noexcept {
		if (data == nullptr) {
			return;
		}
#ifdef _WIN32
		if (size >= large_page && ((size & (large_page - 1)) == 0)) {
			::VirtualFree(data, 0, MEM_RELEASE);
		} else {
			_aligned_free(data);
		}
#else
		if (size >= large_page && ((size & (large_page - 1)) == 0)) {
			munmap(data, size);
		} else {
			free(data);
		}
#endif
	}
}

