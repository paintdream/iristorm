#include "../src/iris_dispatcher.h"
#include "../src/iris_common.inl"
#include <cstdio>
#include <future>
#include <chrono>
#include <stdexcept>
using namespace iris;

template <bool strand>
static void external_poll();
template <bool strand>
static void stack_op();
template <bool strand>
static void not_pow_two();
template <bool strand>
static void framed_data();
template <bool strand>
static void spsc_stream();
template <bool strand>
static void simple_explosion();
template <bool strand>
static void garbage_collection();
template <bool strand>
static void acquire_release();
template <bool strand>
static void graph_dispatch();
template <bool strand>
static void accumulate();
template <bool strand>
static void main_thread_worker();
template <bool strand>
static void review_regressions();

template <bool strand>
static void run_tests() {
	external_poll<strand>();
	stack_op<strand>();
	not_pow_two<strand>();
	framed_data<strand>();
	spsc_stream<strand>();
	simple_explosion<strand>();
	garbage_collection<strand>();
	acquire_release<strand>();
	graph_dispatch<strand>();
	accumulate<strand>();
	main_thread_worker<strand>();
	review_regressions<strand>();
}

int main(void) {
	run_tests<false>();
	run_tests<true>();
	return 0;
}

template <typename element_t>
using worker_allocator_t = iris_object_allocator_t<element_t>;

template <bool strand>
void external_poll() {
	static constexpr size_t thread_count = 4;
	static constexpr size_t warp_count = 8;

	using worker_t = iris_async_worker_t<std::thread, std::function<void()>, worker_allocator_t>;
	using warp_t = iris_warp_t<worker_t, strand>;

	worker_t worker(thread_count);
	std::promise<bool> started;
	std::future<bool> future = started.get_future();
	size_t i = worker.get_thread_count();
	worker.append([&future, &started, &worker, i]() mutable {
		// copied from iris_async_worker_t<>::start() thread routine
		try {
			future.get();

			worker.make_current(i);
			printf("[[ external thread running ... ]]\n");

			while (!worker.is_terminated()) {
				if (worker.poll_one(0, std::chrono::milliseconds(20))) {
					// there is no 0 priority task, assert it
					IRIS_ASSERT(false);
				}
			}

			printf("[[ external thread exited ... ]]\n");
		} catch (std::bad_alloc&) {
			throw; // by default, terminate
		} catch (std::exception&) {
			throw;
		}
	});

	worker.start();
	started.set_value(true);

	std::vector<warp_t> warps;
	warps.reserve(warp_count);
	for (size_t w = 0; w < warp_count; w++) {
		warps.emplace_back(worker, 1);
	}

	warps[0].queue_routine_post([&worker]() {
		worker.terminate();
	});
	worker.join();
}

template <bool strand>
void stack_op() {
	static constexpr size_t thread_count = 4;
	static constexpr size_t warp_count = 8;
	iris_async_worker_t<> worker(thread_count);
	using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;
	std::vector<warp_t> warps;
	warps.reserve(warp_count);
	for (size_t i = 0; i < warp_count; i++) {
		warps.emplace_back(worker);
	}

	worker.append(std::thread()); // add a dummy thread
	worker.start();

	std::atomic<size_t> counter;
	counter.store(warp_count, std::memory_order_relaxed);
	for (size_t i = 0; i < warp_count; i++) {
		warps[i].queue_routine_post([&, i]() {
			for (size_t k = 0; k < warp_count; k++) {
				IRIS_ASSERT(i == warp_t::get_current() - &warps[0]);
				typename warp_t::preempt_guard_t guard(warps[k], 0);
				printf("take warp %d based on %d %s\n", int(k), int(i), guard ? "success!" : "failed!");
			}

			if (counter.fetch_sub(1, std::memory_order_release) == 1) {
				worker.terminate();
			}
		});
	}

	worker.join();
}

template <bool strand>
void not_pow_two() {
	struct pos_t {
		pos_t(float xx, float yy, float zz) : x(xx), y(yy), z(zz) {}
		float x, y, z;
	};

	iris_queue_list_t<pos_t> data;
	data.push(pos_t(1, 2, 3));
	data.push(pos_t(1, 2, 3));
	pos_t d = data.top();
	data.pop();
	d.x = 2;
}

template <bool strand>
void framed_data() {
	printf("[[ demo for iris dispatcher : framed_data ]]\n");

	iris_queue_list_t<int> data;

	int temp[4] = { 5, 8, 13, 21 };
	for (size_t j = 0; j < 256; j++) {
		data.push(temp, temp + 4);

		// thread 1
		iris_queue_frame_t<decltype(data)> q(data);
		q.push(1);
		q.push(2);
		q.release();
		q.push(3);
		q.push(4);
		q.push(5);
		q.release();
		q.push(6);
		q.release();

		int other[4];
		data.pop(other, other + 4);
		for (size_t k = 0; k < 4; k++) {
			IRIS_ASSERT(other[k] == temp[k]);
		}

		// thread 2
		int i = 0;
		while (q.acquire()) {
			printf("frame %d\n", i++);

			for (auto&& x : q) {
				printf("%d\n", x);
			}
		}
	}
}

template <bool strand>
void spsc_stream() {
	printf("[[ demo for iris dispatcher : spsc_stream ]]\n");

	// single producer single consumer pipeline with streaming bulk push:
	// the producer promises never to read the pushed data back, so large
	// trivially-copyable runs go through NT stores (see iris_queue_t::push_stream)
	iris_queue_list_t<uint8_t> pipe;

	std::thread consumer([&]() {
		uint8_t sink[4096];
		size_t got = 0;
		while (got < 4096 * 32) {
			const uint8_t* r = pipe.pop(sink, sink + sizeof(sink));
			const size_t m = static_cast<size_t>(r - sink);
			if (m == 0) continue;
			IRIS_ASSERT(sink[0] == static_cast<uint8_t>(got / 4096));
			got += m;
		}
	});

	for (size_t i = 0; i < 32; i++) {
		uint8_t chunk[4096];
		memset(chunk, static_cast<int>(i), sizeof(chunk));
		const uint8_t* from = chunk;
		const uint8_t* end = chunk + sizeof(chunk);
		const uint8_t* p = from;
		while (p != end) {
			p = pipe.push_stream(p, end);
		}
	}

	consumer.join();
	IRIS_ASSERT(pipe.empty());
}

