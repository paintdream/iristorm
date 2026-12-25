#include "../src/iris_system.h"
#include "../src/iris_common.inl"
#include <map>
using namespace iris;

using entity_t = uint32_t;
using entity_allocator = iris_entity_allocator_t<entity_t>;

struct iris_component_matrix_t {
	float values[4][4];
};

template <typename element_t>
using block_allocator_t = iris_block_allocator_t<element_t>;

// Routed-allocator coverage (2026-11-26), see the end of main: a stateful
// allocator that counts what the ECS routes through it
struct counters_t {
	size_t live = 0;
	size_t total = 0;
	int fail_after = -1;
};

template <typename element_t>
struct counting_allocator_t : iris_block_allocator_t<element_t> {
	using base_t = iris_block_allocator_t<element_t>;
	using value_type = element_t;
	using propagate_on_container_move_assignment = std::true_type;
	using is_always_equal = std::false_type;

	template <typename morph_t>
	struct rebind { using other = counting_allocator_t<morph_t>; };

	counters_t* counters = nullptr;

	counting_allocator_t() noexcept {}
	counting_allocator_t(counters_t& c) noexcept : counters(&c) {}
	template <typename morph_t>
	counting_allocator_t(const counting_allocator_t<morph_t>& rhs) noexcept : counters(rhs.counters) {}

	bool operator==(const counting_allocator_t& rhs) const noexcept { return counters == rhs.counters; }
	bool operator!=(const counting_allocator_t& rhs) const noexcept { return counters != rhs.counters; }

	element_t* allocate(size_t n) {
		if (counters != nullptr) {
			if (counters->fail_after == 0) {
				counters->fail_after = -1;
				throw std::bad_alloc();
			}
			if (counters->fail_after > 0) {
				--counters->fail_after;
			}
			counters->live++;
			counters->total++;
		}

		return base_t::allocate(n);
	}

	void deallocate(element_t* p, size_t n) {
		if (counters != nullptr) {
			counters->live--;
		}

		base_t::deallocate(p, n);
	}
};

struct int_interface : iris_pool_t<int_interface, iris_queue_quick_list_t<int*>> {
	template <typename element_t>
	element_t acquire_element();

	template <typename element_t>
	void release_element(element_t&& element);
};

template <>
inline int* int_interface::acquire_element<int*>() {
	return new int();
}

template <>
inline void int_interface::release_element<int*>(int*&& object) {
	delete object;
}

