#pragma once

#include <ir/semantic.hpp>

#include <limits>
#include <stdexcept>

namespace nodehammer::ir::semantic {

// Zero-based preorder in the original source graph. Each daughter offset is
// relative to its parent. Repeated placements share all the index data.
struct SourceOccurrenceIndex {
    // These indexes are immutable after construction; no references need to
    // survive insertion. Dense tables avoid per-definition node allocations
    // and pointer chasing in the per-occurrence lookup path.
    ankerl::unordered_dense::map<LogVolId, uint64_t> counts;
    using ChildOffsets = ankerl::unordered_dense::map<LogVolId, std::vector<uint64_t>>;
    ChildOffsets childOffsets;
    uint64_t total{};
    std::vector<LogVolId> volumeOrder;

    SourceOccurrenceIndex(const GeometryCatalogs &source, LogVolId root) {
        // Memoized postorder over prototypes: no physical tree expansion, no
        // recursive C++ call stack, and cycles/overflow are rejected before use.
        struct Frame {
            LogVolId id;
            std::size_t next{};
            uint64_t count{1};
        };
        const auto &volumes = source.logVols;
        counts.reserve(volumes.size());
        volumeOrder.reserve(volumes.size());
        std::vector<Frame> stack{{root}};
        ankerl::unordered_dense::set<LogVolId> active{stack.back().id};
        while (!stack.empty()) {
            auto &frame = stack.back();
            const auto &daughters = volumes.at(frame.id).daughters;
            if (frame.next == daughters.size()) {
                counts.emplace(frame.id, frame.count);
                volumeOrder.push_back(frame.id);
                std::vector<uint64_t> offsets;
                offsets.reserve(daughters.size());
                uint64_t offset = 1;
                for (const auto &daughter : daughters) {
                    offsets.push_back(offset);
                    offset += counts.at(daughter.logVolId);
                }
                // Only ancestors have child offsets. Millions of leaf volumes
                // need a count, but no empty vector entry in this table.
                if (!offsets.empty()) {
                    childOffsets.emplace(frame.id, std::move(offsets));
                }
                active.erase(frame.id);
                stack.pop_back();
                continue;
            }
            const auto child = daughters.at(frame.next).logVolId;
            auto it = counts.find(child);
            if (it == counts.end()) {
                if (!active.insert(child).second) {
                    throw std::invalid_argument("cycle in occurrence prototype ancestry");
                }
                stack.push_back({child});
                continue;
            }
            if (it->second > std::numeric_limits<uint64_t>::max() - frame.count) {
                throw std::overflow_error("occurrence count exceeds uint64_t");
            }
            frame.count += it->second;
            ++frame.next;
        }
        total = counts.at(root);
    }
};

} // namespace nodehammer::ir::semantic
