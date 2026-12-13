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
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cassert>
#include <vector>

namespace iris {
	// meta operand for overlap rules with std::pair<begin, end> like bounding box
	template <typename element_t, typename prim_type = typename element_t::first_type, typename index_type_t = size_t, index_type_t prim_size = prim_type::size * 2>
	struct iris_overlap_t {
		using index_t = index_type_t;
		static constexpr index_t size = prim_size;
		static_assert(size >= 2 && (size % 2) == 0, "iris_overlap_t size must be even and >= 2");

		static constexpr auto get(const element_t& v, index_t index) noexcept -> decltype(v.first[0]) {
			return index < size / 2 ? v.first[index] : v.second[index - size / 2];
		}

		static constexpr auto get(element_t& v, index_t index) noexcept -> typename std::add_lvalue_reference<decltype(v.first[0])>::type {
			return index < size / 2 ? v.first[index] : v.second[index - size / 2];
		}

		// compare element on given dimension (index)
		static constexpr bool compare(const element_t& lhs, const element_t& rhs, index_t index) noexcept {
			return get(rhs, index) < get(lhs, index);
		}

		// check if element range overlaps the left partition on given dimension (index)
		static constexpr bool overlap_left(const element_t& lhs, const element_t& rhs, index_t index) noexcept {
			return index < size / 2 || !(get(lhs, index) < get(rhs, index - size / 2));
		}

		// check if element range overlaps the right partition on given dimension (index)
		static constexpr bool overlap_right(const element_t& lhs, const element_t& rhs, index_t index) noexcept {
			return index >= size / 2 || !(get(rhs, index + size / 2) < get(lhs, index));
		}

		// hard to understand, do not waste time here.
		// split by given index
		template <bool right_skew>
		static auto split_push(element_t& value, const element_t& reference, index_t index) noexcept -> typename std::remove_reference<decltype(get(value, 0))>::type {
			if (index < size / 2 != right_skew) {
				auto& target = get(value, index);
				auto save = target;
				target = get(reference, index);
				return save;
			} else {
				return get(value, index);
			}
		}

		// recover split
		template <typename value_t>
		static void split_pop(element_t& value, index_t index, value_t&& save) noexcept {
			get(value, index) = std::forward<value_t>(save);
		}

		static constexpr element_t bound(const element_t& lhs) {
			return lhs;
		}

		static void merge(element_t& lhs, const element_t& rhs) {
			for (index_t i = 0; i < size / 2; i++) {
				get(lhs, i) = std::min(get(lhs, i), get(rhs, i));
			}

			for (index_t i = size / 2; i < size; i++) {
				get(lhs, i) = std::max(get(lhs, i), get(rhs, i));
			}
		}

		static size_t interleave(const size_t* data, size_t len) noexcept {
			const size_t level = (sizeof(size_t) * 8) / len;
			if (level == 0) {
				return 0;
			}

			size_t bit_mask = size_t(1) << (level - 1);
			size_t code = 0;

			for (size_t n = 0; n < level; n++) {
				for (size_t k = 0; k < len; k++) {
					code = (code << 1) | static_cast<size_t>((data[k] & bit_mask) != 0);
				}

				bit_mask >>= 1;
			}

			return code;
		}

		static constexpr index_t next_index(index_t index) noexcept {
			return (index + 1) % size;
		}

		static size_t encode(const element_t& box, const element_t& value) noexcept {
			const size_t level = (sizeof(size_t) * 8) / static_cast<size_t>(size);
			const size_t range = (level >= sizeof(size_t) * 8) ? ~size_t(0) : ((size_t(1) << level) - 1);
			size_t quantized_values[size];

			for (index_t i = 0; i < size / 2; i++) {
				const double span = static_cast<double>(get(box, i + size / 2)) - static_cast<double>(get(box, i));
				if (span <= 0.0) {
					quantized_values[i] = 0;
				} else {
					const double ratio = (static_cast<double>(get(value, i)) - static_cast<double>(get(box, i))) / span;
					const double clamped = (ratio > 0.0) ? (ratio < 1.0 ? ratio : 1.0) : 0.0;
					quantized_values[i] = static_cast<size_t>(clamped * static_cast<double>(range));
				}
			}

			for (index_t i = size / 2; i < size; i++) {
				const double span = static_cast<double>(get(box, i)) - static_cast<double>(get(box, i - size / 2));
				if (span <= 0.0) {
					quantized_values[i] = 0;
				} else {
					const double ratio = (static_cast<double>(get(value, i)) - static_cast<double>(get(box, i - size / 2))) / span;
					const double clamped = (ratio > 0.0) ? (ratio < 1.0 ? ratio : 1.0) : 0.0;
					quantized_values[i] = static_cast<size_t>(clamped * static_cast<double>(range));
				}
			}

			return interleave(quantized_values, static_cast<size_t>(size));
		}
	};

