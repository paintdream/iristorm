// GENMC_FLAGS: --disable-spin-assume
// GenMC weak-memory verification (RC11 / ARMv8) for REAL iris::iris_queue_frame_t
// (src/iris_common.h lines 3181-3246):
//   - Producer pushes 3 items (crossing 2 nodes of cap=2), calls release()
//     (Frame 1), then calls release() again (Frame 2: empty frame), then
//     pushes 1 more item and calls release() (Frame 3: crosses into node 2).
//   - Consumer concurrently calls acquire() twice and iterates [begin(), end()).
// Verifies via __VERIFIER_malloc / __VERIFIER_free:
//   - Zero Use-After-Free on reclaimed node_t or dangling barrier iterator
//   - Zero C++11 data race across frame barrier publication
//   - Exact frame boundaries and element completeness

#include "mock_worker.h"

template <typename T>
struct genmc_frame_block_allocator_t {
	using value_type = T;
	static constexpr size_t block_size = 2 * sizeof(T);

	genmc_frame_block_allocator_t() noexcept = default;
	template <typename U>
	genmc_frame_block_allocator_t(const genmc_frame_block_allocator_t<U>&) noexcept {}

	T* allocate(size_t n) noexcept {
		void* p = __VERIFIER_malloc(n * sizeof(T));
		GENMC_ASSERT(p != nullptr);
		return static_cast<T*>(p);
	}

	void deallocate(T* p, size_t) noexcept {
		__VERIFIER_free(p);
	}

	bool operator == (const genmc_frame_block_allocator_t&) const noexcept { return true; }
	bool operator != (const genmc_frame_block_allocator_t&) const noexcept { return false; }
};

using base_qlist_t = iris::iris_queue_list_t<size_t, genmc_frame_block_allocator_t, true>;
using test_qframe_t = iris::iris_queue_frame_t<base_qlist_t, 2 * sizeof(typename base_qlist_t::iterator), genmc_frame_block_allocator_t>;

struct qframe_ctx_t {
	base_qlist_t q;
	test_qframe_t frame;
	size_t consumed_frames = 0;
	size_t expected_next = 1;
	size_t total_items = 0;

	qframe_ctx_t() : q(), frame(q) {}
};

static void* producer_fn(void* arg) {
	auto* c = static_cast<qframe_ctx_t*>(arg);
	// Frame 1: 3 items (crosses 2 nodes of cap=2)
	c->frame.push(size_t(1));
	c->frame.push(size_t(2));
	c->frame.push(size_t(3));
	c->frame.release();

	// Frame 2: empty frame
	c->frame.release();

	// Frame 3: 2 items (crosses into node 2)
	c->frame.push(size_t(4));
	c->frame.push(size_t(5));
	c->frame.release();
	return nullptr;
}

static void consume_one_frame(qframe_ctx_t* c) {
	if (c->frame.acquire()) {
		size_t count = 0;
		for (auto it = c->frame.begin(); it != c->frame.end(); ++it) {
			GENMC_ASSERT(*it == c->expected_next);
			c->expected_next++;
			count++;
		}
		if (c->consumed_frames == 0) {
			GENMC_ASSERT(count == 3);
		} else if (c->consumed_frames == 1) {
			GENMC_ASSERT(count == 0);
		} else if (c->consumed_frames == 2) {
			GENMC_ASSERT(count == 2);
		}
		c->total_items += count;
		c->consumed_frames++;
	}
}

static void* consumer_fn(void* arg) {
	auto* c = static_cast<qframe_ctx_t*>(arg);
	consume_one_frame(c);
	consume_one_frame(c);
	return nullptr;
}

int main() {
	qframe_ctx_t c;

	auto p = iris_genmc::spawn(producer_fn, &c);
	auto q = iris_genmc::spawn(consumer_fn, &c);
	iris_genmc::join(p);
	iris_genmc::join(q);

	while (c.consumed_frames < 3) {
		consume_one_frame(&c);
	}
	GENMC_ASSERT(!c.frame.acquire());
	GENMC_ASSERT(c.consumed_frames == 3);
	GENMC_ASSERT(c.total_items == 5);
	GENMC_ASSERT(c.expected_next == 6);
	GENMC_ASSERT(c.q.empty());
	return 0;
}