template <bool strand>
void simple_explosion(void) {
	static constexpr size_t thread_count = 4;
	static constexpr size_t warp_count = 8;

	using worker_t = iris_async_worker_t<std::thread, std::function<void()>, worker_allocator_t>;
	using warp_t = iris_warp_t<worker_t, strand>;

	worker_t worker(thread_count);
	iris_async_balancer_t<worker_t> balancer(worker);
	balancer.down();
	balancer.up();

	std::promise<bool> started;
	std::future<bool> future = started.get_future();
	size_t i = worker.get_thread_count();
	worker.append([&future, &started, &worker, i]() mutable {
		// copied from iris_async_worker_t<>::start() thread routine
		try {
			future.get();
			worker.make_current(i);
			printf("[[ external thread running ... ]]\n");

			while (!worker.is_terminated()) {
				if (worker.poll_one(0, std::chrono::milliseconds(20))) {
					printf("[[ external thread has polled a task ... ]]\n");
				}
			}

			printf("[[ external thread exited ... ]]\n");
		} catch (std::bad_alloc&) {
			throw; // by default, terminate
		} catch (std::exception&) {
			throw;
		}
	});

	worker.start();
	started.set_value(true);

	std::vector<warp_t> warps;
	warps.reserve(warp_count);
	for (size_t w = 0; w < warp_count; w++) {
		warps.emplace_back(worker);
	}

	srand((unsigned int)time(nullptr));
	printf("[[ demo for iris dispatcher : simple_explosion ]] \n");

	int32_t warp_data[warp_count] = { 0 };
	enable_read_write_fence_t<> fences[warp_count] = {};
	static constexpr size_t split_count = 4;
	static constexpr size_t terminate_factor = 100;
	static constexpr size_t parallel_factor = 11;
	static constexpr size_t parallel_count = 6;

	std::function<void()> explosion;

	// queue tasks randomly to test if dispatcher could handle them correctly.
	explosion = [&warps, &explosion, &worker, &warp_data, &fences]() {
		if (worker.is_terminated())
			return;

		warp_t& current_warp = *warp_t::get_current();
		size_t warp_index = &current_warp - &warps[0];
		do {
			auto write_guard = fences[warp_index].write_fence();

			warp_data[warp_index]++;

			// simulate working
			std::this_thread::sleep_for(std::chrono::milliseconds(rand() % 40));
			warp_data[warp_index]++;

			if (rand() % terminate_factor == 0) {
				// randomly terminates
				worker.terminate();
			}

			warp_data[warp_index]++;
		} while (false);

		// randomly dispatch to warp
		for (size_t i = 0; i < split_count; i++) {
			// notice that we cannot use queue_routine() here since it may suspend the current warp within calling
			warps[rand() % warp_count].queue_routine_post(explosion);
		}

		do {
			auto write_guard = fences[warp_index].write_fence();
			warp_data[warp_index] -= 3;
		} while (false);

		if (rand() % parallel_factor == 0) {
			// read-write lock example: multiple reading blocks writing
			std::shared_ptr<std::atomic<int32_t>> shared_value = std::make_shared<std::atomic<int32_t>>(-0x7fffffff);
			for (size_t i = 0; i < parallel_count; i++) {
				current_warp.queue_routine_parallel_post([shared_value, warp_index, &warp_data, &fences, &warps]() {
					auto read_guard = fences[warp_index].read_fence();
					// only read operations
					std::this_thread::sleep_for(std::chrono::milliseconds(rand() % 40));
					int32_t v = shared_value->exchange(warp_data[warp_index], std::memory_order_release);
					IRIS_ASSERT(v == warp_data[warp_index] || v == -0x7fffffff);
				});

				if (i == parallel_count / 2) {
					current_warp.yield();
				}
			}
		}
	};

	// invoke explosion from external thread (current thread is external to the threads in thread pool)
	warps[0].queue_routine_post(explosion);
	worker.join();

	// finished!
	while (warp_t::poll(warps.begin(), warps.end())) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	printf("after: \n");
	for (size_t k = 0; k < warp_count; k++) {
		printf("warp %d : %d\n", int(k), warp_data[k]);
	}
}

template <bool strand>
struct count_warp_t : iris_warp_t<iris_async_worker_t<>, strand, count_warp_t<strand>> {
	template <typename... args_t>
	count_warp_t(args_t&&... args) : iris_warp_t<iris_async_worker_t<>, strand, count_warp_t>(std::forward<args_t>(args)...) {}
	~count_warp_t() {
		assert(counter == 0);
	}

	int counter = 0;
	void enter_warp() {
		counter++;
	}

	void leave_warp() {
		counter--;
	}

	size_t enter_join_warp() {
		return 0;
	}

	size_t leave_join_warp() {
		return 0;
	}

	void suspend_warp() {}
	void resume_warp() {}
	void flush_warp() {}
};

