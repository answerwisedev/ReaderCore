#pragma once

#include "html_page_model.h"
#include <limits>
#include <unordered_map>

namespace bookcore::html::typeset {

// A row fragment is a range of complete lines in each participating cell.
// Pagination runs in logical coordinates; final scene geometry is mapped
// through Axes only when a page fragment is emitted.
struct TablePosition {
    std::size_t row = 0, part = 0;
    // An oversized row can start in a shortened slot after earlier content.
    float opening = 0;
    bool started() const { return row || part; }
};

struct TableProgress {
    std::size_t completed = 0;
    std::unordered_map<std::uint32_t, std::uint32_t> offsets;
};

struct CellWidths {
    float indivisible = 0, minimum = 0, preferred = 0;
};

struct TableTypesetter {
    // Pictures shrink to lines that are no higher than the room.
    std::function<CellWidths(const Block&, float room)> intrinsic;
    std::function<std::vector<LocalLine>(const Block&, float width, float room)> layout;
    std::function<void()> check;
    std::function<std::size_t()> work;
    std::function<void(const std::string&)> note;
    bool balancing = false;
};

struct TablePage : LocalTargets {
    TablePosition next;
    float height = 0;
    float baseline = -1;  // of the first row
    std::size_t work = 0;
    std::vector<Command> commands;
    // The top of every row but the first, for a scrolling surface.
    std::vector<std::pair<float, FragmentationRule>> rows;
};

// Min-/max-content contribution of a table inside a cell (M2a).
CellWidths table_intrinsic(const Table& table, const TableTypesetter& typesetter, float room);

// Builds column constraints once. Only the header and the current connected
// group of spanning rows retain shaped lines between confirmed pages.
class TablePager {
public:
    // room is the height for the table where that is less than its page, as
    // for one in a cell, which is not divided.
    TablePager(const Table& table, float height, TableTypesetter typesetter,
               float room = std::numeric_limits<float>::infinity());
    ~TablePager();
    TablePage page(TablePosition at, float available, bool fresh, bool shortened,
                   const Axes& axes, float top, float slot);

    // Body splits depend on the trial height. Column measures and the
    // shaped header depend only on the table and the full page extent.
    bool owns(const Table& table) const noexcept;
    // The resolved table box: an automatic width may shrink to content.
    float x() const noexcept;
    float width() const noexcept;
    std::size_t rewind_body() noexcept;
    void end_trials() noexcept;

    // Return consumed offsets for a group interrupted by a row span or
    // an over-height row. Fully consumed groups need no layout work.
    TableProgress progress(TablePosition at);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bookcore::html::typeset
