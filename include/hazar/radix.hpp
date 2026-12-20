#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hazar {

template <typename T> class RadixTree {
  public:
    struct Match {
        std::size_t length;
        T value;
    };

    void insert(std::string_view key, T value) {
        if (key.empty()) {
            return;
        }
        std::size_t node_index = 0;
        std::size_t pos = 0;
        while (true) {
            const auto child_index = find_child(node_index, key[pos]);
            if (!child_index) {
                Node leaf;
                leaf.edge = std::string(key.substr(pos));
                leaf.value = std::move(value);
                nodes.push_back(std::move(leaf));
                nodes[node_index].children.push_back(nodes.size() - 1);
                return;
            }
            const std::string child_edge = nodes[*child_index].edge;
            const std::size_t common = common_prefix(child_edge, key.substr(pos));
            if (common == child_edge.size()) {
                pos += common;
                node_index = *child_index;
                if (pos == key.size()) {
                    nodes[node_index].value = std::move(value);
                    return;
                }
                continue;
            }
            Node middle;
            middle.edge = child_edge.substr(0, common);
            const std::size_t middle_index = nodes.size();
            nodes.push_back(std::move(middle));
            nodes[*child_index].edge = child_edge.substr(common);
            nodes[middle_index].children.push_back(*child_index);
            replace_child(node_index, *child_index, middle_index);
            pos += common;
            if (pos == key.size()) {
                nodes[middle_index].value = std::move(value);
                return;
            }
            Node leaf;
            leaf.edge = std::string(key.substr(pos));
            leaf.value = std::move(value);
            const std::size_t leaf_index = nodes.size();
            nodes.push_back(std::move(leaf));
            nodes[middle_index].children.push_back(leaf_index);
            return;
        }
    }

    std::optional<Match> match_longest(std::string_view input) const {
        std::optional<Match> best;
        std::size_t node_index = 0;
        std::size_t pos = 0;
        while (pos < input.size()) {
            const auto child_index = find_child(node_index, input[pos]);
            if (!child_index) {
                break;
            }
            const Node& child = nodes[*child_index];
            const std::size_t available = std::min(child.edge.size(), input.size() - pos);
            std::size_t common = 0;
            while (common < available && child.edge[common] == input[pos + common]) {
                ++common;
            }
            if (common < child.edge.size()) {
                break;
            }
            pos += common;
            node_index = *child_index;
            if (child.value.has_value()) {
                best = Match{pos, *child.value};
            }
        }
        return best;
    }

  private:
    struct Node {
        std::string edge;
        std::vector<std::size_t> children;
        std::optional<T> value;
    };

    std::vector<Node> nodes = std::vector<Node>(1);

    static std::size_t common_prefix(std::string_view a, std::string_view b) {
        const std::size_t limit = std::min(a.size(), b.size());
        std::size_t count = 0;
        while (count < limit && a[count] == b[count]) {
            ++count;
        }
        return count;
    }

    std::optional<std::size_t> find_child(std::size_t node_index, char first) const {
        for (const std::size_t child_index : nodes[node_index].children) {
            if (!nodes[child_index].edge.empty() && nodes[child_index].edge.front() == first) {
                return child_index;
            }
        }
        return std::nullopt;
    }

    void replace_child(std::size_t parent, std::size_t old_child, std::size_t new_child) {
        for (std::size_t& child : nodes[parent].children) {
            if (child == old_child) {
                child = new_child;
                return;
            }
        }
    }
};

}