	// kd-tree with custom spatial structure
	// iris_tree_t is both a tree or a tree node
	// each iris_tree_t tags with an integer value `key_index` which specifies the comparing dimension on its kd-tree layer
	template <typename tree_key_t, typename meta = iris_overlap_t<tree_key_t>>
	struct iris_tree_t {
		using key_t = tree_key_t;
		using index_t = typename meta::index_t;

		explicit iris_tree_t(const key_t& k = key_t(), index_t i = 0) noexcept : key(k), key_index(i), left_node(nullptr), right_node(nullptr), parent_node(nullptr) {}

		// attach tree `this` to `t`
		void attach(iris_tree_t* t) noexcept {
			IRIS_ASSERT(t != nullptr && t != this);
			IRIS_ASSERT(left_node == nullptr && right_node == nullptr && get_parent() == nullptr);
			t->merge(this);
		}

		// detach `this` from its parent
		// selector is to determine which children (left/right) is selected to replace `this` on tree
		template <typename selector_t>
		iris_tree_t* detach(selector_t&& selector) noexcept {
			iris_tree_t* new_root = nullptr;

			// try light detach first
			if (light_detach(new_root)) {
				return new_root;
			}

			IRIS_ASSERT(left_node != nullptr && right_node != nullptr);

			// find replacer tree node
			iris_tree_t* p = selector(left_node, right_node) ? right_node->find_minimal(get_index()) : left_node->find_maximal(get_index());
			IRIS_ASSERT(p != nullptr);
			new_root = p;

			// detach cascaded
			p->detach(selector);
			IRIS_ASSERT(p->get_parent() == nullptr);
			IRIS_ASSERT(p->left_node == nullptr && p->right_node == nullptr);

			// assign new topology relationship
			if (get_parent() != nullptr) {
				iris_tree_t** pp = get_parent()->left_node == this ? &get_parent()->left_node : &get_parent()->right_node;
				*pp = new_root;
				new_root = nullptr;
			}

			if (left_node != nullptr) {
				left_node->set_parent(p);
			}

			if (right_node != nullptr) {
				right_node->set_parent(p);
			}

			// replace links
			std::swap(key_index, p->key_index);
			std::swap(parent_node, p->parent_node);
			std::swap(left_node, p->left_node);
			std::swap(right_node, p->right_node);
			return new_root;
		}

		template <bool right_skew, typename query_key_t, typename queryer_t>
		bool query(query_key_t&& target_key, queryer_t&& queryer) noexcept(noexcept(queryer(std::declval<iris_tree_t&>()))) {
			for (iris_tree_t* p = this; p != nullptr; p = (right_skew ? p->right_node : p->left_node)) {
				if (!queryer(*p)) {
					return false;
				}

				if /* constexpr */ (right_skew) {
					if (p->left_node != nullptr && meta::overlap_left(p->key, target_key, p->get_index()) && !p->left_node->template query<right_skew>(target_key, queryer)) {
						return false;
					}

					if (!meta::overlap_right(p->key, target_key, p->get_index()))
						break;
				} else {
					if (p->right_node != nullptr && meta::overlap_right(p->key, target_key, p->get_index()) && !p->right_node->template query<right_skew>(target_key, queryer)) {
						return false;
					}

					if (!meta::overlap_left(p->key, target_key, p->get_index()))
						break;
				}
			}

			return true;
		}

		template <bool right_skew, typename query_key_t, typename queryer_t>
		bool query(query_key_t&& target_key, queryer_t&& queryer) const noexcept(noexcept(queryer(std::declval<const iris_tree_t&>()))) {
			return const_cast<iris_tree_t*>(this)->template query<right_skew>(std::forward<query_key_t>(target_key), std::forward<queryer_t>(queryer));
		}