template <bool strand>
void garbage_collection() {
	static constexpr size_t thread_count = 8;
	static constexpr size_t warp_count = 16;
	using warp_t = count_warp_t<strand>;

	for (size_t m = 0; m < 4; m++) {
		iris_async_worker_t<> worker(thread_count);
		worker.start();

		std::vector<warp_t> warps;
		warps.reserve(warp_count);
		for (size_t i = 0; i < warp_count; i++) {
			warps.emplace_back(worker);
		}

		srand((unsigned int)time(nullptr));
		printf("[[ demo for iris dispatcher : garbage_collection ]]\n");
		struct node_t {
			size_t warp_index = 0;
			size_t visit_count = 0; // we do not use std::atomic<> here.
			std::vector<size_t> references;
		};

		struct graph_t {
			std::vector<node_t> nodes;
		};

		// randomly initialize connections.
		static constexpr size_t node_count = 4096;
		static constexpr size_t max_node_connection = 5;
		static constexpr size_t extra_node_connection_root = 20;

		graph_t graph;
		graph.nodes.reserve(node_count);

		for (size_t i = 0; i < node_count; i++) {
			node_t node;
			node.warp_index = rand() % warp_count;

			size_t connection = rand() % max_node_connection;
			node.references.reserve(connection);

			for (size_t k = 0; k < connection; k++) {
				node.references.emplace_back(rand() % node_count); // may connected to it self
			}

			graph.nodes.emplace_back(std::move(node));
		}

		// select random root
		size_t root_index = rand() % node_count;

		// ok now let's start collect from root!
		std::function<void(size_t)> collector;
		std::atomic<size_t> collecting_count;
		collecting_count.store(0, std::memory_order_release);

		collector = [&warps, &collector, &worker, &graph, &collecting_count](size_t node_index) {
			warp_t& current_warp = *static_cast<warp_t*>(warp_t::get_current());
			size_t warp_index = &current_warp - &warps[0];

			node_t& node = graph.nodes[node_index];
			IRIS_ASSERT(node.warp_index == warp_index);
			current_warp.validate();

			if (node.visit_count == 0) {
				node.visit_count++;

				for (size_t i = 0; i < node.references.size(); i++) {
					size_t next_node_index = node.references[i];
					size_t next_node_warp = graph.nodes[next_node_index].warp_index;
					collecting_count.fetch_add(1, std::memory_order_acquire);
					current_warp.validate();
					warps[next_node_warp].queue_routine(std::bind(collector, next_node_index));
				}
			}

			if (collecting_count.fetch_sub(1, std::memory_order_release) == 1) {
				// all work finished.
				size_t collected_count = 0;
				for (size_t k = 0; k < graph.nodes.size(); k++) {
					node_t& subnode = graph.nodes[k];
					IRIS_ASSERT(subnode.visit_count < 2);
					collected_count += subnode.visit_count;
					subnode.visit_count = 0;
				}

				printf("garbage_collection finished. %d of %d collected.\n", int(collected_count), int(graph.nodes.size()));
				worker.terminate();
			}
		};

		collecting_count.fetch_add(1, std::memory_order_acquire);
		// add more references to root
		for (size_t j = 0; j < extra_node_connection_root; j++) {
			graph.nodes[root_index].references.emplace_back(rand() % node_count);
		}

		// invoke explosion from external thread (current thread is external to the threads in thread pool)
		warps[graph.nodes[root_index].warp_index].queue_routine_post(std::bind(collector, root_index));
		worker.join();

		// finished!
		while (warp_t::poll(warps.begin(), warps.end())) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	}
}

template <bool strand>
void graph_dispatch() {
	static constexpr size_t thread_count = 8;
	static constexpr size_t warp_count = 16;
	iris_async_worker_t<> worker(thread_count);
	using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;
	worker.start();

	std::vector<warp_t> warps;
	warps.reserve(warp_count);
	for (size_t i = 0; i < warp_count; i++) {
		warps.emplace_back(worker);
	}

	printf("[[ demo for iris dispatcher : graph_dispatch ]]\n");

	std::atomic<size_t> task_count;
	static constexpr size_t total_pass = 716;
	task_count.store(0, std::memory_order_relaxed);

	struct dispatcher_t : iris_dispatcher_t<warp_t, dispatcher_t> {
		dispatcher_t(iris_async_worker_t<>& w) : iris_dispatcher_t<warp_t, dispatcher_t>(w) {}
		void dispatcher_complete() {
			this->async_worker.terminate();
		}

		using routine_handle_t = iris_dispatcher_t<warp_t, dispatcher_t>::routine_handle_t;
		void dispatcher_enter_execute(const routine_handle_t&) {}
		void dispatcher_leave_execute(const routine_handle_t&) {}
	};

	using routine_handle_t = dispatcher_t::routine_handle_t;
	dispatcher_t dispatcher(worker);

	routine_handle_t last = dispatcher.allocate(nullptr);
	for (size_t k = 0; k < total_pass; k++) {
		routine_handle_t d = dispatcher.allocate(&warps[2], [&task_count](const auto& handle) {
			task_count.fetch_sub(1, std::memory_order_release);
			printf("Warp 2 task [4]\n");
		});

		routine_handle_t a = dispatcher.allocate(&warps[0], [&task_count](const auto& handle) {
			task_count.fetch_sub(1, std::memory_order_release);
			printf("Warp 0 task [1]\n");
		});

		routine_handle_t b = dispatcher.allocate(&warps[1], [&dispatcher, dd = dispatcher.defer(d).move(), &task_count](const auto& handle) {
			routine_handle_t d(dd);
			task_count.fetch_sub(1, std::memory_order_release);
			printf("Warp 1 task [2]\n");
			dispatcher.dispatch(std::move(d));
		});

		dispatcher.order(a, b);
		// dispatcher.order(b, a); // trigger validate assertion

		auto c = dispatcher.allocate(nullptr, [&task_count](const auto& handle) {
			task_count.fetch_sub(1, std::memory_order_release);
			printf("Warp nil task [3]\n");
		});
		dispatcher.order(b, c);
		// dispatcher.order(c, a);// trigger validate assertion
		dispatcher.order(b, d);

		worker.queue([&dispatcher, aa = a.move(), bb = b.move(), cc = c.move(), dd = d.move(), &task_count]() {
			routine_handle_t a(aa), b(bb), c(cc), d(dd);
			task_count.fetch_add(4, std::memory_order_release);
			dispatcher.dispatch(std::move(a));
			dispatcher.dispatch(std::move(b));
			dispatcher.dispatch(std::move(c));
			dispatcher.dispatch(std::move(d));
		});
	}

	static constexpr size_t max_task_count = 0x100;
	uint8_t executed[max_task_count] = { 0 };
	routine_handle_t tasks[max_task_count];
	size_t sum_factors = 0;

	for (size_t n = 0; n < max_task_count; n++) {
		warp_t* warp = &warps[0];
		tasks[n] = dispatcher.allocate(nullptr, [&dispatcher, n, warp, &executed, &sum_factors](const auto& handle) {
			size_t sum = 0;
			for (size_t m = 2; m < n; m++) {
				if (n % m == 0) {
					IRIS_ASSERT(executed[m]);
					sum += n;
				}
			}

			executed[n]++;
			dispatcher.dispatch(dispatcher.allocate(warp, [sum, &sum_factors](const auto& handle) {
				// it's thread safe because we are in warp 0
				sum_factors += sum;
			}));
		});

		for (size_t m = 2; m < n; m++) {
			if (n % m == 0) {
				dispatcher.order(tasks[m], tasks[n]);
			}
		}
	}

	for (size_t n = max_task_count; n != 0; n--) {
		dispatcher.dispatch(std::move(tasks[n - 1]));
	}

	dispatcher.dispatch(std::move(last));
	worker.join();
	IRIS_ASSERT(task_count.load(std::memory_order_acquire) == 0);
	printf("sum of factors: %d\n", (int)sum_factors);

	// finished!
	while (warp_t::poll(warps.begin(), warps.end())) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
}

