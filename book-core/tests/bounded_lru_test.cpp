#if defined(NDEBUG)
#error "BookCore bounded-LRU tests require active assertions in optimized builds"
#endif

#include "book/core/bounded_lru.h"

#include <cassert>
#include <iostream>
#include <limits>
#include <memory>

int main() {
    using Cache = bookcore::BoundedLru<std::shared_ptr<const int>>;
    Cache cache(10, 2);
    auto one = std::make_shared<const int>(1);
    auto two = std::make_shared<const int>(2);
    auto three = std::make_shared<const int>(3);
    assert(!cache.find("missing"));
    assert(cache.insert("one", one, 4));
    assert(cache.insert("two", two, 4));
    assert(cache.size() == 2 && cache.cost() == 8);
    assert(cache.find("one") == one); // Make two least recently used.
    assert(cache.insert("three", three, 4));
    assert(!cache.find("two") && cache.find("one") == one);
    assert(*two == 2); // Eviction never invalidates an active projection.
    assert(!cache.insert("huge", three, std::numeric_limits<std::size_t>::max()));
    assert(cache.size() == 2 && cache.cost() == 8);
    assert(cache.insert("one", two, 7)); // Replacement also enforces byte cost.
    assert(cache.size() == 1 && cache.cost() == 7 && cache.find("one") == two);
    assert(!cache.find("three"));

    std::weak_ptr<const int> lifetime;
    {
        Cache request(8, 100);
        auto temporary = std::make_shared<const int>(42);
        lifetime = temporary;
        assert(request.insert("temporary", std::move(temporary), 8));
        assert(!lifetime.expired());
        assert(request.insert("other", one, 5));
        assert(lifetime.expired());
        assert(request.cost() == 5);
    }
    {
        Cache request(8, 100);
        auto retained = std::make_shared<const int>(43);
        lifetime = retained;
        assert(request.insert("retained-until-close", std::move(retained), 8));
        assert(!lifetime.expired());
    }
    assert(lifetime.expired()); // Normal request teardown releases retained work.
    Cache no_cost(0, 5), no_entries(5, 0);
    assert(!no_cost.insert("disabled", one, 0));
    assert(!no_entries.insert("disabled", one, 1));
    std::cout << "BookCore bounded LRU cost, recency and lifetime passed\n";
}
