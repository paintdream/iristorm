// GenMC weak-memory verification (RC11 / ARMv8) for REAL iris::iris_queue_t
// and iris::iris_queue_list_t (src/iris_common.h lines 1488-2680):
//   - enable_memory_fence = true, enable_spsc_optimize = true (iris_spsc_shadow_t!)
//   - block_size = 2 * sizeof(size_t) (element_count = 2) so 5 pushes cross 3 chained nodes,
//     exercising:
//       1. iris_spsc_shadow_t (push_cached_pop / pop_cached_push) lazy refresh
//       2. iris_queue_list_t::chain_node() concurrent with cleanup_empty() node freeing
//       3. iris_queue_list_t::empty(), probe(), top(), pop(), and range pop(from, to)
// Verifies via __VERIFIER_malloc / __VERIFIER_free:
//   - Zero Use-After-Free on reclaimed node_t or ring_buffer
//   - Zero C++11 data race on non-atomic queued elements
//   - Exact FIFO ordering and completeness across all 5 elements

#include "mock_worker.h"

template <typename T>
struct genmc_small_block_allocator_t {
	using value_type = T;
	// 2 elements per chunk -> forces chain_node() & cleanup_empty()!
	static constexpr size_t block_size = 2 * sizeof(size_t);

	genmc_small_block_allocator_t() noexcept = default;
	template <typename U>
	genmc_small_block_allocator_t(const genmc_small_block_allocator_t<U>&) noexcept {}

	T* allocate(size_t n) noexcept {
		void* p = __VERIFIER_malloc(n * sizeof(T));
		GENMC_ASSERT(p != nullptr);
		return static_cast<T*>(p);
	}

	void deallocate(T* p, size_t) noexcept {
		__VERIFIER_free(p);
	}

	bool operator == (const genmc_small_block_allocator_t&) const noexcept { return true; }
	bool operator != (const genmc_small_block_allocator_t&) const noexcept { return false; }
};

using test_queue_list_t = iris::iris_queue_list_t<size_t, genmc_small_block_allocator_t, true>;

struct qlist_ctx_t {
	test_queue_list_t q;
	size_t popped_count = 0;
	size_t expected_next = 1;
};

static void* producer_fn(void* arg) {
	auto* c = static_cast<qlist_ctx_t*>(arg);
	// Push 5 elements: crosses 3 nodes (cap=2 each)
	c->q.push(size_t(1));
	c->q.push(size_t(2));
	size_t batch[2];
	batch[0] = 3;
	batch[1] = 4;
	c->q.push(batch, batch + 2);
	c->q.push(size_t(5));
	return nullptr;
}

static void* consumer_fn(void* arg) {
	auto* c = static_cast<qlist_ctx_t*>(arg);
	// Exercise empty(), probe(), top(), single pop(), and range pop() concurrently with producer
	for (int iter = 0; iter < 4; ++iter) {
		if (!c->q.empty()) {
			if (iter == 1 && c->q.probe(2)) {
				size_t buf[2];
				buf[0] = 0;
				buf[1] = 0;
				size_t* end = c->q.pop(buf, buf + 2);
				for (size_t* p = buf; p != end; ++p) {
					GENMC_ASSERT(*p == c->expected_next);
					c->expected_next++;
					c->popped_count++;
				}
			} else {
				size_t v = c->q.top();
				GENMC_ASSERT(v == c->expected_next);
				c->q.pop();
				c->expected_next++;
				c->popped_count++;
			}
		}
	}
	return nullptr;
}

int main() {
	qlist_ctx_t c;

	auto p = iris_genmc::spawn(producer_fn, &c);
	auto q = iris_genmc::spawn(consumer_fn, &c);
	iris_genmc::join(p);
	iris_genmc::join(q);

	// Drain remaining elements single-threaded and verify exact FIFO sequence 1..5
	while (!c.q.empty()) {
		size_t v = c.q.top();
		GENMC_ASSERT(v == c.expected_next);
		c.q.pop();
		c.expected_next++;
		c.popped_count++;
	}

	GENMC_ASSERT(c.popped_count == 5);
	GENMC_ASSERT(c.expected_next == 6);
	GENMC_ASSERT(c.q.empty());
	GENMC_ASSERT(!c.q.probe(1));
	return 0;
}
