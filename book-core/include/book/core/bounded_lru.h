#pragma once

#include <cstddef>
#include <list>
#include <string>
#include <unordered_map>
#include <utility>

namespace bookcore {

// Request-owned cache. The caller accounts retained payload cost; the entry
// limit independently bounds container/node overhead. Values must be cheap to
// copy and default-construct to a cache miss (typically a shared_ptr). Retained
// values may outlive eviction while an active operation still holds a copy.
// Not synchronized: a request must serialize access or supply its own lock.
template<class Value>
class BoundedLru {
    using Order = std::list<std::string>;
    struct Entry {
        Value value;
        std::size_t cost;
        typename Order::iterator order;
    };
    std::size_t limit_cost_, limit_entries_, cost_ = 0;
    Order order_;
    std::unordered_map<std::string, Entry> entries_;

    void erase(typename std::unordered_map<std::string, Entry>::iterator entry) {
        cost_ -= entry->second.cost;
        order_.erase(entry->second.order);
        entries_.erase(entry);
    }

public:
    BoundedLru(std::size_t limit_cost, std::size_t limit_entries)
        : limit_cost_(limit_cost), limit_entries_(limit_entries) {}
    BoundedLru(const BoundedLru&) = delete;
    BoundedLru& operator=(const BoundedLru&) = delete;

    Value find(const std::string& key) {
        const auto entry = entries_.find(key);
        if (entry == entries_.end()) return {};
        order_.splice(order_.begin(), order_, entry->second.order);
        return entry->second.value;
    }

    bool insert(std::string key, Value value, std::size_t cost) {
        // Bypass large work without evicting otherwise useful small contexts.
        if (!limit_cost_ || !limit_entries_ || cost > limit_cost_) return false;
        if (const auto old = entries_.find(key); old != entries_.end()) erase(old);
        while (!entries_.empty() &&
               (cost_ > limit_cost_ - cost || entries_.size() >= limit_entries_))
            erase(entries_.find(order_.back()));
        order_.push_front(std::move(key));
        try {
            entries_.emplace(order_.front(), Entry{std::move(value), cost, order_.begin()});
        } catch (...) {
            order_.pop_front();
            throw;
        }
        cost_ += cost;
        return true;
    }

    std::size_t size() const noexcept { return entries_.size(); }
    std::size_t cost() const noexcept { return cost_; }
};

} // namespace bookcore