		template <bool right_skew, typename query_key_t, typename queryer_t, typename culler_t>
		bool query(query_key_t&& target_key, queryer_t&& queryer, culler_t&& culler) noexcept(noexcept(queryer(std::declval<iris_tree_t&>())) && noexcept(culler(std::declval<const key_t&>())) && std::is_nothrow_constructible<key_t, query_key_t&&>::value) {
			key_t local_key(std::forward<query_key_t>(target_key));
			return query_culled<right_skew>(local_key, queryer, culler);
		}

		template <bool right_skew, typename query_key_t, typename queryer_t, typename culler_t>
		bool query(query_key_t&& target_key, queryer_t&& queryer, culler_t&& culler) const noexcept(noexcept(queryer(std::declval<const iris_tree_t&>())) && noexcept(culler(std::declval<const key_t&>())) && std::is_nothrow_constructible<key_t, query_key_t&&>::value) {
			return const_cast<iris_tree_t*>(this)->template query<right_skew>(std::forward<query_key_t>(target_key), std::forward<queryer_t>(queryer), std::forward<culler_t>(culler));
		}

		const key_t& get_key() const noexcept {
			return key;
		}

		void set_key(const key_t& k) noexcept {
			key = k;
		}

		index_t get_index() const noexcept {
			return key_index;
		}

		iris_tree_t* get_parent() const noexcept {
			return parent_node;
		}

		iris_tree_t* get_left() const noexcept {
			return left_node;
		}

		iris_tree_t* get_right() const noexcept {
			return right_node;
		}

		struct tree_code_t {
			explicit tree_code_t(iris_tree_t* t = nullptr, size_t c = 0) noexcept : code(c), tree(t) {}
			bool operator < (const tree_code_t& rhs) const noexcept { return code < rhs.code; }
			size_t code;
			iris_tree_t* tree;
		};

		iris_tree_t* optimize() {
			IRIS_ASSERT(get_parent() == nullptr);
			// collect all nodes over the tree
			std::vector<tree_code_t> all_nodes;
			all_nodes.emplace_back(tree_code_t(this));
			size_t n = 0;
			auto box = meta::bound(key);

			while (n < all_nodes.size()) {
				iris_tree_t* tree = all_nodes[n++].tree;
				meta::merge(box, tree->key);

				if (tree->left_node != nullptr) {
					all_nodes.emplace_back(tree_code_t(tree->left_node));
				}

				if (tree->right_node != nullptr) {
					all_nodes.emplace_back(tree_code_t(tree->right_node));
				}

				tree->parent_node = nullptr;
				tree->left_node = nullptr;
				tree->right_node = nullptr;
			}

			// zip encoding
			for (size_t i = 0; i < n; i++) {
				tree_code_t& tree_code = all_nodes[i];
				tree_code.code = meta::encode(box, tree_code.tree->key);
			}

			std::sort(all_nodes.begin(), all_nodes.end());

			// reconstruct tree
			tree_code_t* root = &all_nodes[all_nodes.size() / 2];
			root->tree->key_index = 0;
			const index_t next_dim = meta::next_index(0);
			build(root->tree, &all_nodes[0], root, next_dim);
			build(root->tree, root + 1, &all_nodes[0] + all_nodes.size(), next_dim);

			return root->tree;
		}

		static iris_tree_t* rebuild(std::vector<iris_tree_t*>& nodes) {
			if (nodes.empty()) {
				return nullptr;
			}

			for (iris_tree_t* node : nodes) {
				node->parent_node = nullptr;
				node->left_node = nullptr;
				node->right_node = nullptr;
			}

			auto box = meta::bound(nodes[0]->key);
			for (iris_tree_t* node : nodes) {
				meta::merge(box, node->key);
			}

			std::vector<tree_code_t> codes;
			codes.reserve(nodes.size());
			for (iris_tree_t* node : nodes) {
				codes.emplace_back(tree_code_t(node, meta::encode(box, node->key)));
			}

			std::sort(codes.begin(), codes.end());

			iris_tree_t* root = codes[codes.size() / 2].tree;
			root->key_index = 0;
			const index_t next_dim = meta::next_index(0);
			build(root, &codes[0], &codes[codes.size() / 2], next_dim);
			build(root, &codes[codes.size() / 2] + 1, &codes[0] + codes.size(), next_dim);
			return root;
		}