template <bool strand>
void acquire_release() {
	static constexpr size_t thread_count = 8;
	using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;

	iris_async_worker_t<> worker(thread_count);
	worker.start();

	warp_t main_warp(worker, 0);
	std::atomic<int> counter;
	counter.store(0, std::memory_order_relaxed);

	for (size_t i = 0; i < 1000; i++) {
		worker.queue([&counter, &worker, &main_warp]() {
			std::shared_ptr<bool> shared = std::make_shared<bool>(false);
			main_warp.queue_routine_post([shared]() {
				*shared = true;
			});

			worker.queue([&counter, &worker, &main_warp, shared]() {
				// place a barrier here so that the queue_routine_post below must be scheduled after the one above
				main_warp.queue_barrier();
				main_warp.queue_routine_post([&worker, shared, &counter]() {
					IRIS_ASSERT(*shared == true);
					if (counter.fetch_add(1, std::memory_order_acquire) + 1 == 1000)
						worker.terminate();
				});
			});

			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		});
	}

	worker.join();
	while (main_warp.poll()) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
}

constexpr size_t parallel_count = 512;
template <bool strand>
static void accumulate() {
	static constexpr size_t thread_count = 8;
	using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;

	iris_async_worker_t<> worker(thread_count);
	worker.start();

	warp_t main_warp(worker, 0);
	size_t test = 0;
	for (size_t k = 0; k < 5; k++) {
		printf("---------------------------------\n");
		size_t result = 0;
		std::atomic<int> active_count = 0;
		active_count.fetch_add(1, std::memory_order_relaxed);
		for (size_t i = 0; i < parallel_count; i++) {
			active_count.fetch_add(1, std::memory_order_relaxed);
			main_warp.queue_routine_parallel_post([i, &main_warp, &result, &active_count]() {
				size_t sum = 0;
				for (size_t n = 0; n < (parallel_count - i); n++) {
					sum = sum + n * n;
				}

				if (active_count.fetch_sub(1, std::memory_order_acquire) == 1) {
					printf("accumulate compute completed\n");
				}

				main_warp.queue_routine([sum, i, &result]() {
					if (i % 100 == 0 || i == parallel_count - 1) {
						printf("accumulate summary checkpoint %d. (may appears before compute completed)\n", (int)i);
					}

					result += sum;
				});
			});
		}

		if (active_count.fetch_sub(1, std::memory_order_acquire) == 1) {
			printf("accumulate compute completed\n");
		}

		while (main_warp.poll()) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}

		printf("accumulate pass %d: %d\n", (int)k, (int)result);
		IRIS_ASSERT(test == 0 || test == result);
		test = result;
	}
}

// The calling thread as the only worker (no internal threads):
//   * start() with no thread slot at all -> lays out one placeholder slot,
//   * append() without start() and then poll_one() -> harmless no-op,
//   * suspend/resume + parallel posts driven solely by poll_one().
template <bool strand>
void main_thread_worker() {
	{ // zero threads, nothing appended: start() lays out one placeholder slot
		iris_async_worker_t<> worker;
		worker.start();
		IRIS_ASSERT(worker.get_thread_count() == 1);
		worker.make_current(0);

		size_t ran = 0;
		worker.queue([&]() { ran++; });
		size_t polls = 0;
		while (ran == 0 && polls < 8) {
			worker.poll_one();
			polls++;
		}

		IRIS_ASSERT(ran == 1);
		worker.terminate();
		worker.join();
		worker.make_current(~size_t(0));
	}

	{ // appended but never started: poll_one() is a harmless no-op, queue() runs inline
		iris_async_worker_t<> worker;
		size_t slot = worker.append(std::thread());
		(void)slot;
		IRIS_ASSERT(worker.poll_one() == false);
		size_t ran = 0;
		worker.queue([&]() { ran++; }); // not started -> executes immediately
		IRIS_ASSERT(ran == 1);
	}

	{ // main-thread worker with make_current(slot): suspend/resume + parallel posts
		iris_async_worker_t<> worker;
		size_t slot = worker.append(std::thread());
		worker.start();
		worker.make_current(slot);

		using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;
		{
			warp_t warp(worker);
			warp.suspend();

			size_t ran = 0;
			warp.queue_routine_post([&]() { ran++; });
			size_t busy = 0;
			for (size_t i = 0; i < 16; i++) {
				if (worker.poll_one()) {
					busy++;
				}
			}

			IRIS_ASSERT(ran == 0); // still suspended
			IRIS_ASSERT(busy <= 1); // one execute_t, then idle
			warp.resume();

			size_t parallel_ran = 0;
			warp.queue_routine_parallel_post([&]() { parallel_ran++; });

			size_t polls = 0;
			while ((ran == 0 || parallel_ran == 0) && polls < 16) {
				worker.poll_one();
				polls++;
			}

			IRIS_ASSERT(ran == 1 && parallel_ran == 1);
			worker.terminate();
			worker.join();
		}

		worker.make_current(~size_t(0));
	}

	{ // cross-worker posting: threads of a 4-thread worker posting into a 1-thread worker's warp
		iris_async_worker_t<> worker_a(4);
		iris_async_worker_t<> worker_b(1);
		worker_a.start();
		worker_b.start();

		using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;
		{
			warp_t warp_b(worker_b);
			static constexpr size_t total = 256;
			std::atomic<size_t> count(0);

			for (size_t i = 0; i < total; i++) {
				worker_a.queue([&warp_b, &count]() {
					warp_b.queue_routine_post([&count]() {
						count.fetch_add(1, std::memory_order_relaxed);
					});
				});
			}

			while (count.load(std::memory_order_acquire) != total) {
				std::this_thread::yield();
			}

			worker_a.terminate();
			worker_a.join();
			worker_b.terminate();
			worker_b.join();
			while (warp_b.poll()) {}
		}
	}

	{ // FIFO order inside ring slot + unbounded overflow fallback when all duplicate rings fill
		iris_async_worker_t<> worker;
		size_t slot = worker.append(std::thread());
		worker.start();
		worker.make_current(slot);

		static constexpr size_t fifo_count = 32;
		std::vector<size_t> order;
		order.reserve(fifo_count);
		for (size_t i = 0; i < fifo_count; i++) {
			worker.queue([&order, i]() { order.push_back(i); });
		}
		while (worker.poll_one()) {}
		IRIS_ASSERT(order.size() == fifo_count);
		for (size_t i = 0; i < fifo_count; i++) {
			IRIS_ASSERT(order[i] == i);
		}

		// Exceed task_ring_capacity * task_head_duplicate_count (64 * 4 = 256) to exercise overflow
		static constexpr size_t burst_count = 1024;
		size_t executed = 0;
		size_t checksum = 0;
		for (size_t i = 0; i < burst_count; i++) {
			worker.queue([&executed, &checksum, i]() {
				executed++;
				checksum += i;
			});
		}
		while (worker.poll_one()) {}
		IRIS_ASSERT(executed == burst_count);
		IRIS_ASSERT(checksum == (burst_count * (burst_count - 1)) / 2);

		worker.terminate();
		worker.join();
		worker.make_current(~size_t(0));
	}

	{ // MPMC burst stress exercising both Vyukov ring and overflow paths concurrently
		static constexpr size_t worker_threads = 4;
		static constexpr size_t producer_threads = 4;
		static constexpr size_t per_producer = 2000;
		iris_async_worker_t<> worker(worker_threads);
		worker.start();

		std::atomic<size_t> done(0);
		std::vector<std::thread> producers;
		producers.reserve(producer_threads);
		for (size_t p = 0; p < producer_threads; p++) {
			producers.emplace_back([&worker, &done]() {
				for (size_t i = 0; i < per_producer; i++) {
					worker.queue([&done]() {
						done.fetch_add(1, std::memory_order_relaxed);
					});
				}
			});
		}

		for (auto& t : producers) {
			t.join();
		}

		while (done.load(std::memory_order_acquire) != producer_threads * per_producer) {
			std::this_thread::yield();
		}

		worker.terminate();
		worker.join();
	}
}

