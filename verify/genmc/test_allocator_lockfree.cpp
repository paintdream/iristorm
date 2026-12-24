// GenMC weak-memory verification (RC11 / ARMv8) for iris_allocator_t's lock-free
// slab allocation / deallocation / recycling protocol (src/iris_common.h lines 869-1165):
//   - control_blocks[w] fast slots (exchange(nullptr, acquire) / CAS(..., release))
//   - recycled_head lock-free stack (exchange(nullptr, acquire) + tail re-push CAS loop)
//   - per-block bitmap[] (fetch_or(bit, acquire) / fetch_and(~bit, release))
//   - per-block managed flag (store(0, release) / exchange(1, acquire))
//   - per-block ref_count (fetch_add(1, relaxed) / try_free_safe fetch_sub(1, release) + fence(acquire))
// Verifies via __VERIFIER_malloc / __VERIFIER_free on control_block_t:
//   1. Zero Use-After-Free on control_block_t when try_free_safe() frees a block
//   2. Zero C++11 data race on non-atomic user payloads inside recycled slots
//   3. Zero double-allocation of the same slot bit
//   4. Zero control_block_t memory leaks after all allocations are freed and allocator destructs

#include "mock_worker.h"

struct test_allocator_t {
	static constexpr size_t item_count = 2; // 2 slots per block -> forces full/spill/recycle
	static constexpr size_t r_limit = 1;    // max recycled blocks before try_free_safe
	static constexpr size_t w_slots = 1;    // 1 fast control_block slot

	struct control_block_t {
		test_allocator_t* allocator;
		control_block_t* next;
		std::atomic<size_t> ref_count;
		std::atomic<size_t> managed;
		std::atomic<size_t> bitmap;
		int payload[item_count]; // non-atomic user memory inside slots!

		explicit control_block_t(test_allocator_t* alloc) noexcept
			: allocator(alloc), next(nullptr), ref_count(1), managed(0), bitmap(0) {
			payload[0] = 0;
			payload[1] = 0;
		}
	};

	struct slot_handle_t {
		control_block_t* block;
		size_t id;
	};

	std::atomic<control_block_t*> recycled_head{ nullptr };
	std::atomic<size_t> recycle_count{ 0 };
	std::atomic<control_block_t*> control_blocks[w_slots];
	std::atomic<int> live_blocks{ 0 };

	test_allocator_t() noexcept {
		for (size_t n = 0; n < w_slots; ++n) {
			control_blocks[n].store(nullptr, std::memory_order_relaxed);
		}
	}

	control_block_t* root_alloc() noexcept {
		void* raw = __VERIFIER_malloc(sizeof(control_block_t));
		GENMC_ASSERT(raw != nullptr);
		live_blocks.fetch_add(1, std::memory_order_relaxed);
		return new (raw) control_block_t(this);
	}

	void root_free(control_block_t* p) noexcept {
		p->~control_block_t();
		__VERIFIER_free(p);
		live_blocks.fetch_sub(1, std::memory_order_relaxed);
	}

	~test_allocator_t() noexcept {
		for (size_t n = 0; n < w_slots; ++n) {
			control_block_t* p = control_blocks[n].load(std::memory_order_acquire);
			if (p != nullptr) {
				root_free(p);
			}
		}
		control_block_t* p = recycled_head.load(std::memory_order_acquire);
		while (p != nullptr) {
			control_block_t* t = p->next;
			root_free(p);
			p = t;
		}
		GENMC_ASSERT(live_blocks.load(std::memory_order_acquire) == 0);
	}

	// Exact mirror of iris_allocator_t::try_free_safe (L1085-1096)
	void try_free_safe(control_block_t* p) noexcept {
		GENMC_ASSERT(p->ref_count.load(std::memory_order_acquire) != 0);
		if (p->ref_count.fetch_sub(1, std::memory_order_release) == 1) {
			std::atomic_thread_fence(std::memory_order_acquire);
			for (size_t n = 0; n < w_slots; ++n) {
				GENMC_ASSERT(control_blocks[n].load(std::memory_order_acquire) != p);
			}
			root_free(p);
		}
	}

	// Exact mirror of iris_allocator_t::recycle_safe (L1112-1134)
	void recycle_safe(control_block_t* p) noexcept {
		GENMC_ASSERT(p->ref_count.load(std::memory_order_acquire) != 0);
		if (p->managed.load(std::memory_order_acquire) == 0 &&
			(r_limit == 0 || recycle_count.load(std::memory_order_relaxed) < r_limit) &&
			p->managed.exchange(1, std::memory_order_acquire) == 0) {
			for (size_t n = 0; n < w_slots; ++n) {
				control_block_t* expected = nullptr;
				if (control_blocks[n].compare_exchange_strong(expected, p, std::memory_order_release, std::memory_order_relaxed)) {
					return;
				}
			}

			recycle_count.fetch_add(1, std::memory_order_relaxed);
			GENMC_ASSERT(p->next == nullptr);
			control_block_t* h = recycled_head.load(std::memory_order_relaxed);
			do {
				p->next = h;
			} while (!recycled_head.compare_exchange_weak(h, p, std::memory_order_release, std::memory_order_relaxed));
		} else {
			try_free_safe(p);
		}
	}