	protected:
		template <bool right_skew, typename queryer_t, typename culler_t>
		bool query_culled(key_t& target_key, queryer_t& queryer, culler_t& culler) noexcept(noexcept(queryer(std::declval<iris_tree_t&>())) && noexcept(culler(std::declval<const key_t&>()))) {
			for (iris_tree_t* p = this; p != nullptr; p = (right_skew ? p->right_node : p->left_node)) {
				if (!culler(target_key))
					break;

				// found the object wanted, break
				if (culler(p->get_key()) && !queryer(*p)) {
					return false;
				}

				// culling
				auto save = meta::template split_push<right_skew>(target_key, p->get_key(), p->get_index());
				bool cont = true;

				if /* constexpr */ (right_skew) {
					// cull right in left node
					if (p->left_node != nullptr && !p->left_node->template query_culled<right_skew>(target_key, queryer, culler)) {
						cont = false;
					}
				} else {
					// cull left in right node
					if (p->right_node != nullptr && !p->right_node->template query_culled<right_skew>(target_key, queryer, culler)) {
						cont = false;
					}
				}

				meta::split_pop(target_key, p->get_index(), save);
				if (!cont) {
					return false;
				}
			}

			return true;
		}
		void set_parent(iris_tree_t* t) noexcept {
			parent_node = t;
		}

		static void build(iris_tree_t* root, tree_code_t* begin, tree_code_t* end, index_t index) {
			if (begin < end) {
				tree_code_t* mid = begin + (end - begin) / 2;
				mid->tree->key_index = index;
				mid->tree->attach(root);

				index = meta::next_index(index);
				build(root, begin, mid, index);
				build(root, mid + 1, end, index);
			}
		}

		// if left_node == nullptr or right_node == nullptr, then we perform light_detach (without adjust children tree
		bool light_detach(iris_tree_t*& new_root) noexcept {
			new_root = nullptr;
			if (left_node != nullptr) {
				if (right_node != nullptr) {
					// not ok, go complicated way
					return false;
				} else {
					// only left_node
					left_node->set_parent(get_parent());
					new_root = left_node;
					left_node = nullptr;
				}
			} else if (right_node != nullptr) {
				// only right_node
				right_node->set_parent(get_parent());
				new_root = right_node;
				right_node = nullptr;
			}

			// detach from parent
			if (get_parent() != nullptr) {
				iris_tree_t** pp = get_parent()->left_node == this ? &get_parent()->left_node : &get_parent()->right_node;
				*pp = new_root;

				new_root = nullptr;
				set_parent(nullptr);
			}

			return true;
		}

		// find minimal value on dimension (index) over subtrees
		iris_tree_t* find_minimal(index_t index) noexcept {
			iris_tree_t* p = this;
			if (left_node != nullptr) {
				iris_tree_t* compare = left_node->find_minimal(index);
				if (meta::compare(p->key, compare->key, index)) {
					p = compare;
				}
			}

			// if index == get_index(), then right_node must be greater than this, skip
			if (index != get_index() && right_node != nullptr) {
				iris_tree_t* compare = right_node->find_minimal(index);
				if (meta::compare(p->key, compare->key, index)) {
					p = compare;
				}
			}

			return p;
		}

		// find maximal value on dimension (index) over subtrees
		iris_tree_t* find_maximal(index_t index) noexcept {
			iris_tree_t* p = this;
			// if index == get_index(), then left_node must be less than this, skip
			if (index != get_index() && left_node != nullptr) {
				iris_tree_t* compare = left_node->find_maximal(index);
				if (!meta::compare(p->key, compare->key, index)) {
					p = compare;
				}
			}

			if (right_node != nullptr) {
				iris_tree_t* compare = right_node->find_maximal(index);
				if (!meta::compare(p->key, compare->key, index)) {
					p = compare;
				}
			}

			return p;
		}

		// merge t to this (iterative to avoid stack overflow on skewed trees)
		void merge(iris_tree_t* t) noexcept {
			IRIS_ASSERT(t->get_parent() == nullptr);
			iris_tree_t* cur = this;
			while (true) {
				bool left = meta::compare(cur->key, t->key, cur->get_index());
				iris_tree_t** ptr = left ? &cur->left_node : &cur->right_node;
				if (*ptr == nullptr) {
					*ptr = t;
					t->set_parent(cur);
					return;
				}
				cur = *ptr;
			}
		}

		key_t key;
		index_t key_index;

		iris_tree_t* parent_node;
		iris_tree_t* left_node;
		iris_tree_t* right_node;
	};
}