template <bool strand>
void review_regressions() {
	printf("[[ demo for iris dispatcher : review_regressions (strand=%d) ]]\n", int(strand));

	// 1. iris_queue_list_t: operator+, pop(short), 3-node empty(), begin() after draining node
	{
		iris_queue_list_t<int> ql;
		static constexpr int total_items = 600;
		for (int i = 0; i < total_items; i++) {
			ql.push(i);
		}
		auto it = ql.begin();
		for (int i = 0; i < total_items; i += 37) {
			IRIS_ASSERT(*(it + i) == i);
		}
		// Drain past first node cleanly, verify begin() and operator+
		for (int i = 0; i < 300; i++) {
			IRIS_ASSERT(ql.top() == i);
			ql.pop();
		}
		IRIS_ASSERT(!ql.empty());
		IRIS_ASSERT(*ql.begin() == 300);
		IRIS_ASSERT(*(ql.begin() + 299) == 599);

		// pop(from, to) asking for more than available must terminate cleanly
		int buf[400] = { 0 };
		int* end = ql.pop(buf, buf + 400);
		size_t got = static_cast<size_t>(end - buf);
		IRIS_ASSERT(got == 300);
		for (int i = 0; i < 300; i++) {
			IRIS_ASSERT(buf[i] == 300 + i);
		}
		IRIS_ASSERT(ql.empty());
	}

	// 2. iris_queue_t: post-increment, aligned allocate/deallocate, move-assign full queue, non-pow2 wrap
	{
		iris_queue_t<int> q;
		q.push(10);
		q.push(20);
		auto it = q.begin();
		auto prev = it++;
		IRIS_ASSERT(*prev == 10 && *it == 20);

		iris_queue_t<uint8_t> byte_q;
		byte_q.push(1); // misalign push_index to 1
		uint8_t* p = byte_q.allocate(8, 16);
		IRIS_ASSERT(p != nullptr && (reinterpret_cast<uintptr_t>(p) % 16) == 0);
		for (uint8_t i = 0; i < 8; i++) { p[i] = i + 1; }
		byte_q.pop(); // pop initial byte
		byte_q.deallocate(8, 16);
		IRIS_ASSERT(byte_q.empty());

		// Move-assign full queue preserves push_shadow/pop_shadow
		iris_queue_t<int> q1, q2;
		static constexpr size_t cap = iris_queue_t<int>::element_count;
		for (size_t i = 0; i < cap; i++) { IRIS_ASSERT(q1.push(static_cast<int>(i + 100)) != nullptr); }
		IRIS_ASSERT(q1.full());
		q2 = std::move(q1);
		IRIS_ASSERT(q2.full() && q2.size() == cap);
		IRIS_ASSERT(q2.top() == 100);
		q2.pop();
		IRIS_ASSERT(!q2.full() && q2.push(static_cast<int>(cap + 100)) != nullptr);
		IRIS_ASSERT(q2.size() == cap);

		// Non-power-of-two capacity wraparound (1024 / 12 = 85 elements)
		struct non_pow2_tag { int v[3]; }; // 12 bytes -> 1024 / 12 = 85 (non-power-of-two)
		iris_queue_t<non_pow2_tag> npq;
		static_assert(!iris_queue_t<non_pow2_tag>::element_count_pow_two, "Expected non-power-of-two queue");
		for (int round = 0; round < 50; round++) {
			for (int i = 0; i < 37; i++) {
				non_pow2_tag val = { { round * 100 + i, i, round } };
				IRIS_ASSERT(npq.push(val) != nullptr);
			}
			for (int i = 0; i < 37; i++) {
				IRIS_ASSERT(npq.top().v[0] == round * 100 + i);
				npq.pop();
			}
		}
		IRIS_ASSERT(npq.empty());
	}

	// 3. iris_allocator_t::allocate_unsafe + iris_shared_object_allocator_t
	{
		iris_allocator_t<sizeof(int), 256> alloc;
		std::vector<int*> ptrs;
		for (int i = 0; i < 80; i++) {
			int* p = reinterpret_cast<int*>(alloc.allocate_unsafe());
			IRIS_ASSERT(p != nullptr);
			*p = i;
			ptrs.push_back(p);
		}
		for (size_t i = 0; i < ptrs.size(); i++) {
			IRIS_ASSERT(*ptrs[i] == static_cast<int>(i));
			alloc.deallocate_unsafe(ptrs[i]);
		}

		iris_allocator_t<sizeof(int), default_block_size> shared_backing;
		iris_shared_object_allocator_t<int> shared_alloc(shared_backing);
		int* sp = shared_alloc.allocate(1);
		*sp = 99;
		IRIS_ASSERT(*sp == 99);
		shared_alloc.deallocate(sp, 1);
	}

	// 4. iris_queue_frame_t empty frame acquire resets barrier cleanly
	{
		iris_queue_list_t<int> backing;
		iris_queue_frame_t<iris_queue_list_t<int>> qf(backing);
		qf.push(1);
		qf.push(2);
		qf.release(); // frame 1: [1, 2]
		qf.release(); // frame 2: empty
		qf.push(3);
		qf.release(); // frame 3: [3]

		IRIS_ASSERT(qf.acquire());
		int sum = 0;
		for (auto it = qf.begin(); it != qf.end(); ++it) { sum += *it; }
		IRIS_ASSERT(sum == 3);

		IRIS_ASSERT(qf.acquire()); // empty frame
		IRIS_ASSERT(qf.begin() == qf.end());

		IRIS_ASSERT(qf.acquire());
		sum = 0;
		for (auto it = qf.begin(); it != qf.end(); ++it) { sum += *it; }
		IRIS_ASSERT(sum == 3);

		IRIS_ASSERT(!qf.acquire());
	}

	// 5. iris_warp_t move ctor (chain_storage_t) + queue_routine_parallel + lvalue/non-trivial task + sync defer/dispatch
	{
		using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;

		// Move warp with pending task (single-threaded poll so w1 remains valid while worker drains)
		{
			iris_async_worker_t<> move_worker(0);
			size_t slot = move_worker.append(std::thread());
			move_worker.make_current(slot);
			int moved_ran = 0;
			warp_t w1(move_worker);
			w1.suspend();
			w1.queue_routine_post([&moved_ran]() { moved_ran++; });
			warp_t w2(std::move(w1));
			w2.resume();
			while (w2.poll()) {}
			IRIS_ASSERT(moved_ran == 1);
			move_worker.make_current(~size_t(0));
		}

		iris_async_worker_t<> worker(4);
		worker.start();

		// queue_routine_parallel_post under suspend/resume (no deadlock)
		{
			warp_t w(worker);
			std::atomic<int> par_done(0);
			w.suspend();
			for (int i = 0; i < 16; i++) {
				w.queue_routine_parallel_post([&par_done]() {
					par_done.fetch_add(1, std::memory_order_release);
				});
			}
			w.resume();
			while (par_done.load(std::memory_order_acquire) != 16) {
				std::this_thread::yield();
			}
		}

		// lvalue small callable + non-trivial capture (std::string)
		{
			std::atomic<int> cap_done(0);
			auto small_fn = [&cap_done]() { cap_done.fetch_add(1, std::memory_order_release); };
			worker.queue(small_fn); // lvalue

			std::string payload(128, 'x');
			worker.queue([&cap_done, payload]() {
				if (payload.size() == 128 && payload[0] == 'x') {
					cap_done.fetch_add(1, std::memory_order_release);
				}
			});

			while (cap_done.load(std::memory_order_acquire) != 2) {
				std::this_thread::yield();
			}
		}

		// iris_dispatcher_t::execute + synchronous defer/dispatch inside callback (no UAF)
		{
			struct sync_disp_t : iris_dispatcher_t<warp_t, sync_disp_t> {
				sync_disp_t(iris_async_worker_t<>& w, std::atomic<int>& done) : iris_dispatcher_t<warp_t, sync_disp_t>(w), all_done(done) {}
				void dispatcher_complete() { all_done.store(1, std::memory_order_release); }
				using routine_handle_t = iris_dispatcher_t<warp_t, sync_disp_t>::routine_handle_t;
				void dispatcher_enter_execute(const routine_handle_t&) {}
				void dispatcher_leave_execute(const routine_handle_t&) {}
				std::atomic<int>& all_done;
			};

			std::atomic<int> all_done(0);
			std::atomic<int> ran(0);
			sync_disp_t disp(worker, all_done);
			warp_t w(worker);

			auto r = disp.allocate(&w, [&disp, &ran](const typename sync_disp_t::routine_handle_t& h) {
				auto d = disp.defer(h);
				ran.fetch_add(1, std::memory_order_release);
				disp.dispatch(std::move(d)); // synchronous dispatch while execute() is still on stack
			});
			disp.dispatch(std::move(r));

			while (all_done.load(std::memory_order_acquire) == 0) {
				std::this_thread::yield();
			}
			IRIS_ASSERT(ran.load(std::memory_order_acquire) == 1);
		}

		worker.terminate();
		worker.join();
	}

	// 6. poll_one(priority, delay) with 0 internal threads wakes immediately on external post
	{
		iris_async_worker_t<> worker(0);
		size_t slot = worker.append(std::thread());
		worker.start();
		worker.make_current(slot);

		std::atomic<bool> executed(false);
		std::thread poster([&worker, &executed]() {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			worker.queue([&executed]() {
				executed.store(true, std::memory_order_release);
			}, 0);
		});

		auto t0 = std::chrono::steady_clock::now();
		bool ran = worker.poll_one(0, std::chrono::milliseconds(2000));
		auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
		poster.join();

		IRIS_ASSERT(ran && executed.load(std::memory_order_acquire));
		IRIS_ASSERT(elapsed_ms < 1000); // woke promptly, did not sleep through 2000ms timeout

		worker.terminate();
		worker.join();
		worker.make_current(~size_t(0));
	}

	// 7. warp.yield() inside execute_internal() must not strand queueing in pending (lost wakeup)
	{
		using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;
		iris_async_worker_t<> worker(0);
		size_t slot = worker.append(std::thread());
		worker.start();
		worker.make_current(slot);

		warp_t w(worker);
		size_t ran = 0;

		// Case A: yield with a remaining task already in the queue, then a follow-up task
		w.queue_routine_post([&w, &ran]() {
			ran++;
			w.yield();
		});
		w.queue_routine_post([&ran]() {
			ran++;
		});
		for (size_t i = 0; i < 16 && ran < 2; i++) {
			worker.poll_one();
		}
		IRIS_ASSERT(ran == 2);

		w.queue_routine_post([&ran]() {
			ran++;
		});
		for (size_t i = 0; i < 16 && ran < 3; i++) {
			worker.poll_one();
		}
		IRIS_ASSERT(ran == 3);

		// Case B: single task yields when queue is otherwise empty; subsequent post must still flush
		w.queue_routine_post([&w, &ran]() {
			ran++;
			w.yield();
		});
		for (size_t i = 0; i < 16 && ran < 4; i++) {
			worker.poll_one();
		}
		IRIS_ASSERT(ran == 4);
		// drain the follow-up execute_t so queueing returns to idle before testing a fresh flush
		while (worker.poll_one()) {}

		w.queue_routine_post([&ran]() {
			ran++;
		});
		for (size_t i = 0; i < 16 && ran < 5; i++) {
			worker.poll_one();
		}
		IRIS_ASSERT(ran == 5);

		// Case C: task suspends and yields before returning (*warp_ptr != this must take precedence over is_suspended())
		w.queue_routine_post([&w, &ran]() {
			ran++;
			w.suspend();
			w.yield();
			w.resume();
		});
		w.queue_routine_post([&ran]() {
			ran++;
		});
		for (size_t i = 0; i < 16 && ran < 7; i++) {
			worker.poll_one();
		}
		IRIS_ASSERT(ran == 7);

		w.queue_routine_post([&ran]() {
			ran++;
		});
		for (size_t i = 0; i < 16 && ran < 8; i++) {
			worker.poll_one();
		}
		IRIS_ASSERT(ran == 8);

		worker.terminate();
		worker.join();
		worker.make_current(~size_t(0));
	}

	// 8. resume() while executing must not clobber executing -> idle and trigger duplicate flush_warp()
	{
		struct flush_track_warp_t : iris_warp_t<iris_async_worker_t<>, strand, flush_track_warp_t> {
			explicit flush_track_warp_t(iris_async_worker_t<>& worker) : iris_warp_t<iris_async_worker_t<>, strand, flush_track_warp_t>(worker), flush_count(0) {}
			void enter_warp() {}
			void leave_warp() {}
			size_t enter_join_warp() { return 0; }
			size_t leave_join_warp() { return 0; }
			void suspend_warp() {}
			void resume_warp() {}
			void flush_warp() { flush_count.fetch_add(1, std::memory_order_release); }
			std::atomic<size_t> flush_count;
		};

		iris_async_worker_t<> worker(2);
		worker.start();

		flush_track_warp_t w(worker);
		std::atomic<int> entered(0);
		std::atomic<int> release(0);
		std::atomic<int> posted(0);
		std::atomic<int> ran(0);

		w.queue_routine_post([&]() {
			entered.store(1, std::memory_order_release);
			while (release.load(std::memory_order_acquire) == 0) {
				std::this_thread::yield();
			}
			ran.fetch_add(1, std::memory_order_release);
		});

		while (entered.load(std::memory_order_acquire) == 0) {
			std::this_thread::yield();
		}
		IRIS_ASSERT(w.flush_count.load(std::memory_order_acquire) == 1);

		// Suspend + resume while executor is actively running inside execute_internal()
		w.suspend();
		w.resume();

		// Push a second task from a worker thread so push()->flush() runs directly while Task 1 is still executing
		worker.queue([&]() {
			w.queue_routine_post([&]() {
				ran.fetch_add(1, std::memory_order_release);
			});
			posted.store(1, std::memory_order_release);
		});

		while (posted.load(std::memory_order_acquire) == 0) {
			std::this_thread::yield();
		}
		// queueing must still have been executing (transitioned executing -> pending), so no duplicate flush_warp()
		IRIS_ASSERT(w.flush_count.load(std::memory_order_acquire) == 1);

		release.store(1, std::memory_order_release);
		while (ran.load(std::memory_order_acquire) != 2) {
			std::this_thread::yield();
		}

		worker.terminate();
		worker.join();
		while (w.poll()) {}
	}

	// 9. Held warp (preempt_guard_t) + poll() must release executing so subsequent queue_routine_post() flushes into poll_one()
	{
		using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;
		iris_async_worker_t<> worker(0);
		size_t slot = worker.append(std::thread());
		worker.start();
		worker.make_current(slot);

		{
			warp_t w(worker);
			typename warp_t::preempt_guard_t guard(w, 0);
			IRIS_ASSERT(static_cast<bool>(guard));

			size_t ran = 0;
			w.queue_routine_post([&ran]() { ran++; });
			while (w.poll()) {}
			IRIS_ASSERT(ran == 1);

			w.queue_routine_post([&ran]() { ran++; });
			for (size_t i = 0; i < 16 && ran < 2; i++) {
				worker.poll_one();
			}
			IRIS_ASSERT(ran == 2);
		}

		worker.terminate();
		worker.join();
		worker.make_current(~size_t(0));
	}

	// 10. Re-entrant poll() inside execute_internal() must not clobber outer executing -> idle
	{
		struct flush_track_warp_t : iris_warp_t<iris_async_worker_t<>, strand, flush_track_warp_t> {
			explicit flush_track_warp_t(iris_async_worker_t<>& worker) : iris_warp_t<iris_async_worker_t<>, strand, flush_track_warp_t>(worker), flush_count(0) {}
			void enter_warp() {}
			void leave_warp() {}
			size_t enter_join_warp() { return 0; }
			size_t leave_join_warp() { return 0; }
			void suspend_warp() {}
			void resume_warp() {}
			void flush_warp() { flush_count.fetch_add(1, std::memory_order_release); }
			std::atomic<size_t> flush_count;
		};

		iris_async_worker_t<> worker(0);
		size_t slot = worker.append(std::thread());
		worker.start();
		worker.make_current(slot);

		{
			flush_track_warp_t w(worker);
			size_t ran = 0;

			w.queue_routine_post([&w, &ran]() {
				ran++;
				IRIS_ASSERT(w.flush_count.load(std::memory_order_acquire) == 1);
				while (w.template poll<false>()) {}
				IRIS_ASSERT(ran == 2);
				IRIS_ASSERT(w.flush_count.load(std::memory_order_acquire) == 1);

				// outer execute_internal() is still running, so queueing must still be executing
				w.queue_routine_post([&ran]() { ran++; });
				IRIS_ASSERT(w.flush_count.load(std::memory_order_acquire) == 1);
			});
			w.queue_routine_post([&ran]() { ran++; });
			IRIS_ASSERT(w.flush_count.load(std::memory_order_acquire) == 1);

			IRIS_ASSERT(worker.poll_one());
			IRIS_ASSERT(ran == 3);
			while (w.poll()) {}
		}

		worker.terminate();
		worker.join();
		worker.make_current(~size_t(0));
	}

	// 11. Held warp (preempt_guard_t) + exception in execute() must release queueing (non-empty and empty)
	{
		using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;
		iris_async_worker_t<> worker(0);
		size_t slot = worker.append(std::thread());
		worker.start();
		worker.make_current(slot);

		{
			warp_t w(worker);
			typename warp_t::preempt_guard_t guard(w, 0);
			IRIS_ASSERT(static_cast<bool>(guard));

			size_t ran = 0;
			size_t caught = 0;

			// Case A: throws with a remaining task in queue
			w.queue_routine_post([]() { throw std::runtime_error("held_nonempty"); });
			w.queue_routine_post([&ran]() { ran++; });
			try {
				worker.poll_one();
			} catch (const std::runtime_error&) {
				caught++;
			}
			IRIS_ASSERT(caught == 1 && ran == 0);
			for (size_t i = 0; i < 16 && ran < 1; i++) {
				worker.poll_one();
			}
			IRIS_ASSERT(ran == 1);
			while (worker.poll_one()) {}

			// Case B: throws when queue becomes empty; subsequent post must still flush
			w.queue_routine_post([]() { throw std::runtime_error("held_empty"); });
			try {
				worker.poll_one();
			} catch (const std::runtime_error&) {
				caught++;
			}
			IRIS_ASSERT(caught == 2);

			w.queue_routine_post([&ran]() { ran++; });
			for (size_t i = 0; i < 16 && ran < 2; i++) {
				worker.poll_one();
			}
			IRIS_ASSERT(ran == 2);
			while (worker.poll_one()) {}
		}

		worker.terminate();
		worker.join();
		worker.make_current(~size_t(0));
	}

	// 12. Task yield() in poll() and yield()-then-throw in execute()/poll() must not assert or lose remaining tasks
	{
		using warp_t = iris_warp_t<iris_async_worker_t<>, strand>;
		iris_async_worker_t<> worker(0);
		size_t slot = worker.append(std::thread());
		worker.start();
		worker.make_current(slot);

		{
			warp_t w(worker);
			size_t ran = 0;
			size_t caught = 0;

			// Case A: yield() then throw inside execute()
			w.queue_routine_post([&w, &ran]() {
				ran++;
				w.yield();
				throw std::runtime_error("execute_yield_throw");
			});
			w.queue_routine_post([&ran]() { ran++; });
			try {
				worker.poll_one();
			} catch (const std::runtime_error&) {
				caught++;
			}
			IRIS_ASSERT(caught == 1 && ran == 1);
			for (size_t i = 0; i < 16 && ran < 2; i++) {
				worker.poll_one();
			}
			IRIS_ASSERT(ran == 2);
			while (worker.poll_one()) {}

			// Case B: yield() returning normally inside poll()
			w.queue_routine_post([&w, &ran]() {
				ran++;
				w.yield();
			});
			w.queue_routine_post([&ran]() { ran++; });
			while (w.poll()) {}
			IRIS_ASSERT(ran == 4);

			// Case C: yield() then throw inside poll() with no pre-queued execute_t left in worker
			w.suspend();
			w.queue_routine_post([&w, &ran]() {
				ran++;
				w.yield();
				throw std::runtime_error("poll_yield_throw");
			});
			w.queue_routine_post([&ran]() { ran++; });
			while (worker.poll_one()) {}
			try {
				w.poll();
			} catch (const std::runtime_error&) {
				caught++;
			}
			IRIS_ASSERT(caught == 2 && ran == 5);
			w.resume();
			for (size_t i = 0; i < 16 && ran < 6; i++) {
				worker.poll_one();
			}
			IRIS_ASSERT(ran == 6);
			while (w.poll()) {}

			// Case D (TLC counterexample): yield() returning normally inside poll() while another thread
			// briefly holds thread_warp before poll()'s next iteration must still flush remaining tasks
			{
				w.suspend();
				std::atomic<int> task2_ran(0);
				std::atomic<bool> task1_yielded(false);
				std::atomic<bool> blocker_holding(false);
				std::atomic<bool> release_blocker(false);

				std::thread blocker([&]() {
					while (!task1_yielded.load(std::memory_order_acquire)) {
						std::this_thread::yield();
					}
					typename warp_t::preempt_guard_t guard(w, ~size_t(0));
					IRIS_ASSERT(static_cast<bool>(guard));
					blocker_holding.store(true, std::memory_order_release);
					while (!release_blocker.load(std::memory_order_acquire)) {
						std::this_thread::yield();
					}
				});

				w.queue_routine_post([&]() {
					ran++;
					w.yield();
					task1_yielded.store(true, std::memory_order_release);
					while (!blocker_holding.load(std::memory_order_acquire)) {
						std::this_thread::yield();
					}
				});
				w.queue_routine_post([&]() {
					ran++;
					task2_ran.fetch_add(1, std::memory_order_release);
				});
				while (worker.poll_one()) {}

				bool still_pending = w.template poll<false>();
				IRIS_ASSERT(still_pending);
				release_blocker.store(true, std::memory_order_release);
				blocker.join();
				w.resume();

				for (size_t i = 0; i < 16 && task2_ran.load(std::memory_order_acquire) == 0; i++) {
					worker.poll_one();
				}
				IRIS_ASSERT(task2_ran.load(std::memory_order_acquire) == 1);
				while (w.poll()) {}
			}
		}

		worker.terminate();
		worker.join();
		worker.make_current(~size_t(0));
	}
}