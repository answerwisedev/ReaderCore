#pragma once

// Tests reset this per chapter, on the calling thread.
namespace bookcore::test {
struct LayoutObservation {
    unsigned chapters = 0;
    unsigned fixed_pages = 0;
};
inline thread_local LayoutObservation observation;
}