	// Exact mirror of iris_allocator_t::allocate_safe (L984-1056)
	slot_handle_t allocate_safe() noexcept {
		while (true) {
			control_block_t* p = nullptr;
			for (size_t n = 0; p == nullptr && n < w_slots; ++n) {
				std::atomic<control_block_t*>& t = control_blocks[n];
				if (t.load(std::memory_order_acquire) != nullptr) {
					p = t.exchange(nullptr, std::memory_order_acquire);
				}
			}

			if (p == nullptr) {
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
					GENMC_ASSERT(p->ref_count.load(std::memory_order_acquire) >= 1);
					recycle_count.fetch_sub(1, std::memory_order_relaxed);
					GENMC_ASSERT(p->managed.load(std::memory_order_acquire) == 1);
					p->managed.store(0, std::memory_order_release);
				} else {
					p = root_alloc();
				}
			} else {
				p->managed.store(0, std::memory_order_release);
			}

			// Search for an empty slot in bitmap (item_count = 2 -> bits 0 and 1)
			size_t mask = p->bitmap.load(std::memory_order_acquire);
			if ((mask & 3u) != 3u) {
				size_t bit = (mask & 1u) == 0 ? 1u : 2u;
				if (!(p->bitmap.fetch_or(bit, std::memory_order_acquire) & bit)) {
					size_t id = (bit == 1u) ? 0u : 1u;
					p->ref_count.fetch_add(1, std::memory_order_relaxed);
					recycle_safe(p);
					return slot_handle_t{ p, id };
				}
			}

			// Full or lost bitmap race: release our block reference
			try_free_safe(p);
		}
	}

	// Exact mirror of iris_allocator_t::deallocate_safe (L1058-1067)
	static void deallocate_safe(slot_handle_t h) noexcept {
		control_block_t* p = h.block;
		size_t bit = size_t(1) << h.id;
		p->bitmap.fetch_and(~bit, std::memory_order_release);
		p->allocator->recycle_safe(p);
	}
};

struct alloc_ctx_t {
	test_allocator_t alloc;
	std::atomic<test_allocator_t::control_block_t*> handoff_block{ nullptr };
	std::atomic<size_t> handoff_id{ 0 };
};

static void* t1_alloc_free(void* arg) {
	auto* c = static_cast<alloc_ctx_t*>(arg);
	auto s1 = c->alloc.allocate_safe();
	s1.block->payload[s1.id] = 111;
	GENMC_ASSERT(s1.block->payload[s1.id] == 111);
	// Hand off s1 to t2 for cross-thread deallocation!
	c->handoff_id.store(s1.id, std::memory_order_relaxed);
	c->handoff_block.store(s1.block, std::memory_order_release);

	auto s2 = c->alloc.allocate_safe();
	s2.block->payload[s2.id] = 222;
	GENMC_ASSERT(s2.block->payload[s2.id] == 222);
	test_allocator_t::deallocate_safe(s2);
	return nullptr;
}

static void* t2_alloc_free(void* arg) {
	auto* c = static_cast<alloc_ctx_t*>(arg);
	auto s3 = c->alloc.allocate_safe();
	s3.block->payload[s3.id] = 333;
	GENMC_ASSERT(s3.block->payload[s3.id] == 333);
	test_allocator_t::deallocate_safe(s3);

	// Deallocate cross-thread slot from t1 if already published
	auto* b = c->handoff_block.load(std::memory_order_acquire);
	if (b != nullptr && c->handoff_block.compare_exchange_strong(b, nullptr, std::memory_order_acq_rel, std::memory_order_relaxed)) {
		size_t id = c->handoff_id.load(std::memory_order_relaxed);
		GENMC_ASSERT(b->payload[id] == 111);
		b->payload[id] = 0;
		test_allocator_t::deallocate_safe(test_allocator_t::slot_handle_t{ b, id });
	}
	return nullptr;
}

int main() {
	{
		alloc_ctx_t c;
		auto a = iris_genmc::spawn(t1_alloc_free, &c);
		auto b = iris_genmc::spawn(t2_alloc_free, &c);
		iris_genmc::join(a);
		iris_genmc::join(b);

		auto* rem = c.handoff_block.load(std::memory_order_acquire);
		if (rem != nullptr) {
			size_t id = c.handoff_id.load(std::memory_order_relaxed);
			GENMC_ASSERT(rem->payload[id] == 111);
			test_allocator_t::deallocate_safe(test_allocator_t::slot_handle_t{ rem, id });
		}
	} // ~test_allocator_t asserts live_blocks == 0!
	return 0;
}