int main(void) {
	iris::iris_queue_quick_list_t<int> ql;
	std::vector<int> vv;
	for (int i = 0; i < 0x716; i++) {
		vv.push_back(i);
	}

	ql.push(vv.begin(), vv.end());
	auto s = ql.copy(vv.begin(), vv.end(), 100);
	IRIS_ASSERT(vv.end() - s == 100);

	/*
	for (auto v : ql) {
		printf("%d\n", v);
	}*/

	auto t = ql.copy(vv.begin() + 100, vv.end(), 300);
	IRIS_ASSERT(vv.end() - t == 200);

	iris::iris_quota_t<int, 2> quota({ 5, 3 });
	bool u1 = quota.acquire({ 1,2 });
	IRIS_ASSERT(u1);
	bool u2 = quota.acquire({ 2,3 });
	IRIS_ASSERT(!u2);
	{
		auto v = quota.guard({ 4, 4 });
		IRIS_ASSERT(!v);
		auto w = quota.guard({ 1, 1 });
		IRIS_ASSERT(w);
	}

	quota.release({ 1,2 });

	using queue = iris_queue_quick_list_t<int, iris_default_block_allocator_t>;
	iris_default_block_allocator_t<int> alloc;
	queue q(alloc);
	q.push(1);
	q.pop();

	int_interface pool;
	std::vector<int*> allocated;
	for (size_t i = 0; i < 0x1234; i++) {
		allocated.emplace_back(pool.acquire());
	}

	for (size_t i = 0; i < 0x1234; i++) {
		pool.release(std::move(allocated[i]));
	}

	pool.clear();

	iris_system_t<entity_t, block_allocator_t, std::allocator, iris_component_matrix_t, uint8_t> matrix_system(alloc, std::allocator<entity_t>());
	std::vector<entity_t> entities;
	iris_entity_allocator_t<entity_t> allocator;

	for (size_t k = 0; k < 128; k++) {
		entity_t entity = allocator.allocate();
		matrix_system.insert(entity, iris_component_matrix_t(), (uint8_t)k);
		entities.emplace_back(entity);
	}

	for (size_t m = 0; m < 32; m++) {
		entity_t entity = entities[m] * 4;
		matrix_system.remove(entity);
		allocator.free(entity);
	}

	for (size_t m = 0; m < 64; m++) {
		matrix_system.insert(allocator.allocate(), iris_component_matrix_t(), (uint8_t)m);
	}

	float sum = 0;
	for (auto&& item : matrix_system.component<iris_component_matrix_t>()) {
		sum += item.values[0][0];
	}

	allocator.reset();
	printf("Sum should be zero: %f\n", sum);
	
	matrix_system.iterate<iris_component_matrix_t, uint8_t>([](iris_component_matrix_t& matrix, uint8_t& v) {
		// initialize with identity matrix
		matrix.values[0][0] = 1; matrix.values[0][1] = 0; matrix.values[0][2] = 0; matrix.values[0][3] = 0;
		matrix.values[1][0] = 0; matrix.values[1][1] = 1; matrix.values[1][2] = 0; matrix.values[1][3] = 0;
		matrix.values[2][0] = 0; matrix.values[2][1] = 0; matrix.values[2][2] = 1; matrix.values[2][3] = 0;
		matrix.values[3][0] = 0; matrix.values[3][1] = 0; matrix.values[3][2] = 0; matrix.values[3][3] = 1;
	});

	matrix_system.iterate_batch<iris_component_matrix_t>(4, [](size_t count, iris_queue_quick_list_t<iris_component_matrix_t, block_allocator_t>::iterator it) {
		while (count-- != 0) {
			it->values[3][3] = 2;
			it++;
		}
	});

	matrix_system.iterate<entity_t, iris_component_matrix_t>([&](entity_t entity, iris_component_matrix_t& matrix) {
		// initialize with identity matrix
		IRIS_ASSERT(&matrix == &matrix_system.locate<iris_component_matrix_t>(matrix_system.locate<uint8_t>(matrix)));
		IRIS_ASSERT(matrix.values[0][0] == 1);
	});

	matrix_system.filter<iris_component_matrix_t>(0, [&](iris_component_matrix_t& matrix) {
		IRIS_ASSERT(&matrix == &matrix_system.locate<iris_component_matrix_t>(matrix_system.locate<uint8_t>(matrix)));
		matrix.values[1][1] = 2;
	});

	int arr[2] = { 4, 6 };
	matrix_system.filter<iris_component_matrix_t>(&arr[0], &arr[0] + 2, [](iris_component_matrix_t& matrix) {
		matrix.values[1][1] = 2;
	});

	iris_system_t<entity_t, block_allocator_t, std::allocator, float, uint8_t> other_system;
	for (size_t k = 0; k < 5; k++) {
		other_system.insert(iris::iris_verify_cast<entity_t>(k), 0.1f, (uint8_t)k);
	}

	iris_systems_t<entity_t, block_allocator_t, std::allocator> systems(alloc, std::allocator<entity_t>());
	systems.attach(other_system);
	systems.attach(matrix_system);
	int counter = 0;
	systems.iterate<uint8_t>([&counter](uint8_t& i) {
		i = counter++;
	});

	systems.filter_joined<float, iris_component_matrix_t>(1u, [](float& f, iris_component_matrix_t& mat) {
		printf("jointed filter: %f\n", f);
	});

	systems.filter_joined<float>(1u, [](float& f) {
		printf("jointed filter2: %f\n", f);
	});

	systems.filter_joined<float, iris_component_matrix_t>(8u, [](float& f, iris_component_matrix_t& mat) {
		IRIS_ASSERT(false);
	});

	systems.filter<uint8_t>(1, [](uint8_t& v) {
		printf("Entity 1 = %u\n", v);
	});

	entity_t qe[2] = { 1, 2 };
	systems.filter<uint8_t>(qe, qe + 2, [](uint8_t& v) {
		printf("Entity arr = %u\n", v);
	});

	systems.iterate_batch<iris_component_matrix_t>(4, [](size_t count, iris_queue_quick_list_t<iris_component_matrix_t, block_allocator_t>::iterator it) {
		while (count-- != 0) {
			IRIS_ASSERT(it->values[3][3] == 2);
			it++;
		}
	});

	systems.detach(other_system);
	systems.iterate<entity_t, uint8_t>([&counter](entity_t e, uint8_t& i) {
		counter--;
	});
	IRIS_ASSERT(counter == 5);
	systems.attach(other_system);

	systems.iterate<float>([&counter](float& i) {
		counter--;
	});

	IRIS_ASSERT(counter == 0);
	
	iris_system_t<entity_t, block_allocator_t, std::allocator, uint8_t> re_system;
	systems.attach(re_system);
	re_system.insert(0, 1u);
	systems.remove(0);
	systems.compress();
	re_system.iterate<entity_t>([](entity_t entity) {
		IRIS_ASSERT(false); // already removed
	});

	re_system.clear();
	systems.clear();
	systems.detach(re_system);

	matrix_system.remove(&arr[0], &arr[0] + 2);
	size_t removed_hits = matrix_system.filter<iris_component_matrix_t>(&arr[0], &arr[0] + 2, [](iris_component_matrix_t& matrix) {
		assert(false);
	});
	IRIS_ASSERT(removed_hits == 0);

	// verify filter skips missing/tombstoned entities and supports multi-component
	{
		iris_system_t<entity_t, block_allocator_t, std::allocator, iris_component_matrix_t, uint8_t> filter_system(alloc, std::allocator<entity_t>());
		for (entity_t e = 1; e <= 8; ++e) {
			iris_component_matrix_t m{};
			m.values[0][0] = static_cast<float>(e);
			filter_system.insert(e, m, static_cast<uint8_t>(e * 10));
		}
		filter_system.remove(4);
		filter_system.remove(6);

		entity_t mixed[6] = { 0, 3, 4, 5, 6, 7 }; // 0 missing, 4 & 6 tombstoned
		std::vector<entity_t> seen;
		size_t mixed_hits = filter_system.filter<entity_t, iris_component_matrix_t, uint8_t>(mixed, mixed + 6, [&](entity_t e, iris_component_matrix_t& matrix, uint8_t& tag) {
			seen.push_back(e);
			IRIS_ASSERT(matrix.values[0][0] == static_cast<float>(e));
			IRIS_ASSERT(tag == static_cast<uint8_t>(e * 10));
		});
		IRIS_ASSERT(mixed_hits == 3 && seen.size() == 3 && seen[0] == 3 && seen[1] == 5 && seen[2] == 7);

		std::vector<size_t> seen_indices;
		size_t indexed_hits = filter_system.filter<iris_component_matrix_t>(mixed, mixed + 6, [&](size_t idx, iris_component_matrix_t& matrix) {
			seen_indices.push_back(idx);
			IRIS_ASSERT(matrix.values[0][0] == static_cast<float>(mixed[idx]));
		});
		IRIS_ASSERT(indexed_hits == 3 && seen_indices.size() == 3 && seen_indices[0] == 1 && seen_indices[1] == 3 && seen_indices[2] == 5);

		// verify iris_systems_t::filter and filter_joined across multiple systems
		iris_system_t<entity_t, block_allocator_t, std::allocator, float> sys_a(alloc, std::allocator<entity_t>());
		iris_system_t<entity_t, block_allocator_t, std::allocator, float> sys_b(alloc, std::allocator<entity_t>());
		iris_system_t<entity_t, block_allocator_t, std::allocator, double> sys_c(alloc, std::allocator<entity_t>());
		sys_a.insert(1, 10.0f);
		sys_a.insert(5, 50.0f);
		sys_b.insert(3, 30.0f);
		sys_b.insert(7, 70.0f);
		sys_c.insert(1, 100.0);
		sys_c.insert(5, 500.0);
		sys_c.insert(7, 700.0);

		iris_systems_t<entity_t, block_allocator_t, std::allocator> multi(alloc, std::allocator<entity_t>());
		multi.attach(sys_a);
		multi.attach(sys_b);
		multi.attach(sys_c);

		entity_t query[5] = { 0, 1, 3, 5, 7 };
		std::vector<std::pair<size_t, float>> multi_seen;
		size_t multi_hits = multi.filter<float>(query, query + 5, [&](size_t idx, float& v) {
			multi_seen.emplace_back(idx, v);
		});
		IRIS_ASSERT(multi_hits == 4 && multi_seen.size() == 4);
		IRIS_ASSERT(multi_seen[0].first == 1 && multi_seen[0].second == 10.0f);
		IRIS_ASSERT(multi_seen[1].first == 3 && multi_seen[1].second == 50.0f);
		IRIS_ASSERT(multi_seen[2].first == 2 && multi_seen[2].second == 30.0f);
		IRIS_ASSERT(multi_seen[3].first == 4 && multi_seen[3].second == 70.0f);

		std::vector<std::pair<size_t, double>> joined_seen;
		size_t joined_hits = multi.filter_joined<float, double>(query, query + 5, [&](size_t idx, float& f, double& d) {
			IRIS_ASSERT(d == static_cast<double>(f) * 10.0);
			joined_seen.emplace_back(idx, d);
		});
		IRIS_ASSERT(joined_hits == 2 && joined_seen.size() == 2);
		IRIS_ASSERT(joined_seen[0].first == 1 && joined_seen[0].second == 100.0);
		IRIS_ASSERT(joined_seen[1].first == 3 && joined_seen[1].second == 500.0);

		// unregistered component type returns 0 safely
		size_t missing_comp_hits = multi.filter_joined<float, uint8_t>(query, query + 5, [](float&, uint8_t&) {
			IRIS_ASSERT(false);
		});
		IRIS_ASSERT(missing_comp_hits == 0);
	}

	int union_set[10];
	iris_union_set_init(union_set, (int)0u, (int)(sizeof(union_set) / sizeof(union_set[0])));
	iris_union_set_join(union_set, 3u, 6u);
	iris_union_set_join(union_set, 6u, 9u);
	iris_union_set_join(union_set, 2u, 4u);
	iris_union_set_join(union_set, 8u, 4u);
	iris_union_set_join(union_set, 7u, 5u);
	iris_union_set_join(union_set, 1u, 5u);

	IRIS_ASSERT(iris_union_set_find(union_set, 1u) == iris_union_set_find(union_set, 7u));
	IRIS_ASSERT(iris_union_set_find(union_set, 4u) != iris_union_set_find(union_set, 6u));
	IRIS_ASSERT(iris_union_set_find(union_set, 2u) == iris_union_set_find(union_set, 8u));
	IRIS_ASSERT(iris_union_set_find(union_set, 5u) != iris_union_set_find(union_set, 9u));
	IRIS_ASSERT(iris_union_set_find(union_set, 0u) != iris_union_set_find(union_set, 3u));

	iris_cache_t<uint8_t> cache;
	iris_cache_allocator_t<double, uint8_t> cache_allocator(&cache);

	// todo: more tests
	std::vector<double, iris_cache_allocator_t<double, uint8_t>> vec(cache_allocator);
	vec.push_back(1234.0f);
	vec.resize(777);

	std::vector<double> dbl_vec;
	iris::iris_binary_insert(dbl_vec, 1234.0f);
	auto it = iris::iris_binary_find(dbl_vec.begin(), dbl_vec.end(), 1234.0f);
	IRIS_ASSERT(it != dbl_vec.end());
	iris::iris_binary_erase(dbl_vec, 1234.0f);

	std::vector<iris::iris_key_value_t<int, const char*>> str_vec;
	iris::iris_binary_insert(str_vec, iris::iris_make_key_value(1234, "asdf"));
	iris::iris_binary_insert(str_vec, iris::iris_make_key_value(2345, "defa"));
	auto it2 = iris::iris_binary_find(str_vec.begin(), str_vec.end(), 1234);
	IRIS_ASSERT(it2 != str_vec.end());
	IRIS_ASSERT(iris::iris_binary_find(str_vec.begin(), str_vec.end(), 1236) == str_vec.end());
	iris::iris_binary_erase(str_vec, 1234);
	iris::iris_binary_erase(str_vec, iris::iris_make_key_value(1234, ""));

	// Tombstone / entity-id-reuse regression (mirrors PaintsNowNext 913a27f
	// and this repo's eda478b29): remove() leaves a tombstone entry
	// (second == ~0) in entity_components for the deleted entity. When the
	// allocator reuses that id and insert() is called again, the entry must
	// be REUSED (not duplicated), and valid()/get()/filter() must resolve to
	// the new component - never to the stale tombstone (getting index ~0 was
	// an out-of-range slot / Debug assert in the renderer's per-entity
	// culling after streaming evictions).
	{
		iris_system_t<entity_t, block_allocator_t, std::allocator, uint8_t> reuse_system;
		iris_entity_allocator_t<entity_t> reuse_alloc;

		entity_t kept = reuse_alloc.allocate();   // 0
		entity_t doomed = reuse_alloc.allocate(); // 1
		reuse_system.insert(kept, 11u);
		reuse_system.insert(doomed, 22u);
		IRIS_ASSERT(reuse_system.valid(kept) && reuse_system.valid(doomed));
		IRIS_ASSERT(reuse_system.get<uint8_t>(doomed) == 22u);
		IRIS_ASSERT(reuse_system.size() == 2);

		// Delete the doomed entity: its entry becomes a tombstone, its
		// component is removed and its id is returned to the allocator.
		reuse_system.remove(doomed);
		reuse_alloc.free(doomed);
		IRIS_ASSERT(!reuse_system.valid(doomed)); // tombstone is NOT alive
		IRIS_ASSERT(reuse_system.filter<uint8_t>(doomed, [](uint8_t&) { IRIS_ASSERT(false); }) == false); // filter skips tombstones
		IRIS_ASSERT(reuse_system.size() == 1);

		// The allocator hands the SAME id back (reuse); insert must reuse the
		// tombstone entry - not add a second key for the same entity.
		entity_t reused = reuse_alloc.allocate();
		IRIS_ASSERT(reused == doomed);
		reuse_system.insert(reused, 33u);
		IRIS_ASSERT(reuse_system.valid(reused));
		IRIS_ASSERT(reuse_system.get<uint8_t>(reused) == 33u); // must NOT resolve to the stale tombstone (~0 slot)
		{
			bool hit = false;
			IRIS_ASSERT(reuse_system.filter<uint8_t>(reused, [&](uint8_t& v) { hit = (v == 33u); }));
			IRIS_ASSERT(hit);
		}
		IRIS_ASSERT(reuse_system.size() == 2);

		// Exactly ONE entry per entity in entity_components (live or
		// tombstone) - a second entry would let binary_find hit the stale
		// tombstone on the next lookup.
		{
			size_t kept_keys = 0, reused_keys = 0, kept_alive = 0, reused_alive = 0;
			for (auto& kv : reuse_system.get_entity_components()) {
				const bool alive = kv.second != static_cast<size_t>(~(entity_t)0);
				if (kv.first == kept) { kept_keys++; if (alive) kept_alive++; }
				if (kv.first == reused) { reused_keys++; if (alive) reused_alive++; }
			}
			IRIS_ASSERT(kept_keys == 1 && reused_keys == 1);
			IRIS_ASSERT(kept_alive == 1 && reused_alive == 1);
		}

		// Delete once more and re-verify the tombstone is not alive.
		reuse_system.remove(reused);
		reuse_alloc.free(reused);
		IRIS_ASSERT(!reuse_system.valid(reused));
		IRIS_ASSERT(reuse_system.size() == 1);
		reuse_alloc.reset();
	}

	// Standalone queue sanity: swap-and-pop move + pop + re-push + indexed
	// get must resolve to the re-pushed value (regression guard for the
	// tombstone-reuse bookkeeping above).
	{
		iris_queue_quick_list_t<uint8_t, iris_default_block_allocator_t> tq;
		tq.push(11u);
		tq.push(22u);
		tq.get(1) = std::move(tq.top()); // swap-and-pop move step
		tq.pop();
		tq.push(33u);
		IRIS_ASSERT(tq.get(1) == 11u);
		IRIS_ASSERT(tq.get(2) == 33u);
		IRIS_ASSERT(tq.begin_index() == 1 && tq.end_index() == 3);
		tq.clear();
	}

	// Multi-block churn / indexed access stress: a WIDE component makes the
	// queue element_count small, so inserts span multiple blocks; heavy
	// remove (pop fronts whole blocks) + entity-id reuse must leave every
	// live entry pointing at a slot inside the active pool (regression for
	// the TransformComponent out-of-bounds under streaming churn - a remove()
	// swap-and-pop range bug left the top entity's entry pointing at a popped
	// slot).
	{
		struct WideComp { double m[64]; }; // 512 B -> element_count = block_size/512 (multi-block)
		iris_system_t<entity_t, block_allocator_t, std::allocator, WideComp> wide;
		iris_entity_allocator_t<entity_t> walloc;

		std::vector<entity_t> alive;
		// wave 1: insert 800
		for (size_t i = 0; i < 800; i++) {
			entity_t e = walloc.allocate();
			wide.insert(e, WideComp());
			alive.emplace_back(e);
		}
		// delete ~every 3rd
		for (size_t i = 0; i < alive.size(); i += 3) {
			wide.remove(alive[i]);
			walloc.free(alive[i]);
			alive[i] = ~0u;
		}
		// verify all surviving entities resolve (get()/filter() must not throw out-of-bounds)
		for (entity_t e : alive) {
			if (e == ~0u) continue;
			IRIS_ASSERT(wide.valid(e));
			WideComp* w = nullptr;
			IRIS_ASSERT(wide.filter<WideComp>(e, [&](WideComp& c) { w = &c; }));
			IRIS_ASSERT(w != nullptr);
			(void)w;
		}
		// re-insert on the freed ids (id reuse), then full re-verify
		for (size_t i = 0; i < alive.size(); i++) {
			if (alive[i] == ~0u) {
				alive[i] = walloc.allocate();
				wide.insert(alive[i], WideComp());
			}
		}
		// invariant audit: single live slot per entity, each inside the pool
		{
			const size_t comp_begin = wide.component<WideComp>().begin_index();
			const size_t comp_end = wide.component<WideComp>().end_index();
			std::map<size_t, size_t> slot_use;
			for (auto& kv : wide.get_entity_components()) {
				if (kv.second == static_cast<size_t>(~(entity_t)0)) continue;
				const size_t s = static_cast<size_t>(kv.second);
				IRIS_ASSERT(s >= comp_begin && s < comp_end); // live slot in range
				IRIS_ASSERT(slot_use[s]++ == 0); // no duplicate slots
			}
		}
		for (entity_t e : alive) {
			IRIS_ASSERT(wide.valid(e));
			WideComp* w = nullptr;
			IRIS_ASSERT(wide.filter<WideComp>(e, [&](WideComp& c) { w = &c; }));
			IRIS_ASSERT(w != nullptr);
		}
		// remove everything; after each removal no live entry may point at a
		// popped slot (the exact failure mode of the old swap-and-pop range bug).
		for (entity_t e : alive) {
			wide.remove(e);
			walloc.free(e);
			const size_t cb = wide.component<WideComp>().begin_index(), ce = wide.component<WideComp>().end_index();
			for (auto& kv : wide.get_entity_components()) {
				if (kv.second == static_cast<size_t>(~(entity_t)0)) continue;
				const size_t s = static_cast<size_t>(kv.second);
				IRIS_ASSERT(s >= cb && s < ce);
			}
		}
		walloc.reset();
		wide.clear();
	}


	// Routed-allocator coverage (2026-11-26): an ECS parameterized on a ROUTED
	// allocator (a snapshot region in PaintsNow) must keep ALL of its storage on
	// that allocator — the quick lists' node bookkeeping (nodes /
	// address_to_nodes), the free-entity list and the systems hub's per-system
	// index table included. A host-heap side table that reallocates inside a
	// rolled-back window leaves restored control words pointing at freed memory.
	// The type-level checks do not compile on the pre-fix layout (std::allocator
	// side tables); the runtime pass exercises the stateful-allocator plumbing
	// end to end (converting constructors, move-assignment with propagation,
	// allocator equality) and proves every routed allocation is returned.
	{
		counters_t counters;

		// type level: the side tables are on the ROUTED allocator
		using quick_list_t = iris_queue_quick_list_t<int, counting_allocator_t>;
		struct expose_t : quick_list_t {
			using quick_list_t::nodes;
			using quick_list_t::address_to_nodes;
		};

		static_assert(std::is_same<decltype(expose_t::nodes), std::vector<typename quick_list_t::node_t*, counting_allocator_t<typename quick_list_t::node_t*>>>::value, "nodes must use routed allocator");
		static_assert(std::is_same<decltype(expose_t::address_to_nodes), std::vector<iris_key_value_t<const void*, typename quick_list_t::node_t*>, counting_allocator_t<iris_key_value_t<const void*, typename quick_list_t::node_t*>>>>::value, "address_to_nodes must use routed allocator");

		using routed_systems_t = iris_systems_t<entity_t, counting_allocator_t, counting_allocator_t>;
		using routed_info_t = typename routed_systems_t::system_info_t;
		using routed_key_t = iris_key_value_t<size_t, void*>;
		static_assert(std::is_same<decltype(std::declval<routed_info_t&>().components), std::vector<routed_key_t, counting_allocator_t<routed_key_t>>>::value, "system_info_t::components must use routed allocator");

		// runtime: build a routed ECS large enough to add component-pool NODES
		// (the bookkeeping tables must grow on the routed allocator), then make
		// sure every allocation it made through the allocator is returned once
		// the whole ECS is gone
		counting_allocator_t<entity_t> routed(counters);
		{
			iris_entity_allocator_t<entity_t, counting_allocator_t> entity_allocator(routed);
			routed_systems_t systems(routed, routed);
			{
				iris_system_t<entity_t, counting_allocator_t, counting_allocator_t, iris_component_matrix_t> matrix_system(routed, routed);
				systems.attach(matrix_system);
				for (size_t i = 0; i < 2000; i++) {
					matrix_system.insert(entity_allocator.allocate(), iris_component_matrix_t());
				}

				IRIS_ASSERT(matrix_system.size() == 2000);
				IRIS_ASSERT(counters.live != 0 && counters.total != 0);
			}
		}

		IRIS_ASSERT(counters.live == 0);
	}

	// P0/P1 regressions: iterate_batch stepping, entity allocator fence, insert exception rollback
	{
		struct batch_comp_t { int id; };
		using batch_sys_t = iris_system_t<entity_t, iris_default_block_allocator_t, std::allocator, batch_comp_t>;
		batch_sys_t sys;
		for (entity_t i = 1; i <= 100; i++) {
			sys.insert(i, batch_comp_t{ static_cast<int>(i) });
		}

		std::vector<int> seen;
		using comp_iter_t = decltype(sys.component<batch_comp_t>().begin());
		sys.iterate_batch<batch_comp_t>(7, [&seen](size_t count, comp_iter_t it) {
			for (size_t i = 0; i < count; i++, ++it) {
				seen.push_back(it->id);
			}
			return true;
		});
		IRIS_ASSERT(seen.size() == 100);
		for (size_t i = 0; i < 100; i++) {
			IRIS_ASSERT(seen[i] == static_cast<int>(i + 1));
		}

		// Entity allocator with read-write fence
		iris_entity_allocator_t<entity_t> ea;
		entity_t e1 = ea.allocate();
		entity_t e2 = ea.allocate();
		IRIS_ASSERT(e1 != e2);
		ea.free(e1);
		entity_t e3 = ea.allocate();
		IRIS_ASSERT(e3 == e1);
		ea.reset();
		IRIS_ASSERT(ea.allocate() == 0);

		// Insert exception rollback keeps all component pools consistent
		struct throwing_comp_t {
			bool should_throw;
			throwing_comp_t(bool t = false) : should_throw(t) {}
			throwing_comp_t(const throwing_comp_t& rhs) : should_throw(rhs.should_throw) {
				if (should_throw) {
					throw std::runtime_error("boom");
				}
			}
			throwing_comp_t(throwing_comp_t&& rhs) : should_throw(rhs.should_throw) {
				if (should_throw) {
					throw std::runtime_error("boom");
				}
			}
			throwing_comp_t& operator = (const throwing_comp_t&) = default;
			throwing_comp_t& operator = (throwing_comp_t&&) = default;
		};

		iris_system_t<entity_t, iris_default_block_allocator_t, std::allocator, batch_comp_t, throwing_comp_t> rollback_sys;
		rollback_sys.insert(1, batch_comp_t{ 10 }, throwing_comp_t(false));
		bool threw = false;
		try {
			rollback_sys.insert(2, batch_comp_t{ 20 }, throwing_comp_t(true));
		} catch (const std::runtime_error&) {
			threw = true;
		}
		IRIS_ASSERT(threw);
		IRIS_ASSERT(rollback_sys.size() == 1);
		IRIS_ASSERT(!rollback_sys.valid(2));
		IRIS_ASSERT(rollback_sys.get<batch_comp_t>(1).id == 10);
		IRIS_ASSERT(rollback_sys.component<batch_comp_t>().size() == 1);
		IRIS_ASSERT(rollback_sys.component<throwing_comp_t>().size() == 1);
		IRIS_ASSERT(rollback_sys.component<batch_comp_t>().begin_index() == rollback_sys.component<entity_t>().begin_index());
		IRIS_ASSERT(rollback_sys.component<batch_comp_t>().end_index() == rollback_sys.component<entity_t>().end_index());
		rollback_sys.insert(2, batch_comp_t{ 21 }, throwing_comp_t(false));
		IRIS_ASSERT(rollback_sys.size() == 2);
		IRIS_ASSERT(rollback_sys.valid(2));
		IRIS_ASSERT(rollback_sys.get<batch_comp_t>(1).id == 10);
		IRIS_ASSERT(rollback_sys.get<batch_comp_t>(2).id == 21);

		// Also verify rollback across a chunk boundary (forces chain_node + pop_back unlink)
		constexpr size_t per_chunk = iris_queue_quick_list_t<batch_comp_t, iris_default_block_allocator_t>::element_count;
		for (size_t i = 3; i <= per_chunk; i++) {
			rollback_sys.insert(static_cast<entity_t>(i), batch_comp_t{ static_cast<int>(i * 10) }, throwing_comp_t(false));
		}
		bool threw_boundary = false;
		try {
			rollback_sys.insert(static_cast<entity_t>(per_chunk + 1), batch_comp_t{ 9999 }, throwing_comp_t(true));
		} catch (const std::runtime_error&) {
			threw_boundary = true;
		}
		IRIS_ASSERT(threw_boundary);
		IRIS_ASSERT(rollback_sys.size() == per_chunk);
		IRIS_ASSERT(!rollback_sys.valid(static_cast<entity_t>(per_chunk + 1)));
		IRIS_ASSERT(rollback_sys.get<batch_comp_t>(1).id == 10);
		IRIS_ASSERT(rollback_sys.get<batch_comp_t>(static_cast<entity_t>(per_chunk)).id == static_cast<int>(per_chunk * 10));
		rollback_sys.insert(static_cast<entity_t>(per_chunk + 1), batch_comp_t{ 7777 }, throwing_comp_t(false));
		IRIS_ASSERT(rollback_sys.get<batch_comp_t>(static_cast<entity_t>(per_chunk + 1)).id == 7777);
	}

	// Regression: iris_queue_list_t / iris_queue_quick_list_t reset(reserved) + iterator + locate_node + double reset
	{
		using small_ql_t = iris_queue_quick_list_t<int, iris_default_block_allocator_t>;
		small_ql_t ql;
		constexpr size_t cap = small_ql_t::element_count;
		for (size_t i = 0; i < cap + 5; i++) {
			ql.push(static_cast<int>(i + 1));
		}
		// Keep 2 nodes reserved
		ql.reset(2 * cap);
		// Second consecutive reset(reserved) must not double-remove reserved node
		ql.reset(2 * cap);
		ql.push(101);
		ql.push(102);

		// Iterator must stop cleanly at end() and NOT step into the empty reserved node
		std::vector<int> walked;
		for (auto it = ql.begin(); it != ql.end(); ++it) {
			walked.push_back(*it);
		}
		IRIS_ASSERT(walked.size() == 2 && walked[0] == 101 && walked[1] == 102);
		IRIS_ASSERT(ql.begin() + 2 == ql.end());
		IRIS_ASSERT(ql.get(0) == 101 && ql.get(1) == 102);

		// Pop + push past first window so node0's end_index exceeds reserved node1's stale counter,
		// then verify locate_node() still finds every live index and chain_node() re-activates node1 cleanly.
		ql.pop();
		for (size_t i = 0; i < cap + 3; i++) {
			ql.push(static_cast<int>(200 + i));
		}
		size_t bidx = ql.begin_index();
		IRIS_ASSERT(ql.get(bidx) == 102);
		for (size_t i = 0; i < cap + 3; i++) {
			IRIS_ASSERT(ql.get(bidx + 1 + i) == static_cast<int>(200 + i));
		}

		// Final reset(0) frees all reserved nodes cleanly
		ql.reset(0);
		IRIS_ASSERT(ql.empty());
	}

	// Regression: exception safety for iris_queue_t (batch push/pop/allocate) and
	// iris_queue_quick_list_t (chain_and_fill element ctor throw & allocator bad_alloc).
	{
		struct tracked_t {
			static int& live_count() {
				static int c = 0;
				return c;
			}
			static int& throw_on_copy() {
				static int n = -1;
				return n;
			}
			static int& throw_on_default() {
				static int n = -1;
				return n;
			}
			static int& throw_on_move_assign() {
				static int n = -1;
				return n;
			}

			int value;
			bool alive;

			tracked_t() : value(0), alive(true) {
				if (throw_on_default() == 0) {
					throw_on_default() = -1;
					throw std::runtime_error("default ctor throw");
				}
				if (throw_on_default() > 0) --throw_on_default();
				++live_count();
			}
			explicit tracked_t(int v) : value(v), alive(true) {
				++live_count();
			}
			tracked_t(const tracked_t& rhs) : value(rhs.value), alive(true) {
				if (throw_on_copy() == 0) {
					throw_on_copy() = -1;
					throw std::runtime_error("copy ctor throw");
				}
				if (throw_on_copy() > 0) --throw_on_copy();
				++live_count();
			}
			tracked_t(tracked_t&& rhs) noexcept : value(rhs.value), alive(true) {
				rhs.value = -999;
				++live_count();
			}
			tracked_t& operator = (tracked_t&& rhs) {
				if (throw_on_move_assign() == 0) {
					throw_on_move_assign() = -1;
					throw std::runtime_error("move assign throw");
				}
				if (throw_on_move_assign() > 0) --throw_on_move_assign();
				value = rhs.value;
				rhs.value = -999;
				return *this;
			}
			~tracked_t() noexcept {
				IRIS_ASSERT(alive);
				alive = false;
				--live_count();
			}
		};

		// 1) iris_queue_t::push(from, to) throwing mid-batch publishes constructed prefix with zero leaks
		tracked_t::live_count() = 0;
		{
			iris_queue_t<tracked_t> q;
			std::vector<tracked_t> src;
			for (int i = 0; i < 6; i++) src.emplace_back(10 + i);

			tracked_t::throw_on_copy() = 3; // 3 succeed, 4th throws
			bool caught = false;
			try {
				q.push(src.begin(), src.end());
			} catch (const std::runtime_error&) {
				caught = true;
			}
			IRIS_ASSERT(caught);
			IRIS_ASSERT(q.size() == 3);
			for (int i = 0; i < 3; i++) {
				IRIS_ASSERT(q.top().value == 10 + i);
				q.pop();
			}
			IRIS_ASSERT(q.empty());
		}
		IRIS_ASSERT(tracked_t::live_count() == 0);

		// 2) iris_queue_t::pop(from, to) throwing mid-batch advances pop_count by exact popped count (no double-destroy)
		{
			iris_queue_t<tracked_t> q;
			for (int i = 0; i < 5; i++) q.push(tracked_t(20 + i));
			std::vector<tracked_t> dst(5);

			tracked_t::throw_on_move_assign() = 2; // 2 succeed, 3rd throws
			bool caught = false;
			try {
				q.pop(dst.begin(), dst.end());
			} catch (const std::runtime_error&) {
				caught = true;
			}
			IRIS_ASSERT(caught);
			IRIS_ASSERT(q.size() == 3);
			IRIS_ASSERT(dst[0].value == 20 && dst[1].value == 21);
			// Remaining 3 elements (including the one whose move-assign threw) are still live and valid
			IRIS_ASSERT(q.top().value == 22);
			for (int i = 2; i < 5; i++) {
				IRIS_ASSERT(q.top().value == 20 + i);
				q.pop();
			}
			IRIS_ASSERT(q.empty());
		}
		IRIS_ASSERT(tracked_t::live_count() == 0);

		// 3) iris_queue_t::allocate() throwing mid-construction rolls back with zero leaks
		{
			iris_queue_t<tracked_t> q;
			tracked_t::throw_on_default() = 2; // 2 succeed, 3rd throws
			bool caught = false;
			try {
				q.allocate(4, 1);
			} catch (const std::runtime_error&) {
				caught = true;
			}
			IRIS_ASSERT(caught);
			IRIS_ASSERT(q.empty());
		}
		IRIS_ASSERT(tracked_t::live_count() == 0);

		// 4) iris_queue_quick_list_t::push() throwing in element ctor across chunk boundary
		//    (both fresh node and reserved node after reset(2*cap)): no empty push_head, pop_back() safe
		{
			using tracked_ql_t = iris_queue_quick_list_t<tracked_t, iris_default_block_allocator_t>;
			tracked_ql_t ql;
			constexpr size_t cap = tracked_ql_t::element_count;
			for (size_t i = 0; i < cap; i++) {
				ql.push(tracked_t(static_cast<int>(100 + i)));
			}

			// Fresh node chain boundary: copy ctor throws -> push_head stays on node0 (non-empty)
			tracked_t probe(999);
			tracked_t::throw_on_copy() = 0;
			bool caught = false;
			try {
				ql.push(probe);
			} catch (const std::runtime_error&) {
				caught = true;
			}
			IRIS_ASSERT(caught);
			IRIS_ASSERT(ql.size() == cap);
			ql.pop_back(); // must NOT assert on empty push_head
			IRIS_ASSERT(ql.size() == cap - 1);

			// Now grow to 2 nodes, reset keeping 2 reserved, refill node0, throw on reserved node1
			ql.push(tracked_t(500));
			ql.push(tracked_t(501));
			ql.reset(2 * cap);
			for (size_t i = 0; i < cap; i++) {
				ql.push(tracked_t(static_cast<int>(200 + i)));
			}
			tracked_t::throw_on_copy() = 0;
			caught = false;
			try {
				ql.push(probe);
			} catch (const std::runtime_error&) {
				caught = true;
			}
			IRIS_ASSERT(caught);
			IRIS_ASSERT(ql.size() == cap);
			ql.pop_back();
			IRIS_ASSERT(ql.size() == cap - 1);
			ql.push(tracked_t(600));
			ql.push(tracked_t(601));
			IRIS_ASSERT(ql.size() == cap + 1);
			IRIS_ASSERT(ql.get(ql.begin_index() + cap).value == 601);
		}
		IRIS_ASSERT(tracked_t::live_count() == 0);

		// 5) iris_queue_quick_list_t with fault-injecting allocator: bad_alloc at every allocation
		//    step during chain_and_fill (node_t alloc, ring_buffer alloc, vector node_insert realloc)
		//    and during constructor. Every failure must roll back cleanly with zero leaked blocks or desync.
		{
			using fault_ql_t = iris_queue_quick_list_t<int, counting_allocator_t>;
			constexpr size_t cap = fault_ql_t::element_count;

			// 5a: iris_queue_list_t constructor bad_alloc at each step (node_t alloc & ring_buffer alloc)
			// (Note: std::vector(const Alloc&) is noexcept in C++17, and MSVC Debug allocates
			//  _Container_proxy inside it, so constructor fault-injection targets iris_queue_list_t directly.)
			using fault_list_t = iris_queue_list_t<int, counting_allocator_t>;
			for (int k = 0; k < 3; k++) {
				counters_t c;
				c.fail_after = k;
				counting_allocator_t<typename fault_list_t::node_t> alloc(c);
				try {
					fault_list_t ql(alloc);
					ql.push(42);
					IRIS_ASSERT(ql.top() == 42);
				} catch (const std::bad_alloc&) {
				}
				IRIS_ASSERT(c.live == 0);
			}

			// 5b: chain_and_fill bad_alloc at each step (node_t alloc, ring_buffer alloc,
			//     nodes.reserve, address_to_nodes insert) on fresh node AND reserved node
			for (int k = 0; k < 6; k++) {
				counters_t c;
				counting_allocator_t<typename fault_ql_t::node_t> alloc(c);
				{
					fault_ql_t ql(alloc);
					for (size_t i = 0; i < cap; i++) {
						ql.push(static_cast<int>(i + 1));
					}

					// Inject bad_alloc at the k-th allocation inside chain_and_fill (fresh node)
					c.fail_after = k;
					bool threw = false;
					try {
						ql.push(9001);
					} catch (const std::bad_alloc&) {
						threw = true;
					}
					c.fail_after = -1;

					if (threw) {
						// Container must remain completely intact at size == cap, pop_back safe,
						// and a subsequent retry must succeed cleanly.
						IRIS_ASSERT(ql.size() == cap);
						IRIS_ASSERT(ql.get(ql.begin_index() + cap - 1) == static_cast<int>(cap));
						ql.pop_back();
						IRIS_ASSERT(ql.size() == cap - 1);
						ql.push(static_cast<int>(cap));
						ql.push(9001);
					}
					IRIS_ASSERT(ql.size() == cap + 1);
					IRIS_ASSERT(ql.get(ql.begin_index() + cap) == 9001);

					// Also test reserved-node chain_and_fill bad_alloc (node_insert vector realloc)
					ql.reset(2 * cap);
					for (size_t i = 0; i < cap; i++) {
						ql.push(static_cast<int>(1000 + i));
					}
					c.fail_after = k;
					threw = false;
					try {
						ql.push(9002);
					} catch (const std::bad_alloc&) {
						threw = true;
					}
					c.fail_after = -1;

					if (threw) {
						IRIS_ASSERT(ql.size() == cap);
						ql.pop_back();
						ql.push(static_cast<int>(1000 + cap - 1));
						ql.push(9002);
					}
					IRIS_ASSERT(ql.size() == cap + 1);
					IRIS_ASSERT(ql.get(ql.begin_index() + cap) == 9002);
				}
				IRIS_ASSERT(c.live == 0);
			}
		}
	}
	return 0;
}

